// SPDX-License-Identifier: GPL-2.0-only
/*
 * XRing O1 System PM & 5-Coprocessor Sleep/Wakeup DFX Driver (xring_sys_pm.ko)
 *
 * Derived from MiCode violin-v-oss x_sys_pm.c (Copyright (c) 2023 XRing
 * Technologies Co., Ltd.) and completed clean-room for Linux 6.18.32-4k:
 *   - 0xE0009000 (0x1000): SCTRL tickmark register
 *   - 0x43651800 (0x2800): 10-segment PM DFX SRAM/SHM layout (0x000..0xDC4)
 *   - 0xE0008000 (0x1000): PL031-style LMS RTC alarm register block
 *   - Real debugfs active_wakeup_sources (aws_show) via wakeup_sources_read_lock
 *   - Exact OS4.0.5.0 exported symbol ABI
 */

#define pr_fmt(fmt) "[SPM]:" fmt

#include <linux/cpu_pm.h>
#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/pm_wakeup.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/suspend.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <dt-bindings/xring/common/pm/include/sys_pm_comm.h>
#include <dt-bindings/xring/platform-specific/pm/include/sys_pm_comm_plat.h>
#include <soc/xring/pm_comm.h>
#include <soc/xring/power/x_sys_pm.h>
#include <soc/xring/xr_timestamp.h>

#include "xring_k3_logic.h"

#define SYS_PM_SHM_FMT_BUF_SZ 16384U

static bool g_is_in_suspend_resume;
static u32 g_wksrc_stat;
static u64 g_threshold_us = 100000ULL;
static u64 g_print_non_wakeup;
static u64 g_print_non_no_suspend;

static void __iomem *g_sctrl_base;
static void __iomem *g_sr_dfx_base;
static void __iomem *g_rtc_base;

static struct kobject *g_sleep_stats_kobject;
static struct dentry *g_debugfs_root;
static struct wakeup_source *g_sys_pm_ws;
static bool g_dfx_initialized;
static bool g_cpu_pm_registered;

static DEFINE_SPINLOCK(g_rtc_lock);
static DEFINE_SPINLOCK(g_ws_lock);
static DEFINE_MUTEX(g_dfx_mutex);

static void sys_pm_dfx_record_crit_ts(u32 idx)
{
	u64 cnt;

	if (IS_ERR_OR_NULL(g_sr_dfx_base) || idx >= XRING_SYS_PM_CRIT_TS_CNT)
		return;
	cnt = xr_timestamp_getcount();
	writeq(cnt, g_sr_dfx_base +
	       offsetof(struct xring_sys_pm_shm_layout, crit_ts) +
	       idx * sizeof(u64));
}

void sys_pm_sctrl_tickmark(enum sys_pm_sctrl_tick tick)
{
	if (!IS_ERR_OR_NULL(g_sctrl_base))
		writel(SCTRL_TICK(tick), g_sctrl_base + SCTRL_TICKMARK_REG);
}

bool is_system_in_suspend_resume(void)
{
	return g_is_in_suspend_resume;
}
EXPORT_SYMBOL(is_system_in_suspend_resume);

void sys_pm_wksrc_set(u64 val)
{
	unsigned long flags;

	spin_lock_irqsave(&g_ws_lock, flags);
	if (!g_sys_pm_ws) {
		spin_unlock_irqrestore(&g_ws_lock, flags);
		pr_err("%s:%d wakeup source not initialized\n", __func__, __LINE__);
		return;
	}
	if (val == 0ULL) {
		__pm_relax(g_sys_pm_ws);
	} else if (val == 1ULL) {
		__pm_stay_awake(g_sys_pm_ws);
	} else {
		spin_unlock_irqrestore(&g_ws_lock, flags);
		pr_err("%s:%d Invalid value %llu, only 0(relax), 1(stay_awake) allowed\n",
		       __func__, __LINE__, (unsigned long long)val);
		return;
	}
	spin_unlock_irqrestore(&g_ws_lock, flags);
}
EXPORT_SYMBOL(sys_pm_wksrc_set);

