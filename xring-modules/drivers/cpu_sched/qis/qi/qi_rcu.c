// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room synchronize_rcu / RCU boost QoS inheritance vendor hooks
 * for os_cpu_qi.ko.
 *
 * Fixes stock bugs:
 *  - Unsigned modular indices bounded < QI_RCU_WAIT_MAX (eliminates all 3
 *    stock UBSAN brk #0x5512 traps without disabling UBSAN).
 *  - Fixed wrap-around when g_rcu_head == 0 in sync_rcu_wait_end() (wraps to 9
 *    instead of writing -1 into g_rcu_head).
 *  - Holds task_struct references inside ring slots and drops g_rcu_lock
 *    before calling do_qos_inherit() / iter_qos_inherit() / qi_put_task().
 */
#ifndef OS_CPU_QI_HOST_TEST
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/rcu.h>
#endif
#endif

#include "os_cpu_qi.h"
#ifndef OS_CPU_QI_HOST_TEST
#include "trace_os_cpu_qi.h"
#endif

static struct task_struct *g_rcu_waiters[QI_RCU_WAIT_MAX];
static unsigned int g_rcu_head;
static unsigned int g_rcu_count;
static DEFINE_SPINLOCK(g_rcu_lock);

static inline unsigned int qi_rcu_prev_idx(unsigned int idx)
{
	return (idx + QI_RCU_WAIT_MAX - 1U) % QI_RCU_WAIT_MAX;
}

static inline unsigned int qi_rcu_next_idx(unsigned int idx)
{
	return (idx + 1U) % QI_RCU_WAIT_MAX;
}

#ifdef OS_CPU_QI_HOST_TEST
void qi_rcu_drain_all(void)
{
	struct task_struct *to_put[QI_RCU_WAIT_MAX];
	unsigned long flags;
	unsigned int i;

	spin_lock_irqsave(&g_rcu_lock, flags);
	for (i = 0; i < QI_RCU_WAIT_MAX; i++) {
		to_put[i] = g_rcu_waiters[i];
		g_rcu_waiters[i] = NULL;
	}
	g_rcu_head = 0;
	g_rcu_count = 0;
	spin_unlock_irqrestore(&g_rcu_lock, flags);

	for (i = 0; i < QI_RCU_WAIT_MAX; i++)
		qi_put_task(to_put[i]);
}
#endif

static void qi_vh_sync_rcu_wait_start(void *data, struct task_struct *self)
{
	struct task_struct *evicted = NULL;
	unsigned long flags;
	unsigned int slot, i;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_RCU) || !self)
		return;
	if (!is_qos_task(self))
		return;
	if (!qi_try_get_task(self))
		return;

	spin_lock_irqsave(&g_rcu_lock, flags);
	slot = g_rcu_head % QI_RCU_WAIT_MAX;
	for (i = 0; i < QI_RCU_WAIT_MAX; i++) {
		if (i == slot) {
			evicted = g_rcu_waiters[i];
			g_rcu_waiters[i] = self;
			break;
		}
	}
	g_rcu_head = qi_rcu_next_idx(slot);
	if (!evicted && g_rcu_count < QI_RCU_WAIT_MAX)
		g_rcu_count++;
	spin_unlock_irqrestore(&g_rcu_lock, flags);

	qi_put_task(evicted);
}

/* Caller holds g_rcu_lock. Rewind g_rcu_head over trailing NULL holes only. */
static void qi_rcu_rewind_null_tail_locked(void)
{
	unsigned int step, i;

	for (step = 0; step < QI_RCU_WAIT_MAX; step++) {
		unsigned int prev;
		bool is_null = false;

		if (g_rcu_count == 0U)
			break;
		prev = qi_rcu_prev_idx(g_rcu_head % QI_RCU_WAIT_MAX);
		for (i = 0; i < QI_RCU_WAIT_MAX; i++) {
			if (i == prev) {
				is_null = (g_rcu_waiters[i] == NULL);
				break;
			}
		}
		if (!is_null)
			break;
		g_rcu_head = prev;
	}
}

static void qi_vh_sync_rcu_wait_end(void *data, struct task_struct *self)
{
	struct task_struct *removed = NULL;
	unsigned long flags;
	unsigned int prev, k;

	(void)data;
	if (!self)
		return;

	spin_lock_irqsave(&g_rcu_lock, flags);
	if (g_rcu_count == 0U) {
		spin_unlock_irqrestore(&g_rcu_lock, flags);
		return;
	}

	prev = qi_rcu_prev_idx(g_rcu_head % QI_RCU_WAIT_MAX);
	for (k = QI_RCU_WAIT_MAX; k > 0U; k--) {
		unsigned int i = k - 1U;

		if (i <= prev && g_rcu_waiters[i] == self) {
			removed = g_rcu_waiters[i];
			g_rcu_waiters[i] = NULL;
			if (g_rcu_count > 0U)
				g_rcu_count--;
			if (i == prev) {
				g_rcu_head = prev;
				qi_rcu_rewind_null_tail_locked();
			}
			break;
		}
	}
	if (!removed) {
		for (k = QI_RCU_WAIT_MAX; k > 0U; k--) {
			unsigned int i = k - 1U;

			if (i > prev && g_rcu_waiters[i] == self) {
				removed = g_rcu_waiters[i];
				g_rcu_waiters[i] = NULL;
				if (g_rcu_count > 0U)
					g_rcu_count--;
				break;
			}
		}
	}
	spin_unlock_irqrestore(&g_rcu_lock, flags);

	qi_put_task(removed);
}

