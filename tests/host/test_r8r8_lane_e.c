/* SPDX-License-Identifier: GPL-2.0-only */
/* Real-source host regression suite for FIX-R8-R8-LANE-E-WLS-DP-USBAUDIO-20261217 (#8 & #9). */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
typedef long ssize_t;

#define PAGE_SIZE 4096
#define IS_ENABLED(x) (x)
#define CONFIG_SWITCH_FSA4480 1
#define CONFIG_USB_PD_ATTEMPT_ENTER_MODE 1
#define CONFIG_USB_PD_ALT_MODE 1
#define CONFIG_USB_PD_ALT_MODE_DFP 1
#define CONFIG_USB_PD_DFP_FLOW_DELAY_DRSWAP 1
#define CONFIG_USB_PD_REV30_COLLISION_AVOID 1
#define CONFIG_USB_PD_DPM_SVDM_RETRY 2

#define mca_log_info(...) do { } while (0)
#define mca_log_err(...) do { } while (0)
#define mca_log_debug(...) do { } while (0)
#define DP_INFO(...) do { } while (0)
#define DP_WARN(...) do { } while (0)
#define DP_ERROR(...) do { } while (0)
#define DPU_MDELAY(x) do { (void)(x); } while (0)
#define msecs_to_jiffies(x) (x)
#define READ_ONCE(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define WRITE_ONCE(x, val) __atomic_store_n(&(x), (val), __ATOMIC_RELAXED)

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
	if (cond) { g_pass++; } \
	else { g_fail++; fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg)); } \
} while (0)

/* ---------------- Part 1: MCA #8 Wireless & USB PSY ---------------- */
enum power_supply_property {
	POWER_SUPPLY_PROP_PRESENT = 1,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_TYPE,
	POWER_SUPPLY_PROP_SCOPE,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX,
};
enum power_supply_type { POWER_SUPPLY_TYPE_UNKNOWN = 0, POWER_SUPPLY_TYPE_WIRELESS = 10 };
union power_supply_propval { int intval; };
struct power_supply { void *drvdata; };
static void *power_supply_get_drvdata(struct power_supply *p) { return p->drvdata; }

#define STRATEGY_FUNC_TYPE_BUCK_CHARGE 1
#define STRATEGY_FUNC_TYPE_BASIC_WIRELESS 2
#define STRATEGY_STATUS_TYPE_ONLINE 1
#define STRATEGY_STATUS_TYPE_POWER_MAX 2
#define STRATEGY_STATUS_TYPE_QC_TYPE 3
#define MAIN_BUCK_CHARGER 0
#define WIRELESS_ROLE_MASTER 0

static int g_usb_online = 0;
static int g_wls_online = 0;
static int g_wls_max_w = 0;
static int g_wls_qc_type = 0;
static int g_wls_strat_write = 1;
static int g_buck_sns_ret = 0, g_buck_sns_val = 0, g_buck_sns_write = 1;
static int g_buck_bus_v_ret = 0, g_buck_bus_v_val = 0;
static int g_buck_bus_i_ret = 0, g_buck_bus_i_val = 0;
static int g_buck_icl_ret = 0, g_buck_icl_val = 0;
static int g_rx_vset_ret = 0, g_rx_vset_val = 0, g_rx_vset_write = 1;
static int g_rx_vout_ret = 0, g_rx_vout_val = 0, g_rx_vout_write = 1;
static int g_rx_iout_ret = 0, g_rx_iout_val = 0, g_rx_iout_write = 1;
static int g_rx_temp_ret = 0, g_rx_temp_val = 0, g_rx_temp_write = 1;
static int g_psy_wls_online = 0;

static int mca_strategy_func_get_status(int type, int status, int *out)
{
	if (type == STRATEGY_FUNC_TYPE_BUCK_CHARGE && status == STRATEGY_STATUS_TYPE_ONLINE) {
		*out = g_usb_online;
		return 0;
	}
	if (type == STRATEGY_FUNC_TYPE_BASIC_WIRELESS) {
		if (!g_wls_strat_write)
			return 0;
		if (status == STRATEGY_STATUS_TYPE_ONLINE) { *out = g_wls_online; return 0; }
		if (status == STRATEGY_STATUS_TYPE_POWER_MAX) { *out = g_wls_max_w; return 0; }
		if (status == STRATEGY_STATUS_TYPE_QC_TYPE) { *out = g_wls_qc_type; return 0; }
	}
	return -EINVAL;
}
static int power_supply_get_property(struct power_supply *psy, enum power_supply_property psp, union power_supply_propval *v)
{
	(void)psy;
	if (psp == POWER_SUPPLY_PROP_ONLINE) { v->intval = g_psy_wls_online; return 0; }
	return -EINVAL;
}
static int platform_class_buckchg_ops_get_usb_sns_volt(int id, int *v)
{ (void)id; if (g_buck_sns_write) *v = g_buck_sns_val; return g_buck_sns_ret; }
static int platform_class_buckchg_ops_get_bus_volt(int id, int *v)
{ (void)id; if (g_buck_bus_v_ret == 0) *v = g_buck_bus_v_val; return g_buck_bus_v_ret; }
static int platform_class_buckchg_ops_get_bus_curr(int id, int *v)
{ (void)id; if (g_buck_bus_i_ret == 0) *v = g_buck_bus_i_val; return g_buck_bus_i_ret; }
static int platform_class_buckchg_ops_get_input_curr_lmt(int id, int *v)
{ (void)id; if (g_buck_icl_ret == 0) *v = g_buck_icl_val; return g_buck_icl_ret; }
static int platform_class_wireless_get_vout_setted(int r, int *v)
{ (void)r; if (g_rx_vset_write) *v = g_rx_vset_val; return g_rx_vset_ret; }
static int platform_class_wireless_get_vout(int r, int *v)
{ (void)r; if (g_rx_vout_write) *v = g_rx_vout_val; return g_rx_vout_ret; }
static int platform_class_wireless_get_iout(int r, int *v)
{ (void)r; if (g_rx_iout_write) *v = g_rx_iout_val; return g_rx_iout_ret; }
static int platform_class_wireless_get_temp(int r, int *v)
{ (void)r; if (g_rx_temp_write) *v = g_rx_temp_val; return g_rx_temp_ret; }

