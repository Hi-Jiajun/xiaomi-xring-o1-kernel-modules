// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room OS-CPU VIP Scheduler for XRING O1 Linux 6.18.32-4k / 7.x.
 *
 * Decoupled from retired Android-15 sched-walt internals; delegates platform
 * queries to os_cpu_plat_common and exposes all 19 OS4.0.5.0 ABI symbols
 * plus perf-actuator ioctl controls with zero Android vendor hooks.
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/arch_topology.h>
#include <linux/cpu.h>
#include <linux/cpumask.h>
#include <linux/err.h>
#include <linux/ioctl.h>
#include <linux/limits.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pid.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/string.h>
#include <linux/tracepoint.h>
#include <linux/uaccess.h>
#include <kernel/sched/sched.h>

#include <soc/xring/perf_actuator.h>

#include "os_cpu_plat_common.h"
#include "os_cpu_vip_sched.h"

#define CREATE_TRACE_POINTS
#include "trace_os_cpu_vip_sched.h"

#define VIP_STARVE_GRACE_NS			(1000000ULL)
#define VIP_DEFAULT_WAIT_TIME_THRES_NS		(50000000ULL)
#define VIP_DEFAULT_VIP_WAIT_TIME_THRES_NS	(3000000ULL)
#define VIP_OPT_WAIT_UTIL_THRES			(SCHED_CAPACITY_SCALE >> 2)

#define VIP_ACTUATOR_SET_WAIT_THRES_IDX		36

struct vip_io_cfg {
	pid_t pid;
	unsigned int prio;
};

struct vip_wait_thres_cfg {
	u64 wait_time_thres;
	u64 vip_wait_time_thres;
};

#define CMD_SET_VIP_PRIO \
	PERF_W_CMD(SET_VIP_PRIO, struct vip_io_cfg)
#define CMD_SET_VIP_WAIT_THRES \
	PERF_W_CMD(VIP_ACTUATOR_SET_WAIT_THRES_IDX, struct vip_wait_thres_cfg)

static_assert(offsetof(struct xr_vip_task_vendor_data, last_wake_ts) == 0x120,
	      "last_wake_ts offset must match OS4 (0x120)");
static_assert(offsetof(struct xr_vip_task_vendor_data, last_enqueued_ts) == 0x130,
	      "last_enqueued_ts offset must match OS4 (0x130)");
static_assert(offsetof(struct xr_vip_task_vendor_data, vip) == 0x210,
	      "vip_task offset must match OS4 (0x210)");
static_assert(offsetof(struct vip_task, entry) == 0x8,
	      "vip_task.entry offset must match OS4 (0x8)");
static_assert(CMD_SET_VIP_PRIO == 0x4008781eU,
	      "CMD_SET_VIP_PRIO must match OS4 0x4008781e");
static_assert(CMD_SET_VIP_WAIT_THRES == 0x40107824U,
	      "CMD_SET_VIP_WAIT_THRES must match OS4 0x40107824");
#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
static_assert(sizeof(vendor_data_pad) >= sizeof(struct xr_vip_task_vendor_data),
	      "vendor_data_pad must accommodate xr_vip_task_vendor_data");
#endif

static DEFINE_PER_CPU(struct vip_rq, vip_rq);

struct vip_stats {
	atomic_t nr_running;
};

static struct vip_stats sys_vip_stats;
static DEFINE_MUTEX(vip_update_lock);

static u64 g_wait_time_thres = VIP_DEFAULT_WAIT_TIME_THRES_NS;
static u64 g_vip_wait_time_thres = VIP_DEFAULT_VIP_WAIT_TIME_THRES_NS;

static bool g_vip_vendor_data_ready;
static atomic_t g_vip_sched_hooks_active = ATOMIC_INIT(0);
static atomic_t g_vip_exiting = ATOMIC_INIT(0);
static struct tracepoint *g_tp_sched_process_free;
static bool g_cmd_vip_prio_registered;
static bool g_cmd_vip_wait_thres_registered;

static inline struct xr_vip_task_vendor_data *vip_ts_to_vendor(struct task_struct *p)
{
	if (!p)
		return NULL;
#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
	if (p != &init_task && !READ_ONCE(g_vip_vendor_data_ready))
		return NULL;
	return (struct xr_vip_task_vendor_data *)android_task_vendor_data(p);
#else
	/*
	 * Without CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE, stock android_vendor_data1
	 * is only 512B (< 0x228 required by xr_vip_task_vendor_data) and absent on
	 * non-GKI Linux 7.x; fail closed rather than overflowing task_struct.
	 */
	return NULL;
#endif
}

static inline struct vip_task *task_to_vip(struct task_struct *p)
{
	struct xr_vip_task_vendor_data *vd = vip_ts_to_vendor(p);

	if (!vd)
		return NULL;
	return &vd->vip;
}

