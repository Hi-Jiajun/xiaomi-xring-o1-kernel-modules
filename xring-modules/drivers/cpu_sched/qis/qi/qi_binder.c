// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room binder QoS inheritance vendor hooks for os_cpu_qi.ko.
 *
 * Fixes stock bugs:
 *  - Fixed inverted get_task_qi(from) NULL branch in iter_binder_qos_inherit().
 *  - Records caller dep_lock/dep_pid/binder_from_pid for non-QoS sync callers
 *    even when from->qi has not been allocated yet.
 *  - Consistent spin_lock_irqsave() guarding binder_transaction->android_oem_data1.
 */
#ifndef OS_CPU_QI_HOST_TEST
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/binder.h>
#else
struct binder_proc;
struct binder_thread;
struct binder_transaction;
struct binder_buffer;
#endif
#endif

#include "os_cpu_qi.h"
#ifndef OS_CPU_QI_HOST_TEST
#include "trace_os_cpu_qi.h"
#endif

/* Linux 6.18.32 vmlinux DWARF-verified offsets for private binder structs. */
#define QI_BTX_FROM_OFF			0x28U
#define QI_BTX_FROM_TID_OFF		0x34U
#define QI_BTX_BITS_OFF			0x58U
#define QI_BTX_FLAGS_OFF		0x6cU
#define QI_BTX_OEM_DATA1_OFF		0xb8U
#define QI_BTH_TASK_OFF			0x1d8U
#define QI_BBUF_BITS_OFF		0x28U

static DEFINE_SPINLOCK(g_binder_lock);

static inline struct binder_thread *btx_get_from(struct binder_transaction *t)
{
	return READ_ONCE(*(struct binder_thread **)((char *)t + QI_BTX_FROM_OFF));
}

static inline pid_t btx_get_from_tid(struct binder_transaction *t)
{
	return READ_ONCE(*(pid_t *)((char *)t + QI_BTX_FROM_TID_OFF));
}

static inline u8 btx_get_bits(struct binder_transaction *t)
{
	return READ_ONCE(*(u8 *)((char *)t + QI_BTX_BITS_OFF));
}

static inline unsigned int btx_get_flags(struct binder_transaction *t)
{
	return READ_ONCE(*(unsigned int *)((char *)t + QI_BTX_FLAGS_OFF));
}

static inline pid_t btx_get_oem_pid(struct binder_transaction *t)
{
	return READ_ONCE(*(pid_t *)((char *)t + QI_BTX_OEM_DATA1_OFF));
}

static inline void btx_set_oem_pid(struct binder_transaction *t, pid_t pid)
{
	WRITE_ONCE(*(pid_t *)((char *)t + QI_BTX_OEM_DATA1_OFF), pid);
}

static inline struct task_struct *bth_get_task(struct binder_thread *th)
{
	if (!th)
		return NULL;
	return READ_ONCE(*(struct task_struct **)((char *)th + QI_BTH_TASK_OFF));
}

static inline u8 bbuf_get_bits(struct binder_buffer *buf)
{
	return READ_ONCE(*(u8 *)((char *)buf + QI_BBUF_BITS_OFF));
}

/*
 * Lock order across qi_binder.c: g_binder_lock -> {dep_lock_spin, qi->lock}.
 * Never invoke iter_qos_inherit() while holding g_binder_lock.
 * Caller of do_binder_qos_inherit_locked() holds g_binder_lock.
 */
static int do_binder_qos_inherit_locked(struct task_struct *from,
					struct task_struct *to,
					struct binder_transaction *t,
					bool is_async)
{
	struct qi_struct *to_qi;
	int ret;

	to_qi = get_alloc_task_qi(to);
	if (!to_qi)
		return -ENOMEM;

	ret = do_qos_inherit(from, to, t, QOS_BINDER);
	trace_qi_binder_set_priority(ret, from, to, is_async,
				     (u32)atomic_read(&to_qi->static_qos),
				     (u32)atomic_read(&to_qi->dyn_qos));
	if (ret == 0)
		btx_set_oem_pid(t, to->pid);
	return ret;
}

