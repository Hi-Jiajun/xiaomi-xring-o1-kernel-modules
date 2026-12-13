// SPDX-License-Identifier: GPL-2.0-only
/*
 * XRing O1 Clean-Room Cluster Domain Idle Governor (xring,domain-idle-gov)
 *
 * Pure software genpd history admission gate hooking
 * android_vh_cpu_domain_power_down_ok without any hrtimer or SMC calls.
 */

#define pr_fmt(fmt) "domain_idle_gov: " fmt

#include <linux/device.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/pm_domain.h>
#else
#include <linux/tracepoint.h>
#endif

#include "custom.h"
#include "xring_k3_logic.h"

struct xr_domain_node {
	struct list_head list;
	struct kobject kobj;
	struct platform_device *obs_pdev;
	struct generic_pm_domain *genpd;
	struct notifier_block nb;
	raw_spinlock_t lock;
	ktime_t last_off_time;
	bool in_off;
	bool nb_registered;
	bool genpd_attached;
	bool pdev_added;
	char name[32];
	struct xring_domain_idle_hist hist;
};

static LIST_HEAD(g_domain_list);
static DEFINE_RAW_SPINLOCK(g_domain_list_lock);
static struct kobject *g_domain_root_kobj;
static bool g_vh_registered;
static bool g_drv_registered;

static ssize_t enabled_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct xr_domain_node *dn = container_of(kobj, struct xr_domain_node, kobj);
	unsigned long flags;
	bool en;

	raw_spin_lock_irqsave(&dn->lock, flags);
	en = dn->hist.enabled;
	raw_spin_unlock_irqrestore(&dn->lock, flags);
	return sysfs_emit(buf, "%u\n", en ? 1U : 0U);
}

static ssize_t enabled_store(struct kobject *kobj, struct kobj_attribute *attr,
			     const char *buf, size_t count)
{
	struct xr_domain_node *dn = container_of(kobj, struct xr_domain_node, kobj);
	unsigned long flags;
	unsigned int val;

	if (kstrtouint(buf, 0, &val) || val > 1U)
		return -EINVAL;
	raw_spin_lock_irqsave(&dn->lock, flags);
	dn->hist.enabled = (val != 0U);
	raw_spin_unlock_irqrestore(&dn->lock, flags);
	return count;
}

static ssize_t predict_enabled_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct xr_domain_node *dn = container_of(kobj, struct xr_domain_node, kobj);
	unsigned long flags;
	bool pen;

	raw_spin_lock_irqsave(&dn->lock, flags);
	pen = dn->hist.predict_enabled;
	raw_spin_unlock_irqrestore(&dn->lock, flags);
	return sysfs_emit(buf, "%u\n", pen ? 1U : 0U);
}

static ssize_t predict_enabled_store(struct kobject *kobj, struct kobj_attribute *attr,
				     const char *buf, size_t count)
{
	struct xr_domain_node *dn = container_of(kobj, struct xr_domain_node, kobj);
	unsigned long flags;
	unsigned int val;

	if (kstrtouint(buf, 0, &val) || val > 1U)
		return -EINVAL;
	raw_spin_lock_irqsave(&dn->lock, flags);
	dn->hist.predict_enabled = (val != 0U);
	raw_spin_unlock_irqrestore(&dn->lock, flags);
	return count;
}

static ssize_t stats_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct xr_domain_node *dn = container_of(kobj, struct xr_domain_node, kobj);
	unsigned long flags;
	u64 checks, denied, probes;
	u32 cnt;

	raw_spin_lock_irqsave(&dn->lock, flags);
	checks = dn->hist.total_checks;
	denied = dn->hist.denied_cnt;
	probes = dn->hist.probe_escapes;
	cnt = dn->hist.count;
	raw_spin_unlock_irqrestore(&dn->lock, flags);
	return sysfs_emit(buf, "checks=%llu denied=%llu probes=%llu samples=%u\n",
			  (unsigned long long)checks,
			  (unsigned long long)denied,
			  (unsigned long long)probes, cnt);
}

static struct kobj_attribute attr_enabled = __ATTR_RW(enabled);
static struct kobj_attribute attr_predict_enabled = __ATTR_RW(predict_enabled);
static struct kobj_attribute attr_stats = __ATTR_RO(stats);

static struct attribute *domain_node_attrs[] = {
	&attr_enabled.attr,
	&attr_predict_enabled.attr,
	&attr_stats.attr,
	NULL,
};
ATTRIBUTE_GROUPS(domain_node);

static void domain_node_release(struct kobject *kobj)
{
	struct xr_domain_node *dn = container_of(kobj, struct xr_domain_node, kobj);

	kfree(dn);
}

