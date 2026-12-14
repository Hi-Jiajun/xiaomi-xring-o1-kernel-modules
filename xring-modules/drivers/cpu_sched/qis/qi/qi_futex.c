// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room futex QoS inheritance vendor hooks for os_cpu_qi.ko.
 *
 * Fixes stock bugs:
 *  - Uses unsigned shift (u32)val >> 16 so PID >= 32768 never sign-extends.
 *  - Clears stale futex_val on android_vh_futex_wait_end() across all paths.
 *  - Explicit NULL guards on target_nr / owner_qi / task / lock_tag.
 */
#include "os_cpu_qi.h"
#ifndef OS_CPU_QI_HOST_TEST
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/futex.h>
#endif
#include "trace_os_cpu_qi.h"
#endif

#define QI_FUTEX_TAG_MASK	0xffffU
#define QI_FUTEX_MIN_PACKED	0x10000U

static inline u32 qi_futex_addr_tag(const void __user *uaddr)
{
	return (u32)(((uintptr_t)uaddr >> 2) & QI_FUTEX_TAG_MASK);
}

static inline pid_t qi_futex_owner_pid(u32 packed)
{
	return (pid_t)(packed >> 16);
}

static inline u32 qi_futex_key_tag(union futex_key key)
{
	u32 sum = (u32)key.both.word + key.both.offset;

	return (sum >> 2) & QI_FUTEX_TAG_MASK;
}

static int do_futex_qos_inherit(struct task_struct *from,
				struct task_struct *to,
				unsigned long tag)
{
	struct qi_struct *to_qi;
	int ret;

	if (!from || !to || from == to)
		return -EINVAL;
	to_qi = get_alloc_task_qi(to);
	if (!to_qi)
		return -ENOMEM;

	ret = do_qos_inherit(from, to, (void *)(uintptr_t)tag, QOS_FUTEX);
	trace_qi_futex_inherit(ret, from, to, tag,
			       (u32)atomic_read(&to_qi->static_qos),
			       (u32)atomic_read(&to_qi->dyn_qos));
	return ret;
}

void iter_futex_qos_inherit(struct task_struct *task, void *lock_or_binder)
{
	struct qi_task_vd *vd;
	struct qi_struct *tqi;
	struct task_struct *owner = NULL;
	u32 packed = (u32)(uintptr_t)lock_or_binder;
	unsigned long tag;
	pid_t owner_pid;
	int ret;

	if (!task || packed < QI_FUTEX_MIN_PACKED)
		return;
	if (!(READ_ONCE(task->__state) &
	      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)))
		return;

	vd = task_to_qi_vd(task);
	owner_pid = qi_futex_owner_pid(packed);
	tag = (unsigned long)(packed & QI_FUTEX_TAG_MASK);
	if (owner_pid <= 0 || owner_pid == current->pid)
		return;

	rcu_read_lock();
	owner = find_task_by_vpid(owner_pid);
	if (owner && !qi_try_get_task(owner))
		owner = NULL;
	rcu_read_unlock();
	if (!owner || owner == task || owner == current)
		goto out_put;

	qi_iter_ptrs_push(lock_or_binder);
	ret = do_futex_qos_inherit(task, owner, tag);
	trace_qi_iter_futex_inherit(task, owner, tag);
	if (ret == 0) {
		if (!(READ_ONCE(task->__state) &
		      (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)) ||
		    (vd && READ_ONCE(vd->dep_lock) != lock_or_binder)) {
			struct qi_struct *owner_qi = get_task_qi(owner);

			if (owner_qi) {
				int uret = undo_qos_inherit(
					owner, owner_qi,
					(void *)(uintptr_t)tag, QOS_FUTEX);

				trace_qi_futex_uninherit(
					uret, owner, tag,
					(u32)atomic_read(&owner_qi->static_qos),
					(u32)atomic_read(&owner_qi->dyn_qos));
			}
		} else {
			/* Save packed val so wait_end() undoes on timeout/signal. */
			tqi = get_task_qi(task);
			if (tqi)
				WRITE_ONCE(tqi->futex_val, packed);
			iter_qos_inherit(owner, lock_or_binder);
		}
	}

out_put:
	qi_put_task(owner);
}

