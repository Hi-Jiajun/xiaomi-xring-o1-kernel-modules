// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room mutex QoS inheritance, priority queue jumping, and optimistic
 * spin throttling vendor hooks for os_cpu_qi.ko.
 *
 * Fixes stock bugs:
 *  - Uses raw_spin_trylock_irqsave(&lock->wait_lock) in iter_mutex_qos_inherit()
 *    to eliminate ABBA deadlock during recursive lock chains.
 *  - Checks return value of register_trace_android_vh_mutex_lock_released().
 *  - Explicit NULL guards on lock/waiter/list/already_on_list/time_out/cnt/retval.
 */
#include "os_cpu_qi.h"
#ifndef OS_CPU_QI_HOST_TEST
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/dtask.h>
#else
struct mutex_waiter;
#endif
#include "trace_os_cpu_qi.h"
#endif

#define QI_MUTEX_FLAGS_MASK	0x07UL

struct qi_mutex_waiter_view {
	struct list_head list;		/* +0x00 */
	struct task_struct *task;	/* +0x10 */
	void *ww_ctx;			/* +0x18 */
};
_Static_assert(sizeof(struct qi_mutex_waiter_view) == 0x20,
	       "qi_mutex_waiter_view size mismatch");
_Static_assert(offsetof(struct qi_mutex_waiter_view, task) == 0x10,
	       "qi_mutex_waiter_view.task offset mismatch");

static inline atomic_long_t *qi_mutex_cnt_ptr(struct mutex *lock)
{
	return (atomic_long_t *)&lock->android_oem_data1;
}

static inline struct task_struct *qi_mutex_owner_task(struct mutex *lock)
{
	unsigned long owner = (unsigned long)atomic_long_read(&lock->owner);

	return (struct task_struct *)(owner & ~QI_MUTEX_FLAGS_MASK);
}

static void do_mutex_jump(struct mutex *lock,
			  struct qi_mutex_waiter_view *waiter,
			  struct list_head *list, bool *already_on_list)
{
	struct qi_mutex_waiter_view *pos;

	if (!is_qi_feat_enabled(QI_FEAT_MUTEX_JUMP))
		return;
	list_for_each_entry(pos, list, list) {
		if (!is_qos_rt_task(pos->task)) {
			list_add_tail(&waiter->list, &pos->list);
			*already_on_list = true;
			trace_qi_mutex_jump(waiter->task, (unsigned long)lock);
			return;
		}
	}
}

static void undo_mutex_qos_inherit(struct mutex *lock)
{
	struct qi_struct *qi;
	int ret;

	if (!lock)
		return;
	qi = get_task_qi(current);
	if (!qi || !(atomic_read(&qi->flag) & (int)BIT(QOS_MUTEX)))
		return;
	ret = undo_qos_inherit(current, qi, lock, QOS_MUTEX);
	trace_qi_mutex_uninherit(ret, current,
				 (u32)atomic_read(&qi->static_qos),
				 (u32)atomic_read(&qi->dyn_qos),
				 (unsigned long)lock);
}