static inline struct task_struct *vip_to_task(struct vip_task *vip)
{
	struct xr_vip_task_vendor_data *vd;

	if (!vip)
		return NULL;
	vd = container_of(vip, struct xr_vip_task_vendor_data, vip);
#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
	if ((void *)vd == (void *)&vendor_data_pad[0])
		return &init_task;
	return ((struct task_struct *)vd) - 1;
#else
	return NULL;
#endif
}

static inline struct task_struct *vip_find_process_by_pid(pid_t pid)
{
	return pid ? find_task_by_vpid(pid) : current;
}

static inline bool is_fair_task(struct task_struct *p)
{
	return p->prio >= MAX_RT_PRIO && !is_idle_task(p) && !task_on_scx(p);
}

static inline bool is_dl_rt_task(struct task_struct *p)
{
	return p->prio < MAX_RT_PRIO;
}

static inline int has_vip_running(void)
{
	return atomic_read(&sys_vip_stats.nr_running);
}

static int vip_rq_highest_prio(struct vip_rq *vrq)
{
	struct vip_task *vip;

	if (list_empty(&vrq->vip_list))
		return 0;

	vip = list_first_entry(&vrq->vip_list, struct vip_task, entry);
	return vip->prio;
}

static bool optimistic_wait(struct task_struct *next)
{
	return plat_task_util(next) < VIP_OPT_WAIT_UTIL_THRES;
}

static enum vip_preempt_type vip_preempt_classify(struct task_struct *prev,
						  struct task_struct *next,
						  struct rq *rq)
{
	struct vip_task *p_vip = task_to_vip(prev);
	struct vip_task *n_vip = task_to_vip(next);
	struct vip_rq *vrq = &per_cpu(vip_rq, cpu_of(rq));

	if (!p_vip || !n_vip)
		return VIP_PREEMPT_NONE;

	if (prev == next || !vrq->nr_running)
		return VIP_PREEMPT_NONE;

	if (!n_vip->prio && !is_dl_rt_task(next))
		return VIP_PREEMPT_NONE;

	if (prev->on_rq && !prev->se.sched_delayed) {
		if (p_vip->prio && !optimistic_wait(next))
			return VIP_PREEMPT_VIP;
		return VIP_PREEMPT_OTHER;
	}

	return vrq->vip_preempt;
}

static int vip_find_idle_cpu(const struct cpumask *mask)
{
	int cpu;

	for_each_cpu(cpu, mask) {
		if (available_idle_cpu(cpu))
			return cpu;
	}
	return -1;
}

static void find_relaxed_target(struct cpumask *target, struct task_struct *p)
{
	struct cpumask tmp;
	struct vip_rq *vrq;
	struct vip_task *vip;
	int i, l_prio = INT_MAX;

	if (cpumask_empty(target))
		return;

	cpumask_clear(&tmp);
	vip = task_to_vip(p);
	if (!vip)
		return;

	for_each_cpu(i, target) {
		vrq = &per_cpu(vip_rq, i);
		if (vrq->h_prio > vip->prio)
			continue;

		if (cpu_rq(i)->rt.rt_nr_running)
			continue;

		if (vrq->h_prio < l_prio) {
			l_prio = vrq->h_prio;
			cpumask_clear(&tmp);
		}

		if (vrq->h_prio == l_prio)
			cpumask_set_cpu(i, &tmp);
	}

	cpumask_copy(target, &tmp);
}

static void find_fits_target(struct cpumask *target, struct task_struct *p)
{
	struct cpumask tmp;
	int i;

	if (cpumask_empty(target))
		return;

	cpumask_clear(&tmp);
	for_each_cpu(i, target) {
		if (arch_scale_cpu_capacity(i) < plat_get_group_prefer_util(p))
			continue;

		cpumask_set_cpu(i, &tmp);
	}

	cpumask_copy(target, &tmp);
}

