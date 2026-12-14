// SPDX-License-Identifier: GPL-2.0
/*
 * mca_vbat_ovp_monitor.c
 *
 * battery ovp software detection and protection driver
 *
 * Copyright (c) 2024-2024 Xiaomi Technologies Co., Ltd.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 */
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/err.h>
#include <linux/platform_device.h>
#include <mca/common/mca_parse_dts.h>
#include "inc/mca_vbat_ovp_monitor.h"
#include <mca/common/mca_sysfs.h>
#include <mca/strategy/strategy_fg_class.h>
#include <mca/strategy/strategy_class.h>
#include <mca/platform/platform_buckchg_class.h>
#include <mca/platform/platform_wireless_class.h>
#include <mca/common/mca_log.h>
#include <mca/common/mca_event.h>
#include <mca/common/mca_hwid.h>
#include "hwid.h"

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_vbat_ovp_mon"
#endif


#define FAST_HEARTBEAT_TIMER_MS 10000
#define NORMAL_HEARTBEAT_TIMER_MS 60000

enum mca_vbat_ovp_eval_state {
	MCA_VBAT_OVP_STATE_NORMAL = 0,
	MCA_VBAT_OVP_STATE_OVP = 1,
	MCA_VBAT_OVP_STATE_INDETERMINATE = 2,
};

static enum mca_vbat_ovp_eval_state mca_vbat_mon_get_vbat_ovp_status(struct mca_vbat_ovp_mon_dev *info)
{
	int ret;
	int usb_ret, wls_ret;
	int vbat_now_mv = 0, temp = 0;
	int usb_online = 0, wireless_online = 0, vbat_ovp_threshold_mv;
	int ffc_sts;

	if (!info)
		return MCA_VBAT_OVP_STATE_INDETERMINATE;

	/* parallel fg to do, now only support single 1S/2S(also have single fg) battery */
	if (info->fg_type > MCA_FG_TYPE_SINGLE_NUM_MAX)
		return info->vbat_ovp_triggered ?
			MCA_VBAT_OVP_STATE_INDETERMINATE : MCA_VBAT_OVP_STATE_NORMAL;

	ret = strategy_class_fg_ops_get_temperature_strict(&temp);
	if (ret < 0) {
		mca_log_err("get batt temp failed: %d\n", ret);
		return MCA_VBAT_OVP_STATE_INDETERMINATE;
	}
	/*
	 * Do not start new OVP monitoring when batt temp >= 48 C, but never
	 * clear an already latched software VBAT OVP on high temperature.
	 */
	if (temp >= 480) {
		if (info->vbat_ovp_triggered) {
			mca_log_err("batt temp %d >= 480 while vbat ovp active, keep latched\n", temp);
			return MCA_VBAT_OVP_STATE_INDETERMINATE;
		}
		return MCA_VBAT_OVP_STATE_NORMAL;
	}

	if (info->fake_vbat_override_mv > 0) {
		vbat_now_mv = info->fake_vbat_override_mv;
	} else {
		ret = strategy_class_fg_ops_get_voltage_strict(&vbat_now_mv);
		if (ret < 0) {
			mca_log_err("get batt voltage failed: %d\n", ret);
			return MCA_VBAT_OVP_STATE_INDETERMINATE;
		}
	}

	usb_ret = platform_class_buckchg_ops_get_online(MAIN_BUCK_CHARGER, &usb_online);
	wls_ret = platform_class_wireless_is_present(WIRELESS_ROLE_MASTER, &wireless_online);

	if (usb_ret || wls_ret) {
		bool known_online = (usb_ret == 0 && usb_online) ||
				    (wls_ret == 0 && wireless_online);

		if (info->vbat_ovp_triggered || !known_online) {
			mca_log_err("online query abnormal (usb_ret=%d wls_ret=%d), indeterminate\n",
				usb_ret, wls_ret);
			return MCA_VBAT_OVP_STATE_INDETERMINATE;
		}
	} else if (!usb_online && !wireless_online && !info->vbat_ovp_triggered) {
		/* no need to monitor when power absent and OVP is not latched */
		return MCA_VBAT_OVP_STATE_NORMAL;
	}

