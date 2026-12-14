// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room OS-CPU QoS Scheduler driver for XRING O1 (OS4.0.5.0 / Linux 6.18).
 *
 * Implements the qievent notifier state machine (cases 1..7), RT/VIP policy
 * backup and restoration (with clamped sched_priority in [1, 99]), the 4-slot
 * draw RTG manager ({12, 15, 16, 17}), android_vh_binder_preset normalization,
 * and /sys/kernel/qos_sched/{sched_enable,rt_prio} sysfs nodes.
 */

#define pr_fmt(fmt) "qs: " fmt

#ifndef OS_CPU_QS_HOST_TEST
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/preempt.h>
#include <linux/refcount.h>
#include <linux/sched.h>
#include <linux/sched/prio.h>
#include <linux/sched/rt.h>
#include <linux/sched/task.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <drivers/android/binder_internal.h>
#if defined(__has_include) && __has_include("xring_k7_vh_compat.h")
#include "xring_k7_vh_compat.h"
#elif IS_ENABLED(CONFIG_ANDROID_VENDOR_HOOKS)
#define XRING_K7_USE_VENDOR_HOOKS	1
#define XRING_VH_REGISTER(hook, probe, data)	register_trace_##hook((probe), (data))
#define XRING_VH_UNREGISTER(hook, probe, data)	unregister_trace_##hook((probe), (data))
#else
#define XRING_K7_USE_VENDOR_HOOKS	0
#define XRING_VH_REGISTER(hook, probe, data)	((void)(probe), (void)(data), 0)
#define XRING_VH_UNREGISTER(hook, probe, data)	((void)(probe), (void)(data), 0)
#endif
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/binder.h>
#endif

#include "os_cpu_qs.h"

#define CREATE_TRACE_POINTS
#include "trace_os_cpu_qs.h"

_Static_assert(offsetof(struct binder_proc, tsk) == 0x48,
	       "binder_proc.tsk offset must match OS4 ABI (0x48)");
_Static_assert(offsetof(struct binder_proc, default_priority) == 0x1d8,
	       "binder_proc.default_priority offset must match OS4 ABI (0x1d8)");

#define QS_STATIC static
#define QS_NOINLINE noinline
#else /* OS_CPU_QS_HOST_TEST */
#define QS_STATIC
#define QS_NOINLINE
#endif /* !OS_CPU_QS_HOST_TEST */

QS_STATIC struct draw_rtg_slot g_draw_grp[DRAW_RTG_SLOT_NUM];
QS_STATIC u32 g_qs_enable;
QS_STATIC DEFINE_SPINLOCK(g_qs_lock);
QS_STATIC int g_ui_prio = QS_UI_PRIO_DEFAULT;
QS_STATIC int g_render_prio = QS_RENDER_PRIO_DEFAULT;

QS_NOINLINE u32 qs_word_fetch_update(struct qs_struct *qs, u32 clear_mask,
				     u32 set_mask)
{
	u32 old = qs_word_read(qs);

	for (;;) {
		u32 next = (old & ~clear_mask) | set_mask;

		if (next == old)
			return old;
		if (qs_word_try_cmpxchg(qs, &old, next))
			return old;
	}
}

static QS_NOINLINE void qs_backup_rt_if_unset(struct qs_struct *qs,
					      u32 policy, int prio,
					      bool mark_rt)
{
	u32 old = qs_word_read(qs);
	u32 p_bits = (policy & 0xffU) << QS_SHIFT_POLICY_BACKUP;
	u32 r_bits = ((u32)prio & 0xffU) << QS_SHIFT_PRIO_BACKUP;

	for (;;) {
		u32 next;

		if (old & QS_BIT_RT_SCHED)
			return;
		next = (old & ~(QS_MASK_POLICY_BACKUP | QS_MASK_PRIO_BACKUP)) |
		       p_bits | r_bits | (mark_rt ? QS_BIT_RT_SCHED : 0U);
		if (qs_word_try_cmpxchg(qs, &old, next))
			return;
	}
}

static void qs_restore_vip_if_set(struct task_struct *task, struct qs_struct *qs)
{
	u32 old = qs_word_fetch_update(qs, QS_BIT_VIP_SCHED, 0U);

	if (!(old & QS_BIT_VIP_SCHED))
		return;
	/* Defer restore_vip_prio if speedlock still holds an overlapping boost. */
	if (!(old & QS_BIT_SPEEDLOCK))
		restore_vip_prio(task);
	trace_qs_reset_vip_sched(task);
}

static inline bool qs_is_protected_rtg(u32 grp_id)
{
	return grp_id >= QS_RTG_PROTECT_MIN && grp_id <= QS_RTG_PROTECT_MAX;
}

static inline bool qs_is_ui_thread(const struct task_struct *p)
{
	return p->pid == p->tgid;
}

static bool qs_is_render_thread(const struct task_struct *p)
{
	const struct task_struct *leader;

	if (strcmp(p->comm, "RenderThread") == 0)
		return true;
	leader = READ_ONCE(p->group_leader);
	if (leader && strcmp(p->comm, leader->comm) == 0)
		return true;
	return false;
}