static int find_vip_cpu(struct task_struct *p)
{
	int target_cpu = -1;
	struct cpumask target_mask, rtg_mask, trace_mask;
	struct cpumask *halt_mask;
	bool repick = false;

	cpumask_clear(&target_mask);
	cpumask_clear(&rtg_mask);
	cpumask_clear(&trace_mask);

	if (!p) {
		WARN_ONCE(1, "task is NULL\n");
		return -1;
	}

again:
	cpumask_and(&target_mask, p->cpus_ptr, cpu_online_mask);

	halt_mask = plat_cpu_halt_mask();
	if (halt_mask)
		cpumask_andnot(&target_mask, &target_mask, halt_mask);

	if (repick) {
		find_fits_target(&target_mask, p);
		goto pick_idle;
	}

	plat_get_group_prefer_cpus(p, &rtg_mask);
	if (trace_find_vip_cpu_enabled())
		cpumask_copy(&trace_mask, &rtg_mask);

	cpumask_and(&rtg_mask, &target_mask, &rtg_mask);
	if (cpumask_empty(&rtg_mask)) {
		repick = true;
		goto again;
	}
	cpumask_copy(&target_mask, &rtg_mask);

pick_idle:
	target_cpu = vip_find_idle_cpu(&target_mask);
	if (target_cpu >= 0)
		goto done;

	find_relaxed_target(&target_mask, p);
	if (cpumask_empty(&target_mask) && !repick) {
		repick = true;
		goto again;
	}

	if (!cpumask_empty(&target_mask))
		target_cpu = cpumask_any_distribute(&target_mask);

done:
	trace_find_vip_cpu(p->pid, &target_mask, target_cpu, p->cpus_ptr,
			   plat_cpu_halt_mask(), &trace_mask, repick);

	return target_cpu;
}

static void vip_detach_task(struct task_struct *p, struct rq *src_rq,
			    struct rq *dst_rq)
{
	deactivate_task(src_rq, p, 0);
	set_task_cpu(p, cpu_of(dst_rq));
}

static void vip_attach_task(struct task_struct *p, struct rq *rq)
{
	WARN_ON(task_rq(p) != rq);
	activate_task(rq, p, 0);
	wakeup_preempt(rq, p, 0);
}

static int find_emerg_cpu(void)
{
	struct vip_rq *vrq;
	int cpu, emerg = -1;
	int trace_preempt = 0, trace_nr_running = 0;
	unsigned long flags;

	for_each_online_cpu(cpu) {
		raw_spin_lock_irqsave(&cpu_rq(cpu)->__lock, flags);

		vrq = &per_cpu(vip_rq, cpu);
		if (vrq->vip_preempt == VIP_PREEMPT_VIP) {
			trace_find_emerg_cpu(cpu, vrq->vip_preempt, vrq->nr_running);
			raw_spin_unlock_irqrestore(&cpu_rq(cpu)->__lock, flags);
			return cpu;
		}

		if (vrq->nr_running <= 1)
			goto next;

		emerg = cpu;
		if (trace_find_emerg_cpu_enabled()) {
			trace_preempt = vrq->vip_preempt;
			trace_nr_running = vrq->nr_running;
		}

next:
		raw_spin_unlock_irqrestore(&cpu_rq(cpu)->__lock, flags);
	}

	trace_find_emerg_cpu(emerg, trace_preempt, trace_nr_running);
	return emerg;
}

enum {
	MIGRATE_OK = 0,
	MIGRATE_NOT_ALLOW,
	MIGRATE_RUNNING,
	MIGRATE_H_PRIO,
	MIGRATE_L_CAP,
	MIGRATE_RTG,
};

static bool can_migrate_vip(struct task_struct *p, struct vip_task *vip,
			    struct vb_env *env)
{
	int cpu;
	bool migrate = true;
	int reason = MIGRATE_OK;
	struct cpumask rtg_mask;

	if (!p || !vip || !env)
		return false;

	cpu = env->dst_cpu;
	if (!cpumask_test_cpu(cpu, p->cpus_ptr)) {
		reason = MIGRATE_NOT_ALLOW;
		goto done;
	}

	if (p->on_cpu == 1) {
		reason = MIGRATE_RUNNING;
		goto done;
	}

	if (vip->prio <= env->dst_vrq->h_prio) {
		reason = MIGRATE_H_PRIO;
		goto done;
	}

	if (plat_capacity_orig_of(cpu) < plat_task_util(p)) {
		reason = MIGRATE_L_CAP;
		goto done;
	}

	cpumask_clear(&rtg_mask);
	plat_get_group_prefer_cpus(p, &rtg_mask);
	if (!cpumask_test_cpu(cpu, &rtg_mask) &&
	    env->src_vrq->vip_preempt != VIP_PREEMPT_VIP) {
		reason = MIGRATE_RTG;
		goto done;
	}

done:
	if (reason != MIGRATE_OK)
		migrate = false;

	trace_can_migrate_vip(cpu, p->pid, vip->prio, migrate, reason);
	return migrate;
}

