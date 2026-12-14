/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA buck charger class header reconstructed from
 * xiaomi-modules/mca/mca_platform/mca_platform_buckchg_class.c and verified
 * against OS4.0.5.0 mca_platform_buckchg_class.ko disassembly
 * (MAX_BUCK_CHARGER=2, struct size 0x2b8).
 */
#ifndef _MCA_PLATFORM_BUCKCHG_CLASS_H_
#define _MCA_PLATFORM_BUCKCHG_CLASS_H_

#include <linux/types.h>

enum buck_charger_role {
	MAIN_BUCK_CHARGER = 0,
	AUX_BUCK_CHARGER = 1,
	MAX_BUCK_CHARGER = 2,
};

#include <linux/notifier.h>

enum mca_batt_chgr_status {
	MCA_BATT_CHGR_STATUS_INHIBIT = 0,
	MCA_BATT_CHGR_STATUS_TRICKLE = 1,
	MCA_BATT_CHGR_STATUS_PRECHARGE = 2,
	MCA_BATT_CHGR_STATUS_FULLON = 3,
	MCA_BATT_CHGR_STATUS_TAPER = 4,
	MCA_BATT_CHGR_STATUS_TERMINATION = 5,
	MCA_BATT_CHGR_STATUS_PAUSE = 6,
	MCA_BATT_CHGR_STATUS_CHARGING_DISABLED = 7,
	MCA_BATT_CHGR_STATUS_FAST_LINEAR = 8,
	MCA_BATT_CHGR_STATUS_INVALID = 9,
};

int subpmic_dev_notify(int event, bool plug_status);
int register_subpmic_device_notifier(struct notifier_block *nb);
int unregister_subpmic_device_notifier(struct notifier_block *nb);