static inline bool qs_is_draw_thread(const struct task_struct *p)
{
	return qs_is_ui_thread(p) || qs_is_render_thread(p);
}

static int qs_select_lvl9_prio(const struct task_struct *p)
{
	if (qs_is_ui_thread(p))
		return READ_ONCE(g_ui_prio);
	if (qs_is_render_thread(p))
		return READ_ONCE(g_render_prio);
	return QS_OTHER_RT_PRIO_DEFAULT;
}

static struct draw_rtg_slot *qs_find_sec_slot_locked(u32 grp_id)
{
	unsigned int i;

	for (i = DRAW_RTG_SEC_FIRST; i < DRAW_RTG_SLOT_NUM; i++) {
		if (g_draw_grp[i].grp_id == grp_id)
			return &g_draw_grp[i];
	}
	return NULL;
}

static struct draw_rtg_slot *qs_find_free_sec_slot_locked(void)
{
	unsigned int i;

	for (i = DRAW_RTG_SEC_FIRST; i < DRAW_RTG_SLOT_NUM; i++) {
		if (!g_draw_grp[i].used)
			return &g_draw_grp[i];
	}
	return NULL;
}

static u32 qs_pick_lvl6_grp_locked(const struct task_struct *task)
{
	unsigned int i;
	u32 first_free = 0;

	for (i = DRAW_RTG_SEC_FIRST; i < DRAW_RTG_SLOT_NUM; i++) {
		if (g_draw_grp[i].used) {
			if (task && g_draw_grp[i].tgid == task->tgid)
				return g_draw_grp[i].grp_id;
		} else if (!first_free) {
			first_free = g_draw_grp[i].grp_id;
		}
	}
	return first_free;
}

static void qs_clear_task_in_slot_locked(struct draw_rtg_slot *slot,
					 const struct task_struct *task)
{
	if (!slot || !task)
		return;
	if (slot->ui_task == task)
		slot->ui_task = NULL;
	if (slot->render_task == task)
		slot->render_task = NULL;
	if (!slot->ui_task && !slot->render_task) {
		slot->used = 0;
		slot->tgid = 0;
	}
}

static void qs_clear_task_all_slots_locked(const struct task_struct *task)
{
	unsigned int i;

	if (!task)
		return;
	for (i = 0; i < DRAW_RTG_SLOT_NUM; i++) {
		if (!g_draw_grp[i].used)
			continue;
		qs_clear_task_in_slot_locked(&g_draw_grp[i], task);
	}
}

static void qs_clear_task_other_slots_locked(const struct task_struct *task,
					     const struct draw_rtg_slot *keep)
{
	unsigned int i;

	if (!task)
		return;
	for (i = 0; i < DRAW_RTG_SLOT_NUM; i++) {
		if (&g_draw_grp[i] == keep || !g_draw_grp[i].used)
			continue;
		qs_clear_task_in_slot_locked(&g_draw_grp[i], task);
	}
}

static void qs_store_draw_member_locked(struct draw_rtg_slot *slot,
					struct task_struct *task,
					bool is_ui)
{
	if (!slot || !task)
		return;
	/* Avoid dereferencing stale member pointers when taking over a slot. */
	if (!slot->used || slot->tgid != task->tgid) {
		slot->ui_task = NULL;
		slot->render_task = NULL;
		slot->used = 1;
		slot->tgid = task->tgid;
	}
	if (is_ui)
		slot->ui_task = task;
	else
		slot->render_task = task;
}

static int move_existed_draw_rtg(bool is_ui, u32 new_grp,
				 struct task_struct *task,
				 struct draw_rtg_slot *src,
				 struct draw_rtg_slot *dst)
{
	int ret;

	if (!task || !src || !dst)
		return -EINVAL;

	ret = plat_sched_set_group_id(task, new_grp);
	if (ret < 0)
		return ret;

	qs_store_draw_member_locked(dst, task, is_ui);
	qs_clear_task_in_slot_locked(src, task);
	return ret;
}

static int exchange_draw_rtg(bool is_ui, struct task_struct *task,
			     struct draw_rtg_slot *src,
			     struct draw_rtg_slot *dst)
{
	struct task_struct *old_ui = NULL;
	struct task_struct *old_render = NULL;
	pid_t old_tgid = 0;
	int ret;

	if (!task || !src || !dst)
		return -EINVAL;
	if (src == dst)
		return 0;

	if (dst->used) {
		old_ui = dst->ui_task;
		old_render = dst->render_task;
		old_tgid = dst->tgid;
	}

	ret = plat_sched_set_group_id(task, dst->grp_id);
	if (ret < 0)
		return ret;

	dst->used = 1;
	dst->tgid = task->tgid;
	dst->ui_task = is_ui ? task : NULL;
	dst->render_task = is_ui ? NULL : task;

	src->used = 0;
	src->tgid = 0;
	src->ui_task = NULL;
	src->render_task = NULL;

