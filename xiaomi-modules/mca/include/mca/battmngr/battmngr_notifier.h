/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024 Xiaomi Technologies Co., Ltd.
 * Reconstructed from OS4.0.5.0 xm_utils.ko / xm_charger.ko / xm_battmngr_init.ko
 * and open-source violin-v-oss mca_pogo drivers.
 */
#ifndef __BATTMNGR_NOTIFIER_H
#define __BATTMNGR_NOTIFIER_H

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/types.h>

enum battmngr_event_type {
	BATTMNGR_EVENT_NONE = 0,
	BATTMNGR_EVENT_FG = 1,
	BATTMNGR_EVENT_CP = 2,
	BATTMNGR_EVENT_MAINCHG = 3,
	BATTMNGR_EVENT_PD = 4,
	BATTMNGR_EVENT_MCU = 5,
	BATTMNGR_EVENT_IRQ = 6,
	BATTMNGR_EVENT_REPORT = 7,
	BATTMNGR_EVENT_THERMAL = 8,
};

enum battmngr_msg_type {
	BATTMNGR_MSG_NONE = 0,
	BATTMNGR_MSG_FG = 1,
	BATTMNGR_MSG_CP_MASTER = 2,
	BATTMNGR_MSG_CP_SLAVE = 3,
	BATTMNGR_MSG_MAINCHG_TYPE = 4,
	BATTMNGR_MSG_MAINCHG_OTG_ENABLE = 5,
	BATTMNGR_MSG_PD_ACTIVE = 6,
	BATTMNGR_MSG_PD_VERIFED = 7,
	BATTMNGR_MSG_MISC = 8,
	BATTMNGR_MSG_MCU_TYPE = 9,
	BATTMNGR_MSG_MCU_BOOST = 10,
};

enum battmngr_irq_type {
	DCIN_IRQ = 0,
	CHARGER_DONE_IRQ = 1,
	RECHARGE_IRQ = 2,
};

struct battmngr_fg_msg {
	int msg_type;
	int recharge_flag;
	int reserved;
};

struct battmngr_cp_msg {
	int msg_type;
};

struct battmngr_mainchg_msg {
	int msg_type;
	int chg_plugin;
	int chg_type;
	int chg_done;
	int otg_enable;
	int dc_plugin;
	int reserved;
};

struct battmngr_pd_msg {
	int msg_type;
	int pd_active;
	int pd_verified;
	int reserved[2];
};

struct battmngr_misc_msg {
	int disable_thermal;
	int vindpm_temp;
	u8 thermal_level;
	u8 pad[3];
};

struct battmngr_irq_msg {
	int irq_type;
	int value;
};

struct read_mcu_data {
	u8 addr;
	u8 code;
	u8 input_watt;
	u8 vbat_set;
	u8 ibat_set;
	u8 work_state;
	u8 typec_state;
	u8 dpdm_in_state;
	u8 ntc_l;
	u8 ntc_h;
	u8 dpdm0_state;
	u8 sink_comm;
	u8 vout_low;
	u8 vout_high;
	u8 pad[3];
	int input_volt;
	int protocol_volt;
	int protocol_curr;
	int vbus_pwr;
	int vbus_mon;
	int typec_curr;
};

struct battmngr_mcu_msg {
	u8 object_type;
	u8 pad0[15];
	int msg_type;
	int kb_attach;
	struct read_mcu_data mcu_data;
};

struct battmngr_notify {
	struct battmngr_fg_msg fg_msg;          /* +0x00 (0x0c) */
	struct battmngr_cp_msg cp_msg;          /* +0x0c (0x04) */
	struct battmngr_mainchg_msg mainchg_msg;/* +0x10 (0x1c) */
	struct battmngr_pd_msg pd_msg;          /* +0x2c (0x14) */
	struct battmngr_misc_msg misc_msg;      /* +0x40 (0x0c, thermal_level@0x48) */
	struct battmngr_irq_msg irq_msg;        /* +0x4c (0x08) */
	struct battmngr_mcu_msg mcu_msg;        /* +0x54 (msg_type@0x64, mcu_data@0x6c) */
	struct mutex notify_lock;
};

extern struct battmngr_notify *g_battmngr_noti;

int battmngr_notifier_register(struct notifier_block *n);
int battmngr_notifier_unregister(struct notifier_block *n);
int battmngr_notifier_call_chain(unsigned long event,
				 struct battmngr_notify *data);

#endif /* __BATTMNGR_NOTIFIER_H */
