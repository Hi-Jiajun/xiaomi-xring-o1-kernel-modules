/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room OS-CPU QoS Scheduler & Speedlock ABI header for XRING O1
 * (OS4.0.5.0 / Linux 6.18.32-4k).
 *
 * Self-contained inside xring-modules/drivers/cpu_sched/qis/qs/ so shared
 * repository headers remain untouched.
 */
#ifndef _OS_CPU_QS_H_
#define _OS_CPU_QS_H_

#ifndef OS_CPU_QS_HOST_TEST
#include <linux/atomic.h>
#include <linux/compiler.h>
#include <linux/notifier.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/sched/task.h>
#include <linux/stddef.h>
#include <linux/types.h>
#include <linux/version.h>
#include <uapi/linux/sched.h>
#include <uapi/linux/sched/types.h>
#endif /* !OS_CPU_QS_HOST_TEST */

/* Byte offset of struct qs_struct inside android_task_vendor_data(p). */
#define XR_TASK_QS_OFFSET		0x208U

/* Draw RTG slot table layout: [0]=12 (focus/lvl9), [1..3]={15,16,17} (lvl6). */
#define DRAW_RTG_SLOT_NUM		4U
#define DRAW_RTG_FOCUS_IDX		0U
#define DRAW_RTG_SEC_FIRST		1U

#define QS_RTG_PROTECT_MIN		2U
#define QS_RTG_PROTECT_MAX		10U
#define QS_RTG_LVL10			11U
#define QS_RTG_LVL9_FOCUS		12U
#define QS_RTG_LVL8			13U
#define QS_RTG_LVL7			14U
#define QS_RTG_LVL6_SLOT1		15U
#define QS_RTG_LVL6_SLOT2		16U
#define QS_RTG_LVL6_SLOT3		17U

#define QS_QOS_LVL_MIN_ACTIVE		6U
#define QS_QOS_LVL_DRAW_SEC		6U
#define QS_QOS_LVL_SL_PROC_MIN		7
#define QS_QOS_LVL_RT_DRAW		9U
#define QS_QOS_LVL_MAX_RTG		10U

#define QS_UI_PRIO_DEFAULT		98
#define QS_RENDER_PRIO_DEFAULT		98
#define QS_OTHER_RT_PRIO_DEFAULT	98
#define QS_RT_PRIO_MIN			90
#define QS_RT_PRIO_MAX			92

#define QS_DEFAULT_VIP_PRIO		5
#define SL_DEFAULT_VIP_PRIO		5
#define SL_PRIO_MIN			1U
#define SL_PRIO_MAX			99U

#define QS_SYSFS_MODE			0640

/* Linux 6.18 SCHED_EXT numeric policy value (matches OS4 fair mask 0x89). */
#define QS_SCHED_EXT_POLICY		7U

/* Bit masks for atomic 32-bit updates on struct qs_struct (little-endian). */
#define QS_BIT_RT_SCHED			(1U << 0)
#define QS_MASK_RT_REASON		(0x3U << 1)
#define QS_BIT_VIP_SCHED		(1U << 3)
#define QS_MASK_VIP_REASON		(0x3U << 4)
#define QS_SHIFT_POLICY_BACKUP		6U
#define QS_MASK_POLICY_BACKUP		(0xffU << QS_SHIFT_POLICY_BACKUP)
#define QS_BIT_SPEEDLOCK		(1U << 14)
#define QS_BIT_RTG_SET			(1U << 15)
#define QS_SHIFT_PRIO_BACKUP		16U
#define QS_MASK_PRIO_BACKUP		(0xffU << QS_SHIFT_PRIO_BACKUP)
#define QS_MASK_RT_ALL			(QS_BIT_RT_SCHED | QS_MASK_POLICY_BACKUP | \
					 QS_MASK_PRIO_BACKUP)

/*
 * Exact OS4.0.5.0 per-task QoS scheduler state at vendor_data + 0x208 (4 B).
 * Adds prio_backup (bits 16..23) compared with the legacy OS2 header.
 */