	if (old_ui && old_ui != task && refcount_inc_not_zero(&old_ui->usage)) {
		if (READ_ONCE(old_ui->exit_state) == 0 && old_ui->pid == old_tgid) {
			int mret = plat_sched_set_group_id(old_ui, src->grp_id);

			trace_qs_exchange_rtg_grp(old_ui, dst->grp_id, src->grp_id, mret);
			if (mret >= 0) {
				src->ui_task = old_ui;
				src->used = 1;
				src->tgid = old_tgid;
			}
		}
		put_task_struct(old_ui);
	}

	if (old_render && old_render != task && refcount_inc_not_zero(&old_render->usage)) {
		if (READ_ONCE(old_render->exit_state) == 0 && old_render->tgid == old_tgid) {
			int mret = plat_sched_set_group_id(old_render, src->grp_id);

			trace_qs_exchange_rtg_grp(old_render, dst->grp_id, src->grp_id, mret);
			if (mret >= 0) {
				src->render_task = old_render;
				if (!src->used) {
					src->used = 1;
					src->tgid = old_tgid;
				}
			}
		}
		put_task_struct(old_render);
	}

	return ret;
}

static void qs_evict_focus_to_sec_locked(struct draw_rtg_slot *focus,
					 struct draw_rtg_slot *free_sec)
{
	struct task_struct *t;
	u32 moved = 0;

	if (!focus || !free_sec || !focus->used)
		return;

	free_sec->ui_task = NULL;
	free_sec->render_task = NULL;
	free_sec->tgid = 0;

	t = focus->ui_task;
	if (t && refcount_inc_not_zero(&t->usage)) {
		if (READ_ONCE(t->exit_state) == 0) {
			int mret = plat_sched_set_group_id(t, free_sec->grp_id);

			trace_qs_move_rtg_grp(t, focus->grp_id, free_sec->grp_id, mret);
			if (mret >= 0) {
				free_sec->ui_task = t;
				free_sec->tgid = t->tgid;
				moved = 1;
			}
		}
		put_task_struct(t);
	}

	t = focus->render_task;
	if (t && refcount_inc_not_zero(&t->usage)) {
		if (READ_ONCE(t->exit_state) == 0) {
			int mret = plat_sched_set_group_id(t, free_sec->grp_id);

			trace_qs_move_rtg_grp(t, focus->grp_id, free_sec->grp_id, mret);
			if (mret >= 0) {
				free_sec->render_task = t;
				free_sec->tgid = t->tgid;
				moved = 1;
			}
		}
		put_task_struct(t);
	}

	focus->ui_task = NULL;
	focus->render_task = NULL;
	focus->used = 0;
	focus->tgid = 0;
	free_sec->used = moved;
}

