// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2022-2023, X-Ring technologies Inc., All rights reserved.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/cpufreq.h>
#include <linux/module.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/topology.h>

#include <kernel/sched/sched.h>

#include "cpufreq_xres.h"
#define CREATE_TRACE_POINTS
#include "xres_trace.h"
#undef CREATE_TRACE_POINTS

/* Cross-module ABI layout locks with sched-walt.ko */
static_assert(sizeof(struct walt_cpu_load) == 0x38);
static_assert(offsetof(struct walt_cpu_load, cap) == 0x00);
static_assert(offsetof(struct walt_cpu_load, nl) == 0x08);
static_assert(offsetof(struct walt_cpu_load, pl) == 0x10);
static_assert(offsetof(struct walt_cpu_load, fl) == 0x18);
static_assert(offsetof(struct walt_cpu_load, fu) == 0x20);
static_assert(offsetof(struct walt_cpu_load, ws) == 0x28);
static_assert(offsetof(struct walt_cpu_load, rtgb_active) == 0x30);
static_assert(offsetof(struct walt_cpu_load, ed_active) == 0x31);
static_assert(sizeof(struct xresgov_callback) == 0x08);

#ifdef __KERNEL__
/* Internal struct layout locks aligned with OS4.0.5.0 cpufreq_xres.ko */
static_assert(sizeof(struct xrgov_tunables) == 0x128);
static_assert(offsetof(struct xrgov_tunables, rate_limit_us) == 0xa0);
static_assert(offsetof(struct xrgov_tunables, above_hispeed_delay) == 0xa8);
static_assert(offsetof(struct xrgov_tunables, min_sample_time) == 0xb8);
static_assert(offsetof(struct xrgov_tunables, hispeed_freq) == 0xc4);
static_assert(offsetof(struct xrgov_tunables, hispeed_load) == 0xc8);
static_assert(offsetof(struct xrgov_tunables, boostpulse_duration) == 0xcc);
static_assert(offsetof(struct xrgov_tunables, boostpulse_min_interval) == 0xd0);
static_assert(offsetof(struct xrgov_tunables, overload_duration) == 0xd4);
static_assert(offsetof(struct xrgov_tunables, boost_duration) == 0xd8);
static_assert(offsetof(struct xrgov_tunables, target_loads) == 0xe0);
static_assert(offsetof(struct xrgov_tunables, timer_slack) == 0xec);
static_assert(offsetof(struct xrgov_tunables, adaptive_low_freq) == 0xf0);
static_assert(offsetof(struct xrgov_tunables, adaptive_high_freq) == 0xf4);
static_assert(offsetof(struct xrgov_tunables, pl_max_freq) == 0xfc);
static_assert(offsetof(struct xrgov_tunables, pl_step_limit) == 0x100);
static_assert(offsetof(struct xrgov_tunables, iowait_boost_step) == 0x104);
static_assert(offsetof(struct xrgov_tunables, iowait_upper_limit) == 0x108);
static_assert(offsetof(struct xrgov_tunables, iowait_lower_limit) == 0x10c);
static_assert(offsetof(struct xrgov_tunables, rtg_boost_freq) == 0x110);
static_assert(offsetof(struct xrgov_tunables, irq_boost_freq) == 0x114);
static_assert(offsetof(struct xrgov_tunables, ed_boost_freq) == 0x118);
static_assert(offsetof(struct xrgov_tunables, tt_boost_freq) == 0x11c);
static_assert(offsetof(struct xrgov_tunables, fl) == 0x120);
static_assert(offsetof(struct xrgov_tunables, pl) == 0x121);
static_assert(offsetof(struct xrgov_tunables, nl) == 0x122);

static_assert(sizeof(struct xrgov_policy) == 0x158);
static_assert(offsetof(struct xrgov_policy, update_lock) == 0x20);
static_assert(offsetof(struct xrgov_policy, governor_enabled) == 0x24);
static_assert(offsetof(struct xrgov_policy, update_time) == 0x28);
static_assert(offsetof(struct xrgov_policy, freq_update_delay_ns) == 0x30);
static_assert(offsetof(struct xrgov_policy, last_freq_update_time) == 0x38);
static_assert(offsetof(struct xrgov_policy, overload_duration_ns) == 0x40);
static_assert(offsetof(struct xrgov_policy, boostpulse_endtime_ns) == 0x58);
static_assert(offsetof(struct xrgov_policy, ed_boost_endtime_ns) == 0x60);
static_assert(offsetof(struct xrgov_policy, tt_boost_endtime_ns) == 0x68);
static_assert(offsetof(struct xrgov_policy, overload_boost_endtime_ns) == 0x70);
static_assert(offsetof(struct xrgov_policy, hispeed_boost_endtime_ns) == 0x78);
static_assert(offsetof(struct xrgov_policy, rtg_boost_time) == 0x80);
static_assert(offsetof(struct xrgov_policy, timer_lock) == 0x88);
static_assert(offsetof(struct xrgov_policy, pol_slack_timer) == 0x90);
static_assert(offsetof(struct xrgov_policy, next_freq) == 0xb8);
static_assert(offsetof(struct xrgov_policy, cached_raw_freq) == 0xbc);
static_assert(offsetof(struct xrgov_policy, driving_cpu) == 0xc0);
static_assert(offsetof(struct xrgov_policy, irq_work) == 0xc8);
static_assert(offsetof(struct xrgov_policy, work) == 0xe8);
static_assert(offsetof(struct xrgov_policy, work_lock) == 0x110);
static_assert(offsetof(struct xrgov_policy, work_in_progress) == 0x138);
static_assert(offsetof(struct xrgov_policy, limits_changed) == 0x139);
static_assert(offsetof(struct xrgov_policy, need_freq_update) == 0x13a);
static_assert(offsetof(struct xrgov_policy, rtg_freq_lock) == 0x13b);
static_assert(offsetof(struct xrgov_policy, rtg_freq_switch) == 0x13c);
static_assert(offsetof(struct xrgov_policy, trigger_flags) == 0x140);
static_assert(offsetof(struct xrgov_policy, boost_flags) == 0x144);
static_assert(offsetof(struct xrgov_policy, boost_hold_ns) == 0x148);
static_assert(offsetof(struct xrgov_policy, last_boost_freq) == 0x150);

static_assert(sizeof(struct xrgov_cpu) == 0x98);
static_assert(offsetof(struct xrgov_cpu, cb) == 0x08);
static_assert(offsetof(struct xrgov_cpu, walt_load) == 0x10);
static_assert(offsetof(struct xrgov_cpu, cpu) == 0x48);
static_assert(offsetof(struct xrgov_cpu, iowait_boost_pending) == 0x4c);
static_assert(offsetof(struct xrgov_cpu, iowait_boost_freq) == 0x50);
static_assert(offsetof(struct xrgov_cpu, last_iowait) == 0x58);
static_assert(offsetof(struct xrgov_cpu, flags) == 0x60);
static_assert(offsetof(struct xrgov_cpu, last_idle_sum_time) == 0x68);
static_assert(offsetof(struct xrgov_cpu, last_idle_update_time) == 0x70);
static_assert(offsetof(struct xrgov_cpu, util) == 0x78);
static_assert(offsetof(struct xrgov_cpu, max) == 0x88);
static_assert(offsetof(struct xrgov_cpu, reason) == 0x90);
#endif /* __KERNEL__ */

static DEFINE_PER_CPU(struct xrgov_cpu, xrgov_cpu);
static DEFINE_PER_CPU(struct xrgov_tunables *, cached_tunables);
static DEFINE_MUTEX(cached_tunables_lock);

/************************ Governor internals ***********************/
static unsigned int default_target_loads[] = { DEFAULT_TARGET_LOAD };
static unsigned int default_above_hispeed_delay[] = { DEFAULT_RATE_LIMIT_US };
static unsigned int default_min_sample_time[] = { DEFAULT_RATE_LIMIT_US };
static struct kthread_worker xres_worker;
static struct task_struct *xres_worker_thread;

static inline u64 u64_add_sat(u64 a, u64 b)
{
	u64 res;

	if (check_add_overflow(a, b, &res))
		return U64_MAX;
	return res;
}

static inline unsigned int u32_add_sat(unsigned int a, unsigned int b)
{
	unsigned int res;

	if (check_add_overflow(a, b, &res))
		return UINT_MAX;
	return res;
}

static inline unsigned int xres_mul_div_u32_sat(u32 a, u64 b, u64 denom)
{
	u64 prod, q, r, hi, rem;

	if (unlikely(!a || !b || !denom))
		return 0;

	if (!check_mul_overflow((u64)a, b, &prod)) {
		q = prod / denom;
		return q > UINT_MAX ? UINT_MAX : (unsigned int)q;
	}

	/*
	 * Slow path: (u64)a * b overflows 64 bits.
	 * Split b = q * denom + r so (a * b) / denom = a * q + (a * r) / denom.
	 */
	q = b / denom;
	r = b % denom;
	if (check_mul_overflow((u64)a, q, &hi) || hi > UINT_MAX)
		return UINT_MAX;

	if (!check_mul_overflow((u64)a, r, &rem)) {
		rem /= denom;
	} else {
		/*
		 * r < denom and a * r >= 2^64 (only reachable if denom > 2^32).
		 * Exact 96-by-64 restoring shift-subtract without __udivti3.
		 */
		u64 q_rem = 0, acc = 0;
		int bit;

		for (bit = 31; bit >= 0; bit--) {
			u64 dbl_carry = acc >= denom - acc ? 1ULL : 0ULL;

			acc = dbl_carry ? acc - (denom - acc) : acc + acc;
			q_rem = (q_rem << 1) | dbl_carry;

			if ((a >> bit) & 1U) {
				if (acc >= denom - r) {
					acc -= denom - r;
					q_rem++;
				} else {
					acc += r;
				}
			}
		}
		rem = q_rem;
	}

	if (check_add_overflow(hi, rem, &prod) || prod > UINT_MAX)
		return UINT_MAX;
	return (unsigned int)prod;
}

static inline unsigned int freq_to_util(unsigned int cpu, unsigned int freq)
{
	struct xrgov_cpu *xg_cpu;
	unsigned int max_freq;
	unsigned long cap;

	if (unlikely(cpu >= NR_CPUS))
		return 0;

	xg_cpu = &per_cpu(xrgov_cpu, cpu);
	if (unlikely(!xg_cpu->xg_policy || !xg_cpu->xg_policy->policy))
		return 0;

	max_freq = READ_ONCE(xg_cpu->xg_policy->policy->cpuinfo.max_freq);
	if (unlikely(!max_freq))
		return 0;

	cap = arch_scale_cpu_capacity(cpu);
	return xres_mul_div_u32_sat(freq, (u64)cap, (u64)max_freq);
}

static inline unsigned int util_to_freq(unsigned int cpu, unsigned long util)
{
	struct xrgov_cpu *xg_cpu;
	unsigned int max_freq;
	unsigned long cap;

	if (unlikely(cpu >= NR_CPUS))
		return 0;

	xg_cpu = &per_cpu(xrgov_cpu, cpu);
	if (unlikely(!xg_cpu->xg_policy || !xg_cpu->xg_policy->policy))
		return 0;

	max_freq = READ_ONCE(xg_cpu->xg_policy->policy->cpuinfo.max_freq);
	cap = arch_scale_cpu_capacity(cpu);
	if (unlikely(!cap))
		return 0;

	return xres_mul_div_u32_sat(max_freq, (u64)util, (u64)cap);
}

static inline unsigned int xres_apply_adaptive_freq(struct xrgov_tunables *tunables,
						    unsigned int freq,
						    unsigned int *reason)
{
	unsigned int low = READ_ONCE(tunables->adaptive_low_freq);
	unsigned int high = READ_ONCE(tunables->adaptive_high_freq);

	if (freq < low) {
		*reason |= CPUFREQ_REASON_ADAPTIVE_LOW;
		return low;
	}
	if (freq < high) {
		*reason |= CPUFREQ_REASON_ADAPTIVE_HIGH;
		return high;
	}
	return freq;
}

