// SPDX-License-Identifier: GPL-2.0
/*
 * mca_charger_wireless_psy.c
 *
 * mca_charger_wireless_psy
 *
 * Copyright (c) 2023-2023 Xiaomi Technologies Co., Ltd.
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

#include <linux/slab.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/delay.h>
#include <linux/sched.h>
#include <linux/debugfs.h>
#include <linux/init.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <mca/common/mca_log.h>
#include <mca/strategy/strategy_class.h>
#include "inc/mca_charger_wireless_psy.h"
#include <mca/strategy/strategy_fg_class.h>
#include <mca/strategy/strategy_wireless_class.h>
#include <mca/platform/platform_wireless_class.h>

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_charger_wireless_psy"
#endif

static bool is_batt_available(struct wireless_psy_info *info)
{
	if (!info->batt_psy)
		info->batt_psy = power_supply_get_by_name("battery");

	if (!info->batt_psy)
		return false;

	return true;
}

static enum power_supply_property wireless_psy_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX,
};

static int wireless_psy_nominal_mv_for_power(int max_w)
{
	if (max_w >= 40)
		return 20000;
	if (max_w >= 20)
		return 15000;
	if (max_w >= 10)
		return 11000;
	return 5000;
}

static int wireless_psy_read_max_w(struct wireless_psy_info *info)
{
	int max_w = 0;

	if (!info || info->online <= 0)
		return 0;

	(void)mca_strategy_func_get_status(STRATEGY_FUNC_TYPE_BASIC_WIRELESS,
		STRATEGY_STATUS_TYPE_POWER_MAX, &max_w);
	if (max_w < 0 || max_w > 240)
		return 0;
	return max_w;
}

/* Lock-free/I2C-free protocol VOLTAGE_MAX selector:
 *   - Never triggers nuvolta_1652 live get_vout() I2C reads on sysfs VOLTAGE_MAX/CURRENT_MAX
 *     (which previously raced with the shared 0x1200 auth buffer and tore into 5251 mW).
 *   - Keeps nominal protocol voltage at 100% FULL (when vout_setted drops to 6000 mV) so
 *     50 W / 20 V = 2.5 A is not clamped to 6 V * 5 A = 30 W; VOLTAGE_NOW stays live. */
static int wireless_psy_read_target_mv(struct wireless_psy_info *info, int max_w)
{
	int vset = 0;

	if (!info || info->online <= 0)
		return 0;

	(void)platform_class_wireless_get_vout_setted(WIRELESS_ROLE_MASTER, &vset);
	if (max_w > 0) {
		int nom_mv = wireless_psy_nominal_mv_for_power(max_w);

		return (vset >= nom_mv && vset <= 60000) ? vset : nom_mv;
	}

	if (vset >= 4000 && vset <= 60000)
		return vset;

	return 0;
}

static int wireless_psy_get_prop(struct power_supply *psy,
		enum power_supply_property psp,
		union power_supply_propval *val)
{
	int rc = 0;
	struct wireless_psy_info *info = power_supply_get_drvdata(psy);

	val->intval = 0;
	if (!is_batt_available(info)) {
		mca_log_err("get batt psy fail\n");
		return 0;
	}

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		(void)mca_strategy_func_get_status(STRATEGY_FUNC_TYPE_BASIC_WIRELESS,
			STRATEGY_STATUS_TYPE_ONLINE, &info->present);
		val->intval = info->present;
		break;
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = info->online;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX: {
		int max_w = wireless_psy_read_max_w(info);
		int v_mv = wireless_psy_read_target_mv(info, max_w);

		if (v_mv > 0)
			val->intval = v_mv * 1000;
		break;
	}
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		if (info->online > 0) {
			int vout = 0;

			if (platform_class_wireless_get_vout(WIRELESS_ROLE_MASTER, &vout) == 0 &&
			    vout > 0 && vout <= 60000)
				val->intval = vout * 1000;
		}
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		if (info->online > 0) {
			int iout = 0;

			if (platform_class_wireless_get_iout(WIRELESS_ROLE_MASTER, &iout) == 0 &&
			    iout >= 0 && iout <= 20000)
				val->intval = iout * 1000;
		}
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		if (info->online > 0) {
			int max_w = wireless_psy_read_max_w(info);
			int v_mv = wireless_psy_read_target_mv(info, max_w);

			if (max_w > 0 && v_mv >= 4000) {
				u64 ua = ((u64)max_w * 1000000000ULL + ((u64)v_mv / 2ULL)) / (u64)v_mv;

				if (ua > 5000000ULL)
					ua = 5000000ULL;
				val->intval = (int)ua;
			}
		}
		break;
	case POWER_SUPPLY_PROP_TEMP:
		if (info->online > 0) {
			int temp = 0;

			if (platform_class_wireless_get_temp(WIRELESS_ROLE_MASTER, &temp) == 0 &&
			    temp > -40 && temp < 150)
				val->intval = temp * 10;
		}
		break;
	case POWER_SUPPLY_PROP_TYPE:
		val->intval = POWER_SUPPLY_TYPE_WIRELESS;
		break;
	case POWER_SUPPLY_PROP_SCOPE:
		break;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		break;
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT:
		break;
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX:
		break;
	default:
		mca_log_err("Get prop %d is not supported in wireless\n", psp);
		rc = -EINVAL;
		break;
	}

	if (rc < 0) {
		mca_log_err("Couldn't get prop %d rc = %d\n", psp, rc);
		return -ENODATA;
	}

	return 0;
}