static void set_rtg_grp(struct qievent_struct *data, struct qs_struct *qs,
			u32 qos_lvl, bool is_static)
{
	struct task_struct *from;
	struct task_struct *to;
	u32 orig_grp;
	u32 new_grp = 0;
	int ret = 0;

	if (!data || !qs || !data->to)
		return;

	from = data->from;
	to = data->to;
	orig_grp = plat_sched_get_group_id(to);

	if (qs_is_protected_rtg(orig_grp)) {
		trace_qs_skip_rtg_grp(to, orig_grp, 0);
		return;
	}

	spin_lock(&g_qs_lock);
	/* Re-sample orig_grp under g_qs_lock to close lockless TOCTOU window. */
	orig_grp = plat_sched_get_group_id(to);
	if (qs_is_protected_rtg(orig_grp)) {
		spin_unlock(&g_qs_lock);
		trace_qs_skip_rtg_grp(to, orig_grp, 0);
		return;
	}

	if (from) {
		u32 from_grp = plat_sched_get_group_id(from);

		if (qs_is_protected_rtg(from_grp)) {
			new_grp = from_grp;
			ret = plat_sched_set_group_id(to, new_grp);
			if (ret == 0)
				qs_clear_task_all_slots_locked(to);
			goto out_unlock;
		}
	}

	switch (qos_lvl) {
	case QS_QOS_LVL_DRAW_SEC:
		new_grp = qs_pick_lvl6_grp_locked(to);
		break;
	case 7U:
		new_grp = QS_RTG_LVL7;
		break;
	case 8U:
		new_grp = QS_RTG_LVL8;
		break;
	case QS_QOS_LVL_RT_DRAW:
		new_grp = QS_RTG_LVL9_FOCUS;
		break;
	case QS_QOS_LVL_MAX_RTG:
		new_grp = QS_RTG_LVL10;
		break;
	default:
		new_grp = 0;
		break;
	}

	if (orig_grp == new_grp || new_grp == 0) {
		spin_unlock(&g_qs_lock);
		trace_qs_skip_rtg_grp(to, orig_grp, new_grp);
		return;
	}

	if (!is_static) {
		if (get_static_qos_lvl(to) >= QS_QOS_LVL_MIN_ACTIVE) {
			ret = -1;
			goto out_unlock;
		}
		ret = plat_sched_set_group_id(to, new_grp);
		if (ret >= 0)
			qs_clear_task_all_slots_locked(to);
		goto out_unlock;
	}

	if (!qs_is_draw_thread(to)) {
		ret = plat_sched_set_group_id(to, new_grp);
		if (ret >= 0)
			qs_clear_task_all_slots_locked(to);
		goto out_unlock;
	}

	{
		bool is_ui = qs_is_ui_thread(to);
		struct draw_rtg_slot *focus = &g_draw_grp[DRAW_RTG_FOCUS_IDX];
		struct draw_rtg_slot *dst_sec = qs_find_sec_slot_locked(new_grp);

		if (dst_sec) {
			if (orig_grp == QS_RTG_LVL9_FOCUS) {
				if (dst_sec->used == 1 && dst_sec->tgid == to->tgid)
					ret = move_existed_draw_rtg(is_ui, new_grp, to,
								    focus, dst_sec);
				else
					ret = exchange_draw_rtg(is_ui, to, focus, dst_sec);
			} else {
				ret = plat_sched_set_group_id(to, new_grp);
				if (ret >= 0) {
					qs_clear_task_other_slots_locked(to, dst_sec);
					qs_store_draw_member_locked(dst_sec, to, is_ui);
				}
			}
		} else if (new_grp == QS_RTG_LVL9_FOCUS) {
			struct draw_rtg_slot *src_sec = qs_find_sec_slot_locked(orig_grp);

			if (src_sec) {
				if (focus->used == 1 && focus->tgid == to->tgid)
					ret = move_existed_draw_rtg(is_ui, QS_RTG_LVL9_FOCUS,
								    to, src_sec, focus);
				else
					ret = exchange_draw_rtg(is_ui, to, src_sec, focus);
			} else if (focus->used == 1 && focus->tgid == to->tgid) {
				ret = plat_sched_set_group_id(to, QS_RTG_LVL9_FOCUS);
				if (ret >= 0) {
					qs_clear_task_other_slots_locked(to, focus);
					qs_store_draw_member_locked(focus, to, is_ui);
				}
			} else {
				struct draw_rtg_slot *free_sec = qs_find_free_sec_slot_locked();

				ret = plat_sched_set_group_id(to, QS_RTG_LVL9_FOCUS);
				if (ret >= 0) {
					if (free_sec && focus->used)
						qs_evict_focus_to_sec_locked(focus, free_sec);
					qs_clear_task_other_slots_locked(to, focus);
					qs_store_draw_member_locked(focus, to, is_ui);
				}
			}
		} else {
			ret = plat_sched_set_group_id(to, new_grp);
			if (ret >= 0)
				qs_clear_task_all_slots_locked(to);
		}
	}

out_unlock:
	if (ret == 0)
		qs_word_update(qs, 0U, QS_BIT_RTG_SET);
	spin_unlock(&g_qs_lock);
	trace_qs_set_rtg_grp(to, orig_grp, new_grp, ret);
}

static void restore_rt_sched(struct task_struct *task, struct qs_struct *qs)
{
	struct sched_param param = { .sched_priority = 0 };
	u32 raw;
	u32 policy;
	int prio_bak;

	if (!task || !qs)
		return;

	raw = qs_word_read(qs);
	if (!(raw & QS_BIT_RT_SCHED))
		return;

	policy = (raw & QS_MASK_POLICY_BACKUP) >> QS_SHIFT_POLICY_BACKUP;
	prio_bak = (int)((raw & QS_MASK_PRIO_BACKUP) >> QS_SHIFT_PRIO_BACKUP);
	if (qs_is_rt_policy(policy))
		param.sched_priority = qs_clamp_rt_prio(prio_bak);
	else if (!qs_is_fair_policy(policy) && policy != SCHED_IDLE)
		policy = SCHED_NORMAL;

	/* Restore original policy without SCHED_RESET_ON_FORK (matches OS4). */
	if (sched_setscheduler_nocheck(task, policy, &param) == 0) {
		trace_qs_restore_rt_sched(task, policy, prio_bak);
		qs_word_update(qs, QS_MASK_RT_ALL, 0U);
	}
}