static bool xrgov_should_update_freq(struct xrgov_policy *xg_policy, u64 time,
				     unsigned int flags)
{
	u64 delay_ns;

	if (unlikely(READ_ONCE(xg_policy->limits_changed))) {
		WRITE_ONCE(xg_policy->limits_changed, false);
		xg_policy->need_freq_update = true;
		return true;
	}

	if (flags & WALT_RTG_BOOST)
		return true;

	if (time < xg_policy->last_freq_update_time)
		return false;

	delay_ns = READ_ONCE(xg_policy->freq_update_delay_ns);
	return (time - xg_policy->last_freq_update_time) >= delay_ns;
}

static unsigned int freq_to_targetload(struct xrgov_tunables *tunables,
				       unsigned int freq)
{
	unsigned long flags;
	unsigned int ret;
	int i;

	spin_lock_irqsave(&tunables->target_loads_lock, flags);

	if (unlikely(tunables->ntarget_loads <= 0 || !tunables->target_loads)) {
		spin_unlock_irqrestore(&tunables->target_loads_lock, flags);
		return DEFAULT_TARGET_LOAD;
	}

	for (i = 0; i < tunables->ntarget_loads - 1 &&
	     freq >= tunables->target_loads[i + 1]; i += 2)
		;

	ret = tunables->target_loads[i];
	spin_unlock_irqrestore(&tunables->target_loads_lock, flags);

	return ret;
}

static inline void xres_read_policy_limits(struct cpufreq_policy *policy,
					   unsigned int *min_f,
					   unsigned int *max_f)
{
	unsigned int lo = READ_ONCE(policy->min);
	unsigned int hi = READ_ONCE(policy->max);

	if (unlikely(lo > hi))
		hi = lo;
	*min_f = lo;
	*max_f = hi;
}

static unsigned int xres_resolve_freq_bounds(struct cpufreq_policy *policy,
					     unsigned int raw_freq,
					     unsigned int fallback_cur,
					     unsigned int min_f,
					     unsigned int max_f)
{
	int index;

	if (unlikely(!policy->freq_table))
		return clamp(raw_freq, min_f, max_f);

	index = cpufreq_frequency_table_target(policy, raw_freq,
					       min_f, max_f,
					       CPUFREQ_RELATION_L);
	if (unlikely(index < 0))
		return fallback_cur;

	return policy->freq_table[index].frequency;
}

static unsigned int xres_resolve_freq(struct cpufreq_policy *policy,
				      unsigned int raw_freq)
{
	unsigned int min_f, max_f;

	xres_read_policy_limits(policy, &min_f, &max_f);
	return xres_resolve_freq_bounds(policy, raw_freq,
					READ_ONCE(policy->cur), min_f, max_f);
}

/*
 * If increasing frequencies never map to a lower target load then
 * choose_freq_from() will find the minimum frequency that does not exceed its
 * target load given the current load and a consistent policy limit snapshot.
 */
static unsigned int choose_freq_from(struct xrgov_policy *xg_policy,
				     u64 loadadjfreq, unsigned int start_freq,
				     unsigned int min_f, unsigned int max_f)
{
	struct cpufreq_policy *policy = xg_policy->policy;
	struct cpufreq_frequency_table *freq_table = policy->freq_table;
	unsigned int prevfreq;
	unsigned int freqmin = 0;
	unsigned int freqmax = UINT_MAX;
	unsigned int tl;
	unsigned int freq = start_freq;
	int index;

	if (unlikely(!freq_table))
		return clamp(freq, min_f, max_f);

	do {
		u64 target64;
		unsigned int target;

		prevfreq = freq;
		tl = freq_to_targetload(xg_policy->tunables, freq);
		if (tl == 0)
			break;

		/*
		 * Find the lowest frequency where the computed load is less
		 * than or equal to the target load.
		 */
		target64 = loadadjfreq / tl;
		target = target64 > UINT_MAX ? UINT_MAX : (unsigned int)target64;
		index = cpufreq_frequency_table_target(policy, target,
						       min_f, max_f,
						       CPUFREQ_RELATION_L);
		if (unlikely(index < 0))
			return prevfreq;

		freq = freq_table[index].frequency;

		if (freq > prevfreq) {
			/* The previous frequency is too low */
			freqmin = prevfreq;

			if (freq < freqmax)
				continue;

			/* Find highest frequency that is less than freqmax */
			index = cpufreq_frequency_table_target(policy,
							       freqmax > 0 ? freqmax - 1 : 0,
							       min_f, max_f,
							       CPUFREQ_RELATION_H);
			if (unlikely(index < 0))
				return freqmax;

			freq = freq_table[index].frequency;

			if (freq <= freqmin || freq >= freqmax) {
				/*
				 * The first frequency below freqmax has already
				 * been found to be too low. freqmax is the
				 * lowest speed we found that is fast enough.
				 */
				freq = freqmax;
				break;
			}
		} else if (freq < prevfreq) {
			/* The previous frequency is high enough. */
			freqmax = prevfreq;

			if (freq > freqmin)
				continue;

			/* Find lowest frequency that is higher than freqmin */
			index = cpufreq_frequency_table_target(policy,
							       freqmin < UINT_MAX ? freqmin + 1 : UINT_MAX,
							       min_f, max_f,
							       CPUFREQ_RELATION_L);
			if (unlikely(index < 0))
				return freqmax;

			freq = freq_table[index].frequency;

			/*
			 * If freqmax is the first frequency above
			 * freqmin then we have already found that
			 * this speed is fast enough.
			 */
			if (freq >= freqmax || freq <= freqmin) {
				freq = freqmax;
				break;
			}
		}
		/* If same frequency chosen as previous then done. */
	} while (freq != prevfreq);

	return freq;
}

static __maybe_unused unsigned int choose_freq(struct xrgov_policy *xg_policy,
					       u64 loadadjfreq)
{
	struct cpufreq_policy *policy = xg_policy->policy;
	unsigned int min_f, max_f;

	xres_read_policy_limits(policy, &min_f, &max_f);
	return choose_freq_from(xg_policy, loadadjfreq,
				READ_ONCE(policy->cur), min_f, max_f);
}

static bool cpu_is_overload(struct xrgov_cpu *xg_cpu)
{
	u64 idle_sum_time, time = 0;
	u64 delta_us, delta_ns;
	struct xrgov_policy *xg_policy = xg_cpu->xg_policy;

	idle_sum_time = get_cpu_idle_time(xg_cpu->cpu, &time, 0);
	if (time < xg_cpu->last_idle_update_time)
		return false;

	if (idle_sum_time > xg_cpu->last_idle_sum_time)
		xg_cpu->last_idle_update_time = time;

	xg_cpu->last_idle_sum_time = idle_sum_time;
	delta_us = time - xg_cpu->last_idle_update_time;
	if (check_mul_overflow(delta_us, (u64)NSEC_PER_USEC, &delta_ns))
		delta_ns = U64_MAX;

	return delta_ns > READ_ONCE(xg_policy->overload_duration_ns);
}

static unsigned int get_boost_freq(struct xrgov_policy *xg_policy,
				   unsigned int boost_flag)
{
	struct xrgov_tunables *tunables = xg_policy->tunables;
	unsigned int target_freq = 0;

	if (boost_flag == 0)
		return 0;

	if (xg_policy->rtg_freq_lock) {
		unsigned int rtg_freq = READ_ONCE(tunables->rtg_boost_freq);

		if (rtg_freq)
			return rtg_freq;
	}

	if (boost_flag & HISPEED_BOOST)
		target_freq = max(target_freq, READ_ONCE(tunables->hispeed_freq));

	if (boost_flag & WALT_CPUFREQ_BOOST_UPDATE)
		target_freq = max(target_freq, READ_ONCE(tunables->hispeed_freq));

	if (boost_flag & WALT_IRQ_BOOST)
		target_freq = max(target_freq, READ_ONCE(tunables->irq_boost_freq));

	if (boost_flag & WALT_CPUFREQ_EARLY_DET)
		target_freq = max(target_freq, READ_ONCE(tunables->ed_boost_freq));

	if (boost_flag & WALT_TOP_TASK_BOOST)
		target_freq = max(target_freq, READ_ONCE(tunables->tt_boost_freq));

	if (boost_flag & OVERLOAD_BOOST)
		target_freq = READ_ONCE(xg_policy->policy->max);

	return target_freq;
}

static void xrgov_get_util(struct xrgov_cpu *xg_cpu, bool raw)
{
	struct xrgov_policy *xg_policy = xg_cpu->xg_policy;
	unsigned int cpu = xg_cpu->cpu;
	unsigned long max;

	if (unlikely(cpu >= NR_CPUS))
		return;

	max = arch_scale_cpu_capacity(cpu);
	xg_cpu->reason = 0;
	xg_cpu->max = max;
	xg_cpu->util = cpu_util_freq_walt(cpu, &xg_cpu->walt_load, &xg_cpu->reason);
	trace_xresgov_cpu_util(cpu, xg_cpu->util, max, xg_cpu->reason);

	if (READ_ONCE(xg_policy->tunables->fl)) {
		xg_cpu->util = raw ? xg_cpu->walt_load.fl : xg_cpu->walt_load.fu;
		xg_cpu->reason = CPUFREQ_REASON_FL;
	}
}

/*
 * Track RTG frequency-lock edges across all callers so the 16ms lag window
 * starts cleanly on false -> true regardless of which callback observes it,
 * and stale rtg_freq_switch state never leaks across unlock/re-lock.
 */
static inline bool xres_update_rtg_lock(struct xrgov_policy *xg_policy)
{
	bool locked = xr_is_rtg_freq_locked(xg_policy->policy->cpus);

	if (locked) {
		if (!xg_policy->rtg_freq_lock)
			xg_policy->rtg_boost_time = xg_policy->update_time;
	} else {
		xg_policy->rtg_freq_switch = false;
	}
	xg_policy->rtg_freq_lock = locked;
	return locked;
}

static unsigned int adjust_rtg_freq(struct xrgov_policy *xg_policy,
				    unsigned int freq, unsigned int rtg_freq)
{
	if (freq <= rtg_freq)
		return rtg_freq;

	if (xg_policy->rtg_boost_time > xg_policy->update_time)
		return freq;

	/* Reactivate RTG lock freq and refresh boost start time */
	if (xg_policy->rtg_freq_switch) {
		xg_policy->rtg_freq_switch = false;
		xg_policy->rtg_boost_time = xg_policy->update_time;
	}

	/* During lag time use RTG freq to avoid stale high util from higher OPP */
	if (xg_policy->update_time - xg_policy->rtg_boost_time < RTG_LOCK_LAG_TIME_NS)
		return rtg_freq;

	/* Above RTG lock freq: reactivate lag window next time */
	xg_policy->rtg_boost_time = u64_add_sat(xg_policy->update_time,
						RTG_LOCK_LAG_TIME_NS >> 1);
	xg_policy->rtg_freq_switch = true;
	return freq;
}

static unsigned int freq_to_above_hispeed_delay(struct xrgov_tunables *tunables,
						unsigned int freq)
{
	unsigned long flags;
	unsigned int ret;
	int i;

	spin_lock_irqsave(&tunables->above_hispeed_delay_lock, flags);

	if (unlikely(tunables->nabove_hispeed_delay <= 0 ||
		     !tunables->above_hispeed_delay)) {
		spin_unlock_irqrestore(&tunables->above_hispeed_delay_lock, flags);
		return DEFAULT_RATE_LIMIT_US;
	}

	for (i = 0; i < tunables->nabove_hispeed_delay - 1 &&
	     freq >= tunables->above_hispeed_delay[i + 1]; i += 2)
		;

	ret = tunables->above_hispeed_delay[i];
	spin_unlock_irqrestore(&tunables->above_hispeed_delay_lock, flags);

	return ret;
}