static void qi_vh_do_futex(void *data, u32 __user *uaddr, int cmd,
			   unsigned int *flags, u32 __user *uaddr2)
{
	struct qi_struct *qi;
	struct qi_task_vd *vd;
	u32 val = 0;
	int err;

	(void)data;
	(void)uaddr;
	(void)flags;

	if (!uaddr2 || !is_qi_feat_enabled(QI_FEAT_FUTEX))
		return;
	if (cmd != FUTEX_WAIT && cmd != FUTEX_WAIT_BITSET)
		return;

	pagefault_disable();
	err = get_user(val, uaddr2);
	pagefault_enable();
	if (err || val < QI_FUTEX_MIN_PACKED)
		return;

	/*
	 * Match OS4.0.5.0: write qi->futex_val only when current is QoS;
	 * otherwise stage in vd->futex_val so non-QoS wait_end() never steals
	 * another QoS waiter's inherit on the same tag.
	 */
	qi = get_task_qi(current);
	if (qi && is_qos_task(current)) {
		WRITE_ONCE(qi->futex_val, val);
		return;
	}
	if (qi)
		WRITE_ONCE(qi->futex_val, 0U);
	vd = task_to_qi_vd(current);
	if (vd)
		WRITE_ONCE(vd->futex_val, val);
}

static void qi_vh_futex_wait_queue_start(void *data, u32 __user *uaddr,
					 unsigned int flags, u32 bitset)
{
	struct qi_struct *qi;
	struct qi_task_vd *vd;
	struct task_struct *owner = NULL;
	void *packed_ptr;
	u32 val = 0;
	u32 tag;
	pid_t owner_pid;
	bool cur_qos;
	int ret;

	(void)data;
	(void)flags;
	(void)bitset;

	if (!is_qi_feat_enabled(QI_FEAT_FUTEX) || !uaddr)
		return;

	qi = get_task_qi(current);
	vd = task_to_qi_vd(current);
	cur_qos = is_qos_task(current);
	if (cur_qos) {
		if (qi)
			val = READ_ONCE(qi->futex_val);
		if (val == 0U && vd) {
			val = READ_ONCE(vd->futex_val);
			WRITE_ONCE(vd->futex_val, 0U);
			if (val >= QI_FUTEX_MIN_PACKED && qi)
				WRITE_ONCE(qi->futex_val, val);
		}
	} else if (vd) {
		val = READ_ONCE(vd->futex_val);
		WRITE_ONCE(vd->futex_val, 0U);
	}
	if (val < QI_FUTEX_MIN_PACKED)
		return;

	tag = qi_futex_addr_tag(uaddr);
	if ((val & QI_FUTEX_TAG_MASK) != tag) {
		if (cur_qos && qi)
			WRITE_ONCE(qi->futex_val, 0U);
		return;
	}

	owner_pid = qi_futex_owner_pid(val);
	if (owner_pid <= 0) {
		if (cur_qos && qi)
			WRITE_ONCE(qi->futex_val, 0U);
		return;
	}

	/*
	 * Match OS4.0.5.0: store full 32-bit packed (owner_pid << 16 | tag)
	 * (>= 0x10000, always non-NULL even when tag == 0) in dep_lock &
	 * iter_ptrs, while passing low 16-bit tag to do/undo_qos_inherit().
	 */
	packed_ptr = (void *)(uintptr_t)val;
	qi_set_task_dep(current, packed_ptr, QOS_FUTEX, owner_pid);

	if (!cur_qos)
		return;

	rcu_read_lock();
	owner = find_task_by_vpid(owner_pid);
	if (owner && !qi_try_get_task(owner))
		owner = NULL;
	rcu_read_unlock();
	if (!owner || owner == current) {
		if (qi)
			WRITE_ONCE(qi->futex_val, 0U);
		goto out_put;
	}

	qi_iter_ptrs_start(packed_ptr);
	ret = do_futex_qos_inherit(current, owner, (unsigned long)tag);
	if (ret == 0)
		iter_qos_inherit(owner, packed_ptr);
	else if (qi && ret != -EEXIST)
		WRITE_ONCE(qi->futex_val, 0U);
	qi_iter_ptrs_end();

out_put:
	qi_put_task(owner);
}