static void qos_set_callback(struct qievent_struct *data)
{
	struct task_struct *to = data->to;
	union qos_union from_qos = data->from_qos;
	struct qs_struct *qs;

	get_task_struct(to);
	qs = task_to_qs(to);
	if (!qs)
		goto out_put;

	if (from_qos.bits.sched_opt) {
		u32 qos_lvl = from_qos.bits.qos_lvl;
		u32 cur_policy = READ_ONCE(to->policy);
		int cur_prio = READ_ONCE(to->prio);

		if (cur_policy == SCHED_DEADLINE)
			goto out_rtg;

		if (qos_lvl == QS_QOS_LVL_RT_DRAW) {
			int old_prio = cur_prio < data->prio ? cur_prio : data->prio;
			int new_prio = qs_select_lvl9_prio(to);

			update_static_prio(to, new_prio, -1);
			if (new_prio < MAX_RT_PRIO && new_prio <= old_prio) {
				struct sched_param param = {
					.sched_priority = qs_clamp_rt_prio(new_prio),
				};

				if (sched_setscheduler_nocheck(to,
							       SCHED_RR | SCHED_RESET_ON_FORK,
							       &param) == 0) {
					qs_backup_rt_if_unset(qs, cur_policy, cur_prio, true);
					trace_qs_set_rt_sched(to, SCHED_RR, new_prio);
				}
			} else {
				trace_qs_skip_rt_sched(to, SCHED_RR, old_prio, new_prio);
			}
		} else {
			u32 target_policy = qs_is_rt_policy(cur_policy) ?
					    cur_policy : SCHED_RR;
			int req_prio;

			update_static_prio(to, cur_prio, -1);
			req_prio = data->prio;
			if (req_prio < MAX_RT_PRIO && cur_prio > req_prio) {
				struct sched_param param = {
					.sched_priority = qs_clamp_rt_prio(req_prio),
				};

				if (sched_setscheduler_nocheck(to,
							       target_policy | SCHED_RESET_ON_FORK,
							       &param) == 0) {
					qs_backup_rt_if_unset(qs, cur_policy, cur_prio, true);
					trace_qs_set_rt_sched(to, target_policy, req_prio);
				}
			} else {
				trace_qs_skip_rt_sched(to, target_policy, cur_prio, req_prio);
			}
		}
	} else if (from_qos.bits.vip_opt) {
		int vprio = data->vip_prio > QS_DEFAULT_VIP_PRIO ?
			    data->vip_prio : QS_DEFAULT_VIP_PRIO;

		update_static_prio(to, -1, QS_DEFAULT_VIP_PRIO);
		if (set_vip_prio(to, vprio, false) == 0) {
			trace_qs_set_vip_sched(data->from, to, QS_DEFAULT_VIP_PRIO,
					       data->to_qos.qos);
			qs_word_update(qs, 0U, QS_BIT_VIP_SCHED);
		}
	}

out_rtg:
	set_rtg_grp(data, qs, data->to_qos.bits.qos_lvl, true);

out_put:
	put_task_struct(to);
}

static void qos_inherit_callback(struct qievent_struct *data)
{
	struct task_struct *to = data->to;
	union qos_union to_qos = data->to_qos;
	struct qs_struct *qs;

	get_task_struct(to);
	qs = task_to_qs(to);
	if (!qs)
		goto out_put;

	if (to_qos.bits.sched_opt) {
		u32 orig_policy = READ_ONCE(to->policy);
		u32 policy = orig_policy;
		int cur_prio = READ_ONCE(to->prio);
		int req_prio = data->prio;
		bool do_set = false;

		if (orig_policy == SCHED_DEADLINE || req_prio >= MAX_RT_PRIO)
			goto out_rtg;

		if (!qs_is_rt_policy(orig_policy)) {
			if (data->from) {
				u32 from_pol = READ_ONCE(data->from->policy);

				policy = qs_is_rt_policy(from_pol) ? from_pol : SCHED_RR;
			} else {
				policy = SCHED_RR;
			}
			do_set = true;
		} else if (req_prio < cur_prio) {
			do_set = true;
		}

		if (do_set) {
			struct sched_param param = {
				.sched_priority = qs_clamp_rt_prio(req_prio),
			};

			if (sched_setscheduler_nocheck(to, policy | SCHED_RESET_ON_FORK,
						       &param) == 0) {
				qs_backup_rt_if_unset(qs, orig_policy, cur_prio, true);
				trace_qs_set_rt_sched(to, policy, req_prio);
			}
		}
	} else if (to_qos.bits.vip_opt) {
		int cur_vip = get_vip_prio(to);

		if (data->vip_prio > cur_vip && data->vip_prio >= 0) {
			if (set_vip_prio(to, data->vip_prio, false) == 0) {
				trace_qs_set_vip_sched(data->from, to, data->vip_prio,
						       data->to_qos.qos);
				qs_word_update(qs, 0U, QS_BIT_VIP_SCHED);
			}
		} else if (data->vip_prio > 0 && cur_vip > 0 &&
			   (qs_word_read(qs) & QS_BIT_SPEEDLOCK)) {
			/* Hand off active speedlock VIP ownership so rwsem release keeps it. */
			qs_word_update(qs, 0U, QS_BIT_VIP_SCHED);
		}
	}

out_rtg:
	set_rtg_grp(data, qs, to_qos.bits.qos_lvl, false);

out_put:
	put_task_struct(to);
}

