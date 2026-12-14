// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room percpu_rw_semaphore QoS inheritance & waitqueue jumping hooks
 * for os_cpu_qi.ko.
 *
 * Fixes stock bugs:
 *  - Checks !list_empty(&sem->waiters.head) before reading tail entry.
 *  - Uses spin_trylock_irqsave() in iter_percpu_rwsem_qos_inherit() (no ABBA).
 *  - Passes owner (not current) to trace_qi_percpu_rwsem_uninherit() on wq_add.
 */
#ifndef OS_CPU_QI_HOST_TEST
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/dtask.h>
#endif
#endif

#include "os_cpu_qi.h"
#ifndef OS_CPU_QI_HOST_TEST
#include "trace_os_cpu_qi.h"
#endif

static inline u64 qi_pcpu_pack_owner(pid_t pid, struct percpu_rw_semaphore *sem)
{
	return ((u64)(u32)pid << 32) | (u64)(u32)(uintptr_t)sem;
}

static struct task_struct *qi_pcpu_get_owner(struct percpu_rw_semaphore *sem,
					     bool *from_oem, u64 *out_packed)
{
	struct task_struct *owner = NULL;
	u64 packed;

	*from_oem = false;
	*out_packed = 0ULL;

	rcu_read_lock();
	owner = READ_ONCE(sem->writer.task);
	if (owner && qi_try_get_task(owner)) {
		rcu_read_unlock();
		return owner;
	}
	owner = NULL;
	if (atomic_read(&sem->block) != 0) {
		packed = READ_ONCE(sem->android_oem_data1);
		if ((u32)packed == (u32)(uintptr_t)sem) {
			pid_t pid = (pid_t)(u32)(packed >> 32);

			if (pid > 0) {
				owner = find_task_by_vpid(pid);
				if (owner && !qi_try_get_task(owner))
					owner = NULL;
				else if (owner) {
					*from_oem = true;
					*out_packed = packed;
				}
			}
		}
	}
	rcu_read_unlock();
	return owner;
}

static int do_percpu_rwsem_qos_inherit(struct task_struct *from,
				       struct task_struct *to,
				       struct percpu_rw_semaphore *sem)
{
	struct qi_struct *to_qi;
	int ret;

	if (!from || !to || from == to || !sem)
		return -EINVAL;
	to_qi = get_alloc_task_qi(to);
	if (!to_qi)
		return -ENOMEM;

	ret = do_qos_inherit(from, to, sem, QOS_PERCPU_RWSEM);
	trace_qi_percpu_rwsem_inherit(ret, from, to, (unsigned long)sem,
				      (u32)atomic_read(&to_qi->static_qos),
				      (u32)atomic_read(&to_qi->dyn_qos));
	return ret;
}

void iter_percpu_rwsem_qos_inherit(struct task_struct *task,
				   void *lock_or_binder)
{
	struct percpu_rw_semaphore *sem = lock_or_binder;
	struct task_struct *owner = NULL;
	struct qi_task_vd *vd;
	unsigned long flags;
	bool from_oem = false;
	bool did_inherit = false;
	u64 packed = 0ULL;
	int ret = -EINVAL;

	if (!task || !sem)
		return;
	if (!(READ_ONCE(task->__state) &
	      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)))
		return;
	vd = task_to_qi_vd(task);

	if (!spin_trylock_irqsave(&sem->waiters.lock, flags))
		return;
	owner = qi_pcpu_get_owner(sem, &from_oem, &packed);
	if (owner && owner != task && owner != current) {
		qi_iter_ptrs_push(sem);
		ret = do_percpu_rwsem_qos_inherit(task, owner, sem);
		did_inherit = true;
	}
	spin_unlock_irqrestore(&sem->waiters.lock, flags);

	if (!did_inherit)
		goto out_put;

	trace_qi_iter_percpu_rwsem_inherit(task, owner, (unsigned long)sem);
	if (ret == 0) {
		bool owner_gone = from_oem
			? (atomic_read(&sem->block) == 0 ||
			   READ_ONCE(sem->android_oem_data1) != packed)
			: (atomic_read(&sem->block) == 0 &&
			   READ_ONCE(sem->writer.task) == NULL);

		if (!(READ_ONCE(task->__state) &
		      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)) ||
		    (vd && READ_ONCE(vd->dep_lock) != sem) || owner_gone) {
			struct qi_struct *oqi = get_task_qi(owner);

			if (oqi) {
				int uret = undo_qos_inherit(owner, oqi, sem,
							    QOS_PERCPU_RWSEM);

				trace_qi_percpu_rwsem_uninherit(
					uret, owner,
					(u32)atomic_read(&oqi->static_qos),
					(u32)atomic_read(&oqi->dyn_qos),
					(unsigned long)sem);
			}
		} else {
			iter_qos_inherit(owner, sem);
		}
	}