struct usb_psy_info { int present; int online; };
struct wireless_psy_info { int present; int online; struct power_supply *wireless_psy; };
struct business_charger {
	bool bc12_active;
	bool wls_active;
	int wired_power_max;
	int wired_qucik_charge_type;
	int real_type;
	int is_eu_model;
	struct wireless_psy_info *wls_psy_info;
};
static bool is_batt_available(struct wireless_psy_info *info) { return info != NULL; }

#include "bus_chg.inc"
#include "usb_psy.inc"
#include "wls_psy.inc"

/* ---------------- Part 2: mca_basic_wireless ---------------- */
#define ADAPTER_NONE 0x00
#define ADAPTER_SDP 0x01
#define ADAPTER_CDP 0x02
#define ADAPTER_DCP 0x03
#define ADAPTER_QC2 0x05
#define ADAPTER_QC3 0x06
#define ADAPTER_PD 0x07
#define ADAPTER_AUTH_FAILED 0x08
#define ADAPTER_XIAOMI_QC3 0x09
#define ADAPTER_XIAOMI_PD 0x0a
#define ADAPTER_ZIMI_CAR_POWER 0x0b
#define ADAPTER_XIAOMI_PD_40W 0x0c
#define ADAPTER_VOICE_BOX 0x0d
#define ADAPTER_XIAOMI_PD_50W 0x0e
#define ADAPTER_XIAOMI_PD_60W 0x0f
#define ADAPTER_XIAOMI_PD_100W 0x10
#define ADAPTER_MAX 0x20
#define EXTERNAL_ADAPTER_DEFAULT 4
#define WLS_SSDEV_POWER_MAX_INVALID 0
#define WLS_SSDEV_POWER_MAX_20W 20
#define WLS_SSDEV_POWER_MAX_30W 30
#define WLS_SSDEV_POWER_MAX_50W 50
#define WLS_SSDEV_POWER_MAX_80W 80
#define MCA_WLS_CHG_SUPER_CHG_POWER 30
#define MCA_WLS_CHG_FLASH_CHG_POWER 20
#define ADP_ICON_TYPE_NORMAL 0
#define ADP_ICON_TYPE_FAST 1
#define ADP_ICON_TYPE_FLASH 2
#define ADP_ICON_TYPE_TURBO 3
#define ADP_ICON_TYPE_SUPER 4
#define MCA_EVENT_NOTIFY_SIZE 128

struct mca_event_notify_data { char *event; int event_len; };
struct strategy_wireless_dev {
	int online;
	int max_power;
	int published_max_power;
	int published_qc_type;
	bool batt_cold;
	bool batt_overhot;
	struct { struct { bool sailboat_tx; } compatible_info; } uuid_adapter_info[4];
	struct {
		int adapter_type;
		int epp;
		int tx_max_power;
		bool fc_flag;
		int qc_type;
		struct { int max_power; } wireless_power;
	} proc_data;
};
static int strategy_wireless_get_compatible_info(struct strategy_wireless_dev *i) { (void)i; return -1; }
static char g_uevents[8][128];
static int g_uevent_cnt = 0;
static void mca_event_report_uevent(struct mca_event_notify_data *d)
{
	if (g_uevent_cnt < 8 && d && d->event) {
		snprintf(g_uevents[g_uevent_cnt++], 128, "%s", d->event);
	}
}
static struct power_supply g_named_wls_psy = { 0 };
static int g_psy_changed_cnt = 0;
static int g_psy_put_cnt = 0;
static struct power_supply *power_supply_get_by_name(const char *name)
{
	if (name && strcmp(name, "wireless") == 0)
		return &g_named_wls_psy;
	return NULL;
}
static void power_supply_changed(struct power_supply *psy)
{
	if (psy == &g_named_wls_psy)
		g_psy_changed_cnt++;
}
static void power_supply_put(struct power_supply *psy)
{
	if (psy == &g_named_wls_psy)
		g_psy_put_cnt++;
}
#include "basic_wls.inc"