static void restore_qos_sched(struct qievent_struct *data, unsigned long action)
{
	struct task_struct *to = data->to;
	union qos_union to_qos = data->to_qos;
	u32 qos_lvl = to_qos.bits.qos_lvl;
	struct qs_struct *qs;

	get_task_struct(to);
	qs = task_to_qs(to);
	if (!qs)
		goto out_put;

	if (action != QIEVENT_QOS_UNINHERIT) {
		u32 raw = qs_word_read(qs);
		u32 eff_policy = (raw & QS_BIT_RT_SCHED) ?
				 ((raw & QS_MASK_POLICY_BACKUP) >> QS_SHIFT_POLICY_BACKUP) :
				 READ_ONCE(to->policy);
		int sprio = qs_is_fair_policy(eff_policy) ? DEFAULT_PRIO : -1;

		update_static_prio(to, sprio, 0);
	}

	if (qos_lvl < QS_QOS_LVL_MIN_ACTIVE) {
		bool restored_rtg = false;

		restore_rt_sched(to, qs);
		qs_restore_vip_if_set(to, qs);

		spin_lock(&g_qs_lock);
		if (qs_word_read(qs) & QS_BIT_RTG_SET) {
			u32 grp = plat_sched_get_group_id(to);

			if (grp != 0) {
				if (plat_sched_set_group_id(to, 0) == 0) {
					qs_clear_task_all_slots_locked(to);
					qs_word_update(qs, QS_BIT_RTG_SET, 0U);
					restored_rtg = true;
				}
			} else {
				qs_clear_task_all_slots_locked(to);
				qs_word_update(qs, QS_BIT_RTG_SET, 0U);
			}
		}
		spin_unlock(&g_qs_lock);

		if (restored_rtg)
			trace_qs_restore_rtg_grp(to);
	} else if (to_qos.bits.sched_opt) {
		int new_prio = get_task_prio(to);
		u32 orig_policy = READ_ONCE(to->policy);
		int cur_prio = READ_ONCE(to->prio);

		if (orig_policy != SCHED_DEADLINE) {
			if (new_prio < MAX_RT_PRIO) {
				u32 policy = qs_is_rt_policy(orig_policy) ?
					     orig_policy : SCHED_RR;
				struct sched_param param = {
					.sched_priority = qs_clamp_rt_prio(new_prio),
				};

				if (sched_setscheduler_nocheck(to,
							       policy | SCHED_RESET_ON_FORK,
							       &param) == 0) {
					qs_backup_rt_if_unset(qs, orig_policy, cur_prio, true);
					trace_qs_set_rt_sched(to, policy, new_prio);
					trace_qs_update_rt_sched(to, READ_ONCE(to->policy),
								 data->to_qos.qos, new_prio);
				}
			} else {
				restore_rt_sched(to, qs);
			}
		}
		set_rtg_grp(data, qs, qos_lvl, false);
	} else if (to_qos.bits.vip_opt) {
		restore_rt_sched(to, qs);
		if (data->vip_prio >= 0 && set_vip_prio(to, data->vip_prio, false) == 0) {
			trace_qs_set_vip_sched(data->from, to, data->vip_prio,
					       data->to_qos.qos);
			qs_word_update(qs, 0U, QS_BIT_VIP_SCHED);
		}
		set_rtg_grp(data, qs, qos_lvl, false);
	} else {
		/* RTG-only level >= 6 with neither sched_opt nor vip_opt. */
		restore_rt_sched(to, qs);
		qs_restore_vip_if_set(to, qs);
		set_rtg_grp(data, qs, qos_lvl, false);
	}

out_put:
	put_task_struct(to);
}

static void qos_reset_callback(struct qievent_struct *data)
{
	struct task_struct *to = data->to;
	union qos_union from_qos = data->from_qos;
	union qos_union to_qos = data->to_qos;
	u32 orig_policy = READ_ONCE(to->policy);
	struct qs_struct *qs;

	get_task_struct(to);
	qs = task_to_qs(to);
	if (!qs)
		goto out_put;

	if (from_qos.bits.qos_lvl < QS_QOS_LVL_MIN_ACTIVE) {
		update_static_prio(to, DEFAULT_PRIO, 0);
	} else {
		if (from_qos.bits.sched_opt) {
			int sprio = (from_qos.bits.qos_lvl == QS_QOS_LVL_RT_DRAW) ?
				    qs_select_lvl9_prio(to) : READ_ONCE(to->prio);

			update_static_prio(to, sprio, -1);
		}
		if (from_qos.bits.vip_opt)
			update_static_prio(to, -1, QS_DEFAULT_VIP_PRIO);
	}

	if (!to_qos.bits.sched_opt && to_qos.bits.vip_opt) {
		restore_rt_sched(to, qs);
		if (data->vip_prio < QS_DEFAULT_VIP_PRIO) {
			if (set_vip_prio(to, QS_DEFAULT_VIP_PRIO, false) == 0) {
				trace_qs_set_vip_sched(data->from, to, QS_DEFAULT_VIP_PRIO,
						       data->to_qos.qos);
				qs_word_update(qs, 0U, QS_BIT_VIP_SCHED);
			}
		} else if (get_vip_prio(to) > 0 &&
			   (qs_word_read(qs) & QS_BIT_SPEEDLOCK)) {
			qs_word_update(qs, 0U, QS_BIT_VIP_SCHED);
		}
	} else if (to_qos.bits.sched_opt) {
		if (orig_policy != SCHED_DEADLINE) {
			u32 policy = (from_qos.bits.qos_lvl == QS_QOS_LVL_RT_DRAW ||
				      !qs_is_rt_policy(orig_policy)) ?
				     SCHED_RR : orig_policy;
			int new_prio = get_task_prio(to);
			int cur_prio = READ_ONCE(to->prio);

			if (new_prio < MAX_RT_PRIO && new_prio < cur_prio) {
				struct sched_param param = {
					.sched_priority = qs_clamp_rt_prio(new_prio),
				};

				if (sched_setscheduler_nocheck(to,
							       policy | SCHED_RESET_ON_FORK,
							       &param) == 0) {
					qs_backup_rt_if_unset(qs, orig_policy, cur_prio, true);
					trace_qs_set_rt_sched(to, policy, new_prio);
				}
			}
		}
	} else {
		/* Neither sched_opt nor vip_opt remains active. */
		restore_rt_sched(to, qs);
		qs_restore_vip_if_set(to, qs);
	}

	set_rtg_grp(data, qs, to_qos.bits.qos_lvl, true);

out_put:
	put_task_struct(to);
}

