/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA fuel-gauge strategy class header reconstructed from
 * xiaomi-modules/mca/mca_strategy/strategy_fg/mca_strategy_fg_class.c and
 * verified against OS4.0.5.0 mca_strategy_fg_class.ko disassembly
 * (struct ops size 0x0e8).
 */
#ifndef _MCA_STRATEGY_FG_CLASS_H_
#define _MCA_STRATEGY_FG_CLASS_H_

#include <linux/types.h>

struct strategy_fg_class_ops {
	int (*strategy_fg_is_init_ok)(void *data); /* +0x000 */
	int (*strategy_fg_is_chip_ok)(void *data); /* +0x008 */
	int (*_os4_rsv_010)(void); /* +0x010 */
	int (*strategy_fg_get_rawsoc)(void *data, int *rawsoc); /* +0x018 */
	int (*strategy_fg_get_rsoc)(void *data, int *rsoc); /* +0x020 */
	int (*strategy_fg_get_soc)(void *data); /* +0x028 */
	int (*strategy_fg_get_temp)(void *data, int *temp); /* +0x030 */
	int (*_os4_rsv_038)(void); /* +0x038 */
	int (*strategy_fg_get_current)(void *data, int *curr); /* +0x040 */
	int (*strategy_fg_get_voltage)(void *data, int *volt); /* +0x048 */
	int (*strategy_fg_get_cycle)(void *data, int *cycle); /* +0x050 */
	int (*strategy_fg_get_recharge)(void *data, int *if_rechging); /* +0x058 */
	int (*strategy_fg_get_rm)(void *data, int *rm); /* +0x060 */
	int (*strategy_fg_get_voltage_mean)(void *data, int *vol_mean); /* +0x068 */
	int (*strategy_fg_get_soc_decimal_info)(void *data, int *soc_decimal, int *rate); /* +0x070 */
	bool (*strategy_fg_get_charging_done)(void *data); /* +0x078 */
	int (*strategy_fg_set_charging_done)(void *data, bool charging_done); /* +0x080 */
	int (*strategy_fg_get_model_name)(void *data, const char **model_name); /* +0x088 */
	int (*strategy_fg_set_fastcharge)(void *data, bool en); /* +0x090 */
	int (*strategy_fg_get_fastcharge)(void *data); /* +0x098 */
	int (*strategy_fg_get_authentic)(void *data, bool *authentic); /* +0x0a0 */
	int (*_os4_rsv_0a8)(void); /* +0x0a8 */
	int (*strategy_fg_get_dc)(void *data, int *dc); /* +0x0b0 */
	int (*strategy_fg_get_fcc)(void *data, int *fcc); /* +0x0b8 */
	int (*strategy_fg_get_health)(void *data, int *health); /* +0x0c0 */
	int (*strategy_fg_get_high_temp_vterm)(void *data); /* +0x0c8 */
	int (*_os4_rsv_0d0)(void); /* +0x0d0: get_batt_ctr_sts */
	int (*_os4_rsv_0d8)(void); /* +0x0d8: get_final_iterm */
	int (*_os4_rsv_0e0)(void); /* +0x0e0: get_keep_btb_online_flag */
};

struct strategy_fg_class_info {
	struct strategy_fg_class_ops *ops;
	void *data;
};

struct strategy_fg_class_strict_ops {
	int (*strategy_fg_get_temp_strict)(void *data, int *temp);
	int (*strategy_fg_get_voltage_strict)(void *data, int *volt);
	int (*strategy_fg_get_fastcharge_strict)(void *data);
};

int strategy_class_fg_ops_register(void *data, struct strategy_fg_class_ops *ops);
int strategy_class_fg_strict_ops_register(void *data,
	const struct strategy_fg_class_strict_ops *ops);
int strategy_class_fg_ops_get_temperature_strict(int *temp);
int strategy_class_fg_ops_get_voltage_strict(int *volt);
int strategy_class_fg_get_fastcharge_strict(void);
int strategy_class_fg_ops_is_init_ok(void);
int strategy_class_fg_ops_get_rawsoc(int *rawsoc);
int strategy_class_fg_ops_get_rsoc(int *rsoc);
int strategy_class_fg_ops_get_soc(void);
int strategy_class_fg_ops_get_temperature(int *temp);
int strategy_class_fg_ops_get_current(int *curr);
int strategy_class_fg_ops_get_voltage(int *volt);
int strategy_class_fg_ops_get_cyclecount(int *cycle);
int strategy_class_fg_ops_get_recharge(int *if_rechging);
int strategy_class_fg_get_voltage_mean(int *vol_mean);
int strategy_class_fg_ops_get_soc_decimal(int *soc_decimal, int *rate);
bool strategy_class_fg_ops_get_charging_done(void);
int strategy_class_fg_ops_set_charging_done(bool charging_done);
int strategy_class_fg_get_model_name(const char **model_name);
int strategy_class_fg_set_fastcharge(bool en);
int strategy_class_fg_get_fastcharge(void);
int strategy_class_fg_get_authentic(bool *authentic);
int strategy_class_fg_get_dc(int *dc);
int strategy_class_fg_get_rm(int *rm);
int strategy_class_fg_get_fcc(int *fcc);
int strategy_class_fg_is_chip_ok(void);
int strategy_class_fg_get_health(int *health);
int strategy_class_fg_get_high_temp_vterm(void);

#endif /* _MCA_STRATEGY_FG_CLASS_H_ */
