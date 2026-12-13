/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room OS-CPU VIP Scheduler public & internal definitions for XRING O1.
 * Binary-compatible with OS4.0.5.0 os_cpu_vip_sched.ko (19 exported symbols).
 */
#ifndef _OS_CPU_VIP_SCHED_H_
#define _OS_CPU_VIP_SCHED_H_

#include <linux/atomic.h>
#include <linux/cpumask.h>
#include <linux/list.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/smp.h>
#include <linux/types.h>

#define VIP_BALANCE_KICK	(1U)

enum vip_preempt_type {
	VIP_PREEMPT_NONE = 0,
	/* Normal task was preempted by a VIP task */
	VIP_PREEMPT_OTHER,
	/* Low-prio VIP preempted by high-prio VIP or RT/DL task */
	VIP_PREEMPT_VIP,
};

struct vip_task {
	int prio;
	int orig_prio;
	struct list_head entry;
};

/*
 * Dynamic task_struct vendor data layout shared with OS4 scheduler modules
 * (allocated via CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE / android_task_vendor_data).
 *  +0x120: last_wake_ts (u64)
 *  +0x130: last_enqueued_ts (u64)
 *  +0x210: struct vip_task vip (prio, orig_prio, entry)
 */
struct xr_vip_task_vendor_data {
	u8 pad_head[0x120];
	u64 last_wake_ts;
	u64 pad_mid_ts;
	u64 last_enqueued_ts;
	u8 pad_to_vip[0x210 - 0x138];
	struct vip_task vip;
};

struct vip_rq {
	int cpu;
	int h_prio;
	int nr_running;
	bool sync_waiting;
	enum vip_preempt_type vip_preempt;
	struct list_head vip_list;
	bool doing_balance;
	call_single_data_t csd;
	atomic_t kick_flags;
	u64 starve_ts;
};

struct vb_env {
	int src_cpu;
	int dst_cpu;
	struct rq *src_rq;
	struct rq *dst_rq;
	struct vip_rq *src_vrq;
	struct vip_rq *dst_vrq;
	struct task_struct *task;
};

struct rq;

bool is_vip_task(struct task_struct *p);
int find_vip_preempt_cpu(const cpumask_t *mask);
int set_vip_prio_locked(struct task_struct *p, int prio, bool set_orig);
int get_vip_prio(struct task_struct *p);
int set_vip_prio(struct task_struct *p, int prio, bool set_orig);
void inherit_vip_prio(struct task_struct *src_p, struct task_struct *dst_p);
void restore_vip_prio(struct task_struct *p);
void vip_sched_enqueue_task_fair(struct rq *rq, struct task_struct *p, int flags);
void vip_sched_dequeue_task_fair(struct rq *rq, struct task_struct *p, int flags);
void vip_sched_select_task_rq_fair(struct task_struct *p, int prev_cpu,
				   int sd_flag, int wake_flags, int *target_cpu);
void vip_sched_replace_next_task_fair(struct rq *rq, struct task_struct **p,
				      struct task_struct *prev);
void vip_sched_check_preempt_wakeup(struct rq *rq, struct task_struct *p,
				    bool *preempt, bool *nopreempt,
				    int wake_flags, struct sched_entity *se,
				    struct sched_entity *pse);
void vip_sched_schedule(struct task_struct *prev, struct task_struct *next,
			struct rq *rq);
void vip_sched_scheduler_tick(struct rq *rq);
int vip_sched_newidle_balance(struct rq *rq);
void vip_init_rq(int cpu);
void vip_init_task(struct task_struct *p);
bool is_vip_cpu(int cpu);
int vip_cpu_hprio(int cpu);

#endif /* _OS_CPU_VIP_SCHED_H_ */
