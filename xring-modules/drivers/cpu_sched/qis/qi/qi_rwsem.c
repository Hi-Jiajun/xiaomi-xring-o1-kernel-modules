// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room rw_semaphore QoS inheritance, mmap_lock reader owner tracking,
 * priority queue jumping, handoff tagging, and optimistic reader spinning
 * vendor hooks for os_cpu_qi.ko.
 *
 * Fixes stock bugs:
 *  - Atomic cmpxchg install in alloc_rwsem_reader_info() avoids allocation leak.
 *  - Safe refcount_inc_not_zero() across reader relay and writer owner lookup.
 *  - Explicit NULL guards on waiter/sem/already_on_list/steal/adjustment/rspin.
 *  - Uses raw_spin_trylock_irqsave() in iter_rwsem_qos_inherit() to avoid ABBA.
 */
#ifndef OS_CPU_QI_HOST_TEST
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/dtask.h>
#include <trace/hooks/rwsem.h>
#include <trace/hooks/sched.h>
#else
struct rwsem_waiter;
#endif
#endif

#include "os_cpu_qi.h"
#ifndef OS_CPU_QI_HOST_TEST
#include "trace_os_cpu_qi.h"
#endif

static inline bool qi_is_mmap_lock(struct rw_semaphore *sem)
{
	return READ_ONCE(sem->android_vendor_data1) == (u64)(uintptr_t)sem;
}

static inline struct rwsem_reader_info *
qi_get_reader_info(struct rw_semaphore *sem)
{
	return (struct rwsem_reader_info *)(uintptr_t)
		READ_ONCE(sem->android_oem_data1[0]);
}

static struct rwsem_reader_info *alloc_rwsem_reader_info(struct rw_semaphore *sem)
{
	struct rwsem_reader_info *info;
	u64 prev;

	info = qi_get_reader_info(sem);
	if (info)
		return info;

	info = kzalloc(sizeof(*info), GFP_ATOMIC);
	if (!info)
		return NULL;
	spin_lock_init(&info->lock);

	prev = cmpxchg(&sem->android_oem_data1[0], 0ULL, (u64)(uintptr_t)info);
	if (prev != 0ULL) {
		kfree(info);
		return (struct rwsem_reader_info *)(uintptr_t)prev;
	}
	return info;
}

/* Caller holds info->lock. Consumes picked slot matching OS4.0.5.0. */
static struct task_struct *
qi_pop_next_reader_locked(struct rwsem_reader_info *info,
			  struct task_struct *exclude)
{
	struct task_struct *found = NULL;
	u32 i;

	rcu_read_lock();
	for (i = 0; i < QI_RWSEM_READER_MAX; i++) {
		struct task_struct *r = info->readers[i];

		if (!r || r == exclude)
			continue;
		info->readers[i] = NULL;
		if (info->count > 0)
			info->count--;
		if (qi_try_get_task(r)) {
			found = r;
			break;
		}
	}
	rcu_read_unlock();
	if (info->count == 0)
		info->waiter_task = NULL;
	return found;
}

static int do_rwsem_qos_inherit(struct task_struct *from,
				struct task_struct *to,
				struct rw_semaphore *sem)
{
	struct qi_struct *to_qi;
	int ret;

	if (!from || !to || from == to || !sem)
		return -EINVAL;
	to_qi = get_alloc_task_qi(to);
	if (!to_qi)
		return -ENOMEM;

	ret = do_qos_inherit(from, to, sem, QOS_RWSEM);
	trace_qi_rwsem_inherit(ret, from, to, (unsigned long)sem,
			       (u32)atomic_read(&to_qi->static_qos),
			       (u32)atomic_read(&to_qi->dyn_qos));
	return ret;
}

static void undo_rwsem_qos_inherit(struct task_struct *task,
				   struct rw_semaphore *sem)
{
	struct qi_struct *qi;
	int ret;

	if (!task || !sem)
		return;
	qi = get_task_qi(task);
	if (!qi || !(atomic_read(&qi->flag) & (int)BIT(QOS_RWSEM)))
		return;
	ret = undo_qos_inherit(task, qi, sem, QOS_RWSEM);
	trace_qi_rwsem_uninherit(ret, task,
				 (u32)atomic_read(&qi->static_qos),
				 (u32)atomic_read(&qi->dyn_qos),
				 (unsigned long)sem);
}

