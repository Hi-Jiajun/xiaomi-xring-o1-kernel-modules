// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (c) 2023-2024 XRing Technologies Co., Ltd.
 */

#include <linux/atomic.h>
#include <linux/bitmap.h>
#include <linux/cpu.h>
#include <linux/gpio.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/ktime.h>
#include <linux/limits.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/percpu.h>
#include <linux/platform_device.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/topology.h>
#include <trace/events/irq.h>

#define CREATE_TRACE_POINTS
#include "touch_boost_trace.h"

/*
 * Minimal ABI-exact external interfaces (avoids pulling private ../walt/walt.h
 * and kernel/sched/sched.h). Parameter types match xr_cpuidle.ko
 * (cpuidle_set_allowed_depth, KCFI 0x73f03ab9) and sched-walt.ko
 * (xresgov_run_callback, KCFI 0xfea22452) verbatim.
 */
#define IDLE_CLIENT_BOOST	0
#define WALT_IRQ_BOOST		0x200U
#define WALT_IRQ_UNBOOST	0x2000U

extern void cpuidle_set_allowed_depth(unsigned int cpu, unsigned int depth, int client);
extern void xresgov_run_callback(unsigned int cpu, unsigned int flags);

/*
 * Only the leading __lock field (offset 0) of struct rq is accessed,
 * matching kernel/sched/sched.h and OS4.0.5.0 touch_boost.ko verbatim.
 */
struct rq {
	raw_spinlock_t __lock;
};

DECLARE_PER_CPU_SHARED_ALIGNED(struct rq, runqueues);

#define touch_boost_cpu_rq(cpu)	(&per_cpu(runqueues, (cpu)))

#define GIC_V3_NAME		"GICv3"
#define MODE_RW			0640
#define IRQ_ARG_NUM		4  /* irq_type, spi or irq, lim_ns, cpumask */

/* SPI is hwirq, IRQ is virq */
#define MIN_SPI			32U
#define MAX_SPI			2047U
#define MIN_IRQ			0U
#define MAX_IRQ			1023U

#define MAX_CLUSTERS		4U
#define IRQ_INTERVAL_MAX_NS	16670000ULL  /* 0xfe5d30: 16.67 ms (60 Hz frame) */

#define BOOST_CPUIDLE_DEPTH	0U
#define UNBOOST_CPUIDLE_DEPTH	3U

enum irq_type_t {
	IRQ_TYPE_SPI = 0,
	IRQ_TYPE_IRQ = 1,
	IRQ_TYPE_NUM = 2,
};

struct irq_config_t {
	int tag[IRQ_TYPE_NUM];
	u32 lim_ns;
	u32 freq_boost_cpumask;
};
_Static_assert(sizeof(struct irq_config_t) == 16, "irq_config_t ABI must be 16 bytes");

struct idle_boost_handle_t {
	struct device *dev;
	int cpu;
	struct hrtimer stop_timer;
	raw_spinlock_t lock;
	bool boosted;
	bool inited;
	int trigger_irq;
};

struct cluster_freq_boost_t {
	struct hrtimer stop_timer;
	raw_spinlock_t lock;
	raw_spinlock_t csd_lock;
	struct device *dev;
	bool boosted;
	bool inited;
	u16 pending_gen;
	int cluster_id;
	int boosted_cpu;
	u32 pending_lim_ns;
	call_single_data_t csd;
};

static struct irq_chip *g_gic_chip;
static DEFINE_PER_CPU(struct idle_boost_handle_t, g_boost_handle);
static DEFINE_PER_CPU(struct cluster_freq_boost_t *, g_freq_boost_handle);
static struct cluster_freq_boost_t g_cluster_freq[MAX_CLUSTERS];

static DECLARE_BITMAP(g_spi_bitmap, MAX_SPI + 1);
static DECLARE_BITMAP(g_irq_bitmap, MAX_IRQ + 1);
static bool g_disable_spi_match = true;
static u32 g_irq_num_max;  /* decided by dts */
static struct irq_config_t *g_irq_config;
static atomic64_t g_last_irq_time = ATOMIC64_INIT(0);
static bool g_stopping;
static bool g_probed;

static DEFINE_MUTEX(config_mutex);
static DEFINE_RAW_SPINLOCK(g_config_lock);

static bool slot_matches(const struct irq_config_t *slot, enum irq_type_t irq_type, int tag_val)
{
	if (slot->lim_ns == 0)
		return false;
	if (irq_type == IRQ_TYPE_IRQ && slot->tag[IRQ_TYPE_SPI] != 0)
		return false;
	return slot->tag[irq_type] == tag_val;
}

static struct irq_config_t *find_slot_locked(enum irq_type_t irq_type, int tag_val)
{
	u32 i;

	if (!g_irq_config)
		return NULL;

	for (i = 0; i < g_irq_num_max; ++i) {
		if (slot_matches(&g_irq_config[i], irq_type, tag_val))
			return &g_irq_config[i];
	}

	return NULL;
}