static int vip_balance(int this_cpu, struct rq *this_rq)
{
	struct task_struct *p;
	struct vip_task *tmp;
	unsigned long flags;
	struct vb_env env = {
		.dst_rq = this_rq,
		.dst_cpu = this_cpu,
		.dst_vrq = &per_cpu(vip_rq, this_cpu),
		.task = NULL,
	};

	env.src_cpu = find_emerg_cpu();
	if (env.src_cpu < 0 || env.src_cpu == this_cpu)
		return 0;

	env.src_rq = cpu_rq(env.src_cpu);

	raw_spin_lock_irqsave(&env.src_rq->__lock, flags);
	env.src_vrq = &per_cpu(vip_rq, env.src_cpu);

	list_for_each_entry_reverse(tmp, &env.src_vrq->vip_list, entry) {
		p = vip_to_task(tmp);
		if (!p || p->se.sched_delayed || task_is_blocked(p))
			continue;
		if (task_current_donor(env.src_rq, p) && !task_current(env.src_rq, p))
			continue;
		if (can_migrate_vip(p, tmp, &env)) {
			env.task = p;
			break;
		}
	}

	if (env.task)
		vip_detach_task(env.task, env.src_rq, env.dst_rq);
	raw_spin_unlock_irqrestore(&env.src_rq->__lock, flags);

	raw_spin_lock_irqsave(&env.dst_rq->__lock, flags);
	if (env.task)
		vip_attach_task(env.task, env.dst_rq);
	raw_spin_unlock_irqrestore(&env.dst_rq->__lock, flags);

	trace_vip_balance(&env);
	return env.task ? 1 : 0;
}

static int vip_balance_commit(struct vip_rq *vrq)
{
	int ret = 0;

	if (atomic_read(&g_vip_exiting) || !cpu_active(vrq->cpu) ||
	    !has_vip_running() || vrq->doing_balance)
		return ret;

	vrq->doing_balance = true;
	ret = vip_balance(vrq->cpu, cpu_rq(vrq->cpu));
	vrq->doing_balance = false;

	return ret;
}

static void vip_csd_func(void *info)
{
	struct vip_rq *vrq = info;
	unsigned int flags;

	flags = atomic_fetch_andnot(VIP_BALANCE_KICK, &vrq->kick_flags);
	WARN_ON(!(flags & VIP_BALANCE_KICK));
	if (!atomic_read(&g_vip_exiting))
		vip_balance_commit(vrq);
}

static void kick_vip_balance(struct vip_rq *vrq, struct task_struct *p)
{
	struct vip_rq *t_vrq;
	int cpu;
	unsigned int flags;

	if (atomic_read(&g_vip_exiting) || !vrq || !is_vip_task(p) ||
	    !cpu_active(vrq->cpu))
		return;

	cpu = find_vip_cpu(p);
	if (cpu >= 0 && cpu != vrq->cpu) {
		t_vrq = &per_cpu(vip_rq, cpu);
		flags = atomic_fetch_or(VIP_BALANCE_KICK, &t_vrq->kick_flags);
		if (flags & VIP_BALANCE_KICK)
			return;

		trace_kick_vip_balance(vrq->cpu, cpu, p->pid, false);
		if (smp_call_function_single_async(cpu, &t_vrq->csd) != 0)
			atomic_andnot(VIP_BALANCE_KICK, &t_vrq->kick_flags);
	}
}

static inline bool vip_entry_linked(const struct list_head *entry)
{
	return entry->next && entry->prev && !list_empty(entry);
}

static void enqueue_vip_task(struct rq *rq, struct task_struct *p)
{
	struct vip_rq *vrq;
	struct vip_task *tmp, *vip;

	if (!rq || !p)
		return;

	vip = task_to_vip(p);
	if (!vip || !vip->prio)
		return;
	if (!vip->entry.next || !vip->entry.prev)
		INIT_LIST_HEAD(&vip->entry);
	if (!list_empty(&vip->entry))
		return;

	vrq = &per_cpu(vip_rq, cpu_of(rq));

	list_for_each_entry(tmp, &vrq->vip_list, entry) {
		if (vip->prio > tmp->prio)
			break;
	}

	list_add(&vip->entry, tmp->entry.prev);
	vrq->h_prio = vip_rq_highest_prio(vrq);
	vrq->nr_running++;
	atomic_inc(&sys_vip_stats.nr_running);

	trace_queue_vip_task(true, cpu_of(rq), vrq, p->pid);
}

static void dequeue_vip_task(struct rq *rq, struct task_struct *p)
{
	struct vip_rq *vrq;
	struct vip_task *vip, *iter;
	bool found = false;

	if (!rq || !p)
		return;

	vip = task_to_vip(p);
	if (!vip || !vip_entry_linked(&vip->entry))
		return;

	vrq = &per_cpu(vip_rq, cpu_of(rq));
	list_for_each_entry(iter, &vrq->vip_list, entry) {
		if (iter == vip) {
			found = true;
			break;
		}
	}
	if (!found)
		return;

	list_del_init(&vip->entry);
	vrq->h_prio = vip_rq_highest_prio(vrq);
	if (vrq->nr_running > 0)
		vrq->nr_running--;
	if (atomic_read(&sys_vip_stats.nr_running) > 0)
		atomic_dec(&sys_vip_stats.nr_running);

	trace_queue_vip_task(false, cpu_of(rq), vrq, p->pid);
}