static long qi_rwsem_set_flag_bits(struct rw_semaphore *sem, long bits,
				   bool *changed)
{
	long old = atomic_long_read(&sem->count);

	*changed = false;
	while (!(old & bits)) {
		if (atomic_long_try_cmpxchg(&sem->count, &old, old | bits)) {
			*changed = true;
			return old | bits;
		}
	}
	return old;
}

static long qi_rwsem_clear_flag_bits(struct rw_semaphore *sem, long bits,
				     bool *changed)
{
	long old = atomic_long_read(&sem->count);

	*changed = false;
	while (old & bits) {
		if (atomic_long_try_cmpxchg(&sem->count, &old, old & ~bits)) {
			*changed = true;
			return old & ~bits;
		}
	}
	return old;
}

static int rwsem_rspin_on_owner(struct rw_semaphore *sem)
{
	unsigned long owner_val, cur_val;
	struct task_struct *owner, *cur_owner;
	int state;

	owner_val = (unsigned long)atomic_long_read(&sem->owner);
	owner = (struct task_struct *)(owner_val & ~QI_RWSEM_OWNER_FLAGS_MASK);
	if (owner_val & QI_RWSEM_READER_OWNED)
		return QI_RSPIN_OWNER_READER;
	state = owner ? QI_RSPIN_OWNER_WRITER : QI_RSPIN_OWNER_NULL;
	if (state != QI_RSPIN_OWNER_WRITER)
		return state;

	rcu_read_lock();
	for (;;) {
		cur_val = (unsigned long)atomic_long_read(&sem->owner);
		cur_owner = (struct task_struct *)
			    (cur_val & ~QI_RWSEM_OWNER_FLAGS_MASK);
		if (cur_owner != owner ||
		    ((cur_val ^ owner_val) & QI_RWSEM_OWNER_FLAGS_MASK)) {
			rcu_read_unlock();
			if (cur_val & QI_RWSEM_READER_OWNED)
				return QI_RSPIN_OWNER_READER;
			return cur_owner ? QI_RSPIN_OWNER_WRITER
					 : QI_RSPIN_OWNER_NULL;
		}
		if (need_resched() || !READ_ONCE(owner->on_cpu)) {
			rcu_read_unlock();
			return QI_RSPIN_OWNER_STOP;
		}
		cpu_relax();
	}
}

void iter_rwsem_qos_inherit(struct task_struct *task, void *lock_or_binder)
{
	struct rw_semaphore *sem = lock_or_binder;
	struct task_struct *owner = NULL;
	struct qi_task_vd *vd;
	unsigned long owner_val;
	unsigned long flags, iflags;
	bool is_reader_owner = false;
	bool did_inherit = false;
	int ret = -EINVAL;

	if (!task || !sem)
		return;
	if (!(READ_ONCE(task->__state) &
	      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)))
		return;
	vd = task_to_qi_vd(task);

	if (!raw_spin_trylock_irqsave(&sem->wait_lock, flags))
		return;

	owner_val = (unsigned long)atomic_long_read(&sem->owner);
	if (!(owner_val & QI_RWSEM_READER_OWNED)) {
		rcu_read_lock();
		owner = (struct task_struct *)
			(owner_val & ~QI_RWSEM_OWNER_FLAGS_MASK);
		if (owner && !qi_try_get_task(owner))
			owner = NULL;
		rcu_read_unlock();
	} else if (qi_is_mmap_lock(sem)) {
		struct rwsem_reader_info *info = qi_get_reader_info(sem);

		if (info && spin_trylock_irqsave(&info->lock, iflags)) {
			owner = qi_pop_next_reader_locked(info, task);
			spin_unlock_irqrestore(&info->lock, iflags);
			is_reader_owner = (owner != NULL);
		}
	}

	/* Run do_rwsem_qos_inherit() inside wait_lock (matches OS4.0.5.0). */
	if (owner && owner != task && owner != current) {
		qi_iter_ptrs_push(sem);
		ret = do_rwsem_qos_inherit(task, owner, sem);
		did_inherit = true;
	}
	raw_spin_unlock_irqrestore(&sem->wait_lock, flags);

	if (!did_inherit)
		goto out_put;

	trace_qi_iter_rwsem_inherit(task, owner, (unsigned long)sem);
	if (is_reader_owner)
		trace_qi_reader_owner_rwsem_inherit(task, owner,
						    (unsigned long)sem);
	if (ret == 0) {
		if (!(READ_ONCE(task->__state) &
		      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)) ||
		    (vd && READ_ONCE(vd->dep_lock) != sem))
			undo_rwsem_qos_inherit(owner, sem);
		else
			iter_qos_inherit(owner, sem);
	}