void iter_mutex_qos_inherit(struct task_struct *task, void *lock_or_binder)
{
	struct mutex *lock = lock_or_binder;
	struct task_struct *owner = NULL;
	struct qi_struct *owner_qi = NULL;
	struct qi_task_vd *vd;
	struct qi_mutex_waiter_view *pos, *task_waiter = NULL;
	unsigned long flags;
	bool jumped = false;
	bool did_inherit = false;
	u32 static_q = 0, dyn_q = 0;
	int ret = -EINVAL;

	if (!task || IS_ERR_OR_NULL(lock))
		return;
	if (!(READ_ONCE(task->__state) &
	      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)))
		return;
	vd = task_to_qi_vd(task);

	if (!raw_spin_trylock_irqsave(&lock->wait_lock, flags))
		return;

	rcu_read_lock();
	owner = qi_mutex_owner_task(lock);
	if (owner && !qi_try_get_task(owner))
		owner = NULL;
	rcu_read_unlock();

	if (is_qi_feat_enabled(QI_FEAT_MUTEX_JUMP) && is_qos_task(task)) {
		list_for_each_entry(pos, &lock->wait_list, list) {
			if (pos->task == task) {
				task_waiter = pos;
				break;
			}
		}
		if (task_waiter) {
			list_for_each_entry(pos, &lock->wait_list, list) {
				if (pos == task_waiter)
					break;
				if (!is_qos_rt_task(pos->task)) {
					list_del_init(&task_waiter->list);
					list_add_tail(&task_waiter->list,
						      &pos->list);
					jumped = true;
					break;
				}
			}
		}
	}

	/* Run do_qos_inherit() inside wait_lock to prevent unlock-before-boost leak. */
	if (owner && owner != task && owner != current) {
		qi_iter_ptrs_push(lock);
		owner_qi = get_alloc_task_qi(owner);
		if (owner_qi) {
			ret = do_qos_inherit(task, owner, lock, QOS_MUTEX);
			static_q = (u32)atomic_read(&owner_qi->static_qos);
			dyn_q = (u32)atomic_read(&owner_qi->dyn_qos);
			did_inherit = true;
		}
	}

	raw_spin_unlock_irqrestore(&lock->wait_lock, flags);

	if (jumped)
		trace_qi_mutex_jump(task, (unsigned long)lock);

	if (!did_inherit)
		goto out_put;

	trace_qi_mutex_inherit(ret, task, owner, (unsigned long)lock,
			       static_q, dyn_q);
	trace_qi_iter_mutex_inherit(task, owner, (unsigned long)lock);
	if (ret == 0) {
		if (!(READ_ONCE(task->__state) &
		      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)) ||
		    (vd && READ_ONCE(vd->dep_lock) != lock)) {
			int uret = undo_qos_inherit(owner, owner_qi, lock,
						    QOS_MUTEX);

			trace_qi_mutex_uninherit(
				uret, owner,
				(u32)atomic_read(&owner_qi->static_qos),
				(u32)atomic_read(&owner_qi->dyn_qos),
				(unsigned long)lock);
		} else {
			iter_qos_inherit(owner, lock);
		}
	}

out_put:
	qi_put_task(owner);
}

static void os_cpu_android_vh_alter_mutex_list_add(void *data,
						   struct mutex *lock,
						   struct mutex_waiter *waiter_raw,
						   struct list_head *list,
						   bool *already_on_list)
{
	struct qi_mutex_waiter_view *waiter =
		(struct qi_mutex_waiter_view *)waiter_raw;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_MUTEX_INHERIT))
		return;
	if (IS_ERR_OR_NULL(lock) || IS_ERR_OR_NULL(waiter) ||
	    !list || !already_on_list)
		return;
	if (!waiter->task || !is_qos_task(waiter->task))
		return;
	do_mutex_jump(lock, waiter, list, already_on_list);
}

static void qi_vh_mutex_lock_released(void *data, struct mutex *lock)
{
	(void)data;
	undo_mutex_qos_inherit(lock);
}

static void qi_vh_mutex_unlock_slowpath(void *data, struct mutex *lock)
{
	(void)data;
	undo_mutex_qos_inherit(lock);
}