static int x_sys_pm_alarm_set(u32 delay_sec)
{
	unsigned long flags;
	u32 cur_rtc, cur_ctrl, next_mr, next_ctrl;
	int ret;

	spin_lock_irqsave(&g_rtc_lock, flags);
	if (IS_ERR_OR_NULL(g_rtc_base)) {
		spin_unlock_irqrestore(&g_rtc_lock, flags);
		return -ENOMEM;
	}
	cur_rtc = readl(g_rtc_base + XRING_SYS_PM_RTC_DR_OFF);
	cur_ctrl = readl(g_rtc_base + XRING_SYS_PM_RTC_CR_OFF);
	ret = xring_sys_pm_rtc_calc_alarm(cur_rtc, delay_sec, cur_ctrl,
					  &next_mr, &next_ctrl);
	if (ret == 0) {
		writel(next_mr, g_rtc_base + XRING_SYS_PM_RTC_MR_OFF);
		writel(next_ctrl, g_rtc_base + XRING_SYS_PM_RTC_CR_OFF);
	}
	spin_unlock_irqrestore(&g_rtc_lock, flags);
	return ret;
}

static void x_sys_pm_clear_alarm(void)
{
	unsigned long flags;

	spin_lock_irqsave(&g_rtc_lock, flags);
	if (!IS_ERR_OR_NULL(g_rtc_base))
		(void)readl(g_rtc_base + XRING_SYS_PM_RTC_ICR_OFF);
	spin_unlock_irqrestore(&g_rtc_lock, flags);
}

static ssize_t sys_pm_subsys_show(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  char *buf, u32 id)
{
	struct xring_pm_subsys_lp subsys;
	const char *label = xring_sys_pm_subsys_name(id);
	u64 now_ns, dur;

	if (!label)
		return -EINVAL;
	if (IS_ERR_OR_NULL(g_sr_dfx_base))
		return -ENODEV;

	memcpy_fromio(&subsys,
		      g_sr_dfx_base + offsetof(struct xring_sys_pm_shm_layout, subsys_lp) +
		      id * sizeof(subsys),
		      sizeof(subsys));
	now_ns = (u64)ktime_to_ns(xr_timestamp_gettime());
	dur = xring_sys_pm_subsys_effective_dur(&subsys, now_ns);

	return sysfs_emit(buf,
			  "%s:\nCount = %llu\nLast Entered At = %llu\nLast Exited At = %llu\nAccumulated Duration = %llu\n",
			  label,
			  (unsigned long long)subsys.count,
			  (unsigned long long)subsys.last_entry,
			  (unsigned long long)subsys.last_exit,
			  (unsigned long long)dur);
}

#define CREATE_READONLY_SYSFS_FILE(name, id) \
static ssize_t sys_pm_##name##_show(struct kobject *kobj, \
				    struct kobj_attribute *attr, char *buf) \
{ \
	return sys_pm_subsys_show(kobj, attr, buf, (id)); \
} \
static struct kobj_attribute name##_attr = __ATTR(name, 0444, sys_pm_##name##_show, NULL)

CREATE_READONLY_SYSFS_FILE(xctrl_cpu, 0U);
CREATE_READONLY_SYSFS_FILE(shub, 1U);
CREATE_READONLY_SYSFS_FILE(adsp, 2U);
CREATE_READONLY_SYSFS_FILE(lpcore, 3U);
CREATE_READONLY_SYSFS_FILE(xrse, 4U);

static struct attribute *xring_sleep_stats_attrs[] = {
	&xctrl_cpu_attr.attr,
	&shub_attr.attr,
	&adsp_attr.attr,
	&lpcore_attr.attr,
	&xrse_attr.attr,
	NULL,
};

static const struct attribute_group xring_sleep_stats_group = {
	.attrs = xring_sleep_stats_attrs,
};

/*
 * Real active_wakeup_sources implementation (OS4.0.5.0 stock stub returns 0).
 * Enumerates active wakeup sources safely under wakeup_sources_read_lock().
 */