out_put:
	qi_put_task(owner);
}

static void qi_vh_alter_rwsem_list_add(void *data,
				       struct rwsem_waiter *waiter_raw,
				       struct rw_semaphore *sem,
				       bool *already_on_list)
{
	struct qi_rwsem_waiter_view *waiter =
		(struct qi_rwsem_waiter_view *)waiter_raw;
	struct qi_rwsem_waiter_view *pos, *first;
	struct task_struct *wtask;
	struct task_struct *owner = NULL;
	struct qi_task_vd *vd;
	unsigned long owner_val, cur_owner_val, info_flags;
	bool is_reader;
	bool first_writer_iter = false;
	bool changed = false;
	int ret;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_RWSEM_INHERIT))
		return;
	if (!waiter || !sem || !already_on_list || !waiter->task)
		return;

	wtask = waiter->task;
	qi_set_task_dep(wtask, sem, QOS_RWSEM, -1);

	if (!is_qos_task(wtask))
		return;

	is_reader = (waiter->type == QI_RWSEM_WAITING_FOR_READ);
	vd = task_to_qi_vd(wtask);

	if (is_reader && is_qi_feat_enabled(QI_FEAT_LOCK_OPT)) {
		if (list_empty(&sem->wait_list)) {
			long cnt = qi_rwsem_set_flag_bits(
				sem, (long)QI_RWSEM_FLAG_HANDOFF, &changed);

			if (changed) {
				waiter->handoff_set = true;
				if (vd)
					vd->blocked |=
						QI_BLOCKED_RWSEM_HANDOFF_BIT;
				trace_qos_rwsem_wait(true, wtask->pid,
						     (u64)cnt);
			}
		} else {
			first = list_first_entry(&sem->wait_list,
						 struct qi_rwsem_waiter_view,
						 list);
			if (first->type == QI_RWSEM_WAITING_FOR_READ) {
				long cnt = qi_rwsem_set_flag_bits(
					sem, (long)QI_RWSEM_FLAG_HANDOFF,
					&changed);

				if (changed) {
					struct qi_task_vd *fvd =
						task_to_qi_vd(first->task);

					first->handoff_set = true;
					if (fvd)
						fvd->blocked |=
							QI_BLOCKED_RWSEM_HANDOFF_BIT;
					trace_qos_rwsem_wait(
						true,
						first->task ? first->task->pid
							    : wtask->pid,
						(u64)cnt);
				}
			}
		}
	}

	qi_iter_ptrs_start(sem);
	owner_val = (unsigned long)atomic_long_read(&sem->owner);
	if (!(owner_val & QI_RWSEM_READER_OWNED)) {
		rcu_read_lock();
		owner = (struct task_struct *)
			(owner_val & ~QI_RWSEM_OWNER_FLAGS_MASK);
		if (owner && !qi_try_get_task(owner))
			owner = NULL;
		rcu_read_unlock();
		if (owner && owner != wtask) {
			ret = do_rwsem_qos_inherit(wtask, owner, sem);
			if (ret == 0) {
				cur_owner_val = (unsigned long)
					atomic_long_read(&sem->owner);
				if ((cur_owner_val & QI_RWSEM_READER_OWNED) ||
				    (struct task_struct *)
				    (cur_owner_val & ~QI_RWSEM_OWNER_FLAGS_MASK) !=
				    owner)
					undo_rwsem_qos_inherit(owner, sem);
				else
					iter_qos_inherit(owner, sem);
			}
		}
		qi_put_task(owner);
	} else if (!is_reader && qi_is_mmap_lock(sem)) {
		struct rwsem_reader_info *info = alloc_rwsem_reader_info(sem);

		if (info) {
			spin_lock_irqsave(&info->lock, info_flags);
			info->waiter_task = wtask;
			owner = qi_pop_next_reader_locked(info, wtask);
			spin_unlock_irqrestore(&info->lock, info_flags);
			if (owner) {
				ret = do_rwsem_qos_inherit(wtask, owner, sem);
				trace_qi_reader_owner_rwsem_inherit(
					wtask, owner, (unsigned long)sem);
				if (ret == 0)
					iter_qos_inherit(owner, sem);
				qi_put_task(owner);
			}
		}
	}
	qi_iter_ptrs_end();

	if (!is_qi_feat_enabled(QI_FEAT_RWSEM_JUMP) ||
	    list_empty(&sem->wait_list))
		return;

	first = list_first_entry(&sem->wait_list,
				 struct qi_rwsem_waiter_view, list);
	if (is_reader) {
		/*
		 * Match OS4.0.5.0: readers never jump the wait queue. If the
		 * head is a writer, boost contiguous leading writers and stop
		 * at the first reader, using a fresh iter_ptrs stack for the
		 * first writer.
		 */
		if (first->type == QI_RWSEM_WAITING_FOR_READ)
			return;
		list_for_each_entry(pos, &sem->wait_list, list) {
			struct task_struct *pt;

			if (pos->type != QI_RWSEM_WAITING_FOR_WRITE)
				break;
			pt = pos->task;
			if (pt && pt != wtask && qi_try_get_task(pt)) {
				ret = do_rwsem_qos_inherit(wtask, pt, sem);
				if (!first_writer_iter && ret == 0) {
					first_writer_iter = true;
					qi_iter_ptrs_start(sem);
					iter_qos_inherit(pt, sem);
					qi_iter_ptrs_end();
				}
				qi_put_task(pt);
			}
			trace_qi_rwsem_skip(pos->task ? pos->task : wtask,
					    false, is_qos_rt_task(pos->task));
		}
	} else {
		list_for_each_entry(pos, &sem->wait_list, list) {
			bool pos_reader =
				(pos->type == QI_RWSEM_WAITING_FOR_READ);
			bool pos_qos_rt = is_qos_rt_task(pos->task);

			if (pos_reader || !pos_qos_rt) {
				list_add_tail(&waiter->list, &pos->list);
				if (pos == first && pos->handoff_set) {
					struct qi_task_vd *pvd =
						task_to_qi_vd(pos->task);

					waiter->handoff_set = true;
					pos->handoff_set = false;
					if (pvd)
						pvd->blocked &=
							(u8)~QI_BLOCKED_RWSEM_HANDOFF_BIT;
				}
				*already_on_list = true;
				trace_qi_rwsem_jump(wtask, (unsigned long)sem);
				break;
			}
			trace_qi_rwsem_skip(pos->task, pos_reader, pos_qos_rt);
		}
	}
}