static void qi_vh_mutex_wait_start(void *data, struct mutex *lock)
{
	struct qi_task_vd *vd;
	struct task_struct *owner = NULL;
	struct qi_struct *owner_qi;
	long cnt;
	int ret;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_MUTEX_INHERIT) || IS_ERR_OR_NULL(lock))
		return;

	qi_set_task_dep(current, lock, QOS_MUTEX, -1);

	if (!is_qos_task(current))
		return;

	vd = task_to_qi_vd(current);
	if (is_qi_feat_enabled(QI_FEAT_LOCK_OPT) && vd &&
	    !(vd->blocked & QI_BLOCKED_MUTEX_BIT)) {
		cnt = atomic_long_inc_return(qi_mutex_cnt_ptr(lock));
		vd->blocked |= QI_BLOCKED_MUTEX_BIT;
		trace_qos_mutex_wait(true, current->pid,
				     cnt > 0 ? (u64)cnt : 0ULL);
	}

	rcu_read_lock();
	owner = qi_mutex_owner_task(lock);
	if (owner && !qi_try_get_task(owner))
		owner = NULL;
	rcu_read_unlock();
	if (!owner || owner == current)
		goto out_put;

	qi_iter_ptrs_start(lock);
	owner_qi = get_alloc_task_qi(owner);
	if (owner_qi) {
		ret = do_qos_inherit(current, owner, lock, QOS_MUTEX);
		trace_qi_mutex_inherit(ret, current, owner,
				       (unsigned long)lock,
				       (u32)atomic_read(&owner_qi->static_qos),
				       (u32)atomic_read(&owner_qi->dyn_qos));
		if (ret == 0) {
			if (qi_mutex_owner_task(lock) != owner) {
				int uret = undo_qos_inherit(owner, owner_qi,
							    lock, QOS_MUTEX);

				trace_qi_mutex_uninherit(
					uret, owner,
					(u32)atomic_read(&owner_qi->static_qos),
					(u32)atomic_read(&owner_qi->dyn_qos),
					(unsigned long)lock);
			} else {
				iter_qos_inherit(owner, lock);
			}
		}
	}
	qi_iter_ptrs_end();

out_put:
	qi_put_task(owner);
}

static void qi_vh_mutex_wait_finish(void *data, struct mutex *lock)
{
	struct qi_task_vd *vd;
	long cnt;

	(void)data;
	qi_clear_task_dep(current);
	if (!lock)
		return;

	vd = task_to_qi_vd(current);
	if (vd && (vd->blocked & QI_BLOCKED_MUTEX_BIT)) {
		vd->blocked &= (u8)~QI_BLOCKED_MUTEX_BIT;
		cnt = atomic_long_dec_if_positive(qi_mutex_cnt_ptr(lock));
		trace_qos_mutex_wait(false, current->pid,
				     cnt > 0 ? (u64)cnt : 0ULL);
	}
}

static void qi_vh_mutex_opt_spin_start(void *data, struct mutex *lock,
				       bool *time_out, int *cnt)
{
	struct qi_struct *qi;
	u64 now, start, delta, limit;
	bool is_crit;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_LOCK_OPT))
		return;
	if (!lock || !time_out || !cnt)
		return;

	/* Match OS4.0.5.0: never allocate qi_struct for non-QoS spinners. */
	qi = get_task_qi(current);
	if (!qi)
		return;

	start = READ_ONCE(qi->opt_spin_start_time);
	if (start == 0ULL) {
		WRITE_ONCE(qi->opt_spin_start_time, sched_clock());
		return;
	}
	if ((++(*cnt) & 0x0f) != 0)
		return;

	now = sched_clock();
	delta = now >= start ? (now - start) : 0ULL;
	is_crit = is_qos_task(current);
	limit = is_crit ? READ_ONCE(sysctl_mutex_qos_opt_spin_time_ns)
			: READ_ONCE(sysctl_mutex_normal_opt_spin_time_ns);
	if (delta > limit) {
		*time_out = true;
		trace_qos_mutex_opt_spin(current->pid, is_crit, start, delta);
	}
}

static void qi_vh_mutex_opt_spin_finish(void *data, struct mutex *lock,
					bool taken)
{
	struct qi_struct *qi;

	(void)data;
	(void)lock;
	(void)taken;
	qi = get_task_qi(current);
	if (qi)
		WRITE_ONCE(qi->opt_spin_start_time, 0ULL);
}

static void qi_vh_mutex_can_spin_on_owner(void *data, struct mutex *lock,
					  int *retval)
{
	long cnt;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_LOCK_OPT))
		return;
	if (!lock || !retval)
		return;
	if (is_qos_task(current) || READ_ONCE(current->prio) < MAX_RT_PRIO)
		return;
	cnt = atomic_long_read(qi_mutex_cnt_ptr(lock));
	if (cnt >= 1L && cnt <= QI_MUTEX_WAIT_SPIN_MAX_CNT)
		*retval = 0;
}