static void correct_qos_sched(struct qievent_struct *data)
{
	struct task_struct *to = data->to;
	struct qs_struct *qs;

	get_task_struct(to);
	qs = task_to_qs(to);
	if (!qs)
		goto out_put;

	if ((qs_word_read(qs) & QS_BIT_RT_SCHED) &&
	    qs_is_fair_policy(READ_ONCE(to->policy)) &&
	    data->prio < MAX_RT_PRIO) {
		struct sched_param param = {
			.sched_priority = qs_clamp_rt_prio(data->prio),
		};

		/* OS4 restores drifting RT tasks with SCHED_FIFO | SCHED_RESET_ON_FORK. */
		if (sched_setscheduler_nocheck(to, SCHED_FIFO | SCHED_RESET_ON_FORK,
					       &param) == 0)
			trace_qs_correct_rt_sched(to, data->prio);
	}

out_put:
	put_task_struct(to);
}

QS_STATIC int qievent_callback(struct notifier_block *nb,
			       unsigned long action, void *data)
{
	struct qievent_struct *evt = data;

	(void)nb;
	if (!evt)
		return -EINVAL;
	if (in_interrupt())
		return 0;

	/*
	 * Handle TASK_EXIT before the PF_EXITING check and regardless of
	 * g_qs_enable so exiting tasks never leave dangling pointers inside
	 * g_draw_grp[0..3] if sched_enable was toggled off mid-flight.
	 */
	if (action == QIEVENT_TASK_EXIT) {
		if (!evt->to)
			return 0;
		spin_lock(&g_qs_lock);
		qs_clear_task_all_slots_locked(evt->to);
		spin_unlock(&g_qs_lock);
		return 0;
	}

	if (!evt->to)
		return 0;
	if (READ_ONCE(evt->to->flags) & PF_EXITING)
		return -1;

	switch (action) {
	case QIEVENT_QOS_SET:
		if (READ_ONCE(g_qs_enable) &&
		    evt->from_qos.bits.qos_lvl >= QS_QOS_LVL_MIN_ACTIVE)
			qos_set_callback(evt);
		break;
	case QIEVENT_QOS_RESET:
		if (READ_ONCE(g_qs_enable)) {
			if (evt->from_qos.bits.qos_lvl < QS_QOS_LVL_MIN_ACTIVE)
				restore_qos_sched(evt, QIEVENT_QOS_RESET);
			else
				qos_reset_callback(evt);
		}
		break;
	case QIEVENT_QOS_UNSET:
	case QIEVENT_QOS_UNINHERIT:
		/* Restore unconditionally even when sched_enable == 0. */
		restore_qos_sched(evt, action);
		break;
	case QIEVENT_QOS_INHERIT:
		if (READ_ONCE(g_qs_enable))
			qos_inherit_callback(evt);
		break;
	case QIEVENT_QOS_CORRECT:
		if (READ_ONCE(g_qs_enable))
			correct_qos_sched(evt);
		break;
	default:
		break;
	}

	return 0;
}

QS_STATIC void qs_vh_binder_preset(void *data, struct hlist_head *hhead,
				   struct mutex *lock, struct binder_proc *proc)
{
	struct task_struct *tsk;
	struct qs_struct *qs;
	u32 raw;
	u32 policy_bak;

	(void)data;
	(void)hhead;
	(void)lock;

	if (!proc)
		return;
	tsk = proc->tsk;
	if (!tsk)
		return;

	qs = task_to_qs(tsk);
	if (!qs)
		return;

	raw = qs_word_read(qs);
	if (!(raw & QS_BIT_RT_SCHED))
		return;

	policy_bak = (raw & QS_MASK_POLICY_BACKUP) >> QS_SHIFT_POLICY_BACKUP;
	if (!qs_is_fair_policy(policy_bak))
		return;

	proc->default_priority.sched_policy = SCHED_NORMAL;
	proc->default_priority.prio = DEFAULT_PRIO;
	trace_qs_binder_preset(tsk);
}