	ffc_sts = strategy_class_fg_get_fastcharge_strict();
	if (ffc_sts < 0) {
		mca_log_err("get fastcharge status failed: %d\n", ffc_sts);
		return MCA_VBAT_OVP_STATE_INDETERMINATE;
	}
	if (ffc_sts > 0)
		vbat_ovp_threshold_mv = info->vbat_ovp_thr_ffr_mv;
	else
		vbat_ovp_threshold_mv = info->vbat_ovp_thr_nor_mv;

	mca_log_info("vbat_now_mv = %d, vbat_ovp_triggered: %d\n", vbat_now_mv, info->vbat_ovp_triggered);
	if (!info->vbat_ovp_triggered && vbat_now_mv > vbat_ovp_threshold_mv + info->vbat_ovp_thr_hys_mv) {
		info->vbat_ovp_triggered = 1;
		mca_log_err("vbat ovp triggered: vbat_ovp_triggered = %d\n", info->vbat_ovp_triggered);
		return MCA_VBAT_OVP_STATE_OVP;
	} else if (info->vbat_ovp_triggered && vbat_now_mv <= vbat_ovp_threshold_mv - info->vbat_ovp_recharge_delta_mv) {
		info->vbat_ovp_triggered = 0;
		mca_log_info("vbat ovp cleared: vbat_ovp_triggered = %d\n", info->vbat_ovp_triggered);
		return MCA_VBAT_OVP_STATE_NORMAL;
	} else if (info->vbat_ovp_triggered) {
		return MCA_VBAT_OVP_STATE_OVP;
	}

	return MCA_VBAT_OVP_STATE_NORMAL;
}

static void mca_vbat_ovp_monitor_workfunc(struct work_struct *work)
{
	struct mca_vbat_ovp_mon_dev *info = container_of(work, struct mca_vbat_ovp_mon_dev, monitor_vbat_ovp_work.work);
	enum mca_vbat_ovp_eval_state eval_state;
	int interval = NORMAL_HEARTBEAT_TIMER_MS;
	int fake_vbat_ovp = 0;

	mca_log_info("fake_vbat_for_debug = %d\n", info->fake_vbat_for_debug);
	if (info->fg_type == MCA_FG_TYPE_SINGLE_SERIES) {
		if (info->fake_vbat_for_debug > 9200)
			fake_vbat_ovp = 1;
		else
			fake_vbat_ovp = 0;
	} else {
		if (info->fake_vbat_for_debug > 4600)
			fake_vbat_ovp = 1;
		else
			fake_vbat_ovp = 0;
	}

	if (info->fake_vbat_ovp_status != fake_vbat_ovp) {
		info->fake_vbat_ovp_status = fake_vbat_ovp;
		mca_log_err("fake_vbat_ovp = %d\n", fake_vbat_ovp);
		mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_VBAT_OVP_CHANGE, &info->fake_vbat_ovp_status);
		goto next;
	}

	eval_state = mca_vbat_mon_get_vbat_ovp_status(info);
	switch (eval_state) {
	case MCA_VBAT_OVP_STATE_NORMAL:
		if (info->batt_ovp_status != 0) {
			info->batt_ovp_status = 0;
			mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_VBAT_OVP_CHANGE, &info->batt_ovp_status);
		}
		interval = NORMAL_HEARTBEAT_TIMER_MS;
		break;
	case MCA_VBAT_OVP_STATE_OVP:
		if (info->batt_ovp_status != 1) {
			info->batt_ovp_status = 1;
			mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_VBAT_OVP_CHANGE, &info->batt_ovp_status);
		}
		interval = FAST_HEARTBEAT_TIMER_MS;
		break;
	case MCA_VBAT_OVP_STATE_INDETERMINATE:
	default:
		/* Keep active OVP latched and poll fast until a valid sample confirms state */
		interval = FAST_HEARTBEAT_TIMER_MS;
		break;
	}
next:
	schedule_delayed_work(&info->monitor_vbat_ovp_work, msecs_to_jiffies(interval));
}