static unsigned int freq_to_min_sample_time(struct xrgov_tunables *tunables,
					    unsigned int freq)
{
	unsigned long flags;
	unsigned int ret;
	int i;

	spin_lock_irqsave(&tunables->min_sample_time_lock, flags);

	if (unlikely(tunables->nmin_sample_time <= 0 ||
		     !tunables->min_sample_time)) {
		spin_unlock_irqrestore(&tunables->min_sample_time_lock, flags);
		return DEFAULT_RATE_LIMIT_US;
	}

	for (i = 0; i < tunables->nmin_sample_time - 1 &&
	     freq >= tunables->min_sample_time[i + 1]; i += 2)
		;

	ret = tunables->min_sample_time[i];
	spin_unlock_irqrestore(&tunables->min_sample_time_lock, flags);

	return ret;
}

static bool xrgov_up_down_rate_limit(struct xrgov_policy *xg_policy, u64 time,
				     unsigned int next_freq)
{
	struct xrgov_tunables *tunables = xg_policy->tunables;
	unsigned int hispeed_freq = READ_ONCE(tunables->hispeed_freq);
	unsigned int cur_next = xg_policy->next_freq;
	u64 delta_ns;

	if (cur_next < hispeed_freq)
		return false;

	if (next_freq > cur_next) {
		u64 above_hispeed_delay;

		delta_ns = time >= xg_policy->last_freq_update_time ?
			   time - xg_policy->last_freq_update_time : 0;
		above_hispeed_delay = freq_to_above_hispeed_delay(tunables, cur_next);
		trace_xresgov_cpu_limits_time(READ_ONCE(xg_policy->policy->cpu), time,
					      above_hispeed_delay,
					      xg_policy->last_freq_update_time,
					      delta_ns, cur_next, next_freq);

		if (delta_ns < (u64)NSEC_PER_USEC * above_hispeed_delay)
			return true;
	} else if (next_freq < cur_next) {
		u64 min_sample_time;

		min_sample_time = freq_to_min_sample_time(tunables, cur_next);
		delta_ns = time >= xg_policy->last_freq_update_time ?
			   time - xg_policy->last_freq_update_time : 0;
		trace_xresgov_cpu_limits_time(READ_ONCE(xg_policy->policy->cpu), time,
					      min_sample_time,
					      xg_policy->last_freq_update_time,
					      delta_ns, cur_next, next_freq);

		if (delta_ns < (u64)NSEC_PER_USEC * min_sample_time)
			return true;
	}

	return false;
}

static void xrgov_deferred_update(struct xrgov_policy *xg_policy)
{
	if (!xg_policy->work_in_progress) {
		xg_policy->work_in_progress = true;
		if (likely(cpu_online(raw_smp_processor_id()))) {
			irq_work_queue(&xg_policy->irq_work);
		} else {
			unsigned int online = cpumask_any(cpu_online_mask);

			if (likely(online < NR_CPUS))
				irq_work_queue_on(&xg_policy->irq_work, online);
			else
				xg_policy->work_in_progress = false;
		}
	}
}

static void xres_call_driver_adjust(unsigned int cpu, unsigned int freq,
				    bool do_adjust)
{
	void *cpufreq_drvdata = cpufreq_get_driver_data();

	if (cpufreq_drvdata) {
		void (*adjust_func)(unsigned int, unsigned int) =
			(void (*)(unsigned int, unsigned int))cpufreq_drvdata;

		adjust_func(cpu, do_adjust ? freq : 0);
	}
}

static bool xres_next_freq_share(struct xrgov_policy *xg_policy,
				 bool fast_switch)
{
	struct cpufreq_policy *policy = xg_policy->policy;
	struct xrgov_tunables *tunables = xg_policy->tunables;
	unsigned long lock_flags = 0;
	unsigned long util = 0, max_cap = 1;
	unsigned long max_pl = 0, max_nl = 0;
	unsigned int policy_cpu;
	unsigned int pl_cpu, nl_cpu, ed_cpu;
	bool has_ed = false;
	bool do_adjust = false;
	bool pl_en, nl_en;
	struct xrgov_cpu *target_xg_cpu;
	unsigned int cur_freq, min_f, max_f;
	unsigned int curfreq_util, cpu_load, freq, raw_freq, target_freq;
	unsigned int reason, rtg_freq;
	unsigned int j;

	if (!fast_switch)
		raw_spin_lock_irqsave(&xg_policy->update_lock, lock_flags);

	policy_cpu = READ_ONCE(policy->cpu);
	pl_cpu = policy_cpu;
	nl_cpu = policy_cpu;
	ed_cpu = policy_cpu;
	cur_freq = READ_ONCE(policy->cur);
	xres_read_policy_limits(policy, &min_f, &max_f);

	pl_en = READ_ONCE(tunables->pl);
	nl_en = READ_ONCE(tunables->nl);

	for_each_cpu(j, policy->cpus) {
		struct xrgov_cpu *j_xg_cpu;
		unsigned long j_util, j_max;

		if (unlikely(j >= NR_CPUS))
			continue;

		j_xg_cpu = &per_cpu(xrgov_cpu, j);
		xrgov_get_util(j_xg_cpu, xg_policy->rtg_freq_lock);

		if (j_xg_cpu->walt_load.ed_active) {
			has_ed = true;
			ed_cpu = j;
		}
		if (pl_en && j_xg_cpu->walt_load.pl > max_pl) {
			max_pl = j_xg_cpu->walt_load.pl;
			pl_cpu = j;
		}
		if (nl_en && j_xg_cpu->walt_load.nl > max_nl) {
			max_nl = j_xg_cpu->walt_load.nl;
			nl_cpu = j;
		}

		if (j_xg_cpu->reason == CPUFREQ_REASON_TT_LOAD ||
		    j_xg_cpu->reason == CPUFREQ_REASON_RTG_BOOST ||
		    j_xg_cpu->reason == CPUFREQ_REASON_IO_WAIT_BOOST)
			do_adjust = true;

		j_util = j_xg_cpu->util;
		if (uclamp_is_used()) {
			unsigned long uclamp_min = uclamp_rq_get(cpu_rq(j), UCLAMP_MIN);

			if (j_util < uclamp_min) {
				j_util = uclamp_min;
				j_xg_cpu->reason |= CPUFREQ_REASON_UCLAMP_MIN;
			}
		}

		j_max = j_xg_cpu->max;
		if ((unsigned __int128)j_util * max_cap >
		    (unsigned __int128)j_max * util) {
			util = j_util;
			max_cap = j_max;
			xg_policy->driving_cpu = j;
		}
	}

	if (!cpumask_test_cpu(xg_policy->driving_cpu, policy->cpus))
		xg_policy->driving_cpu = policy_cpu;

	if (unlikely(xg_policy->driving_cpu >= NR_CPUS)) {
		if (!fast_switch) {
			xg_policy->work_in_progress = false;
			raw_spin_unlock_irqrestore(&xg_policy->update_lock, lock_flags);
		}
		return false;
	}

	target_xg_cpu = &per_cpu(xrgov_cpu, xg_policy->driving_cpu);
	curfreq_util = freq_to_util(xg_policy->driving_cpu, cur_freq);
	if (unlikely(!curfreq_util)) {
		cpu_load = 0;
		freq = util ? util_to_freq(xg_policy->driving_cpu, util) : min_f;
	} else {
		u64 load64;

		if (check_mul_overflow((u64)util, 100ULL, &load64))
			load64 = U64_MAX;
		load64 /= curfreq_util;
		cpu_load = load64 > UINT_MAX ? UINT_MAX : (unsigned int)load64;
		freq = choose_freq_from(xg_policy,
					(u64)cpu_load * (u64)cur_freq,
					cur_freq, min_f, max_f);
	}

	trace_xresgov_cpu_load(cpu_load, util, curfreq_util,
			       cur_freq, freq, xg_policy->driving_cpu);

	if (cpu_load > READ_ONCE(tunables->hispeed_load) &&
	    (xg_policy->trigger_flags & WALT_CPUFREQ_ROLLOVER)) {
		target_xg_cpu->reason |= CPUFREQ_REASON_HISPEED;
		xg_policy->boost_flags |= HISPEED_BOOST;
		xg_policy->hispeed_boost_endtime_ns =
			u64_add_sat(xg_policy->update_time, xg_policy->boost_hold_ns);
	}

	reason = target_xg_cpu->reason;

	/* Keep start timestamp when entering RTG frequency lock */
	rtg_freq = READ_ONCE(tunables->rtg_boost_freq);
	if (xres_update_rtg_lock(xg_policy) && rtg_freq) {
		raw_freq = adjust_rtg_freq(xg_policy, freq, rtg_freq);
		if (raw_freq == rtg_freq)
			reason = CPUFREQ_REASON_RTG_BOOST;
		else
			reason &= ~CPUFREQ_REASON_HISPEED;
		goto resolve;
	}

	if (reason & CPUFREQ_REASON_HISPEED) {
		unsigned int hispeed_freq = READ_ONCE(tunables->hispeed_freq);

		if (nl_en && max_nl > mult_frac(util, NL_UTIL_RATIO_NUM,
						NL_UTIL_RATIO_DEN)) {
			freq = max_f;
			reason = (reason & ~CPUFREQ_REASON_HISPEED) |
				 CPUFREQ_REASON_NWD;
			xg_policy->driving_cpu = nl_cpu;
		} else if (freq < hispeed_freq) {
			freq = hispeed_freq;
		} else {
			reason &= ~CPUFREQ_REASON_HISPEED;
		}
	}

	if (max_pl && pl_en) {
		unsigned int pl_freq = util_to_freq(pl_cpu, max_pl);
		unsigned int step = READ_ONCE(tunables->pl_step_limit);

		if (pl_freq > freq && (pl_freq - freq) >= step) {
			freq = u32_add_sat(freq, step);
			reason |= CPUFREQ_REASON_PL;
			xg_policy->driving_cpu = pl_cpu;
		}
	}

	if (has_ed) {
		unsigned int ed_freq = READ_ONCE(tunables->ed_boost_freq);

		if (freq < ed_freq) {
			freq = ed_freq;
			reason = CPUFREQ_REASON_EARLY_DET;
			xg_policy->driving_cpu = ed_cpu;
		}
	}

	freq = xres_apply_adaptive_freq(tunables, freq, &reason);

	{
		unsigned int boost_freq = get_boost_freq(xg_policy,
							 xg_policy->boost_flags);

		if (freq < boost_freq) {
			raw_freq = boost_freq;
			reason = CPUFREQ_REASON_BOOST;
		} else {
			raw_freq = freq;
		}
	}

resolve:
	target_freq = xres_resolve_freq_bounds(policy, raw_freq, cur_freq,
					       min_f, max_f);
	trace_xresgov_next_freq(policy_cpu, util, max_cap, raw_freq,
				target_freq, policy, xg_policy->need_freq_update,
				xg_policy->driving_cpu, reason,
				xg_policy->trigger_flags, fast_switch ? 1U : 0U, 0U);

	if (xg_policy->need_freq_update) {
		xg_policy->need_freq_update = false;
	} else if (xg_policy->next_freq == target_freq) {
		if (!fast_switch) {
			xg_policy->work_in_progress = false;
			raw_spin_unlock_irqrestore(&xg_policy->update_lock, lock_flags);
		}
		return false;
	} else if (!(xg_policy->trigger_flags & WALT_RTG_BOOST) &&
		   xrgov_up_down_rate_limit(xg_policy, xg_policy->update_time,
					    target_freq)) {
		if (!fast_switch) {
			xg_policy->work_in_progress = false;
			raw_spin_unlock_irqrestore(&xg_policy->update_lock, lock_flags);
		}
		return true;
	}

	xg_policy->last_freq_update_time = xg_policy->update_time;
	xg_policy->next_freq = target_freq;
	xg_policy->cached_raw_freq = raw_freq;

	if (fast_switch) {
		cpufreq_driver_fast_switch(policy, target_freq);
	} else {
		xg_policy->work_in_progress = false;
		raw_spin_unlock_irqrestore(&xg_policy->update_lock, lock_flags);
		mutex_lock(&xg_policy->work_lock);
		__cpufreq_driver_target(policy, target_freq, CPUFREQ_RELATION_L);
		mutex_unlock(&xg_policy->work_lock);
	}

	xres_call_driver_adjust(policy_cpu, target_freq, do_adjust);
	return false;
}