static const struct kobj_type domain_node_ktype = {
	.sysfs_ops = &kobj_sysfs_ops,
	.release = domain_node_release,
	.default_groups = domain_node_groups,
};

static int domain_genpd_notify(struct notifier_block *nb,
			       unsigned long action, void *data)
{
	struct xr_domain_node *dn = container_of(nb, struct xr_domain_node, nb);
	unsigned long flags;
	ktime_t now = ktime_get();

	raw_spin_lock_irqsave(&dn->lock, flags);
	if (action == GENPD_NOTIFY_OFF) {
		dn->last_off_time = now;
		dn->in_off = true;
	} else if (action == GENPD_NOTIFY_ON && dn->in_off) {
		s64 delta_ns = ktime_to_ns(ktime_sub(now, dn->last_off_time));
		u32 dur_us = (delta_ns > 0) ?
			     (u32)min_t(u64, div_u64((u64)delta_ns, NSEC_PER_USEC), U32_MAX) : 0U;

		xring_domain_idle_record(&dn->hist, dur_us);
		dn->in_off = false;
	}
	raw_spin_unlock_irqrestore(&dn->lock, flags);
	return NOTIFY_OK;
}

static void xr_cpu_domain_power_down_ok(void *unused,
					struct generic_pm_domain *genpd,
					bool *ret, bool *done)
{
	struct xr_domain_node *dn;
	unsigned long list_flags;
	u32 min_res_us = U32_MAX;
	unsigned int st;

	if (!genpd || !ret || !done || genpd->state_count == 0U || !genpd->states)
		return;

	/*
	 * Hook fires at the top of cpu_power_down_ok() BEFORE mainline sets
	 * genpd->state_idx and genpd->gd->next_hrtimer. Reading stale
	 * next_hrtimer here would evaluate <= now after the first wakeup and
	 * permanently lock CLUSTER_PD out of power-down. Use the shallowest
	 * state's residency for historical short-wakeup gating, and pass
	 * U64_MAX so mainline cpu_power_down_ok() always performs exact live
	 * timer, PM QoS, and state selection whenever history allows.
	 */
	for (st = 0U; st < genpd->state_count; st++) {
		s64 res_ns = genpd->states[st].residency_ns;
		u32 res_us;

		if (res_ns <= 0) {
			min_res_us = 0U;
			break;
		}
		res_us = (u32)min_t(u64, div_u64((u64)res_ns, NSEC_PER_USEC), U32_MAX);
		if (res_us < min_res_us)
			min_res_us = res_us;
	}
	if (min_res_us == 0U || min_res_us == U32_MAX)
		return;

	raw_spin_lock_irqsave(&g_domain_list_lock, list_flags);
	list_for_each_entry(dn, &g_domain_list, list) {
		unsigned long flags;
		bool allow;

		if (dn->genpd != genpd)
			continue;

		raw_spin_lock_irqsave(&dn->lock, flags);
		allow = xring_domain_idle_power_down_ok(&dn->hist, U64_MAX, min_res_us);
		raw_spin_unlock_irqrestore(&dn->lock, flags);

		if (!allow) {
			*ret = false;
			*done = true;
		}
		break;
	}
	raw_spin_unlock_irqrestore(&g_domain_list_lock, list_flags);
}

static void domain_detach_all(void)
{
	LIST_HEAD(tmp_list);
	struct xr_domain_node *dn, *next;
	unsigned long flags;

	raw_spin_lock_irqsave(&g_domain_list_lock, flags);
	list_splice_init(&g_domain_list, &tmp_list);
	raw_spin_unlock_irqrestore(&g_domain_list_lock, flags);

	list_for_each_entry_safe(dn, next, &tmp_list, list) {
		list_del(&dn->list);
		if (dn->obs_pdev) {
			if (dn->nb_registered)
				dev_pm_genpd_remove_notifier(&dn->obs_pdev->dev);
			pm_runtime_disable(&dn->obs_pdev->dev);
			if (dn->genpd_attached)
				pm_genpd_remove_device(&dn->obs_pdev->dev);
			if (dn->pdev_added)
				platform_device_del(dn->obs_pdev);
			platform_device_put(dn->obs_pdev);
		}
		kobject_put(&dn->kobj);
	}
}

