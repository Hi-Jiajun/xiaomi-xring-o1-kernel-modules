// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2022-2023, X-Ring technologies Inc., All rights reserved.
 */

#define pr_fmt(fmt) "walt-rt: " fmt

#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/sched.h>
#endif

#include "walt.h"
#include "trace.h"

static DEFINE_PER_CPU(cpumask_var_t, walt_local_cpu_mask);
DEFINE_PER_CPU(u64, rt_task_arrival_time) = 0;
static bool long_running_rt_task_trace_rgstrd;

#define ARRIVAL_HIST_SIZE	8
#define ARRIVAL_MIN_SAMPLES	5
#define ARRIVAL_VARIANCE_THRES	400ULL
#define ARRIVAL_STDDEV_DIV	6ULL

struct arrival_history {
	raw_spinlock_t lock;
	unsigned int idx;
	unsigned int samples;
	pid_t tracked_pid;
	ktime_t last_ts;
	ktime_t next_arrival;
	unsigned int intervals[ARRIVAL_HIST_SIZE];
};

static struct arrival_history task_hist[WALT_MAX_RSV_TASKS];
static DEFINE_PER_CPU(struct arrival_history, cpu_hist);
cpumask_t rt_cpu_mask;

static int find_rsv_task_idx(pid_t pid)
{
	int i;

	for (i = 0; i < WALT_MAX_RSV_TASKS; i++) {
		unsigned int entry = READ_ONCE(sysctl_rsv_task[i]);

		if (!entry)
			break;
		if (entry == (unsigned int)pid)
			return i;
	}
	return -1;
}

static void update_arrival_history_locked(struct arrival_history *hist,
					  ktime_t now, unsigned int interval_us)
{
	unsigned int idx = hist->idx;
	s64 min_thresh = -1;
	u64 max_thresh = UINT_MAX;
	unsigned int iter;

	if (idx >= ARRIVAL_HIST_SIZE)
		idx = 0;
	hist->last_ts = now;
	hist->intervals[idx] = interval_us;
	hist->idx = (idx == ARRIVAL_HIST_SIZE - 1) ? 0 : (idx + 1);
	if (hist->samples < ARRIVAL_HIST_SIZE)
		hist->samples++;
	if (hist->samples < ARRIVAL_MIN_SAMPLES)
		return;

	for (iter = 0; iter < ARRIVAL_HIST_SIZE; iter++) {
		u64 sum = 0, sum_diff_sq = 0, count = 0;
		unsigned int max_val = 0, min_val = UINT_MAX;
		u64 avg, variance;
		unsigned int pred = UINT_MAX;
		unsigned int i, n = hist->samples;

		for (i = 0; i < n; i++) {
			u64 val = hist->intervals[i];

			if ((s64)val > min_thresh && val < max_thresh) {
				sum += val;
				count++;
				if (val > max_val)
					max_val = (unsigned int)val;
				if (val < min_val)
					min_val = (unsigned int)val;
			}
		}

		if (!count || max_val == 0)
			return;

		avg = div64_u64(sum, count);
		/* Centered two-pass variance prevents E[X^2] u64 wrap and underflow */
		for (i = 0; i < n; i++) {
			u64 val = hist->intervals[i];

			if ((s64)val > min_thresh && val < max_thresh) {
				u64 diff = (val >= avg) ? (val - avg) : (avg - val);
				u64 sq = diff * diff;

				if (sum_diff_sq > U64_MAX - sq) {
					sum_diff_sq = U64_MAX;
					break;
				}
				sum_diff_sq += sq;
			}
		}
		variance = div64_u64(sum_diff_sq, count);

		if ((variance <= div64_u64(U64_MAX, ARRIVAL_STDDEV_DIV * ARRIVAL_STDDEV_DIV) &&
		     avg * avg > variance * (ARRIVAL_STDDEV_DIV * ARRIVAL_STDDEV_DIV) &&
		     count > 5) ||
		    variance <= ARRIVAL_VARIANCE_THRES) {
			pred = (unsigned int)avg;
		} else if (count > 6 && min_val < max_val) {
			if (avg - min_val > max_val - avg)
				min_thresh = min_val;
			else
				max_thresh = max_val;
			continue;
		} else if (count > 4) {
			pred = max_val;
		}

		if (pred != UINT_MAX) {
			u64 delta_ns = (u64)pred * NSEC_PER_USEC;
			s64 now_ns = ktime_to_ns(now);

			if (now_ns >= 0 && delta_ns <= (u64)(KTIME_MAX - now_ns))
				WRITE_ONCE(hist->next_arrival,
					   ktime_add_ns(now, delta_ns));
		}
		return;
	}
}