static int aws_show(struct seq_file *s, void *unused)
{
	struct wakeup_source *ws;
	int srcu_idx;
	u32 active_nr = 0U;

	seq_puts(s, "name\t\tactive_count\tevent_count\twakeup_count\tactive_since_ms\ttotal_time_ms\tmax_time_ms\n");
	srcu_idx = wakeup_sources_read_lock();
	for_each_wakeup_source(ws) {
		unsigned long flags;
		unsigned long active_count = 0, event_count = 0, wakeup_count = 0;
		ktime_t active_since = 0, total_time = 0, max_time = 0;
		bool is_active;

		spin_lock_irqsave(&ws->lock, flags);
		is_active = ws->active;
		if (is_active) {
			ktime_t now = ktime_get();

			active_count = ws->active_count;
			event_count = ws->event_count;
			wakeup_count = ws->wakeup_count;
			active_since = ktime_after(now, ws->last_time) ?
				       ktime_sub(now, ws->last_time) : 0;
			total_time = ktime_add(ws->total_time, active_since);
			max_time = ktime_after(active_since, ws->max_time) ?
				   active_since : ws->max_time;
		}
		spin_unlock_irqrestore(&ws->lock, flags);

		if (is_active) {
			active_nr++;
			seq_printf(s, "%-16s\t%lu\t\t%lu\t\t%lu\t\t%lld\t\t%lld\t\t%lld\n",
				   ws->name ? ws->name : "(null)",
				   active_count, event_count, wakeup_count,
				   (long long)ktime_to_ms(active_since),
				   (long long)ktime_to_ms(total_time),
				   (long long)ktime_to_ms(max_time));
		}
	}
	wakeup_sources_read_unlock(srcu_idx);
	seq_printf(s, "# active_wakeup_sources: %u\n", active_nr);
	return 0;
}

static int aws_open(struct inode *inode, struct file *file)
{
	return single_open(file, aws_show, inode->i_private);
}