static int update_slot_locked(enum irq_type_t irq_type, const struct irq_config_t *new_slot)
{
	struct irq_config_t *empty_slot = NULL;
	u32 i;

	if (!g_irq_config)
		return -ENODEV;

	for (i = 0; i < g_irq_num_max; ++i) {
		/* record the first empty slot */
		if (!empty_slot && g_irq_config[i].lim_ns == 0)
			empty_slot = &g_irq_config[i];

		if (slot_matches(&g_irq_config[i], irq_type, new_slot->tag[irq_type])) {
			/* active slot found, update or clear it */
			g_irq_config[i] = new_slot->lim_ns ? *new_slot : (struct irq_config_t){0};
			return 0;
		}
	}

	if (new_slot->lim_ns) {
		if (!empty_slot)
			return -ENOMEM;
		/* insert to the empty slot */
		*empty_slot = *new_slot;
		return 0;
	}

	return -ENOENT;
}

static int update_config(struct device *dev, const u32 args[IRQ_ARG_NUM])
{
	u32 raw_type = args[0];
	enum irq_type_t irq_type;
	u32 spi_or_irq = args[1];
	u32 lim_ns = args[2];
	u32 freq_boost_cpumask = args[3];
	struct irq_config_t new_slot = {0};
	u32 min_spi_or_irq, max_spi_or_irq;
	unsigned long flags;
	u32 max_slots = 0;
	int ret;

	if (raw_type >= IRQ_TYPE_NUM) {
		dev_err(dev, "Invalid irq type!\n");
		return -EINVAL;
	}
	irq_type = (enum irq_type_t)raw_type;

	if (irq_type == IRQ_TYPE_SPI) {
		min_spi_or_irq = MIN_SPI;
		max_spi_or_irq = MAX_SPI;
	} else {
		min_spi_or_irq = MIN_IRQ;
		max_spi_or_irq = MAX_IRQ;
	}

	if (spi_or_irq < min_spi_or_irq || spi_or_irq > max_spi_or_irq) {
		dev_err(dev, "%s must be in [%d ... %d]\n",
			irq_type == IRQ_TYPE_SPI ? "SPI" : "IRQ",
			min_spi_or_irq, max_spi_or_irq);
		return -EINVAL;
	}

	new_slot.tag[irq_type] = (int)spi_or_irq;
	new_slot.lim_ns = lim_ns;
	new_slot.freq_boost_cpumask = freq_boost_cpumask;

	raw_spin_lock_irqsave(&g_config_lock, flags);
	max_slots = g_irq_num_max;
	if (lim_ns) {
		ret = update_slot_locked(irq_type, &new_slot);
		if (ret == 0) {
			smp_wmb();  /* ensure slot updated, then set bit */
			if (irq_type == IRQ_TYPE_SPI)
				set_bit(spi_or_irq, g_spi_bitmap);
			else
				set_bit(spi_or_irq, g_irq_bitmap);
			WRITE_ONCE(g_disable_spi_match,
				   bitmap_empty(g_spi_bitmap, MAX_SPI + 1));
		}
	} else {
		if (irq_type == IRQ_TYPE_SPI)
			clear_bit(spi_or_irq, g_spi_bitmap);
		else
			clear_bit(spi_or_irq, g_irq_bitmap);

		smp_wmb();  /* ensure bit cleared, then clear slot */
		ret = update_slot_locked(irq_type, &new_slot);
		WRITE_ONCE(g_disable_spi_match,
			   bitmap_empty(g_spi_bitmap, MAX_SPI + 1));
	}
	raw_spin_unlock_irqrestore(&g_config_lock, flags);

	if (ret == -ENOMEM)
		dev_err(dev, "Cannot config more than %u irqs!\n", max_slots);
	else if (ret == -ENOENT)
		dev_err(dev, "Failed to find a slot to clear!\n");

	return ret;
}

static ssize_t config_show(
	struct device __maybe_unused *dev,
	struct device_attribute __maybe_unused *attr, char *buf)
{
	char *buf_p = buf;
	u32 i;
	int irq_type;

	mutex_lock(&config_mutex);
	if (g_irq_config) {
		for (i = 0; i < g_irq_num_max; ++i) {
			if (g_irq_config[i].lim_ns == 0)
				continue;
			if ((size_t)(buf_p - buf) >= PAGE_SIZE - 1)
				break;

			irq_type = g_irq_config[i].tag[IRQ_TYPE_SPI] ?
				   IRQ_TYPE_SPI : IRQ_TYPE_IRQ;
			buf_p += scnprintf(
				buf_p, PAGE_SIZE - (size_t)(buf_p - buf),
				"%s %d lim_ns %u freq_boost_cpumask 0x%x\n",
				irq_type == IRQ_TYPE_SPI ? "SPI" : "IRQ",
				g_irq_config[i].tag[irq_type],
				g_irq_config[i].lim_ns,
				g_irq_config[i].freq_boost_cpumask);
		}
	}
	mutex_unlock(&config_mutex);

	if (buf_p == buf)
		buf[0] = '\0';

	return buf_p - buf;
}