static int do_binder_qos_inherit(struct task_struct *from,
				 struct task_struct *to,
				 struct binder_transaction *t,
				 bool is_async)
{
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&g_binder_lock, flags);
	ret = do_binder_qos_inherit_locked(from, to, t, is_async);
	spin_unlock_irqrestore(&g_binder_lock, flags);
	return ret;
}

void iter_binder_qos_inherit(struct task_struct *task, void *lock_or_binder)
{
	struct binder_transaction *t = lock_or_binder;
	struct task_struct *target = NULL;
	struct qi_task_vd *vd;
	unsigned long flags, dflags;
	pid_t target_pid;
	bool still_dep;
	int ret = -EINVAL;

	if (!task || !t)
		return;
	if (!get_task_qi(task))
		return;
	if (!(READ_ONCE(task->__state) &
	      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)))
		return;

	vd = task_to_qi_vd(task);
	if (!vd || READ_ONCE(vd->dep_inited) != 1)
		return;

	spin_lock_irqsave(&vd->dep_lock_spin, dflags);
	target_pid = (vd->dep_lock == t && vd->dep_type == QOS_BINDER)
			     ? vd->dep_pid
			     : -1;
	spin_unlock_irqrestore(&vd->dep_lock_spin, dflags);
	if (target_pid <= 0)
		return;

	rcu_read_lock();
	target = find_task_by_vpid(target_pid);
	if (target && !qi_try_get_task(target))
		target = NULL;
	rcu_read_unlock();
	if (!target || target == task || READ_ONCE(target->exit_state) != 0)
		goto out_put;

	/*
	 * g_binder_lock forms a lifetime barrier with
	 * qi_vh_free_binder_transaction(): free clears vd->dep_lock first and
	 * then acquires g_binder_lock, so re-validating vd->dep_lock == t here
	 * guarantees t cannot be kfree()'d while dereferenced below.
	 */
	spin_lock_irqsave(&g_binder_lock, flags);
	spin_lock_irqsave(&vd->dep_lock_spin, dflags);
	still_dep = (vd->dep_lock == t && vd->dep_type == QOS_BINDER);
	spin_unlock_irqrestore(&vd->dep_lock_spin, dflags);
	if (!still_dep || !btx_get_from(t) || btx_get_from_tid(t) != task->pid) {
		spin_unlock_irqrestore(&g_binder_lock, flags);
		goto out_put;
	}
	qi_iter_ptrs_push(t);
	ret = do_binder_qos_inherit_locked(task, target, t, false);
	spin_unlock_irqrestore(&g_binder_lock, flags);

	if (ret != 0)
		goto out_put;

	trace_qi_iter_binder_inherit(task, target);

	/*
	 * Post-inherit wakeup / free rollback (never dereference t here since
	 * g_binder_lock has been dropped; use t solely as an opaque lock key).
	 */
	if (!(READ_ONCE(task->__state) &
	      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)) ||
	    READ_ONCE(vd->dep_lock) != t) {
		struct qi_struct *target_qi = get_task_qi(target);

		if (target_qi) {
			int uret = undo_qos_inherit(target, target_qi, t,
						    QOS_BINDER);

			trace_qi_binder_restore_priority(
				uret, (unsigned long)t, target,
				(u32)atomic_read(&target_qi->static_qos),
				(u32)atomic_read(&target_qi->dyn_qos));
		}
		goto out_put;
	}

	iter_qos_inherit(target, t);

out_put:
	qi_put_task(target);
}

static void qi_vh_binder_transaction_init(void *data,
					  struct binder_transaction *t)
{
	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_BINDER) || !t)
		return;
	btx_set_oem_pid(t, -1);
}