static void qi_vh_clear_rwsem_writer_owned(void *data, struct rw_semaphore *sem)
{
	(void)data;
	undo_rwsem_qos_inherit(current, sem);
}

static void qi_vh_clear_rwsem_reader_owned(void *data, struct rw_semaphore *sem)
{
	struct rwsem_reader_info *info;
	struct task_struct *wtask = NULL;
	struct task_struct *next_r = NULL;
	unsigned long flags;
	u32 i;
	int ret;

	(void)data;
	if (!sem)
		return;
	undo_rwsem_qos_inherit(current, sem);

	if (!qi_is_mmap_lock(sem))
		return;
	info = qi_get_reader_info(sem);
	if (!info)
		return;

	spin_lock_irqsave(&info->lock, flags);
	for (i = 0; i < QI_RWSEM_READER_MAX; i++) {
		if (info->readers[i] == current) {
			info->readers[i] = NULL;
			if (info->count > 0)
				info->count--;
			break;
		}
	}
	if (info->count == 0) {
		info->waiter_task = NULL;
	} else if (info->waiter_task) {
		rcu_read_lock();
		if (qi_try_get_task(info->waiter_task))
			wtask = info->waiter_task;
		rcu_read_unlock();
		if (!wtask || READ_ONCE(wtask->exit_state) != 0 ||
		    !(READ_ONCE(wtask->__state) &
		      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)) ||
		    !is_qos_task(wtask)) {
			info->waiter_task = NULL;
			for (i = 0; i < QI_RWSEM_READER_MAX; i++)
				info->readers[i] = NULL;
			info->count = 0;
		} else if (is_qi_feat_enabled(QI_FEAT_RWSEM_INHERIT)) {
			next_r = qi_pop_next_reader_locked(info, wtask);
		}
	}
	spin_unlock_irqrestore(&info->lock, flags);

	if (wtask && next_r) {
		qi_iter_ptrs_start(sem);
		ret = do_rwsem_qos_inherit(wtask, next_r, sem);
		trace_qi_reader_owner_rwsem_inherit(wtask, next_r,
						    (unsigned long)sem);
		if (ret == 0)
			iter_qos_inherit(next_r, sem);
		qi_iter_ptrs_end();
	}

	qi_put_task(next_r);
	qi_put_task(wtask);
}