static bool xrgov_iowait_reset(struct xrgov_cpu *xg_cpu, u64 time,
			       bool set_iowait_boost)
{
	/* Reset boost only if IOWAIT_BOOST_CLEAR_NS has elapsed since last request */
	if (time <= xg_cpu->last_iowait ||
	    (time - xg_cpu->last_iowait) <= (u64)IOWAIT_BOOST_CLEAR_NS)
		return false;

	xg_cpu->iowait_boost_pending = set_iowait_boost;
	xg_cpu->iowait_boost_freq = set_iowait_boost ?
		READ_ONCE(xg_cpu->xg_policy->tunables->iowait_boost_step) : 0;

	if (set_iowait_boost)
		xg_cpu->last_iowait = time;

	return true;
}

static void xrgov_iowait_boost(struct xrgov_cpu *xg_cpu, u64 time,
			       unsigned int flags)
{
	bool set_iowait_boost = (flags & WALT_IO_WAIT_BOOST) != 0;
	unsigned int step;

	if (!set_iowait_boost)
		return;

	if (xg_cpu->iowait_boost_freq &&
	    xrgov_iowait_reset(xg_cpu, time, true))
		return;

	if (xg_cpu->iowait_boost_pending)
		return;

	xg_cpu->iowait_boost_pending = true;
	xg_cpu->last_iowait = time;

	step = READ_ONCE(xg_cpu->xg_policy->tunables->iowait_boost_step);
	if (xg_cpu->iowait_boost_freq)
		xg_cpu->iowait_boost_freq = u32_add_sat(xg_cpu->iowait_boost_freq, step);
	else
		xg_cpu->iowait_boost_freq = step;
}

static void xrgov_iowait_apply(struct xrgov_cpu *xg_cpu, u64 time)
{
	unsigned int step;

	if (!xg_cpu->iowait_boost_freq)
		return;

	if (xrgov_iowait_reset(xg_cpu, time, false))
		return;

	if (!xg_cpu->iowait_boost_pending) {
		step = READ_ONCE(xg_cpu->xg_policy->tunables->iowait_boost_step);
		xg_cpu->iowait_boost_freq >>= 1;
		if (xg_cpu->iowait_boost_freq < step) {
			xg_cpu->iowait_boost_freq = 0;
			return;
		}
	}

	xg_cpu->iowait_boost_pending = false;
	trace_xresgov_io_wait_boost(xg_cpu->cpu,
				    READ_ONCE(xg_cpu->xg_policy->policy->cur),
				    xg_cpu->iowait_boost_freq);
}

static void xrgov_update_boost_flags(struct xrgov_policy *xg_policy, u64 time,
				     unsigned int flags)
{
	struct xrgov_tunables *tunables = xg_policy->tunables;
	unsigned int boost_dur = READ_ONCE(tunables->boost_duration);
	u64 hold_ns, expire_ns;

	if (boost_dur) {
		hold_ns = (u64)boost_dur * NSEC_PER_USEC;
	} else {
		u64 ws = get_walt_window_size();

		hold_ns = ws > BOOST_HOLD_WINDOW_MARGIN_NS ?
			  ws - BOOST_HOLD_WINDOW_MARGIN_NS : 0;
	}
	xg_policy->boost_hold_ns = hold_ns;

	if (time > xg_policy->boostpulse_endtime_ns)
		xg_policy->boost_flags &= ~WALT_CPUFREQ_BOOST_UPDATE;

	expire_ns = u64_add_sat(time, hold_ns);

	if (flags & WALT_CPUFREQ_EARLY_DET)
		xg_policy->ed_boost_endtime_ns = expire_ns;
	if (time > xg_policy->ed_boost_endtime_ns)
		xg_policy->boost_flags &= ~WALT_CPUFREQ_EARLY_DET;

	if (flags & WALT_TOP_TASK_BOOST)
		xg_policy->tt_boost_endtime_ns = expire_ns;
	if (time > xg_policy->tt_boost_endtime_ns)
		xg_policy->boost_flags &= ~WALT_TOP_TASK_BOOST;

	if (flags & OVERLOAD_BOOST)
		xg_policy->overload_boost_endtime_ns = expire_ns;
	if (time > xg_policy->overload_boost_endtime_ns)
		xg_policy->boost_flags &= ~OVERLOAD_BOOST;

	if (time > xg_policy->hispeed_boost_endtime_ns)
		xg_policy->boost_flags &= ~HISPEED_BOOST;

	if (flags & WALT_IRQ_UNBOOST)
		xg_policy->boost_flags &= ~WALT_IRQ_BOOST;

	xg_policy->boost_flags = (xg_policy->boost_flags | flags) & XRES_BOOST_FLAGS_MASK;
}

static void xrgov_cpu_boost(struct xrgov_cpu *xg_cpu, u64 time)
{
	struct xrgov_policy *xg_policy = xg_cpu->xg_policy;
	struct cpufreq_policy *policy = xg_policy->policy;
	struct xrgov_tunables *tunables = xg_policy->tunables;
	unsigned int boost_freq, target_freq;

	if (xg_cpu->flags & WALT_RTG_BOOST)
		return;

	if (xres_update_rtg_lock(xg_policy) && READ_ONCE(tunables->rtg_boost_freq))
		return;

	boost_freq = get_boost_freq(xg_policy, xg_policy->boost_flags);
	if (!boost_freq) {
		if (xg_policy->last_boost_freq)
			xg_cpu->flags |= WALT_CPUFREQ_BOOST_CLEAR;
		xg_policy->last_boost_freq = 0;
		return;
	}

	xg_policy->last_boost_freq = boost_freq;
	boost_freq = xres_apply_adaptive_freq(tunables, boost_freq, &xg_cpu->reason);
	target_freq = xres_resolve_freq(policy, boost_freq);

	trace_xresgov_next_freq(READ_ONCE(policy->cpu), xg_cpu->util, xg_cpu->max,
				boost_freq, target_freq, policy,
				xg_policy->need_freq_update, xg_cpu->cpu,
				CPUFREQ_REASON_BOOST, xg_policy->boost_flags,
				1U, 1U);

	if (READ_ONCE(policy->cur) < target_freq) {
		if (policy->fast_switch_enabled) {
			xg_policy->last_freq_update_time = time;
			xg_policy->next_freq = target_freq;
			xg_policy->cached_raw_freq = target_freq;
			cpufreq_driver_fast_switch(policy, target_freq);
		} else {
			xrgov_deferred_update(xg_policy);
		}
	}
}

static bool xrgov_cpufreq_fastswitch(struct xrgov_cpu *xg_cpu,
				     unsigned int flags, u64 time)
{
	struct xrgov_policy *xg_policy = xg_cpu->xg_policy;
	struct cpufreq_policy *policy = xg_policy->policy;
	struct xrgov_tunables *tunables = xg_policy->tunables;
	unsigned int cur_freq, raw_freq, target_freq;

	xrgov_iowait_apply(xg_cpu, time);

	if (flags & XRES_SHARE_EVAL_FLAGS)
		return xres_next_freq_share(xg_policy, true);

	if (xres_update_rtg_lock(xg_policy) && READ_ONCE(tunables->rtg_boost_freq))
		return false;

	cur_freq = READ_ONCE(policy->cur);
	if (flags & WALT_IO_WAIT_BOOST) {
		unsigned int upper = READ_ONCE(tunables->iowait_upper_limit);
		unsigned int step = READ_ONCE(tunables->iowait_boost_step);

		raw_freq = xg_cpu->iowait_boost_freq ?
			   u32_add_sat(cur_freq, step) : 0;
		raw_freq = min(raw_freq, upper);
		xg_cpu->reason = CPUFREQ_REASON_IO_WAIT_BOOST;
	} else if ((flags & WALT_CPUFREQ_PL) && READ_ONCE(tunables->pl)) {
		unsigned int pl_freq;
		unsigned int step = READ_ONCE(tunables->pl_step_limit);
		unsigned int pl_max = READ_ONCE(tunables->pl_max_freq);

		xg_cpu->util = cpu_util_freq_walt(xg_cpu->cpu,
						  &xg_cpu->walt_load,
						  &xg_cpu->reason);
		pl_freq = util_to_freq(xg_cpu->cpu, xg_cpu->walt_load.pl);
		if (pl_freq <= cur_freq || (pl_freq - cur_freq) < step)
			return false;
		raw_freq = min(pl_freq, pl_max);
		xg_cpu->reason = CPUFREQ_REASON_PL;
	} else {
		return false;
	}

	raw_freq = xres_apply_adaptive_freq(tunables, raw_freq, &xg_cpu->reason);
	target_freq = xres_resolve_freq(policy, raw_freq);
	if (target_freq <= cur_freq)
		return false;

	if (policy->fast_switch_enabled) {
		xg_policy->last_freq_update_time = time;
		xg_policy->next_freq = target_freq;
		xg_policy->cached_raw_freq = target_freq;
		cpufreq_driver_fast_switch(policy, target_freq);
	} else {
		xrgov_deferred_update(xg_policy);
	}

	trace_xresgov_next_freq(READ_ONCE(policy->cpu), xg_cpu->util, xg_cpu->max,
				raw_freq, target_freq, policy,
				xg_policy->need_freq_update, xg_cpu->cpu,
				xg_cpu->reason, flags, 1U, 0U);
	return false;
}

static void xrgov_slack_timer_resched(struct xrgov_policy *xg_policy)
{
	struct cpufreq_policy *policy = xg_policy->policy;
	struct xrgov_tunables *tunables = xg_policy->tunables;
	unsigned long lock_flags;
	unsigned int slack_us;

	raw_spin_lock_irqsave(&xg_policy->timer_lock, lock_flags);

	if (!READ_ONCE(xg_policy->governor_enabled))
		goto unlock;

	timer_delete(&xg_policy->pol_slack_timer);

	slack_us = READ_ONCE(tunables->timer_slack);
	if (slack_us > 0) {
		unsigned int cur = READ_ONCE(policy->cur);
		unsigned int min_f = READ_ONCE(policy->min);
		unsigned int policy_cpu = READ_ONCE(policy->cpu);

		if (cur > min_f &&
		    cur > READ_ONCE(tunables->adaptive_low_freq) &&
		    likely(policy_cpu < NR_CPUS)) {
			xg_policy->pol_slack_timer.expires =
				jiffies + usecs_to_jiffies(slack_us);
			add_timer_on(&xg_policy->pol_slack_timer, policy_cpu);
		}
	}

unlock:
	raw_spin_unlock_irqrestore(&xg_policy->timer_lock, lock_flags);
}

