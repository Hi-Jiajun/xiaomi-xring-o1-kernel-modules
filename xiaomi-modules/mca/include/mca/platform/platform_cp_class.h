/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA charge-pump class header reconstructed from
 * xiaomi-modules/mca/mca_platform/mca_platform_cp_class.c and verified
 * against OS4.0.5.0 mca_platform_cp_class.ko disassembly
 * (CP_ROLE_MAX=3, struct size 0x178).
 */
#ifndef _MCA_PLATFORM_CP_CLASS_H_
#define _MCA_PLATFORM_CP_CLASS_H_

#include <linux/types.h>

enum cp_role_type {
	CP_ROLE_MASTER = 0,
	CP_ROLE_SLAVE = 1,
	CP_ROLE_THIRD = 2,
	CP_ROLE_MAX = 3,
};

enum cp_present_stat {
	VOUT_OK_REV_STAT = 0,
	VOUT_OK_CHG_STAT = 1,
	VOUT_INSERT_STAT = 2,
	VBUS_PRESENT_STAT = 3,
	VWPC_PRESENT_STAT = 4,
	VUSB_PRESENT_STAT = 5,
};

enum cp_pmid_error_stat {
	CP_PMID_ERROR_OK = 0,
	CP_PMID_ERROR_LOW = 1,
	CP_PMID_ERROR_HIGH = 2,
};

/* Verified against OS4.0.5.0 sc8577.ko sc8577_set_operation_mode (1, 2, 6) */
enum cp_operation_mode {
	CP_MODE_FORWARD_4_1 = 0,
	CP_MODE_FORWARD_2_1 = 1,
	CP_MODE_FORWARD_1_1 = 2,
	CP_MODE_REVERSE_1_4 = 4,
	CP_MODE_REVERSE_1_2 = 5,
	CP_MODE_REVERSE_1_1 = 6,
};

enum cp_ovpgate_check_type {
	OTG_TYPE = 0,
	REVCHG_TYPE = 1,
};

struct platform_class_cp_ops {
	int (*cp_set_enable)(bool en, void *data); /* +0x000 */
	int (*cp_get_enabled)(bool *en, void *data); /* +0x008 */
	int (*cp_set_present)(bool present, void *data); /* +0x010 */
	int (*cp_get_present)(bool *present, void *data); /* +0x018 */
	int (*cp_get_vbus_present)(bool *present, void *data); /* +0x020 */
	int (*cp_get_battery_voltage)(int *vbat, void *data); /* +0x028 */
	int (*cp_get_battery_current)(int *ibat, void *data); /* +0x030 */
	int (*cp_get_battery_temperature)(int *tbat, void *data); /* +0x038 */
	int (*cp_get_battery_present)(bool *present, void *data); /* +0x040 */
	int (*cp_get_bus_voltage)(int *vbus, void *data); /* +0x048 */
	int (*cp_get_bus_current)(int *ibus, void *data); /* +0x050 */
	int (*cp_get_bus_temperature)(int *tbus, void *data); /* +0x058 */
	int (*cp_get_die_temperature)(int *tdie, void *data); /* +0x060 */
	int (*cp_get_alarm_status)(int *alarm_status, void *data); /* +0x068 */
	int (*cp_get_fault_status)(int *fault_status, void *data); /* +0x070 */
	int (*cp_get_bus_error_status)(int *error_status, void *data); /* +0x078 */
	int (*cp_get_reg_status)(int *reg_status, void *data); /* +0x080 */
	int (*cp_enable_wpcgate)(bool en, void *data); /* +0x088 */
	int (*cp_enable_ovpgate)(bool en, void *data); /* +0x090 */
	int (*cp_enable_ovpgate_with_check)(int type_temp, bool en, void *data); /* +0x098 */
	int (*cp_get_ovpgate_status)(bool *en, void *data); /* +0x0a0 */
	int (*cp_get_usb_voltage)(int *vusb, void *data); /* +0x0a8 */
	int (*cp_set_mode)(int mode, void *data); /* +0x0b0 */
	int (*cp_set_default_mode)(void *data); /* +0x0b8 */
	int (*cp_get_mode)(int *mode, void *data); /* +0x0c0 */
	int (*cp_device_init)(int value, void *data); /* +0x0c8 */
	int (*cp_enable_adc)(bool en, void *data); /* +0x0d0 */
	int (*cp_get_bypass_support)(bool *status, void *data); /* +0x0d8 */
	int (*cp_dump_register)(void *data); /* +0x0e0 */
	int (*cp_get_chip_vendor)(int *chip_vendor, void *data); /* +0x0e8 */
	int (*cp_enable_acdrv_manual)(bool en, void *data); /* +0x0f0 */
	int (*cp_get_int_stat)(int channel, bool *result, void *data); /* +0x0f8 */
	int (*cp_get_errorhl_stat)(int *stat, void *data); /* +0x100 */
	int (*cp_enable_busucp)(bool en, void *data); /* +0x108 */
	int (*cp_set_fsw)(int fsw, void *data); /* +0x110 */
	int (*cp_set_default_fsw)(void *data); /* +0x118 */
	int (*cp_get_fsw)(int *fsw, void *data); /* +0x120 */
	int (*cp_get_fsw_step)(int *fsw_step, void *data); /* +0x128 */
	int (*cp_get_tdie)(int *tdie, void *data); /* +0x130 */
	int (*cp_set_qb)(bool en, void *data); /* +0x138 */
	int (*cp_set_pmid2outuvp_th)(int value, void *data); /* +0x140 */
	int (*cp_set_rcp)(bool en, void *data); /* +0x148 */
	int (*cp_check_iic_ok)(void *data); /* +0x150 */
	int (*cp_get_pogo_online)(int *online, void *data); /* +0x158 */
	int (*cp_set_pogo_plugin)(bool en, void *data); /* +0x160 */
	int (*cp_set_keyboard_plugin)(bool en, void *data); /* +0x168 */
	int (*cp_get_keyboard_plugin)(int *en, void *data); /* +0x170 */
};

