/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA fuel-gauge IC ops header reconstructed from
 * xiaomi-modules/mca/mca_platform/mca_platform_fg_ic_ops.c and verified
 * against OS4.0.5.0 mca_platform_fg_ic_ops.ko disassembly
 * (FG_IC_MAX=2, struct size 0x230).
 */
#ifndef _MCA_PLATFORM_FG_IC_OPS_H_
#define _MCA_PLATFORM_FG_IC_OPS_H_

#include <linux/types.h>

enum fg_ic_role {
	FG_IC_BASE = 0,
	FG_IC_MASTER = 0,
	FG_IC_SLAVE = 1,
	FG_IC_FLIP = 1,
	FG_IC_MAX = 2,
	FG_SITE_MAX = 2,
};

enum fg_ic_sysfs_prop {
	FG_IC_PROP_CHIP_OK,
	FG_IC_PROP_VOL,
	FG_IC_PROP_MAX_CELL_VOLTAGE,
	FG_IC_PROP_CELL_VOLTAGE1,
	FG_IC_PROP_CELL_VOLTAGE2,
	FG_IC_PROP_CURRENT,
	FG_IC_PROP_RSOC,
	FG_IC_PROP_TEMP,
	FG_IC_PROP_CYCLE,
	FG_IC_PROP_QMAX,
	FG_IC_PROP_RM,
	FG_IC_PROP_FCC,
	FG_IC_PROP_SOH,
	FG_IC_PROP_FCC_SOH,
	FG_IC_PROP_FAST_CHARGE,
	FG_IC_PROP_RESISTANCE_ID,
	FG_IC_PROP_TSIM,
	FG_IC_PROP_TAMBIENT,
	FG_IC_PROP_TREMQ,
	FG_IC_PROP_TFULLCHGQ,
	FG_IC_PROP_AVERAGE_CURRENT,
	FG_IC_PROP_SEAL,
	FG_IC_PROP_DF_CHECK,
	FG_IC_PROP_VENDOR_ID,
	FG_IC_PROP_PACK_VENDOR_ID,
	FG_IC_PROP_CELL_VENDOR_ID,
	FG_IC_PROP_EEPROM_VERSION,
	FG_IC_PROP_DESIGN_CAPACITY,
	FG_IC_PROP_CALC_RVALUE,
	FG_IC_PROP_AGED_FLAG,
	FG_IC_PROP_UI_SOH,
	FG_IC_PROP_BATT_SN,
	FG_IC_PROP_MANUFACTURING_DATE,
	FG_IC_PROP_FIRST_USAGE_DATE,
	FG_IC_PROP_FAKE_FIRST_USAGE_DATE,
	FG_IC_PROP_SOH_NEW,
	FG_IC_PROP_DOD_COUNT,
	FG_IC_PROP_COUNT_LEVEL1,
	FG_IC_PROP_COUNT_LEVEL2,
	FG_IC_PROP_COUNT_LEVEL3,
	FG_IC_PROP_COUNT_LOWTEMP,
	FG_IC_PROP_CUTOFF_VOL,
	FG_IC_PROP_DEVICE_NAME,
	FG_IC_PROP_MAX_TEMP_OCCUR_TIME,
	FG_IC_PROP_RUN_TIME,
	FG_IC_PROP_MAX_TEMP_TIME,
	FG_IC_PROP_TOTAL_FW_RUN_TIME,
	FG_IC_PROP_TEMP_MAX,
	FG_IC_PROP_TIME_HT,
	FG_IC_PROP_TIME_OT,
	FG_IC_PROP_OVER_PEAK_FLAG,
	FG_IC_PROP_MONITOR_ISC,
	FG_IC_PROP_MONITOR_SOA,
	FG_IC_PROP_CURRENT_DEVIATION,
	FG_IC_PROP_POWER_DEVIATION,
	FG_IC_PROP_AVERAGE_TEMPERATURE,
	FG_IC_PROP_START_LEARNING,
	FG_IC_PROP_STOP_LEARNING,
	FG_IC_PROP_ACTUAL_POWER,
	FG_IC_PROP_LEARNING_POWER,
	FG_IC_PROP_LEARNING_POWER_DEV,
	FG_IC_PROP_LEARNING_TIME_DEV,
	FG_IC_PROP_CONSTANT_POWER,
	FG_IC_PROP_REMAINING_TIME,
	FG_IC_PROP_REFERANCE_POWER,
	FG_IC_PROP_NVT_REFERANCE_POWER,
	FG_IC_PROP_REFERANCE_CURRENT,
	FG_IC_PROP_START_LEARNING_B,
	FG_IC_PROP_STOP_LEARNING_B,
	FG_IC_PROP_LEARNING_POWER_B,
	FG_IC_PROP_ACTUAL_POWER_B,
	FG_IC_PROP_LEARNING_POWER_DEV_B,
	FG_IC_PROP_REL_SOH,
	FG_IC_PROP_REL_SOH_CYCLECOUNT,
	FG_IC_PROP_EIS_SOH,
	FG_IC_PROP_EIS_SOH_CYCLECOUNT,
	FG_IC_PROP_QMAX_CYCLECOUNT,
	FG_IC_PROP_BATT_USE_ENVIRRONMENT,
	FG_IC_PROP_MAX_LIFE_VOL,
	FG_IC_PROP_MIN_LIFE_VOL,
	FG_IC_PROP_MAX_LIFE_TEMP,
	FG_IC_PROP_MIN_LIFE_TEMP,
	FG_IC_PROP_OVER_VOL_DURATION,
	FG_IC_PROP_FC,
	FG_IC_PROP_CO_MOS,
	FG_IC_PROP_CHG_FET,
	FG_IC_PROP_CELL_SREMC1,
	FG_IC_PROP_CELL_SREMC2,
	FG_IC_PROP_CELL_SFCC1,
	FG_IC_PROP_CELL_SFCC2,
	FG_IC_PROP_CELL_QMAX1,
	FG_IC_PROP_CELL_QMAX2,
	FG_IC_PROP_AVERCURRENT,
};