static void qi_vh_rwsem_direct_rsteal(void *data, struct rw_semaphore *sem,
				      bool *steal)
{
	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_LOCK_OPT))
		return;
	if (!sem || !steal)
		return;
	if (atomic_read(&sem->osq.tail) != 0)
		*steal = false;
}

static void qi_vh_rwsem_opt_rspin(void *data, struct rw_semaphore *sem,
				  long *adjustment, bool *rspin)
{
	unsigned long owner_val;
	struct task_struct *owner;
	u64 start = 0;
	int state = 0;
	bool taken = false;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_LOCK_OPT))
		return;
	if (!sem || !adjustment || !rspin)
		return;

	*rspin = false;
	if (!is_qos_task(current) || need_resched())
		return;

	rcu_read_lock();
	owner_val = (unsigned long)atomic_long_read(&sem->owner);
	owner = (struct task_struct *)(owner_val & ~QI_RWSEM_OWNER_FLAGS_MASK);
	if (owner && !(owner_val & QI_RWSEM_READER_OWNED) &&
	    !READ_ONCE(owner->on_cpu)) {
		rcu_read_unlock();
		return;
	}
	rcu_read_unlock();

	atomic_long_sub((long)QI_RWSEM_READER_BIAS, &sem->count);
	if (!osq_lock(&sem->osq)) {
		atomic_long_add((long)QI_RWSEM_READER_BIAS, &sem->count);
		return;
	}

	if (trace_qos_rwsem_opt_rspin_enabled())
		start = sched_clock();

	for (;;) {
		state = rwsem_rspin_on_owner(sem);
		if (!(state & 0x07))
			break;
		if (!(atomic_long_read(&sem->count) &
		      (long)QI_RWSEM_WRITER_LOCKED)) {
			long prev = atomic_long_fetch_add_acquire(
				(long)QI_RWSEM_READER_BIAS, &sem->count);

			if (!(prev & (long)QI_RWSEM_WRITER_LOCKED)) {
				unsigned long old_own =
					(unsigned long)atomic_long_read(
						&sem->owner);
				unsigned long new_own =
					(unsigned long)current |
					(old_own & QI_RWSEM_NONSPINNABLE) |
					QI_RWSEM_READER_OWNED;

				atomic_long_set(&sem->owner, (long)new_own);
				taken = true;
				break;
			}
			atomic_long_sub((long)QI_RWSEM_READER_BIAS, &sem->count);
		}
		if (state != QI_RSPIN_OWNER_WRITER && need_resched())
			break;
		cpu_relax();
	}

	osq_unlock(&sem->osq);
	trace_qos_rwsem_opt_rspin(current->pid, start, state, taken);

	if (taken) {
		*adjustment = 0;
		*rspin = true;
	} else {
		atomic_long_add((long)QI_RWSEM_READER_BIAS, &sem->count);
	}
}

static void qi_vh_rwsem_write_wait_finish(void *data, struct rw_semaphore *sem)
{
	struct rwsem_reader_info *info;
	unsigned long owner_val, flags;
	struct task_struct *owner;
	u32 i;

	(void)data;
	qi_clear_task_dep(current);
	if (!sem)
		return;

	owner_val = (unsigned long)atomic_long_read(&sem->owner);
	owner = (owner_val & QI_RWSEM_READER_OWNED)
			? NULL
			: (struct task_struct *)
			  (owner_val & ~QI_RWSEM_OWNER_FLAGS_MASK);
	if (owner != current) {
		/* Undo QoS inherited while queued if down_write_killable aborted. */
		undo_rwsem_qos_inherit(current, sem);
		if (qi_is_mmap_lock(sem)) {
			info = qi_get_reader_info(sem);
			if (info) {
				spin_lock_irqsave(&info->lock, flags);
				if (info->waiter_task == current)
					info->waiter_task = NULL;
				spin_unlock_irqrestore(&info->lock, flags);
			}
		}
	} else if (qi_is_mmap_lock(sem)) {
		info = qi_get_reader_info(sem);
		if (info) {
			spin_lock_irqsave(&info->lock, flags);
			info->waiter_task = NULL;
			for (i = 0; i < QI_RWSEM_READER_MAX; i++)
				info->readers[i] = NULL;
			info->count = 0;
			spin_unlock_irqrestore(&info->lock, flags);
		}
	}
}

