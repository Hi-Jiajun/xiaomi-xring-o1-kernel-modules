// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room task qi_struct lifecycle, inheritance core (do/undo/iter),
 * and common scheduler vendor hooks for os_cpu_qi.ko.
 *
 * Fixes stock bugs:
 *  - Explicit type >= QOS_TYPE_NUM guards in do_qos_inherit & undo_qos_inherit
 *    (eliminates stock UBSAN brk #0x5512 traps without disabling UBSAN).
 *  - Atomic cmpxchg install in get_alloc_task_qi() prevents leak under race.
 *  - Safe refcount_inc_not_zero() in iter_qos_inherit().
 *  - Removes stale gpu_blocked_node in android_vh_free_task().
 */
#ifndef OS_CPU_QI_HOST_TEST
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/dtask.h>
#include <trace/hooks/sched.h>
#endif
#endif

#include "os_cpu_qi.h"
#ifndef OS_CPU_QI_HOST_TEST
#include "trace_os_cpu_qi.h"
#endif

struct qi_struct *get_task_qi(struct task_struct *task)
{
	struct qi_task_vd *vd;

	if (!task)
		return NULL;
	vd = task_to_qi_vd(task);
	if (!vd)
		return NULL;
	return READ_ONCE(vd->qi);
}

struct qi_struct *get_alloc_task_qi(struct task_struct *task)
{
	struct qi_task_vd *vd;
	struct qi_struct *qi;
	struct qi_struct *prev;
	int i;

	if (!task)
		return NULL;
	vd = task_to_qi_vd(task);
	if (!vd)
		return NULL;

	qi = READ_ONCE(vd->qi);
	if (qi)
		return qi;

	qi = kzalloc(sizeof(*qi), GFP_ATOMIC);
	if (!qi)
		return NULL;

	spin_lock_init(&qi->lock);
	atomic_set(&qi->flag, 0);
	atomic_set(&qi->static_qos, 0);
	atomic_set(&qi->dyn_qos, 0);
	atomic_set(&qi->proc_static_qos, 0);
	for (i = 0; i < QOS_TYPE_NUM; i++)
		INIT_LIST_HEAD(&qi->inherit[i]);
	qi->static_prio = QI_DEFAULT_PRIO;
	qi->static_vip_prio = 0;
	qi->dyn_prio = QI_DEFAULT_PRIO;
	qi->dyn_vip_prio = 0;

	prev = cmpxchg(&vd->qi, NULL, qi);
	if (prev) {
		kfree(qi);
		return prev;
	}
	return qi;
}

static struct inherit_node *alloc_inherit_node(void *lock_or_binder,
					       int prio, u32 qos)
{
	struct inherit_node *node;

	node = kzalloc(sizeof(*node), GFP_ATOMIC);
	if (!node)
		return NULL;
	INIT_LIST_HEAD(&node->list);
	node->lock_or_binder = lock_or_binder;
	node->prio = prio;
	node->qos.qos = qos;
	return node;
}

/* Caller holds to_qi->lock. */
static void update_dyn_vip_prio(struct qi_struct *qi)
{
	struct inherit_node *node;
	int max_vip = 0;
	int i;

	if (!qi)
		return;
	for (i = 0; i < QOS_TYPE_NUM; i++) {
		list_for_each_entry(node, &qi->inherit[i], list) {
			if ((node->qos.qos & QI_QOS_OPT_MASK) == QI_QOS_VIP_OPT) {
				if (node->prio > max_vip)
					max_vip = node->prio;
			}
		}
	}
	WRITE_ONCE(qi->dyn_vip_prio, max_vip);
}

int do_qos_inherit(struct task_struct *from, struct task_struct *to,
		   void *lock_or_binder, u8 type)
{
	struct qievent_struct ev;
	struct qi_struct *from_qi;
	struct qi_struct *to_qi;
	struct inherit_node *node;
	struct list_head *head;
	unsigned long flags;
	u32 from_qos, from_opt;
	int from_prio;
	u32 cur_dyn_lvl, cur_dyn_qos, merged_dyn;
	int ret = 0;

	if (type >= QOS_TYPE_NUM)
		return -EINVAL;
	if (!from || !to || from == to)
		return -EINVAL;
	if (READ_ONCE(from->__state) == TASK_DEAD)
		return -EINVAL;

	from_qi = get_task_qi(from);
	if (!from_qi)
		return -EINVAL;

	spin_lock_irqsave(&from_qi->lock, flags);
	from_qos = get_task_qos(from);
	from_opt = from_qos & QI_QOS_OPT_MASK;
	if (from_opt == QI_QOS_VIP_OPT)
		from_prio = get_vip_prio(from);
	else
		from_prio = get_task_prio(from);
	spin_unlock_irqrestore(&from_qi->lock, flags);

	to_qi = get_task_qi(to);
	if (!to_qi)
		return -EINVAL;

	spin_lock_irqsave(&to_qi->lock, flags);
	head = &to_qi->inherit[type];
	list_for_each_entry(node, head, list) {
		if (node->lock_or_binder == lock_or_binder) {
			u32 old_qos = node->qos.qos;
			u32 old_opt = old_qos & QI_QOS_OPT_MASK;
			int old_prio = node->prio;

			if (old_qos == from_qos && old_prio == from_prio) {
				ret = -EEXIST;
				goto out_unlock;
			}

			node->qos.qos = qi_merge_qos(old_qos, from_qos);
			cur_dyn_qos = (u32)atomic_read(&to_qi->dyn_qos);
			cur_dyn_lvl = get_dyn_qos_lvl(to);
			if (cur_dyn_lvl < (node->qos.qos & QI_QOS_LVL_MASK))
				merged_dyn = node->qos.qos |
					     (cur_dyn_qos & QI_QOS_OPT_MASK);
			else
				merged_dyn = cur_dyn_qos |
					     (node->qos.qos & QI_QOS_OPT_MASK);
			atomic_set(&to_qi->dyn_qos, (int)merged_dyn);

			if (from_opt == QI_QOS_VIP_OPT &&
			    old_opt == QI_QOS_VIP_OPT) {
				if (from_prio > old_prio) {
					node->prio = from_prio;
					if (from_prio > to_qi->dyn_vip_prio)
						WRITE_ONCE(to_qi->dyn_vip_prio,
							   from_prio);
				}
			} else if ((from_qos & QI_QOS_SCHED_OPT) &&
				   old_opt == QI_QOS_VIP_OPT) {
				node->prio = from_prio;
				if (from_prio < to_qi->dyn_prio)
					WRITE_ONCE(to_qi->dyn_prio, from_prio);
				if (old_prio == to_qi->dyn_vip_prio)
					update_dyn_vip_prio(to_qi);
			} else if ((from_qos & QI_QOS_SCHED_OPT) &&
				   (old_qos & QI_QOS_SCHED_OPT)) {
				if (from_prio < old_prio) {
					node->prio = from_prio;
					if (from_prio < to_qi->dyn_prio)
						WRITE_ONCE(to_qi->dyn_prio,
							   from_prio);
				}
			}
			goto emit_event;
		}
	}

	node = alloc_inherit_node(lock_or_binder, from_prio, from_qos);
	if (!node) {
		ret = -ENOMEM;
		goto out_unlock;
	}
	list_add(&node->list, head);

	if (from_qos & QI_QOS_SCHED_OPT) {
		if (from_prio < to_qi->dyn_prio)
			WRITE_ONCE(to_qi->dyn_prio, from_prio);
	} else if (from_opt == QI_QOS_VIP_OPT) {
		if (from_prio > to_qi->dyn_vip_prio)
			WRITE_ONCE(to_qi->dyn_vip_prio, from_prio);
	}

	cur_dyn_qos = (u32)atomic_read(&to_qi->dyn_qos);
	cur_dyn_lvl = get_dyn_qos_lvl(to);
	if (cur_dyn_lvl < (from_qos & QI_QOS_LVL_MASK))
		merged_dyn = from_qos | (cur_dyn_qos & QI_QOS_OPT_MASK);
	else
		merged_dyn = cur_dyn_qos | from_opt;
	atomic_set(&to_qi->dyn_qos, (int)merged_dyn);

	if (to_qi->timeout == 0UL)
		to_qi->timeout = jiffies + QI_INHERIT_TIMEOUT_JIFFIES;

	smp_wmb();
	if (!(atomic_read(&to_qi->flag) & (int)BIT(type)))
		atomic_or((int)BIT(type), &to_qi->flag);

emit_event:
	memset(&ev, 0, sizeof(ev));
	ev.from = from;
	ev.to = to;
	ev.from_qos.qos = from_qos;
	ev.to_qos.qos = get_task_qos(to);
	ev.prio = get_task_prio(to);
	ev.vip_prio = max(READ_ONCE(to_qi->dyn_vip_prio),
			  READ_ONCE(to_qi->static_vip_prio));
	call_qievent_notifiers(QIEVENT_QOS_INHERIT, &ev);

out_unlock:
	spin_unlock_irqrestore(&to_qi->lock, flags);
	return ret;
}

int undo_qos_inherit(struct task_struct *task, struct qi_struct *qi,
		     void *lock_or_binder, u8 type)
{
	struct qievent_struct ev;
	struct inherit_node *pos, *tmp;
	struct inherit_node *victim = NULL;
	struct list_head *head;
	unsigned long flags;
	u32 victim_qos;
	u32 max_qos = 0;
	u32 opt_bits = 0;
	int best_prio = QI_DEFAULT_PRIO;
	int best_vip = 0;
	bool pop_first;
	int i;

	if (!task || !qi || type >= QOS_TYPE_NUM)
		return -EINVAL;

	spin_lock_irqsave(&qi->lock, flags);
	head = &qi->inherit[type];
	pop_first = (type == QOS_BINDER && lock_or_binder == NULL);

	list_for_each_entry_safe(pos, tmp, head, list) {
		if (pop_first || pos->lock_or_binder == lock_or_binder) {
			victim = pos;
			break;
		}
	}

	if (!victim) {
		spin_unlock_irqrestore(&qi->lock, flags);
		return -EPERM;
	}

	victim_qos = victim->qos.qos;
	list_del(&victim->list);
	kfree(victim);

	if (list_empty(head)) {
		atomic_andnot((int)BIT(type), &qi->flag);
		smp_wmb();
		if (atomic_read(&qi->flag) == 0)
			qi->timeout = 0UL;
	}

	for (i = 0; i < QOS_TYPE_NUM; i++) {
		list_for_each_entry(pos, &qi->inherit[i], list) {
			u32 nq = pos->qos.qos;

			if ((nq & QI_QOS_LVL_MASK) > (max_qos & QI_QOS_LVL_MASK))
				max_qos = nq;
			if ((nq & QI_QOS_OPT_MASK) == QI_QOS_VIP_OPT &&
			    pos->prio > best_vip) {
				best_vip = pos->prio;
				opt_bits |= QI_QOS_VIP_OPT;
			}
			if ((nq & QI_QOS_SCHED_OPT) && pos->prio < best_prio) {
				best_prio = pos->prio;
				opt_bits |= QI_QOS_SCHED_OPT;
			}
		}
	}

	WRITE_ONCE(qi->dyn_prio, best_prio);
	WRITE_ONCE(qi->dyn_vip_prio, best_vip);
	atomic_set(&qi->dyn_qos, (int)(max_qos | opt_bits));

	memset(&ev, 0, sizeof(ev));
	ev.to = task;
	ev.from_qos.qos = victim_qos;
	ev.to_qos.qos = get_task_qos(task);
	ev.prio = get_task_prio(task);
	ev.vip_prio = max(best_vip, READ_ONCE(qi->static_vip_prio));
	call_qievent_notifiers(QIEVENT_QOS_UNINHERIT, &ev);

	spin_unlock_irqrestore(&qi->lock, flags);
	return 0;
}

void iter_qos_inherit(struct task_struct *task, void *lock_or_binder)
{
	struct qi_task_vd *vd;
	void *dep_lock;
	unsigned long flags;
	u8 dep_type;

	(void)lock_or_binder;

	if (!is_qi_feat_enabled(QI_FEAT_ITER))
		return;
	if (!task || READ_ONCE(task->exit_state) != 0)
		return;
	if (!qi_try_get_task(task))
		return;

	vd = task_to_qi_vd(task);
	if (!vd || READ_ONCE(vd->dep_inited) != 1)
		goto out_put;

	if (!(READ_ONCE(task->__state) &
	      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE))) {
		qi_clear_task_dep(task);
		goto out_put;
	}

	spin_lock_irqsave(&vd->dep_lock_spin, flags);
	dep_type = vd->dep_type;
	dep_lock = vd->dep_lock;
	spin_unlock_irqrestore(&vd->dep_lock_spin, flags);

	if (!dep_lock || dep_type >= QOS_TYPE_NUM) {
		qi_clear_task_dep_match(task, dep_lock, dep_type);
		goto out_put;
	}
	if (qi_iter_ptrs_seen_or_full(dep_lock))
		goto out_put;

	switch (dep_type) {
	case QOS_BINDER:
		iter_binder_qos_inherit(task, dep_lock);
		break;
	case QOS_MUTEX:
		iter_mutex_qos_inherit(task, dep_lock);
		break;
	case QOS_RWSEM:
		iter_rwsem_qos_inherit(task, dep_lock);
		break;
	case QOS_PERCPU_RWSEM:
		iter_percpu_rwsem_qos_inherit(task, dep_lock);
		break;
	case QOS_FUTEX:
		iter_futex_qos_inherit(task, dep_lock);
		break;
	case QOS_FUSE:
		iter_fuse_qos_inherit(task, dep_lock);
		break;
	default:
		break;
	}

	qi_clear_task_dep_match(task, dep_lock, dep_type);
out_put:
	qi_put_task(task);
}