out_put:
	qi_put_task(owner);
}

static void qi_vh_percpu_rwsem_init(void *data,
				    struct percpu_rw_semaphore *sem)
{
	(void)data;
	if (!sem)
		return;
	WRITE_ONCE(sem->android_oem_data1, 0ULL);
}

static void qi_vh_pcpu_rwsem_lock_acquired(void *data,
					   struct percpu_rw_semaphore *sem)
{
	(void)data;
	if (!sem)
		return;
	qi_clear_task_dep_match(current, sem, QOS_PERCPU_RWSEM);
	if (atomic_read(&sem->block) != 0)
		WRITE_ONCE(sem->android_oem_data1,
			   qi_pcpu_pack_owner(current->pid, sem));
}

static void qi_vh_pcpu_rwsem_lock_released(void *data,
					   struct percpu_rw_semaphore *sem)
{
	struct qi_struct *qi;
	u64 mine;
	int ret;

	(void)data;
	if (!sem)
		return;
	qi_clear_task_dep_match(current, sem, QOS_PERCPU_RWSEM);
	/* Only clear our own packed owner tag (avoid clobbering a new writer). */
	mine = qi_pcpu_pack_owner(current->pid, sem);
	(void)cmpxchg(&sem->android_oem_data1, mine, 0ULL);
	qi = get_task_qi(current);
	if (!qi || !(atomic_read(&qi->flag) & (int)BIT(QOS_PERCPU_RWSEM)))
		return;
	ret = undo_qos_inherit(current, qi, sem, QOS_PERCPU_RWSEM);
	trace_qi_percpu_rwsem_uninherit(ret, current,
					(u32)atomic_read(&qi->static_qos),
					(u32)atomic_read(&qi->dyn_qos),
					(unsigned long)sem);
}