static const struct file_operations aws_fops = {
	.owner = THIS_MODULE,
	.open = aws_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int sys_pm_dump_shmem(struct seq_file *s)
{
	u8 *snap;
	char *text;
	size_t written = 0U;
	u64 now_ns;
	gfp_t gfp = s ? GFP_KERNEL : GFP_NOWAIT;
	int ret;

	if (IS_ERR_OR_NULL(g_sr_dfx_base))
		return -ENODEV;

	snap = kmalloc(sizeof(struct xring_sys_pm_shm_layout), gfp);
	if (!snap)
		return -ENOMEM;
	text = kmalloc(SYS_PM_SHM_FMT_BUF_SZ, gfp);
	if (!text) {
		kfree(snap);
		return -ENOMEM;
	}

	memcpy_fromio(snap, g_sr_dfx_base, sizeof(struct xring_sys_pm_shm_layout));
	now_ns = (u64)ktime_to_ns(xr_timestamp_gettime());
	ret = xring_sys_pm_format_shm(snap, sizeof(struct xring_sys_pm_shm_layout),
				      now_ns, xr_timestamp_count2ns,
				      text, SYS_PM_SHM_FMT_BUF_SZ, &written);
	if (ret == 0) {
		if (s) {
			seq_write(s, text, written);
		} else {
			char *line = text;
			char *nl;

			while (line && *line) {
				nl = strchr(line, '\n');
				if (nl)
					*nl = '\0';
				pr_info("%s\n", line);
				line = nl ? (nl + 1) : NULL;
			}
		}
	} else if (s) {
		seq_printf(s, "sys_pm shm parse error: %d\n", ret);
	} else {
		pr_err("sys_pm shm parse error: %d\n", ret);
	}

	kfree(text);
	kfree(snap);
	return ret;
}

static int shmem_show(struct seq_file *s, void *unused)
{
	if (IS_ERR_OR_NULL(g_sr_dfx_base))
		return -ENODEV;
	sys_state_votemng_lpctrl_shmem(PM_SR);
	return sys_pm_dump_shmem(s);
}

static int shmem_open(struct inode *inode, struct file *file)
{
	return single_open(file, shmem_show, inode->i_private);
}

static const struct file_operations shmem_fops = {
	.owner = THIS_MODULE,
	.open = shmem_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int pm_wakeup_info_show(struct seq_file *s, void *unused)
{
	u8 *snap;
	struct xring_pm_shm_summary sum;
	u64 now_ns;
	int ret;

	if (IS_ERR_OR_NULL(g_sr_dfx_base)) {
		if (s)
			seq_puts(s, "sys_pm shmem unmapped\n");
		return 0;
	}
	snap = kmalloc(sizeof(struct xring_sys_pm_shm_layout), s ? GFP_KERNEL : GFP_NOWAIT);
	if (!snap)
		return -ENOMEM;

	memcpy_fromio(snap, g_sr_dfx_base, sizeof(struct xring_sys_pm_shm_layout));
	now_ns = (u64)ktime_to_ns(xr_timestamp_gettime());
	ret = xring_sys_pm_parse_shm(snap, sizeof(struct xring_sys_pm_shm_layout), now_ns, &sum);
	kfree(snap);

	if (ret != 0) {
		if (s)
			seq_printf(s, "wakeup_info parse error: %d\n", ret);
		else
			pr_err("wakeup_info parse error: %d\n", ret);
		return ret;
	}

	if (s) {
		seq_printf(s, "pending_vote_states=%u total_enter_cnt=%u sw_wksrc=%u ipc_wk=%u gpio_wk=%u\n",
			   sum.pending_vote_states, sum.total_enter_cnt,
			   sum.total_sw_wksrc, sum.total_ipc_wakeups,
			   sum.total_gpio_wakeups);
		if (sum.has_last_ipc)
			seq_printf(s, "[ipc%u] wakeup %s\n", sum.last_ipc_id,
				   xring_sys_pm_wksrc_subsys_name(sum.last_ipc_subsys));
		if (sum.has_last_gpio)
			seq_printf(s, "[gpio%u] wakeup %s\n", sum.last_gpio_id,
				   xring_sys_pm_wksrc_subsys_name(sum.last_gpio_subsys));
	} else {
		pr_info("pending_votes=%u enter_cnt=%u sw_wk=%u ipc_wk=%u gpio_wk=%u\n",
			sum.pending_vote_states, sum.total_enter_cnt,
			sum.total_sw_wksrc, sum.total_ipc_wakeups,
			sum.total_gpio_wakeups);
	}
	return 0;
}

static int pm_wakeup_info_open(struct inode *inode, struct file *file)
{
	return single_open(file, pm_wakeup_info_show, inode->i_private);
}

static const struct file_operations pm_wakeup_info_fops = {
	.owner = THIS_MODULE,
	.open = pm_wakeup_info_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int wksrc_get(void *data, u64 *val)
{
	unsigned long flags;

	spin_lock_irqsave(&g_ws_lock, flags);
	*val = g_sys_pm_ws ? (u64)g_sys_pm_ws->active : 0ULL;
	spin_unlock_irqrestore(&g_ws_lock, flags);
	return 0;
}

static int wksrc_set(void *data, u64 val)
{
	if (val > 1ULL)
		return -EINVAL;
	sys_pm_wksrc_set(val);
	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(wksrc_fops, wksrc_get, wksrc_set, "%llu\n");

static int alarm_set_attr(void *data, u64 val)
{
	if (val == 0ULL || val > U32_MAX)
		return -EINVAL;
	return x_sys_pm_alarm_set((u32)val);
}

static int alarm_get_attr(void *data, u64 *val)
{
	unsigned long flags;

	spin_lock_irqsave(&g_rtc_lock, flags);
	if (IS_ERR_OR_NULL(g_rtc_base)) {
		spin_unlock_irqrestore(&g_rtc_lock, flags);
		return -ENODEV;
	}
	*val = readl(g_rtc_base + XRING_SYS_PM_RTC_MR_OFF);
	spin_unlock_irqrestore(&g_rtc_lock, flags);
	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(rtc_alarm_fops, alarm_get_attr, alarm_set_attr, "%llu\n");

static int non_wakeup_get(void *data, u64 *val)
{
	*val = g_print_non_wakeup;
	return 0;
}

static int non_wakeup_set(void *data, u64 val)
{
	g_print_non_wakeup = val ? 1ULL : 0ULL;
	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(print_non_wakeup_fops, non_wakeup_get, non_wakeup_set, "%llu\n");

static int no_suspend_get(void *data, u64 *val)
{
	*val = g_print_non_no_suspend;
	return 0;
}

static int no_suspend_set(void *data, u64 val)
{
	g_print_non_no_suspend = val ? 1ULL : 0ULL;
	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(print_non_no_suspend_fops, no_suspend_get, no_suspend_set, "%llu\n");

static int threshold_get(void *data, u64 *val)
{
	*val = g_threshold_us;
	return 0;
}

static int threshold_set(void *data, u64 val)
{
	if (val == 0ULL) {
		pr_err("Invalid threshold: cannot be zero\n");
		return -EINVAL;
	}
	g_threshold_us = val;
	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(threshold_fops, threshold_get, threshold_set, "%llu\n");

void x_sys_pm_dfx_init(void)
{
	struct wakeup_source *ws;
	void __iomem *rtc_base;
	unsigned long flags;

	mutex_lock(&g_dfx_mutex);
	if (g_dfx_initialized) {
		mutex_unlock(&g_dfx_mutex);
		return;
	}

	ws = wakeup_source_register(NULL, "x_sys_pm_wksrc");
	if (!ws)
		pr_err("%s:%d x_sys_pm_wksrc create err!\n", __func__, __LINE__);
	spin_lock_irqsave(&g_ws_lock, flags);
	g_sys_pm_ws = ws;
	spin_unlock_irqrestore(&g_ws_lock, flags);

	rtc_base = ioremap(XRING_SYS_PM_LMS_RTC_PHYS, XRING_SYS_PM_RTC_SIZE);
	if (IS_ERR_OR_NULL(rtc_base)) {
		pr_err("%s:%d g_rtc_base ioremap failed\n", __func__, __LINE__);
		rtc_base = NULL;
	}
	spin_lock_irqsave(&g_rtc_lock, flags);
	g_rtc_base = rtc_base;
	spin_unlock_irqrestore(&g_rtc_lock, flags);

	g_debugfs_root = debugfs_create_dir("x_sys_pm", NULL);
	if (IS_ERR(g_debugfs_root)) {
		pr_err("x_sys_pm debug dir create failed %ld\n", PTR_ERR(g_debugfs_root));
		g_debugfs_root = NULL;
	} else if (g_debugfs_root) {
		debugfs_create_file("active_wakeup_sources", 0444, g_debugfs_root, NULL, &aws_fops);
		debugfs_create_file("wakeup_info", 0444, g_debugfs_root, NULL, &pm_wakeup_info_fops);
		debugfs_create_file("wksrc", 0644, g_debugfs_root, NULL, &wksrc_fops);
		debugfs_create_file("shmem", 0444, g_debugfs_root, NULL, &shmem_fops);
		debugfs_create_file("alarm", 0644, g_debugfs_root, NULL, &rtc_alarm_fops);
		debugfs_create_file("print_non_wakeup_irqs", 0644, g_debugfs_root, NULL,
				    &print_non_wakeup_fops);
		debugfs_create_file("print_non_no_suspend_flag_irqs", 0644, g_debugfs_root, NULL,
				    &print_non_no_suspend_fops);
		debugfs_create_file("threshold_us", 0644, g_debugfs_root, NULL, &threshold_fops);
	}

	g_dfx_initialized = true;
	mutex_unlock(&g_dfx_mutex);
}
EXPORT_SYMBOL(x_sys_pm_dfx_init);

void x_sys_pm_dfx_deinit(void)
{
	struct wakeup_source *old_ws;
	void __iomem *old_rtc;
	unsigned long flags;

	mutex_lock(&g_dfx_mutex);
	if (!g_dfx_initialized) {
		mutex_unlock(&g_dfx_mutex);
		return;
	}

	debugfs_remove_recursive(g_debugfs_root);
	g_debugfs_root = NULL;

	spin_lock_irqsave(&g_rtc_lock, flags);
	old_rtc = g_rtc_base;
	g_rtc_base = NULL;
	spin_unlock_irqrestore(&g_rtc_lock, flags);
	if (!IS_ERR_OR_NULL(old_rtc))
		iounmap(old_rtc);

	spin_lock_irqsave(&g_ws_lock, flags);
	old_ws = g_sys_pm_ws;
	g_sys_pm_ws = NULL;
	spin_unlock_irqrestore(&g_ws_lock, flags);
	if (old_ws)
		wakeup_source_unregister(old_ws);

	g_dfx_initialized = false;
	mutex_unlock(&g_dfx_mutex);
}
EXPORT_SYMBOL(x_sys_pm_dfx_deinit);

void x_sys_pm_dfx_print(void)
{
	if (!IS_ERR_OR_NULL(g_sr_dfx_base))
		sys_state_votemng_lpctrl_shmem(PM_SR);
	(void)pm_wakeup_info_show(NULL, NULL);
	(void)sys_pm_dump_shmem(NULL);
	x_sys_pm_clear_alarm();
}
EXPORT_SYMBOL(x_sys_pm_dfx_print);

static int cpu_pm_notifier_cb(struct notifier_block *nb,
			      unsigned long action, void *data)
{
	if (action == CPU_CLUSTER_PM_ENTER && system_state == SYSTEM_SUSPEND) {
		sys_pm_dfx_record_crit_ts(5U);
		pr_info("%s: CPU_CLUSTER_PM_ENTER\n", __func__);
		return NOTIFY_OK;
	}
	return NOTIFY_DONE;
}

static struct notifier_block g_cpu_pm_notifier_nb = {
	.notifier_call = cpu_pm_notifier_cb,
	.priority = PRIO_NOTIFIER_SYS_PM,
};

static int pm_notifier_cb(struct notifier_block *nb,
			  unsigned long mode, void *unused)
{
	int ret;

	switch (mode) {
	case PM_SUSPEND_PREPARE:
		g_is_in_suspend_resume = true;
		sys_pm_dfx_record_crit_ts(0U);
		sys_pm_sctrl_tickmark(SYS_TICK_ACPU_SUSPEND_FINISH);
		if (!g_cpu_pm_registered) {
			ret = cpu_pm_register_notifier(&g_cpu_pm_notifier_nb);
			if (ret == 0)
				g_cpu_pm_registered = true;
			else
				pr_err("%s:%d Failed to register cpu_pm notifier: %d\n",
				       __func__, __LINE__, ret);
		}
		break;
	case PM_POST_SUSPEND:
		sys_pm_sctrl_tickmark(SYS_TICK_ACPU_RESUME_BEGIN);
		sys_pm_dfx_record_crit_ts(10U);
		if (g_cpu_pm_registered) {
			cpu_pm_unregister_notifier(&g_cpu_pm_notifier_nb);
			g_cpu_pm_registered = false;
		}
		x_sys_pm_dfx_print();
		g_is_in_suspend_resume = false;
		break;
	default:
		break;
	}
	return NOTIFY_DONE;
}

static struct notifier_block g_pm_notifier_nb = {
	.notifier_call = pm_notifier_cb,
};

static int x_sys_pm_ioremap(void)
{
	g_sctrl_base = ioremap(XRING_SYS_PM_SCTRL_PHYS, XRING_SYS_PM_SCTRL_SIZE);
	if (IS_ERR_OR_NULL(g_sctrl_base)) {
		g_sctrl_base = NULL;
		return -ENOMEM;
	}

	g_sr_dfx_base = ioremap(XRING_SYS_PM_SHM_PHYS, XRING_SYS_PM_SHM_SIZE);
	if (IS_ERR_OR_NULL(g_sr_dfx_base)) {
		iounmap(g_sctrl_base);
		g_sctrl_base = NULL;
		g_sr_dfx_base = NULL;
		return -ENOMEM;
	}
	return 0;
}

static void x_sys_pm_iounmap(void)
{
	if (!IS_ERR_OR_NULL(g_sr_dfx_base)) {
		iounmap(g_sr_dfx_base);
		g_sr_dfx_base = NULL;
	}
	if (!IS_ERR_OR_NULL(g_sctrl_base)) {
		iounmap(g_sctrl_base);
		g_sctrl_base = NULL;
	}
}

static int x_sys_pm_prepare(struct device *dev)
{
	sys_pm_sctrl_tickmark(SYS_TICK_ACPU_SUSPEND_BEGIN);
	sys_pm_dfx_record_crit_ts(1U);
	return 0;
}

static int x_sys_pm_suspend(struct device *dev)
{
	sys_pm_sctrl_tickmark(SYS_TICK_ACPU_SUSPEND);
	sys_pm_dfx_record_crit_ts(2U);
	return 0;
}

static int x_sys_pm_suspend_late(struct device *dev)
{
	sys_pm_sctrl_tickmark(SYS_TICK_ACPU_SUSPEND_LATE);
	sys_pm_dfx_record_crit_ts(3U);
	return 0;
}

static int x_sys_pm_suspend_noirq(struct device *dev)
{
	sys_pm_sctrl_tickmark(SYS_TICK_ACPU_SUSPEND_NOIRQ);
	sys_pm_dfx_record_crit_ts(4U);
	return 0;
}

static int x_sys_pm_resume_noirq(struct device *dev)
{
	sys_pm_sctrl_tickmark(SYS_TICK_ACPU_RESUME_NOIRQ);
	sys_pm_dfx_record_crit_ts(6U);
	return 0;
}

static int x_sys_pm_resume_early(struct device *dev)
{
	sys_pm_sctrl_tickmark(SYS_TICK_ACPU_RESUME_EARLY);
	sys_pm_dfx_record_crit_ts(7U);
	return 0;
}

static int x_sys_pm_resume(struct device *dev)
{
	sys_pm_sctrl_tickmark(SYS_TICK_ACPU_RESUME);
	sys_pm_dfx_record_crit_ts(8U);
	return 0;
}

static void x_sys_pm_complete(struct device *dev)
{
	sys_pm_sctrl_tickmark(SYS_TICK_ACPU_RESUME_FINISH);
	sys_pm_dfx_record_crit_ts(9U);
}

static const struct dev_pm_ops x_sys_pm_ops = {
	.prepare = x_sys_pm_prepare,
	.complete = x_sys_pm_complete,
	.suspend = x_sys_pm_suspend,
	.suspend_late = x_sys_pm_suspend_late,
	.resume = x_sys_pm_resume,
	.resume_early = x_sys_pm_resume_early,
	.suspend_noirq = x_sys_pm_suspend_noirq,
	.resume_noirq = x_sys_pm_resume_noirq,
};

static int x_sys_pm_probe(struct platform_device *pdev)
{
	int ret;

	ret = of_property_read_u32(pdev->dev.of_node, "xring,wksrc", &g_wksrc_stat);
	if (ret)
		return ret;

	ret = x_sys_pm_ioremap();
	if (ret) {
		pr_err("ioremap failed:%d\n", ret);
		return ret;
	}

	x_sys_pm_dfx_init();

	g_sleep_stats_kobject = kobject_create_and_add("xring_stats", &pdev->dev.kobj);
	if (IS_ERR_OR_NULL(g_sleep_stats_kobject)) {
		g_sleep_stats_kobject = NULL;
		ret = -ENOMEM;
		goto err_dfx;
	}

	ret = sysfs_create_group(g_sleep_stats_kobject, &xring_sleep_stats_group);
	if (ret)
		goto err_kobj;

	ret = register_pm_notifier(&g_pm_notifier_nb);
	if (ret)
		goto err_sysfs;

	dev_info(&pdev->dev, "x_sys_pm probed (wksrc=%u, shm=0x%llx)\n",
		 g_wksrc_stat, (unsigned long long)XRING_SYS_PM_SHM_PHYS);
	return 0;

err_sysfs:
	sysfs_remove_group(g_sleep_stats_kobject, &xring_sleep_stats_group);
err_kobj:
	kobject_put(g_sleep_stats_kobject);
	g_sleep_stats_kobject = NULL;
err_dfx:
	x_sys_pm_dfx_deinit();
	x_sys_pm_iounmap();
	return ret;
}

static void x_sys_pm_remove(struct platform_device *pdev)
{
	unregister_pm_notifier(&g_pm_notifier_nb);
	if (g_cpu_pm_registered) {
		cpu_pm_unregister_notifier(&g_cpu_pm_notifier_nb);
		g_cpu_pm_registered = false;
	}
	/* Drain sysfs and debugfs readers BEFORE unmapping SRAM/MMIO bases. */
	if (g_sleep_stats_kobject) {
		sysfs_remove_group(g_sleep_stats_kobject, &xring_sleep_stats_group);
		kobject_put(g_sleep_stats_kobject);
		g_sleep_stats_kobject = NULL;
	}
	x_sys_pm_dfx_deinit();
	x_sys_pm_iounmap();
}

static const struct of_device_id x_sys_pm_match_table[] = {
	{ .compatible = "xring,x_sys_pm" },
	{},
};
MODULE_DEVICE_TABLE(of, x_sys_pm_match_table);

static struct platform_driver x_sys_pm_driver = {
	.driver = {
		.name = "x_sys_pm",
		.of_match_table = x_sys_pm_match_table,
		.pm = &x_sys_pm_ops,
	},
	.probe = x_sys_pm_probe,
	.remove = x_sys_pm_remove,
};

static int __init x_sys_pm_init(void)
{
	int ret;

	ret = platform_driver_register(&x_sys_pm_driver);
	if (ret) {
		pr_err("platdrv register failed, %d\n", ret);
		return ret;
	}
	pr_info("init success\n");
	return 0;
}

static void __exit x_sys_pm_exit(void)
{
	platform_driver_unregister(&x_sys_pm_driver);
}

module_init(x_sys_pm_init);
module_exit(x_sys_pm_exit);

MODULE_DESCRIPTION("XRing O1 system PM and 5-coprocessor DFX driver");
MODULE_LICENSE("GPL");
MODULE_SOFTDEP("pre: xr_doze");