static void qi_vh_rcu_boost_start(void *data, struct rt_mutex *mtx,
				  struct task_struct *t)
{
	struct task_struct *waiter = NULL;
	struct task_struct *evicted[QI_RCU_WAIT_MAX];
	struct qi_struct *to_qi;
	unsigned long flags;
	unsigned int step, i;
	int ret;

	(void)data;
	if (!is_qi_feat_enabled(QI_FEAT_RCU) || !mtx || !t)
		return;

	for (i = 0; i < QI_RCU_WAIT_MAX; i++)
		evicted[i] = NULL;

	/*
	 * Strict invariant: g_rcu_count == number of non-NULL slots in
	 * g_rcu_waiters[]. Skip NULL holes by rewinding g_rcu_head WITHOUT
	 * decrementing g_rcu_count (prevents permanent refcount leaks).
	 */
	spin_lock_irqsave(&g_rcu_lock, flags);
	for (step = 0; step < QI_RCU_WAIT_MAX; step++) {
		unsigned int prev;
		struct task_struct *cand = NULL;

		if (g_rcu_count == 0U)
			break;
		prev = qi_rcu_prev_idx(g_rcu_head % QI_RCU_WAIT_MAX);
		for (i = 0; i < QI_RCU_WAIT_MAX; i++) {
			if (i == prev) {
				cand = g_rcu_waiters[i];
				if (cand && is_qos_task(cand) &&
				    qi_try_get_task(cand)) {
					waiter = cand;
				} else {
					g_rcu_waiters[i] = NULL;
					g_rcu_head = prev;
					if (cand) {
						evicted[step] = cand;
						if (g_rcu_count > 0U)
							g_rcu_count--;
					}
				}
				break;
			}
		}
		if (waiter)
			break;
	}
	spin_unlock_irqrestore(&g_rcu_lock, flags);

	for (i = 0; i < QI_RCU_WAIT_MAX; i++)
		qi_put_task(evicted[i]);
	if (!waiter || waiter == t) {
		qi_put_task(waiter);
		return;
	}

	if (!qi_try_get_task(t)) {
		qi_put_task(waiter);
		return;
	}

	qi_iter_ptrs_start(mtx);
	to_qi = get_alloc_task_qi(t);
	if (to_qi) {
		ret = do_qos_inherit(waiter, t, mtx, QOS_RCU);
		trace_qi_rcu_inherit(ret, waiter, t, (unsigned long)mtx,
				     (u32)atomic_read(&to_qi->static_qos),
				     (u32)atomic_read(&to_qi->dyn_qos));
		if (ret == 0)
			iter_qos_inherit(t, mtx);
	}
	qi_iter_ptrs_end();

	qi_put_task(t);
	qi_put_task(waiter);
}

static void qi_vh_rcu_boost_end(void *data, struct rt_mutex *mtx,
				struct task_struct *t)
{
	struct qi_struct *qi;
	int ret;

	(void)data;
	if (!mtx || !t)
		return;
	qi = get_task_qi(t);
	if (!qi || !(atomic_read(&qi->flag) & (int)BIT(QOS_RCU)))
		return;
	ret = undo_qos_inherit(t, qi, mtx, QOS_RCU);
	trace_qi_rcu_uninherit(ret, t,
			       (u32)atomic_read(&qi->static_qos),
			       (u32)atomic_read(&qi->dyn_qos),
			       (unsigned long)mtx);
}

int qi_vh_rcu_register(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_vh_sync_rcu_wait_start,
		qi_vh_sync_rcu_wait_start, NULL);
	if (ret)
		return ret;
	ret = XRING_VH_REGISTER(android_vh_sync_rcu_wait_end,
		qi_vh_sync_rcu_wait_end, NULL);
	if (ret)
		goto err_1;
	ret = XRING_VH_REGISTER(android_vh_rcu_boost_start,
		qi_vh_rcu_boost_start, NULL);
	if (ret)
		goto err_2;
	ret = XRING_VH_REGISTER(android_vh_rcu_boost_end,
		qi_vh_rcu_boost_end, NULL);
	if (ret)
		goto err_3;
	return 0;

err_3:
	XRING_VH_UNREGISTER(android_vh_rcu_boost_start,
		qi_vh_rcu_boost_start, NULL);
err_2:
	XRING_VH_UNREGISTER(android_vh_sync_rcu_wait_end,
		qi_vh_sync_rcu_wait_end, NULL);
err_1:
	XRING_VH_UNREGISTER(android_vh_sync_rcu_wait_start,
		qi_vh_sync_rcu_wait_start, NULL);
	return ret;
}

void qi_vh_rcu_unregister(void)
{
	XRING_VH_UNREGISTER(android_vh_sync_rcu_wait_start,
		qi_vh_sync_rcu_wait_start, NULL);
	XRING_VH_UNREGISTER(android_vh_sync_rcu_wait_end,
		qi_vh_sync_rcu_wait_end, NULL);
	XRING_VH_UNREGISTER(android_vh_rcu_boost_start,
		qi_vh_rcu_boost_start, NULL);
	XRING_VH_UNREGISTER(android_vh_rcu_boost_end,
		qi_vh_rcu_boost_end, NULL);
}
