/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA wireless charger class header reconstructed from
 * xiaomi-modules/mca/mca_platform/mca_platform_wireless_class.c and verified
 * against OS4.0.5.0 mca_platform_wireless_class.ko disassembly
 * (WIRELESS_ROLE_MAX=2, struct size 0x258).
 */
#ifndef _MCA_PLATFORM_WIRELESS_CLASS_H_
#define _MCA_PLATFORM_WIRELESS_CLASS_H_

#include <linux/types.h>

enum wireless_role_type {
	WIRELESS_ROLE_MASTER = 0,
	WIRELESS_ROLE_SLAVE = 1,
	WIRELESS_ROLE_MAX = 2,
};

typedef enum {
	WLS_DEBUG_SET_FOD_NONE = 0,
	WLS_DEBUG_SET_FOD_EPP_ONE = 1,
	WLS_DEBUG_SET_FOD_EPP_ALL = 2,
	WLS_DEBUG_SET_FOD_ALL_DIRECTLY = 3,
} WLS_DEBUG_SET_FOD_TYPE;

enum wls_debug_fod_cmd {
	DEBUG_SET_ONE_EPP_FOD = 3,
	DEBUG_SET_ALL_EPP_FOD = 4,
	DEBUG_SET_ALL_FOD = 5,
};

/* OS4-verified via nuvolta_1652.ko:probe & mca_basic_wireless.ko:set_parallel_charge */
enum wls_chip_vendor {
	WLS_CHIP_VENDOR_FUDA1651 = 1,
	WLS_CHIP_VENDOR_FUDA1665 = 2,
	WLS_CHIP_VENDOR_FUDA1661 = 3,
	WLS_CHIP_VENDOR_SC96281 = 4,
	WLS_CHIP_VENDOR_SC9625 = 5,
	WLS_CHIP_VENDOR_SC96231 = 6,
};

enum wls_tx_adapter_type {
	ADAPTER_NONE = 0x00,
	ADAPTER_SDP = 0x01,
	ADAPTER_CDP = 0x02,
	ADAPTER_DCP = 0x03,
	ADAPTER_QC2 = 0x05,
	ADAPTER_QC3 = 0x06,
	ADAPTER_PD = 0x07,
	ADAPTER_AUTH_FAILED = 0x08,
	ADAPTER_XIAOMI_QC3 = 0x09,
	ADAPTER_XIAOMI_PD = 0x0a,
	ADAPTER_ZIMI_CAR_POWER = 0x0b,
	ADAPTER_XIAOMI_PD_40W = 0x0c,
	ADAPTER_VOICE_BOX = 0x0d,
	ADAPTER_XIAOMI_PD_50W = 0x0e,
	ADAPTER_XIAOMI_PD_60W = 0x0f,
	ADAPTER_XIAOMI_PD_100W = 0x10,
	ADAPTER_MAX = 0x20,
};