static int mca_vbat_ovp_mon_parse_dt(struct mca_vbat_ovp_mon_dev *info)
{
	struct device_node *np = info->dev->of_node;
	int ret = 0;
	const struct mca_hwid *hwid = mca_get_hwid_info();

	if (!np) {
		mca_log_err("device tree info missing\n");
		return -1;
	}

	info->support_global_fv = of_property_read_bool(np, "support_global_fv");
	ret = mca_parse_dts_u32(np, "vbat_ovp_threshold_ffc",
		&info->vbat_ovp_threshold_ffc_mv, VBAT_OVP_THR_FFC_DEFAULT_MV);
	ret |= mca_parse_dts_u32(np, "vbat_ovp_threshold_normal",
		&info->vbat_ovp_threshold_normal_mv, VBAT_OVP_THR_NORMAL_DEFAULT_UV);
	(void)mca_parse_dts_u32(np, "vbat_ovp_threshold_ffc_gl",
		&info->vbat_ovp_threshold_ffc_gl_mv, VBAT_OVP_THR_FFC_GL_DEFAULT_MV);
	(void)mca_parse_dts_u32(np, "vbat_ovp_threshold_normal_gl",
		&info->vbat_ovp_threshold_normal_gl_mv, VBAT_OVP_THR_NORMAL_GL_DEFAULT_UV);
	ret |= mca_parse_dts_u32(np, "vbat_ovp_threshold_hys",
		&info->vbat_ovp_thr_hys_mv, VBAT_OVP_THR_DEFAULT_HYS_MV);
	ret |= mca_parse_dts_u32(np, "vbat_ovp_recharge_delta",
		&info->vbat_ovp_recharge_delta_mv, VBAT_OVP_RECHARGE_DELTA_MV);
	ret |= mca_parse_dts_u32(np, "fg_type", &info->fg_type, MCA_FG_TYPE_SINGLE);

	if (hwid && info->support_global_fv && hwid->country_version != CountryCN) {
		info->vbat_ovp_thr_ffr_mv = info->vbat_ovp_threshold_ffc_gl_mv;
		info->vbat_ovp_thr_nor_mv = info->vbat_ovp_threshold_normal_gl_mv;
	} else {
		info->vbat_ovp_thr_ffr_mv = info->vbat_ovp_threshold_ffc_mv;
		info->vbat_ovp_thr_nor_mv = info->vbat_ovp_threshold_normal_mv;
	}

	return ret;
}

static ssize_t vbat_ovp_sysfs_show(struct device *dev,
		struct device_attribute *attr, char *buf);
static ssize_t vbat_ovp_sysfs_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t count);


struct mca_sysfs_attr_info vbat_ovp_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(vbat_ovp_sysfs, 0664, FAKE_VBAT_FOR_DEBUG, fake_vbat_for_debug),
	mca_sysfs_attr_rw(vbat_ovp_sysfs, 0664, FAKE_VBAT_OVERRIDE, fake_vbat_override),
};

#define VBAT_OVP_SYSFS_ATTRS_SIZE   ARRAY_SIZE(vbat_ovp_sysfs_field_tbl)

static struct attribute *vbat_ovp_sysfs_attrs[VBAT_OVP_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group vbat_ovp_sysfs_attr_group = {
	.attrs = vbat_ovp_sysfs_attrs,
};

static ssize_t vbat_ovp_sysfs_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct mca_sysfs_attr_info *attr_info;
	ssize_t count = 0;
	struct mca_vbat_ovp_mon_dev *info = dev_get_drvdata(dev);
	int vbat, vbat_override;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name,
		vbat_ovp_sysfs_field_tbl, VBAT_OVP_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	if (!info) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}
	switch (attr_info->sysfs_attr_name) {
	case FAKE_VBAT_FOR_DEBUG:
		vbat = info->fake_vbat_for_debug;
		count = scnprintf(buf, PAGE_SIZE, "%d\n", vbat);
		break;
	case FAKE_VBAT_OVERRIDE:
		vbat_override = info->fake_vbat_override_mv;
		count = scnprintf(buf, PAGE_SIZE, "%d\n", vbat_override);
		break;
	default:
		break;
	}
	return count;
}