int platform_class_cp_register_ops(unsigned int role, struct platform_class_cp_ops *ops, void *data);
int platform_class_cp_set_charging_enable(unsigned int role, bool en);
int platform_class_cp_get_charging_enabled(unsigned int role, bool *en);
int platform_class_cp_set_present(unsigned int role, bool present);
int platform_class_cp_get_vbus_present(unsigned int role, bool *present);
int platform_class_cp_get_present(unsigned int role, bool *present);
int platform_class_cp_get_battery_present(unsigned int role, bool *present);
int platform_class_cp_get_battery_voltage(unsigned int role, int *vbat);
int platform_class_cp_get_battery_current(unsigned int role, int *ibat);
int platform_class_cp_get_battery_temperature(unsigned int role, int *tbat);
int platform_class_cp_get_bus_voltage(unsigned int role, int *vbus);
int platform_class_cp_get_bus_current(unsigned int role, int *ibus);
int platform_class_cp_get_bus_temperature(unsigned int role, int *tbus);
int platform_class_cp_get_die_temperature(unsigned int role, int *tdie);
int platform_class_cp_get_alarm_status(unsigned int role, int *alarm_status);
int platform_class_cp_get_fault_status(unsigned int role, int *fault_status);
int platform_class_cp_get_bus_error_status(unsigned int role, int *error_status);
int platform_class_cp_get_reg_status(unsigned int role, int *reg_status);
int platform_class_cp_set_mode(unsigned int role, int mode);
int platform_class_cp_set_default_mode(unsigned int role);
int platform_class_cp_get_mode(unsigned int role, int *mode);
int platform_class_cp_device_init(unsigned int role, int value);
int platform_class_cp_enable_adc(unsigned int role, bool en);
int platform_class_cp_get_bypass_support(unsigned int role, bool *status);
int platform_class_cp_dump_register(unsigned int role);
int platform_class_cp_get_chip_vendor(unsigned int role, int *chip_vendor);
int platform_class_cp_get_int_stat(unsigned int role, int channel, bool *result);
int platform_class_cp_enable_acdrv_manual(unsigned int role, bool en);
int platform_class_cp_enable_wpcgate(unsigned int role, bool en);
int platform_class_cp_enable_ovpgate(unsigned int role, bool en);
int platform_class_cp_enable_ovpgate_with_check(unsigned int role, int type_temp, bool en);
int platform_class_cp_get_ovpgate_status(unsigned int role, bool *en);
int platform_class_cp_get_usb_voltage(unsigned int role, int *vusb);
int platform_class_cp_get_ibus_delta(int *val);
int platform_class_cp_get_ibus_total(int *val);
int platform_class_cp_get_errorhl_stat(unsigned int role, int *stat);
int platform_class_cp_enable_busucp(unsigned int role, bool en);
int platform_class_cp_set_fsw(unsigned int role, int fsw);
extern int platform_class_cp_set_default_fsw(unsigned int role);
int platform_class_cp_get_fsw(unsigned int role, int *fsw);
int platform_class_cp_get_fsw_step(unsigned int role, int *fsw_step);
int platform_class_cp_get_tdie(unsigned int role, int *tdie);
int platform_class_cp_set_qb(unsigned int role, bool en);
int platform_class_cp_set_rcp(unsigned int role, bool en);
int platform_class_cp_check_iic_check(unsigned int role);
int platform_class_cp_set_pmid2outuvp_th(unsigned int role, int value);

int platform_class_cp_get_pogo_online(unsigned int role, int *online);
int platform_class_cp_set_pogo_plugin(unsigned int role, bool en);
int platform_class_cp_set_keyboard_plugin(unsigned int role, bool en);
int platform_class_cp_get_keyboard_plugin(unsigned int role, int *en);

#endif /* _MCA_PLATFORM_CP_CLASS_H_ */