static void qi_vh_binder_set_priority(void *data,
				      struct binder_transaction *t,
				      struct task_struct *task)
{
	struct binder_thread *from_th;
	struct task_struct *from;
	struct qi_struct *from_qi;
	struct qi_struct *to_qi;
	struct qi_task_vd *to_vd;
	struct qievent_struct ev;
	unsigned long flags;
	bool is_async;
	int ret;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_BINDER) || !t || !task)
		return;
	if (btx_get_bits(t) & QI_BINDER_TX_IS_REPLY_BIT)
		return;

	rcu_read_lock();
	from_th = btx_get_from(t);
	from = bth_get_task(from_th);
	if (!from)
		from = current;
	if (!qi_try_get_task(from))
		from = NULL;
	rcu_read_unlock();
	if (!from)
		return;

	is_async = (btx_get_flags(t) & TF_ONE_WAY) != 0U;
	from_qi = get_task_qi(from);

	if (is_qos_task(from)) {
		if (is_async && (!from_qi || !READ_ONCE(from_qi->async_binder)))
			goto out_put_from;

		if (!qi_try_get_task(task))
			goto out_put_from;

		if (is_qos_task(task)) {
			to_qi = get_task_qi(task);
			if (to_qi) {
				spin_lock_irqsave(&to_qi->lock, flags);
				memset(&ev, 0, sizeof(ev));
				ev.to = task;
				ev.from_qos.qos = get_task_qos(task);
				ev.prio = get_task_prio(task);
				call_qievent_notifiers(QIEVENT_QOS_CORRECT, &ev);
				spin_unlock_irqrestore(&to_qi->lock, flags);
			}
		}

		qi_iter_ptrs_start(t);
		ret = do_binder_qos_inherit(from, task, t, is_async);
		if (ret == 0)
			iter_qos_inherit(task, t);
		qi_iter_ptrs_end();

		if (is_async && from_qi && READ_ONCE(from_qi->async_binder))
			WRITE_ONCE(from_qi->async_binder, false);

		qi_put_task(task);
	} else if (!is_async) {
		qi_set_task_dep(from, t, QOS_BINDER, task->pid);
		to_vd = task_to_qi_vd(task);
		if (to_vd)
			WRITE_ONCE(to_vd->binder_from_pid, from->pid);
	}

out_put_from:
	qi_put_task(from);
}

static void qi_vh_binder_restore_priority(void *data,
					  struct binder_transaction *t)
{
	struct qi_task_vd *cur_vd;
	struct task_struct *caller = NULL;
	struct qi_struct *qi;
	unsigned long flags;
	pid_t caller_pid;
	int ret;

	(void)data;
	if (!t)
		return;

	cur_vd = task_to_qi_vd(current);
	if (cur_vd) {
		caller_pid = xchg(&cur_vd->binder_from_pid, -1);
		if (caller_pid > 0) {
			rcu_read_lock();
			caller = find_task_by_vpid(caller_pid);
			if (caller && !qi_try_get_task(caller))
				caller = NULL;
			rcu_read_unlock();
			if (caller) {
				qi_clear_task_dep_match(caller, t, QOS_BINDER);
				qi_put_task(caller);
			}
		}
	}

	qi = get_task_qi(current);
	if (!qi || !(atomic_read(&qi->flag) & (int)BIT(QOS_BINDER)))
		return;

	spin_lock_irqsave(&g_binder_lock, flags);
	if (btx_get_oem_pid(t) != current->pid) {
		spin_unlock_irqrestore(&g_binder_lock, flags);
		return;
	}
	ret = undo_qos_inherit(current, qi, t, QOS_BINDER);
	if (ret == 0)
		btx_set_oem_pid(t, -1);
	spin_unlock_irqrestore(&g_binder_lock, flags);

	trace_qi_binder_restore_priority(ret, (unsigned long)t, current,
					 (u32)atomic_read(&qi->static_qos),
					 (u32)atomic_read(&qi->dyn_qos));
}

static void qi_vh_free_binder_transaction(void *data,
					  struct binder_transaction *t)
{
	struct binder_thread *from_th;
	struct task_struct *caller = NULL;
	struct task_struct *target = NULL;
	struct qi_task_vd *vd;
	struct qi_struct *qi;
	unsigned long flags;
	pid_t caller_tid;
	pid_t target_pid;
	int ret;