static ssize_t vbat_ovp_sysfs_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t count)
{
	struct mca_sysfs_attr_info *attr_info;
	struct mca_vbat_ovp_mon_dev *info = dev_get_drvdata(dev);
	int val;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name,
		vbat_ovp_sysfs_field_tbl, VBAT_OVP_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	if (!info) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	switch (attr_info->sysfs_attr_name) {
	case FAKE_VBAT_FOR_DEBUG:
		info->fake_vbat_for_debug = val;
		mca_log_err("set the %d fake vbat for debug = %d\n", attr_info->sysfs_attr_name, val);

		cancel_delayed_work(&info->monitor_vbat_ovp_work);
		schedule_delayed_work(&info->monitor_vbat_ovp_work, 0);
		break;
	case FAKE_VBAT_OVERRIDE:
		info->fake_vbat_override_mv = val;
		mca_log_err("set the %d fake vbat override = %d\n", attr_info->sysfs_attr_name, val);

		cancel_delayed_work(&info->monitor_vbat_ovp_work);
		schedule_delayed_work(&info->monitor_vbat_ovp_work, 0);
		break;
	default:
		break;
	}

	return count;
}

static int vbat_ovp_mon_sysfs_create_group(struct device *dev)
{
	mca_sysfs_init_attrs(vbat_ovp_sysfs_attrs, vbat_ovp_sysfs_field_tbl,
		VBAT_OVP_SYSFS_ATTRS_SIZE);
	return mca_sysfs_create_link_group(SYSFS_DEV_5, "vbat_ovp",
	 dev, &vbat_ovp_sysfs_attr_group);
}

static int mca_vbat_ovp_mon_probe(struct platform_device *pdev)
{
	struct mca_vbat_ovp_mon_dev *info;
	int ret;

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);
	ret = mca_vbat_ovp_mon_parse_dt(info);
	if (ret) {
		mca_log_err("parse dt faile\n");
		return -1;
	}

	info->batt_ovp_status = 0;
	info->vbat_ovp_triggered = 0;
	info->fake_vbat_ovp_status = 0;
	info->fake_vbat_for_debug = -22;
	info->fake_vbat_override_mv = -22;
	INIT_DELAYED_WORK(&info->monitor_vbat_ovp_work, mca_vbat_ovp_monitor_workfunc);
	schedule_delayed_work(&info->monitor_vbat_ovp_work, msecs_to_jiffies(NORMAL_HEARTBEAT_TIMER_MS));
	vbat_ovp_mon_sysfs_create_group(info->dev);
	mca_log_err("%s success\n", __func__);
	return 0;
}

static void mca_vbat_ovp_mon_remove(struct platform_device *pdev)
{
	struct mca_vbat_ovp_mon_dev *info = platform_get_drvdata(pdev);

	if (!info)
		return;
#ifdef CONFIG_SYSFS
	mca_sysfs_remove_link_group(SYSFS_DEV_5, "vbat_ovp", &pdev->dev,
		&vbat_ovp_sysfs_attr_group);
#endif
	cancel_delayed_work_sync(&info->monitor_vbat_ovp_work);
}

static void mca_vbat_ovp_mon_shutdown(struct platform_device *pdev)
{

}

static const struct of_device_id match_table[] = {
	{.compatible = "mca,vbat_ovp_monitor"},
	{},
};

static struct platform_driver mca_vbat_ovp_mon_driver = {
	.driver = {
		.owner = THIS_MODULE,
		.name = "mca_vbat_ovp_monitor",
		.of_match_table = match_table,
	},
	.probe = mca_vbat_ovp_mon_probe,
	.remove = mca_vbat_ovp_mon_remove,
	.shutdown = mca_vbat_ovp_mon_shutdown,
};

static int __init mca_vbat_ovp_mon_init(void)
{
	return platform_driver_register(&mca_vbat_ovp_mon_driver);
}
module_init(mca_vbat_ovp_mon_init);

static void __exit mca_vbat_ovp_mon_exit(void)
{
	platform_driver_unregister(&mca_vbat_ovp_mon_driver);
}
module_exit(mca_vbat_ovp_mon_exit);

MODULE_DESCRIPTION("battery ovp software protection");
MODULE_AUTHOR("jiangfei1@xiaomi.com");
MODULE_LICENSE("GPL v2");