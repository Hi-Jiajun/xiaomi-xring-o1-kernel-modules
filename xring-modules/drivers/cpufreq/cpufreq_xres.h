/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (c) 2024-2024 XRing Technologies Co., Ltd.
 */

#ifndef _CPUFREQ_XRES_H
#define _CPUFREQ_XRES_H

#include <linux/cpumask.h>
#include <linux/irq_work.h>
#include <linux/kthread.h>
#include <linux/list.h>
#include <linux/math.h>
#include <linux/mutex.h>
#include <linux/overflow.h>
#include <linux/sched/clock.h>
#include <linux/sched/cpufreq.h>
#include <linux/spinlock.h>
#include <linux/timer.h>
#include <linux/types.h>
#include <uapi/linux/sched/types.h>

/*
 * Minimal OS4.0.5.0 ABI declarations decoupled from ../cpu_sched/walt/walt.h.
 * Struct tag names and layouts are locked to match sched-walt.ko KCFI and
 * memory contracts (xrgov_update_freq KCFI 0x3913fedb, walt_cpu_load 0x38 B).
 */
struct walt_cpu_load {
	unsigned long	cap;
	unsigned long	nl;
	unsigned long	pl;
	u64		fl;
	u64		fu;
	u64		ws;
	bool		rtgb_active;
	bool		ed_active;
};

struct xresgov_callback {
	void (*func)(struct xresgov_callback *cb, u64 time, unsigned int flags);
};

/* WALT cpufreq trigger flags */
#define WALT_CPUFREQ_ROLLOVER		0x1U
#define WALT_CPUFREQ_CONTINUE		0x2U
#define WALT_CPUFREQ_IC_MIGRATION_ADD	0x4U
#define WALT_CPUFREQ_PL			0x8U
#define WALT_CPUFREQ_EARLY_DET		0x10U
#define WALT_CPUFREQ_BOOST_UPDATE	0x20U
#define WALT_CPUFREQ_IC_MIGRATION_SUB	0x40U
#define WALT_CPUFREQ_SHARED_RAIL	0x80U
#define WALT_RTG_BOOST			0x100U
#define WALT_IRQ_BOOST			0x200U
#define WALT_IO_WAIT_BOOST		0x400U
#define WALT_TOP_TASK_BOOST		0x800U
#define OVERLOAD_BOOST			0x1000U
#define WALT_IRQ_UNBOOST		0x2000U
#define WALT_CPUFREQ_POLLING		0x4000U
#define WALT_CPUFREQ_PENDING		0x8000U
#define WALT_CPUFREQ_BOOST_CLEAR	0x10000U
#define WALT_CPUFREQ_SLACK_TIMER	0x20000U
#define HISPEED_BOOST			0x100000U

#define XRES_BOOST_FLAGS_MASK		(WALT_CPUFREQ_EARLY_DET | \
					 WALT_CPUFREQ_BOOST_UPDATE | \
					 WALT_IRQ_BOOST | \
					 WALT_TOP_TASK_BOOST | \
					 OVERLOAD_BOOST | \
					 HISPEED_BOOST)

#define XRES_SHARE_EVAL_FLAGS		(WALT_CPUFREQ_ROLLOVER | \
					 WALT_CPUFREQ_IC_MIGRATION_ADD | \
					 WALT_CPUFREQ_IC_MIGRATION_SUB | \
					 WALT_RTG_BOOST | \
					 WALT_IRQ_UNBOOST | \
					 WALT_CPUFREQ_BOOST_CLEAR)

/* WALT cpufreq reason flags */
#define CPUFREQ_REASON_LOAD		0U
#define CPUFREQ_REASON_BTR		0x1U
#define CPUFREQ_REASON_PL		0x2U
#define CPUFREQ_REASON_EARLY_DET	0x4U
#define CPUFREQ_REASON_RTG_BOOST	0x8U
#define CPUFREQ_REASON_HISPEED		0x10U
#define CPUFREQ_REASON_NWD		0x20U
#define CPUFREQ_REASON_FREQ_AGR		0x40U
#define CPUFREQ_REASON_KSOFTIRQD	0x80U
#define CPUFREQ_REASON_TT_LOAD		0x100U
#define CPUFREQ_REASON_SUH		0x200U
#define CPUFREQ_REASON_ADAPTIVE_LOW	0x400U
#define CPUFREQ_REASON_ADAPTIVE_HIGH	0x800U
#define CPUFREQ_REASON_IO_WAIT_BOOST	0x1000U
#define CPUFREQ_REASON_BOOST		0x2000U
#define CPUFREQ_REASON_FL		0x4000U
#define CPUFREQ_REASON_CURR		0x8000U
#define CPUFREQ_REASON_UCLAMP_MIN	0x10000U

/* Cross-module imports: sched-walt.ko (7) + xr_cpufreq.ko (1) */
extern unsigned long cpu_util_freq_walt(int cpu,
					struct walt_cpu_load *walt_load,
					unsigned int *reason);
extern u64 walt_sched_clock(void);
extern unsigned int get_walt_window_size(void);
extern bool xr_is_rtg_freq_locked(const struct cpumask *query_cpus);
extern void xresgov_run_callback(unsigned int cpu, unsigned int flags);
extern void xresgov_add_callback(int cpu, struct xresgov_callback *cb,
				 void (*func)(struct xresgov_callback *cb,
					      u64 time, unsigned int flags));
