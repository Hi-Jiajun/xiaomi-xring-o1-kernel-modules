/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024 Xiaomi Technologies Co., Ltd.
 * Verified against OS4.0.5.0 mca_basic_wireless.ko & mca_wireless_revchg.ko.
 */
#ifndef __STRATEGY_WIRELESS_CLASS_H__
#define __STRATEGY_WIRELESS_CLASS_H__

#include <linux/notifier.h>
#include <linux/types.h>

enum xm_wls_charger_type {
	XM_WLS_CHARGER_TYPE_UNKNOWN = 0,
	XM_WLS_CHARGER_TYPE_BPP = 1,
	XM_WLS_CHARGER_TYPE_EPP = 2,
	XM_WLS_CHARGER_TYPE_HPP = 3,
};

enum wls_firmware_update_state {
	FIRMWARE_NO_UPDATE = 0,
	FIRMWARE_NEED_UPDATE = 1,
	FIRMWARE_UPDATE_FINISH = 2,
	FIRMWARE_UPDATE_ERROR = 3,
	FIRMWARE_UPDATING = 4,
};

enum wls_debug_cmd_basic {
	DEBUG_SET_FCC = 0,
	DEBUG_SET_ICL = 1,
	DEBUG_SET_VOUT = 2,
};

enum wls_ssdev_power_max {
	WLS_SSDEV_POWER_MAX_INVALID = 0,
	WLS_SSDEV_POWER_MAX_20W = 20,
	WLS_SSDEV_POWER_MAX_30W = 30,
	WLS_SSDEV_POWER_MAX_50W = 50,
	WLS_SSDEV_POWER_MAX_80W = 80,
};

struct wls_adapter_power_cap {
	int max_power;
	int max_fcc;
};

int strategy_class_wireless_ops_get_adapter_power(struct wls_adapter_power_cap *adapter_power);
int strategy_class_wireless_ops_set_parallel_charge(bool parallel_charge_flag);
int strategy_class_wireless_ops_get_wls_type(int *wls_type);
int strategy_class_wireless_ops_get_adapter_charger_mode(int *cp_charger_mode);
void strategy_class_wireless_op_get_rx_iout_limit(int *rx_iout_limit_ma);

int mca_wireless_rev_get_rev_boost_default(int *rev_boost_default);
int mca_wireless_rev_get_user_reverse_chg(bool *user_reverse_chg);
int mca_wireless_rev_set_user_reverse_chg(bool user_reverse_chg);
int mca_wireless_rev_get_reverse_chg(bool *reverse_chg_en);
int mca_wireless_rev_set_reverse_chg(bool reverse_chg_en);
int mca_wireless_rev_set_usb_plugin(bool wls_sleep_usb_insert);
int mca_wireless_rev_get_fw_update(bool *fw_update);
int mca_wireless_rev_get_reverse_chg_state(int *state);
int mca_wireless_rev_set_firmware_state(int fw_update_state);
int mca_wireless_rev_get_firmware_state(int *state);
int mca_wireless_rev_update_fw_version(int cmd);
int mca_wireless_rev_set_wired_chg_ok(bool ok);
int mca_wireless_rev_enable_reverse_charge(bool enable);
int pen_charge_state_notifier_register_client(struct notifier_block *nb);
int pen_charge_state_notifier_unregister_client(struct notifier_block *nb);

#endif /* __STRATEGY_WIRELESS_CLASS_H__ */
