// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room FUSE request QoS inheritance vendor hooks for os_cpu_qi.ko.
 */
#ifndef OS_CPU_QI_HOST_TEST
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/fuse.h>
#else
struct fuse_req;
#endif
#endif

#include "os_cpu_qi.h"
#ifndef OS_CPU_QI_HOST_TEST
#include "trace_os_cpu_qi.h"
#endif

/* Linux 6.18.32 vmlinux DWARF-verified offset of fuse_req.waitq. */
#define QI_FUSE_REQ_WAITQ_OFF		0x70U

static inline wait_queue_head_t *qi_fuse_req_waitq(struct fuse_req *req)
{
	return (wait_queue_head_t *)((char *)req + QI_FUSE_REQ_WAITQ_OFF);
}

static int do_fuse_qos_inherit(struct task_struct *from,
			       struct task_struct *to,
			       struct fuse_req *req)
{
	struct qi_struct *to_qi;
	int ret;

	if (!from || !to || from == to || !req)
		return -EINVAL;
	to_qi = get_alloc_task_qi(to);
	if (!to_qi)
		return -ENOMEM;

	ret = do_qos_inherit(from, to, req, QOS_FUSE);
	trace_qi_fuse_inherit(ret, from, to, (unsigned long)req,
			      (u32)atomic_read(&to_qi->static_qos),
			      (u32)atomic_read(&to_qi->dyn_qos));
	return ret;
}

static void undo_fuse_qos_inherit(struct task_struct *task,
				  struct fuse_req *req)
{
	struct qi_struct *qi;
	int ret;

	if (!task || !req)
		return;
	qi = get_task_qi(task);
	if (!qi || !(atomic_read(&qi->flag) & (int)BIT(QOS_FUSE)))
		return;
	ret = undo_qos_inherit(task, qi, req, QOS_FUSE);
	trace_qi_fuse_uninherit(ret, task,
				(u32)atomic_read(&qi->static_qos),
				(u32)atomic_read(&qi->dyn_qos),
				(unsigned long)req);
}

void iter_fuse_qos_inherit(struct task_struct *task, void *lock_or_binder)
{
	struct fuse_req *req = lock_or_binder;
	struct qi_task_vd *vd;
	struct task_struct *daemon = NULL;
	unsigned long flags;
	pid_t daemon_pid;
	int ret;

	if (!task || !req)
		return;
	if (!(READ_ONCE(task->__state) &
	      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)))
		return;

	vd = task_to_qi_vd(task);
	if (!vd || READ_ONCE(vd->dep_inited) != 1)
		return;

	spin_lock_irqsave(&vd->dep_lock_spin, flags);
	daemon_pid = vd->dep_pid;
	spin_unlock_irqrestore(&vd->dep_lock_spin, flags);
	if (daemon_pid <= 0)
		return;

	rcu_read_lock();
	daemon = find_task_by_vpid(daemon_pid);
	if (daemon && !qi_try_get_task(daemon))
		daemon = NULL;
	rcu_read_unlock();
	if (!daemon || daemon == task || READ_ONCE(daemon->exit_state) != 0)
		goto out_put;

	qi_iter_ptrs_push(req);
	ret = do_fuse_qos_inherit(task, daemon, req);
	trace_qi_iter_fuse_inherit(task, daemon, (unsigned long)req);
	if (ret == 0) {
		if (!(READ_ONCE(task->__state) &
		      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)) ||
		    READ_ONCE(vd->dep_lock) != req)
			undo_fuse_qos_inherit(daemon, req);
		else
			iter_qos_inherit(daemon, req);
	}

out_put:
	qi_put_task(daemon);
}

static void qi_vh_fuse_request_fetch(void *data, struct fuse_req *req,
				     struct task_struct *self)
{
	wait_queue_head_t *wq_head;
	struct wait_queue_entry *first;
	struct task_struct *waiter = NULL;
	struct task_struct *daemon;
	unsigned long flags;
	int ret;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_FUSE) || !req)
		return;

	wq_head = qi_fuse_req_waitq(req);
	spin_lock_irqsave(&wq_head->lock, flags);
	if (!list_empty(&wq_head->head)) {
		first = list_first_entry(&wq_head->head,
					 struct wait_queue_entry, entry);
		if (!IS_ERR_OR_NULL(first->private)) {
			struct task_struct *cand = first->private;

			if (qi_try_get_task(cand))
				waiter = cand;
		}
	}
	spin_unlock_irqrestore(&wq_head->lock, flags);

	if (!waiter)
		return;

	daemon = self ? self : current;
	if (!qi_try_get_task(daemon)) {
		qi_put_task(waiter);
		return;
	}

	if (is_qos_task(waiter)) {
		qi_iter_ptrs_start(req);
		ret = do_fuse_qos_inherit(waiter, daemon, req);
		if (ret == 0)
			iter_qos_inherit(daemon, req);
		qi_iter_ptrs_end();
	} else {
		qi_set_task_dep(waiter, req, QOS_FUSE, daemon->pid);
	}

	qi_put_task(daemon);
	qi_put_task(waiter);
}

static void qi_vh_fuse_request_end(void *data, struct fuse_req *req,
				   struct task_struct *self)
{
	(void)data;
	if (self)
		qi_clear_task_dep_match(self, req, QOS_FUSE);
	if (!req)
		return;
	/* Always release matching QOS_FUSE boost (fast-gated by BIT(QOS_FUSE)). */
	undo_fuse_qos_inherit(current, req);
}

int qi_vh_fuse_register(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_vh_fuse_request_fetch,
		qi_vh_fuse_request_fetch, NULL);
	if (ret)
		return ret;
	ret = XRING_VH_REGISTER(android_vh_fuse_request_end,
		qi_vh_fuse_request_end, NULL);
	if (ret)
		goto err_1;
	return 0;

err_1:
	XRING_VH_UNREGISTER(android_vh_fuse_request_fetch,
		qi_vh_fuse_request_fetch, NULL);
	return ret;
}

void qi_vh_fuse_unregister(void)
{
	XRING_VH_UNREGISTER(android_vh_fuse_request_fetch,
		qi_vh_fuse_request_fetch, NULL);
	XRING_VH_UNREGISTER(android_vh_fuse_request_end,
		qi_vh_fuse_request_end, NULL);
}