struct platform_class_wireless_ops {
	int (*wls_enable_reverse_chg)(bool enable, void *data); /* +0x000 */
	int (*wls_is_present)(int *present, void *data); /* +0x008 */
	int (*wls_set_vout)(int vout, void *data); /* +0x010 */
	int (*wls_get_vout)(int *vout, void *data); /* +0x018 */
	int (*wls_get_iout)(int *iout, void *data); /* +0x020 */
	int (*wls_get_vrect)(int *vrect, void *data); /* +0x028 */
	int (*wls_get_temp)(int *temp, void *data); /* +0x030 */
	int (*wls_get_tx_adapter)(int *adapter, void *data); /* +0x038 */
	int (*wls_get_tx_adapter_by_i2c)(int *adapter, void *data); /* +0x040 */
	int (*wls_set_enable_mode)(bool enable, void *data); /* +0x048 */
	int (*wls_is_car_adapter)(bool *enable, void *data); /* +0x050 */
	int (*wls_set_fw_bin)(const char *buf, int count, void *data); /* +0x058 */
	int (*wls_get_rx_rtx_mode)(int *mode, void *data); /* +0x060 */
	int (*wls_set_input_current_limit)(int value, void *data); /* +0x068 */
	int (*wls_get_rx_int_flag)(int *int_flag, void *data); /* +0x070 */
	int (*wls_get_rx_power_mode)(u8 *power_mode, void *data); /* +0x078 */
	int (*wls_get_tx_max_power)(u8 *max_power, void *data); /* +0x080 */
	int (*wls_get_auth_value)(int *value, void *data); /* +0x088 */
	int (*_os4_rsv_090)(void); /* +0x090 */
	int (*wls_set_adapter_voltage)(int voltage, void *data); /* +0x098 */
	int (*wls_get_tx_uuid)(u8 *uuid, void *data); /* +0x0a0 */
	int (*wls_set_fod_params)(int value, void *data); /* +0x0a8 */
	int (*wls_get_rx_fastcharge_status)(u8 *fc_flag, void *data); /* +0x0b0 */
	int (*wls_receive_transparent_data)(u8 *rcv_value, int buff_len, int *rcv_len, void *data); /* +0x0b8 */
	int (*wls_send_transparent_data)(u8 *send_data, u8 length, void *data); /* +0x0c0 */
	int (*wls_get_ss_voltage)(int *ss_voltage, void *data); /* +0x0c8 */
	int (*wls_do_renego)(u8 max_power, void *data); /* +0x0d0 */
	int (*wls_set_parallel_charge)(bool parallel, void *data); /* +0x0d8 */
	int (*wls_get_vout_setted)(int *vout_setted, void *data); /* +0x0e0 */
	int (*wls_get_poweroff_err_code)(u8 *err_code, void *data); /* +0x0e8 */
	int (*wls_get_rx_err_code)(u8 *err_code, void *data); /* +0x0f0 */
	int (*wls_get_tx_err_code)(u8 *err_code, void *data); /* +0x0f8 */
	int (*wls_get_project_vendor)(int *project_vendor, void *data); /* +0x100 */
	int (*wls_get_fw_version)(char *buf, void *data); /* +0x108 */
	int (*wls_check_i2c_is_ok)(void *data); /* +0x110 */
	int (*wls_enable_rev_fod)(bool enable, void *data); /* +0x118 */
	int (*wls_send_tx_q_value)(u8 value, void *data); /* +0x120 */
	int (*wls_download_fw_from_bin)(void *data); /* +0x128 */
	int (*wls_erase_fw)(void *data); /* +0x130 */
	int (*wls_get_fw_version_check)(u8 *check_result, void *data); /* +0x138 */
	int (*wls_download_fw)(void *data); /* +0x140 */
	int (*wls_set_confirm_data)(void *data, u8 confirm_data); /* +0x148 */
	int (*wls_receive_test_cmd)(u8 *rev_data, int *length, void *data); /* +0x150 */
	int (*wls_process_factory_cmd)(u8 cmd, void *data); /* +0x158 */
	int (*wls_get_hall_gpio_status)(bool *status, void *data); /* +0x160 */
	int (*wls_get_magnetic_case_flag)(bool *status, void *data); /* +0x168 */
	int (*wls_check_firmware_state)(bool *update, void *data); /* +0x170 */
	int (*wls_set_debug_fod)(int *args, int count, void *data); /* +0x178 */
	int (*wls_get_debug_fod_type)(WLS_DEBUG_SET_FOD_TYPE *type, void *data); /* +0x180 */
	int (*wls_set_debug_fod_params)(void *data); /* +0x188 */
	int (*wls_set_tx_fan_speed)(int value, void *data); /* +0x190 */
	int (*wls_get_tx_fan_speed)(int *value, void *data); /* +0x198 */
	int (*wls_get_rx_offset)(int *rx_offset, void *data); /* +0x1a0 */
	int (*wls_set_rx_offset)(int rx_offset, void *data); /* +0x1a8 */
	int (*wls_set_rx_sleep_mode)(int sleep_for_dam, void *data); /* +0x1b0 */
	int (*wls_enable_vsys_ctrl)(bool enable, void *data); /* +0x1b8 */
	int (*wls_get_trx_isense)(int *isense, void *data); /* +0x1c0 */
	int (*wls_get_trx_vrect)(int *vrect, void *data); /* +0x1c8 */
	int (*wls_set_external_boost_enable)(bool enable, void *data); /* +0x1d0 */
	int (*wls_get_tx_vout)(int *vout, void *data); /* +0x1d8 */
	int (*wls_get_tx_iout)(int *iout, void *data); /* +0x1e0 */
	int (*wls_get_tx_tdie)(int *temp, void *data); /* +0x1e8 */
	int (*wls_get_tx_ss)(int *ss, void *data); /* +0x1f0 */
	int (*wls_get_pen_mac)(u64 *mac, void *data); /* +0x1f8 */
	int (*wls_get_pen_soc)(int *soc, void *data); /* +0x200 */
	int (*wls_get_pen_full_flag)(int *pen_full, void *data); /* +0x208 */
	int (*wls_get_pen_hall3)(int *value, void *data); /* +0x210 */
	int (*wls_get_pen_hall4)(int *value, void *data); /* +0x218 */
	int (*wls_get_pen_hall3_s)(int *value, void *data); /* +0x220 */
	int (*wls_get_pen_hall4_s)(int *value, void *data); /* +0x228 */
	int (*wls_get_pen_hall_ppe_n)(int *value, void *data); /* +0x230 */
	int (*wls_get_pen_hall_ppe_s)(int *value, void *data); /* +0x238 */
	int (*wls_get_pen_place_err)(int *err, void *data); /* +0x240 */
	int (*wls_set_pen_place_err)(int err, void *data); /* +0x248 */
	int (*wls_notify_cp_status)(int status, void *data); /* +0x250 */
};