static void xrgov_update_freq(struct xresgov_callback *cb, u64 time,
			      unsigned int flags)
{
	struct xrgov_cpu *xg_cpu = container_of(cb, struct xrgov_cpu, cb);
	struct xrgov_policy *xg_policy = xg_cpu->xg_policy;
	struct xrgov_tunables *tunables;
	struct cpufreq_policy *policy;
	unsigned long lock_flag;

	if (!xg_policy || !smp_load_acquire(&xg_policy->governor_enabled))
		return;

	tunables = xg_policy->tunables;
	policy = xg_policy->policy;

	xrgov_iowait_boost(xg_cpu, time, flags);

	if (cpu_is_overload(xg_cpu))
		flags |= OVERLOAD_BOOST;

	trace_xresgov_trigger(xg_cpu->cpu, flags);

	if (flags == WALT_CPUFREQ_PL && !READ_ONCE(tunables->pl))
		return;

	raw_spin_lock_irqsave(&xg_policy->update_lock, lock_flag);

	{
		unsigned int cur_freq = READ_ONCE(policy->cur);
		unsigned int prev_boost_freq;

		if (flags == WALT_CPUFREQ_IC_MIGRATION_ADD) {
			if (cur_freq >= READ_ONCE(policy->max))
				goto out;
		} else if (flags & (WALT_CPUFREQ_IC_MIGRATION_SUB | WALT_CPUFREQ_SLACK_TIMER)) {
			if (cur_freq <= READ_ONCE(policy->min) ||
			    cur_freq <= READ_ONCE(tunables->adaptive_low_freq))
				goto out;
		} else if (flags == 0) {
			goto out;
		}

		xg_cpu->flags = flags;
		xg_policy->update_time = time;

		prev_boost_freq = xg_policy->last_boost_freq;
		xrgov_update_boost_flags(xg_policy, time, flags);
		xrgov_cpu_boost(xg_cpu, time);

		if ((flags & ~(XRES_BOOST_FLAGS_MASK | WALT_CPUFREQ_SLACK_TIMER)) ||
		    (xg_cpu->flags & WALT_CPUFREQ_BOOST_CLEAR)) {
			bool boost_cleared =
				(xg_cpu->flags & WALT_CPUFREQ_BOOST_CLEAR) &&
				!xg_policy->last_boost_freq;

			xg_policy->trigger_flags = flags & ~WALT_CPUFREQ_SLACK_TIMER;
			if (xrgov_should_update_freq(xg_policy, time, flags)) {
				if (policy->fast_switch_enabled) {
					if (xrgov_cpufreq_fastswitch(xg_cpu, xg_cpu->flags, time) &&
					    boost_cleared)
						xg_policy->last_boost_freq = prev_boost_freq;
				} else {
					xrgov_deferred_update(xg_policy);
				}
			} else if (boost_cleared) {
				/* Keep clear pending until rate_limit_us expires */
				xg_policy->last_boost_freq = prev_boost_freq;
			}
		}
	}

out:
	raw_spin_unlock_irqrestore(&xg_policy->update_lock, lock_flag);
	xrgov_slack_timer_resched(xg_policy);
}

static void xrgov_work(struct kthread_work *work)
{
	struct xrgov_policy *xg_policy = container_of(work, struct xrgov_policy, work);

	xres_next_freq_share(xg_policy, false);
}

static void xrgov_irq_work(struct irq_work *irq_work)
{
	struct xrgov_policy *xg_policy =
		container_of(irq_work, struct xrgov_policy, irq_work);

	kthread_queue_work(&xres_worker, &xg_policy->work);
}

/************************** sysfs interface ************************/

static inline struct xrgov_tunables *to_xrgov_tunables(struct gov_attr_set *attr_set)
{
	return container_of(attr_set, struct xrgov_tunables, attr_set);
}

#define U32_ATTR_SIMPLE_SHOW(_name)				\
static ssize_t _name##_show(struct gov_attr_set *attr_set,	\
			    char *buf)				\
{								\
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set); \
	return snprintf(buf, PAGE_SIZE, "%u\n", READ_ONCE(tunables->_name)); \
}

#define U32_ATTR_SIMPLE_STORE(_name)				\
static ssize_t _name##_store(struct gov_attr_set *attr_set,	\
			     const char *buf, size_t count)	\
{								\
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set); \
	unsigned int val;					\
	if (kstrtouint(buf, 10, &val))				\
		return -EINVAL;					\
	WRITE_ONCE(tunables->_name, val);			\
	return count;						\
}

#define BOOL_ATTR_SIMPLE_STORE(_name)				\
static ssize_t _name##_store(struct gov_attr_set *attr_set,	\
			     const char *buf, size_t count)	\
{								\
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set); \
	unsigned int val;					\
	if (kstrtouint(buf, 10, &val))				\
		return -EINVAL;					\
	WRITE_ONCE(tunables->_name, val != 0);			\
	return count;						\
}

static ssize_t rate_limit_us_show(struct gov_attr_set *attr_set, char *buf)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);

	return snprintf(buf, PAGE_SIZE, "%u\n", READ_ONCE(tunables->rate_limit_us));
}

static ssize_t
rate_limit_us_store(struct gov_attr_set *attr_set, const char *buf, size_t count)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	struct xrgov_policy *xg_policy;
	unsigned int rate_limit_us;

	if (kstrtouint(buf, 10, &rate_limit_us))
		return -EINVAL;

	if (!rate_limit_us)
		return -EINVAL;

	if (rate_limit_us > MAX_RATE_LIMIT_US)
		rate_limit_us = MAX_RATE_LIMIT_US;

	WRITE_ONCE(tunables->rate_limit_us, rate_limit_us);

	list_for_each_entry(xg_policy, &attr_set->policy_list, tunables_hook) {
		if (xg_policy->tunables == tunables)
			WRITE_ONCE(xg_policy->freq_update_delay_ns,
				   (u64)rate_limit_us * NSEC_PER_USEC);
	}

	return count;
}

static unsigned int *get_tokenized_data(const char *buf, size_t count,
					int *num_tokens)
{
	size_t i;
	size_t ntokens = 1;
	unsigned int *tokenized_data;
	size_t max_len, len, pos;

	if (!buf || !num_tokens || count == 0)
		return ERR_PTR(-EINVAL);

	max_len = count < PAGE_SIZE ? count : PAGE_SIZE;
	for (len = 0; len < max_len && buf[len] != '\0'; len++)
		;
	if (len == 0 || len >= PAGE_SIZE)
		return ERR_PTR(-EINVAL);

	/* Strip a single trailing newline as produced by shell echo */
	if (buf[len - 1] == '\n') {
		len--;
		if (len == 0)
			return ERR_PTR(-EINVAL);
	}

	for (pos = 0; pos < len; pos++) {
		char c = buf[pos];

		if (c == ' ' || c == ':') {
			/* Reject leading, trailing, or consecutive delimiters */
			if (pos == 0 || pos + 1 == len ||
			    buf[pos - 1] == ' ' || buf[pos - 1] == ':')
				return ERR_PTR(-EINVAL);
			if (ntokens >= (size_t)MAX_TOKENIZED_ENTRIES)
				return ERR_PTR(-EINVAL);
			ntokens++;
		} else if (c < '0' || c > '9') {
			return ERR_PTR(-EINVAL);
		}
	}

	if (!(ntokens & 0x1U))
		return ERR_PTR(-EINVAL);

	tokenized_data = kmalloc_array(ntokens, sizeof(unsigned int), GFP_KERNEL);
	if (!tokenized_data)
		return ERR_PTR(-ENOMEM);

	pos = 0;
	i = 0;
	while (i < ntokens && pos < len) {
		unsigned int val = 0;
		size_t start = pos;

		while (pos < len && buf[pos] != ' ' && buf[pos] != ':') {
			unsigned int digit = (unsigned int)(buf[pos] - '0');

			if (val > (UINT_MAX - digit) / 10U)
				goto err_kfree;
			val = val * 10U + digit;
			pos++;
		}

		if (pos == start)
			goto err_kfree;

		tokenized_data[i++] = val;
		if (pos < len)
			pos++;
	}

	if (i != ntokens || pos != len)
		goto err_kfree;

	*num_tokens = (int)ntokens;
	return tokenized_data;

err_kfree:
	kfree(tokenized_data);
	return ERR_PTR(-EINVAL);
}

static ssize_t xres_show_tokenized(char *buf, const unsigned int *arr, int count)
{
	ssize_t ret = 0;
	int i;

	if (unlikely(!arr || count <= 0))
		return scnprintf(buf, PAGE_SIZE, "\n");

	for (i = 0; i < count; i++) {
		ret += scnprintf(buf + ret, PAGE_SIZE - ret, "%u%s",
				 arr[i], (i & 0x1) ? ":" : " ");
		if (ret >= PAGE_SIZE - 1)
			break;
	}

	if (ret > 0)
		scnprintf(buf + ret - 1, PAGE_SIZE - ret + 1, "\n");
	else
		ret = scnprintf(buf, PAGE_SIZE, "\n");

	return ret;
}

static ssize_t above_hispeed_delay_show(struct gov_attr_set *attr_set,
					char *buf)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	unsigned long flags;
	ssize_t ret;

	spin_lock_irqsave(&tunables->above_hispeed_delay_lock, flags);
	ret = xres_show_tokenized(buf, tunables->above_hispeed_delay,
				  tunables->nabove_hispeed_delay);
	spin_unlock_irqrestore(&tunables->above_hispeed_delay_lock, flags);

	return ret;
}

static ssize_t above_hispeed_delay_store(struct gov_attr_set *attr_set,
					 const char *buf, size_t count)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	unsigned int *new_above_hispeed_delay, *old_above_hispeed_delay;
	unsigned long flags;
	int ntokens;

	new_above_hispeed_delay = get_tokenized_data(buf, count, &ntokens);
	if (IS_ERR(new_above_hispeed_delay))
		return PTR_ERR(new_above_hispeed_delay);

	spin_lock_irqsave(&tunables->above_hispeed_delay_lock, flags);
	old_above_hispeed_delay = tunables->above_hispeed_delay;
	tunables->above_hispeed_delay = new_above_hispeed_delay;
	tunables->nabove_hispeed_delay = ntokens;
	spin_unlock_irqrestore(&tunables->above_hispeed_delay_lock, flags);

	if (old_above_hispeed_delay != default_above_hispeed_delay)
		kfree(old_above_hispeed_delay);

	return count;
}

static ssize_t min_sample_time_show(struct gov_attr_set *attr_set, char *buf)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	unsigned long flags;
	ssize_t ret;

	spin_lock_irqsave(&tunables->min_sample_time_lock, flags);
	ret = xres_show_tokenized(buf, tunables->min_sample_time,
				  tunables->nmin_sample_time);
	spin_unlock_irqrestore(&tunables->min_sample_time_lock, flags);

	return ret;
}

static ssize_t min_sample_time_store(struct gov_attr_set *attr_set,
				     const char *buf, size_t count)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	unsigned int *new_min_sample_time, *old_min_sample_time;
	unsigned long flags;
	int ntokens;

	new_min_sample_time = get_tokenized_data(buf, count, &ntokens);
	if (IS_ERR(new_min_sample_time))
		return PTR_ERR(new_min_sample_time);

	spin_lock_irqsave(&tunables->min_sample_time_lock, flags);
	old_min_sample_time = tunables->min_sample_time;
	tunables->min_sample_time = new_min_sample_time;
	tunables->nmin_sample_time = ntokens;
	spin_unlock_irqrestore(&tunables->min_sample_time_lock, flags);

	if (old_min_sample_time != default_min_sample_time)
		kfree(old_min_sample_time);

	return count;
}

U32_ATTR_SIMPLE_SHOW(hispeed_freq);
U32_ATTR_SIMPLE_STORE(hispeed_freq);

U32_ATTR_SIMPLE_SHOW(hispeed_load);
U32_ATTR_SIMPLE_STORE(hispeed_load);

