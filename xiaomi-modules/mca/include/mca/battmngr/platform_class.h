/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024 Xiaomi Technologies Co., Ltd.
 * Slot offsets and struct battmngr_device layout verified against OS4 xm_utils.ko.
 */
#ifndef __BATTMNGR_PLATFORM_CLASS_H
#define __BATTMNGR_PLATFORM_CLASS_H

#include <linux/device.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/slab.h>
#include <linux/srcu.h>
#include <linux/string.h>
#include <linux/types.h>

#define class_err(fmt, ...)	pr_err("[battmngr_class] " fmt, ##__VA_ARGS__)
#define class_info(fmt, ...)	pr_info("[battmngr_class] " fmt, ##__VA_ARGS__)
#define class_dbg(fmt, ...)	pr_debug("[battmngr_class] " fmt, ##__VA_ARGS__)

struct battmngr_properties {
	const char *alias_name;
};

struct battmngr_ops {
	int (*fg_soc)(int *val);                /* +0x000 */
	int (*fg_curr)(int *val);               /* +0x008 */
	int (*fg_volt)(int *val);               /* +0x010 */
	int (*fg_temp)(int *val);               /* +0x018 */
	int (*charge_status)(int *val);         /* +0x020 */
	int (*fg1_ibatt)(int *val);             /* +0x028 */
	int (*fg2_ibatt)(int *val);             /* +0x030 */
	int (*fg1_volt)(int *val);              /* +0x038 */
	int (*fg2_volt)(int *val);              /* +0x040 */
	int (*fg1_fcc)(int *val);               /* +0x048 */
	int (*fg2_fcc)(int *val);               /* +0x050 */
	int (*fg1_rm)(int *val);                /* +0x058 */
	int (*fg2_rm)(int *val);                /* +0x060 */
	int (*fg1_raw_soc)(int *val);           /* +0x068 */
	int (*fg2_raw_soc)(int *val);           /* +0x070 */
	int (*fg1_soc)(int *val);               /* +0x078 */
	int (*fg2_soc)(int *val);               /* +0x080 */
	int (*set_fg1_fastcharge)(int val);     /* +0x088 */
	int (*set_fg2_fastcharge)(int val);     /* +0x090 */
	int (*get_fg1_fastcharge)(int *val);    /* +0x098 */
	int (*get_fg2_fastcharge)(int *val);    /* +0x0a0 */
	int (*fg1_temp)(int *val);              /* +0x0a8 */
	int (*fg2_temp)(int *val);              /* +0x0b0 */
	int (*fg_suspend)(int val);             /* +0x0b8 */
	int (*set_term_cur)(int val);           /* +0x0c0 */
	int (*get_batt_auth)(int *val);         /* +0x0c8 */
	int (*get_chip_ok)(int *val);           /* +0x0d0 */
	int (*online)(u8 *val);                 /* +0x0d8 */
	int (*real_type)(int *val);             /* +0x0e0 */
	int (*usb_type)(int *val);              /* +0x0e8 */
	int (*input_curr_limit)(int *val);      /* +0x0f0 */
	int (*power_max)(int *val);             /* +0x0f8 */
};

struct battmngr_device {
	struct battmngr_properties props;       /* +0x000 */
	unsigned long reserved;                 /* +0x008 */
	const struct battmngr_ops *ops;         /* +0x010 */
	struct mutex ops_lock;                  /* +0x018 */
	struct device dev;                      /* +0x040 */
	struct srcu_notifier_head evt_nh;       /* +0x3e0 */
};

#define to_battmngr_device(obj) container_of(obj, struct battmngr_device, dev)

int battmngr_qtiops_get_fg_soc(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg_curr(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg_volt(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg_temp(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_charge_status(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg1_ibatt(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg2_ibatt(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg1_volt(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg2_volt(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg1_fcc(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg2_fcc(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg1_rm(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg2_rm(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg1_raw_soc(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg2_raw_soc(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg1_soc(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg2_soc(struct battmngr_device *battmg_dev);
int battmngr_qtiops_set_fg1_fastcharge(struct battmngr_device *battmg_dev, int value);
int battmngr_qtiops_set_fg2_fastcharge(struct battmngr_device *battmg_dev, int value);
int battmngr_qtiops_get_fg1_fastcharge(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg1_temp(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_fg2_temp(struct battmngr_device *battmg_dev);
int battmngr_qtiops_set_fg_suspend(struct battmngr_device *battmg_dev, int value);
int battmngr_qtiops_set_term_cur(struct battmngr_device *battmg_dev, int value);
int battmngr_qtiops_get_batt_auth(struct battmngr_device *battmg_dev);
int battmngr_qtiops_get_chip_ok(struct battmngr_device *battmg_dev);
bool check_qti_ops(struct battmngr_device **battmg_dev);
int battmngr_noops_get_online(struct battmngr_device *battmg_dev);
int battmngr_noops_get_real_type(struct battmngr_device *battmg_dev);
int battmngr_noops_get_usb_type(struct battmngr_device *battmg_dev);
int battmngr_noops_get_input_curr_limit(struct battmngr_device *battmg_dev);
int battmngr_noops_get_power_max(struct battmngr_device *battmg_dev);
struct battmngr_device *check_nano_ops(void);
struct battmngr_device *battmngr_device_register(const char *name,
		struct device *parent, void *devdata,
		const struct battmngr_ops *ops,
		const struct battmngr_properties *props);
void battmngr_device_unregister(struct battmngr_device *adapter_dev);
struct battmngr_device *get_adapter_by_name(const char *name);

#endif /* __BATTMNGR_PLATFORM_CLASS_H */
