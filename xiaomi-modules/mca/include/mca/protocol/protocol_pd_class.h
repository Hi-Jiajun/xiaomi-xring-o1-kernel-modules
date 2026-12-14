/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA PD protocol class header reconstructed from
 * xiaomi-modules/mca/mca_protocol/protocol_pd/mca_protocol_pd_class.c
 * and verified against OS4.0.5.0 mca_protocol_pd_class.ko / ex_pd_protocol.ko
 * (PROTOCOL_PD_MAX_PDO_NUMS=7, sizeof(struct pd_pdo)=12,
 * sizeof(struct usbpd_vdm_data)=80, ops struct size 0x1b0).
 */
#ifndef _MCA_PROTOCOL_PD_CLASS_H_
#define _MCA_PROTOCOL_PD_CLASS_H_

#include <linux/types.h>
#include <mca/protocol/protocol_class.h>

enum qti_power_supply_pd_mode {
	QTI_POWER_SUPPLY_PD_INACTIVE = 0,
	QTI_POWER_SUPPLY_PD_ACTIVE = 1,
	QTI_POWER_SUPPLY_PD_PPS_ACTIVE = 2,
};

#ifndef QTI_POWER_SUPPLY_TYPE_USB_HVDCP
#define QTI_POWER_SUPPLY_TYPE_USB_HVDCP		20
#define QTI_POWER_SUPPLY_TYPE_USB_HVDCP_3	21
#define QTI_POWER_SUPPLY_TYPE_USB_HVDCP_3P5	22
#define QTI_POWER_SUPPLY_TYPE_USB_FLOAT		23
#endif

#ifndef _MCA_TYPEC_PORT_ENUM_
#define _MCA_TYPEC_PORT_ENUM_
enum mca_typec_port {
	TYPEC_PORT_0 = 0,
	TYPEC_PORT_1 = 1,
	TYPEC_PORT_MAX = 2,
};
#endif

#define PROTOCOL_PD_MAX_PDO_NUMS	7
#define PROTOCOL_PD_MAX_STRING_LEN	64
#define USBPD_UVDM_SS_LEN		4
#define USBPD_UVDM_MAX_VDOS		7

enum mca_typec_snk_src_mode {
	TYPEC_UNATTACH = 0,
	TYPEC_SNK_MODE = 1,
	TYPEC_SRC_MODE = 2,
	TYPEC_AUDIO_ACCESS_MODE = 3,
};

enum xm_request_pd_dr {
	XM_REQUEST_PD_DR_UNKNOWN = 0,
	XM_REQUEST_PD_DR_UFP = 1,
	XM_REQUEST_PD_DR_DFP = 2,
};

enum adapter_cap_type {
	XM_PD_APDO_START = 0,
	XM_PD_APDO_END = 1,
	XM_PD = 2,
	XM_PD_APDO = 3,
	XM_PD_APDO_REGAIN = 4,
	XM_CAP_TYPE_UNKNOWN = 5,
};

enum uvdm_state {
	USBPD_UVDM_DISCONNECT = 0,
	USBPD_UVDM_CHARGER_VERSION = 1,
	USBPD_UVDM_CHARGER_VOLTAGE = 2,
	USBPD_UVDM_CHARGER_TEMP = 3,
	USBPD_UVDM_SESSION_SEED = 4,
	USBPD_UVDM_AUTHENTICATION = 5,
	USBPD_UVDM_VERIFIED = 6,
	USBPD_UVDM_REMOVE_COMPENSATION = 7,
	USBPD_UVDM_REVERSE_AUTHEN = 8,
	USBPD_UVDM_CONNECT = 9,
	USBPD_UVDM_NAN_ACK = 10,
	USBPD_UVDM_CMD_INIT = 50,
	USBPD_UVDM_CMD_NAK = 100,
	USBPD_UVDM_REQUEST_PD_DR = 200,
	USBPD_UVDM_RESET_VSAFE0V = 255,
};