struct qs_struct {
	u32 rt_sched         : 1;  /* bit 0 */
	u32 rt_sched_reason  : 2;  /* bits 1..2 */
	u32 vip_sched        : 1;  /* bit 3 */
	u32 vip_sched_reason : 2;  /* bits 4..5 */
	u32 policy_backup    : 8;  /* bits 6..13 */
	u32 speedlock_flag   : 1;  /* bit 14 */
	u32 rtg_set_flag     : 1;  /* bit 15 */
	u32 prio_backup      : 8;  /* bits 16..23 */
	u32 reserved         : 8;  /* bits 24..31 */
};

enum qievent_notif_type {
	QIEVENT_QOS_SET       = 1,
	QIEVENT_QOS_RESET     = 2,
	QIEVENT_QOS_UNSET     = 3,
	QIEVENT_QOS_INHERIT   = 4,
	QIEVENT_QOS_UNINHERIT = 5,
	QIEVENT_QOS_CORRECT   = 6,
	QIEVENT_TASK_EXIT     = 7,
};

union qos_union {
	u32 qos;
	struct {
		u32 qos_lvl   : 4;  /* bits 0..3 */
		u32 sched_opt : 1;  /* bit 4: RT scheduling option */
		u32 vip_opt   : 1;  /* bit 5: VIP scheduling option */
		u32 reserved  : 26; /* bits 6..31 */
	} bits;
};

struct qievent_struct {
	struct task_struct *from;  /* +0x00 */
	struct task_struct *to;    /* +0x08 */
	int prio;                  /* +0x10 */
	int vip_prio;              /* +0x14 */
	union qos_union from_qos;  /* +0x18 */
	union qos_union to_qos;    /* +0x1c */
};

struct draw_rtg_slot {
	u32 grp_id;                      /* +0x00 */
	u32 used;                        /* +0x04 */
	pid_t tgid;                      /* +0x08 */
	u32 reserved;                    /* +0x0c */
	struct task_struct *ui_task;     /* +0x10 */
	struct task_struct *render_task; /* +0x18 */
};

_Static_assert(sizeof(struct qs_struct) == 4,
	       "struct qs_struct must be 4 bytes (OS4 ABI)");
_Static_assert(sizeof(union qos_union) == 4,
	       "union qos_union must be 4 bytes (OS4 ABI)");
_Static_assert(sizeof(struct qievent_struct) == 32,
	       "struct qievent_struct must be 32 bytes (OS4 ABI)");
_Static_assert(offsetof(struct qievent_struct, from) == 0x00,
	       "qievent_struct.from offset mismatch");
_Static_assert(offsetof(struct qievent_struct, to) == 0x08,
	       "qievent_struct.to offset mismatch");
_Static_assert(offsetof(struct qievent_struct, prio) == 0x10,
	       "qievent_struct.prio offset mismatch");
_Static_assert(offsetof(struct qievent_struct, vip_prio) == 0x14,
	       "qievent_struct.vip_prio offset mismatch");
_Static_assert(offsetof(struct qievent_struct, from_qos) == 0x18,
	       "qievent_struct.from_qos offset mismatch");
_Static_assert(offsetof(struct qievent_struct, to_qos) == 0x1c,
	       "qievent_struct.to_qos offset mismatch");
_Static_assert(sizeof(struct draw_rtg_slot) == 32,
	       "struct draw_rtg_slot must be 32 bytes (OS4 ABI)");
_Static_assert(offsetof(struct draw_rtg_slot, grp_id) == 0x00,
	       "draw_rtg_slot.grp_id offset mismatch");
_Static_assert(offsetof(struct draw_rtg_slot, used) == 0x04,
	       "draw_rtg_slot.used offset mismatch");
_Static_assert(offsetof(struct draw_rtg_slot, tgid) == 0x08,
	       "draw_rtg_slot.tgid offset mismatch");
_Static_assert(offsetof(struct draw_rtg_slot, ui_task) == 0x10,
	       "draw_rtg_slot.ui_task offset mismatch");
_Static_assert(offsetof(struct draw_rtg_slot, render_task) == 0x18,
	       "draw_rtg_slot.render_task offset mismatch");