struct platform_class_buckchg_ops {
	int (*enable_hvdcp)(void *data, int en); /* +0x000 */
	int (*get_online)(void *data, int *online); /* +0x008 */
	int (*is_charge_done)(void *data, bool *charge_done); /* +0x010 */
	int (*get_hiz_status)(void *data, int *hz); /* +0x018 */
	int (*get_input_volt_lmt)(void *data, int *mV); /* +0x020 */
	int (*get_input_curr_lmt)(void *data, int *mA); /* +0x028 */
	int (*get_bus_curr)(void *data, int *bus_curr); /* +0x030 */
	int (*get_bus_volt)(void *data, int *bus_volt); /* +0x038 */
	int (*get_usb_sns_volt)(void *data, int *bus_volt); /* +0x040 */
	int (*get_ac_volt)(void *data, int *mV); /* +0x048 */
	int (*get_batt_volt_sns)(void *data, int *sns); /* +0x050 */
	int (*get_batt_volt)(void *data, int *mV); /* +0x058 */
	int (*get_batt_curr)(void *data, int *mA); /* +0x060 */
	int (*get_sys_volt)(void *data, int *vsys_min); /* +0x068 */
	int (*get_bus_tsns)(void *data, int *sns); /* +0x070 */
	int (*get_batt_tsns)(void *data, int *sns); /* +0x078 */
	int (*get_die_temp)(void *data, int *temp); /* +0x080 */
	int (*get_batt_id)(void *data, int *id); /* +0x088 */
	int (*get_chg_status)(void *data, int *chg_status); /* +0x090 */
	int (*get_chg_type)(void *data, int *chg_type); /* +0x098 */
	int (*_os4_rsv_0a0)(void); /* +0x0a0 */
	int (*get_term_curr)(void *data, int *term_curr); /* +0x0a8 */
	int (*get_term_volt)(void *data, int *term_volt); /* +0x0b0 */
	int (*get_wls_curr)(void *data, int *wls_curr); /* +0x0b8 */
	int (*set_hiz)(void *data, bool en); /* +0x0c0 */
	int (*set_wls_hiz)(void *data, bool en); /* +0x0c8 */
	int (*set_input_curr_lmt)(void *data, int ma); /* +0x0d0 */
	int (*_os4_rsv_0d8)(void); /* +0x0d8 */
	int (*set_wls_input_curr_lmt)(void *data, int ma); /* +0x0e0 */
	int (*set_input_volt_lmt)(void *data, int mv); /* +0x0e8 */
	int (*set_ichg)(void *data, int ma); /* +0x0f0 */
	int (*set_chg)(void *data, bool en); /* +0x0f8 */
	int (*set_buck_fsw)(void *data, int mv); /* +0x100 */
	int (*_os4_rsv_108)(void); /* +0x108 */
	int (*set_otg_curr)(void *data, int ma); /* +0x110 */
	int (*set_otg_volt)(void *data, int mv); /* +0x118 */
	int (*set_term)(void *data, bool en); /* +0x120 */
	int (*set_term_curr)(void *data, int ma); /* +0x128 */
	int (*set_term_volt)(void *data, int mv); /* +0x130 */
	int (*adc_enable)(void *data, bool en); /* +0x138 */
	int (*get_adc_enable)(void *data, bool *en); /* +0x140 */
	int (*set_prechg_volt)(void *data, int mv); /* +0x148 */
	int (*set_prechg_curr)(void *data, int ma); /* +0x150 */
	int (*force_dpdm)(void *data, int en); /* +0x158 */
	int (*request_dpdm)(void *data, bool en); /* +0x160 */
	int (*set_wd_timeout)(void *data, int ms); /* +0x168 */
	int (*kick_wd)(void *data); /* +0x170 */
	int (*set_qc_volt)(void *data, int mv); /* +0x178 */
	int (*set_usb_aicl_cont_thd)(void *data, int mv); /* +0x180 */
	int (*get_usb_aicl_cont_thd)(void *data, int *mv); /* +0x188 */
	int (*set_opt_fws)(void *data, int mv); /* +0x190 */
	int (*usb_adapter_allow_override)(void *data, bool en); /* +0x198 */
	int (*set_qc3_volt)(void *data, int mv); /* +0x1a0 */
	int (*get_real_chg_type)(void *data, int *real_type); /* +0x1a8 */
	int (*get_otg_boost_src)(void *data, int *otg_boost_src); /* +0x1b0 */
	int (*get_otg_gate_enable_status)(void *data, int *otg_gate_enable_sts); /* +0x1b8 */
	int (*get_otg_boost_enable_status)(void *data, int *otg_boost_enable_sts); /* +0x1c0 */
	int (*set_boost_enable)(void *data, int src_enable); /* +0x1c8 */
	int (*set_boost_voltage)(void *data, int src_value); /* +0x1d0 */
	int (*set_aicl_enable)(void *data, bool en); /* +0x1d8 */
	int (*set_rerun_aicl)(void *data, bool en); /* +0x1e0 */
	int (*is_support_cid)(void *data, bool *en); /* +0x1e8 */
	int (*set_ship_mode)(void *data, bool en); /* +0x1f0 */
	int (*get_ship_mode)(void *data, bool *en); /* +0x1f8 */
	int (*set_vac_pd)(void *data, bool en); /* +0x200 */
	int (*set_wls_vdd_flag)(void *data, bool en); /* +0x208 */
	int (*get_lpd_enable)(void *data, int *lpd_en); /* +0x210 */
	int (*get_lpd_status)(void *data, int *lpd_status); /* +0x218 */
	int (*get_lpd_sbu1)(void *data, int *lpd_sbu1); /* +0x220 */
	int (*get_lpd_sbu2)(void *data, int *lpd_sbu2); /* +0x228 */
	int (*get_lpd_cc1)(void *data, int *lpd_cc1); /* +0x230 */
	int (*get_lpd_cc2)(void *data, int *lpd_cc2); /* +0x238 */
	int (*get_lpd_dp)(void *data, int *lpd_dp); /* +0x240 */
	int (*get_lpd_dm)(void *data, int *lpd_dm); /* +0x248 */
	int (*set_lpd_sbu1)(void *data, int lpd_sbu1); /* +0x250 */
	int (*set_lpd_control)(void *data, int lpd_control); /* +0x258 */
	int (*get_lpd_control)(void *data, int *lpd_control); /* +0x260 */
	int (*set_lpd_uart_control)(void *data, int lpd_uart_control); /* +0x268 */
	int (*get_lpd_uart_control)(void *data, int *lpd_uart_control); /* +0x270 */
	int (*get_pack_vbat)(void *data, int *pvbat); /* +0x278 */
	int (*set_eu_model)(void *data, bool en); /* +0x280 */
	int (*set_otg_en)(void *data, bool en, int mv); /* +0x288 */
	int (*set_typec_orientation_ready)(void *data, bool ready); /* +0x290 */
	int (*get_bcl_match_max_powercap)(void *data, int *powercap); /* +0x298 */
	int (*_os4_rsv_2a0)(void); /* +0x2a0: get_tsbus */
	int (*_os4_rsv_2a8)(void); /* +0x2a8: get_tsense */
	int (*_os4_rsv_2b0)(void); /* +0x2b0: vbus_force_ctl */
};