	(void)data;
	if (!t || (btx_get_bits(t) & QI_BINDER_TX_IS_REPLY_BIT))
		return;

	/* Step 1: clear caller dep_lock BEFORE fencing with g_binder_lock. */
	rcu_read_lock();
	from_th = btx_get_from(t);
	caller = bth_get_task(from_th);
	if (!caller) {
		caller_tid = btx_get_from_tid(t);
		if (caller_tid > 0)
			caller = find_task_by_vpid(caller_tid);
	}
	if (caller && !qi_try_get_task(caller))
		caller = NULL;
	rcu_read_unlock();
	if (caller) {
		qi_clear_task_dep_match(caller, t, QOS_BINDER);
		qi_put_task(caller);
	}

	/*
	 * Step 2: acquire/release g_binder_lock as lifetime fence against any
	 * concurrent iter_binder_qos_inherit() still holding a pointer to t,
	 * and atomically consume oem_pid for abnormal-free inherit cleanup.
	 */
	spin_lock_irqsave(&g_binder_lock, flags);
	target_pid = btx_get_oem_pid(t);
	btx_set_oem_pid(t, -1);
	spin_unlock_irqrestore(&g_binder_lock, flags);

	if (target_pid <= 0)
		return;

	rcu_read_lock();
	target = find_task_by_vpid(target_pid);
	if (target && !qi_try_get_task(target))
		target = NULL;
	rcu_read_unlock();
	if (!target)
		return;

	vd = task_to_qi_vd(target);
	if (vd)
		WRITE_ONCE(vd->binder_from_pid, -1);

	qi = get_task_qi(target);
	if (qi && (atomic_read(&qi->flag) & (int)BIT(QOS_BINDER))) {
		ret = undo_qos_inherit(target, qi, t, QOS_BINDER);
		trace_qi_binder_restore_priority(ret, (unsigned long)t, target,
						 (u32)atomic_read(&qi->static_qos),
						 (u32)atomic_read(&qi->dyn_qos));
	}
	qi_put_task(target);
}

static void qi_vh_binder_proc_transaction(void *data,
					  struct task_struct *caller_task,
					  struct task_struct *binder_proc_task,
					  struct task_struct *binder_th_task,
					  int node_debug_id,
					  struct binder_transaction *t,
					  bool pending_async)
{
	struct qi_struct *to_qi;
	struct qievent_struct ev;
	unsigned long flags;
	int ret;

	(void)data;
	(void)binder_th_task;
	(void)node_debug_id;
	(void)pending_async;

	if (!is_qi_feat_enabled(QI_FEAT_BINDER))
		return;
	if (!caller_task || !binder_proc_task || !t)
		return;
	if (strcmp(binder_proc_task->comm, "servicemanager") != 0)
		return;
	if (btx_get_bits(t) & QI_BINDER_TX_IS_ASYNC_BIT)
		return;

	if (!qi_try_get_task(caller_task))
		return;
	if (!qi_try_get_task(binder_proc_task)) {
		qi_put_task(caller_task);
		return;
	}

	if (!is_qos_task(caller_task))
		goto out_put;

	to_qi = get_alloc_task_qi(binder_proc_task);
	if (!to_qi)
		goto out_put;

	if (is_qos_task(binder_proc_task)) {
		spin_lock_irqsave(&to_qi->lock, flags);
		memset(&ev, 0, sizeof(ev));
		ev.to = binder_proc_task;
		call_qievent_notifiers(QIEVENT_QOS_CORRECT, &ev);
		spin_unlock_irqrestore(&to_qi->lock, flags);
		goto out_put;
	}

	qi_iter_ptrs_start(t);
	spin_lock_irqsave(&g_binder_lock, flags);
	ret = do_qos_inherit(caller_task, binder_proc_task, t, QOS_BINDER);
	if (ret >= 0)
		btx_set_oem_pid(t, binder_proc_task->pid);
	spin_unlock_irqrestore(&g_binder_lock, flags);
	trace_qi_binder_proc_transaction(ret, caller_task, binder_proc_task,
					 (u32)atomic_read(&to_qi->static_qos),
					 (u32)atomic_read(&to_qi->dyn_qos));
	if (ret >= 0)
		iter_qos_inherit(binder_proc_task, t);
	qi_iter_ptrs_end();

out_put:
	qi_put_task(binder_proc_task);
	qi_put_task(caller_task);
}