static bool record_arrival_sample(struct arrival_history *hist, pid_t pid,
				  ktime_t now, s64 *out_interval_ns,
				  u64 *out_next)
{
	unsigned long flags;
	s64 interval_ns, interval_us;

	/* trylock avoids any lock-order inversion in scheduler wakeup hotpaths */
	if (!raw_spin_trylock_irqsave(&hist->lock, flags))
		return false;

	/* Reset history if a task_hist slot was reassigned to a different PID */
	if (pid > 0 && hist->tracked_pid != pid) {
		hist->idx = 0;
		hist->samples = 0;
		hist->last_ts = now;
		memset(hist->intervals, 0, sizeof(hist->intervals));
		WRITE_ONCE(hist->next_arrival, 0);
		smp_store_release(&hist->tracked_pid, pid);
		*out_interval_ns = 0;
		*out_next = 0;
		raw_spin_unlock_irqrestore(&hist->lock, flags);
		return true;
	}

	if (hist->last_ts == 0) {
		hist->last_ts = now;
		*out_interval_ns = 0;
		*out_next = (u64)READ_ONCE(hist->next_arrival);
		raw_spin_unlock_irqrestore(&hist->lock, flags);
		return true;
	}

	interval_ns = ktime_to_ns(ktime_sub(now, hist->last_ts));
	if (interval_ns < 0)
		interval_ns = 0;
	interval_us = div_s64(interval_ns, NSEC_PER_USEC);
	if (interval_us >= UINT_MAX)
		interval_us = UINT_MAX - 1;

	update_arrival_history_locked(hist, now, (unsigned int)interval_us);
	*out_interval_ns = interval_ns;
	*out_next = (u64)READ_ONCE(hist->next_arrival);
	raw_spin_unlock_irqrestore(&hist->lock, flags);
	return true;
}

void walt_trace_fair_arrival(struct task_struct *p, int wake_flags)
{
	int idx;
	ktime_t now;
	s64 interval_ns;
	u64 next_ns;

	if (!(wake_flags & (WF_FORK | WF_TTWU)))
		return;

	idx = find_rsv_task_idx(p->pid);
	if (idx < 0)
		return;

	now = ktime_get();
	if (record_arrival_sample(&task_hist[idx], p->pid, now, &interval_ns,
				  &next_ns))
		trace_task_next_arrival(task_cpu(p), p->pid, (u64)interval_ns,
					next_ns);
}

void walt_trace_rt_arrival(struct task_struct *p, int wake_flags)
{
	int idx;
	bool track_rt = !!READ_ONCE(sysctl_rsv_track_rt);
	ktime_t now;
	s64 interval_ns;
	u64 next_ns;
	unsigned int cpu;

	if (!(wake_flags & (WF_FORK | WF_TTWU)))
		return;

	idx = find_rsv_task_idx(p->pid);
	if (idx < 0 && !track_rt)
		return;

	now = ktime_get();
	if (idx >= 0 &&
	    record_arrival_sample(&task_hist[idx], p->pid, now, &interval_ns,
				  &next_ns))
		trace_task_next_arrival(task_cpu(p), p->pid, (u64)interval_ns,
					next_ns);

	if (track_rt) {
		cpu = task_cpu(p);
		if (cpu < nr_cpu_ids) {
			struct arrival_history *ch = per_cpu_ptr(&cpu_hist, cpu);

			if (record_arrival_sample(ch, 0, now, &interval_ns,
						  &next_ns))
				trace_task_next_arrival(cpu, -1,
							(u64)interval_ns, next_ns);
		}
	}
}

