/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA strategy class header reconstructed from
 * xiaomi-modules/mca/mca_strategy/mca_strategy_class.c and OS4 disassembly
 * (STRATEGY_FUNC_TYPE_MAX=12).
 */
#ifndef _MCA_STRATEGY_CLASS_H_
#define _MCA_STRATEGY_CLASS_H_

#include <linux/types.h>

#define STRATEGY_FUNC_TYPE_MAX	12

/* Strategy function IDs verified against OS4.0.5.0 .ko disassembly */
enum mca_strategy_func_type {
	STRATEGY_FUNC_TYPE_BUCK_CHARGE = 0,
	STRATEGY_FUNC_TYPE_QUICK_CHARGE = 1,
	STRATEGY_FUNC_TYPE_BASIC_WIRELESS = 2,
	STRATEGY_FUNC_TYPE_QUICK_WIRELESS = 3,
	STRATEGY_FUNC_TYPE_REV_WIRELESS = 4,
	STRATEGY_FUNC_TYPE_THERMAL = 5,
	STRATEGY_FUNC_TYPE_FG = 6,
	STRATEGY_FUNC_TYPE_JEITA = 7,
	STRATEGY_FUNC_TYPE_SMARTCHG = 8,
	STRATEGY_FUNC_TYPE_BMD = 9,
	STRATEGY_FUNC_TYPE_CONNECTOR_ANTIBURN = 10,
	STRATEGY_FUNC_TYPE_UFCS = 11,
};

enum mca_strategy_status_type {
	STRATEGY_STATUS_TYPE_ONLINE = 0,
	STRATEGY_STATUS_TYPE_CHARGING = 1,
	STRATEGY_STATUS_TYPE_QC_ENABLE = 2,
	STRATEGY_STATUS_TYPE_QC_TYPE = 3,
	STRATEGY_STATUS_TYPE_QC_IBAT_MAX = 4,
	STRATEGY_STATUS_TYPE_QC_START_FLAG = 5,
	STRATEGY_STATUS_TYPE_REV_TEST = 6,
	STRATEGY_STATUS_TYPE_WLS_MAGNET_LIMIT = 7,
	STRATEGY_STATUS_TYPE_POWER_MAX = 8,
	STRATEGY_STATUS_TYPE_ENABLE = 9,
	STRATEGY_STATUS_TYPE_MODE = 10,
	STRATEGY_STATUS_TYPE_VBUS = 11,
	STRATEGY_STATUS_TYPE_IBUS = 12,
	STRATEGY_STATUS_TYPE_JEITA_FFC_ITERM = 13,
	STRATEGY_STATUS_TYPE_JEITA_NORMAL_VTERM = 14,
	STRATEGY_STATUS_TYPE_JEITA_FFC_SIZE = 15,
};

enum mca_quick_chg_status {
	MCA_QUICK_CHG_STS_NO_CHARGING = 0,
	MCA_QUICK_CHG_STS_CHARGING = 1,
	MCA_QUICK_CHG_STS_CHARGE_DONE = 2,
	MCA_QUICK_CHG_STS_CHARGE_FAILED = 3,
};

enum mca_buck_chg_status {
	MCA_BUCK_CHG_STS_NA = 0,
	MCA_BUCK_CHG_NO_CHARGING = 1,
	MCA_BUCK_CHG_STS_CHARGING = 2,
	MCA_BUCK_CHG_STS_CHARGE_DONE = 3,
};

enum mca_strategy_config_type {
	STRATEGY_CONFIG_INPUT_CURRENT_LIMIT = 0,
};

int mca_set_wls_charger_thermal_remove(bool wls_thermal_remove);
int mca_get_wls_charger_thermal_remove(bool *wls_thermal_remove);

typedef int (*mca_strategy_func)(int event, int value, void *data);
typedef int (*mca_strategy_get_status)(int status, void *value, void *data);
typedef int (*mca_strategy_set_config)(int config, int value, void *data);

int mca_strategy_func_get_status(int type, int status, void *value);
int mca_strategy_func_process(unsigned int type, int event, int value);
int mca_strategy_func_set_config(int type, int conifg, int value);
int mca_strategy_ops_register(unsigned int type, mca_strategy_func func,
	mca_strategy_get_status get_func, mca_strategy_set_config set_config, void *data);

#endif /* _MCA_STRATEGY_CLASS_H_ */