int qi_vh_mutex_register(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_vh_alter_mutex_list_add,
		os_cpu_android_vh_alter_mutex_list_add, NULL);
	if (ret)
		return ret;
	ret = XRING_VH_REGISTER(android_vh_mutex_lock_released,
		qi_vh_mutex_lock_released, NULL);
	if (ret)
		goto err_1;
	ret = XRING_VH_REGISTER(android_vh_mutex_unlock_slowpath,
		qi_vh_mutex_unlock_slowpath, NULL);
	if (ret)
		goto err_2;
	ret = XRING_VH_REGISTER(android_vh_mutex_wait_start,
		qi_vh_mutex_wait_start, NULL);
	if (ret)
		goto err_3;
	ret = XRING_VH_REGISTER(android_vh_mutex_wait_finish,
		qi_vh_mutex_wait_finish, NULL);
	if (ret)
		goto err_4;
	ret = XRING_VH_REGISTER(android_vh_mutex_opt_spin_start,
		qi_vh_mutex_opt_spin_start, NULL);
	if (ret)
		goto err_5;
	ret = XRING_VH_REGISTER(android_vh_mutex_opt_spin_finish,
		qi_vh_mutex_opt_spin_finish, NULL);
	if (ret)
		goto err_6;
	ret = XRING_VH_REGISTER(android_vh_mutex_can_spin_on_owner,
		qi_vh_mutex_can_spin_on_owner, NULL);
	if (ret)
		goto err_7;
	return 0;

err_7:
	XRING_VH_UNREGISTER(android_vh_mutex_opt_spin_finish,
		qi_vh_mutex_opt_spin_finish, NULL);
err_6:
	XRING_VH_UNREGISTER(android_vh_mutex_opt_spin_start,
		qi_vh_mutex_opt_spin_start, NULL);
err_5:
	XRING_VH_UNREGISTER(android_vh_mutex_wait_finish,
		qi_vh_mutex_wait_finish, NULL);
err_4:
	XRING_VH_UNREGISTER(android_vh_mutex_wait_start,
		qi_vh_mutex_wait_start, NULL);
err_3:
	XRING_VH_UNREGISTER(android_vh_mutex_unlock_slowpath,
		qi_vh_mutex_unlock_slowpath, NULL);
err_2:
	XRING_VH_UNREGISTER(android_vh_mutex_lock_released,
		qi_vh_mutex_lock_released, NULL);
err_1:
	XRING_VH_UNREGISTER(android_vh_alter_mutex_list_add,
		os_cpu_android_vh_alter_mutex_list_add, NULL);
	return ret;
}

void qi_vh_mutex_unregister(void)
{
	XRING_VH_UNREGISTER(android_vh_alter_mutex_list_add,
		os_cpu_android_vh_alter_mutex_list_add, NULL);
	XRING_VH_UNREGISTER(android_vh_mutex_lock_released,
		qi_vh_mutex_lock_released, NULL);
	XRING_VH_UNREGISTER(android_vh_mutex_unlock_slowpath,
		qi_vh_mutex_unlock_slowpath, NULL);
	XRING_VH_UNREGISTER(android_vh_mutex_wait_start,
		qi_vh_mutex_wait_start, NULL);
	XRING_VH_UNREGISTER(android_vh_mutex_wait_finish,
		qi_vh_mutex_wait_finish, NULL);
	XRING_VH_UNREGISTER(android_vh_mutex_opt_spin_start,
		qi_vh_mutex_opt_spin_start, NULL);
	XRING_VH_UNREGISTER(android_vh_mutex_opt_spin_finish,
		qi_vh_mutex_opt_spin_finish, NULL);
	XRING_VH_UNREGISTER(android_vh_mutex_can_spin_on_owner,
		qi_vh_mutex_can_spin_on_owner, NULL);
}