bool is_vip_task(struct task_struct *p)
{
	struct vip_task *vip = task_to_vip(p);

	if (!vip)
		return false;
	return !!vip->prio;
}
EXPORT_SYMBOL(is_vip_task);

int find_vip_preempt_cpu(const cpumask_t *mask)
{
	int cpu;
	struct vip_rq *vrq;

	if (!mask)
		return -1;

	/* Matches OS4 os_cpu_vip_sched.ko: any CPU with vip_preempt != VIP_PREEMPT_NONE. */
	for_each_cpu(cpu, mask) {
		vrq = &per_cpu(vip_rq, cpu);
		if (vrq->vip_preempt != VIP_PREEMPT_NONE)
			return cpu;
	}
	return -1;
}
EXPORT_SYMBOL(find_vip_preempt_cpu);

int set_vip_prio_locked(struct task_struct *p, int prio, bool set_orig)
{
	struct rq *rq;
	struct vip_task *vip;
	bool queued;

	if (!p || prio < 0)
		return -EINVAL;

	rq = task_rq(p);
	lockdep_assert_rq_held(rq);

	vip = task_to_vip(p);
	if (!vip)
		return -EOPNOTSUPP;
	if (!vip->entry.next || !vip->entry.prev)
		INIT_LIST_HEAD(&vip->entry);

	queued = is_fair_task(p) && task_on_rq_queued(p) && !p->se.sched_delayed;
	if (queued || vip_entry_linked(&vip->entry)) {
		update_rq_clock(rq);
		dequeue_vip_task(rq, p);
	}

	vip->prio = prio;
	if (set_orig)
		vip->orig_prio = prio;

	/*
	 * Only link task_struct into per-CPU vip_rq when a scheduler lifecycle
	 * consumer is actively driving enqueue/dequeue; in standalone mode,
	 * updating vip->prio without stranding an un-dequeued list node prevents
	 * task-exit UAF and cross-CPU migration corruption.
	 */
	if (queued && prio > 0 && atomic_read(&g_vip_sched_hooks_active) &&
	    !atomic_read(&g_vip_exiting))
		enqueue_vip_task(rq, p);

	trace_set_vip_prio(p->pid, vip->prio, vip->orig_prio);
	return 0;
}
EXPORT_SYMBOL(set_vip_prio_locked);

int get_vip_prio(struct task_struct *p)
{
	struct vip_task *vip;

	if (!p)
		return 0;

	vip = task_to_vip(p);
	if (!vip)
		return 0;

	return vip->prio;
}
EXPORT_SYMBOL(get_vip_prio);

int set_vip_prio(struct task_struct *p, int prio, bool set_orig)
{
	struct rq_flags rf;
	struct rq *rq;
	int ret;

	if (!p || prio < 0)
		return -EINVAL;

	rq = task_rq_lock(p, &rf);
	ret = set_vip_prio_locked(p, prio, set_orig);
	task_rq_unlock(rq, p, &rf);

	return ret;
}
EXPORT_SYMBOL(set_vip_prio);

void inherit_vip_prio(struct task_struct *src_p, struct task_struct *dst_p)
{
	struct vip_task *tmp;

	if (!src_p || !dst_p)
		return;

	tmp = task_to_vip(src_p);
	if (!tmp || !tmp->prio)
		return;

	set_vip_prio(dst_p, tmp->prio, false);
}
EXPORT_SYMBOL(inherit_vip_prio);

void restore_vip_prio(struct task_struct *p)
{
	struct vip_task *tmp;

	if (!p)
		return;

	tmp = task_to_vip(p);
	if (!tmp)
		return;

	set_vip_prio(p, tmp->orig_prio, false);
}
EXPORT_SYMBOL(restore_vip_prio);

void vip_sched_enqueue_task_fair(struct rq *rq, struct task_struct *p, int flags)
{
	(void)flags;
	if (atomic_read(&g_vip_exiting))
		return;
	atomic_set(&g_vip_sched_hooks_active, 1);
	enqueue_vip_task(rq, p);
}
EXPORT_SYMBOL(vip_sched_enqueue_task_fair);

void vip_sched_dequeue_task_fair(struct rq *rq, struct task_struct *p, int flags)
{
	(void)flags;
	if (!atomic_read(&g_vip_exiting))
		atomic_set(&g_vip_sched_hooks_active, 1);
	dequeue_vip_task(rq, p);
}
EXPORT_SYMBOL(vip_sched_dequeue_task_fair);