static ssize_t boostpulse_store(struct gov_attr_set *attr_set,
				const char *buf, size_t count)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	struct xrgov_policy *xg_policy;
	unsigned int val;

	if (kstrtouint(buf, 10, &val))
		return -EINVAL;

	if (val != 1)
		return -EINVAL;

	list_for_each_entry(xg_policy, &attr_set->policy_list, tunables_hook) {
		if (xg_policy->tunables == tunables) {
			unsigned int cpu = READ_ONCE(xg_policy->policy->cpu);
			unsigned long flags, upd_flags;
			struct rq *rq;
			u64 now, min_interval_ns, dur_ns;
			bool throttled;

			if (unlikely(cpu >= NR_CPUS))
				continue;

			rq = cpu_rq(cpu);
			min_interval_ns =
				(u64)READ_ONCE(tunables->boostpulse_min_interval) *
				NSEC_PER_USEC;
			dur_ns = (u64)READ_ONCE(tunables->boostpulse_duration) *
				 NSEC_PER_USEC;

			raw_spin_lock_irqsave(&rq->__lock, flags);
			raw_spin_lock_irqsave(&xg_policy->update_lock, upd_flags);
			now = walt_sched_clock();
			throttled = u64_add_sat(xg_policy->boostpulse_endtime_ns,
						min_interval_ns) > now;
			if (!throttled)
				xg_policy->boostpulse_endtime_ns = u64_add_sat(now, dur_ns);
			raw_spin_unlock_irqrestore(&xg_policy->update_lock, upd_flags);
			if (!throttled)
				xresgov_run_callback(cpu, WALT_CPUFREQ_BOOST_UPDATE);
			raw_spin_unlock_irqrestore(&rq->__lock, flags);
			if (throttled)
				return count;
		}
	}

	return count;
}

U32_ATTR_SIMPLE_SHOW(boostpulse_duration);
U32_ATTR_SIMPLE_STORE(boostpulse_duration);

U32_ATTR_SIMPLE_SHOW(overload_duration);

static ssize_t
overload_duration_store(struct gov_attr_set *attr_set, const char *buf, size_t count)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	struct xrgov_policy *xg_policy;
	unsigned int val;

	if (kstrtouint(buf, 10, &val))
		return -EINVAL;

	if (val > MAX_OVERLOAD_DURATION)
		return -EINVAL;

	WRITE_ONCE(tunables->overload_duration, val);

	list_for_each_entry(xg_policy, &attr_set->policy_list, tunables_hook) {
		if (xg_policy->tunables == tunables)
			WRITE_ONCE(xg_policy->overload_duration_ns,
				   (u64)val * NSEC_PER_MSEC);
	}

	return count;
}

static ssize_t target_loads_show(struct gov_attr_set *attr_set, char *buf)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	unsigned long flags;
	ssize_t ret;

	spin_lock_irqsave(&tunables->target_loads_lock, flags);
	ret = xres_show_tokenized(buf, tunables->target_loads,
				  tunables->ntarget_loads);
	spin_unlock_irqrestore(&tunables->target_loads_lock, flags);

	return ret;
}

static ssize_t
target_loads_store(struct gov_attr_set *attr_set, const char *buf, size_t count)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	unsigned int *new_target_loads, *old_target_loads;
	unsigned long flags;
	int ntokens;
	int i;

	new_target_loads = get_tokenized_data(buf, count, &ntokens);
	if (IS_ERR(new_target_loads))
		return PTR_ERR(new_target_loads);

	for (i = 0; i < ntokens; i++) {
		if (new_target_loads[i] == 0) {
			kfree(new_target_loads);
			return -EINVAL;
		}
	}

	spin_lock_irqsave(&tunables->target_loads_lock, flags);
	old_target_loads = tunables->target_loads;
	tunables->target_loads = new_target_loads;
	tunables->ntarget_loads = ntokens;
	spin_unlock_irqrestore(&tunables->target_loads_lock, flags);

	if (old_target_loads != default_target_loads)
		kfree(old_target_loads);

	return count;
}

U32_ATTR_SIMPLE_SHOW(timer_slack);
U32_ATTR_SIMPLE_STORE(timer_slack);

U32_ATTR_SIMPLE_SHOW(adaptive_low_freq);
U32_ATTR_SIMPLE_STORE(adaptive_low_freq);

U32_ATTR_SIMPLE_SHOW(adaptive_high_freq);
U32_ATTR_SIMPLE_STORE(adaptive_high_freq);

U32_ATTR_SIMPLE_SHOW(iowait_boost_step);

static ssize_t
iowait_boost_step_store(struct gov_attr_set *attr_set, const char *buf, size_t count)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	unsigned int val;

	if (kstrtouint(buf, 10, &val))
		return -EINVAL;

	if (val > IOWAIT_BOOST_STEP_MAX)
		return -EINVAL;

	WRITE_ONCE(tunables->iowait_boost_step, val);
	return count;
}

U32_ATTR_SIMPLE_SHOW(iowait_upper_limit);
U32_ATTR_SIMPLE_STORE(iowait_upper_limit);

U32_ATTR_SIMPLE_SHOW(rtg_boost_freq);

static ssize_t rtg_boost_freq_store(struct gov_attr_set *attr_set,
				    const char *buf, size_t count)
{
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);
	struct xrgov_policy *xg_policy;
	unsigned int val;

	if (kstrtouint(buf, 10, &val))
		return -EINVAL;

	list_for_each_entry(xg_policy, &attr_set->policy_list, tunables_hook) {
		if (xg_policy->tunables == tunables &&
		    val != READ_ONCE(tunables->rtg_boost_freq)) {
			unsigned int cpu = READ_ONCE(xg_policy->policy->cpu);
			unsigned long flags;
			struct rq *rq;

			if (unlikely(cpu >= NR_CPUS))
				continue;

			WRITE_ONCE(tunables->rtg_boost_freq, val);
			rq = cpu_rq(cpu);
			raw_spin_lock_irqsave(&rq->__lock, flags);
			xresgov_run_callback(cpu, WALT_RTG_BOOST);
			raw_spin_unlock_irqrestore(&rq->__lock, flags);
			break;
		}
	}

	return count;
}

U32_ATTR_SIMPLE_SHOW(irq_boost_freq);
U32_ATTR_SIMPLE_STORE(irq_boost_freq);

U32_ATTR_SIMPLE_SHOW(fl);
BOOL_ATTR_SIMPLE_STORE(fl);

U32_ATTR_SIMPLE_SHOW(pl);
BOOL_ATTR_SIMPLE_STORE(pl);

U32_ATTR_SIMPLE_SHOW(nl);
BOOL_ATTR_SIMPLE_STORE(nl);

U32_ATTR_SIMPLE_SHOW(pl_max_freq);
U32_ATTR_SIMPLE_STORE(pl_max_freq);

U32_ATTR_SIMPLE_SHOW(pl_step_limit);
U32_ATTR_SIMPLE_STORE(pl_step_limit);

U32_ATTR_SIMPLE_SHOW(ed_boost_freq);
U32_ATTR_SIMPLE_STORE(ed_boost_freq);

struct governor_attr rate_limit_us = __ATTR_RW_MODE(rate_limit_us, 0660);
struct governor_attr above_hispeed_delay = __ATTR_RW_MODE(above_hispeed_delay, 0660);
struct governor_attr min_sample_time = __ATTR_RW_MODE(min_sample_time, 0660);
struct governor_attr hispeed_freq = __ATTR_RW_MODE(hispeed_freq, 0660);
struct governor_attr hispeed_load = __ATTR_RW_MODE(hispeed_load, 0660);
struct governor_attr boostpulse = __ATTR_WO(boostpulse);
struct governor_attr boostpulse_duration = __ATTR_RW_MODE(boostpulse_duration, 0660);
struct governor_attr overload_duration = __ATTR_RW_MODE(overload_duration, 0660);
struct governor_attr target_loads = __ATTR_RW_MODE(target_loads, 0660);
struct governor_attr timer_slack = __ATTR_RW_MODE(timer_slack, 0660);
struct governor_attr adaptive_low_freq = __ATTR_RW_MODE(adaptive_low_freq, 0660);
struct governor_attr adaptive_high_freq = __ATTR_RW_MODE(adaptive_high_freq, 0660);
struct governor_attr iowait_boost_step = __ATTR_RW_MODE(iowait_boost_step, 0660);
struct governor_attr iowait_upper_limit = __ATTR_RW_MODE(iowait_upper_limit, 0660);
struct governor_attr rtg_boost_freq = __ATTR_RW_MODE(rtg_boost_freq, 0660);
struct governor_attr irq_boost_freq = __ATTR_RW_MODE(irq_boost_freq, 0660);
struct governor_attr fl = __ATTR_RW_MODE(fl, 0660);
struct governor_attr pl = __ATTR_RW_MODE(pl, 0660);
struct governor_attr nl = __ATTR_RW_MODE(nl, 0660);
struct governor_attr pl_max_freq = __ATTR_RW_MODE(pl_max_freq, 0660);
struct governor_attr pl_step_limit = __ATTR_RW_MODE(pl_step_limit, 0660);
struct governor_attr ed_boost_freq = __ATTR_RW_MODE(ed_boost_freq, 0660);

#ifdef CONFIG_XRING_DEBUG
#define FLAG_LIST_SIZE 10
static ssize_t touch_run_callback_store(struct gov_attr_set *attr_set,
					const char *buf, size_t count)
{
	struct xrgov_policy *xg_policy;
	unsigned int val, flag, j;
	static const unsigned int flag_map[FLAG_LIST_SIZE] = {
		WALT_RTG_BOOST, WALT_IO_WAIT_BOOST,
		WALT_TOP_TASK_BOOST, WALT_CPUFREQ_EARLY_DET,
		WALT_IRQ_BOOST, 0
	};

	if (kstrtouint(buf, 10, &val) || val >= FLAG_LIST_SIZE)
		return -EINVAL;

	flag = flag_map[val];

	list_for_each_entry(xg_policy, &attr_set->policy_list, tunables_hook) {
		for_each_cpu(j, xg_policy->policy->cpus) {
			struct rq *rq;
			unsigned long flags;

			if (unlikely(j >= NR_CPUS))
				continue;

			rq = cpu_rq(j);
			raw_spin_lock_irqsave(&rq->__lock, flags);
			xresgov_run_callback(j, flag);
			raw_spin_unlock_irqrestore(&rq->__lock, flags);
		}
	}

	return count;
}
struct governor_attr touch_run_callback = __ATTR_WO(touch_run_callback);
#endif

static struct attribute *xrgov_attrs[] = {
	&rate_limit_us.attr,
	&above_hispeed_delay.attr,
	&min_sample_time.attr,
	&hispeed_freq.attr,
	&hispeed_load.attr,
	&boostpulse.attr,
	&boostpulse_duration.attr,
	&overload_duration.attr,
	&target_loads.attr,
	&timer_slack.attr,
	&adaptive_low_freq.attr,
	&adaptive_high_freq.attr,
	&iowait_boost_step.attr,
	&iowait_upper_limit.attr,
	&rtg_boost_freq.attr,
	&irq_boost_freq.attr,
	&fl.attr,
	&pl.attr,
	&nl.attr,
	&pl_max_freq.attr,
	&pl_step_limit.attr,
	&ed_boost_freq.attr,
#ifdef CONFIG_XRING_DEBUG
	&touch_run_callback.attr,
#endif
	NULL
};
ATTRIBUTE_GROUPS(xrgov);

static void xrgov_free_tunable_array(unsigned int *arr, unsigned int *def_arr)
{
	if (arr && arr != def_arr)
		kfree(arr);
}

static noinline void xrgov_copy_u32_array(unsigned int *dst,
					  const unsigned int *src, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		dst[i] = src[i];
}

static unsigned int *xrgov_dup_tunable_array(const unsigned int *src, int n,
					     unsigned int *def_arr, int def_n,
					     int *out_n)
{
	unsigned int *copy;

	if (!src || src == def_arr || n <= 0 || n > MAX_TOKENIZED_ENTRIES) {
		*out_n = def_n;
		return def_arr;
	}

	copy = kmalloc_array((size_t)n, sizeof(unsigned int), GFP_KERNEL);
	if (!copy) {
		*out_n = def_n;
		return def_arr;
	}

	xrgov_copy_u32_array(copy, src, (size_t)n);
	*out_n = n;
	return copy;
}

/*
 * Snapshot a spinlock-protected tunable array without allocating under lock.
 * Returns ERR_PTR(-ENOMEM) on allocation failure so callers can preserve any
 * previously cached custom array instead of silently overwriting with defaults.
 */