static void qi_vh_dup_task_struct(void *data, struct task_struct *tsk,
				  struct task_struct *orig)
{
	struct qi_task_vd *vd;

	(void)data;
	(void)orig;
	if (!tsk)
		return;
	vd = task_to_qi_vd(tsk);
	if (!vd)
		return;
	vd->binder_from_pid = -1;
	vd->futex_val = 0;
	vd->dep_lock = NULL;
	vd->dep_pid = -1;
	vd->blocked = 0;
	vd->dep_type = QOS_TYPE_NUM;
	vd->iter_depth = 0;
	vd->iter_ptrs[0] = NULL;
	vd->iter_ptrs[1] = NULL;
	vd->iter_ptrs[2] = NULL;
	spin_lock_init(&vd->dep_lock_spin);
	WRITE_ONCE(vd->qi, NULL);
	smp_wmb();
	WRITE_ONCE(vd->dep_inited, 1);
}

static void qi_vh_task_exit(void *data, struct task_struct *p)
{
	struct qievent_struct ev;
	struct qi_struct *qi;
	unsigned long flags;

	(void)data;
	if (!p)
		return;
	qi = get_task_qi(p);
	if (!qi)
		return;

	spin_lock_irqsave(&qi->lock, flags);
	memset(&ev, 0, sizeof(ev));
	ev.to = p;
	call_qievent_notifiers(QIEVENT_TASK_EXIT, &ev);
	trace_qi_task_exit(p);
	spin_unlock_irqrestore(&qi->lock, flags);
}

