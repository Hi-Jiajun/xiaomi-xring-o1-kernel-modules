// SPDX-License-Identifier: GPL-2.0-only
/*
 * XRing O1 Clean-Room TEO CPU Idle Governor with sched-walt Arrival Truncation
 *
 * Replaces OS4 closed-source mape predictor and eliminates mape_hrtimer
 * wakeup interrupts completely. Delegates bin accounting and selection logic
 * to include/xring_k3_logic.h so L1 4-mode host tests and KUnit execute the
 * exact same algorithm.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": teo: " fmt

#include <linux/cpuidle.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/percpu.h>
#include <linux/tick.h>

#include "custom.h"
#include "xring_k3_logic.h"

/* Exported by sched-walt.ko (OS4.0.5.0 CRC 0x1a498f81) */
extern ktime_t walt_get_next_arrival_cpu(int cpu, ktime_t now);

static bool register_gov = true;
module_param(register_gov, bool, 0444);
MODULE_PARM_DESC(register_gov,
		 "Register xr_teo cpuidle governor (default: 1; pins module since Linux lacks cpuidle_unregister_governor)");

static bool walt_trunc_enable = true;
module_param(walt_trunc_enable, bool, 0644);
MODULE_PARM_DESC(walt_trunc_enable,
		 "Enable sched-walt next-arrival sleep-length truncation (default: 1)");

static DEFINE_PER_CPU(struct xring_teo_cpu, g_xr_teo_cpu);

static enum reason map_reason(enum xring_idle_reason r)
{
	switch (r) {
	case XRING_IDLE_PREDICT:
		return PREDICT;
	case XRING_IDLE_LATENCY:
		return LATENCY;
	case XRING_IDLE_HALTED:
		return HALTED;
	case XRING_IDLE_LIMITED:
		return LIMITED;
	case XRING_IDLE_IPI:
		return IPI;
	case XRING_IDLE_ORIGIN:
	default:
		return ORIGIN;
	}
}

static int xr_teo_select(struct cpuidle_driver *drv,
			 struct cpuidle_device *dev,
			 bool *stop_tick)
{
	struct xring_teo_cpu *cpu_data = this_cpu_ptr(&g_xr_teo_cpu);
	struct custom_config *cfg = per_cpu_ptr(&custom_idle_config, dev->cpu);
	struct custom_device *cdev = per_cpu_ptr(&custom_idle_device, dev->cpu);
	struct xring_teo_state_desc states[XRING_TEO_MAX_STATES];
	u32 count = min_t(u32, (u32)drv->state_count, XRING_TEO_MAX_STATES);
	ktime_t delta_tick = 0;
	s64 sleep_ns;
	s64 now_ns = 0;
	s64 next_arr_ns = 0;
	s64 lat_req_ns;
	u32 lat_req_us;
	int allowed;
	bool halted = false;
	bool ipi_pending;
	enum xring_idle_reason reason = XRING_IDLE_ORIGIN;
	u32 i;
	int idx;

	if (count == 0U) {
		if (stop_tick)
			*stop_tick = false;
		return 0;
	}

	for (i = 0U; i < count; i++) {
		u32 res_us = cfg->state[i].residency_us;
		u32 lat_us = cfg->state[i].latency_us;

		if (res_us == 0U && drv->states[i].target_residency_ns > 0)
			res_us = (u32)div_u64((u64)drv->states[i].target_residency_ns, NSEC_PER_USEC);
		if (lat_us == 0U && drv->states[i].exit_latency_ns > 0)
			lat_us = (u32)div_u64((u64)drv->states[i].exit_latency_ns, NSEC_PER_USEC);

		states[i].target_residency_us = res_us;
		states[i].exit_latency_us = lat_us;
		states[i].disabled = (dev->states_usage[i].disable != 0ULL);
	}

	if (dev->last_state_idx >= 0) {
		u64 meas_us = div_u64(dev->last_residency_ns, NSEC_PER_USEC);

		if (!custom_forced_state())
			xring_teo_update(cpu_data, states, count, meas_us, TICK_USEC);
		custom_collect_stat(drv, dev, dev->last_state_idx,
				    (int)min_t(u64, meas_us, (u64)INT_MAX));
	}

	sleep_ns = ktime_to_ns(tick_nohz_get_sleep_length(&delta_tick));
	if (walt_trunc_enable) {
		ktime_t now = ktime_get();
		ktime_t arr = walt_get_next_arrival_cpu((int)dev->cpu, now);

		now_ns = ktime_to_ns(now);
		next_arr_ns = ktime_to_ns(arr);
	}

	lat_req_ns = cpuidle_governor_latency_req(dev->cpu);
	if (lat_req_ns <= 0)
		lat_req_us = 0U;
	else
		lat_req_us = (u32)min_t(u64, div_u64((u64)lat_req_ns, NSEC_PER_USEC), U32_MAX);

	allowed = custom_get_allowed_depth(drv, dev);
	if (allowed < 0)
		allowed = 0;

#if IS_ENABLED(CONFIG_XRING_SCHED_WALT)
	halted = cpu_halted(dev->cpu);
#endif
	ipi_pending = (atomic_read(&cdev->ipi_pending) != 0);

	idx = xring_teo_select(cpu_data, states, count, sleep_ns,
			       now_ns, next_arr_ns, lat_req_us,
			       (u32)allowed, TICK_USEC,
			       ipi_pending, halted, stop_tick, &reason);
	custom_set_reason(map_reason(reason));
	return idx;
}

static void xr_teo_reflect(struct cpuidle_device *dev, int index)
{
	dev->last_state_idx = index;
}

static int xr_teo_enable(struct cpuidle_driver *drv,
			 struct cpuidle_device *dev)
{
	struct xring_teo_cpu *cpu_data = per_cpu_ptr(&g_xr_teo_cpu, dev->cpu);

	xring_teo_cpu_reset(cpu_data);
	return custom_create_state_attr(drv, dev, NULL, NULL);
}

static void xr_teo_disable(struct cpuidle_driver *drv,
			   struct cpuidle_device *dev)
{
	custom_remove_state_attr(drv, dev, NULL, NULL);
}

static struct cpuidle_governor xr_teo_governor = {
	.name = "xr_teo",
	.rating = 50,
	.enable = xr_teo_enable,
	.disable = xr_teo_disable,
	.select = xr_teo_select,
	.reflect = xr_teo_reflect,
};

int xr_teo_governor_init(void)
{
	int ret;

	if (!register_gov) {
		pr_info("xr_teo governor registration skipped (register_gov=0)\n");
		return 0;
	}

	ret = cpuidle_register_governor(&xr_teo_governor);
	if (ret) {
		pr_err("failed to register xr_teo governor: %d\n", ret);
		return ret;
	}

	/*
	 * Mainline Linux 6.18 does not export cpuidle_unregister_governor().
	 * Hold a self-reference once linked into cpuidle_governors so rmmod
	 * cannot cause a use-after-free.
	 */
	__module_get(THIS_MODULE);
	pr_info("registered xr_teo governor (rating=%u, zero mape_hrtimer)\n",
		xr_teo_governor.rating);
	return 0;
}