static void qi_vh_binder_buffer_release(void *data,
					struct binder_proc *proc,
					struct binder_thread *thread,
					struct binder_buffer *buffer,
					bool has_transaction)
{
	struct qi_struct *qi;
	int ret;

	(void)data;
	(void)proc;
	(void)thread;
	(void)has_transaction;

	if (!buffer)
		return;
	if (!(bbuf_get_bits(buffer) & QI_BINDER_BUF_ASYNC_BIT))
		return;
	qi = get_task_qi(current);
	if (!qi || !(atomic_read(&qi->flag) & (int)BIT(QOS_BINDER)))
		return;
	ret = undo_qos_inherit(current, qi, NULL, QOS_BINDER);
	trace_qi_binder_buffer_release(ret, current,
				       (u32)atomic_read(&qi->static_qos),
				       (u32)atomic_read(&qi->dyn_qos));
}

int qi_vh_binder_register(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_vh_binder_transaction_init,
		qi_vh_binder_transaction_init, NULL);
	if (ret)
		return ret;
	ret = XRING_VH_REGISTER(android_vh_binder_set_priority,
		qi_vh_binder_set_priority, NULL);
	if (ret)
		goto err_1;
	ret = XRING_VH_REGISTER(android_vh_binder_restore_priority,
		qi_vh_binder_restore_priority, NULL);
	if (ret)
		goto err_2;
	ret = XRING_VH_REGISTER(android_vh_binder_proc_transaction,
		qi_vh_binder_proc_transaction, NULL);
	if (ret)
		goto err_3;
	ret = XRING_VH_REGISTER(android_vh_free_oem_binder_struct,
		qi_vh_free_binder_transaction, NULL);
	if (ret)
		goto err_4;
	ret = XRING_VH_REGISTER(android_vh_binder_buffer_release,
		qi_vh_binder_buffer_release, NULL);
	if (ret)
		goto err_5;
	return 0;

err_5:
	XRING_VH_UNREGISTER(android_vh_free_oem_binder_struct,
		qi_vh_free_binder_transaction, NULL);
err_4:
	XRING_VH_UNREGISTER(android_vh_binder_proc_transaction,
		qi_vh_binder_proc_transaction, NULL);
err_3:
	XRING_VH_UNREGISTER(android_vh_binder_restore_priority,
		qi_vh_binder_restore_priority, NULL);
err_2:
	XRING_VH_UNREGISTER(android_vh_binder_set_priority,
		qi_vh_binder_set_priority, NULL);
err_1:
	XRING_VH_UNREGISTER(android_vh_binder_transaction_init,
		qi_vh_binder_transaction_init, NULL);
	return ret;
}

void qi_vh_binder_unregister(void)
{
	XRING_VH_UNREGISTER(android_vh_binder_transaction_init,
		qi_vh_binder_transaction_init, NULL);
	XRING_VH_UNREGISTER(android_vh_binder_set_priority,
		qi_vh_binder_set_priority, NULL);
	XRING_VH_UNREGISTER(android_vh_binder_restore_priority,
		qi_vh_binder_restore_priority, NULL);
	XRING_VH_UNREGISTER(android_vh_binder_proc_transaction,
		qi_vh_binder_proc_transaction, NULL);
	XRING_VH_UNREGISTER(android_vh_free_oem_binder_struct,
		qi_vh_free_binder_transaction, NULL);
	XRING_VH_UNREGISTER(android_vh_binder_buffer_release,
		qi_vh_binder_buffer_release, NULL);
}