static void qi_vh_percpu_rwsem_wq_add(void *data,
				      struct percpu_rw_semaphore *sem,
				      bool reader)
{
	struct task_struct *owner = NULL;
	struct wait_queue_entry *self_wq, *pos;
	bool first_writer_iter = false;
	bool from_oem = false;
	u64 packed = 0ULL;
	int ret;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_PERCPU_RWSEM) || !sem)
		return;

	qi_set_task_dep(current, sem, QOS_PERCPU_RWSEM, -1);

	if (!is_qos_task(current))
		return;

	qi_iter_ptrs_start(sem);
	owner = qi_pcpu_get_owner(sem, &from_oem, &packed);
	if (owner && owner != current) {
		ret = do_percpu_rwsem_qos_inherit(current, owner, sem);
		if (ret == 0) {
			bool owner_gone = from_oem
				? (atomic_read(&sem->block) == 0 ||
				   READ_ONCE(sem->android_oem_data1) != packed)
				: (atomic_read(&sem->block) == 0 &&
				   READ_ONCE(sem->writer.task) == NULL);

			if (owner_gone) {
				struct qi_struct *oqi = get_task_qi(owner);

				if (oqi) {
					int uret = undo_qos_inherit(
						owner, oqi, sem,
						QOS_PERCPU_RWSEM);
					trace_qi_percpu_rwsem_uninherit(
						uret, owner,
						(u32)atomic_read(&oqi->static_qos),
						(u32)atomic_read(&oqi->dyn_qos),
						(unsigned long)sem);
				}
			} else {
				iter_qos_inherit(owner, sem);
			}
		}
	}
	qi_put_task(owner);
	qi_iter_ptrs_end();

	if (!is_qi_feat_enabled(QI_FEAT_PERCPU_RWSEM_JUMP) ||
	    list_empty(&sem->waiters.head))
		return;

	self_wq = list_last_entry(&sem->waiters.head,
				  struct wait_queue_entry, entry);
	if (self_wq->private != current)
		return;

	if (reader) {
		/*
		 * Match OS4.0.5.0: readers never jump the wait queue; boost
		 * contiguous leading writers and stop at the first reader with
		 * a fresh iter_ptrs stack for the first writer.
		 */
		list_for_each_entry(pos, &sem->waiters.head, entry) {
			struct task_struct *pt;
			bool pos_reader;

			if (pos == self_wq)
				break;
			pos_reader = (pos->flags & QI_WQ_FLAG_READER) != 0U;
			if (pos_reader)
				break;
			pt = pos->private;
			if (pt && pt != current && qi_try_get_task(pt)) {
				ret = do_percpu_rwsem_qos_inherit(
					current, pt, sem);
				if (!first_writer_iter && ret == 0) {
					first_writer_iter = true;
					qi_iter_ptrs_start(sem);
					iter_qos_inherit(pt, sem);
					qi_iter_ptrs_end();
				}
				qi_put_task(pt);
			}
			trace_qi_percpu_rwsem_skip(
				pt ? pt : current, false, is_qos_rt_task(pt));
		}
	} else {
		list_for_each_entry(pos, &sem->waiters.head, entry) {
			struct task_struct *pt;
			bool pos_reader, pos_qos_rt;

			if (pos == self_wq)
				break;
			pt = pos->private;
			pos_reader = (pos->flags & QI_WQ_FLAG_READER) != 0U;
			pos_qos_rt = is_qos_rt_task(pt);
			if (pos_reader || !pos_qos_rt) {
				list_del_init(&self_wq->entry);
				list_add_tail(&self_wq->entry, &pos->entry);
				trace_qi_percpu_rwsem_jump(current,
							   (unsigned long)sem);
				break;
			}
			trace_qi_percpu_rwsem_skip(pt, pos_reader, pos_qos_rt);
		}
	}
}

int qi_vh_percpu_rwsem_register(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_vh_percpu_rwsem_init,
		qi_vh_percpu_rwsem_init, NULL);
	if (ret)
		return ret;
	ret = XRING_VH_REGISTER(android_vh_pcpu_rwsem_lock_acquired,
		qi_vh_pcpu_rwsem_lock_acquired, NULL);
	if (ret)
		goto err_1;
	ret = XRING_VH_REGISTER(android_vh_pcpu_rwsem_lock_released,
		qi_vh_pcpu_rwsem_lock_released, NULL);
	if (ret)
		goto err_2;
	ret = XRING_VH_REGISTER(android_vh_percpu_rwsem_wq_add,
		qi_vh_percpu_rwsem_wq_add, NULL);
	if (ret)
		goto err_3;
	return 0;

err_3:
	XRING_VH_UNREGISTER(android_vh_pcpu_rwsem_lock_released,
		qi_vh_pcpu_rwsem_lock_released, NULL);
err_2:
	XRING_VH_UNREGISTER(android_vh_pcpu_rwsem_lock_acquired,
		qi_vh_pcpu_rwsem_lock_acquired, NULL);
err_1:
	XRING_VH_UNREGISTER(android_vh_percpu_rwsem_init,
		qi_vh_percpu_rwsem_init, NULL);
	return ret;
}

void qi_vh_percpu_rwsem_unregister(void)
{
	XRING_VH_UNREGISTER(android_vh_percpu_rwsem_init,
		qi_vh_percpu_rwsem_init, NULL);
	XRING_VH_UNREGISTER(android_vh_pcpu_rwsem_lock_acquired,
		qi_vh_pcpu_rwsem_lock_acquired, NULL);
	XRING_VH_UNREGISTER(android_vh_pcpu_rwsem_lock_released,
		qi_vh_pcpu_rwsem_lock_released, NULL);
	XRING_VH_UNREGISTER(android_vh_percpu_rwsem_wq_add,
		qi_vh_percpu_rwsem_wq_add, NULL);
}
