// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room os_cpu_plat_common driver for XRING O1 Linux 6.18.32-4k.
 *
 * Provides the 13-slot platform scheduler hook dispatch table, top-level
 * sched cgroup ID cache (top-app / foreground / background / audio),
 * relaxed-RT audio cgroup predicate, and fork timer_slack_ns normalizer.
 */
#define pr_fmt(fmt) "plat_hook: " fmt

#include <linux/cgroup.h>
#include <linux/cpumask.h>
#include <linux/module.h>
#include <linux/rcupdate.h>
#include <linux/rwsem.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/string.h>
#include <kernel/sched/sched.h>
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/sched.h>
#endif
#include <uapi/linux/sched.h>

#include "os_cpu_plat_common.h"

#define PLAT_HOOK_IDX_MASK	0xffU
#define PLAT_DEFAULT_SLACK_NS	50000ULL

struct plat_hook_entry g_plat_hook_table[PLAT_HOOK_MAX];
static DECLARE_RWSEM(g_table_rwsem);

static int plat_cgroup_ta_id = -1;
static int plat_cgroup_fg_id = -1;
static int plat_cgroup_bg_id = -1;
static int plat_cgroup_au_id = -1;

static unsigned int plat_sched_relaxed;
module_param_named(sched_relaxed, plat_sched_relaxed, uint, 0644);
MODULE_PARM_DESC(sched_relaxed, "Enable relaxed RT checks for audio cgroup");

static unsigned int plat_critical_rt_prio = 96;
module_param_named(critical_rt_prio, plat_critical_rt_prio, uint, 0644);
MODULE_PARM_DESC(critical_rt_prio, "Priority threshold for relaxed RT audio tasks");

static_assert(sizeof(struct walt_related_thread_group) == 0x148,
	      "walt_related_thread_group ABI size must match OS4 (0x148 B)");

int register_plat_func(unsigned int cmd, void *func)
{
	unsigned int idx = cmd & PLAT_HOOK_IDX_MASK;

	if (idx >= PLAT_HOOK_MAX || !func)
		return -EINVAL;

	down_write(&g_table_rwsem);
	if (g_plat_hook_table[idx].fn)
		pr_err("perf_actuator: register %u conflict\n", cmd);
	WRITE_ONCE(g_plat_hook_table[idx].id, cmd);
	smp_wmb();
	WRITE_ONCE(g_plat_hook_table[idx].fn, func);
	up_write(&g_table_rwsem);
	return 0;
}
EXPORT_SYMBOL_GPL(register_plat_func);

int unregister_plat_func(unsigned int cmd)
{
	unsigned int idx = cmd & PLAT_HOOK_IDX_MASK;
	int ret = 0;

	if (idx >= PLAT_HOOK_MAX)
		return -EINVAL;

	down_write(&g_table_rwsem);
	if (!g_plat_hook_table[idx].fn || g_plat_hook_table[idx].id != cmd) {
		pr_err("perf_actuator: unregister %u conflict\n", cmd);
		ret = -EINVAL;
	} else {
		WRITE_ONCE(g_plat_hook_table[idx].fn, NULL);
		smp_wmb();
		WRITE_ONCE(g_plat_hook_table[idx].id, 0);
	}
	up_write(&g_table_rwsem);
	/* Wait for in-flight RCU readers before caller module can unload .text */
	if (ret == 0)
		synchronize_rcu();
	return ret;
}
EXPORT_SYMBOL_GPL(unregister_plat_func);

int plat_sched_set_group_id(struct task_struct *p, unsigned int group_id)
{
	int (*fn)(struct task_struct *, unsigned int);
	int ret = 0;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_SCHED_SET_GROUP_ID].fn);
	if (fn)
		ret = fn(p, group_id);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_sched_set_group_id);

unsigned int plat_sched_get_group_id(struct task_struct *p)
{
	unsigned int (*fn)(struct task_struct *);
	unsigned int ret = 0;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_SCHED_GET_GROUP_ID].fn);
	if (fn)
		ret = fn(p);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_sched_get_group_id);

unsigned long plat_task_util(struct task_struct *p)
{
	unsigned long (*fn)(struct task_struct *);
	unsigned long ret = 0;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_TASK_UTIL].fn);
	if (fn)
		ret = fn(p);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_task_util);

bool plat_cpu_halted(int cpu)
{
	bool (*fn)(int);
	bool ret = false;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_CPU_HALTED].fn);
	if (fn)
		ret = fn(cpu);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_cpu_halted);

struct cpumask *plat_cpu_halt_mask(void)
{
	static struct cpumask empty_mask;
	struct cpumask *(*fn)(void);
	struct cpumask *ret = &empty_mask;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_CPU_HALT_MASK].fn);
	if (fn)
		ret = fn();
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_cpu_halt_mask);

unsigned long plat_capacity_orig_of(int cpu)
{
	unsigned long (*fn)(int);
	unsigned long ret = 0;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_CAPACITY_ORIG_OF].fn);
	if (fn)
		ret = fn(cpu);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_capacity_orig_of);

bool plat_is_max_possible_cluster_cpu(int cpu)
{
	bool (*fn)(int);
	bool ret = false;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_IS_MAX_POSSIBLE_CLUSTER_CPU].fn);
	if (fn)
		ret = fn(cpu);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_is_max_possible_cluster_cpu);