void vip_sched_select_task_rq_fair(struct task_struct *p, int prev_cpu,
				   int sd_flag, int wake_flags, int *target_cpu)
{
	struct vip_task *vip = task_to_vip(p);

	(void)prev_cpu;
	(void)sd_flag;
	(void)wake_flags;

	if (vip && vip->prio)
		*target_cpu = find_vip_cpu(p);
}
EXPORT_SYMBOL(vip_sched_select_task_rq_fair);

static u64 vip_task_wait_time(struct rq *rq, struct task_struct *t, u64 now)
{
	struct vip_rq *vrq;
	struct xr_vip_task_vendor_data *vd;
	u64 last_ts;

	if (!t)
		return 0;

	vrq = &per_cpu(vip_rq, cpu_of(rq));
	if (t == rq->curr && (now - vrq->starve_ts) > VIP_STARVE_GRACE_NS)
		return 0;

	vd = vip_ts_to_vendor(t);
	if (!vd)
		return 0;

	last_ts = max(vd->last_wake_ts, vd->last_enqueued_ts);
	return (now > last_ts) ? (now - last_ts) : 0;
}

void vip_sched_replace_next_task_fair(struct rq *rq, struct task_struct **p,
				      struct task_struct *prev)
{
	struct vip_rq *vrq = &per_cpu(vip_rq, cpu_of(rq));
	struct vip_task *vip;
	struct task_struct *orig_task;
	struct task_struct *task = NULL;
	u64 now, orig_wait, vip_wait;

	if (list_empty(&vrq->vip_list))
		return;

	orig_task = *p;
	if (orig_task && orig_task->nr_cpus_allowed == 1) {
		trace_vip_replace_next_task(orig_task, 0, orig_task->pid, 0);
		return;
	}

	while (!list_empty(&vrq->vip_list)) {
		vip = list_first_entry(&vrq->vip_list, struct vip_task, entry);
		task = vip_to_task(vip);
		if (!task)
			return;
		if (!task->se.sched_delayed)
			break;
		dequeue_vip_task(rq, task);
		task = NULL;
	}

	if (!task)
		return;

	if (task != prev && (task->on_cpu == 1 || task->on_rq == 0 ||
			     task->on_rq == TASK_ON_RQ_MIGRATING ||
			     task_cpu(task) != cpu_of(rq))) {
		panic("replace task error, pid=%d, on_cpu=%d, on_rq=%d, task_cpu=%d, cpu=%d\n",
		      task->pid, task->on_cpu, task->on_rq, task_cpu(task), cpu_of(rq));
	}

	now = rq_clock(rq);
	orig_wait = vip_task_wait_time(rq, orig_task, now);
	vip_wait = vip_task_wait_time(rq, task, now);

	if (orig_task && orig_wait > READ_ONCE(g_wait_time_thres) &&
	    vip_wait < READ_ONCE(g_vip_wait_time_thres)) {
		if (rq->curr != orig_task)
			vrq->starve_ts = now;
		trace_vip_replace_next_task(orig_task, 0, orig_task->pid, orig_wait);
		return;
	}

	*p = task;
	trace_vip_replace_next_task(task, vip->prio,
				    orig_task ? orig_task->pid : -1, orig_wait);
}
EXPORT_SYMBOL(vip_sched_replace_next_task_fair);

void vip_sched_check_preempt_wakeup(struct rq *rq, struct task_struct *p,
				    bool *preempt, bool *nopreempt,
				    int wake_flags, struct sched_entity *se,
				    struct sched_entity *pse)
{
	struct vip_task *vip = task_to_vip(p);
	struct vip_task *c_vip = task_to_vip(rq->curr);
	struct vip_rq *vrq = &per_cpu(vip_rq, cpu_of(rq));

	(void)wake_flags;
	(void)se;
	(void)pse;

	if (vrq->h_prio)
		*nopreempt = true;

	if (vip && c_vip && vip->prio > c_vip->prio) {
		*preempt = true;
		trace_vip_preempt_curr(rq->curr->pid, p->pid, vip->prio);
	}
}
EXPORT_SYMBOL(vip_sched_check_preempt_wakeup);

void vip_sched_schedule(struct task_struct *prev, struct task_struct *next,
			struct rq *rq)
{
	struct vip_rq *vrq = &per_cpu(vip_rq, cpu_of(rq));
	struct vip_task *p_vip = task_to_vip(prev);
	struct vip_task *n_vip = task_to_vip(next);
	struct vip_task *last;

	if (!p_vip || !n_vip)
		return;

	vrq->vip_preempt = vip_preempt_classify(prev, next, rq);
	trace_vip_schedule(prev->pid, p_vip->prio, next->pid, n_vip->prio,
			   vrq->vip_preempt, (int)plat_task_util(next));

	if (vrq->vip_preempt == VIP_PREEMPT_VIP) {
		if (unlikely(list_empty(&vrq->vip_list)))
			return;

		last = list_last_entry(&vrq->vip_list, struct vip_task, entry);
		kick_vip_balance(vrq, vip_to_task(last));
	}
}
EXPORT_SYMBOL(vip_sched_schedule);

