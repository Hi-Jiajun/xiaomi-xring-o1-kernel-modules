/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA adapter protocol class header reconstructed from
 * xiaomi-modules/mca/mca_protocol/mca_protocol_class.c and OS4 disassembly
 * (ADAPTER_PROTOCOL_MAX=6, ops offsets 0x00..0x58).
 */
#ifndef _MCA_PROTOCOL_CLASS_H_
#define _MCA_PROTOCOL_CLASS_H_

#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/types.h>

enum adapter_protocol_type {
	ADAPTER_PROTOCOL_BEGIN = 0,
	ADAPTER_PROTOCOL_PD = 0,
	ADAPTER_PROTOCOL_PPS = 1,
	ADAPTER_PROTOCOL_QC = 3,
	ADAPTER_PROTOCOL_BC12 = 5,
	ADAPTER_PROTOCOL_MAX = 6,
};

enum xm_charger_type {
	XM_CHARGER_TYPE_UNKNOW = 0,
	XM_CHARGER_TYPE_SDP = 1,
	XM_CHARGER_TYPE_CDP = 2,
	XM_CHARGER_TYPE_DCP = 3,
	XM_CHARGER_TYPE_FLOAT = 4,
	XM_CHARGER_TYPE_HVDCP2 = 5,
	XM_CHARGER_TYPE_HVDCP3 = 6,
	XM_CHARGER_TYPE_HVDCP3_B = 7,
	XM_CHARGER_TYPE_HVDCP3P5 = 8,
	XM_CHARGER_TYPE_TYPEC = 9,
	XM_CHARGER_TYPE_PD = 10,
	XM_CHARGER_TYPE_PPS = 11,
	XM_CHARGER_TYPE_PD_VERIFY = 12,
	XM_CHARGER_TYPE_UFCS = 13,
	XM_CHARGER_TYPE_ACA = 14,
	XM_CHARGER_TYPE_OCP = 15,
	XM_CHARGER_TYPE_POGO = 16,
};

#define ADAPTER_CAP_MAX_NR		7
#define ADAPTER_POWER_CAP_MAX_NUM	ADAPTER_CAP_MAX_NR

enum adp_icon_type {
	ADP_ICON_TYPE_NORMAL = 0,
	ADP_ICON_TYPE_FAST = 1,
	ADP_ICON_TYPE_FLASH = 2,
	ADP_ICON_TYPE_TURBO = 3,
	ADP_ICON_TYPE_SUPER = 4,
};

/*
 * Unified adapter_power_cap (sizeof == 0xd0 == 208 bytes).
 * Field offsets and types verified by disassembly of OS4.0.5.0 stock
 * mca_protocol_pd_class.ko, ex_pd_protocol.ko, mca_strategy_quickchg.ko,
 * and mca_strategy_buckchg.ko, and exact gendwarfksyms --stable CRC match:
 *   protocol_class_pd_get_cap            = 0xd78b83c4
 *   protocol_class_get_adapter_power_cap = 0x81224d68
 */
struct adapter_power_cap {
	int min_current;
	int max_current;
	int min_voltage;
	int max_voltage;
	int max_power;
	uint8_t selected_cap_idx;
	uint8_t nr;
	uint8_t pdp;
	uint8_t pwr_limit[ADAPTER_CAP_MAX_NR];
	int max_mv[ADAPTER_CAP_MAX_NR];
	int min_mv[ADAPTER_CAP_MAX_NR];
	int ma[ADAPTER_CAP_MAX_NR];
	int maxwatt[ADAPTER_CAP_MAX_NR];
	int minwatt[ADAPTER_CAP_MAX_NR];
	uint8_t type[ADAPTER_CAP_MAX_NR];
	int info[ADAPTER_CAP_MAX_NR];
};

struct adapter_power_cap_info {
	int nums;
	struct adapter_power_cap cap[ADAPTER_CAP_MAX_NR];
};

struct adapter_vendor_info {
	unsigned int svid;
	unsigned int id;
	unsigned int fw_ver;
	unsigned int hw_ver;
};

struct adapter_power_curve {
	int nums;
	int volt[ADAPTER_POWER_CAP_MAX_NUM];
	int curr[ADAPTER_POWER_CAP_MAX_NUM];
};

struct adapter_protocol_class_ops {
	int (*adapter_det_en)(void *data, int en);
	int (*set_adapter_verified)(void *data, int verified);
	int (*get_adapter_verified)(void *data, int *verified);
	int (*get_adapter_type)(void *data, unsigned int *value);
	int (*get_adapter_max_power)(void *data, unsigned int *max_power);
	int (*get_adapter_pwr_cap)(void *data, struct adapter_power_cap_info *cap);
	int (*set_adapter_volt_and_curr)(void *data, int volt, int curr);
	int (*get_adapter_volt_and_curr)(void *data, int *volt, int *curr);
	int (*get_adapter_pps_ptf)(void *data, int *pps_ptf);
	int (*get_adapter_info)(void *data, struct adapter_vendor_info *info);
	int (*get_adapter_power_curve)(void *data, struct adapter_power_curve *pwr_curve);
	int (*adapter_bc12_det_done)(void *data, bool *value);
};

int protocol_class_register_ops(unsigned int protocol,
	struct adapter_protocol_class_ops *ops, void *data);
int protocol_class_set_adapter_verified(unsigned int protocol, int verified);
int protocol_class_get_adapter_verified(unsigned int protocol, int *verified);
int protocol_class_get_adapter_max_power(unsigned int protocol, unsigned int *max_power);
int protocol_class_det_adapter_type(unsigned int protocol, int en);
int protocol_class_get_adapter_type(unsigned int protocol, unsigned int *value);
int protocol_class_get_bc12_adapter_detect_done(unsigned int protocol, bool *value);
int protocol_class_get_adapter_power_cap(unsigned int protocol, struct adapter_power_cap_info *cap);
int protocol_class_set_adapter_volt_and_curr(unsigned int protocol, int volt, int curr);
int protocol_class_get_adapter_volt_and_curr(unsigned int protocol, int *volt, int *curr);
int protocol_class_get_adapter_pps_ptf(unsigned int protocol, int *pps_ptf);
int protocol_class_get_adapter_info(unsigned int protocol, struct adapter_vendor_info *info);
int protocol_class_get_adapter_power_curve(unsigned int protocol, struct adapter_power_curve *pwr_curve);

#endif /* _MCA_PROTOCOL_CLASS_H_ */