static int domain_idle_gov_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *child;
	int registered = 0;

	if (!g_domain_root_kobj) {
		g_domain_root_kobj = kobject_create_and_add("domain", custom_get_root_kobj());
		if (!g_domain_root_kobj)
			return -ENOMEM;
	}

	for_each_child_of_node(dev->of_node, child) {
		struct of_phandle_args pd_args;
		struct xr_domain_node *dn;
		struct platform_device *obs;
		bool predict_en;
		unsigned long flags;
		int ret;

		ret = of_parse_phandle_with_args(child, "power-domains",
						 "#power-domain-cells", 0, &pd_args);
		if (ret) {
			dev_err(dev, "child '%s': missing power-domains: %d\n",
				child->name, ret);
			continue;
		}

		dn = kzalloc(sizeof(*dn), GFP_KERNEL);
		if (!dn) {
			of_node_put(pd_args.np);
			of_node_put(child);
			domain_detach_all();
			return -ENOMEM;
		}

		raw_spin_lock_init(&dn->lock);
		predict_en = of_property_read_bool(child, "xring,predict-enabled");
		xring_domain_idle_init(&dn->hist, true, predict_en);
		strscpy(dn->name, child->name, sizeof(dn->name));

		obs = platform_device_alloc("domain-idle-gov-obs", PLATFORM_DEVID_AUTO);
		if (!obs) {
			kfree(dn);
			of_node_put(pd_args.np);
			of_node_put(child);
			domain_detach_all();
			return -ENOMEM;
		}
		ret = platform_device_add(obs);
		if (ret) {
			platform_device_put(obs);
			kfree(dn);
			of_node_put(pd_args.np);
			continue;
		}
		dn->obs_pdev = obs;
		dn->pdev_added = true;

		ret = of_genpd_add_device(&pd_args, &obs->dev);
		of_node_put(pd_args.np);
		if (ret) {
			platform_device_del(obs);
			platform_device_put(obs);
			kfree(dn);
			continue;
		}
		dn->genpd_attached = true;
		dn->genpd = pd_to_genpd(obs->dev.pm_domain);

		pm_runtime_set_suspended(&obs->dev);
		pm_runtime_enable(&obs->dev);

		dn->nb.notifier_call = domain_genpd_notify;
		ret = dev_pm_genpd_add_notifier(&obs->dev, &dn->nb);
		if (ret == 0)
			dn->nb_registered = true;

		ret = kobject_init_and_add(&dn->kobj, &domain_node_ktype,
					   g_domain_root_kobj, "%s", dn->name);
		if (ret) {
			dev_err(dev, "sysfs init failed for '%s': %d\n", dn->name, ret);
			if (dn->nb_registered)
				dev_pm_genpd_remove_notifier(&obs->dev);
			pm_runtime_disable(&obs->dev);
			pm_genpd_remove_device(&obs->dev);
			platform_device_del(obs);
			platform_device_put(obs);
			kobject_put(&dn->kobj);
			continue;
		}

		raw_spin_lock_irqsave(&g_domain_list_lock, flags);
		list_add_tail(&dn->list, &g_domain_list);
		raw_spin_unlock_irqrestore(&g_domain_list_lock, flags);
		registered++;
	}

	if (registered == 0) {
		dev_warn(dev, "no domain child nodes attached\n");
		return 0;
	}

	dev_info(dev, "registered %d domain(s)\n", registered);
	return 0;
}

static void domain_idle_gov_remove(struct platform_device *pdev)
{
	domain_detach_all();
}

static const struct of_device_id domain_idle_gov_of_match[] = {
	{ .compatible = "xring,domain-idle-gov" },
	{},
};
MODULE_DEVICE_TABLE(of, domain_idle_gov_of_match);

static struct platform_driver domain_idle_gov_driver = {
	.driver = {
		.name = "domain-idle-gov",
		.of_match_table = domain_idle_gov_of_match,
	},
	.probe = domain_idle_gov_probe,
	.remove = domain_idle_gov_remove,
};

int domain_idle_gov_init(void)
{
	int ret;

	ret = XRING_VH_REGISTER(android_vh_cpu_domain_power_down_ok,
			xr_cpu_domain_power_down_ok, NULL);
	if (ret) {
		pr_err("failed to register cpu_domain_power_down_ok hook: %d\n", ret);
		return ret;
	}
	g_vh_registered = true;

	ret = platform_driver_register(&domain_idle_gov_driver);
	if (ret) {
		XRING_VH_UNREGISTER(android_vh_cpu_domain_power_down_ok,
				xr_cpu_domain_power_down_ok, NULL);
		g_vh_registered = false;
		return ret;
	}
	g_drv_registered = true;
	return 0;
}

void domain_idle_gov_exit(void)
{
	if (g_drv_registered) {
		platform_driver_unregister(&domain_idle_gov_driver);
		g_drv_registered = false;
	}
	if (g_vh_registered) {
		XRING_VH_UNREGISTER(android_vh_cpu_domain_power_down_ok,
				xr_cpu_domain_power_down_ok, NULL);
		tracepoint_synchronize_unregister();
		g_vh_registered = false;
	}
	domain_detach_all();
	if (g_domain_root_kobj) {
		kobject_put(g_domain_root_kobj);
		g_domain_root_kobj = NULL;
	}
}