QS_STATIC ssize_t sched_enable_show(struct kobject *kobj,
				    struct kobj_attribute *attr,
				    char *buf)
{
	(void)kobj;
	(void)attr;
	return snprintf(buf, PAGE_SIZE, "QS_ENABLE:\t%d\n",
			READ_ONCE(g_qs_enable) ? 1 : 0);
}

QS_STATIC ssize_t sched_enable_store(struct kobject *kobj,
				     struct kobj_attribute *attr,
				     const char *buf, size_t count)
{
	unsigned int val = 0;

	(void)kobj;
	(void)attr;
	if (kstrtouint(buf, 0, &val)) {
		pr_err("sched enable store: parse enable failed\n");
		return -EINVAL;
	}
	WRITE_ONCE(g_qs_enable, val ? 1U : 0U);
	return count;
}

QS_STATIC ssize_t rt_prio_show(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       char *buf)
{
	(void)kobj;
	(void)attr;
	return snprintf(buf, PAGE_SIZE, "ui prio:\t%d\nrender prio:\t%d\n",
			READ_ONCE(g_ui_prio), READ_ONCE(g_render_prio));
}

QS_STATIC ssize_t rt_prio_store(struct kobject *kobj,
				struct kobj_attribute *attr,
				const char *buf, size_t count)
{
	char ui_tok[24];
	char render_tok[24];
	char trailing = '\0';
	unsigned int ui = 0;
	unsigned int render = 0;

	(void)kobj;
	(void)attr;
	if (!buf || count == 0 ||
	    sscanf(buf, "%23s %23s %c", ui_tok, render_tok, &trailing) != 2 ||
	    kstrtouint(ui_tok, 10, &ui) ||
	    kstrtouint(render_tok, 10, &render)) {
		pr_err("prio store: ui/render prio failed\n");
		return -EINVAL;
	}
	if (ui < (unsigned int)QS_RT_PRIO_MIN ||
	    ui > (unsigned int)QS_RT_PRIO_MAX ||
	    render < (unsigned int)QS_RT_PRIO_MIN ||
	    render > (unsigned int)QS_RT_PRIO_MAX) {
		pr_err("invalid prio: ui/render[%d %d]\n", (int)ui, (int)render);
		return -EINVAL;
	}
	WRITE_ONCE(g_ui_prio, (int)ui);
	WRITE_ONCE(g_render_prio, (int)render);
	return count;
}

QS_STATIC void qs_init_draw_slots(void)
{
	g_draw_grp[0].grp_id = QS_RTG_LVL9_FOCUS;
	g_draw_grp[1].grp_id = QS_RTG_LVL6_SLOT1;
	g_draw_grp[2].grp_id = QS_RTG_LVL6_SLOT2;
	g_draw_grp[3].grp_id = QS_RTG_LVL6_SLOT3;
}

#ifndef OS_CPU_QS_HOST_TEST
static struct kobj_attribute sched_enable_attr =
	__ATTR(sched_enable, QS_SYSFS_MODE, sched_enable_show, sched_enable_store);
static struct kobj_attribute rt_prio_attr =
	__ATTR(rt_prio, QS_SYSFS_MODE, rt_prio_show, rt_prio_store);

static struct attribute *qs_attrs[] = {
	&sched_enable_attr.attr,
	&rt_prio_attr.attr,
	NULL,
};

static struct attribute_group qs_attr_group = {
	.attrs = qs_attrs,
};

static struct notifier_block g_qs_nb = {
	.notifier_call = qievent_callback,
};

static int __init qs_init(void)
{
	struct kobject *qs_kobj;
	int ret;

	qs_init_draw_slots();

	qs_kobj = kobject_create_and_add("qos_sched", kernel_kobj);
	if (!qs_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(qs_kobj, &qs_attr_group);
	if (ret) {
		kobject_put(qs_kobj);
		pr_err("qs init: failed to create sys node\n");
		return -EINVAL;
	}

	ret = XRING_VH_REGISTER(android_vh_binder_preset, qs_vh_binder_preset, NULL);
	if (ret < 0) {
		pr_err("register hook failed, err:%d\n", ret);
		goto err_sysfs;
	}

	ret = register_qievent_notifier(&g_qs_nb);
	if (ret < 0) {
		XRING_VH_UNREGISTER(android_vh_binder_preset, qs_vh_binder_preset, NULL);
		pr_err("register qievent failed, err:%d\n", ret);
		goto err_sysfs;
	}

	ret = sl_init();
	if (ret < 0) {
		unregister_qievent_notifier(&g_qs_nb);
		XRING_VH_UNREGISTER(android_vh_binder_preset, qs_vh_binder_preset, NULL);
		pr_err("speed lock probe failed\n");
		goto err_sysfs;
	}

	pr_info("qos sched and speed lock probe successfully\n");
	return 0;

err_sysfs:
	sysfs_remove_group(qs_kobj, &qs_attr_group);
	kobject_put(qs_kobj);
	return ret;
}

module_init(qs_init);

MODULE_DESCRIPTION("OS-CPU QOS sched Driver");
MODULE_LICENSE("GPL v2");
#endif /* !OS_CPU_QS_HOST_TEST */