static bool is_ascii_ws(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static ssize_t config_store(
	struct device *dev, struct device_attribute __maybe_unused *attr,
	const char *buf, size_t count)
{
	char *tmp_buf;
	char *p;
	char *token;
	u32 arg[IRQ_ARG_NUM] = {0};
	int i;
	int ret;

	if (count > PAGE_SIZE)
		return -EINVAL;

	tmp_buf = kstrndup(buf, count, GFP_KERNEL);
	if (!tmp_buf)
		return -ENOMEM;

	p = tmp_buf;

	for (i = 0; i < IRQ_ARG_NUM; ++i) {
		token = strsep(&p, " ");
		if (!token) {
			dev_err(dev, "Failed: no arg[%d]\n", i);
			goto end_free;
		}
		ret = kstrtou32(token, 0, &arg[i]);
		if (ret) {
			dev_err(dev, "Failed: arg[%d] is not u32\n", i);
			goto end_free;
		}
	}

	if (p) {
		while (is_ascii_ws(*p))
			++p;
		if (*p != '\0') {
			dev_err(dev, "Failed: unexpected trailing arguments\n");
			goto end_free;
		}
	}

	mutex_lock(&config_mutex);
	if (g_irq_config && !READ_ONCE(g_stopping))
		(void)update_config(dev, arg);
	mutex_unlock(&config_mutex);

end_free:
	kfree(tmp_buf);
	/* Preserve OS4.0.5.0 sysfs return contract for userspace scripts (e.g. profile=off). */
	return (ssize_t)count;
}
static DEVICE_ATTR(config, MODE_RW, config_show, config_store);

static struct attribute *g_touch_boost_attrs[] = {
	&dev_attr_config.attr,
	NULL,
};

static struct attribute_group g_touch_boost_attr_group = {
	.attrs = g_touch_boost_attrs,
};

static bool get_configured_global(int irq, struct irq_config_t *out)
{
	struct irq_config_t *slot;
	unsigned long flags;
	bool found = false;

	if (unlikely((unsigned int)irq > MAX_IRQ))
		return false;

	if (!test_bit(irq, g_irq_bitmap))
		return false;

	smp_rmb();
	raw_spin_lock_irqsave(&g_config_lock, flags);
	slot = find_slot_locked(IRQ_TYPE_IRQ, irq);
	if (slot) {
		*out = *slot;
		found = true;
	}
	raw_spin_unlock_irqrestore(&g_config_lock, flags);

	return found;
}

static bool get_configured_spi(int irq, struct irq_config_t *out)
{
	struct irq_data *data = irq_get_irq_data(irq);
	struct irq_chip *chip;
	struct irq_chip *gic;
	struct irq_config_t *slot;
	unsigned long flags;
	unsigned long hwirq;
	bool found = false;

	if (unlikely(!data))
		return false;

	chip = irq_data_get_irq_chip(data);
	gic = smp_load_acquire(&g_gic_chip);
	if (gic) {
		if (gic != chip)
			return false;
	} else {
		if (!chip || !chip->name)
			return false;
		if (strcmp(chip->name, GIC_V3_NAME) != 0)
			return false;
		smp_store_release(&g_gic_chip, chip);
	}

	hwirq = data->hwirq;
	if (unlikely(hwirq > MAX_SPI))
		return false;

	if (!test_bit(hwirq, g_spi_bitmap))
		return false;

	smp_rmb();
	raw_spin_lock_irqsave(&g_config_lock, flags);
	slot = find_slot_locked(IRQ_TYPE_SPI, (int)hwirq);
	if (slot) {
		*out = *slot;
		found = true;
	}
	raw_spin_unlock_irqrestore(&g_config_lock, flags);

	return found;
}

static bool irq_interval_within_limit(ktime_t now)
{
	s64 prev = atomic64_read(&g_last_irq_time);
	u64 delta;

	for (;;) {
		if (now < prev)
			return false;
		delta = (u64)now - (u64)prev;
		if (atomic64_try_cmpxchg(&g_last_irq_time, &prev, now))
			return delta <= IRQ_INTERVAL_MAX_NS;
	}
}

static void cpufreq_boost_set(int cpu, bool boost)
{
	struct rq *rq;
	unsigned long flags;

	if (unlikely((unsigned int)cpu >= NR_CPUS))
		return;

	rq = touch_boost_cpu_rq(cpu);
	raw_spin_lock_irqsave(&rq->__lock, flags);
	xresgov_run_callback((unsigned int)cpu,
			     boost ? WALT_IRQ_BOOST : WALT_IRQ_UNBOOST);
	raw_spin_unlock_irqrestore(&rq->__lock, flags);
}

static int find_cluster_fallback_cpu(const struct cluster_freq_boost_t *freq_handle,
				     int exclude_cpu, int hint_cpu)
{
	int fallback_online = -1;
	int c;

	if (hint_cpu != exclude_cpu && (unsigned int)hint_cpu < NR_CPUS &&
	    cpu_online(hint_cpu) &&
	    per_cpu(g_freq_boost_handle, hint_cpu) == freq_handle) {
		if (cpu_active((unsigned int)hint_cpu))
			return hint_cpu;
		fallback_online = hint_cpu;
	}

	for_each_online_cpu(c) {
		if ((unsigned int)c >= NR_CPUS)
			break;
		if (c == exclude_cpu || per_cpu(g_freq_boost_handle, c) != freq_handle)
			continue;
		if (cpu_active((unsigned int)c))
			return c;
		if (fallback_online < 0)
			fallback_online = c;
	}

	return fallback_online;
}

/*
 * Dual-compatible cluster unboost for both:
 * - Older OSS cpufreq_xres.c (per-CPU xg_cpu->flags): clear boosted_cpu.
 * - Live OS4.0.5.0 cpufreq_xres.ko (per-policy xg_policy+0x144, preserved
 *   across xrgov_start while xrgov_stop clears xresgov_cb_data[cpu] on
 *   cpufreq_offline): if boosted_cpu is no longer cpu_active() (either
 *   offline or inside CPUHP_AP_ACTIVE..CPUHP_OFFLINE), also notify an
 *   active/online sibling in the same cluster (never a foreign cluster).
 */
static void cpufreq_unboost_cluster(const struct cluster_freq_boost_t *freq_handle,
				    int boosted_cpu, int hint_cpu)
{
	bool boosted_active = false;

	if ((unsigned int)boosted_cpu < NR_CPUS && cpu_online(boosted_cpu)) {
		cpufreq_boost_set(boosted_cpu, false);
		boosted_active = cpu_active((unsigned int)boosted_cpu);
	}

	if (!boosted_active) {
		int fb = find_cluster_fallback_cpu(freq_handle, boosted_cpu, hint_cpu);

		if (fb >= 0)
			cpufreq_boost_set(fb, false);
	}
}

static void unboost_idle_cpu(struct hrtimer *timer)
{
	struct idle_boost_handle_t *handle =
		container_of(timer, struct idle_boost_handle_t, stop_timer);
	struct device *dev;
	unsigned long flags;
	bool was_boosted;
	int cpu;

	raw_spin_lock_irqsave(&handle->lock, flags);
	if (hrtimer_is_queued(timer)) {
		raw_spin_unlock_irqrestore(&handle->lock, flags);
		return;
	}
	cpu = handle->cpu;
	dev = handle->dev;
	was_boosted = handle->boosted;
	if (was_boosted) {
		handle->boosted = false;
		if ((unsigned int)cpu < NR_CPUS)
			cpuidle_set_allowed_depth((unsigned int)cpu,
						  UNBOOST_CPUIDLE_DEPTH,
						  IDLE_CLIENT_BOOST);
	}
	raw_spin_unlock_irqrestore(&handle->lock, flags);

	if (!was_boosted && dev)
		dev_err_ratelimited(dev, "cpu%d not idle_boosted but timer active\n", cpu);

	trace_idle_boost_end(cpu);
}

static enum hrtimer_restart idle_timer_callback(struct hrtimer *timer)
{
	unboost_idle_cpu(timer);
	return HRTIMER_NORESTART;
}

static void unboost_freq_cpu(struct hrtimer *timer)
{
	struct cluster_freq_boost_t *freq_handle =
		container_of(timer, struct cluster_freq_boost_t, stop_timer);
	struct device *dev;
	unsigned long flags;
	bool was_boosted;
	int cluster_id;

	raw_spin_lock_irqsave(&freq_handle->lock, flags);
	if (hrtimer_is_queued(timer)) {
		raw_spin_unlock_irqrestore(&freq_handle->lock, flags);
		return;
	}
	cluster_id = freq_handle->cluster_id;
	dev = freq_handle->dev;
	was_boosted = freq_handle->boosted;
	if (was_boosted) {
		int unboost_cpu = freq_handle->boosted_cpu;

		freq_handle->boosted = false;
		freq_handle->boosted_cpu = -1;
		cpufreq_unboost_cluster(freq_handle, unboost_cpu, smp_processor_id());
	}
	raw_spin_unlock_irqrestore(&freq_handle->lock, flags);

	if (!was_boosted && dev)
		dev_err_ratelimited(dev, "cluster%d not freq_boosted but timer active\n",
				    cluster_id);

	trace_freq_boost_end(cluster_id);
}

static enum hrtimer_restart freq_timer_callback(struct hrtimer *timer)
{
	unboost_freq_cpu(timer);
	return HRTIMER_NORESTART;
}

static void boost_idle_cpu(int cpu, int trigger_irq, const struct irq_config_t *cfg)
{
	struct idle_boost_handle_t *handle;
	unsigned long flags;
	ktime_t ktime;

	if (unlikely((unsigned int)cpu >= NR_CPUS))
		return;

	handle = &per_cpu(g_boost_handle, cpu);
	ktime = ktime_set(0, cfg->lim_ns);

	raw_spin_lock_irqsave(&handle->lock, flags);
	if (unlikely(!handle->inited || READ_ONCE(g_stopping))) {
		raw_spin_unlock_irqrestore(&handle->lock, flags);
		return;
	}
	handle->trigger_irq = trigger_irq;
	hrtimer_start(&handle->stop_timer, ktime, HRTIMER_MODE_REL_PINNED);
	if (!handle->boosted) {
		handle->boosted = true;
		cpuidle_set_allowed_depth((unsigned int)cpu,
					  BOOST_CPUIDLE_DEPTH,
					  IDLE_CLIENT_BOOST);
	}
	raw_spin_unlock_irqrestore(&handle->lock, flags);

	if (!trace_idle_boost_start_enabled())
		return;

	trace_idle_boost_start((u32)cfg->tag[IRQ_TYPE_SPI], trigger_irq,
			       cfg->lim_ns, cpu);
}

static bool boost_freq_cpu_locked(struct cluster_freq_boost_t *freq_handle,
				  int cpu, u32 lim_ns, int *out_cluster_id)
{
	ktime_t ktime = ktime_set(0, lim_ns);

	if (unlikely(!freq_handle->inited || READ_ONCE(g_stopping)))
		return false;

	if (freq_handle->boosted) {
		ktime_t remaining = hrtimer_get_remaining(&freq_handle->stop_timer);
		int prev_cpu = freq_handle->boosted_cpu;

		if (unlikely(prev_cpu != cpu &&
			     ((unsigned int)prev_cpu >= NR_CPUS || !cpu_online(prev_cpu)))) {
			freq_handle->boosted_cpu = cpu;
			cpufreq_boost_set(cpu, true);
		}
		if (ktime_compare(remaining, ktime) >= 0)
			return false;
	} else {
		freq_handle->boosted = true;
		freq_handle->boosted_cpu = cpu;
		cpufreq_boost_set(cpu, true);
	}
	*out_cluster_id = freq_handle->cluster_id;
	hrtimer_start(&freq_handle->stop_timer, ktime, HRTIMER_MODE_REL_PINNED);
	return true;
}

static void boost_freq_cpu_apply(struct cluster_freq_boost_t *freq_handle,
				 int cpu, u32 lim_ns)
{
	unsigned long flags;
	int cluster_id = 0;
	bool started;

	if (unlikely(!freq_handle || (unsigned int)cpu >= NR_CPUS || lim_ns == 0))
		return;

	raw_spin_lock_irqsave(&freq_handle->lock, flags);
	started = boost_freq_cpu_locked(freq_handle, cpu, lim_ns, &cluster_id);
	raw_spin_unlock_irqrestore(&freq_handle->lock, flags);

	if (started)
		trace_freq_boost_start(cluster_id, cpu, lim_ns);
}

static void boost_freq_cpu(void *info)
{
	struct cluster_freq_boost_t *freq_handle = info;
	unsigned long flags;
	int cluster_id = 0;
	bool started = false;
	u32 lim_ns;
	int cpu;

	if (unlikely(!freq_handle))
		return;

	cpu = smp_processor_id();
	if (unlikely((unsigned int)cpu >= NR_CPUS))
		return;

	raw_spin_lock_irqsave(&freq_handle->lock, flags);
	lim_ns = freq_handle->pending_lim_ns;
	if (lim_ns) {
		freq_handle->pending_lim_ns = 0;
		freq_handle->pending_gen++;
		started = boost_freq_cpu_locked(freq_handle, cpu, lim_ns, &cluster_id);
	}
	raw_spin_unlock_irqrestore(&freq_handle->lock, flags);

	if (started)
		trace_freq_boost_start(cluster_id, cpu, lim_ns);
}

static void touch_boost_sync_ipi(void __maybe_unused *info)
{
	/* Barrier callback: forces target CPU to flush call_single_queue. */
}

static int queue_remote_freq_boost(int target_cpu,
				   struct cluster_freq_boost_t *freq_handle,
				   u32 lim_ns)
{
	unsigned long csd_flags;
	unsigned long flags;
	u32 old_lim = 0;
	u16 gen = 0;
	bool updated = false;
	int ret;

	/* Lock order: csd_lock -> lock (csd_lock is never taken inside IPI/timer callbacks). */
	raw_spin_lock_irqsave(&freq_handle->csd_lock, csd_flags);

	raw_spin_lock_irqsave(&freq_handle->lock, flags);
	if (unlikely(!freq_handle->inited || READ_ONCE(g_stopping))) {
		raw_spin_unlock_irqrestore(&freq_handle->lock, flags);
		raw_spin_unlock_irqrestore(&freq_handle->csd_lock, csd_flags);
		return -ENODEV;
	}
	if (lim_ns > freq_handle->pending_lim_ns) {
		old_lim = freq_handle->pending_lim_ns;
		freq_handle->pending_lim_ns = lim_ns;
		gen = ++freq_handle->pending_gen;
		updated = true;
	}
	raw_spin_unlock_irqrestore(&freq_handle->lock, flags);

	ret = smp_call_function_single_async(target_cpu, &freq_handle->csd);
	if (unlikely(ret != 0 && ret != -EBUSY && updated)) {
		raw_spin_lock_irqsave(&freq_handle->lock, flags);
		if (freq_handle->pending_gen == gen)
			freq_handle->pending_lim_ns = old_lim;
		raw_spin_unlock_irqrestore(&freq_handle->lock, flags);
	}

	raw_spin_unlock_irqrestore(&freq_handle->csd_lock, csd_flags);
	return ret;
}

static void trace_irqentry_callback(void __maybe_unused *data, int irq,
				    struct irqaction __maybe_unused *action)
{
	struct irq_config_t cfg;
	struct cluster_freq_boost_t *freq_handle;
	u32 boosted_clusters = 0;
	int cur_cpu;
	int target_cpu;
	bool matched;

	if (unlikely(READ_ONCE(g_stopping)))
		return;

	matched = get_configured_global(irq, &cfg);
	if (unlikely(!matched && !READ_ONCE(g_disable_spi_match)))
		matched = get_configured_spi(irq, &cfg);
	if (!matched)
		return;

	if (!irq_interval_within_limit(ktime_get()))
		return;

	cur_cpu = smp_processor_id();
	if (unlikely((unsigned int)cur_cpu >= NR_CPUS))
		return;

	/* always idle boost current cpu */
	boost_idle_cpu(cur_cpu, irq, &cfg);

	if (!cfg.freq_boost_cpumask) {
		/* freq boost current cpu's cluster */
		freq_handle = per_cpu(g_freq_boost_handle, cur_cpu);
		boost_freq_cpu_apply(freq_handle, cur_cpu, cfg.lim_ns);
		return;
	}

	/* If current cpu is active and in target cpumask, boost its cluster locally first. */
	if ((unsigned int)cur_cpu < 32U && ((1U << cur_cpu) & cfg.freq_boost_cpumask) &&
	    cpu_active((unsigned int)cur_cpu)) {
		freq_handle = per_cpu(g_freq_boost_handle, cur_cpu);
		if (freq_handle && (unsigned int)freq_handle->cluster_id < MAX_CLUSTERS) {
			boost_freq_cpu_apply(freq_handle, cur_cpu, cfg.lim_ns);
			boosted_clusters |= 1U << freq_handle->cluster_id;
		}
	}

	/* freq boost at most one online cpu per distinct cluster in cpumask */
	for_each_possible_cpu(target_cpu) {
		unsigned int cid;
		int ret;

		if ((unsigned int)target_cpu >= NR_CPUS || (unsigned int)target_cpu >= 32U)
			break;
		if (!((1U << target_cpu) & cfg.freq_boost_cpumask))
			continue;
		if (target_cpu == cur_cpu || !cpu_online(target_cpu) ||
		    !cpu_active((unsigned int)target_cpu))
			continue;

		freq_handle = per_cpu(g_freq_boost_handle, target_cpu);
		if (!freq_handle)
			continue;

		cid = (unsigned int)freq_handle->cluster_id;
		if (cid >= MAX_CLUSTERS || (boosted_clusters & (1U << cid)))
			continue;

		ret = queue_remote_freq_boost(target_cpu, freq_handle, cfg.lim_ns);
		if (ret == 0 || ret == -EBUSY)
			boosted_clusters |= 1U << cid;
	}
}

static void reset_config_state(void)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&g_config_lock, flags);
	bitmap_zero(g_spi_bitmap, MAX_SPI + 1);
	bitmap_zero(g_irq_bitmap, MAX_IRQ + 1);
	WRITE_ONCE(g_disable_spi_match, true);
	g_irq_num_max = 0;
	g_irq_config = NULL;
	raw_spin_unlock_irqrestore(&g_config_lock, flags);

	smp_store_release(&g_gic_chip, NULL);
	atomic64_set(&g_last_irq_time, 0);
}