static unsigned int *xrgov_dup_tunable_array_locked(spinlock_t *lock,
						    unsigned int * const *src_ptr,
						    const int *n_ptr,
						    unsigned int *def_arr,
						    int def_n,
						    int *out_n)
{
	unsigned int *copy = NULL;
	unsigned long flags;
	size_t cap = 0;

	for (;;) {
		const unsigned int *src;
		int cur_n;

		spin_lock_irqsave(lock, flags);
		src = *src_ptr;
		cur_n = *n_ptr;
		if (!src || src == def_arr || cur_n <= 0 ||
		    cur_n > MAX_TOKENIZED_ENTRIES) {
			spin_unlock_irqrestore(lock, flags);
			kfree(copy);
			*out_n = def_n;
			return def_arr;
		}
		if (copy && (size_t)cur_n <= cap) {
			xrgov_copy_u32_array(copy, src, (size_t)cur_n);
			spin_unlock_irqrestore(lock, flags);
			*out_n = cur_n;
			return copy;
		}
		spin_unlock_irqrestore(lock, flags);

		kfree(copy);
		cap = (size_t)cur_n;
		copy = kmalloc_array(cap, sizeof(unsigned int), GFP_KERNEL);
		if (!copy)
			return ERR_PTR(-ENOMEM);
	}
}

static void xrgov_tunables_free(struct kobject *kobj)
{
	struct gov_attr_set *attr_set = container_of(kobj, struct gov_attr_set, kobj);
	struct xrgov_tunables *tunables = to_xrgov_tunables(attr_set);

	xrgov_free_tunable_array(tunables->above_hispeed_delay,
				 default_above_hispeed_delay);
	xrgov_free_tunable_array(tunables->min_sample_time,
				 default_min_sample_time);
	xrgov_free_tunable_array(tunables->target_loads,
				 default_target_loads);
	kfree(tunables);
}

static struct kobj_type xrgov_tunables_ktype = {
	.default_groups = xrgov_groups,
	.sysfs_ops = &governor_sysfs_ops,
	.release = &xrgov_tunables_free,
};

/********************** cpufreq governor interface *********************/

struct cpufreq_governor xres_gov;

static struct xrgov_policy *xrgov_policy_alloc(struct cpufreq_policy *policy)
{
	struct xrgov_policy *xg_policy;

	xg_policy = kzalloc(sizeof(*xg_policy), GFP_KERNEL);
	if (!xg_policy)
		return NULL;

	xg_policy->policy = policy;
	raw_spin_lock_init(&xg_policy->update_lock);
	raw_spin_lock_init(&xg_policy->timer_lock);
	return xg_policy;
}

static void xrgov_policy_free(struct xrgov_policy *xg_policy)
{
	kfree(xg_policy);
}

static int xrgov_kthread_create(void)
{
	struct cpumask bind_cpus;
	struct task_struct *thread;
	struct sched_param param = { .sched_priority = MAX_RT_PRIO / 2 };
	int cluster, ret;
	unsigned int cpu;

	kthread_init_worker(&xres_worker);
	thread = kthread_create(kthread_worker_fn, &xres_worker, "xrgov");
	if (IS_ERR(thread)) {
		pr_err("failed to create sugov thread: %ld\n", PTR_ERR(thread));
		return PTR_ERR(thread);
	}

	ret = sched_setscheduler_nocheck(thread, SCHED_FIFO, &param);
	if (ret) {
		kthread_stop(thread);
		pr_warn("%s: failed to set SCHED_DEADLINE\n", __func__);
		return ret;
	}

	cpumask_clear(&bind_cpus);
	for_each_possible_cpu(cpu) {
		cluster = topology_cluster_id(cpu);
		if (cluster >= 0 && (unsigned int)cluster < NR_CPUS &&
		    cpu_possible((unsigned int)cluster))
			cpumask_set_cpu((unsigned int)cluster, &bind_cpus);
	}

	if (!cpumask_empty(&bind_cpus))
		kthread_bind_mask(thread, &bind_cpus);

	xres_worker_thread = thread;
	wake_up_process(thread);

	return 0;
}

static void xrgov_work_stop(struct xrgov_policy *xg_policy)
{
	kthread_flush_work(&xg_policy->work);
	mutex_destroy(&xg_policy->work_lock);
}

static struct xrgov_tunables *xrgov_tunables_alloc(struct xrgov_policy *xg_policy)
{
	struct xrgov_tunables *tunables;

	tunables = kzalloc(sizeof(*tunables), GFP_KERNEL);
	if (tunables)
		gov_attr_set_init(&tunables->attr_set, &xg_policy->tunables_hook);

	return tunables;
}

static void xresgov_tunables_save(struct cpufreq_policy *policy,
				  struct xrgov_tunables *tunables)
{
	unsigned int policy_cpu = READ_ONCE(policy->cpu);
	unsigned int cpu;
	struct xrgov_tunables *cached;
	unsigned int *new_ahd, *new_mst, *new_tl;
	unsigned int *old_ahd, *old_mst, *old_tl;
	int n_ahd, n_mst, n_tl;

	if (unlikely(policy_cpu >= NR_CPUS))
		return;

	new_ahd = xrgov_dup_tunable_array_locked(&tunables->above_hispeed_delay_lock,
						 &tunables->above_hispeed_delay,
						 &tunables->nabove_hispeed_delay,
						 default_above_hispeed_delay,
						 ARRAY_SIZE(default_above_hispeed_delay),
						 &n_ahd);
	new_mst = xrgov_dup_tunable_array_locked(&tunables->min_sample_time_lock,
						 &tunables->min_sample_time,
						 &tunables->nmin_sample_time,
						 default_min_sample_time,
						 ARRAY_SIZE(default_min_sample_time),
						 &n_mst);
	new_tl = xrgov_dup_tunable_array_locked(&tunables->target_loads_lock,
						&tunables->target_loads,
						&tunables->ntarget_loads,
						default_target_loads,
						ARRAY_SIZE(default_target_loads),
						&n_tl);

	mutex_lock(&cached_tunables_lock);
	cached = per_cpu(cached_tunables, policy_cpu);
	if (!cached) {
		cached = kzalloc(sizeof(*tunables), GFP_KERNEL);
		if (!cached) {
			mutex_unlock(&cached_tunables_lock);
			if (!IS_ERR(new_ahd))
				xrgov_free_tunable_array(new_ahd, default_above_hispeed_delay);
			if (!IS_ERR(new_mst))
				xrgov_free_tunable_array(new_mst, default_min_sample_time);
			if (!IS_ERR(new_tl))
				xrgov_free_tunable_array(new_tl, default_target_loads);
			return;
		}
		cached->above_hispeed_delay = default_above_hispeed_delay;
		cached->nabove_hispeed_delay = ARRAY_SIZE(default_above_hispeed_delay);
		cached->min_sample_time = default_min_sample_time;
		cached->nmin_sample_time = ARRAY_SIZE(default_min_sample_time);
		cached->target_loads = default_target_loads;
		cached->ntarget_loads = ARRAY_SIZE(default_target_loads);

		per_cpu(cached_tunables, policy_cpu) = cached;
		for_each_cpu(cpu, policy->related_cpus) {
			if (cpu < NR_CPUS)
				per_cpu(cached_tunables, cpu) = cached;
		}
	}

	old_ahd = NULL;
	old_mst = NULL;
	old_tl = NULL;

	cached->rate_limit_us = READ_ONCE(tunables->rate_limit_us);
	if (!IS_ERR(new_ahd)) {
		old_ahd = cached->above_hispeed_delay;
		cached->above_hispeed_delay = new_ahd;
		cached->nabove_hispeed_delay = n_ahd;
	}
	if (!IS_ERR(new_mst)) {
		old_mst = cached->min_sample_time;
		cached->min_sample_time = new_mst;
		cached->nmin_sample_time = n_mst;
	}
	cached->hispeed_freq = READ_ONCE(tunables->hispeed_freq);
	cached->hispeed_load = READ_ONCE(tunables->hispeed_load);
	cached->boostpulse_duration = READ_ONCE(tunables->boostpulse_duration);
	cached->boost_duration = READ_ONCE(tunables->boost_duration);
	cached->boostpulse_min_interval = READ_ONCE(tunables->boostpulse_min_interval);
	cached->overload_duration = READ_ONCE(tunables->overload_duration);
	if (!IS_ERR(new_tl)) {
		old_tl = cached->target_loads;
		cached->target_loads = new_tl;
		cached->ntarget_loads = n_tl;
	}
	cached->rtg_boost_freq = READ_ONCE(tunables->rtg_boost_freq);
	cached->irq_boost_freq = READ_ONCE(tunables->irq_boost_freq);
	cached->tt_boost_freq = READ_ONCE(tunables->tt_boost_freq);
	cached->ed_boost_freq = READ_ONCE(tunables->ed_boost_freq);
	cached->timer_slack = READ_ONCE(tunables->timer_slack);
	cached->iowait_boost_step = READ_ONCE(tunables->iowait_boost_step);
	cached->iowait_lower_limit = READ_ONCE(tunables->iowait_lower_limit);
	cached->iowait_upper_limit = READ_ONCE(tunables->iowait_upper_limit);
	cached->fl = READ_ONCE(tunables->fl);
	cached->pl = READ_ONCE(tunables->pl);
	cached->nl = READ_ONCE(tunables->nl);
	cached->pl_max_freq = READ_ONCE(tunables->pl_max_freq);
	cached->pl_step_limit = READ_ONCE(tunables->pl_step_limit);
	mutex_unlock(&cached_tunables_lock);

	xrgov_free_tunable_array(old_ahd, default_above_hispeed_delay);
	xrgov_free_tunable_array(old_mst, default_min_sample_time);
	xrgov_free_tunable_array(old_tl, default_target_loads);
}

static void xresgov_tunables_restore(struct cpufreq_policy *policy)
{
	struct xrgov_policy *xg_policy = policy->governor_data;
	struct xrgov_tunables *tunables = xg_policy->tunables;
	unsigned int policy_cpu = READ_ONCE(policy->cpu);
	struct xrgov_tunables *cached;

	if (unlikely(policy_cpu >= NR_CPUS))
		return;

	mutex_lock(&cached_tunables_lock);
	cached = per_cpu(cached_tunables, policy_cpu);
	if (!cached) {
		mutex_unlock(&cached_tunables_lock);
		return;
	}

	tunables->rate_limit_us = cached->rate_limit_us;
	tunables->above_hispeed_delay =
		xrgov_dup_tunable_array(cached->above_hispeed_delay,
					cached->nabove_hispeed_delay,
					default_above_hispeed_delay,
					ARRAY_SIZE(default_above_hispeed_delay),
					&tunables->nabove_hispeed_delay);
	tunables->min_sample_time =
		xrgov_dup_tunable_array(cached->min_sample_time,
					cached->nmin_sample_time,
					default_min_sample_time,
					ARRAY_SIZE(default_min_sample_time),
					&tunables->nmin_sample_time);
	tunables->hispeed_freq = cached->hispeed_freq;
	tunables->hispeed_load = cached->hispeed_load;
	tunables->boostpulse_duration = cached->boostpulse_duration;
	tunables->boost_duration = cached->boost_duration;
	tunables->boostpulse_min_interval = cached->boostpulse_min_interval;
	tunables->overload_duration = cached->overload_duration;
	tunables->target_loads =
		xrgov_dup_tunable_array(cached->target_loads,
					cached->ntarget_loads,
					default_target_loads,
					ARRAY_SIZE(default_target_loads),
					&tunables->ntarget_loads);
	tunables->rtg_boost_freq = cached->rtg_boost_freq;
	tunables->irq_boost_freq = cached->irq_boost_freq;
	tunables->tt_boost_freq = cached->tt_boost_freq;
	tunables->ed_boost_freq = cached->ed_boost_freq;
	tunables->timer_slack = cached->timer_slack;
	tunables->iowait_boost_step = cached->iowait_boost_step;
	tunables->iowait_lower_limit = cached->iowait_lower_limit;
	tunables->iowait_upper_limit = cached->iowait_upper_limit;
	tunables->fl = cached->fl;
	tunables->pl = cached->pl;
	tunables->nl = cached->nl;
	tunables->pl_max_freq = cached->pl_max_freq;
	tunables->pl_step_limit = cached->pl_step_limit;
	mutex_unlock(&cached_tunables_lock);
}