int plat_find_idle_cpu_in_freq_domain(int cpu)
{
	int (*fn)(int);
	int ret = -1;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_FIND_IDLE_CPU_IN_FREQ_DOMAIN].fn);
	if (fn)
		ret = fn(cpu);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_find_idle_cpu_in_freq_domain);

void plat_get_group_prefer_cpus(struct task_struct *p, struct cpumask *prefer_cpus)
{
	void (*fn)(struct task_struct *, struct cpumask *);

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_GET_GROUP_PREFER_CPUS].fn);
	if (fn) {
		fn(p, prefer_cpus);
		rcu_read_unlock();
		return;
	}
	rcu_read_unlock();
	if (prefer_cpus)
		cpumask_setall(prefer_cpus);
}
EXPORT_SYMBOL_GPL(plat_get_group_prefer_cpus);

unsigned long plat_get_group_prefer_util(struct task_struct *p)
{
	unsigned long (*fn)(struct task_struct *);
	unsigned long ret = 0;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_GET_GROUP_PREFER_UTIL].fn);
	if (fn)
		ret = fn(p);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_get_group_prefer_util);

void plat_core_ctl_update(void)
{
	void (*fn)(void);

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_CORE_CTL_UPDATE].fn);
	if (fn)
		fn();
	rcu_read_unlock();
}
EXPORT_SYMBOL_GPL(plat_core_ctl_update);

struct walt_related_thread_group *plat_lookup_related_thread_group(unsigned int group_id)
{
	struct walt_related_thread_group *(*fn)(unsigned int);
	struct walt_related_thread_group *ret = NULL;

	rcu_read_lock();
	fn = READ_ONCE(g_plat_hook_table[PLAT_HOOK_LOOKUP_RELATED_THREAD_GROUP].fn);
	if (fn)
		ret = fn(group_id);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL_GPL(plat_lookup_related_thread_group);

void plat_init_sched_cgroup_id(struct cgroup_subsys_state *css)
{
	struct cgroup *cgrp;
	const char *name;
	int id;

	if (!css)
		return;

	rcu_read_lock();
	cgrp = READ_ONCE(css->cgroup);
	if (!cgrp || cgrp->level != 1 || !cgrp->kn || !cgrp->kn->name) {
		rcu_read_unlock();
		return;
	}
	name = cgrp->kn->name;
	id = css->id;
	if (!strcmp(name, "top-app"))
		WRITE_ONCE(plat_cgroup_ta_id, id);
	else if (!strcmp(name, "foreground"))
		WRITE_ONCE(plat_cgroup_fg_id, id);
	else if (!strcmp(name, "background"))
		WRITE_ONCE(plat_cgroup_bg_id, id);
	else if (!strcmp(name, "audio"))
		WRITE_ONCE(plat_cgroup_au_id, id);
	pr_info("Identified sched cgroup: level=%d, name=%s, id=%d(ta=%d fg=%d bg=%d au=%d)\n",
		cgrp->level, name, id,
		READ_ONCE(plat_cgroup_ta_id),
		READ_ONCE(plat_cgroup_fg_id),
		READ_ONCE(plat_cgroup_bg_id),
		READ_ONCE(plat_cgroup_au_id));
	rcu_read_unlock();
}
EXPORT_SYMBOL_GPL(plat_init_sched_cgroup_id);

bool plat_is_relaxed_rt(struct task_struct *p)
{
	int css_id = -1;
	int au_id;

	if (!p || !READ_ONCE(plat_sched_relaxed))
		return false;
	if ((unsigned int)p->prio >= MAX_RT_PRIO)
		return false;
	if ((unsigned int)p->prio > READ_ONCE(plat_critical_rt_prio))
		return false;
	if (list_empty(&p->thread_node))
		return false;

#ifdef CONFIG_CGROUP_SCHED
	rcu_read_lock();
	{
		struct cgroup_subsys_state *css = task_css(p, cpu_cgrp_id);

		if (css)
			css_id = READ_ONCE(css->id);
	}
	rcu_read_unlock();
#endif
	au_id = READ_ONCE(plat_cgroup_au_id);
	return css_id != -1 && css_id == au_id;
}
EXPORT_SYMBOL_GPL(plat_is_relaxed_rt);

static void plat_fix_timer_slack_fork(void *unused, struct task_struct *p)
{
	if (!p)
		return;

	if (!p->default_timer_slack_ns)
		p->default_timer_slack_ns = PLAT_DEFAULT_SLACK_NS;

	if (!p->timer_slack_ns) {
		unsigned int policy = p->policy;

		if (policy != SCHED_FIFO && policy != SCHED_RR && policy != SCHED_DEADLINE)
			p->timer_slack_ns = p->default_timer_slack_ns;
	}
}

static int __init os_cpu_plat_common_init(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_rvh_finish_prio_fork, plat_fix_timer_slack_fork, NULL);
	if (ret) {
		pr_err("failed to register finish_prio_fork hook: %d\n", ret);
		return ret;
	}
	/* Restricted vendor hooks cannot be unregistered; keep module pinned. */
	__module_get(THIS_MODULE);
	return 0;
}

static void __exit os_cpu_plat_common_exit(void)
{
}

module_init(os_cpu_plat_common_init);
module_exit(os_cpu_plat_common_exit);

MODULE_DESCRIPTION("XRING O1 platform scheduler common hook dispatcher");
MODULE_LICENSE("GPL v2");