static void reset_handle_state(void)
{
	unsigned int cid;
	int cpu;

	for_each_possible_cpu(cpu) {
		struct idle_boost_handle_t *handle;

		if ((unsigned int)cpu >= NR_CPUS)
			break;
		handle = &per_cpu(g_boost_handle, cpu);
		handle->inited = false;
		handle->boosted = false;
		handle->dev = NULL;
		handle->cpu = 0;
		handle->trigger_irq = 0;
		per_cpu(g_freq_boost_handle, cpu) = NULL;
	}

	for (cid = 0; cid < MAX_CLUSTERS; ++cid) {
		g_cluster_freq[cid].inited = false;
		g_cluster_freq[cid].boosted = false;
		g_cluster_freq[cid].pending_gen = 0;
		g_cluster_freq[cid].dev = NULL;
		g_cluster_freq[cid].cluster_id = 0;
		g_cluster_freq[cid].boosted_cpu = -1;
		g_cluster_freq[cid].pending_lim_ns = 0;
	}
}

static void drain_remote_csds(void)
{
	int pass;
	int cpu;

	/*
	 * flush_smp_call_function_queue() runs SYNC callbacks before ASYNC in
	 * the same batch with IRQs disabled. Serialize against CPU hotplug via
	 * cpus_read_lock() so no CPU transitions offline mid-barrier, then run
	 * two synchronous barrier passes over all online CPUs (without skipping
	 * self in preemptible context) followed by synchronize_rcu().
	 */
	cpus_read_lock();
	for (pass = 0; pass < 2; ++pass) {
		for_each_online_cpu(cpu) {
			if ((unsigned int)cpu >= NR_CPUS)
				break;
			(void)smp_call_function_single(cpu, touch_boost_sync_ipi, NULL, 1);
		}
	}
	cpus_read_unlock();
	synchronize_rcu();
}

