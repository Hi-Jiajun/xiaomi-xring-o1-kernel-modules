/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room platform scheduler common hook dispatcher for XRING O1.
 * Binary-compatible with OS4.0.5.0 os_cpu_plat_common.ko (16 exported symbols).
 */
#ifndef _OS_CPU_PLAT_COMMON_H_
#define _OS_CPU_PLAT_COMMON_H_

#include <linux/cpumask.h>
#include <linux/list.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/spinlock_types.h>
#include <linux/types.h>

struct cgroup_subsys_state;

#ifndef _LINUX_SCHED_WALT_H
#define PLAT_WALT_NR_CPUS	10

/*
 * Binary layout mirrored from xring-modules/include/soc/xring/walt.h (0x148 B)
 * so gendwarfksyms hashes the identical public header struct definition for
 * plat_lookup_related_thread_group() (OS4 CRC 0x62d3a377) without pulling in
 * the retired Android-15 WALT header tree.
 */
struct walt_related_thread_group {
	int			id;
	raw_spinlock_t		lock;
	struct list_head	tasks;
	struct list_head	list;
	bool			skip_min;
	bool			xr_lock_freq;
	struct rcu_head		rcu;
	u64			last_update;
	u64			downmigrate_ts;
	u64			start_ktime_ts;
	cpumask_t		xr_prefer_cpus;
	u32			xr_ed_run_thres;
	u32			xr_ed_wait_thres;
	u32			xr_ed_first_run_thres;
	u64			xr_window_start;
	u64			xr_prev_window_time;
	u64			xr_util;
	u64			xr_prev_running_load;
	u64			xr_prev_running_exec;
	u64			xr_curr_running_load;
	u64			xr_curr_running_exec;
	u64			xr_curr_window_cpu[PLAT_WALT_NR_CPUS];
	u64			xr_prev_window_cpu[PLAT_WALT_NR_CPUS];
};
#endif /* _LINUX_SCHED_WALT_H */

enum plat_hook_id {
	PLAT_HOOK_RESERVED = 0,
	PLAT_HOOK_SCHED_SET_GROUP_ID = 1,
	PLAT_HOOK_SCHED_GET_GROUP_ID = 2,
	PLAT_HOOK_TASK_UTIL = 3,
	PLAT_HOOK_CPU_HALTED = 4,
	PLAT_HOOK_CPU_HALT_MASK = 5,
	PLAT_HOOK_CAPACITY_ORIG_OF = 6,
	PLAT_HOOK_IS_MAX_POSSIBLE_CLUSTER_CPU = 7,
	PLAT_HOOK_FIND_IDLE_CPU_IN_FREQ_DOMAIN = 8,
	PLAT_HOOK_GET_GROUP_PREFER_CPUS = 9,
	PLAT_HOOK_GET_GROUP_PREFER_UTIL = 10,
	PLAT_HOOK_CORE_CTL_UPDATE = 11,
	PLAT_HOOK_LOOKUP_RELATED_THREAD_GROUP = 12,
	PLAT_HOOK_MAX = 13,
};

struct plat_hook_entry {
	u32 id;
	void *fn;
};

int register_plat_func(unsigned int cmd, void *func);
int unregister_plat_func(unsigned int cmd);

int plat_sched_set_group_id(struct task_struct *p, unsigned int group_id);
unsigned int plat_sched_get_group_id(struct task_struct *p);
unsigned long plat_task_util(struct task_struct *p);
bool plat_cpu_halted(int cpu);
struct cpumask *plat_cpu_halt_mask(void);
unsigned long plat_capacity_orig_of(int cpu);
bool plat_is_max_possible_cluster_cpu(int cpu);
int plat_find_idle_cpu_in_freq_domain(int cpu);
void plat_get_group_prefer_cpus(struct task_struct *p, struct cpumask *prefer_cpus);
unsigned long plat_get_group_prefer_util(struct task_struct *p);
void plat_core_ctl_update(void);
struct walt_related_thread_group *plat_lookup_related_thread_group(unsigned int group_id);

void plat_init_sched_cgroup_id(struct cgroup_subsys_state *css);
bool plat_is_relaxed_rt(struct task_struct *p);

#endif /* _OS_CPU_PLAT_COMMON_H_ */