void vip_sched_scheduler_tick(struct rq *rq)
{
	int cpu = cpu_of(rq);
	struct vip_rq *vrq = &per_cpu(vip_rq, cpu);
	struct vip_task *last;

	if (!vrq->nr_running) {
		vrq->vip_preempt = VIP_PREEMPT_NONE;
		if (!plat_cpu_halted(cpu))
			vip_balance_commit(vrq);
	}

	raw_spin_lock(&rq->__lock);
	if (vrq->nr_running && !is_vip_task(rq->curr) && !is_idle_task(rq->curr))
		vrq->vip_preempt = VIP_PREEMPT_VIP;

	if (vrq->nr_running >= 2) {
		if (plat_find_idle_cpu_in_freq_domain(cpu) < 0)
			vrq->vip_preempt = VIP_PREEMPT_VIP;

		if (!list_empty(&vrq->vip_list)) {
			last = list_last_entry(&vrq->vip_list, struct vip_task, entry);
			kick_vip_balance(vrq, vip_to_task(last));
		}
	}
	raw_spin_unlock(&rq->__lock);
}
EXPORT_SYMBOL(vip_sched_scheduler_tick);

int vip_sched_newidle_balance(struct rq *rq)
{
	struct vip_rq *vrq = &per_cpu(vip_rq, cpu_of(rq));

	return vip_balance_commit(vrq);
}
EXPORT_SYMBOL(vip_sched_newidle_balance);

void vip_init_rq(int cpu)
{
	struct vip_rq *vrq = &per_cpu(vip_rq, cpu);

	vrq->cpu = cpu;
	vrq->h_prio = 0;
	vrq->nr_running = 0;
	vrq->sync_waiting = false;
	vrq->vip_preempt = VIP_PREEMPT_NONE;
	INIT_LIST_HEAD(&vrq->vip_list);
	vrq->doing_balance = false;
	INIT_CSD(&vrq->csd, vip_csd_func, vrq);
	atomic_set(&vrq->kick_flags, 0);
	vrq->starve_ts = 0;
}
EXPORT_SYMBOL(vip_init_rq);

void vip_init_task(struct task_struct *p)
{
	struct vip_task *vip = task_to_vip(p);

	if (!vip)
		return;

	vip->prio = 0;
	vip->orig_prio = 0;
	INIT_LIST_HEAD(&vip->entry);
}
EXPORT_SYMBOL(vip_init_task);

bool is_vip_cpu(int cpu)
{
	struct vip_rq *vrq = &per_cpu(vip_rq, cpu);

	return vrq->nr_running > 0;
}
EXPORT_SYMBOL(is_vip_cpu);

int vip_cpu_hprio(int cpu)
{
	struct vip_rq *vrq = &per_cpu(vip_rq, cpu);

	return vrq->h_prio;
}
EXPORT_SYMBOL(vip_cpu_hprio);

static int perf_actuator_set_vip_prio(void __user *uarg)
{
	struct vip_io_cfg cfg = { 0 };
	struct task_struct *p;
	int ret;

	if (copy_from_user(&cfg, uarg, sizeof(cfg)))
		return -EFAULT;

	if ((int)cfg.prio < 0)
		return -EINVAL;

	rcu_read_lock();
	p = vip_find_process_by_pid(cfg.pid);
	if (!p) {
		rcu_read_unlock();
		return -ESRCH;
	}
	get_task_struct(p);
	rcu_read_unlock();

	ret = set_vip_prio(p, (int)cfg.prio, true);
	put_task_struct(p);
	return ret;
}

static int perf_actuator_set_vip_wait_thres(void __user *uarg)
{
	struct vip_wait_thres_cfg cfg = { 0 };

	if (copy_from_user(&cfg, uarg, sizeof(cfg)))
		return -EFAULT;

	mutex_lock(&vip_update_lock);
	WRITE_ONCE(g_wait_time_thres, cfg.wait_time_thres);
	WRITE_ONCE(g_vip_wait_time_thres, cfg.vip_wait_time_thres);
	mutex_unlock(&vip_update_lock);
	return 0;
}

static void vip_noop_ipi(void *info)
{
	(void)info;
}

static void vip_sched_process_free_probe(void *data, struct task_struct *p)
{
	struct vip_task *vip;
	int cpu;

	(void)data;
	vip = task_to_vip(p);
	if (!vip)
		return;

	if (vip_entry_linked(&vip->entry)) {
		for_each_possible_cpu(cpu) {
			struct rq *rq = cpu_rq(cpu);
			unsigned long flags;

			raw_spin_lock_irqsave(&rq->__lock, flags);
			dequeue_vip_task(rq, p);
			raw_spin_unlock_irqrestore(&rq->__lock, flags);
			if (!vip_entry_linked(&vip->entry))
				break;
		}
	}
	vip->prio = 0;
	vip->orig_prio = 0;
}