static int xrgov_init(struct cpufreq_policy *policy)
{
	struct xrgov_policy *xg_policy;
	struct xrgov_tunables *tunables;
	int ret;

	xr_cpufreq_remove_init_limit();

	/* OS4 parity: idempotent init returns 0 if governor_data already present */
	if (policy->governor_data)
		return 0;

	cpufreq_enable_fast_switch(policy);

	xg_policy = xrgov_policy_alloc(policy);
	if (!xg_policy) {
		ret = -ENOMEM;
		goto disable_fast_switch;
	}

	kthread_init_work(&xg_policy->work, xrgov_work);
	init_irq_work(&xg_policy->irq_work, xrgov_irq_work);
	mutex_init(&xg_policy->work_lock);

	tunables = xrgov_tunables_alloc(xg_policy);
	if (!tunables) {
		ret = -ENOMEM;
		goto stop_work;
	}

	tunables->rate_limit_us = cpufreq_policy_transition_delay_us(policy);
	tunables->above_hispeed_delay = default_above_hispeed_delay;
	tunables->nabove_hispeed_delay = ARRAY_SIZE(default_above_hispeed_delay);
	tunables->min_sample_time = default_min_sample_time;
	tunables->nmin_sample_time = ARRAY_SIZE(default_min_sample_time);
	tunables->hispeed_freq = DEFAULT_HISPEED_FREQ;
	tunables->hispeed_load = DEFAULT_HISPEED_LOAD;
	tunables->boostpulse_duration = DEFAULT_BOOSTPULSE_DURATION;
	tunables->boostpulse_min_interval = DEFAULT_MIN_BOOSTPULSE_INTERVAL;
	tunables->overload_duration = DEFAULT_OVERLOAD_DURATION;
	tunables->boost_duration = 0;
	tunables->target_loads = default_target_loads;
	tunables->ntarget_loads = ARRAY_SIZE(default_target_loads);
	tunables->timer_slack = DEFAULT_TIMER_SLACK;
	tunables->pl_max_freq = policy->cpuinfo.max_freq;
	tunables->pl_step_limit = 0;
	tunables->iowait_boost_step = IOWAIT_BOOST_INC_STEP;
	tunables->iowait_lower_limit = policy->cpuinfo.min_freq;
	tunables->iowait_upper_limit = policy->cpuinfo.max_freq;
	tunables->rtg_boost_freq = DEFAULT_HISPEED_FREQ;
	tunables->irq_boost_freq = DEFAULT_HISPEED_FREQ;
	tunables->tt_boost_freq = DEFAULT_HISPEED_FREQ;
	tunables->ed_boost_freq = policy->cpuinfo.max_freq;
	tunables->fl = false;
	tunables->pl = false;
	tunables->nl = true;

	spin_lock_init(&tunables->target_loads_lock);
	spin_lock_init(&tunables->above_hispeed_delay_lock);
	spin_lock_init(&tunables->min_sample_time_lock);

	policy->governor_data = xg_policy;
	xg_policy->tunables = tunables;
	xresgov_tunables_restore(policy);

	ret = kobject_init_and_add(&tunables->attr_set.kobj, &xrgov_tunables_ktype,
				   get_governor_parent_kobj(policy), "%s",
				   xres_gov.name);
	if (ret)
		goto fail;

	return 0;

fail:
	gov_attr_set_put(&tunables->attr_set, &xg_policy->tunables_hook);
	policy->governor_data = NULL;

stop_work:
	xrgov_work_stop(xg_policy);
	xrgov_policy_free(xg_policy);

disable_fast_switch:
	cpufreq_disable_fast_switch(policy);

	pr_err("initialization failed (error %d)\n", ret);
	return ret;
}

static void xrgov_exit(struct cpufreq_policy *policy)
{
	struct xrgov_policy *xg_policy;
	struct xrgov_tunables *tunables;

	if (cpumask_empty(policy->cpus))
		return;

	xg_policy = policy->governor_data;
	if (!xg_policy)
		return;

	tunables = xg_policy->tunables;
	xresgov_tunables_save(policy, tunables);

	gov_attr_set_put(&tunables->attr_set, &xg_policy->tunables_hook);
	policy->governor_data = NULL;
	xrgov_work_stop(xg_policy);
	xrgov_policy_free(xg_policy);
	cpufreq_disable_fast_switch(policy);
}

static void xrgov_slack_timer_cb(struct timer_list *unused)
{
	unsigned int cpu = raw_smp_processor_id();
	struct cpufreq_policy *policy;
	unsigned long flags;

	(void)unused;
	policy = cpufreq_cpu_get(cpu);
	if (!policy)
		return;

	if (READ_ONCE(policy->cur) > READ_ONCE(policy->min) &&
	    likely(cpu < NR_CPUS)) {
		struct rq *rq = cpu_rq(cpu);

		raw_spin_lock_irqsave(&rq->__lock, flags);
		xresgov_run_callback(cpu, WALT_CPUFREQ_SLACK_TIMER);
		raw_spin_unlock_irqrestore(&rq->__lock, flags);
	}

	cpufreq_cpu_put(policy);
}

static int xrgov_start(struct cpufreq_policy *policy)
{
	struct xrgov_policy *xg_policy = policy->governor_data;
	struct xrgov_tunables *tunables;
	unsigned long lock_flags;
	unsigned int cur_freq, cpu;

	if (!xg_policy || !xg_policy->tunables)
		return -EINVAL;

	tunables = xg_policy->tunables;
	cur_freq = READ_ONCE(policy->cur);

	/*
	 * Serialize against concurrent sysfs stores (which hold attr_set.update_lock,
	 * not policy->rwsem) and boostpulse_store (which takes update_lock).
	 * Lock order: policy->rwsem -> attr_set.update_lock -> update_lock.
	 */
	mutex_lock(&tunables->attr_set.update_lock);
	raw_spin_lock_irqsave(&xg_policy->update_lock, lock_flags);
	xg_policy->update_time = 0;
	WRITE_ONCE(xg_policy->freq_update_delay_ns,
		   (u64)READ_ONCE(tunables->rate_limit_us) * NSEC_PER_USEC);
	xg_policy->last_freq_update_time = 0;
	WRITE_ONCE(xg_policy->overload_duration_ns,
		   (u64)READ_ONCE(tunables->overload_duration) * NSEC_PER_MSEC);
	xg_policy->hispeed_validate_time_ns = 0;
	xg_policy->floor_validate_time_ns = 0;
	xg_policy->boostpulse_endtime_ns = 0;
	xg_policy->ed_boost_endtime_ns = 0;
	xg_policy->tt_boost_endtime_ns = 0;
	xg_policy->overload_boost_endtime_ns = 0;
	xg_policy->hispeed_boost_endtime_ns = 0;
	xg_policy->rtg_boost_time = 0;
	xg_policy->next_freq = cur_freq;
	xg_policy->cached_raw_freq = cur_freq;
	xg_policy->driving_cpu = READ_ONCE(policy->cpu);
	xg_policy->work_in_progress = false;
	WRITE_ONCE(xg_policy->limits_changed, false);
	xg_policy->need_freq_update = false;
	xg_policy->rtg_freq_lock = false;
	xg_policy->rtg_freq_switch = false;
	xg_policy->trigger_flags = 0;
	xg_policy->boost_flags = 0;
	xg_policy->boost_hold_ns = 0;
	xg_policy->last_boost_freq = 0;
	raw_spin_unlock_irqrestore(&xg_policy->update_lock, lock_flags);
	mutex_unlock(&tunables->attr_set.update_lock);

	for_each_cpu(cpu, policy->cpus) {
		struct xrgov_cpu *xg_cpu;

		if (unlikely(cpu >= NR_CPUS))
			continue;

		xg_cpu = &per_cpu(xrgov_cpu, cpu);
		memset(xg_cpu, 0, sizeof(*xg_cpu));
		xg_cpu->xg_policy = xg_policy;
		xg_cpu->cpu = cpu;
		xg_cpu->last_idle_sum_time =
			get_cpu_idle_time(cpu, &xg_cpu->last_idle_update_time, 0);
	}

	timer_setup(&xg_policy->pol_slack_timer, xrgov_slack_timer_cb, 0);

	for_each_cpu(cpu, policy->cpus) {
		struct xrgov_cpu *xg_cpu;

		if (unlikely(cpu >= NR_CPUS))
			continue;

		xg_cpu = &per_cpu(xrgov_cpu, cpu);
		xresgov_add_callback(cpu, &xg_cpu->cb, xrgov_update_freq);
	}

	smp_store_release(&xg_policy->governor_enabled, 1);

	return 0;
}

static void xrgov_stop(struct cpufreq_policy *policy)
{
	struct xrgov_policy *xg_policy = policy->governor_data;
	unsigned long lock_flags;
	unsigned int cpu;

	if (!xg_policy)
		return;

	raw_spin_lock_irqsave(&xg_policy->timer_lock, lock_flags);
	WRITE_ONCE(xg_policy->governor_enabled, 0);
	raw_spin_unlock_irqrestore(&xg_policy->timer_lock, lock_flags);

	for_each_cpu(cpu, policy->cpus) {
		if (unlikely(cpu >= NR_CPUS))
			continue;
		xresgov_remove_callback(cpu);
	}

	synchronize_rcu();

	timer_delete_sync(&xg_policy->pol_slack_timer);
	irq_work_sync(&xg_policy->irq_work);
	kthread_cancel_work_sync(&xg_policy->work);
}

static void xrgov_limits(struct cpufreq_policy *policy)
{
	struct xrgov_policy *xg_policy = policy->governor_data;

	if (!xg_policy)
		return;

	if (!policy->fast_switch_enabled) {
		mutex_lock(&xg_policy->work_lock);
		cpufreq_policy_apply_limits(policy);
		mutex_unlock(&xg_policy->work_lock);
		WRITE_ONCE(xg_policy->limits_changed, true);
	} else {
		unsigned long flags;

		raw_spin_lock_irqsave(&xg_policy->update_lock, flags);
		cpufreq_driver_fast_switch(policy, READ_ONCE(policy->cur));
		WRITE_ONCE(xg_policy->limits_changed, true);
		raw_spin_unlock_irqrestore(&xg_policy->update_lock, flags);
	}
}

struct cpufreq_governor xres_gov = {
	.name			= "xres",
	.owner			= THIS_MODULE,
	.flags			= CPUFREQ_GOV_DYNAMIC_SWITCHING,
	.init			= xrgov_init,
	.exit			= xrgov_exit,
	.start			= xrgov_start,
	.stop			= xrgov_stop,
	.limits			= xrgov_limits,
};

static int __init xres_init(void)
{
	int ret;

	ret = xrgov_kthread_create();
	if (ret) {
		pr_err("worker thread create failed, %d\n", ret);
		return ret;
	}

	ret = cpufreq_register_governor(&xres_gov);
	if (ret) {
		if (xres_worker_thread) {
			kthread_stop(xres_worker_thread);
			xres_worker_thread = NULL;
		}
		pr_err("gov register failed, %d\n", ret);
		return ret;
	}

	return 0;
}
module_init(xres_init);

MODULE_AUTHOR("Xring Cpu&Sched");
MODULE_DESCRIPTION("cpufreq XRing Energy Scaling governor");
MODULE_LICENSE("GPL");
MODULE_SOFTDEP("pre: sched-walt");