static void teardown_runtime_state(void)
{
	unsigned long flags;
	unsigned int cid;
	int cpu;

	WRITE_ONCE(g_stopping, true);
	unregister_trace_irq_handler_entry(trace_irqentry_callback, NULL);
	tracepoint_synchronize_unregister();
	drain_remote_csds();

	for_each_possible_cpu(cpu) {
		struct idle_boost_handle_t *handle;

		if ((unsigned int)cpu >= NR_CPUS)
			break;
		handle = &per_cpu(g_boost_handle, cpu);
		if (!handle->inited)
			continue;
		hrtimer_cancel(&handle->stop_timer);
		raw_spin_lock_irqsave(&handle->lock, flags);
		if (handle->boosted) {
			handle->boosted = false;
			cpuidle_set_allowed_depth((unsigned int)cpu,
						  UNBOOST_CPUIDLE_DEPTH,
						  IDLE_CLIENT_BOOST);
		}
		handle->inited = false;
		handle->dev = NULL;
		raw_spin_unlock_irqrestore(&handle->lock, flags);
	}

	/* Cancel all cluster timers before clearing g_freq_boost_handle mappings. */
	for (cid = 0; cid < MAX_CLUSTERS; ++cid) {
		if (!g_cluster_freq[cid].inited)
			continue;
		hrtimer_cancel(&g_cluster_freq[cid].stop_timer);
	}

	/* Hold cpus_read_lock() to prevent mid-cpufreq_offline callback drop on unload. */
	cpus_read_lock();
	for (cid = 0; cid < MAX_CLUSTERS; ++cid) {
		struct cluster_freq_boost_t *freq_handle = &g_cluster_freq[cid];

		if (!freq_handle->inited)
			continue;
		raw_spin_lock_irqsave(&freq_handle->lock, flags);
		if (freq_handle->boosted) {
			int unboost_cpu = freq_handle->boosted_cpu;

			freq_handle->boosted = false;
			freq_handle->boosted_cpu = -1;
			cpufreq_unboost_cluster(freq_handle, unboost_cpu, -1);
		}
		freq_handle->pending_lim_ns = 0;
		freq_handle->pending_gen++;
		freq_handle->inited = false;
		freq_handle->dev = NULL;
		raw_spin_unlock_irqrestore(&freq_handle->lock, flags);
	}
	cpus_read_unlock();

	for_each_possible_cpu(cpu) {
		if ((unsigned int)cpu >= NR_CPUS)
			break;
		per_cpu(g_freq_boost_handle, cpu) = NULL;
	}

	mutex_lock(&config_mutex);
	reset_config_state();
	g_probed = false;
	mutex_unlock(&config_mutex);
}