/* ---------------- Part 3: TCPC & PD DPM (#9) ---------------- */
#define SW_USB 0
#define SW_DFP_D 1
#define SW_UFP_D 2
#define MODE_DP_SNK 1
#define MODE_DP_SRC 2
#define MODE_DP_PIN_C 0x04
#define MODE_DP_PIN_D 0x08
#define MODE_DP_PIN_F 0x20
#define TCP_NOTIFY_IDX_MODE 1
#define TCP_NOTIFY_AMA_DP_STATE 1
#define TCP_NOTIFY_AMA_DP_ATTENTION 2
#define TCP_NOTIFY_AMA_DP_HPD_STATE 3
#define PD_ROLE_UFP 0
#define PD_ROLE_DFP 1
#define DPM_REACTION_DFP_FLOW_DELAY (1U << 0)
#define DPM_REACTION_DISCOVER_ID (1U << 1)
#define DPM_REACTION_DISCOVER_SVID (1U << 2)
#define DP_DFP_U_NONE 0
#define DP_DFP_U_ERR_DISCOVER_ID_TYPE 10
#define DP_DFP_U_ERR_DISCOVER_ID_NAK_TIMEOUT 11
#define DP_DFP_U_ERR_DISCOVER_SVID_NAK_TIMEOUT 12

struct tcp_notify {
	union {
		struct {
			uint8_t sel_config;
			uint8_t signal;
			uint8_t pin_assignment;
			uint8_t polarity;
			uint8_t active;
			uint8_t pad[3];
		} ama_dp_state;
		struct { uint8_t state; uint8_t pad[7]; } ama_dp_attention;
		struct { uint8_t irq; uint8_t state; uint8_t pad[6]; } ama_dp_hpd_state;
		uint8_t raw[16];
	};
};
struct dp_data { int dfp_u_state; };
struct pe_data {
	bool pe_ready;
	bool pd_traffic_idle;
	bool modal_operation;
	uint8_t dpm_svdm_retry_cnt;
	struct dp_data dp_data;
};
struct pd_port {
	uint8_t data_role;
	uint8_t dpm_charging_policy;
	uint8_t dpm_charging_policy_default;
	uint32_t dpm_reactions;
	struct pe_data pe_data;
};
struct tcpc_device { uint8_t typec_polarity; struct pd_port pd_port; };

static struct tcp_notify g_last_noti;
static int g_noti_cnt = 0;
static int g_noti_has_nonzero_pad = 0;
static int tcpc_check_notify_time(struct tcpc_device *t, struct tcp_notify *n, int idx, int state)
{
	(void)t; (void)idx; (void)state;
	g_last_noti = *n;
	g_noti_cnt++;
	if (n->raw[5] || n->raw[6] || n->raw[7] || n->raw[15])
		g_noti_has_nonzero_pad++;
	return 0;
}
static struct dp_data *pd_get_dp_data(struct pd_port *p) { return &p->pe_data.dp_data; }
static void pd_set_data_role(struct pd_port *p, uint8_t r) { p->data_role = r; }
static void dpm_reaction_set(struct pd_port *p, uint32_t m) { p->dpm_reactions |= m; }
static void dpm_reaction_clear(struct pd_port *p, uint32_t m) { p->dpm_reactions &= ~m; }
static int g_svdm_reset_cnt = 0, g_svdm_startup_cnt = 0, g_pe_informed_cnt = 0;
static bool svdm_reset_state(struct pd_port *p)
{
	g_svdm_reset_cnt++;
	p->dpm_charging_policy = p->dpm_charging_policy_default;
	return true;
}
static bool svdm_notify_pe_startup(struct pd_port *p)
{
	g_svdm_startup_cnt++;
	p->pe_data.dp_data.dfp_u_state = DP_DFP_U_NONE;
	return true;
}
static void PE_STATE_DPM_INFORMED(struct pd_port *p) { (void)p; g_pe_informed_cnt++; }
static int tcpci_report_hpd_state(struct tcpc_device *t, uint32_t s) { (void)t; (void)s; return 0; }

static __attribute__((noinline)) void dirty_stack(void)
{
	volatile unsigned char buf[256];
	for (size_t i = 0; i < sizeof(buf); ++i) buf[i] = 0xA5;
}

#include "tcpci_dp.inc"
#include "pd_dpm_drs.inc"

/* ---------------- Part 4: protocol_pd_manager DP cases (#9) ---------------- */
#define TYPEC_PORT_0 0
#define TYPEC_UNATTACHED 0
#define DR_HOST_TO_DEVICE 1
#define TCP_HRESET_SIGNAL_SEND 1
#define TCP_HRESET_SIGNAL_RECV 2
#define DP_MODE 1
#define USBDP_MODE 2
enum dp_hpd_event { DP_HPD_EVENT_PLUG_OUT = 0, DP_HPD_EVENT_PLUG_IN = 1, DP_HPD_EVENT_IRQ = 2 };
struct protocol_pd_manager { bool dp_hpd_high; };
static bool g_has_dp = false;
static unsigned int g_host_on_mode = 0;
static int g_host_on_cnt = 0;
static int g_hpd_seq[16];
static int g_hpd_seq_len = 0;
static void protocol_class_pd_set_has_dp(int p, bool v) { (void)p; g_has_dp = v; }
static void mca_xr_usb_queue_host_on(uint8_t pol, unsigned int mode, enum dp_hpd_event ev)
{ (void)pol; (void)ev; g_host_on_mode = mode; g_host_on_cnt++; }
static void mca_xr_usb_queue_dp_hpd(enum dp_hpd_event ev)
{ if (g_hpd_seq_len < 16) g_hpd_seq[g_hpd_seq_len++] = (int)ev; }