struct fuelguage_ic_ops {
	int (*fg_ic_probe_ok)(void *data, bool *ok); /* +0x000 */
	int (*fg_ic_get_batt_info)(void *data, void *info); /* +0x008 */
	int (*fg_ic_get_soc)(void *data); /* +0x010 */
	int (*fg_ic_get_rsoc)(void *data, int *rsoc); /* +0x018 */
	int (*fg_ic_get_curr)(void *data, int *curr); /* +0x020 */
	int (*fg_ic_get_volt)(void *data, int *volt); /* +0x028 */
	int (*fg_ic_get_max_cell_volt)(void *data, int *max_volt); /* +0x030 */
	int (*fg_ic_set_temp)(void *data, int temp); /* +0x038 */
	int (*fg_ic_get_temp)(void *data, int *temp); /* +0x040 */
	int (*_os4_rsv_048)(void); /* +0x048 */
	int (*fg_ic_set_iterm)(void *data, int curr); /* +0x050 */
	int (*fg_ic_get_charge_status)(void *data); /* +0x058 */
	int (*fg_ic_get_rm)(void *data, int *rm); /* +0x060 */
	int (*fg_ic_get_fastcharge)(void *data, int *ffc); /* +0x068 */
	int (*fg_ic_set_fastcharge)(void *data, bool en); /* +0x070 */
	int (*fg_ic_get_soc_decimal)(void *data); /* +0x078 */
	int (*fg_ic_get_chg_vol)(void *data, int *volt); /* +0x080 */
	int (*fg_ic_get_chip_ok)(void *data, int *ok); /* +0x088 */
	int (*fg_ic_get_cyclecount)(void *data, int *cc); /* +0x090 */
	int (*fg_ic_get_chg_voltage)(void *data); /* +0x098 */
	int (*_os4_rsv_0a0)(void); /* +0x0a0 */
	int (*fg_ic_get_tte)(void *data, int *tte); /* +0x0a8 */
	int (*fg_ic_get_ttf)(void *data, int *ttf); /* +0x0b0 */
	int (*fg_ic_get_fcc)(void *data, int *fcc); /* +0x0b8 */
	int (*fg_ic_get_full_design)(void *data, int *dc); /* +0x0c0 */
	int (*fg_ic_get_decimal_rate)(void *data, int *rate); /* +0x0c8 */
	int (*fg_ic_get_decimal)(void *data, int *decimal); /* +0x0d0 */
	int (*fg_ic_get_soh)(void *data, int *soh); /* +0x0d8 */
	int (*fg_ic_get_temp_max)(void *data, int *temp_max); /* +0x0e0 */
	int (*fg_ic_get_time_ot)(void *data, int *time_ot); /* +0x0e8 */
	int (*fg_ic_get_batt_cell_info)(void *data, const char **name); /* +0x0f0 */
	int (*fg_ic_set_verify_digest)(void *data, char *buf); /* +0x0f8 */
	int (*fg_ic_get_verify_digest)(void *data, char *buf); /* +0x100 */
	int (*fg_ic_set_authentic)(void *data, int value); /* +0x108 */
	int (*fg_ic_get_authentic)(void *data, int *value); /* +0x110 */
	int (*fg_ic_get_error_state)(void *data, bool *error); /* +0x118 */
	int (*fg_ic_get_cutoff_voltage)(void *data, int *volt); /* +0x120 */
	int (*fg_ic_set_cutoff_voltage)(void *data, int value); /* +0x128 */
	int (*fg_ic_get_dod_count)(void *data); /* +0x130 */
	int (*_os4_rsv_138)(void); /* +0x138 */
	int (*fg_ic_get_count_level1)(void *data, int *count); /* +0x140 */
	int (*fg_ic_get_count_level2)(void *data, int *count); /* +0x148 */
	int (*fg_ic_get_count_level3)(void *data, int *count); /* +0x150 */
	int (*_os4_rsv_158)(void); /* +0x158 */
	int (*_os4_rsv_160)(void); /* +0x160 */
	int (*fg_ic_get_count_lowtemp)(void *data, int *count); /* +0x168 */
	int (*fg_ic_set_clear_count_data)(void *data); /* +0x170 */
	int (*fg_ic_get_adapt_power)(void *data, int *adapt_power); /* +0x178 */
	int (*fg_ic_get_aged_flag)(void *data, int *flag); /* +0x180 */
	int (*fg_ic_get_isc_alert_level)(void *data, int *level); /* +0x188 */
	int (*fg_ic_get_soa_alert_level)(void *data, int *level); /* +0x190 */
	int (*fg_ic_get_raw_soc)(void *data, int *raw_soc); /* +0x198 */
	void (*fg_ic_update_fw)(void *data); /* +0x1a0 */
	int (*fg_ic_get_device_name)(void *data, const char **name); /* +0x1a8 */
	int (*fg_ic_get_temp_min)(void *data, int *temp_min); /* +0x1b0 */
	void (*fg_ic_set_force_report_full)(void *data); /* +0x1b8 */
	int (*fg_ic_get_fc)(void *data, bool *fc); /* +0x1c0 */
	int (*fg_ic_set_co)(void *data, bool value); /* +0x1c8 */
	int (*fg_ic_get_calibration_ffc_iterm)(void *data, int *iterm); /* +0x1d0 */
	int (*fg_ic_get_real_supplement_energy)(void *data, int *supplement_energy); /* +0x1d8 */
	int (*fg_ic_get_calibration_charge_energy)(void *data, int *charge_energy); /* +0x1e0 */
	void (*fg_ic_fl4p0_enable_check)(void *data); /* +0x1e8 */
	int (*fg_ic_set_co_mos)(void *data, bool en); /* +0x1f0 */
	int (*fg_ic_get_co_status)(void *data); /* +0x1f8 */
	int (*fg_ic_get_chg_fet_status)(void *data); /* +0x200 */
	void (*fg_ic_get_ui_soh)(void *data, int *ui_soh); /* +0x208 */
	unsigned long (*fg_ic_get_calc_rvalue)(void *data); /* +0x210 */
	int (*_os4_rsv_218)(void); /* +0x218: get_batt_abnormal_info */
	int (*_os4_rsv_220)(void); /* +0x220: get_batt_qmax */
	int (*_os4_rsv_228)(void); /* +0x228: get_fcc_default */
};