static void vip_find_tp_cb(struct tracepoint *tp, void *priv)
{
	struct tracepoint **out = priv;

	if (!*out && tp && tp->name && !strcmp(tp->name, "sched_process_free"))
		*out = tp;
}

static bool __init vip_probe_vendor_data_ready(void)
{
#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
	const size_t need = sizeof(struct task_struct) +
			    sizeof(struct xr_vip_task_vendor_data);
	struct task_struct *t = current;

	if (t && t != &init_task && !is_vmalloc_addr(t)) {
		struct folio *folio = virt_to_folio(t);

		if (folio && folio_test_slab(folio)) {
			struct kmem_cache *cache =
				(struct kmem_cache *)folio_page(folio, 0)->compound_head;

			if (cache) {
				unsigned int obj_size = kmem_cache_size(cache);

				if (obj_size >= need)
					return true;
				pr_warn("task_struct slab size %u < %zu (missing android_arch_task_struct_size); VIP per-task storage disabled\n",
					obj_size, need);
				return false;
			}
		}
	}
	pr_warn("unable to verify dynamic task_struct vendor slab size; VIP per-task storage disabled\n");
	return false;
#else
	return false;
#endif
}

static int __init os_cpu_vip_sched_init(void)
{
	struct tracepoint *tp = NULL;
	int cpu;

	atomic_set(&g_vip_exiting, 0);
	atomic_set(&g_vip_sched_hooks_active, 0);
	atomic_set(&sys_vip_stats.nr_running, 0);
	WRITE_ONCE(g_vip_vendor_data_ready, vip_probe_vendor_data_ready());
	for_each_possible_cpu(cpu)
		vip_init_rq(cpu);

	for_each_kernel_tracepoint(vip_find_tp_cb, &tp);
	if (tp && tracepoint_probe_register(tp, vip_sched_process_free_probe, NULL) == 0)
		g_tp_sched_process_free = tp;

	g_cmd_vip_prio_registered =
		register_perf_actuator(CMD_SET_VIP_PRIO, perf_actuator_set_vip_prio) == 0;
	g_cmd_vip_wait_thres_registered =
		register_perf_actuator(CMD_SET_VIP_WAIT_THRES, perf_actuator_set_vip_wait_thres) == 0;
	return 0;
}

static void __exit os_cpu_vip_sched_exit(void)
{
	int cpu;

	atomic_set(&g_vip_exiting, 1);
	smp_mb();

	if (g_cmd_vip_wait_thres_registered) {
		unregister_perf_actuator(CMD_SET_VIP_WAIT_THRES);
		g_cmd_vip_wait_thres_registered = false;
	}
	if (g_cmd_vip_prio_registered) {
		unregister_perf_actuator(CMD_SET_VIP_PRIO);
		g_cmd_vip_prio_registered = false;
	}
	if (g_tp_sched_process_free) {
		tracepoint_probe_unregister(g_tp_sched_process_free,
					    vip_sched_process_free_probe, NULL);
		tracepoint_synchronize_unregister();
		g_tp_sched_process_free = NULL;
	}

	/* Ensure all queued async vip_csd_func IPIs complete before .text unmap. */
	cpus_read_lock();
	for_each_online_cpu(cpu)
		(void)smp_call_function_single(cpu, vip_noop_ipi, NULL, 1);
	cpus_read_unlock();

	for_each_possible_cpu(cpu) {
		struct rq *rq = cpu_rq(cpu);
		struct vip_rq *vrq = &per_cpu(vip_rq, cpu);
		struct vip_task *vip, *tmp;
		unsigned long flags;

		raw_spin_lock_irqsave(&rq->__lock, flags);
		list_for_each_entry_safe(vip, tmp, &vrq->vip_list, entry) {
			list_del_init(&vip->entry);
			vip->prio = 0;
			vip->orig_prio = 0;
		}
		vrq->h_prio = 0;
		vrq->nr_running = 0;
		vrq->vip_preempt = VIP_PREEMPT_NONE;
		atomic_set(&vrq->kick_flags, 0);
		raw_spin_unlock_irqrestore(&rq->__lock, flags);
	}
	atomic_set(&g_vip_sched_hooks_active, 0);
	atomic_set(&sys_vip_stats.nr_running, 0);
	synchronize_rcu();
}

module_init(os_cpu_vip_sched_init);
module_exit(os_cpu_vip_sched_exit);

MODULE_DESCRIPTION("OS-CPU VIP Scheduler for XRING O1");
MODULE_LICENSE("GPL");