static int parse_dts_config(struct device *dev)
{
	struct device_node *np = dev->of_node;
	u32 i;
	u32 count;
	u32 irq_num_max = 0;
	int arg_num;
	int ret;

	if (!np) {
		dev_err(dev, "Failed to get irq_num_max in dts!\n");
		return -EINVAL;
	}

	ret = of_property_read_u32(np, "irq_num_max", &irq_num_max);
	if (ret) {
		dev_err(dev, "Failed to get irq_num_max in dts!\n");
		return ret;
	}

	if (irq_num_max == 0) {
		dev_err(dev, "irq_num_max in dts cannot be 0!\n");
		return -EINVAL;
	}

	g_irq_config = devm_kcalloc(dev, irq_num_max, sizeof(*g_irq_config), GFP_KERNEL);
	if (!g_irq_config)
		return -ENOMEM;
	g_irq_num_max = irq_num_max;

	arg_num = of_property_count_u32_elems(np, "irq_config");
	if (arg_num < 0 || (arg_num % IRQ_ARG_NUM) != 0) {
		dev_err(dev, "Bad irq_config in dts!\n");
		reset_config_state();
		return -EINVAL;
	}

	if (arg_num == 0)
		return 0;

	count = (u32)arg_num;
	for (i = 0; i < count; i += IRQ_ARG_NUM) {
		u32 entry[IRQ_ARG_NUM] = {0};
		u32 j;

		for (j = 0; j < IRQ_ARG_NUM; ++j) {
			ret = of_property_read_u32_index(np, "irq_config",
							 i + j, &entry[j]);
			if (ret) {
				dev_err(dev, "Failed to get u32 array irq_config in dts!\n");
				reset_config_state();
				return ret;
			}
		}

		if (entry[0] == IRQ_TYPE_IRQ) {
			int gpio;
			int irq;

			if (entry[1] > (u32)INT_MAX)
				continue;
			gpio = of_get_named_gpio(np, "boost-gpio", (int)entry[1]);
			if (gpio < 0)
				continue;

			irq = gpio_to_irq(gpio);
			if (irq < 0)
				continue;

			entry[1] = (u32)irq;
		}

		(void)update_config(dev, entry);
	}

	return 0;
}