static void ppm_dispatch_dp(struct protocol_pd_manager *ppm, int ev, const struct tcp_notify *noti)
{
	switch (ev) {
#include "ppm_dp_cases.inc"
	default:
		break;
	}
}

/* ---------------- Part 5: xring-drm dp_hpd & dp_manage_power (#9) ---------------- */
enum dp_orientation { DP_ORIENTATION_OBSERVE = 0, DP_ORIENTATION_RESERVE = 1 };
enum dp_combo_mode { DP_COMBO_MODE_DP2 = 0, DP_COMBO_MODE_DP4 = 1 };
enum fsa_function { FSA_USBC_ORIENTATION_CC1 = 1, FSA_USBC_ORIENTATION_CC2 = 2, FSA_USBC_DISPLAYPORT_DISCONNECTED = 3 };
#define DP_DEVICE_ID_0 0
#define DP_UEVENT_REPORT_DELAY_MS 10
#define VOTER_DOZAP_DP 1
#define DPU_OBUF_SCENE_DP_PLUG_IN 1
struct dp_power;
struct dp_power_funcs { int (*on)(struct dp_power *); void (*off)(struct dp_power *); };
struct dp_power { int state; bool is_lpm_enable; struct dp_power_funcs *funcs; };
struct dp_display {
	struct {
		enum dp_hpd_event hpd;
		enum dp_combo_mode combo_mode;
		enum dp_orientation orientation;
		bool is_training_done;
	} status;
	struct dp_power *power;
	void *panel;
	void *connector;
};
struct dp_hpd {
	struct dp_display *display;
	bool first_on;
	bool last_off;
	int worker;
	struct { struct dp_display *display; bool is_hpd_high; int base; } delayed_work;
};
static int g_dp_prep = 0, g_dp_rel = 0, g_dp_vote = 0, g_dp_idle_dis = 0;
static int g_dp_link_ret = 0, g_dp_sink_req = 0, g_dp_pwr_off = 0, g_dp_uevent = 0;
static int g_fsa_calls = 0;
static enum fsa_function g_fsa_last = (enum fsa_function)0;
static struct dp_display *g_dp_disp = NULL;

static void dpu_idle_enable_ctrl(bool en) { if (!en) g_dp_idle_dis++; }
static void sys_state_doz2nor_vote(int v) { (void)v; g_dp_vote++; }
static void dp_hpd_hardware_prepare(struct dp_hpd *h) { (void)h; g_dp_prep++; }
static void dp_hpd_hardware_release(struct dp_hpd *h) { (void)h; g_dp_rel++; }
static int dp_hpd_link_on(struct dp_hpd *h, u8 *f) { (void)h; *f = 0; return g_dp_link_ret; }
static int dp_panel_refresh_edid(void *p, void *c, u8 f) { (void)p; (void)c; (void)f; return 0; }
static void dp_display_update_maxpclk(struct dp_display *d) { (void)d; }
static void dpu_obuf_scene_trigger_dp_plug(int s) { (void)s; }
static void kthread_queue_delayed_work(int *w, int *b, int d) { (void)w; (void)b; (void)d; g_dp_uevent++; }
static int dp_handle_sink_request(struct dp_display *d) { (void)d; g_dp_sink_req++; return 0; }
static struct dp_display *dp_display_get(int id) { (void)id; return g_dp_disp; }
static int fsa4480_switch_event_set(enum fsa_function ev) { g_fsa_calls++; g_fsa_last = ev; return 0; }
static void dp_hw_sctrl_set_g_combo_mode(enum dp_combo_mode m) { (void)m; }
static void dp_hw_sctrl_set_g_orientation(enum dp_orientation o) { (void)o; }

#include "dp_hpd_lane_e.inc"
#include "dp_disp_lane_e.inc"

static int dp_pwr_on_stub(struct dp_power *p) { (void)p; return 0; }
static void dp_pwr_off_stub(struct dp_power *p) { (void)p; g_dp_pwr_off++; }