int platform_fg_ic_ops_register(unsigned int ic_role, void *data, struct fuelguage_ic_ops *platform_fg_ops);
int platform_fg_ops_probe_ok(unsigned int ic_role, bool *ok);
int platform_fg_ops_get_batt_info(unsigned int ic_role, void *info);
int platform_fg_ops_get_soc(unsigned int ic_role);
int platform_fg_ops_get_rsoc(unsigned int ic_role, int *rsoc);
int platform_fg_ops_get_curr(unsigned int ic_role, int *curr);
int platform_fg_ops_set_verify_digest(unsigned int ic_role, char *buf);
int platform_fg_ops_get_verify_digest(unsigned int ic_role, char *buf);
int platform_fg_ops_set_authentic(unsigned int ic_role, int value);
int platform_fg_ops_get_authentic(unsigned int ic_role, int *value);
int platform_fg_ops_get_error_state(unsigned int ic_role, bool *error);
int platform_fg_ops_get_volt(unsigned int ic_role, int *volt);
int platform_fg_ops_get_max_cell_volt(unsigned int ic_role, int *max_volt);
int platform_fg_ops_set_temp(unsigned int ic_role, int temp);
int platform_fg_ops_get_temp(unsigned int ic_role, int *temp);
int platform_fg_ops_set_iterm(unsigned int ic_role, int curr);
int platform_fg_ops_get_charge_status(unsigned int ic_role);
int platform_fg_ops_get_rm(unsigned int ic_role, int *rm);
int platform_fg_ops_get_isc_alert_level(unsigned int ic_role, int *level);
int platform_fg_ops_get_soa_alert_level(unsigned int ic_role, int *level);
int platform_fg_ops_get_fastcharge(unsigned int ic_role, int *ffc);
int platform_fg_ops_set_fastcharge(unsigned int ic_role, bool en);
int platform_fg_ops_get_soc_decimal(unsigned int ic_role);
int platform_fg_ops_get_chg_vol(unsigned int ic_role, int *volt);
int platform_fg_ops_get_chip_ok(unsigned int ic_role, int *ok);
int platform_fg_ops_get_cyclecount(unsigned int ic_role, int *cc);
int platform_fg_ops_get_chg_voltage(unsigned int ic_role);
int platform_fg_ops_get_tte(unsigned int ic_role, int *tte);
int platform_fg_ops_get_ttf(unsigned int ic_role, int *ttf);
int platform_fg_ops_get_fcc(unsigned int ic_role, int *fcc);
int platform_fg_ops_get_full_design(unsigned int ic_role, int *dc);
int platform_fg_ops_get_decimal_rate(unsigned int ic_role, int *rate);
int platform_fg_ops_get_decimal(unsigned int ic_role, int *decimal);
int platform_fg_ops_get_soh(unsigned int ic_role, int *soh);
int platform_fg_ops_get_temp_max(unsigned int ic_role, int *temp_max);
int platform_fg_ops_get_time_ot(unsigned int ic_role, int *time_ot);
int platform_fg_ops_get_batt_cell_info(unsigned int ic_role, const char **name);
int platform_fg_ops_get_cutoff_voltage(unsigned int ic_role, int *volt);
int platform_fg_ops_set_cutoff_voltage(unsigned int ic_role, int value);
int platform_fg_ops_get_dod_count(unsigned int ic_role);
int platform_fg_ops_get_count_level1(unsigned int ic_role, int *count);
int platform_fg_ops_get_count_level2(unsigned int ic_role, int *count);
int platform_fg_ops_get_count_level3(unsigned int ic_role, int *count);
int platform_fg_ops_get_count_lowtemp(unsigned int ic_role, int *count);
int platform_fg_ops_set_clear_count_data(unsigned int ic_role);
int platform_fg_ops_get_adapt_power(unsigned int ic_role, int *adapt_power);
int platform_fg_ops_get_aged_flag(unsigned int ic_role, int *flag);
int platform_fg_ops_get_raw_soc(unsigned int ic_role, int *raw_soc);
int platform_fg_ops_get_real_supplement_energy(unsigned int ic_role, int *supplement_energy);
int platform_fg_ops_get_calibration_ffc_iterm(unsigned int ic_role, int *iterm);
int platform_fg_ops_get_calibration_charge_energy(unsigned int ic_role, int *charge_energy);
void platform_fg_ops_fl4p0_enable_check(unsigned int ic_role);
void platform_fg_ops_update_fw(unsigned int ic_role);
int platform_fg_ops_get_device_name(unsigned int ic_role, const char **name);
int platform_fg_ops_get_temp_min(unsigned int ic_role, int *temp_min);
void platform_fg_ops_set_force_report_full(unsigned int ic_role);
int platform_fg_ops_get_fc(unsigned int ic_role, bool *fc);
int platform_fg_ops_set_co(unsigned int ic_role, bool value);
int platform_fg_ops_set_co_mos(unsigned int ic_role, bool en);
int platform_fg_ops_get_co_status(unsigned int ic_role);
int platform_fg_ops_get_chg_fet_status(unsigned int ic_role);
void platform_fg_ops_get_ui_soh(unsigned int ic_role, int *ui_soh);
unsigned long platform_fg_ops_get_calc_rvalue(unsigned int ic_role);

struct fuelguage_ic_strict_ops {
	int (*fg_ic_get_volt_strict)(void *data, int *volt);
	int (*fg_ic_get_temp_strict)(void *data, int *temp);
	int (*fg_ic_get_fastcharge_strict)(void *data, int *ffc);
};

int platform_fg_ic_strict_ops_register(unsigned int ic_role, void *data,
	const struct fuelguage_ic_strict_ops *ops);
int platform_fg_ops_get_volt_strict(unsigned int ic_role, int *volt);
int platform_fg_ops_get_temp_strict(unsigned int ic_role, int *temp);
int platform_fg_ops_get_fastcharge_strict(unsigned int ic_role, int *ffc);

#endif /* _MCA_PLATFORM_FG_IC_OPS_H_ */
