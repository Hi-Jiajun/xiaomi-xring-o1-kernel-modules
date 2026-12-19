// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2022-2025, X-Ring technologies Inc., All rights reserved.
 */

#include <linux/atomic.h>
#include <linux/module.h>
#include <linux/processor.h>
#include <linux/time.h>
#include <linux/types.h>
#include <linux/interrupt.h>
#include <linux/workqueue.h>
#include <soc/xring/sensorhub/shub_boot_prepare.h>
#include <soc/xring/xr_timestamp.h>
#include <soc/xring/sensorhub/ipc/shub_ipc_drv.h>
#include <dt-bindings/xring/platform-specific/ipc_cmds_sh_ap.h>
#include <dt-bindings/xring/platform-specific/ipc_tags_sh_ap.h>
#include <dt-bindings/xring/platform-specific/ipc_resource.h>

#define TIMESYNC_DELAY_TIME  360000

enum {
	SHUB_TIMESYNC_UNINIT = 0,
	SHUB_TIMESYNC_INITING = 1,
	SHUB_TIMESYNC_READY = 2,
};

struct delayed_work	sh_timesync_delay_wq;
static atomic_t g_timesync_state = ATOMIC_INIT(SHUB_TIMESYNC_UNINIT);
static atomic_t g_timesync_active = ATOMIC_INIT(0);

static void sh_timesync_from_kernel(void)
{
	struct sh_bsp_dts *bsp_dts;
	struct sh_dts_kernel_time_sync_info *timesync_info;
	s64 ap_syscount, utc_time;
	ktime_t shub_timestamp;
	unsigned long flags;

	local_irq_save(flags);
	shub_timestamp = xr_timestamp_gettime();
	ap_syscount = ktime_get_boottime();
	utc_time = ktime_get_real();
	local_irq_restore(flags);

	bsp_dts = shub_get_bsp_dts();
	if (!bsp_dts)
		return;

	timesync_info = &bsp_dts->time_sync_info;

	WRITE_ONCE(timesync_info->kernel_syscount_ns,
		   (ap_syscount >= 0) ? (uint64_t)ap_syscount : 0);

	WRITE_ONCE(timesync_info->shub_timestamp_ns, (uint64_t)shub_timestamp);

	WRITE_ONCE(timesync_info->utc_time_ns,
		   (utc_time >= 0) ? (uint64_t)utc_time : 0);
}

static void shub_timesync_ipc_complete(int result, void *arg)
{
	(void)result;
	(void)arg;
}

static void shub_timesync_schedule(struct work_struct *work)
{
	(void)work;

	if (!atomic_read_acquire(&g_timesync_active))
		return;

	pr_info("shub timesync scheduled task re-schedule");
	sh_timesync_from_kernel();
	sh_ipc_send_msg_async(IPC_VC_AO_NS_SH_AP_DEFAULT, TAG_SH_TIME_SYNC, CMD_SH_TIME_UPDATE, NULL, 0,
				shub_timesync_ipc_complete, NULL);
	if (atomic_read_acquire(&g_timesync_active))
		queue_delayed_work(system_percpu_wq, &sh_timesync_delay_wq, msecs_to_jiffies(TIMESYNC_DELAY_TIME));
}

void shub_timesync_init(void);
void shub_timesync_start(void);
void sh_timesync_cancel(void);

void shub_timesync_init(void)
{
	if (atomic_cmpxchg_acquire(&g_timesync_state, SHUB_TIMESYNC_UNINIT,
				   SHUB_TIMESYNC_INITING) == SHUB_TIMESYNC_UNINIT) {
		INIT_DELAYED_WORK(&sh_timesync_delay_wq, shub_timesync_schedule);
		atomic_set_release(&g_timesync_state, SHUB_TIMESYNC_READY);
	} else {
		while (atomic_read_acquire(&g_timesync_state) == SHUB_TIMESYNC_INITING)
			cpu_relax();
	}
	pr_info("shub timesync scheduled task init done");
}
EXPORT_SYMBOL(shub_timesync_init);

void shub_timesync_start(void)
{
	if (atomic_read_acquire(&g_timesync_state) != SHUB_TIMESYNC_READY)
		shub_timesync_init();

	pr_info("shub timesync scheduled task start");
	atomic_set_release(&g_timesync_active, 1);
	sh_timesync_from_kernel();
	if (atomic_read_acquire(&g_timesync_active)) {
		queue_delayed_work(system_percpu_wq, &sh_timesync_delay_wq, msecs_to_jiffies(TIMESYNC_DELAY_TIME));
		smp_mb();
		if (!atomic_read_acquire(&g_timesync_active))
			cancel_delayed_work_sync(&sh_timesync_delay_wq);
	}
}
EXPORT_SYMBOL(shub_timesync_start);

void sh_timesync_cancel(void)
{
	pr_info("shub timesync scheduled task cancel");
	atomic_set_release(&g_timesync_active, 0);
	smp_mb();
	while (atomic_read_acquire(&g_timesync_state) == SHUB_TIMESYNC_INITING)
		cpu_relax();
	if (atomic_read_acquire(&g_timesync_state) == SHUB_TIMESYNC_READY)
		cancel_delayed_work_sync(&sh_timesync_delay_wq);
}
EXPORT_SYMBOL(sh_timesync_cancel);