static void qi_vh_rwsem_read_wait_finish(void *data, struct rw_semaphore *sem)
{
	struct qi_task_vd *vd;
	bool changed = false;
	long cnt;

	(void)data;
	qi_clear_task_dep(current);
	if (!sem)
		return;

	undo_rwsem_qos_inherit(current, sem);

	vd = task_to_qi_vd(current);
	if (vd && (vd->blocked & QI_BLOCKED_RWSEM_HANDOFF_BIT)) {
		vd->blocked &= (u8)~QI_BLOCKED_RWSEM_HANDOFF_BIT;
		cnt = qi_rwsem_clear_flag_bits(sem,
					       (long)QI_RWSEM_FLAG_HANDOFF,
					       &changed);
		if (changed)
			trace_qos_rwsem_wait(false, current->pid, (u64)cnt);
	}
}

static void qi_vh_rwsem_lock_acquired(void *data, struct rw_semaphore *sem)
{
	struct rwsem_reader_info *info;
	unsigned long flags;
	u32 i;
	int empty_slot = -1;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_RWSEM_INHERIT) || !sem)
		return;
	if (!qi_is_mmap_lock(sem))
		return;

	if (atomic_long_read(&sem->count) & (long)QI_RWSEM_WRITER_LOCKED) {
		info = qi_get_reader_info(sem);
		if (!info)
			return;
		spin_lock_irqsave(&info->lock, flags);
		info->waiter_task = NULL;
		for (i = 0; i < QI_RWSEM_READER_MAX; i++)
			info->readers[i] = NULL;
		info->count = 0;
		spin_unlock_irqrestore(&info->lock, flags);
		return;
	}

	info = alloc_rwsem_reader_info(sem);
	if (!info)
		return;

	spin_lock_irqsave(&info->lock, flags);
	if (current != info->waiter_task && info->count < QI_RWSEM_READER_MAX) {
		for (i = 0; i < QI_RWSEM_READER_MAX; i++) {
			if (info->readers[i] == current) {
				empty_slot = -1;
				break;
			}
			if (empty_slot < 0 && info->readers[i] == NULL)
				empty_slot = (int)i;
		}
		if (empty_slot >= 0) {
			info->readers[empty_slot] = current;
			info->count++;
		}
	}
	spin_unlock_irqrestore(&info->lock, flags);
}

static void qi_vh_mmap_lock_init(void *data, struct rw_semaphore *sem)
{
	(void)data;
	if (!sem)
		return;
	WRITE_ONCE(sem->android_vendor_data1, (u64)(uintptr_t)sem);
	WRITE_ONCE(sem->android_oem_data1[0], 0ULL);
}

static void qi_vh_mmap_lock_free(void *data, struct rw_semaphore *sem)
{
	struct rwsem_reader_info *info;

	(void)data;
	if (!sem)
		return;
	WRITE_ONCE(sem->android_vendor_data1, 0ULL);
	info = (struct rwsem_reader_info *)(uintptr_t)
		xchg(&sem->android_oem_data1[0], 0ULL);
	kfree(info);
}

static void qi_vh_rwsem_init(void *data, struct rw_semaphore *sem)
{
	(void)data;
	if (!sem)
		return;
	WRITE_ONCE(sem->android_vendor_data1, 0ULL);
	WRITE_ONCE(sem->android_oem_data1[0], 0ULL);
}