#ifndef OS_CPU_QS_HOST_TEST
#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
_Static_assert(sizeof(vendor_data_pad) >= XR_TASK_QS_OFFSET + sizeof(struct qs_struct),
	       "vendor_data_pad must cover struct qs_struct at +0x208");
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 67) && \
    LINUX_VERSION_CODE < KERNEL_VERSION(6, 19, 0)
_Static_assert(sizeof(struct task_struct) == 0x12c0,
	       "struct task_struct size must match Linux 6.18.67 KMI-6 ABI (0x12c0)");
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0) && \
    LINUX_VERSION_CODE < KERNEL_VERSION(6, 18, 67)
_Static_assert(sizeof(struct task_struct) == 0x1280,
	       "struct task_struct size must match Linux 6.18 OS4 ABI (0x1280)");
#endif
#endif

static inline void *xr_task_vendor_data(struct task_struct *p)
{
	if (!p)
		return NULL;
#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
	return android_task_vendor_data(p);
#else
	return NULL;
#endif
}

static inline struct qs_struct *task_to_qs(struct task_struct *p)
{
	void *vd = xr_task_vendor_data(p);

	if (!vd)
		return NULL;
	return (struct qs_struct *)((char *)vd + XR_TASK_QS_OFFSET);
}

static inline u32 qs_word_read(const struct qs_struct *qs)
{
	return READ_ONCE(*(const u32 *)qs);
}

static inline bool qs_word_try_cmpxchg(struct qs_struct *qs, u32 *old, u32 val)
{
	return try_cmpxchg((u32 *)qs, old, val);
}
#else /* OS_CPU_QS_HOST_TEST */
static inline u32 qs_word_read(const struct qs_struct *qs)
{
	return __atomic_load_n((const u32 *)qs, __ATOMIC_ACQUIRE);
}

static inline bool qs_word_try_cmpxchg(struct qs_struct *qs, u32 *old, u32 val)
{
	return __atomic_compare_exchange_n((u32 *)qs, old, val, false,
					   __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}
#endif /* !OS_CPU_QS_HOST_TEST */

/* Single out-of-line atomic CAS helper in qs.c (avoids duplicate ARM64 ALTERNATIVE sites). */
u32 qs_word_fetch_update(struct qs_struct *qs, u32 clear_mask, u32 set_mask);

static inline void qs_word_update(struct qs_struct *qs, u32 clear_mask, u32 set_mask)
{
	(void)qs_word_fetch_update(qs, clear_mask, set_mask);
}

static inline bool qs_is_fair_policy(u32 policy)
{
	return policy == SCHED_NORMAL ||
	       policy == SCHED_BATCH ||
	       policy == QS_SCHED_EXT_POLICY;
}

static inline bool qs_is_rt_policy(u32 policy)
{
	return policy == SCHED_FIFO || policy == SCHED_RR;
}

/* Overflow-free conversion of kernel RT prio to sched_param.sched_priority [1, 99]. */
static inline int qs_clamp_rt_prio(int prio)
{
	if (prio <= 0)
		return 99;
	if (prio >= 99)
		return 1;
	return 99 - prio;
}

/*
 * Cross-module symbol declarations (12 total, matching OS4.0.5.0 CRCs & KCFI):
 *  - os_cpu_qi.ko (7)
 *  - os_cpu_vip_sched.ko (3)
 *  - os_cpu_plat_common.ko (2)
 */
int register_qievent_notifier(struct notifier_block *nb);
int unregister_qievent_notifier(struct notifier_block *nb);
void update_static_prio(struct task_struct *task, int prio, int vip_prio);
u32 get_static_qos_lvl(struct task_struct *task);
int get_task_prio(struct task_struct *task);
bool is_qos_task(struct task_struct *task);
int get_proc_static_qos_lvl(struct task_struct *task);

int get_vip_prio(struct task_struct *p);
int set_vip_prio(struct task_struct *p, int prio, bool set_orig);
void restore_vip_prio(struct task_struct *p);

unsigned int plat_sched_get_group_id(struct task_struct *p);
int plat_sched_set_group_id(struct task_struct *p, unsigned int group_id);

/* Internal speedlock initializer defined in sl.c. */
int sl_init(void);

#endif /* _OS_CPU_QS_H_ */