ktime_t walt_get_next_arrival_cpu(int cpu, ktime_t now)
{
	ktime_t next = KTIME_MAX;
	bool has_rt = false;
	int i;

	if ((unsigned int)cpu >= nr_cpu_ids)
		return now;

	for (i = 0; i < WALT_MAX_RSV_TASKS; i++) {
		unsigned int pid = READ_ONCE(sysctl_rsv_task[i]);
		struct task_struct *p;

		if (!pid)
			break;
		rcu_read_lock();
		p = find_task_by_vpid((pid_t)pid);
		if (p && task_cpu(p) == cpu &&
		    smp_load_acquire(&task_hist[i].tracked_pid) == (pid_t)pid) {
			ktime_t t = READ_ONCE(task_hist[i].next_arrival);

			if (t > now && t < next) {
				next = t;
				if (p->policy == SCHED_FIFO || p->policy == SCHED_RR)
					has_rt = true;
			}
		}
		rcu_read_unlock();
	}

	if (READ_ONCE(sysctl_rsv_track_rt)) {
		ktime_t t = READ_ONCE(per_cpu(cpu_hist, cpu).next_arrival);

		if (t > now && t < next) {
			next = t;
			has_rt = true;
		}
	}

	if (has_rt)
		cpumask_set_cpu(cpu, &rt_cpu_mask);
	else
		cpumask_clear_cpu(cpu, &rt_cpu_mask);

	trace_task_next_arrival(cpu, -2, (u64)now, (u64)next);
	return (next == KTIME_MAX) ? now : next;
}
EXPORT_SYMBOL(walt_get_next_arrival_cpu);

static void rt_task_arrival_marker(void *unused, bool preempt,
	struct task_struct *prev, struct task_struct *next,
	unsigned int prev_state)
{
	unsigned int cpu = raw_smp_processor_id();

	if (next->policy == SCHED_FIFO && next != cpu_rq(cpu)->stop)
		per_cpu(rt_task_arrival_time, cpu) = rq_clock_task(this_rq());
	else
		per_cpu(rt_task_arrival_time, cpu) = 0;
}

static void long_running_rt_task_notifier(void *unused, struct rq *rq)
{
	struct task_struct *curr = rq->curr;
	unsigned int cpu = raw_smp_processor_id();

	if (!sysctl_sched_long_running_rt_task_ms)
		return;

	if (!per_cpu(rt_task_arrival_time, cpu))
		return;

	if (per_cpu(rt_task_arrival_time, cpu) && curr->policy != SCHED_FIFO) {
		/*
		 * It is possible that the scheduling policy for the current
		 * task might get changed after task arrival time stamp is
		 * noted during sched_switch of RT task. To avoid such false
		 * positives, reset arrival time stamp.
		 */
		per_cpu(rt_task_arrival_time, cpu) = 0;
		return;
	}

	/*
	 * Since we are called from the main tick, rq clock task must have
	 * been updated very recently. Use it directly, instead of
	 * update_rq_clock_task() to avoid warnings.
	 */
	if (rq->clock_task -
		per_cpu(rt_task_arrival_time, cpu)
			> sysctl_sched_long_running_rt_task_ms * MSEC_TO_NSEC) {
		printk_deferred("WALT-DEBUG: RT task %s (%d) runtime > %u now=%llu task arrival time=%llu runtime=%llu\n",
				curr->comm, curr->pid,
				sysctl_sched_long_running_rt_task_ms * MSEC_TO_NSEC,
				rq->clock_task,
				per_cpu(rt_task_arrival_time, cpu),
				rq->clock_task -
				per_cpu(rt_task_arrival_time, cpu));
		WARN_ON(1);
	}
}

int sched_long_running_rt_task_ms_handler(const struct ctl_table *table, int write,
				       void *buffer, size_t *lenp,
				       loff_t *ppos)
{
	int ret;
	static DEFINE_MUTEX(mutex);

	mutex_lock(&mutex);

	ret = proc_douintvec_minmax(table, write, buffer, lenp, ppos);

	if (sysctl_sched_long_running_rt_task_ms > 0 &&
			sysctl_sched_long_running_rt_task_ms < 800)
		sysctl_sched_long_running_rt_task_ms = 800;

	if (write && !long_running_rt_task_trace_rgstrd) {
		register_trace_sched_switch(rt_task_arrival_marker, NULL);
		XRING_VH_REGISTER(android_vh_scheduler_tick, long_running_rt_task_notifier, NULL);
		long_running_rt_task_trace_rgstrd = true;
	}

	mutex_unlock(&mutex);

	return ret;
}