struct pd_pdo {
	int min_volt;
	int max_volt;
	int max_current;
};

struct usbpd_vdm_data {
	int ta_version;
	int ta_temp;
	int ta_voltage;
	int reauth;
	unsigned long s_secert[USBPD_UVDM_SS_LEN];
	unsigned long digest[USBPD_UVDM_SS_LEN];
};

struct protocol_class_pd_ops {
	int (*protocol_pd_pps_get_max_power)(unsigned int *max_power, void *data); /* +0x000 */
	int (*protocol_pd_pps_pdo_select)(unsigned int volt, unsigned int curr, void *data); /* +0x008 */
	int (*protocol_pd_get_pps_ptf)(int *pps_ptf, void *data); /* +0x010 */
	int (*protocol_pd_fixed_pdo_set_vol)(unsigned int volt, void *data); /* +0x018 */
	int (*protocol_pd_set_gear_shift)(int gear_shift, void *data); /* +0x020 */
	int (*protocol_pd_set_pps_max_cur)(unsigned int curr, void *data); /* +0x028 */
	int (*protocol_pd_get_pps_max_cur)(unsigned int *curr, void *data); /* +0x030 */
	int (*protocol_pd_get_pps_status)(unsigned int *volt, unsigned int *curr, void *data); /* +0x038 */
	int (*protocol_pd_set_pd_active)(int pd_active, void *data); /* +0x040 */
	int (*protocol_pd_get_pd_active)(int *pd_active, void *data); /* +0x048 */
	int (*protocol_pd_set_pps_min_volt)(unsigned int volt, void *data); /* +0x050 */
	int (*protocol_pd_get_pps_min_volt)(unsigned int *volt, void *data); /* +0x058 */
	int (*protocol_pd_set_pps_max_volt)(unsigned int volt, void *data); /* +0x060 */
	int (*protocol_pd_get_pps_max_volt)(unsigned int *volt, void *data); /* +0x068 */
	int (*protocol_pd_set_pps_apdo_max)(unsigned int apdo_max, void *data); /* +0x070 */
	int (*protocol_pd_get_pps_apdo_max)(unsigned int *apdo_max, void *data); /* +0x078 */
	int (*protocol_pd_get_pd_type)(int *type, void *data); /* +0x080 */
	int (*protocol_pd_set_typec_mode)(int typec_mode, void *data); /* +0x088 */
	int (*protocol_pd_get_typec_mode)(int *typec_mode, void *data); /* +0x090 */
	int (*protocol_pd_get_typec_cc_orientation)(int *cc_orientation, void *data); /* +0x098 */
	int (*protocol_pd_set_typec_cc_orientation)(int cc_orientation, void *data); /* +0x0a0 */
	int (*protocol_pd_set_in_hard_reset)(int in_hard_reset, void *data); /* +0x0a8 */
	int (*protocol_pd_get_in_hard_reset)(int *in_hard_reset, void *data); /* +0x0b0 */
	int (*protocol_pd_set_usb_suspend_supported)(int supported, void *data); /* +0x0b8 */
	int (*protocol_pd_get_usb_suspend_supported)(int *supported, void *data); /* +0x0c0 */
	int (*protocol_pd_set_pd_typec_accessory_mode)(int typec_accessory_mode, void *data); /* +0x0c8 */
	int (*protocol_pd_get_pd_typec_accessory_mode)(int *typec_accessory_mode, void *data); /* +0x0d0 */
	int (*protocol_pd_get_cap)(int cap_type, struct adapter_power_cap *tacap, void *data); /* +0x0d8 */
	int (*protocol_pd_get_adapter_id)(unsigned int *adapter_id, void *data); /* +0x0e0 */
	int (*protocol_pd_get_adapter_svid)(unsigned int *adapter_svid, void *data); /* +0x0e8 */
	int (*protocol_pd_set_has_dp)(bool has_dp, void *data); /* +0x0f0 */
	int (*protocol_pd_get_has_dp)(bool *has_dp, void *data); /* +0x0f8 */
	int (*protocol_pd_request_vdm_cmd)(enum uvdm_state cmd, unsigned int *cdata, unsigned int data_len, void *data); /* +0x100 */
	int (*protocol_pd_get_vdm_cmd)(int *cmd, struct usbpd_vdm_data *vdm_data, void *data); /* +0x108 */
	int (*protocol_pd_get_power_role)(unsigned char *pr, void *data); /* +0x110 */
	int (*protocol_pd_get_data_role)(unsigned char *pr, void *data); /* +0x118 */
	int (*protocol_pd_get_current_state)(char *current_state, int len, void *data); /* +0x120 */
	int (*protocol_pd_get_pdos)(struct pd_pdo *pdos, int count, void *data); /* +0x128 */
	int (*protocol_pd_set_verify_process)(int verify_process, void *data); /* +0x130 */
	int (*protocol_pd_get_verify_process)(int *verify_process, void *data); /* +0x138 */
	int (*protocol_pd_set_pd_verifed)(int pd_verifed, void *data); /* +0x140 */
	int (*protocol_pd_get_pd_verifed)(int *pd_verifed, void *data); /* +0x148 */
	int (*protocol_pd_get_cid_status)(bool *status, void *data); /* +0x150 */
	int (*protocol_pd_get_otg_plugin_status)(bool *status, void *data); /* +0x158 */
	int (*protocol_pd_set_cc_toggle)(bool en, void *data); /* +0x160 */
	int (*protocol_pd_get_cc_toggle)(bool *en, void *data); /* +0x168 */
	int (*protocol_pd_get_snk_src_mode)(int *snk_src_mode, void *data); /* +0x170 */
	int (*protocol_pd_get_cc_status)(bool *status, void *data); /* +0x178 */
	int (*protocol_pd_get_cc_short_vbus)(int *cc_short_vbus, void *data); /* +0x180 */
	int (*protocol_pd_get_suspend_support_status)(bool *pdsuspendsupported, void *data); /* +0x188 */
	int (*protocol_pd_get_zimi_cypress_flag)(int *zimi_cypress_flag, void *data); /* +0x190 */
	int (*protocol_pd_set_otg_plugin_status)(bool status, void *data); /* +0x198 */
	int (*protocol_pd_reset_pps_stage)(bool en, void *data); /* +0x1a0 */
	int (*protocol_pd_get_usb_communication)(bool *if_support, void *data); /* +0x1a8 */
};

