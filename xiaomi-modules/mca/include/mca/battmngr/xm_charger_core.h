/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024 Xiaomi Technologies Co., Ltd.
 */
#ifndef __XM_CHARGER_CORE_H
#define __XM_CHARGER_CORE_H

#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#include <mca/battmngr/battmngr_notifier.h>
#include <mca/battmngr/battmngr_voter.h>
#include <mca/battmngr/platform_class.h>

static int __maybe_unused chg_log_level = 1;

#define charger_err(fmt, ...)	pr_err("[xm_charger] " fmt, ##__VA_ARGS__)
#define charger_info(fmt, ...)	pr_info("[xm_charger] " fmt, ##__VA_ARGS__)
#define charger_dbg(fmt, ...)	pr_debug("[xm_charger] " fmt, ##__VA_ARGS__)

#ifndef POWER_SUPPLY_TYPE_USB_HVDCP
#define POWER_SUPPLY_TYPE_USB_HVDCP	20
#endif
#ifndef POWER_SUPPLY_TYPE_USB_HVDCP_3
#define POWER_SUPPLY_TYPE_USB_HVDCP_3	21
#endif
#ifndef POWER_SUPPLY_TYPE_USB_HVDCP_3P5
#define POWER_SUPPLY_TYPE_USB_HVDCP_3P5	22
#endif
#ifndef POWER_SUPPLY_TYPE_USB_FLOAT
#define POWER_SUPPLY_TYPE_USB_FLOAT	23
#endif

struct xm_charger_dt {
	u32 chg_voltage_max;
	u32 batt_current_max;
	u32 chg_design_voltage_max;
	u32 input_batt_current_max;
	u32 non_ffc_ieoc;
	u32 non_ffc_cv;
	u32 ffc_cv;
	u32 non_ffc_cc;
};

struct xm_charger_feature {
	struct delayed_work xm_prop_change_work;
	int update_cont;
};

struct step_chg_info;

struct xm_charger {
	struct device *dev;
	struct power_supply *batt_psy;
	struct power_supply *usb_psy;
	struct votable *fcc_votable;
	struct votable *fv_votable;
	struct votable *usb_icl_votable;
	struct votable *awake_votable;
	struct votable *input_suspend_votable;
	struct votable *smart_batt_votable;
	struct xm_charger_dt dt;
	struct xm_charger_feature *chg_feature;
	struct step_chg_info *chg_jeita;
	u8 pad_dt[0x54];
	int system_temp_level;  /* ~+0xd4 */
	int otg_enable;
	int bc12_type;
	int pd_active;          /* ~+0xe0 */
	int pd_verified;        /* ~+0xe4 */
	int bc12_active;
	int real_type;
	u8 pad_tail[0x10];
	struct battmngr_device *battmg_dev; /* ~+0x100 */
};

extern struct xm_charger *g_xm_charger;

bool check_g_bcdev_ops(void);
int xm_charger_create_votable(struct xm_charger *charger);
void xm_charger_destroy_votable(struct xm_charger *charger);
int xm_charger_init(struct xm_charger *charger);
void xm_charger_deinit(struct xm_charger *charger);
int charger_process_event_cp(struct battmngr_notify *noti_data);
int charger_process_event_mainchg(struct battmngr_notify *noti_data);
int charger_process_event_pd(struct battmngr_notify *noti_data);
int charger_process_event_irq(struct battmngr_notify *noti_data);
int charger_process_event_mcu(struct battmngr_notify *noti_data);
int xm_set_input_volt_limit(int volt);

#endif /* __XM_CHARGER_CORE_H */