static void qi_vh_futex_wait_end(void *data, unsigned int flags, u32 bitset)
{
	struct qi_struct *qi;
	struct qi_task_vd *vd;
	struct task_struct *owner = NULL;
	struct qi_struct *owner_qi;
	u32 val = 0;
	u32 tag;
	pid_t owner_pid;
	int ret;

	(void)data;
	(void)flags;
	(void)bitset;

	qi_clear_task_dep(current);

	/*
	 * Undo exclusively from qi->futex_val (set only when this waiter
	 * actually boosted owner), and do NOT require is_qos_task(current)
	 * so waiters whose QoS was lowered while sleeping still release boost.
	 */
	qi = get_task_qi(current);
	if (qi) {
		val = READ_ONCE(qi->futex_val);
		WRITE_ONCE(qi->futex_val, 0U);
	}
	vd = task_to_qi_vd(current);
	if (vd)
		WRITE_ONCE(vd->futex_val, 0U);
	if (val < QI_FUTEX_MIN_PACKED)
		return;

	owner_pid = qi_futex_owner_pid(val);
	tag = val & QI_FUTEX_TAG_MASK;
	if (owner_pid <= 0)
		return;

	rcu_read_lock();
	owner = find_task_by_vpid(owner_pid);
	if (owner && !qi_try_get_task(owner))
		owner = NULL;
	rcu_read_unlock();
	if (!owner)
		return;

	owner_qi = get_task_qi(owner);
	if (owner_qi && (atomic_read(&owner_qi->flag) & (int)BIT(QOS_FUTEX))) {
		ret = undo_qos_inherit(owner, owner_qi,
				       (void *)(uintptr_t)tag, QOS_FUTEX);
		trace_qi_futex_uninherit(ret, owner, (unsigned long)tag,
					 (u32)atomic_read(&owner_qi->static_qos),
					 (u32)atomic_read(&owner_qi->dyn_qos));
	}
	qi_put_task(owner);
}

static void qi_vh_futex_wake_traverse_plist(void *data,
					    struct plist_head *chain,
					    int *target_nr,
					    union futex_key key,
					    u32 bitset)
{
	struct qi_struct *qi;

	(void)data;
	(void)chain;
	(void)bitset;

	if (!target_nr)
		return;
	if (!qi_try_get_task(current)) {
		*target_nr = -1;
		return;
	}
	qi = get_task_qi(current);
	if (qi && (atomic_read(&qi->flag) & (int)BIT(QOS_FUTEX)))
		*target_nr = (int)qi_futex_key_tag(key);
	else
		*target_nr = -1;
	qi_put_task(current);
}

static void qi_vh_futex_wake_up_q(void *data, int nr_wake, int target_nr)
{
	struct qi_struct *qi;
	unsigned long tag;
	int ret;

	(void)data;
	(void)nr_wake;

	if (target_nr == -1)
		return;
	if (!qi_try_get_task(current))
		return;
	qi = get_task_qi(current);
	if (qi && (atomic_read(&qi->flag) & (int)BIT(QOS_FUTEX))) {
		tag = (unsigned long)(u32)target_nr;
		ret = undo_qos_inherit(current, qi, (void *)(uintptr_t)tag,
				       QOS_FUTEX);
		trace_qi_futex_uninherit(ret, current, tag,
					 (u32)atomic_read(&qi->static_qos),
					 (u32)atomic_read(&qi->dyn_qos));
	}
	qi_put_task(current);
}

int qi_vh_futex_register(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_vh_do_futex, qi_vh_do_futex, NULL);
	if (ret)
		return ret;
	ret = XRING_VH_REGISTER(android_vh_futex_wait_queue_start,
		qi_vh_futex_wait_queue_start, NULL);
	if (ret)
		goto err_1;
	ret = XRING_VH_REGISTER(android_vh_futex_wait_end,
		qi_vh_futex_wait_end, NULL);
	if (ret)
		goto err_2;
	ret = XRING_VH_REGISTER(android_vh_futex_wake_traverse_plist,
		qi_vh_futex_wake_traverse_plist, NULL);
	if (ret)
		goto err_3;
	ret = XRING_VH_REGISTER(android_vh_futex_wake_up_q_finish,
		qi_vh_futex_wake_up_q, NULL);
	if (ret)
		goto err_4;
	return 0;

err_4:
	XRING_VH_UNREGISTER(android_vh_futex_wake_traverse_plist,
		qi_vh_futex_wake_traverse_plist, NULL);
err_3:
	XRING_VH_UNREGISTER(android_vh_futex_wait_end, qi_vh_futex_wait_end, NULL);
err_2:
	XRING_VH_UNREGISTER(android_vh_futex_wait_queue_start,
		qi_vh_futex_wait_queue_start, NULL);
err_1:
	XRING_VH_UNREGISTER(android_vh_do_futex, qi_vh_do_futex, NULL);
	return ret;
}

void qi_vh_futex_unregister(void)
{
	XRING_VH_UNREGISTER(android_vh_do_futex, qi_vh_do_futex, NULL);
	XRING_VH_UNREGISTER(android_vh_futex_wait_queue_start,
		qi_vh_futex_wait_queue_start, NULL);
	XRING_VH_UNREGISTER(android_vh_futex_wait_end, qi_vh_futex_wait_end, NULL);
	XRING_VH_UNREGISTER(android_vh_futex_wake_traverse_plist,
		qi_vh_futex_wake_traverse_plist, NULL);
	XRING_VH_UNREGISTER(android_vh_futex_wake_up_q_finish,
		qi_vh_futex_wake_up_q, NULL);
}