bool platform_class_buckchg_is_init_ok(void);
int platform_class_buckchg_ops_register(unsigned int role, void *data, struct platform_class_buckchg_ops *ops);
int platform_class_buckchg_ops_enable_hvdcp(unsigned int role, int en);
int platform_class_buckchg_ops_get_online(unsigned int role, int *online);
int platform_class_buckchg_ops_is_charge_done(unsigned int role, bool *charge_done);
int platform_class_buckchg_ops_get_hiz_status(unsigned int role, int *hz);
int platform_class_buckchg_ops_get_input_volt_lmt(unsigned int role, int *mV);
int platform_class_buckchg_ops_get_input_curr_lmt(unsigned int role, int *mA);
int platform_class_buckchg_ops_get_bus_curr(unsigned int role, int *bus_curr);
int platform_class_buckchg_ops_get_bus_volt(unsigned int role, int *bus_volt);
int platform_class_buckchg_ops_get_usb_sns_volt(unsigned int role, int *bus_volt);
int platform_class_buckchg_ops_get_ac_volt(unsigned int role, int *mV);
int platform_class_buckchg_ops_get_batt_volt_sns(unsigned int role, int *sns);
int platform_class_buckchg_ops_get_batt_volt(unsigned int role, int *mV);
int platform_class_buckchg_ops_get_batt_curr(unsigned int role, int *mA);
int platform_class_buckchg_ops_get_sys_volt(unsigned int role, int *vsys_min);
int platform_class_buckchg_ops_get_bus_tsns(unsigned int role, int *sns);
int platform_class_buckchg_ops_get_batt_tsns(unsigned int role, int *sns);
int platform_class_buckchg_ops_get_die_temp(unsigned int role, int *temp);
int platform_class_buckchg_ops_get_batt_id(unsigned int role, int *id);
int platform_class_buckchg_ops_get_chg_status(unsigned int role, int *chg_status);
int platform_class_buckchg_ops_get_chg_type(unsigned int role, int *chg_type);
int platform_class_buckchg_ops_get_term_curr(unsigned int role, int *term_curr);
int platform_class_buckchg_ops_get_term_volt(unsigned int role, int *term_volt);
int platform_class_buckchg_ops_get_wls_curr(unsigned int role, int *wls_curr);
int platform_class_buckchg_ops_set_hiz(unsigned int role, bool en);
int platform_class_buckchg_ops_set_wls_hiz(unsigned int role, bool en);
int platform_class_buckchg_ops_set_input_curr_lmt(unsigned int role, int ma);
int platform_class_buckchg_ops_set_wls_input_curr_lmt(unsigned int role, int ma);
int platform_class_buckchg_ops_set_input_volt_lmt(unsigned int role, int mv);
int platform_class_buckchg_ops_set_ichg(unsigned int role, int ma);
int platform_class_buckchg_ops_set_chg(unsigned int role, bool en);
int platform_class_buckchg_ops_set_buck_fsw(unsigned int role, int mv);
int platform_class_buckchg_set_otg_en(unsigned int role, bool en, int mv);
int platform_class_buckchg_ops_set_otg_curr(unsigned int role, int ma);
int platform_class_buckchg_ops_set_otg_volt(unsigned int role, int mv);
int platform_class_buckchg_ops_set_term(unsigned int role, bool en);
int platform_class_buckchg_ops_set_term_curr(unsigned int role, int ma);
int platform_class_buckchg_ops_set_term_volt(unsigned int role, int mv);
int platform_class_buckchg_ops_adc_enable(unsigned int role, bool en);
int platform_class_buckchg_ops_get_adc_enable(unsigned int role, bool *en);
int platform_class_buckchg_ops_set_prechg_volt(unsigned int role, int mv);
int platform_class_buckchg_ops_set_prechg_curr(unsigned int role, int ma);
int platform_class_buckchg_ops_force_dpdm(unsigned int role, int en);
int platform_class_buckchg_ops_request_dpdm(unsigned int role, bool en);
int platform_class_buckchg_ops_set_wd_timeout(unsigned int role, int ms);
int platform_class_buckchg_ops_kick_wd(unsigned int role);
int platform_class_buckchg_ops_set_qc_volt(unsigned int role, int mv);
int platform_class_buckchg_ops_set_usb_aicl_cont_thd(unsigned int role, int mv);
int platform_class_buckchg_ops_get_usb_aicl_cont_thd(unsigned int role, int *mv);
int platform_class_buckchg_ops_set_opt_fws(unsigned int role, int mv);
int platform_class_buckchg_ops_usb_adapter_allow_override(unsigned int role, bool en);
int platform_class_buckchg_ops_set_qc3_volt(unsigned int role, int mv);
int platform_class_buckchg_ops_get_real_type(unsigned int role, int *real_type);
int platform_class_buckchg_ops_get_otg_boost_src(unsigned int role, int *otg_boost_src);
int platform_class_buckchg_ops_get_otg_boost_enable_status(unsigned int role, int *otg_boost_enable_sts);
int platform_class_buckchg_ops_get_otg_gate_enable_status(unsigned int role, int *otg_gate_enable_sts);
int platform_class_buckchg_ops_get_bcl_match_max_powercap(unsigned int role, int *powercap);
int platform_class_buckchg_ops_set_boost_enable(unsigned int role, int src_enable);
int platform_class_buckchg_ops_set_boost_voltage(unsigned int role, int src_value);
int platform_class_buckchg_ops_set_aicl_enable(unsigned int role, bool en);
int platform_class_buckchg_ops_set_rerun_aicl(unsigned int role, bool en);
int platform_class_buckchg_ops_is_support_cid(unsigned int role, bool *en);
int platform_class_buckchg_ops_set_ship_mode(unsigned int role, bool en);
int platform_class_buckchg_ops_get_ship_mode(unsigned int role, bool *en);
int platform_class_buckchg_ops_set_vac_pd(unsigned int role, bool en);
int platform_class_buckchg_ops_set_wls_vdd_flag(unsigned int role, bool en);
int platform_class_buckchg_ops_get_lpd_enable(unsigned int role, int *lpd_en);
int platform_class_buckchg_ops_get_lpd_status(unsigned int role, int *lpd_status);
int platform_class_buckchg_ops_get_lpd_sbu1(unsigned int role, int *lpd_sbu1);
int platform_class_buckchg_ops_get_lpd_sbu2(unsigned int role, int *lpd_sbu2);
int platform_class_buckchg_ops_get_lpd_cc1(unsigned int role, int *lpd_cc1);
int platform_class_buckchg_ops_get_lpd_cc2(unsigned int role, int *lpd_cc2);
int platform_class_buckchg_ops_get_lpd_dp(unsigned int role, int *lpd_dp);
int platform_class_buckchg_ops_get_lpd_dm(unsigned int role, int *lpd_dm);
int platform_class_buckchg_ops_set_lpd_sbu1(unsigned int role, int lpd_sbu1);
int platform_class_buckchg_ops_set_lpd_control(unsigned int role, int lpd_control);
int platform_class_buckchg_ops_get_lpd_control(unsigned int role, int *lpd_control);
int platform_class_buckchg_ops_set_lpd_uart_control(unsigned int role, int lpd_uart_control);
int platform_class_buckchg_ops_get_lpd_uart_control(unsigned int role, int *lpd_uart_control);
int platform_class_buckchg_ops_get_pack_vbat(unsigned int role, int *pvbat);
enum mca_boost_src_type {
	BOOST_SRC_INTERNAL = 0,
	BOOST_SRC_EXTERNAL = 1,
	BOOST_SRC_MAX = 2,
};

typedef enum mca_otg_en_src_type {
	OTG_EN_BOOST = 0,
	REV_EN_BOOST = 1,
	WIRELESS_EN_BOOST = 2,
} EN_SRC;

enum mca_otg_enable_status {
	OTG_DISABLE = 0,
	OTG_ENABLE = 1,
	OTG_ENABLE_SEQUENCE = 2,
};

enum mca_rev_boost_src {
	PMIC_REV_BOOST = 0,
	PMIC_HBOOST = 1,
	EXTERNAL_BOOST = 2,
	CHARGER_ADAPTER = 3,
};

int platform_class_buckchg_ops_set_eu_model(unsigned int role, bool en);
int platform_class_buckchg_set_typec_orientation_ready(unsigned int role, bool ready);

#endif /* _MCA_PLATFORM_BUCKCHG_CLASS_H_ */