// MIUI ADD: Performance_BoostFramework
static bool is_prefer_cluster_task(struct task_struct *task)
{
	struct walt_task_struct *wts = (struct walt_task_struct *)xr_task_vendor_data(task->group_leader);

	if (wts->prefer_cluster_index == -1)
		return false;
	else
		return true;
}

static void is_prefer_cluster_boost(struct task_struct *task, int *order_index, int *end_index)
{
	struct walt_task_struct *wts;
	unsigned long tutil = task_util(task);
	bool need_boost = tutil > sysctl_sched_prefer_cluster_boost_thres;
	int8_t cluster_index = 0;

	if (!need_boost || !is_prefer_cluster_task(task))
		return;

	wts = (struct walt_task_struct *)xr_task_vendor_data(task->group_leader);
	cluster_index = wts->prefer_cluster_index;
	*order_index = cluster_index >> 4;
	*end_index = cluster_index & 0xF;
}
static bool skip_fast_path(struct task_struct *task)
{
	bool is_rtg = task_in_related_thread_group(task);
	unsigned long tutil = task_util(task);

	if (is_rtg || is_prefer_cluster_task(task))
		return tutil > sysctl_sched_prefer_cluster_boost_thres;
	else
		return false;
}
// END Performance_BoostFramework

static void walt_rt_energy_aware_wake_cpu(struct task_struct *task, struct cpumask *lowest_mask,
					  int ret, int *best_cpu)
{
	cpumask_t prefer_cpus;
	int cpu;
	unsigned long util, best_cpu_util = ULONG_MAX;
	unsigned long best_cpu_util_cum = ULONG_MAX;
	unsigned long util_cum;
	unsigned long tutil = task_util(task);
	unsigned int best_idle_exit_latency = UINT_MAX;
	unsigned int cpu_idle_exit_latency = UINT_MAX;
	s64 best_sleep_time = S64_MIN;
	s64 this_sleep_time;
	bool boost_on_big = rt_boost_on_big();
	int cluster;
	int best_prefer_cpu = -1;
	// MIUI ADD: Performance_BoostFramework
	bool is_rtg = task_in_related_thread_group(task);
	// END Performance_BoostFramework
	int order_index = (boost_on_big && num_sched_clusters > 1) ? 1 : 0;
	int end_index = 0;
	bool best_cpu_lt = true;
#if IS_ENABLED(CONFIG_XRING_SCHED_VIP)
	int best_vip_hprio = INT_MAX;
#endif

	if (unlikely(walt_disabled))
		return;

	if (!ret)
		return; /* No targets found */

	rcu_read_lock();

	xr_get_group_prefer_cpus(task, &prefer_cpus);
	if (cpumask_full(&prefer_cpus))
		cpumask_clear(&prefer_cpus);

	// MIUI ADD: Performance_BoostFramework
	if (is_rtg && sched_boost_type == CONSERVATIVE_BOOST) {
		order_index = 2;
		end_index = 1;
	} else {
		is_prefer_cluster_boost(task, &order_index, &end_index);
	}
	// END Performance_BoostFramework

	if (num_sched_clusters > 3 && order_index == 0)
		end_index = 1;

	for (cluster = 0; cluster < num_sched_clusters; cluster++) {
		for_each_cpu_and(cpu, lowest_mask, &cpu_array[order_index][cluster]) {
			bool lt;
#if IS_ENABLED(CONFIG_XRING_SCHED_VIP)
			int cur_vip_hprio;
			bool better_vip;
#endif

			trace_sched_cpu_util(cpu, lowest_mask);

			if (!cpu_active(cpu))
				continue;

			if (cpu_halted(cpu))
				continue;

#if IS_ENABLED(CONFIG_XRING_SCHED_VIP)
			cur_vip_hprio = vip_cpu_hprio(cpu);
			if (cur_vip_hprio > best_vip_hprio)
				continue;
			better_vip = (cur_vip_hprio < best_vip_hprio);
#endif

			if (best_prefer_cpu < 0 &&
			    cpumask_test_cpu(cpu, &prefer_cpus))
				best_prefer_cpu = cpu;

			if (sched_cpu_high_irqload(cpu))
				continue;

			if (__cpu_overutilized(cpu, tutil))
				continue;

			util = cpu_util(cpu);

			lt = walt_nr_rtg_high_prio(cpu);

#if IS_ENABLED(CONFIG_XRING_SCHED_VIP)
			if (!better_vip) {
#endif
			/*
			 * When the best is suitable and the current is not,
			 * skip it
			 */
			if (lt && !best_cpu_lt)
				continue;

			/*
			 * Either both are sutilable or unsuitable, load takes
			 * precedence.
			 */
			if (!(best_cpu_lt ^ lt) && (util > best_cpu_util))
				continue;

			/*
			 * If the previous CPU has same load, keep it as
			 * best_cpu.
			 */
			if (best_cpu_util == util && *best_cpu == task_cpu(task))
				continue;
#if IS_ENABLED(CONFIG_XRING_SCHED_VIP)
			}
#endif

			/*
			 * If candidate CPU is the previous CPU, select it.
			 * Otherwise, if its load is same with best_cpu and in
			 * a shallower C-state, select it.  If all above
			 * conditions are same, select the least cumulative
			 * window demand CPU.
			 */
			cpu_idle_exit_latency = walt_get_idle_exit_latency(cpu_rq(cpu));
			this_sleep_time = walt_get_sleep_time(cpu);

			util_cum = cpu_util_cum(cpu);
#if IS_ENABLED(CONFIG_XRING_SCHED_VIP)
			if (!better_vip && cpu != task_cpu(task) && best_cpu_util == util) {
#else
			if (cpu != task_cpu(task) && best_cpu_util == util) {
#endif
				if (best_idle_exit_latency < cpu_idle_exit_latency)
					continue;

				if (best_sleep_time > this_sleep_time)
					continue;

				if (best_idle_exit_latency == cpu_idle_exit_latency &&
				    best_sleep_time == this_sleep_time &&
				    best_cpu_util_cum < util_cum)
					continue;
			}

			best_idle_exit_latency = cpu_idle_exit_latency;
			best_sleep_time = this_sleep_time;
			best_cpu_util_cum = util_cum;
			best_cpu_util = util;
			*best_cpu = cpu;
			best_cpu_lt = lt;
#if IS_ENABLED(CONFIG_XRING_SCHED_VIP)
			best_vip_hprio = cur_vip_hprio;
#endif
			if (cpumask_test_cpu(cpu, &prefer_cpus))
				best_prefer_cpu = cpu;
		}
		if (cluster < end_index) {
			if (*best_cpu == -1 || !available_idle_cpu(*best_cpu))
				continue;
		}

		if (*best_cpu != -1 &&
#if IS_ENABLED(CONFIG_XRING_SCHED_VIP)
		    best_vip_hprio == 0 &&
#endif
		    (*best_cpu == best_prefer_cpu || cpumask_empty(&prefer_cpus)))
			break;
	}

	rcu_read_unlock();
	if (best_prefer_cpu != -1)
		*best_cpu = best_prefer_cpu;
}

#ifdef CONFIG_UCLAMP_TASK
static inline bool walt_rt_task_fits_capacity(struct task_struct *p, int cpu)
{
	unsigned int min_cap;
	unsigned int max_cap;
	unsigned int cpu_cap;

	min_cap = uclamp_eff_value(p, UCLAMP_MIN);
	max_cap = uclamp_eff_value(p, UCLAMP_MAX);

	cpu_cap = capacity_orig_of(cpu);

	if (!xr_is_task_prefer_cpu(p, cpu) &&
	    arch_scale_cpu_capacity(cpu) < xr_get_group_prefer_util(p))
		return false;

	return cpu_cap >= min(min_cap, max_cap);
}
#else
static inline bool walt_rt_task_fits_capacity(struct task_struct *p, int cpu)
{
	return true;
}
#endif

/*
 * walt specific should_honor_rt_sync (see rt.c).  this will honor
 * the sync flag regardless of whether the current waker is cfs or rt
 */
static inline bool walt_should_honor_rt_sync(struct rq *rq, struct task_struct *p,
					     bool sync)
{
	return sync &&
		p->prio <= rq->rt.highest_prio.next &&
		rq->rt.rt_nr_running <= 2;
}

enum rt_fastpaths {
	NONE = 0,
	NON_WAKEUP,
	SYNC_WAKEUP,
	CLUSTER_PACKING_FASTPATH,
};

static void walt_select_task_rq_rt(void *unused, struct task_struct *task, int cpu,
					int sd_flag, int wake_flags, int *new_cpu)
{
	struct task_struct *curr;
	struct rq *rq, *this_cpu_rq;
	bool softirqs_busy;
	bool sync = !!(wake_flags & WF_SYNC);
	int ret, target = -1, this_cpu;
	struct cpumask *lowest_mask = NULL;
	int packing_cpu = -1;
	int fastpath = NONE;
	struct walt_task_struct *wts;

	if (unlikely(walt_disabled))
		return;

	/* For anything but wake ups, just return the task_cpu */
	if (sd_flag != SD_BALANCE_WAKE && sd_flag != SD_BALANCE_FORK) {
		fastpath = NON_WAKEUP;
		goto out;
	}

	walt_trace_rt_arrival(task, wake_flags);

	this_cpu = raw_smp_processor_id();
	this_cpu_rq = cpu_rq(this_cpu);
	wts = (struct walt_task_struct *)xr_task_vendor_data(task);

	/*
	 * Respect the sync flag as long as the task can run on this CPU.
	 */
	// MIUI ADD: Performance_BoostFramework
	if (!skip_fast_path(task) && sysctl_sched_sync_hint_enable && cpu_active(this_cpu) && !cpu_halted(this_cpu) &&
	// END Performance_BoostFramework
		cpumask_test_cpu(this_cpu, task->cpus_ptr) &&
		xr_is_task_prefer_cpu(task, this_cpu) &&
		walt_should_honor_rt_sync(this_cpu_rq, task, sync)) {
		fastpath = SYNC_WAKEUP;
		*new_cpu = this_cpu;
		goto out;
	}

	*new_cpu = cpu; /* previous CPU as back up */
	rq = cpu_rq(cpu);

	rcu_read_lock();
	curr = READ_ONCE(rq->curr); /* unlocked access */

	/*
	 * If the current task on @p's runqueue is a softirq task,
	 * it may run without preemption for a time that is
	 * ill-suited for a waiting RT task. Therefore, try to
	 * wake this RT task on another runqueue.
	 *
	 * Otherwise, just let it ride on the affined RQ and the
	 * post-schedule router will push the preempted task away
	 *
	 * This test is optimistic, if we get it wrong the load-balancer
	 * will have to sort it out.
	 *
	 * We take into account the capacity of the CPU to ensure it fits the
	 * requirement of the task - which is only important on heterogeneous
	 * systems like big.LITTLE.
	 */
	softirqs_busy = cpu_busy_with_softirqs(cpu);

	lowest_mask = this_cpu_cpumask_var_ptr(walt_local_cpu_mask);

	/*
	 * If we're on asym system ensure we consider the different capacities
	 * of the CPUs when searching for the lowest_mask.
	 */
	ret = cpupri_find_fitness(&task_rq(task)->rd->cpupri, task, task,
				  lowest_mask, walt_rt_task_fits_capacity);

	packing_cpu = walt_find_and_choose_cluster_packing_cpu(0, task);
	if (packing_cpu >= 0 && !cpu_busy_with_softirqs(packing_cpu)) {
		fastpath = CLUSTER_PACKING_FASTPATH;
		*new_cpu = packing_cpu;
		goto unlock;
	}

	walt_rt_energy_aware_wake_cpu(task, lowest_mask, ret, &target);

	/*
	 * If cpu is non-preemptible, prefer remote cpu
	 * even if it's running a higher-prio task.
	 * Otherwise: Don't bother moving it if the destination CPU is
	 * not running a lower priority task.
	 */
	if (target != -1 &&
	    (softirqs_busy || task->prio < cpu_rq(target)->rt.highest_prio.curr))
		*new_cpu = target;

	/* if backup or chosen cpu is halted, pick something else */
	if (cpu_halted(*new_cpu)) {
		cpumask_t non_halted;

		xr_get_group_prefer_cpus(task, &non_halted);
		cpumask_andnot(&non_halted, &non_halted, cpu_halt_mask);
		target = cpumask_first_and(&non_halted, task->cpus_ptr);
		if (target < nr_cpu_ids) {
			*new_cpu = target;
			goto unlock;
		}

		/* choose the lowest-order, unhalted, allowed CPU */
		cpumask_andnot(&non_halted, task->cpus_ptr, cpu_halt_mask);
		target = cpumask_first(&non_halted);
		if (target < nr_cpu_ids)
			*new_cpu = target;
	}
unlock:
	rcu_read_unlock();
out:
	if ((unsigned int)(*new_cpu) < nr_cpu_ids)
		cpumask_clear_cpu(*new_cpu, &rt_cpu_mask);
	trace_sched_select_task_rt(task, wake_flags, fastpath, *new_cpu, lowest_mask);
}

static void walt_rt_find_lowest_rq(void *unused, struct task_struct *sched_ctx,
				   struct task_struct *exec_ctx,
				   struct cpumask *lowest_mask, int ret, int *best_cpu)

{
	int packing_cpu = -1;
	int fastpath = 0;
	struct task_struct *task = sched_ctx;
	struct walt_task_struct *wts;

	if (unlikely(walt_disabled) || !sched_ctx || !exec_ctx)
		return;

	ret = cpupri_find_fitness(&task_rq(sched_ctx)->rd->cpupri, sched_ctx, exec_ctx,
				  lowest_mask, walt_rt_task_fits_capacity);

	wts = (struct walt_task_struct *)xr_task_vendor_data(task);
	(void)wts;

	packing_cpu = walt_find_and_choose_cluster_packing_cpu(0, task);
	// MIUI ADD: Performance_BoostFramework
	if (packing_cpu >= 0 && cpumask_test_cpu(packing_cpu, exec_ctx->cpus_ptr) &&
	    !cpu_busy_with_softirqs(packing_cpu) && !skip_fast_path(task)) {
	// END Performance_BoostFramework
		*best_cpu = packing_cpu;
		fastpath = CLUSTER_PACKING_FASTPATH;
		goto out;
	}

	walt_rt_energy_aware_wake_cpu(task, lowest_mask, ret, best_cpu);

	/*
	 * Walt was not able to find a non-halted best cpu. Ensure that
	 * find_lowest_rq doesn't use a halted cpu going forward, but
	 * does a best effort itself to find a good CPU.
	 */
	if (*best_cpu == -1)
		cpumask_andnot(lowest_mask, lowest_mask, cpu_halt_mask);
out:
	trace_sched_rt_find_lowest_rq(task, fastpath, *best_cpu, lowest_mask);
}

int walt_rt_find_best_cpu(struct task_struct *task)
{
	int best_cpu = -1;
	struct cpumask *lowest_mask =
		this_cpu_cpumask_var_ptr(walt_local_cpu_mask);

	walt_rt_find_lowest_rq(NULL, task, task, lowest_mask, 0, &best_cpu);
	return best_cpu;
}

static void android_should_honor_rt_sync(void *unused, struct rq *rq,
					 struct task_struct *p, bool sync,
					 bool *honor)
{
	*honor = !!READ_ONCE(sysctl_sched_rt_sync_hint_enable);
}

void walt_rt_init(void)
{
	unsigned int i = 0;

	for (i = 0; i < WALT_MAX_RSV_TASKS; i++)
		raw_spin_lock_init(&task_hist[i].lock);

	for_each_possible_cpu(i) {
		raw_spin_lock_init(&per_cpu(cpu_hist, i).lock);
		if (!(zalloc_cpumask_var_node(&per_cpu(walt_local_cpu_mask, i),
					GFP_KERNEL, cpu_to_node(i)))) {
			pr_err("walt_local_cpu_mask alloc failed for cpu%d\n", i);
			return;
		}
	}

	XRING_VH_REGISTER(android_rvh_select_task_rq_rt, walt_select_task_rq_rt, NULL);
	XRING_VH_REGISTER(android_rvh_find_lowest_rq, walt_rt_find_lowest_rq, NULL);
	XRING_VH_REGISTER(android_rvh_should_honor_rt_sync, android_should_honor_rt_sync, NULL);
}