static int wireless_psy_set_prop(struct power_supply *psy,
		enum power_supply_property psp,
		const union power_supply_propval *val)
{
	int rc = 0;
	struct wireless_psy_info *info = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		info->online = val->intval;
		break;
	default:
		mca_log_err("Set prop %d is not supported in wireless psy\n", psp);
		rc = -EINVAL;
		break;
	}

	if (rc < 0) {
		mca_log_err("Couldn't set prop %d rc = %d\n", psp, rc);
		return -ENODATA;
	}

	return 0;
}

static int wireless_psy_prop_is_writeable(struct power_supply *psy,
		enum power_supply_property psp)
{
	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		return 1;
	default:
		break;
	}

	return 0;
}

static struct power_supply_desc _wireless_psy_desc = {
	.name = "wireless",
	.type = POWER_SUPPLY_TYPE_WIRELESS,
	.properties = wireless_psy_props,
	.num_properties = ARRAY_SIZE(wireless_psy_props),
	.get_property = wireless_psy_get_prop,
	.set_property = wireless_psy_set_prop,
	.property_is_writeable = wireless_psy_prop_is_writeable,
};

void business_charger_update_wireless_psy(struct wireless_psy_info *info)
{
	power_supply_changed(info->wireless_psy);
	if (!info->batt_psy)
		info->batt_psy = power_supply_get_by_name("battery");

	if (info->batt_psy)
		power_supply_changed(info->batt_psy);

}

static int charger_wireless_psy_init(struct wireless_psy_info *info)
{
	struct power_supply_config wireless_cfg = {};
	int rc = 0;

	wireless_cfg.drv_data = info;
	wireless_cfg.fwnode = dev_fwnode(info->dev);
	info->wireless_psy = devm_power_supply_register(
			info->dev, &_wireless_psy_desc, &wireless_cfg);
	if (IS_ERR(info->wireless_psy)) {
		rc = PTR_ERR(info->wireless_psy);
		info->wireless_psy = NULL;
		mca_log_err("Couldn't register wireless power supply\n");
		return rc;
	}
	info->wireless_psy_desc = &_wireless_psy_desc;
	mca_log_err("wls psy success\n");

	return rc;
}

struct wireless_psy_info *business_charger_wireless_psy_init(struct device *dev)
{
	struct wireless_psy_info *info;
	int rc = 0;

	info = devm_kzalloc(dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return NULL;

	info->dev = dev;
	rc = charger_wireless_psy_init(info);
	if (rc < 0) {
		mca_log_err("Couldn't init wireless psy rc=%d\n", rc);
		return NULL;
	}

	info->batt_psy = power_supply_get_by_name("battery");
	if (!info->batt_psy)
		mca_log_err("get batt psy fail\n");

	return info;
}

void business_charger_wireless_psy_deinit(struct wireless_psy_info *info)
{
	if (!info)
		return;

	if (!IS_ERR_OR_NULL(info->batt_psy)) {
		power_supply_put(info->batt_psy);
		info->batt_psy = NULL;
	}
	/* info->wireless_psy is devm_power_supply_register()-managed; devres unregisters it once */
	info->wireless_psy = NULL;
}