extern void xresgov_remove_callback(int cpu);
extern void xr_cpufreq_remove_init_limit(void);

struct xrgov_tunables {
	struct gov_attr_set	attr_set;
	unsigned int		rate_limit_us;

	spinlock_t		above_hispeed_delay_lock;
	unsigned int		*above_hispeed_delay;
	int			nabove_hispeed_delay;

	spinlock_t		min_sample_time_lock;
	unsigned int		*min_sample_time;
	int			nmin_sample_time;

	unsigned int		hispeed_freq;
	unsigned int		hispeed_load;

	/* Duration of a boost pulse in usecs */
	unsigned int		boostpulse_duration;
	unsigned int		boostpulse_min_interval;

	unsigned int		overload_duration;
	unsigned int		boost_duration;

	spinlock_t		target_loads_lock;
	unsigned int		*target_loads;
	int			ntarget_loads;

	unsigned int		timer_slack;

	unsigned int		adaptive_low_freq;
	unsigned int		adaptive_high_freq;

	bool			io_is_busy;

	unsigned int		pl_max_freq;
	unsigned int		pl_step_limit;

	unsigned int		iowait_boost_step;
	unsigned int		iowait_upper_limit;
	unsigned int		iowait_lower_limit;

	unsigned int		rtg_boost_freq;
	unsigned int		irq_boost_freq;
	unsigned int		ed_boost_freq;
	unsigned int		tt_boost_freq;

	bool			fl;
	bool			pl;
	bool			nl;
};

struct xrgov_policy {
	struct cpufreq_policy	*policy;
	struct xrgov_tunables	*tunables;
	struct list_head	tunables_hook;

	raw_spinlock_t		update_lock;
	int			governor_enabled;

	/* timestamps (ns, walt_sched_clock domain) */
	u64			update_time;
	u64			freq_update_delay_ns;
	u64			last_freq_update_time;
	u64			overload_duration_ns;
	u64			hispeed_validate_time_ns;
	u64			floor_validate_time_ns;
	u64			boostpulse_endtime_ns;
	u64			ed_boost_endtime_ns;
	u64			tt_boost_endtime_ns;
	u64			overload_boost_endtime_ns;
	u64			hispeed_boost_endtime_ns;
	u64			rtg_boost_time;

	/* protect slack timer */
	raw_spinlock_t		timer_lock;
	/* policy slack timer */
	struct timer_list	pol_slack_timer;

	unsigned int		next_freq;
	unsigned int		cached_raw_freq;
	unsigned int		driving_cpu;

	/* Slow-switch worker context */
	struct irq_work		irq_work;
	struct kthread_work	work;
	struct mutex		work_lock;

	bool			work_in_progress;
	bool			limits_changed;
	bool			need_freq_update;
	bool			rtg_freq_lock;
	bool			rtg_freq_switch;

	unsigned int		trigger_flags;
	unsigned int		boost_flags;
	u64			boost_hold_ns;
	unsigned int		last_boost_freq;
};

struct xrgov_cpu {
	struct xrgov_policy	*xg_policy;
	struct xresgov_callback	cb;
	struct walt_cpu_load	walt_load;
	unsigned int		cpu;
	bool			iowait_boost_pending;
	unsigned int		iowait_boost_freq;
	u64			last_iowait;

	unsigned int		flags;
	u64			last_idle_sum_time;
	u64			last_idle_update_time;
	unsigned long		util;
	unsigned long		cache_raw_util;
	unsigned long		max;
	unsigned int		reason;
};

/* Default values for xrgov_tunables (aligned with OS4.0.5.0) */
#define DEFAULT_OVERLOAD_DURATION	250U
#define MAX_OVERLOAD_DURATION		1000U
#define MAX_RATE_LIMIT_US		(USEC_PER_SEC - 1U)

/* Target load. Lower values result in higher CPU speeds. */
#define DEFAULT_TARGET_LOAD		90U
#define DEFAULT_RATE_LIMIT_US		(8U * USEC_PER_MSEC)

#define DEFAULT_HISPEED_LOAD		80U
#define DEFAULT_HISPEED_FREQ		1800000U /* 1800MHz */

#define DEFAULT_BOOSTPULSE_DURATION	(120U * USEC_PER_MSEC)
#define DEFAULT_MIN_BOOSTPULSE_INTERVAL	(500U * USEC_PER_MSEC)
#define DEFAULT_TIMER_SLACK		(4U * USEC_PER_MSEC)

#define IOWAIT_BOOST_INC_STEP		200000U /* 200MHz */
#define IOWAIT_BOOST_STEP_MAX		500000U /* 500MHz */
#define IOWAIT_BOOST_CLEAR_NS		8000000LL /* 8ms */

#define BOOST_HOLD_WINDOW_MARGIN_NS	500000ULL /* 0.5ms */
#define RTG_LOCK_LAG_TIME_NS		16000000ULL /* 16ms */
#define NL_UTIL_RATIO_NUM		75U
#define NL_UTIL_RATIO_DEN		100U
#define MAX_TOKENIZED_ENTRIES		1023

#endif /* _CPUFREQ_XRES_H */