int protocol_class_pd_get_pps_max_power(unsigned int port_num, unsigned int *max_power);
int protocol_class_pd_set_pps_pdo_select(unsigned int port_num, int volt, int curr);
int protocol_class_pd_get_pps_ptf(unsigned int port_num, int *pps_ptf);
int protocol_class_pd_set_fixed_volt(unsigned int port_num, int volt);
int protocol_class_pd_set_gear_shift(unsigned int port_num, int gear_shift);
int protocol_class_pd_set_pps_max_cur(unsigned int port_num, unsigned int curr);
int protocol_class_pd_get_pps_max_cur(unsigned int port_num, unsigned int *curr);
int protocol_class_pd_get_pps_status(unsigned int port_num, int *volt, int *curr);
int protocol_class_pd_set_pd_active(unsigned int port_num, int pd_active);
int protocol_class_pd_get_pd_active(unsigned int port_num, int *pd_active);
int protocol_class_pd_set_pps_min_volt(unsigned int port_num, unsigned int volt);
int protocol_class_pd_get_pps_min_volt(unsigned int port_num, unsigned int *volt);
int protocol_class_pd_set_pps_max_volt(unsigned int port_num, unsigned int volt);
int protocol_class_pd_get_pps_max_volt(unsigned int port_num, unsigned int *volt);
int protocol_class_pd_set_pps_apdo_max(unsigned int port_num, unsigned int apdo_max);
int protocol_class_pd_get_pps_apdo_max(unsigned int port_num, unsigned int *apdo_max);
int protocol_class_pd_get_pd_type(unsigned int port_num, int *type);
int protocol_class_pd_set_typec_mode(unsigned int port_num, int typec_mode);
int protocol_class_pd_get_typec_mode(unsigned int port_num, int *typec_mode);
int protocol_class_pd_get_typec_cc_orientation(unsigned int port_num, int *cc_orientation);
int protocol_class_pd_set_pd_in_hard_reset(unsigned int port_num, int in_hard_reset);
int protocol_class_pd_get_pd_in_hard_reset(unsigned int port_num, int *in_hard_reset);
int protocol_class_pd_set_usb_suspend_supported(unsigned int port_num, int supported);
int protocol_class_pd_get_usb_suspend_supported(unsigned int port_num, int *supported);
int protocol_class_pd_set_pd_typec_accessory_mode(unsigned int port_num, int typec_accessory_mode);
int protocol_class_pd_get_pd_typec_accessory_mode(unsigned int port_num, int *typec_accessory_mode);
int protocol_class_pd_get_cap(unsigned int port_num, int cap_type, struct adapter_power_cap *tacap);
int protocol_class_pd_get_adapter_id(unsigned int port_num, unsigned int *adapter_id);
int protocol_class_pd_get_adapter_svid(unsigned int port_num, unsigned int *adapter_svid);
int protocol_class_pd_request_vdm_cmd(unsigned int port_num, enum uvdm_state cmd, unsigned int *data, unsigned int data_len);
int protocol_class_pd_get_vdm_cmd(unsigned int port_num, int *cmd, struct usbpd_vdm_data *vdm_data);
int protocol_class_pd_get_power_role(unsigned int port_num, unsigned char *pr);
int protocol_class_pd_get_data_role(unsigned int port_num, unsigned char *pr);
int protocol_class_pd_get_current_state(unsigned int port_num, char *current_state, int len);
int protocol_class_pd_get_pdos(unsigned int port_num, struct pd_pdo *pdos, int count);
int protocol_class_pd_set_verify_process(unsigned int port_num, int verify_process);
int protocol_class_pd_get_verify_process(unsigned int port_num, int *verify_process);
int protocol_class_pd_set_pd_verifed(unsigned int port_num, int pd_verifed);
int protocol_class_pd_get_pd_verifed(unsigned int port_num, int *pd_verifed);
int protocol_class_pd_set_has_dp(unsigned int port_num, bool has_dp);
int protocol_class_pd_get_has_dp(unsigned int port_num, bool *has_dp);
int protocol_class_pd_reset_pps_stage(unsigned int port_num, bool en);
int protocol_class_pd_get_cid_status(unsigned int port_num, bool *status);
int protocol_class_pd_get_otg_plugin_status(unsigned int port_num, bool *status);
int protocol_class_pd_set_cc_toggle(unsigned int port_num, bool en);
int protocol_class_pd_get_cc_toggle(unsigned int port_num, bool *en);
int protocol_class_pd_get_snk_src_mode(unsigned int port_num, int *snk_src_mode);
int protocol_class_pd_get_cc_status(unsigned int port_num, bool *status);
int protocol_class_pd_set_otg_plugin(unsigned int port_num,bool status);
int protocol_class_pd_get_cc_short_vbus(unsigned int port_num, int *cc_short_vbus);
int protocol_class_pd_get_suspend_support_status(unsigned int port_num, bool *pdsuspendsupported);
int protocol_class_pd_get_zimi_cypress_flag(unsigned int port_num, int *zimi_cypress_flag);
int protocol_class_pd_get_usb_communication_support(unsigned int port_num, bool *if_support);
int protocol_class_pd_get_port_num(void);
int protocol_class_pd_register_ops(unsigned int port_num, struct protocol_class_pd_ops *ops, void *data);

#endif /* _MCA_PROTOCOL_PD_CLASS_H_ */