static void qi_vh_free_task(void *data, struct task_struct *p)
{
	struct qi_task_vd *vd;
	struct qi_struct *qi;
	struct inherit_node *pos, *tmp;
	unsigned long flags;
	bool was_gpu_blocked;
	int i;

	(void)data;
	if (!p)
		return;
	vd = task_to_qi_vd(p);
	if (!vd)
		return;
	qi = xchg(&vd->qi, NULL);
	if (!qi)
		return;

	if (qi->timeout && time_after(jiffies, qi->timeout)) {
		unsigned long start = qi->timeout - QI_INHERIT_TIMEOUT_JIFFIES;

		pr_warn("qi: task=%s[%d] exited with active inherit (%u ms, flag=0x%x)\n",
			p->comm, p->pid,
			jiffies_to_msecs(jiffies - start),
			atomic_read(&qi->flag));
	}

	spin_lock_irqsave(&qi->lock, flags);
	was_gpu_blocked = qi->gpu_blocked;
	qi->gpu_blocked = false;
	for (i = 0; i < QOS_TYPE_NUM; i++) {
		list_for_each_entry_safe(pos, tmp, &qi->inherit[i], list) {
			list_del(&pos->list);
			kfree(pos);
		}
	}
	atomic_set(&qi->flag, 0);
	qi->timeout = 0UL;
	trace_qi_free_task(p);
	spin_unlock_irqrestore(&qi->lock, flags);

	if (was_gpu_blocked)
		qi_stats_remove_pid(p->pid);

	kfree(qi);
}

int qi_vh_comm_register(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_vh_dup_task_struct, qi_vh_dup_task_struct,
							NULL);
	if (ret)
		return ret;
	ret = XRING_VH_REGISTER(android_vh_exit_check, qi_vh_task_exit, NULL);
	if (ret)
		goto err_dup;
	ret = XRING_VH_REGISTER(android_vh_free_task, qi_vh_free_task, NULL);
	if (ret)
		goto err_exit;
	return 0;

err_exit:
	XRING_VH_UNREGISTER(android_vh_exit_check, qi_vh_task_exit, NULL);
err_dup:
	XRING_VH_UNREGISTER(android_vh_dup_task_struct, qi_vh_dup_task_struct,
						    NULL);
	return ret;
}

void qi_vh_comm_unregister(void)
{
	XRING_VH_UNREGISTER(android_vh_dup_task_struct, qi_vh_dup_task_struct,
						    NULL);
	XRING_VH_UNREGISTER(android_vh_exit_check, qi_vh_task_exit, NULL);
	XRING_VH_UNREGISTER(android_vh_free_task, qi_vh_free_task, NULL);
}