int platform_class_wireless_register_ops(unsigned int role, void *data, struct platform_class_wireless_ops *ops);
int platform_class_wireless_enable_reverse_chg(unsigned int role, bool enable);
int platform_class_wireless_is_present(unsigned int role, int *present);
int platform_class_wireless_set_vout(unsigned int role, int vout);
int platform_class_wireless_get_vout(unsigned int role, int *vout);
int platform_class_wireless_get_iout(unsigned int role, int *iout);
int platform_class_wireless_get_vrect(unsigned int role, int *vrect);
int platform_class_wireless_get_tx_adapter(unsigned int role, int *adapter);
extern int platform_class_wireless_get_tx_adapter_by_i2c(unsigned int role, int *adapter);
int platform_class_wireless_get_temp(unsigned int role, int *temp);
int platform_class_wireless_set_enable_mode(unsigned int role, bool enable);
int platform_class_wireless_is_car_adapter(unsigned int role, bool *enable);
int platform_class_wireless_get_fw_version(unsigned int role, char *buf);
int platform_class_wireless_get_rx_rtx_mode(unsigned int role, int *mode);
int platform_class_wireless_set_fw_bin(unsigned int role, const char *buf, int count);
int platform_class_wireless_set_input_current_limit(unsigned int role, int value);
int platform_class_wireless_get_rx_int_flag(unsigned int role, int *int_flag);
int platform_class_wireless_get_rx_power_mode(unsigned int role, u8 *power_mode);
int platform_class_wireless_get_tx_max_power(unsigned int role, u8 *max_power);
int platform_class_wireless_get_auth_value(unsigned int role, int *value);
int platform_class_wireless_set_adapter_voltage(unsigned int role, int voltage);
int platform_class_wireless_get_tx_uuid(unsigned int role, u8 *uuid);
int platform_class_wireless_set_fod_params(unsigned int role, int value);
int platform_class_wireless_get_rx_fastcharge_status(unsigned int role, u8 *fc_flag);
int platform_class_wireless_receive_transparent_data(unsigned int role, u8 *rcv_value, int buff_len, int *rcv_len);
int platform_class_wireless_send_transparent_data(unsigned int role, u8 *send_data, u8 length);
int platform_class_wireless_get_ss_voltage(unsigned int role, int *ss_voltage);
int platform_class_wireless_do_renego(unsigned int role, u8 max_power);
int platform_class_wireless_set_parallel_charge(unsigned int role, bool parallel);
int platform_class_wireless_get_vout_setted(unsigned int role, int *vout_setted);
int platform_class_wireless_get_poweroff_err_code(unsigned int role, u8 *err_code);
int platform_class_wireless_get_rx_err_code(unsigned int role, u8 *err_code);
int platform_class_wireless_get_tx_err_code(unsigned int role, u8 *err_code);
int platform_class_wireless_get_project_vendor(unsigned int role, int *project_vendor);
int platform_class_wireless_check_i2c_is_ok(unsigned int role);
int platform_class_wireless_enable_rev_fod(unsigned int role, bool enable);
int platform_class_wireless_send_tx_q_value(unsigned int role, u8 value);
int platform_class_wireless_set_tx_fan_speed(unsigned int role, int value);
int platform_class_wireless_get_tx_fan_speed(unsigned int role, int *value);
int platform_class_wireless_set_rx_offset(unsigned int role, int rx_offset);
int platform_class_wireless_get_rx_offset(unsigned int role, int *rx_offset);
int platform_class_wireless_set_rx_sleep_mode(unsigned int role, int sleep_for_dam);
int platform_class_wireless_download_fw_from_bin(unsigned int role);
int platform_class_wireless_erase_fw(unsigned int role);
int platform_class_wireless_get_fw_version_check(unsigned int role, u8 *check_result);
int platform_class_wireless_download_fw(unsigned int role);
int platform_class_wireless_set_confirm_data(unsigned int role, u8 confirm_data);
int platform_class_wireless_receive_test_cmd(unsigned int role, u8 *rev_data, int *length);
int platform_class_wireless_process_factory_cmd(unsigned int role, u8 cmd);
int platform_class_wireless_get_hall_gpio_status(unsigned int role, bool *status);
int platform_class_wireless_get_magnetic_case_flag(unsigned int role, bool *status);
int platform_class_wireless_check_firmware_state(unsigned int role, bool *update);
int platform_class_wireless_set_debug_fod(unsigned int role, int *args, int count);
int platform_class_wireless_get_debug_fod_type(unsigned int role, WLS_DEBUG_SET_FOD_TYPE *type);
int platform_class_wireless_set_debug_fod_params(unsigned int role);
int platform_class_wireless_enable_vsys_ctrl(unsigned int role, bool enable);
int platform_class_wireless_get_trx_isense(unsigned int role, int *isense);
int platform_class_wireless_get_trx_vrect(unsigned int role, int *vrect);
int platform_class_wireless_notify_cp_status(unsigned int role, int status);
int platform_class_wireless_set_external_boost_enable(unsigned int role, bool enable);
int platform_class_wireless_get_tx_vout(unsigned int role, int *vout);
int platform_class_wireless_get_tx_iout(unsigned int role, int *iout);
int platform_class_wireless_get_tx_tdie(unsigned int role, int *temp);
int platform_class_wireless_get_tx_ss(unsigned int role, int *ss);
int platform_class_wireless_get_pen_mac(unsigned int role, u64 *mac);
int platform_class_wireless_get_pen_soc(unsigned int role, int *soc);
int platform_class_wireless_get_pen_full_flag(unsigned int role, int *pen_full);
int platform_class_wireless_get_pen_hall3(unsigned int role, int *value);
int platform_class_wireless_get_pen_hall4(unsigned int role, int *value);
int platform_class_wireless_get_pen_hall3_s(unsigned int role, int *value);
int platform_class_wireless_get_pen_hall4_s(unsigned int role, int *value);
int platform_class_wireless_get_pen_hall_ppe_n(unsigned int role, int *value);
int platform_class_wireless_get_pen_hall_ppe_s(unsigned int role, int *value);
int platform_class_wireless_get_pen_place_err(unsigned int role, int *err);
int platform_class_wireless_set_pen_place_err(unsigned int role, int err);

#endif /* _MCA_PLATFORM_WIRELESS_CLASS_H_ */