static struct cluster_freq_boost_t *get_cluster_freq_slot(unsigned int cid)
{
	switch (cid) {
	case 0:
		return &g_cluster_freq[0];
	case 1:
		return &g_cluster_freq[1];
	case 2:
		return &g_cluster_freq[2];
	case 3:
		return &g_cluster_freq[3];
	default:
		return NULL;
	}
}

static int touch_boost_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct idle_boost_handle_t *handle;
	int cpu;
	int ret;

	mutex_lock(&config_mutex);
	if (g_probed) {
		mutex_unlock(&config_mutex);
		return -EBUSY;
	}
	g_probed = true;
	reset_config_state();
	mutex_unlock(&config_mutex);

	WRITE_ONCE(g_stopping, false);

	ret = parse_dts_config(dev);
	if (ret) {
		dev_err(dev, "parse dts config failed\n");
		mutex_lock(&config_mutex);
		reset_config_state();
		g_probed = false;
		mutex_unlock(&config_mutex);
		return ret;
	}

	reset_handle_state();

	for_each_possible_cpu(cpu) {
		if ((unsigned int)cpu >= NR_CPUS)
			break;
		handle = &per_cpu(g_boost_handle, cpu);
		raw_spin_lock_init(&handle->lock);
		handle->dev = dev;
		handle->cpu = cpu;
		handle->boosted = false;
		handle->trigger_irq = 0;
		hrtimer_setup(&handle->stop_timer, idle_timer_callback,
			      CLOCK_MONOTONIC, HRTIMER_MODE_REL_PINNED);
		handle->inited = true;
	}

	for_each_possible_cpu(cpu) {
		struct cluster_freq_boost_t *freq_handle;
		int cluster_id;

		if ((unsigned int)cpu >= NR_CPUS)
			break;
		cluster_id = topology_cluster_id(cpu);
		freq_handle = get_cluster_freq_slot((unsigned int)cluster_id);
		if (!freq_handle) {
			dev_err(dev, "Invalid cluster_id %d for cpu%d\n", cluster_id, cpu);
			continue;
		}
		if (!freq_handle->inited) {
			raw_spin_lock_init(&freq_handle->lock);
			raw_spin_lock_init(&freq_handle->csd_lock);
			freq_handle->dev = dev;
			freq_handle->boosted = false;
			freq_handle->pending_gen = 0;
			freq_handle->cluster_id = cluster_id;
			freq_handle->boosted_cpu = -1;
			freq_handle->pending_lim_ns = 0;
			INIT_CSD(&freq_handle->csd, boost_freq_cpu, freq_handle);
			hrtimer_setup(&freq_handle->stop_timer, freq_timer_callback,
				      CLOCK_MONOTONIC, HRTIMER_MODE_REL_PINNED);
			freq_handle->inited = true;
		}
		per_cpu(g_freq_boost_handle, cpu) = freq_handle;
	}

	ret = register_trace_irq_handler_entry(trace_irqentry_callback, NULL);
	if (ret) {
		dev_err(dev, "Failed to register irq handler entry!\n");
		reset_handle_state();
		mutex_lock(&config_mutex);
		reset_config_state();
		g_probed = false;
		mutex_unlock(&config_mutex);
		return ret;
	}

	ret = sysfs_create_group(&dev->kobj, &g_touch_boost_attr_group);
	if (ret) {
		dev_err(dev, "Failed to create sysfs group!\n");
		teardown_runtime_state();
		return ret;
	}

	return 0;
}

static void touch_boost_remove(struct platform_device *pdev)
{
	sysfs_remove_group(&pdev->dev.kobj, &g_touch_boost_attr_group);
	teardown_runtime_state();
}

static const struct of_device_id g_touch_boost_of_match[] = {
	{
		.compatible = "xring,touch_boost",
	},
	{},
};
MODULE_DEVICE_TABLE(of, g_touch_boost_of_match);

static struct platform_driver g_touch_boost_driver = {
	.probe = touch_boost_probe,
	.remove = touch_boost_remove,
	.driver = {
		.name = "touch_boost",
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(g_touch_boost_of_match),
	},
};

static int __init touch_boost_init(void)
{
	return platform_driver_register(&g_touch_boost_driver);
}
module_init(touch_boost_init);

static void __exit touch_boost_exit(void)
{
	platform_driver_unregister(&g_touch_boost_driver);
}
module_exit(touch_boost_exit);

MODULE_AUTHOR("Aoyang Yan <yanaoyang@xiaomi.com>");
MODULE_DESCRIPTION("XRing L3 Touch Boost Driver");
MODULE_LICENSE("GPL v2");