int qi_vh_rwsem_register(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_vh_alter_rwsem_list_add,
		qi_vh_alter_rwsem_list_add, NULL);
	if (ret)
		return ret;
	ret = XRING_VH_REGISTER(android_vh_clear_rwsem_writer_owned,
		qi_vh_clear_rwsem_writer_owned, NULL);
	if (ret)
		goto err_1;
	ret = XRING_VH_REGISTER(android_vh_clear_rwsem_reader_owned,
		qi_vh_clear_rwsem_reader_owned, NULL);
	if (ret)
		goto err_2;
	ret = XRING_VH_REGISTER(android_vh_rwsem_direct_rsteal,
		qi_vh_rwsem_direct_rsteal, NULL);
	if (ret)
		goto err_3;
	ret = XRING_VH_REGISTER(android_vh_rwsem_optimistic_rspin,
		qi_vh_rwsem_opt_rspin, NULL);
	if (ret)
		goto err_4;
	ret = XRING_VH_REGISTER(android_vh_rwsem_write_wait_finish,
		qi_vh_rwsem_write_wait_finish, NULL);
	if (ret)
		goto err_5;
	ret = XRING_VH_REGISTER(android_vh_rwsem_read_wait_finish,
		qi_vh_rwsem_read_wait_finish, NULL);
	if (ret)
		goto err_6;
	ret = XRING_VH_REGISTER(android_vh_rwsem_lock_acquired,
		qi_vh_rwsem_lock_acquired, NULL);
	if (ret)
		goto err_7;
	ret = XRING_VH_REGISTER(android_vh_mmap_lock_init,
		qi_vh_mmap_lock_init, NULL);
	if (ret)
		goto err_8;
	ret = XRING_VH_REGISTER(android_vh_mmap_lock_free,
		qi_vh_mmap_lock_free, NULL);
	if (ret)
		goto err_9;
	ret = XRING_VH_REGISTER(android_vh_rwsem_init,
		qi_vh_rwsem_init, NULL);
	if (ret)
		goto err_10;
	return 0;

err_10:
	XRING_VH_UNREGISTER(android_vh_mmap_lock_free, qi_vh_mmap_lock_free, NULL);
err_9:
	XRING_VH_UNREGISTER(android_vh_mmap_lock_init, qi_vh_mmap_lock_init, NULL);
err_8:
	XRING_VH_UNREGISTER(android_vh_rwsem_lock_acquired,
		qi_vh_rwsem_lock_acquired, NULL);
err_7:
	XRING_VH_UNREGISTER(android_vh_rwsem_read_wait_finish,
		qi_vh_rwsem_read_wait_finish, NULL);
err_6:
	XRING_VH_UNREGISTER(android_vh_rwsem_write_wait_finish,
		qi_vh_rwsem_write_wait_finish, NULL);
err_5:
	XRING_VH_UNREGISTER(android_vh_rwsem_optimistic_rspin,
		qi_vh_rwsem_opt_rspin, NULL);
err_4:
	XRING_VH_UNREGISTER(android_vh_rwsem_direct_rsteal,
		qi_vh_rwsem_direct_rsteal, NULL);
err_3:
	XRING_VH_UNREGISTER(android_vh_clear_rwsem_reader_owned,
		qi_vh_clear_rwsem_reader_owned, NULL);
err_2:
	XRING_VH_UNREGISTER(android_vh_clear_rwsem_writer_owned,
		qi_vh_clear_rwsem_writer_owned, NULL);
err_1:
	XRING_VH_UNREGISTER(android_vh_alter_rwsem_list_add,
		qi_vh_alter_rwsem_list_add, NULL);
	return ret;
}

void qi_vh_rwsem_unregister(void)
{
	XRING_VH_UNREGISTER(android_vh_alter_rwsem_list_add,
		qi_vh_alter_rwsem_list_add, NULL);
	XRING_VH_UNREGISTER(android_vh_clear_rwsem_writer_owned,
		qi_vh_clear_rwsem_writer_owned, NULL);
	XRING_VH_UNREGISTER(android_vh_clear_rwsem_reader_owned,
		qi_vh_clear_rwsem_reader_owned, NULL);
	XRING_VH_UNREGISTER(android_vh_rwsem_direct_rsteal,
		qi_vh_rwsem_direct_rsteal, NULL);
	XRING_VH_UNREGISTER(android_vh_rwsem_optimistic_rspin,
		qi_vh_rwsem_opt_rspin, NULL);
	XRING_VH_UNREGISTER(android_vh_rwsem_write_wait_finish,
		qi_vh_rwsem_write_wait_finish, NULL);
	XRING_VH_UNREGISTER(android_vh_rwsem_read_wait_finish,
		qi_vh_rwsem_read_wait_finish, NULL);
	XRING_VH_UNREGISTER(android_vh_rwsem_lock_acquired,
		qi_vh_rwsem_lock_acquired, NULL);
	XRING_VH_UNREGISTER(android_vh_mmap_lock_init, qi_vh_mmap_lock_init, NULL);
	XRING_VH_UNREGISTER(android_vh_mmap_lock_free, qi_vh_mmap_lock_free, NULL);
	XRING_VH_UNREGISTER(android_vh_rwsem_init, qi_vh_rwsem_init, NULL);
}