int main(void)
{
	/* #8.1 business_charger NULL & zero-init */
	int out = 999;
	CHECK(business_charger_get_power_max(NULL, NULL) == -EINVAL, "bus_chg pmax NULL pdata");
	CHECK(business_charger_get_power_max(NULL, &out) == 0 && out == 0, "bus_chg pmax NULL charger zeroes out");
	out = 999;
	struct business_charger bc = { 0 };
	CHECK(business_charger_get_power_max(&bc, &out) == 0 && out == 0, "bus_chg pmax NULL wls_psy_info safe");
	struct wireless_psy_info wpi = { 0 };
	struct power_supply wpsy = { .drvdata = &wpi };
	wpi.wireless_psy = &wpsy;
	bc.wls_psy_info = &wpi;
	g_psy_wls_online = 1; g_wls_max_w = 15;
	CHECK(business_charger_get_power_max(&bc, &out) == 0 && out == 15, "bus_chg pmax reads wls 15W");
	out = 777;
	g_wls_online = 1; g_wls_qc_type = 4; g_wls_strat_write = 1;
	CHECK(business_charger_get_quick_charge_type(&bc, &out) == 0 && out == 4, "bus_chg qtype reads wls 4");
	out = 777;
	g_wls_online = 0;
	CHECK(business_charger_get_quick_charge_type(&bc, &out) == 0 && out == 0, "bus_chg qtype offline zeroes out");
	bc.bc12_active = true; bc.wls_active = true; bc.wired_power_max = 67; bc.wired_qucik_charge_type = 3;
	g_usb_online = 0; g_psy_wls_online = 1; g_wls_max_w = 50; g_wls_online = 1; g_wls_qc_type = 4;
	CHECK(business_charger_get_power_max(&bc, &out) == 0 && out == 50, "bus_chg stale wired bypassed for wls 50W");
	CHECK(business_charger_get_quick_charge_type(&bc, &out) == 0 && out == 4, "bus_chg stale wired qtype bypassed for wls");
	g_usb_online = 1;
	CHECK(business_charger_get_power_max(&bc, &out) == 0 && out == 67, "bus_chg active wired takes precedence over wls");
	g_usb_online = 0; g_wls_online = 0; g_psy_wls_online = 0;

	/* #8.2 usb_psy VOLTAGE_MAX mV -> uV and CURRENT_MAX mA -> uA */
	struct usb_psy_info upi = { 0 };
	struct power_supply upsy = { .drvdata = &upi };
	union power_supply_propval pv = { .intval = -1 };
	g_buck_sns_ret = 0; g_buck_sns_val = 5040; g_buck_sns_write = 1;
	CHECK(usb_psy_get_prop(&upsy, POWER_SUPPLY_PROP_VOLTAGE_MAX, &pv) == 0 && pv.intval == 5040000, "usb vmax 5040 mV -> 5040000 uV");
	g_buck_sns_val = 4500000;
	CHECK(usb_psy_get_prop(&upsy, POWER_SUPPLY_PROP_VOLTAGE_MAX, &pv) == 0 && pv.intval == 4500000, "usb vmax already uV preserved");
	g_buck_sns_ret = -EIO; g_buck_sns_val = 9999; pv.intval = 12345;
	CHECK(usb_psy_get_prop(&upsy, POWER_SUPPLY_PROP_VOLTAGE_MAX, &pv) == 0 && pv.intval == 0, "usb vmax err -> 0");
	g_buck_bus_v_ret = -EIO; g_buck_bus_v_val = 8888; pv.intval = 55;
	CHECK(usb_psy_get_prop(&upsy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &pv) == 0 && pv.intval == 0, "usb vnow err -> 0");
	g_usb_online = 0; g_buck_icl_ret = 0; g_buck_icl_val = 2000; pv.intval = 99;
	CHECK(usb_psy_get_prop(&upsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 0, "usb imax offline -> 0");
	g_usb_online = 1; g_buck_icl_val = 2000;
	CHECK(usb_psy_get_prop(&upsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 2000000, "usb imax 2000 mA -> 2000000 uA");
	g_buck_icl_val = 3000000;
	CHECK(usb_psy_get_prop(&upsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 3000000, "usb imax already uA preserved");
	g_buck_icl_ret = -EIO; g_buck_icl_val = 1500; pv.intval = 77;
	CHECK(usb_psy_get_prop(&upsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 0, "usb imax err -> 0");
	g_usb_online = 0; g_buck_icl_ret = 0; g_buck_icl_val = 0;

	/* #8.3 wireless_psy uV/uA/tenths-C + RX zero-init guard */
	wpi.online = 1; g_wls_strat_write = 1; g_wls_max_w = 50;
	g_rx_vset_val = 20000; g_rx_vset_ret = 0; g_rx_vset_write = 1;
	g_rx_vout_val = 19800; g_rx_vout_ret = 0; g_rx_vout_write = 1;
	g_rx_iout_val = 2400;  g_rx_iout_ret = 0; g_rx_iout_write = 1;
	g_rx_temp_val = 36;    g_rx_temp_ret = 0; g_rx_temp_write = 1;
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_VOLTAGE_MAX, &pv) == 0 && pv.intval == 20000000, "wls vmax 20V uV");
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 2500000, "wls imax 50W/20V = 2500000 uA");
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &pv) == 0 && pv.intval == 19800000, "wls vnow 19800 mV -> uV");
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_CURRENT_NOW, &pv) == 0 && pv.intval == 2400000, "wls inow 2400 mA -> uA");
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_TEMP, &pv) == 0 && pv.intval == 360, "wls temp 36C -> 360");
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_TYPE, &pv) == 0 && pv.intval == POWER_SUPPLY_TYPE_WIRELESS, "wls type WIRELESS");
	g_rx_vset_val = 5000;
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_VOLTAGE_MAX, &pv) == 0 && pv.intval == 20000000, "wls vmax 50W nominal 20V when vset<nom");
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 2500000, "wls imax 50W/20V nominal = 2500000 uA");
	g_wls_max_w = 240; g_rx_vset_val = 0;
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 5000000, "wls imax clamp 5A");
	g_wls_max_w = 15; g_rx_vset_val = 0; g_rx_vout_val = 12000;
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_VOLTAGE_MAX, &pv) == 0 && pv.intval == 11000000, "wls vmax 15W nominal 11V");
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 1363636, "wls imax 15W/11V nominal = 1363636 uA");
	g_rx_vset_val = 12000;
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 1250000, "wls imax 15W/12V vset>=nom = 1250000 uA");
	/* nuvolta_1652 returns 0 without writing out when !rx_ready */
	g_rx_vout_write = 0; g_rx_iout_write = 0; g_rx_temp_write = 0; g_rx_vset_write = 0;
	pv.intval = 777777;
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &pv) == 0 && pv.intval == 0, "wls vnow no-write -> 0");
	pv.intval = 777777;
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 1363636, "wls imax no-write uses nominal when max_w=15");
	g_wls_max_w = 0; pv.intval = 777777;
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_CURRENT_MAX, &pv) == 0 && pv.intval == 0, "wls imax no-write & max_w=0 -> 0");
	wpi.online = 0; g_rx_vout_write = 1; g_rx_vset_write = 1;
	CHECK(wireless_psy_get_prop(&wpsy, POWER_SUPPLY_PROP_VOLTAGE_MAX, &pv) == 0 && pv.intval == 0, "wls offline vmax 0");

	/* #8.4 strategy_wireless_get_max_power + qc_type + notify */
	struct strategy_wireless_dev sw = { 0 };
	sw.max_power = 50;
	CHECK(strategy_wireless_get_max_power(&sw) == 0, "wls offline max_power 0");
	sw.online = 1;
	CHECK(strategy_wireless_get_max_power(&sw) == 5, "wls Qi BPP default 5W");
	sw.proc_data.fc_flag = true; sw.proc_data.adapter_type = ADAPTER_PD;
	CHECK(strategy_wireless_get_max_power(&sw) == 10, "wls BPP+ PD 10W");
	sw.proc_data.adapter_type = ADAPTER_QC3;
	CHECK(strategy_wireless_get_max_power(&sw) == 10, "wls BPP+ QC3 10W");
	sw.proc_data.epp = 1; sw.proc_data.tx_max_power = 15; sw.proc_data.adapter_type = 0; sw.proc_data.fc_flag = false;
	CHECK(strategy_wireless_get_max_power(&sw) == 15, "wls EPP 15W");
	sw.proc_data.tx_max_power = 80;
	CHECK(strategy_wireless_get_max_power(&sw) == 50, "wls EPP clamped to info->max_power 50W");
	sw.proc_data.adapter_type = ADAPTER_XIAOMI_PD_50W;
	CHECK(strategy_wireless_get_max_power(&sw) == 50, "wls Xiaomi 50W");
	sw.batt_cold = true;
	strategy_wireless_update_quick_charge_type(&sw);
	CHECK(sw.proc_data.wireless_power.max_power == 50 && sw.proc_data.qc_type == ADP_ICON_TYPE_NORMAL &&
	      sw.published_max_power == 50 && sw.published_qc_type == ADP_ICON_TYPE_NORMAL, "wls cold keeps max_power=50, qc=NORMAL");
	sw.batt_cold = false; sw.proc_data.adapter_type = 0; sw.proc_data.tx_max_power = 15;
	g_uevent_cnt = 0; g_psy_changed_cnt = 0; g_psy_put_cnt = 0;
	int pm = sw.proc_data.wireless_power.max_power, pq = sw.proc_data.qc_type;
	strategy_wireless_update_quick_charge_type(&sw);
	CHECK(sw.proc_data.wireless_power.max_power == 15 && sw.proc_data.qc_type == ADP_ICON_TYPE_FAST &&
	      sw.published_max_power == 15 && sw.published_qc_type == ADP_ICON_TYPE_FAST, "wls 15W -> FAST icon");
	strategy_wireless_notify_power_changed(&sw, pm, pq, false);
	CHECK(g_uevent_cnt == 2 && strcmp(g_uevents[0], "POWER_SUPPLY_QUICK_CHARGE_TYPE=1") == 0 &&
	      strcmp(g_uevents[1], "POWER_SUPPLY_WLS_MAX_POWER=15") == 0 &&
	      g_psy_changed_cnt == 1 && g_psy_put_cnt == 1, "wls notify emits qc + max_power + psy changed");
	g_uevent_cnt = 0; g_psy_changed_cnt = 0; g_psy_put_cnt = 0;
	strategy_wireless_notify_power_changed(&sw, 15, 1, false);
	CHECK(g_uevent_cnt == 0 && g_psy_changed_cnt == 0 && g_psy_put_cnt == 0, "wls notify skips duplicate");

	/* #9.1 tcpci_dp_configure */
	struct tcpc_device tcpc = { .typec_polarity = 1 };
	g_noti_cnt = 0; g_noti_has_nonzero_pad = 0;
	dirty_stack();
	tcpci_dp_configure(&tcpc, 0x00100000); /* SW_USB */
	CHECK(g_last_noti.ama_dp_state.sel_config == SW_USB && g_last_noti.ama_dp_state.active == 0 &&
	      g_last_noti.ama_dp_state.pin_assignment == 0 && g_noti_has_nonzero_pad == 0, "tcpci SW_USB active=0 pin=0 zero-init");
	dirty_stack();
	tcpci_dp_configure(&tcpc, 0x00100003); /* reserved default -> SW_USB */
	CHECK(g_last_noti.ama_dp_state.sel_config == SW_USB && g_last_noti.ama_dp_state.active == 0, "tcpci default -> SW_USB active=0");
	dirty_stack();
	tcpci_dp_configure(&tcpc, (MODE_DP_PIN_D << 16) | MODE_DP_SRC);
	CHECK(g_last_noti.ama_dp_state.sel_config == SW_UFP_D && g_last_noti.ama_dp_state.active == 1 &&
	      g_last_noti.ama_dp_state.pin_assignment == MODE_DP_PIN_D, "tcpci UFP_D active=1 pin D");
	dirty_stack();
	tcpci_dp_configure(&tcpc, (MODE_DP_PIN_C << 16) | MODE_DP_SNK);
	CHECK(g_last_noti.ama_dp_state.sel_config == SW_DFP_D && g_last_noti.ama_dp_state.active == 1 &&
	      g_last_noti.ama_dp_state.pin_assignment == MODE_DP_PIN_C && g_noti_cnt == 4, "tcpci DFP_D fallback >>16 pin C");

	/* #9.2 pd_dpm_drs_change_role */
	struct pd_port pp = { 0 };
	pp.dpm_charging_policy = 0x42; pp.dpm_charging_policy_default = 0x11;
	pp.pe_data.dp_data.dfp_u_state = DP_DFP_U_ERR_DISCOVER_ID_NAK_TIMEOUT;
	g_svdm_reset_cnt = g_svdm_startup_cnt = g_pe_informed_cnt = 0;
	pd_dpm_drs_change_role(&pp, PD_ROLE_DFP);
	CHECK(g_svdm_reset_cnt == 1 && g_svdm_startup_cnt == 1 && pp.dpm_charging_policy == 0x42 &&
	      pp.pe_data.dpm_svdm_retry_cnt == 1 &&
	      (pp.dpm_reactions & (DPM_REACTION_DISCOVER_ID | DPM_REACTION_DISCOVER_SVID)) ==
	      (DPM_REACTION_DISCOVER_ID | DPM_REACTION_DISCOVER_SVID), "drs DFP recovers ID NAK preserving policy");
	pp.pe_data.dp_data.dfp_u_state = DP_DFP_U_ERR_DISCOVER_SVID_NAK_TIMEOUT;
	pd_dpm_drs_change_role(&pp, PD_ROLE_DFP);
	CHECK(g_svdm_reset_cnt == 2 && pp.pe_data.dpm_svdm_retry_cnt == 2, "drs DFP recovers SVID NAK");
	pp.pe_data.dp_data.dfp_u_state = DP_DFP_U_ERR_DISCOVER_ID_NAK_TIMEOUT;
	pd_dpm_drs_change_role(&pp, PD_ROLE_DFP);
	CHECK(g_svdm_reset_cnt == 2, "drs DFP stops at CONFIG_USB_PD_DPM_SVDM_RETRY");
	pp.pe_data.dpm_svdm_retry_cnt = 0;
	pp.pe_data.dp_data.dfp_u_state = DP_DFP_U_ERR_DISCOVER_ID_TYPE;
	pd_dpm_drs_change_role(&pp, PD_ROLE_DFP);
	CHECK(g_svdm_reset_cnt == 2, "drs DFP skips non-transient ID_TYPE");
	pp.pe_data.dp_data.dfp_u_state = DP_DFP_U_ERR_DISCOVER_ID_NAK_TIMEOUT;
	pp.pe_data.modal_operation = true;
	pd_dpm_drs_change_role(&pp, PD_ROLE_DFP);
	CHECK(g_svdm_reset_cnt == 2, "drs DFP skips when modal_operation active");
	pp.pe_data.modal_operation = false;
	pd_dpm_drs_change_role(&pp, PD_ROLE_UFP);
	CHECK(g_svdm_reset_cnt == 2, "drs UFP never re-arms");

	/* #9.3 protocol_pd_manager HPD 6-case + pin D/F/C + active=0 */
	struct protocol_pd_manager ppm = { 0 };
	struct tcp_notify n = { 0 };
	g_hpd_seq_len = 0; g_has_dp = false; g_host_on_cnt = 0;
	n.ama_dp_state.active = 1; n.ama_dp_state.pin_assignment = MODE_DP_PIN_F;
	ppm_dispatch_dp(&ppm, TCP_NOTIFY_AMA_DP_STATE, &n);
	CHECK(g_has_dp && g_host_on_mode == USBDP_MODE && !ppm.dp_hpd_high, "ppm pin F -> USBDP_MODE");
	n.ama_dp_state.pin_assignment = MODE_DP_PIN_D;
	ppm_dispatch_dp(&ppm, TCP_NOTIFY_AMA_DP_STATE, &n);
	CHECK(g_host_on_mode == USBDP_MODE, "ppm pin D -> USBDP_MODE");
	n.ama_dp_state.pin_assignment = MODE_DP_PIN_C;
	ppm_dispatch_dp(&ppm, TCP_NOTIFY_AMA_DP_STATE, &n);
	CHECK(g_host_on_mode == DP_MODE && g_host_on_cnt == 3, "ppm pin C -> DP_MODE");
	/* H9-1: state=1, irq=1 on initial plug -> PLUG_IN then IRQ! */
	memset(&n, 0, sizeof(n));
	n.ama_dp_hpd_state.state = 1; n.ama_dp_hpd_state.irq = 1;
	ppm_dispatch_dp(&ppm, TCP_NOTIFY_AMA_DP_HPD_STATE, &n);
	CHECK(ppm.dp_hpd_high && g_hpd_seq_len == 2 &&
	      g_hpd_seq[0] == DP_HPD_EVENT_PLUG_IN && g_hpd_seq[1] == DP_HPD_EVENT_IRQ, "ppm H9-1 state=1 irq=1 -> PLUG_IN then IRQ");
	/* state=1, irq=1 while already high -> IRQ only */
	g_hpd_seq_len = 0;
	ppm_dispatch_dp(&ppm, TCP_NOTIFY_AMA_DP_HPD_STATE, &n);
	CHECK(g_hpd_seq_len == 1 && g_hpd_seq[0] == DP_HPD_EVENT_IRQ, "ppm high irq=1 -> IRQ");
	/* state=1, irq=0 while already high -> PLUG_IN (retry hook) */
	g_hpd_seq_len = 0; n.ama_dp_hpd_state.irq = 0;
	ppm_dispatch_dp(&ppm, TCP_NOTIFY_AMA_DP_HPD_STATE, &n);
	CHECK(g_hpd_seq_len == 1 && g_hpd_seq[0] == DP_HPD_EVENT_PLUG_IN, "ppm high irq=0 -> PLUG_IN");
	/* state=0, irq=1 -> PLUG_OUT only, clears dp_hpd_high */
	g_hpd_seq_len = 0; n.ama_dp_hpd_state.state = 0; n.ama_dp_hpd_state.irq = 1;
	ppm_dispatch_dp(&ppm, TCP_NOTIFY_AMA_DP_HPD_STATE, &n);
	CHECK(!ppm.dp_hpd_high && g_hpd_seq_len == 1 && g_hpd_seq[0] == DP_HPD_EVENT_PLUG_OUT, "ppm state=0 irq=1 -> PLUG_OUT");
	/* active=0 clears both has_dp and dp_hpd_high */
	ppm.dp_hpd_high = true; g_has_dp = true;
	memset(&n, 0, sizeof(n)); n.ama_dp_state.active = 0;
	ppm_dispatch_dp(&ppm, TCP_NOTIFY_AMA_DP_STATE, &n);
	CHECK(!ppm.dp_hpd_high && !g_has_dp, "ppm active=0 clears dp_hpd_high and has_dp");

	/* #9.4 dp_hpd retry without double-vote + dp_manage_power(false) FSA reset */
	struct dp_power_funcs pfuncs = { .on = dp_pwr_on_stub, .off = dp_pwr_off_stub };
	struct dp_power dpwr = { .funcs = &pfuncs };
	struct dp_display disp = { .status = { .hpd = DP_HPD_EVENT_PLUG_OUT }, .power = &dpwr };
	struct dp_hpd hpd = { .display = &disp };
	g_dp_disp = &disp;
	g_dp_link_ret = -EIO;
	dp_hpd_handle_plug_in(&hpd);
	CHECK(disp.status.hpd == DP_HPD_EVENT_PLUG_IN && !disp.status.is_training_done &&
	      g_dp_vote == 1 && g_dp_idle_dis == 1 && g_dp_prep == 1 && g_dp_rel == 0 && g_dp_uevent == 0,
	      "dp_hpd initial fail votes once");
	g_dp_link_ret = 0;
	dp_hpd_handle_irq(&hpd);
	CHECK(disp.status.is_training_done && g_dp_vote == 1 && g_dp_idle_dis == 1 &&
	      g_dp_rel == 1 && g_dp_prep == 2 && g_dp_uevent == 1 && g_dp_sink_req == 0,
	      "dp_hpd irq before trained retries without double vote");
	dp_hpd_handle_irq(&hpd);
	CHECK(g_dp_sink_req == 1 && g_dp_prep == 2, "dp_hpd irq after trained calls sink request");
	dp_hpd_handle_plug_in(&hpd);
	CHECK(g_dp_prep == 2 && g_dp_rel == 1, "dp_hpd plug_in after trained is no-op");
	g_dp_pwr_off = 0; g_fsa_calls = 0; g_fsa_last = (enum fsa_function)0;
	CHECK(dp_manage_power(false, DP_ORIENTATION_OBSERVE, DP_MODE) == 0 &&
	      g_dp_pwr_off == 1 && g_fsa_calls == 1 && g_fsa_last == FSA_USBC_DISPLAYPORT_DISCONNECTED,
	      "dp_manage_power(false) calls fsa4480 DISCONNECTED");

	printf("R8R8_LANE_E_KMOD_SUMMARY pass=%d fail=%d\n", g_pass, g_fail);
	return (g_fail == 0) ? 0 : 42;
}
