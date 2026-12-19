// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode host test suite for R8-r7 DP stack alignment (D1..D10).
 * Functions are extracted directly from the repository by test_r8r7_runner.py.
 */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define __iomem
#define EPROBE_DEFER 517
#define GFP_KERNEL 0
#define HZ 250
#define BIT(n) (1U << (n))
#define BITS_MASK(s, l) (((1U << (l)) - 1U) << (s))
#define GET_BITS_VAL(v, s, l) (((v) >> (s)) & ((1U << (l)) - 1U))
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define MAX_ERRNO 4095
#define IS_ERR_VALUE(x) ((unsigned long)(void *)(x) >= (unsigned long)-MAX_ERRNO)
static inline void *ERR_PTR(long e) { return (void *)e; }
static inline long PTR_ERR(const void *p) { return (long)p; }
static inline bool IS_ERR(const void *p) { return IS_ERR_VALUE((unsigned long)p); }
static inline bool IS_ERR_OR_NULL(const void *p) { return !p || IS_ERR_VALUE((unsigned long)p); }
#define ZERO_OR_NULL_PTR(x) ((unsigned long)(x) <= 16UL)
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define DP_TIMING_VFP_NEED_DISABLE_DPU_TOP_AUTO_CG_VAL 1
typedef pthread_mutex_t spinlock_t;
#define spin_lock_irqsave(l, f) do { (f) = 0; pthread_mutex_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); pthread_mutex_unlock(l); } while (0)

#define ASIC 1
#define CONFIG_SWITCH_FSA4480 1
#define IS_ENABLED(x) (x)

static int g_checks, g_fails;
#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "[FAIL] %s:%d: %s\n", __func__, __LINE__, msg); \
		g_fails++; \
	} \
} while (0)

static int g_info_cnt, g_warn_cnt, g_err_cnt, g_dbg_cnt;
#define DP_INFO(fmt, ...)  do { g_info_cnt++;  (void)(fmt); } while (0)
#define DP_WARN(fmt, ...)  do { g_warn_cnt++;  (void)(fmt); } while (0)
#define DP_ERROR(fmt, ...) do { g_err_cnt++;   (void)(fmt); } while (0)
#define DP_DEBUG(fmt, ...) do { g_dbg_cnt++;   (void)(fmt); } while (0)

static void *kzalloc(size_t sz, int gfp) { (void)gfp; return calloc(1, sz); }
static void kfree(const void *p) { free((void *)p); }
static void *kmemdup(const void *src, size_t len, int gfp)
{
	void *p;
	(void)gfp;
	if (!src)
		return NULL;
	p = malloc(len);
	if (p)
		memcpy(p, src, len);
	return p;
}

/* Constants */
#define EXT_SDP_TX_VG_SOFT_RESET_OFFSET 0x00c8
#define IP_RST_DPTX_PHY_N_SHIFT 6
#define DP_MUX_SEL_CFG_OFFSET 0x0014
#define DPTX_IPI_INPUT_DPU 0
#define CFG_DPTX_IPI_MUX_SEL_SHIFT 1
#define CFG_DPTX_IPI_MUX_SEL_LEN 1
#define DPTX_AUX_CFG_OFFSET 0x00ec
#define DP_AUX_HYS_TUNE_SHIFT 6
#define DP_AUX_HYS_TUNE_LEN 2
#define DP_AUX_VOD_TUNE_SHIFT 10
#define DP_AUX_VOD_TUNE_LEN 1
#define DP_AUX_CTRL_SHIFT 0
#define DP_AUX_CTRL_LEN 4
#define DP_AUX_PWDNB_SHIFT 9
#define DP_AUX_PWDNB_LEN 1

#define CCTL_OFFSET 0x200
#define ENHANCE_FRAMING_EN_SHIFT 1
#define ENHANCE_FRAMING_EN_LEN 1
#define DP_INTR_AUX (BIT(1) | BIT(3))
#define DPTX_MODULE_CONTROLLER BIT(0)
#define DPTX_MODULE_PHY BIT(1)
#define DPTX_MODULE_AUX BIT(4)
#define DP_MAXPCLKREQ_PLL_OFF_REF_CLK_OFF 0x0
#define DP_MAXPCLKREQ_PLL_ON_REF_CLK_ON 0x3
#define PHY_POWERDOWN_STATE_POWER_ON 0
#define PHY_POWERDOWN_STATE_POWER_DOWN 3

#define HSS1_CRG_ADDRESS 0xE1A83000
#define HSS1_CRG_SIZE 4096
#define CR_APB_ADDRESS 0xE1800000
#define CR_APB_SIZE 0x40000

#define FID_BL31_DPU_DP_POWER_ENABLE 0xc3001704
#define SMC_ID_POWER_ON 1
#define SMC_ID_POWER_OFF 2
#define DP_DEVICE_ID_0 0
#define DP_MODE 2
#define USBDP_MODE 3
#define DPU_PARTITION_0 0
#define VOTER_DOZAP_DP 1
#define DPU_OBUF_SCENE_DP_PLUG_IN 1
#define DP_UEVENT_REPORT_DELAY_MS 10

#define DP_RECEIVER_CAP_SIZE 16
#define DP_LTTPR_COMMON_CAP_SIZE 8
#define SINK_DSC_CAP_SIZE 16
#define DP_LINK_STATUS_SIZE 6
#define DP_LANE_COUNT_MAX 4
#define MAX_VOLTAGE_SWING_LEVEL 3
#define MAX_PRE_EMPHASIS_LEVEL 3
#define DP_TRAIN_PRE_EMPHASIS_SHIFT 3
#define DP_LINK_TRAINING_CR_RETRY_CNT 5
#define DP_LINK_TRAINING_CR_NOT_UPDATED_CNT 5
#define DP_DPCD_REV 0
#define DP_FEC_CAPABILITY 0x090
#define DP_DSC_SUPPORT 0x060
#define DP_DPRX_FEATURE_ENUMERATION_LIST 0x2210
#define DP_VSC_EXT_CEA_SDP_SUPPORTED BIT(3)
#define DP_VSC_EXT_CEA_SDP_CHAINING_SUPPORTED BIT(4)
#define DP_MAX_EXT_SDP_COUNT 4
#define DP_SDP_PAYLOAD_SIZE 32
#define DP_SET_POWER 0x600
#define DP_SET_POWER_D0 0x1
#define DP_SET_POWER_D3 0x2
#define DP_PHY_REPEATER_MODE 0xf0003
#define DP_PHY_REPEATER_MODE_TRANSPARENT 0x55
#define DP_FEC_CONFIGURATION 0x120
#define DP_DOWNSPREAD_CTRL 0x107
#define DP_SPREAD_AMP_0_5 0x10
#define DP_MAIN_LINK_CHANNEL_CODING_SET 0x108
#define DP_SET_ANSI_8B10B 0x1
#define EDID_LENGTH 128

#define AUX_REPLY_TIMEOUT_32MS 32000
#define AUX_REQ_WRITE 0x0
#define AUX_REQ_READ 0x1
#define AUX_REPLY_ACK 0x0
#define AUX_REPLY_DEFER 0x2
#define AUX_REPLY_I2C_DEFER 0x8

static const char *const dp_aux_rw_str[] = { "write", "read", "wsu" };

enum dp_combo_mode { DP_COMBO_MODE_DP2 = 0, DP_COMBO_MODE_DP4 = 1 };
enum dp_orientation { DP_ORIENTATION_OBSERVE = 0, DP_ORIENTATION_RESERVE = 1 };
enum dp_lane_count { DP_LANE_COUNT_1 = 1, DP_LANE_COUNT_2 = 2, DP_LANE_COUNT_4 = 4 };
enum dp_link_rate { DP_LINK_RATE_RBR = 0, DP_LINK_RATE_HBR = 1, DP_LINK_RATE_HBR2 = 2, DP_LINK_RATE_HBR3 = 3 };
enum dp_power_state { DP_POWER_STATE_OFF = 0, DP_POWER_STATE_ON = 1 };
enum dp_hpd_event { DP_HPD_EVENT_PLUG_IN = 0, DP_HPD_EVENT_PLUG_OUT = 1, DP_HPD_EVENT_IRQ = 2, DP_HPD_EVENT_MAX = 3 };
enum dp_training_pattern { TPS_IDLE = 0, TPS_TPS1 = 1, TPS_TPS2 = 2 };
enum fsa_function { FSA_USBC_ORIENTATION_CC1 = 0, FSA_USBC_ORIENTATION_CC2 = 1, FSA_USBC_DISPLAYPORT_DISCONNECTED = 2 };

struct dpu_hw_blk { void *iomem_base; u32 base_addr; u32 blk_len; int id; };
struct dp_blk_cap { void *vaddr; u32 paddr; u32 len; };
struct arm_smccc_res { long a0, a1, a2, a3; };
struct device { int dummy; };
struct regulator { int enabled; };
struct i2c_adapter { int dummy; };
struct drm_dp_aux { struct i2c_adapter ddc; };
struct drm_connector { const struct edid *edid_prop; int edid_prop_updates; int hdr_updates; };
struct edid { u8 bytes[126]; u8 extensions; u8 checksum; };
struct drm_edid { const struct edid *raw; bool freed; };
struct completion { int done; };
struct kthread_worker { int dummy; };
struct kthread_delayed_work { int queued; unsigned long delay; };
struct dp_hpd_delayed_work { struct kthread_delayed_work base; struct dp_display *display; bool is_hpd_high; };
struct ratelimit_state { int dummy; };
#define DEFINE_RATELIMIT_STATE(name, iv, burst) struct ratelimit_state name = { 0 }

/* Trace log */
enum ev_kind {
	EV_REG_W = 1, EV_BIT_W, EV_USLEEP, EV_MDELAY, EV_MSLEEP,
	EV_CTRL_RST, EV_WAIT_PHY, EV_PLL_REQ, EV_AUX_EN, EV_SET_LC,
	EV_RESET_LAST_LR, EV_HPD_TRIG, EV_DEF_CFG, EV_IRQ_EN,
	EV_LANE_PWR, EV_SET_LCLR, EV_ENABLE_INTR, EV_REG_EN, EV_REG_DIS,
	EV_SMC, EV_ENH_FRAME, EV_ENH_FRAME_FEC, EV_TRAIN_START,
	EV_REFRESH_EDID, EV_OBUF_PLUG, EV_QUEUE_HPD, EV_DPCD_WR,
};
struct ev { int kind; u32 a, b, c; };
static struct ev g_ev[512];
static int g_ev_n;
static void rec(int k, u32 a, u32 b, u32 c)
{
	if (g_ev_n < 512) {
		g_ev[g_ev_n].kind = k;
		g_ev[g_ev_n].a = a;
		g_ev[g_ev_n].b = b;
		g_ev[g_ev_n].c = c;
		g_ev_n++;
	}
}
static void ev_reset(void) { g_ev_n = 0; g_info_cnt = g_warn_cnt = g_err_cnt = g_dbg_cnt = 0; }

#define DP_REG_WRITE(hw, off, val) rec(EV_REG_W, (u32)(off), (u32)(val), (u32)(hw)->id)
#define DP_BIT_WRITE(hw, off, val, sh, ln) do { (void)(hw); rec(EV_BIT_W, (u32)(off), (u32)(val), ((u32)(sh) << 8) | (u32)(ln)); } while (0)
static void usleep_range(unsigned long a, unsigned long b) { rec(EV_USLEEP, (u32)a, (u32)b, 0); }
static void DPU_MDELAY(unsigned long ms) { rec(EV_MDELAY, (u32)ms, 0, 0); }
static void msleep(unsigned int ms) { rec(EV_MSLEEP, ms, 0, 0); }
static unsigned long usecs_to_jiffies(unsigned long u) { return u / 4000; }
static unsigned long msecs_to_jiffies(unsigned long m) { return m; }

static int g_ratelimit_budget = 100;
static int __ratelimit(struct ratelimit_state *rs)
{
	(void)rs;
	if (g_ratelimit_budget > 0) {
		g_ratelimit_budget--;
		return 1;
	}
	return 0;
}

/* Mockable hooks */
static int g_wait_phy_ret;
static int g_reset_mod_ret;
static int g_pll_req_ret;
static int g_lane_pwr_ret;
static int g_reg_get_err;
static int g_reg_en_ret;
static long g_smc_on_ret, g_smc_off_ret;
static int g_fsa_ret;
static int g_ipi_clk_ret;
static _Atomic int g_dpu_pwr_cnt, g_dpu_pwr_get, g_dpu_pwr_put, g_dpu_pwr_underflow;
static _Atomic int g_ipi_clk_off_cnt, g_vid_irq_off_cnt, g_tmg_en_off_cnt, g_ctrl_vid_off_cnt;
static int g_prep_vid_cnt, g_clear_vid_cnt, g_self_test_cnt, g_top_cg_dis_cnt;
static int g_lpm_en_cnt, g_lpm_dis_cnt, g_cancel_lp_work_cnt;
static bool g_link_status_ok = true;
static bool g_ioremap_fail;
static int g_iounmap_cnt;
static int g_wait_compl_ret = 1;
static int g_dpcd_d3_ret = 1;
static int g_dpcd_d0_fail_times;
static int g_dpcd_d0_calls;
static int g_dpcd_caps_ret;
static int g_lttpr_read_ret;
static int g_lttpr_cnt_ret;
static ssize_t g_fec_rd_ret = 1;
static ssize_t g_dsc_rd_ret = 16;
static ssize_t g_feat_rd_ret = 1;
static u8 g_feat_val;
static int g_train_ret;
static struct edid *g_full_edid;
static struct drm_edid *g_base_drm_edid;
static bool g_saw_training_done_in_edid;
static int g_parse_cta_calls;
static int g_hpd_event_calls;
static int g_hpd_last_event = -1;

/* Forward structs */
struct dp_hw_hss1_ops { int dummy; };
struct dp_hw_hss1 { struct dpu_hw_blk hw; struct dp_hw_hss1_ops *ops; };
static struct dp_hw_hss1_ops dp_hw_hss1_ops;

struct dp_hw_msgbus_ops { int dummy; };
struct dp_hw_msgbus { struct dpu_hw_blk hw; struct dp_hw_msgbus_ops *ops; };
static struct dp_hw_msgbus_ops dp_hw_msgbus_ops;
static struct dpu_hw_blk cr_hw;

struct dp_hw_sctrl_ops {
	int (*pll_request)(struct dpu_hw_blk *, u8);
	void (*aux_enable)(struct dpu_hw_blk *, bool);
	void (*hpd_trigger)(struct dpu_hw_blk *, bool);
};
struct dp_hw_sctrl { struct dpu_hw_blk hw; struct dp_hw_sctrl_ops *ops; };

struct dp_hw_ctrl_ops {
	int (*reset_module)(struct dpu_hw_blk *, struct dpu_hw_blk *, u32);
	void (*prepare_combo_mode)(struct dpu_hw_blk *, struct dpu_hw_blk *);
	void (*default_config)(struct dpu_hw_blk *);
	int (*set_per_lane_power_mode)(struct dpu_hw_blk *, struct dpu_hw_blk *, u8);
	int (*set_lane_count_link_rate)(struct dpu_hw_blk *, struct dpu_hw_blk *,
			struct dpu_hw_blk *, enum dp_lane_count, enum dp_link_rate);
	void (*enable_intr)(struct dpu_hw_blk *, u32, bool);
	void (*write_aux_data)(struct dpu_hw_blk *, u8 *, u8);
	void (*read_aux_data)(struct dpu_hw_blk *, u8 *, u8);
	void (*send_aux_request)(struct dpu_hw_blk *, u8, u32, u8);
	void (*enable_enhance_framing)(struct dpu_hw_blk *, bool);
	void (*enable_enhance_frame_with_fec)(struct dpu_hw_blk *, bool);
	void (*disable_ssc)(struct dpu_hw_blk *, bool);
	void (*enable_xmit)(struct dpu_hw_blk *, enum dp_lane_count, bool);
};
struct dp_hw_ctrl { struct dpu_hw_blk hw; struct dp_hw_ctrl_ops *ops; };

struct dp_hw_tmg_ops {
	void (*config)(struct dpu_hw_blk *, void *, int, bool);
	void (*enable)(struct dpu_hw_blk *, bool);
};
struct dp_hw_tmg { struct dpu_hw_blk hw; struct dp_hw_tmg_ops *ops; };
struct dp_hw_modules {
	struct dp_hw_ctrl *hw_ctrl;
	struct dp_hw_sctrl *hw_sctrl;
	struct dp_hw_msgbus *hw_msgbus;
	struct dp_hw_tmg *hw_tmg;
};

struct dp_power;
struct dp_power_funcs {
	int (*on)(struct dp_power *);
	void (*off)(struct dp_power *);
	void (*lpm_enable)(struct dp_power *);
	void (*lpm_disable)(struct dp_power *);
};
struct dp_power {
	enum dp_power_state state;
	bool is_lpm_enable;
	struct dp_hw_hss1 *hw_hss1;
	struct dp_hw_sctrl *hw_sctrl;
	struct dp_hw_ctrl *hw_ctrl;
	struct dp_display *display;
	struct regulator *media1_supply;
	struct dp_power_funcs *funcs;
};
static struct dp_power_funcs dp_power_funcs;

struct dp_aux_request_info {
	bool is_i2c, is_mot;
	u8 rw, request;
	size_t size;
	u8 *buffer;
	u32 address;
};
struct dp_aux {
	struct drm_dp_aux base;
	struct dp_aux_request_info request_info;
	struct completion reply_completed;
	struct dp_hw_ctrl *hw_ctrl;
	struct dp_display *display;
};

struct dp_link_caps_sink {
	u8 max_lane_count, max_link_rate;
	bool fec_supported, ssc_supported, enhance_frame_supported;
};
struct dsc_caps_sink { bool dsc_supported; };
struct dp_audio_cta_blk { bool basic_audio_supported; };
struct dp_hdr_caps_sink {
	bool caps_valid;
	u32 max_metadata_size;
	u8 hdr10_plus_metadata_version, hdr_spatial_dap_metadata_version;
	bool hdr10_plus_supported, hdr_spatial_dap_supported;
};
struct dp_panel_caps {
	u8 dpcd_version;
	u32 max_ext_sdp_cnt;
	struct dp_link_caps_sink link_caps;
	struct dsc_caps_sink dsc_caps;
	struct dp_audio_cta_blk audio_blk;
	struct dp_hdr_caps_sink hdr_caps;
};
struct dp_display_timing { int h; int v_front_porch; };
struct dp_panel_link_info { bool fec_en; enum dp_lane_count lane_count; u32 link_clk_khz; u32 link_rate_mbps; };
struct dp_panel_video_info { struct dp_display_timing timing; struct dp_panel_link_info link_info; int bpc; };
struct dp_panel_dsc_info { bool dsc_en; };
struct dp_panel;
struct dp_panel_funcs { void (*config_video)(struct dp_panel *); };
struct dp_panel {
	struct dp_panel_caps sink_caps;
	u8 dpcd_caps[DP_RECEIVER_CAP_SIZE];
	u8 dsc_dpcd[SINK_DSC_CAP_SIZE];
	u8 fec_dpcd;
	u8 lttpr_common_dpcd[DP_LTTPR_COMMON_CAP_SIZE];
	struct edid *edid;
	struct dp_panel_video_info video_info;
	struct dp_panel_dsc_info dsc_info;
	struct dp_aux *aux;
	const struct dp_panel_funcs *funcs;
};

struct dp_link_phy_param {
	enum dp_link_rate init_link_rate;
	enum dp_lane_count init_lane_count;
	u8 init_preemp_level[DP_LANE_COUNT_MAX];
	u8 init_swing_level[DP_LANE_COUNT_MAX];
	bool fec_en, ssc_en, enhance_frame_en;
};
struct dp_link_phy_status {
	enum dp_link_rate link_rate;
	enum dp_lane_count lane_count;
	bool fec_en;
	u32 link_clk_khz;
	u32 link_rate_mbps;
	u8 preemp_level[DP_LANE_COUNT_MAX];
	u8 swing_level[DP_LANE_COUNT_MAX];
};
struct dp_link {
	u8 link_status[DP_LINK_STATUS_SIZE];
	u8 dpcd_caps[DP_RECEIVER_CAP_SIZE];
	struct dp_link_phy_param phy_param;
	struct dp_link_phy_status phy_status;
	struct dp_hw_ctrl *hw_ctrl;
	struct dp_hw_sctrl *hw_sctrl;
	struct dp_aux *aux;
};

struct dp_ctrl;
struct dp_ctrl_funcs {
	int (*start_link_training)(struct dp_ctrl *);
	void (*enable_video)(struct dp_ctrl *, bool);
};
struct dp_ctrl { struct dp_link *link; struct dp_ctrl_funcs *funcs; };

struct dp_hpd {
	struct dp_display *display;
	bool first_on, last_off;
	struct kthread_worker worker;
	struct dp_hpd_delayed_work delayed_work;
};

struct dp_display_status {
	enum dp_orientation orientation;
	enum dp_combo_mode combo_mode;
	u8 hpd;
	bool is_training_done;
	bool is_connector_enabled;
	bool is_dsc_enabled;
	bool is_video_stream_on;
	struct dp_display_timing *timing;
	bool is_hdcp_encryption_enabled;
};
struct dp_lp_delayed_work {
	struct dp_display *display;
	struct kthread_delayed_work base;
};
struct dp_display {
	struct drm_connector *connector;
	struct dp_aux *aux;
	struct dp_hpd *hpd;
	struct dp_ctrl *ctrl;
	struct dp_panel *panel;
	struct dp_power *power;
	struct dp_hw_modules hw_modules;
	struct dp_display_status status;
	spinlock_t lock;
	struct dp_lp_delayed_work lp_delayed_work;
};
struct drm_display_mode { int dummy; };
struct drm_crtc_state { struct drm_display_mode mode; };
struct drm_crtc { struct drm_crtc_state *state; };
struct dpu_dsc_config { bool valid; };
struct dpu_crtc { struct drm_crtc base; struct dpu_dsc_config dsc_cfg; };
struct drm_encoder { struct drm_crtc *crtc; };
struct dp_encoder { struct drm_encoder base; struct dp_display *display; };
#define to_dp_encoder(x) container_of(x, struct dp_encoder, base)
#define to_dpu_crtc(x) container_of(x, struct dpu_crtc, base)

static struct dp_display *g_disp;
static struct regulator g_media1_reg;

/* Kernel helper stubs */
static void *ioremap(u32 addr, u32 sz) { (void)addr; (void)sz; return g_ioremap_fail ? NULL : (void *)0xdead0000UL; }
static void iounmap(void *p) { if (p) g_iounmap_cnt++; }
static void _dp_hw_ctrl_reset_module(struct dpu_hw_blk *hw, u32 mods) { (void)hw; rec(EV_CTRL_RST, mods, 0, 0); }
static int _dp_hw_sctrl_wait_phy_status(struct dpu_hw_blk *hw) { (void)hw; rec(EV_WAIT_PHY, 0, 0, 0); return g_wait_phy_ret; }
static int dp_hw_sctrl_pll_request(struct dpu_hw_blk *hw, u8 req) { (void)hw; rec(EV_PLL_REQ, req, 0, 0); return g_pll_req_ret; }
static void _dp_hw_ctrl_set_lane_count(struct dpu_hw_blk *hw, enum dp_lane_count lc) { (void)hw; rec(EV_SET_LC, lc, 0, 0); }
static void dp_hw_ctrl_reset_last_link_rate(void) { rec(EV_RESET_LAST_LR, 0, 0, 0); }
static struct regulator *devm_regulator_get(struct device *dev, const char *id)
{
	(void)dev;
	CHECK(strcmp(id, "media1") == 0, "devm_regulator_get asks for media1");
	return g_reg_get_err ? ERR_PTR(g_reg_get_err) : &g_media1_reg;
}
static int regulator_enable(struct regulator *r)
{
	rec(EV_REG_EN, 0, 0, 0);
	if (g_reg_en_ret)
		return g_reg_en_ret;
	r->enabled++;
	return 0;
}
static int regulator_disable(struct regulator *r)
{
	rec(EV_REG_DIS, 0, 0, 0);
	r->enabled--;
	return 0;
}
static void arm_smccc_smc(u32 fid, u32 id, u32 a2, u32 a3, u32 a4, u32 a5, u32 a6, u32 a7, struct arm_smccc_res *res)
{
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
	rec(EV_SMC, fid, id, 0);
	res->a0 = (id == SMC_ID_POWER_ON) ? g_smc_on_ret : g_smc_off_ret;
}
static struct dp_display *dp_display_get(u8 idx) { (void)idx; return g_disp; }
static int fsa4480_switch_event_set(enum fsa_function ev) { (void)ev; return g_fsa_ret; }
static void dp_hw_sctrl_set_g_combo_mode(enum dp_combo_mode m) { (void)m; }
static void dp_hw_sctrl_set_g_orientation(enum dp_orientation o) { (void)o; }
static void dp_hpd_handle_event(struct dp_hpd *hpd, enum dp_hpd_event ev) { (void)hpd; g_hpd_event_calls++; g_hpd_last_event = ev; }
static void dpu_power_get_helper(u32 mask)
{
	(void)mask;
	atomic_fetch_add(&g_dpu_pwr_get, 1);
	atomic_fetch_add(&g_dpu_pwr_cnt, 1);
}
static void dpu_power_put_helper(u32 mask)
{
	(void)mask;
	atomic_fetch_add(&g_dpu_pwr_put, 1);
	if (atomic_fetch_sub(&g_dpu_pwr_cnt, 1) <= 0)
		atomic_fetch_add(&g_dpu_pwr_underflow, 1);
}
static int dp_display_ipi_clock_on(struct dp_display *d, struct dp_display_timing *t, bool dsc) { (void)d; (void)t; (void)dsc; return g_ipi_clk_ret; }
static void dp_display_ipi_clock_off(struct dp_display *d) { (void)d; atomic_fetch_add(&g_ipi_clk_off_cnt, 1); }
static u32 dpu_obuf_get_obufen(int c) { (void)c; return 0; }
static u32 dpu_obuf_check_obufen(int c, bool *upd) { (void)c; *upd = false; return 0; }
static void dpu_obuf_update_obufen_cmt(int c, bool upd) { (void)c; (void)upd; }
static void dp_hw_tmg_obufen_config(struct dpu_hw_blk *hw, u32 v) { (void)hw; (void)v; }
static void dp_display_line_buf_level_cfg(struct dp_display *d) { (void)d; }
static void dp_display_video_irq_enable(struct dp_display *d, bool en) { (void)d; if (!en) atomic_fetch_add(&g_vid_irq_off_cnt, 1); }
static void dp_display_prepare_video_info(struct dp_display *d, struct drm_display_mode *m, struct dpu_dsc_config *c) { (void)d; (void)m; (void)c; g_prep_vid_cnt++; }
static bool dp_display_check_tmg_timing(struct dp_display_timing *t, bool dsc) { (void)t; (void)dsc; return true; }
static void dp_display_clear_video_info(struct dp_display *d) { (void)d; g_clear_vid_cnt++; }
static void dp_display_video_stream_self_test(struct dp_display *d) { (void)d; g_self_test_cnt++; }
static void dpu_core_perf_top_cg_disable(void) { g_top_cg_dis_cnt++; }
static void kthread_cancel_delayed_work_sync(struct kthread_delayed_work *dw) { (void)dw; g_cancel_lp_work_cnt++; }
static bool dp_link_check_link_status(struct dp_link *l) { (void)l; return g_link_status_ok; }
#define DPU_OBUF_CLIENT_DP 0

static void dpu_idle_enable_ctrl(bool en) { (void)en; }
static void sys_state_doz2nor_vote(int v) { (void)v; }
static void dp_display_irq_enable(struct dp_display *d, bool en) { (void)d; rec(EV_IRQ_EN, en, 0, 0); }
static void dp_display_prepare_link_param(struct dp_display *d) { (void)d; }
static void dp_display_update_maxpclk(struct dp_display *d) { (void)d; }
static void dpu_obuf_scene_trigger_dp_plug(int s) { rec(EV_OBUF_PLUG, (u32)s, 0, 0); }
static void kthread_queue_delayed_work(struct kthread_worker *w, struct kthread_delayed_work *dw, unsigned long d)
{
	(void)w;
	dw->queued++;
	dw->delay = d;
	rec(EV_QUEUE_HPD, 1, 0, 0);
}

static int drm_dp_read_dpcd_caps(struct drm_dp_aux *a, u8 *buf)
{
	(void)a;
	if (g_dpcd_caps_ret)
		return g_dpcd_caps_ret;
	buf[DP_DPCD_REV] = 0x14;
	return 0;
}
static int drm_dp_read_lttpr_common_caps(struct drm_dp_aux *a, const u8 *caps, u8 *buf)
{
	(void)a; (void)caps;
	if (g_lttpr_read_ret)
		return g_lttpr_read_ret;
	buf[0] = 0x14;
	return 0;
}
static int drm_dp_lttpr_count(const u8 *buf) { (void)buf; return g_lttpr_cnt_ret; }
static ssize_t drm_dp_dpcd_readb(struct drm_dp_aux *a, u32 off, u8 *v)
{
	(void)a;
	if (off == DP_FEC_CAPABILITY) { *v = 0x1; return g_fec_rd_ret; }
	if (off == DP_DPRX_FEATURE_ENUMERATION_LIST) { *v = g_feat_val; return g_feat_rd_ret; }
	return 1;
}
static ssize_t drm_dp_dpcd_read(struct drm_dp_aux *a, u32 off, void *buf, size_t sz)
{
	(void)a;
	if (off == DP_DSC_SUPPORT) { memset(buf, 0x1, sz); return g_dsc_rd_ret; }
	return (ssize_t)sz;
}
static ssize_t drm_dp_dpcd_writeb(struct drm_dp_aux *a, u32 off, u8 v)
{
	(void)a;
	rec(EV_DPCD_WR, off, v, 0);
	if (off == DP_SET_POWER && v == DP_SET_POWER_D3)
		return g_dpcd_d3_ret;
	if (off == DP_SET_POWER && v == DP_SET_POWER_D0) {
		g_dpcd_d0_calls++;
		if (g_dpcd_d0_calls <= g_dpcd_d0_fail_times)
			return -ETIMEDOUT;
		return 1;
	}
	return 1;
}
static void dp_panel_update_dsc_caps(struct dp_panel *p) { p->sink_caps.dsc_caps.dsc_supported = (p->dsc_dpcd[0] != 0); }
static void dp_panel_update_link_caps(struct dp_panel *p)
{
	p->sink_caps.link_caps.max_lane_count = 4;
	p->sink_caps.link_caps.max_link_rate = DP_LINK_RATE_HBR2;
	p->sink_caps.link_caps.fec_supported = (p->fec_dpcd != 0);
	p->sink_caps.link_caps.enhance_frame_supported = true;
}
static void dp_panel_parse_edid_cta(struct dp_panel *p)
{
	g_parse_cta_calls++;
	p->sink_caps.audio_blk.basic_audio_supported = true;
	p->sink_caps.hdr_caps.caps_valid = true;
	p->sink_caps.hdr_caps.hdr10_plus_supported = true;
}
static void dp_panel_dump_hdr_caps(struct dp_panel *p, u8 f) { (void)p; (void)f; }
static void dp_connector_update_hdr_caps_property(struct drm_connector *c) { c->hdr_updates++; }
static struct edid *drm_get_edid(struct drm_connector *c, struct i2c_adapter *a)
{
	struct edid *e;
	(void)c; (void)a;
	rec(EV_REFRESH_EDID, 0, 0, 0);
	if (g_disp && g_disp->status.is_training_done)
		g_saw_training_done_in_edid = true;
	if (!g_full_edid)
		return NULL;
	e = malloc(sizeof(*e));
	memcpy(e, g_full_edid, sizeof(*e));
	return e;
}
static const struct drm_edid *drm_edid_read_base_block(struct i2c_adapter *a) { (void)a; return g_base_drm_edid; }
static const struct edid *drm_edid_raw(const struct drm_edid *de) { return de ? de->raw : NULL; }
static void drm_edid_free(const struct drm_edid *de) { if (de) ((struct drm_edid *)de)->freed = true; }
static int drm_connector_update_edid_property(struct drm_connector *c, const struct edid *e)
{
	c->edid_prop = e;
	c->edid_prop_updates++;
	return 0;
}

static void reinit_completion(struct completion *c) { c->done = 0; }
static int wait_for_completion_timeout(struct completion *c, unsigned long t) { (void)c; (void)t; return g_wait_compl_ret; }
static int dp_aux_check_reply_status(struct dp_aux *a) { (void)a; return 0; }
static void dp_aux_handle_reply(struct dp_aux *a, u8 *rt, u8 *ps) { (void)a; *rt = AUX_REPLY_ACK; *ps = 1; }
static const char *__reply_type_str(u8 rt) { (void)rt; return "ACK"; }
static int g_dump_msg_calls;
static void dp_aux_dump_msg(struct dp_aux_request_info *ri, u8 rt, u8 ps) { (void)ri; (void)rt; (void)ps; g_dump_msg_calls++; }

static const char *to_link_rate_str(enum dp_link_rate r) { (void)r; return "HBR2"; }
static u8 g_adj_v[4], g_adj_p[4];
static u8 drm_dp_get_adjust_request_voltage(const u8 *st, int lane) { (void)st; return g_adj_v[lane]; }
static u8 drm_dp_get_adjust_request_pre_emphasis(const u8 *st, int lane) { (void)st; return (u8)(g_adj_p[lane] << DP_TRAIN_PRE_EMPHASIS_SHIFT); }

/* Extracted real functions */
#include "dp_sctrl_ops.inc"
#include "dp_ctrl_ops.inc"
#include "dp_hw_ctrl.inc"
#include "dp_hw_hss1.inc"
#include "dp_hw_msgbus.inc"
#include "dp_power.inc"
#include "dp_display.inc"
#include "dp_drm.inc"
#include "dp_panel.inc"
#include "dp_hpd.inc"
#include "dp_aux.inc"
#include "dp_link.inc"

/* Mock ops */
static int mock_reset_mod(struct dpu_hw_blk *c, struct dpu_hw_blk *s, u32 m)
{
	(void)c; (void)s;
	rec(EV_CTRL_RST, m, 1, 0);
	return g_reset_mod_ret;
}
static void mock_prep_combo(struct dpu_hw_blk *c, struct dpu_hw_blk *s) { dp_hw_ctrl_prepare_combo_mode(c, s); }
static void mock_def_cfg(struct dpu_hw_blk *c) { (void)c; rec(EV_DEF_CFG, 0, 0, 0); }
static int mock_lane_pwr(struct dpu_hw_blk *c, struct dpu_hw_blk *s, u8 pm) { (void)c; (void)s; rec(EV_LANE_PWR, pm, 0, 0); return g_lane_pwr_ret; }
static int mock_set_lclr(struct dpu_hw_blk *c, struct dpu_hw_blk *s, struct dpu_hw_blk *m, enum dp_lane_count lc, enum dp_link_rate lr)
{ (void)c; (void)s; (void)m; rec(EV_SET_LCLR, lc, lr, 0); return 0; }
static void mock_en_intr(struct dpu_hw_blk *c, u32 t, bool en) { (void)c; rec(EV_ENABLE_INTR, t, en, 0); }
static void mock_wr_aux(struct dpu_hw_blk *c, u8 *b, u8 l) { (void)c; (void)b; (void)l; }
static void mock_rd_aux(struct dpu_hw_blk *c, u8 *b, u8 l) { (void)c; (void)b; (void)l; }
static void mock_send_aux(struct dpu_hw_blk *c, u8 r, u32 a, u8 l) { (void)c; (void)r; (void)a; (void)l; }
static void mock_enh_f(struct dpu_hw_blk *c, bool en) { (void)c; rec(EV_ENH_FRAME, en, 0, 0); }
static void mock_enh_ff(struct dpu_hw_blk *c, bool en) { (void)c; rec(EV_ENH_FRAME_FEC, en, 0, 0); }
static void mock_dis_ssc(struct dpu_hw_blk *c, bool d) { (void)c; (void)d; }
static void mock_en_xmit(struct dpu_hw_blk *c, enum dp_lane_count lc, bool en) { (void)c; (void)lc; (void)en; }
static void mock_hpd_trig(struct dpu_hw_blk *s, bool hi) { (void)s; rec(EV_HPD_TRIG, hi, 0, 0); }
static void mock_aux_en(struct dpu_hw_blk *s, bool en) { (void)s; rec(EV_AUX_EN, en, 0, 0); }
static int mock_train_start(struct dp_ctrl *c) { (void)c; rec(EV_TRAIN_START, 0, 0, 0); return g_train_ret; }
static void mock_en_vid(struct dp_ctrl *c, bool en) { (void)c; if (!en) atomic_fetch_add(&g_ctrl_vid_off_cnt, 1); }
static void mock_cfg_vid(struct dp_panel *p) { (void)p; }
static void mock_tmg_cfg(struct dpu_hw_blk *h, void *t, int b, bool d) { (void)h; (void)t; (void)b; (void)d; }
static void mock_tmg_en(struct dpu_hw_blk *h, bool en) { (void)h; if (!en) atomic_fetch_add(&g_tmg_en_off_cnt, 1); }
static void mock_lpm_en(struct dp_power *p) { p->is_lpm_enable = true; g_lpm_en_cnt++; }
static void mock_lpm_dis(struct dp_power *p) { p->is_lpm_enable = false; g_lpm_dis_cnt++; }
static void *stream_off_worker(void *arg) { dp_display_video_stream_off((struct dp_display *)arg); return NULL; }

static int find_ev(int start, int kind)
{
	for (int i = start; i < g_ev_n; i++)
		if (g_ev[i].kind == kind)
			return i;
	return -1;
}

static void test_d1_d2_d3(void)
{
	struct dpu_hw_blk s = { .id = 1 }, c = { .id = 2 };

	/* D1: AUX HYS == 0x2 */
	ev_reset();
	dp_hw_sctrl_aux_enable(&s, true);
	CHECK(g_ev[0].kind == EV_BIT_W && g_ev[0].a == DPTX_AUX_CFG_OFFSET &&
	      g_ev[0].b == 0x2 && g_ev[0].c == ((DP_AUX_HYS_TUNE_SHIFT << 8) | DP_AUX_HYS_TUNE_LEN),
	      "D1: DP_AUX_HYS_TUNE must be 0x2");
	CHECK(g_ev[3].b == 1, "D1: PWDNB enabled");

	/* D2: _dp_hw_sctrl_reset_module pulse 0xcc=0x40 -> usleep(10,20) -> 0xc8=0x40 */
	ev_reset();
	_dp_hw_sctrl_reset_module(&s);
	CHECK(g_ev_n == 3 &&
	      g_ev[0].kind == EV_REG_W && g_ev[0].a == 0x00cc && g_ev[0].b == 0x40 &&
	      g_ev[1].kind == EV_USLEEP && g_ev[1].a == 10 && g_ev[1].b == 20 &&
	      g_ev[2].kind == EV_REG_W && g_ev[2].a == 0x00c8 && g_ev[2].b == 0x40,
	      "D2: sctrl reset pulse 0xcc/0xc8 bit 6");

	/* D2: dp_hw_ctrl_reset_module(CONTROLLER) */
	ev_reset();
	g_wait_phy_ret = 0;
	CHECK(dp_hw_ctrl_reset_module(&c, &s, DPTX_MODULE_CONTROLLER) == 0, "D2: ctrl reset ok");
	CHECK(find_ev(0, EV_REG_W) == 0 && g_ev[3].kind == EV_CTRL_RST &&
	      g_ev[3].a == DPTX_MODULE_CONTROLLER && g_ev[4].kind == EV_WAIT_PHY,
	      "D2: controller reset triggers sctrl pulse -> ctrl(1) -> wait_phy");

	/* D2: dp_hw_ctrl_reset_module(AUX) does NOT touch sctrl or wait_phy */
	ev_reset();
	CHECK(dp_hw_ctrl_reset_module(&c, &s, DPTX_MODULE_AUX) == 0, "D2: aux reset ok");
	CHECK(g_ev_n == 1 && g_ev[0].kind == EV_CTRL_RST && g_ev[0].a == DPTX_MODULE_AUX,
	      "D2: AUX-only reset respects modules mask without sctrl reset or wait_phy");

	/* D3: _dp_hw_sctrl_set_ipi_src writes bit 1 only (len=1) */
	ev_reset();
	_dp_hw_sctrl_set_ipi_src(&s);
	CHECK(g_ev_n == 1 && g_ev[0].kind == EV_BIT_W && g_ev[0].a == 0x0014 &&
	      g_ev[0].b == 0 && g_ev[0].c == ((1U << 8) | 1U),
	      "D3: set_ipi_src clears bit 1 only");

	/* D3: prepare_combo_mode calls set_ipi_src before set_lane_count(4) */
	ev_reset();
	dp_hw_ctrl_prepare_combo_mode(&c, &s);
	int p_ipi = -1;
	for (int i = 0; i < g_ev_n; i++)
		if (g_ev[i].kind == EV_BIT_W && g_ev[i].a == 0x0014)
			p_ipi = i;
	int p_lc = find_ev(0, EV_SET_LC);
	CHECK(p_ipi >= 0 && p_lc > p_ipi && g_ev[p_lc].a == DP_LANE_COUNT_4,
	      "D3: prepare_combo_mode sets ipi_src before 4-lane config");
}

static void test_d4_d9_d10(void)
{
	/* D9: ioremap failure returns -ENOMEM without leak */
	g_ioremap_fail = true;
	g_iounmap_cnt = 0;
	CHECK(PTR_ERR(dp_hw_hss1_init()) == -ENOMEM, "D9: hss1 ioremap fail -> -ENOMEM");
	struct dp_blk_cap cap = { .vaddr = (void *)0x1000, .paddr = 0x1000, .len = 0x100 };
	CHECK(PTR_ERR(dp_hw_msgbus_init(&cap)) == -ENOMEM, "D9: msgbus ioremap fail -> -ENOMEM");
	CHECK(cr_hw.iomem_base == NULL, "D9: cr_hw.iomem_base stays NULL on fail");
	g_ioremap_fail = false;
	struct dp_hw_msgbus *mb = dp_hw_msgbus_init(&cap);
	CHECK(!IS_ERR(mb), "D9: msgbus init ok");
	dp_hw_msgbus_deinit(mb);
	CHECK(cr_hw.iomem_base == NULL && g_iounmap_cnt == 1, "D9: msgbus deinit clears cr_hw");
	dp_hw_hss1_deinit(NULL);

	/* D4: dp_power_init/on/off & dp_manage_power */
	struct device dev = { 0 };
	struct dp_hw_ctrl_ops cops = { .prepare_combo_mode = mock_prep_combo };
	struct dp_hw_ctrl hc = { .ops = &cops };
	struct dp_hw_sctrl hs = { 0 };
	struct dp_display disp = { .hw_modules = { .hw_ctrl = &hc, .hw_sctrl = &hs } };
	struct dp_power *pwr = NULL;

	g_reg_get_err = -EPROBE_DEFER;
	CHECK(dp_power_init(&disp, &dev, &pwr) == -EBUSY && pwr == NULL,
	      "D4: media1 get error -> -EBUSY");
	g_reg_get_err = 0;
	memset(&g_media1_reg, 0, sizeof(g_media1_reg));
	CHECK(dp_power_init(&disp, &dev, &pwr) == 0 && pwr->media1_supply == &g_media1_reg,
	      "D4: dp_power_init acquires media1");

	/* regulator_enable fails -> no SMC */
	ev_reset();
	g_reg_en_ret = -EIO;
	CHECK(dp_power_on(pwr) == -EIO && find_ev(0, EV_SMC) < 0 && g_media1_reg.enabled == 0,
	      "D4: reg enable fail skips SMC");
	g_reg_en_ret = 0;

	/* SMC fails -> symmetric regulator_disable */
	ev_reset();
	g_smc_on_ret = -1;
	CHECK(dp_power_on(pwr) == -EBUSY && pwr->state == DP_POWER_STATE_OFF &&
	      g_media1_reg.enabled == 0 && find_ev(0, EV_REG_DIS) > find_ev(0, EV_SMC),
	      "D4: SMC fail disables media1 symmetrically");
	g_smc_on_ret = 0;

	/* dp_manage_power propagates power on error */
	disp.power = pwr;
	dp_power_funcs.on = dp_power_on;
	dp_power_funcs.off = dp_power_off;
	g_disp = &disp;
	g_smc_on_ret = -2;
	CHECK(dp_manage_power(true, DP_ORIENTATION_OBSERVE, DP_MODE) == -EBUSY,
	      "D4: dp_manage_power propagates failure");
	g_smc_on_ret = 0;

	/* power on + idempotent */
	CHECK(dp_power_on(pwr) == 0 && pwr->state == DP_POWER_STATE_ON && g_media1_reg.enabled == 1,
	      "D4: power on ok");
	CHECK(dp_power_on(pwr) == 0 && g_media1_reg.enabled == 1,
	      "D4: power on idempotent");

	/* SMC off fails -> still disables regulator; off idempotent */
	g_smc_off_ret = -3;
	dp_power_off(pwr);
	CHECK(pwr->state == DP_POWER_STATE_OFF && g_media1_reg.enabled == 0,
	      "D4: power off disables media1 even if SMC fails");
	dp_power_off(pwr);
	CHECK(g_media1_reg.enabled == 0, "D4: power off idempotent");
	g_smc_off_ret = 0;
	dp_power_deinit(pwr);

	/* D10 + P1-1: dp_display_video_stream_on/off, dp_display_lp_exit, dp_encoder_enable */
	struct dp_panel_funcs pfuncs = { .config_video = mock_cfg_vid };
	struct dp_panel panel = { .funcs = &pfuncs };
	struct dp_link link = { 0 };
	struct dp_aux aux = { 0 };
	struct dp_ctrl_funcs ctrlf = { .enable_video = mock_en_vid, .start_link_training = mock_train_start };
	struct dp_ctrl ctrl = { .link = &link, .funcs = &ctrlf };
	struct dp_hw_tmg_ops tops = { .config = mock_tmg_cfg, .enable = mock_tmg_en };
	struct dp_hw_tmg tmg = { .ops = &tops };
	struct dp_power_funcs lp_pfuncs = { .lpm_enable = mock_lpm_en, .lpm_disable = mock_lpm_dis };
	struct dp_power lp_pwr = { .state = DP_POWER_STATE_ON, .is_lpm_enable = false, .funcs = &lp_pfuncs };
	struct dp_hpd hpd = { .display = &disp, .first_on = true };
	struct drm_crtc_state cstate = { 0 };
	struct dpu_crtc dcrtc = { .base = { .state = &cstate } };
	struct dp_encoder denc = { .base = { .crtc = &dcrtc.base }, .display = &disp };
	pthread_mutex_init(&disp.lock, NULL);
	disp.aux = &aux;
	disp.hpd = &hpd;
	disp.panel = &panel;
	disp.ctrl = &ctrl;
	disp.power = &lp_pwr;
	disp.hw_modules.hw_tmg = &tmg;
	disp.status.is_video_stream_on = false;
	disp.status.is_connector_enabled = false;
	disp.status.is_training_done = true;

	/* NULL guards */
	CHECK(dp_display_video_stream_on(NULL) == -EINVAL, "P1-1: stream_on(NULL) -> -EINVAL");
	CHECK(dp_display_lp_exit(NULL) == -EINVAL, "P1-1: lp_exit(NULL) -> -EINVAL");
	dp_display_video_stream_off(NULL);

	/* Primary DSI holds refcount 1; ipi_clk fails -> returns -EINVAL, count returns to 1, stream_off is no-op */
	atomic_store(&g_dpu_pwr_cnt, 1);
	atomic_store(&g_dpu_pwr_get, 0);
	atomic_store(&g_dpu_pwr_put, 0);
	atomic_store(&g_dpu_pwr_underflow, 0);
	atomic_store(&g_ipi_clk_off_cnt, 0);
	atomic_store(&g_vid_irq_off_cnt, 0);
	g_ipi_clk_ret = -EINVAL;
	CHECK(dp_display_video_stream_on(&disp) == -EINVAL,
	      "P1-1: video_stream_on returns -EINVAL on ipi_clk fail");
	CHECK(atomic_load(&g_dpu_pwr_get) == 1 && atomic_load(&g_dpu_pwr_put) == 1 &&
	      atomic_load(&g_dpu_pwr_cnt) == 1 && !disp.status.is_video_stream_on &&
	      disp.status.timing == NULL,
	      "P1-1: ipi_clk fail drops count back to 1 and keeps is_video_stream_on=false");
	dp_display_video_stream_off(&disp);
	CHECK(atomic_load(&g_dpu_pwr_put) == 1 && atomic_load(&g_ipi_clk_off_cnt) == 0 &&
	      atomic_load(&g_dpu_pwr_cnt) == 1 && atomic_load(&g_vid_irq_off_cnt) == 0 &&
	      atomic_load(&g_dpu_pwr_underflow) == 0,
	      "P1-1: stream_off after failed stream_on is strict no-op (no double put)");

	/* Normal path: on -> on (re-entry) -> off -> off => count 1 -> 2 -> 2 -> 1 -> 1 */
	g_ipi_clk_ret = 0;
	atomic_store(&g_dpu_pwr_get, 0);
	atomic_store(&g_dpu_pwr_put, 0);
	atomic_store(&g_ipi_clk_off_cnt, 0);
	CHECK(dp_display_video_stream_on(&disp) == 0 && atomic_load(&g_dpu_pwr_cnt) == 2 &&
	      disp.status.is_video_stream_on,
	      "P1-1: stream_on ok increments count 1->2");
	CHECK(dp_display_video_stream_on(&disp) == 0 && atomic_load(&g_dpu_pwr_cnt) == 2 &&
	      atomic_load(&g_dpu_pwr_get) == 1,
	      "P1-1: stream_on re-entry while active keeps refcount symmetric");
	dp_display_video_stream_off(&disp);
	CHECK(atomic_load(&g_dpu_pwr_cnt) == 1 && atomic_load(&g_dpu_pwr_put) == 1 &&
	      atomic_load(&g_ipi_clk_off_cnt) == 1 && !disp.status.is_video_stream_on,
	      "P1-1: first stream_off decrements count 2->1");
	dp_display_video_stream_off(&disp);
	CHECK(atomic_load(&g_dpu_pwr_cnt) == 1 && atomic_load(&g_dpu_pwr_put) == 1 &&
	      atomic_load(&g_ipi_clk_off_cnt) == 1,
	      "P1-1: second stream_off is idempotent no-op");

	/* dp_encoder_enable first_on failure skips first_on=false, self_test, top_cg_disable, is_connector_enabled=true */
	panel.video_info.timing.v_front_porch = DP_TIMING_VFP_NEED_DISABLE_DPU_TOP_AUTO_CG_VAL;
	hpd.first_on = true;
	disp.status.is_connector_enabled = false;
	disp.status.is_video_stream_on = false;
	lp_pwr.is_lpm_enable = false;
	g_prep_vid_cnt = g_clear_vid_cnt = g_self_test_cnt = g_top_cg_dis_cnt = 0;
	atomic_store(&g_dpu_pwr_cnt, 1);
	atomic_store(&g_dpu_pwr_put, 0);
	g_ipi_clk_ret = -EBUSY;
	dp_encoder_enable(&denc.base);
	CHECK(hpd.first_on == true && disp.status.is_connector_enabled == false &&
	      disp.status.is_video_stream_on == false && g_top_cg_dis_cnt == 0 &&
	      g_self_test_cnt == 0 && g_clear_vid_cnt == 1 && atomic_load(&g_dpu_pwr_cnt) == 1,
	      "P1-1: dp_encoder_enable first_on fail skips first_on=false, top_cg_disable, is_connector_enabled=true");

	/* dp_encoder_enable retry succeeds */
	g_ipi_clk_ret = 0;
	dp_encoder_enable(&denc.base);
	CHECK(hpd.first_on == false && disp.status.is_connector_enabled == true &&
	      disp.status.is_video_stream_on == true && g_top_cg_dis_cnt == 1 &&
	      g_self_test_cnt == 1 && atomic_load(&g_dpu_pwr_cnt) == 2,
	      "P1-1: dp_encoder_enable succeeds on retry");

	/* LP exit failure rolls back LPM and aborts dp_encoder_enable; subsequent retry succeeds */
	dp_display_video_stream_off(&disp);
	disp.status.is_connector_enabled = false;
	lp_pwr.is_lpm_enable = true;
	g_link_status_ok = true;
	g_lpm_en_cnt = g_lpm_dis_cnt = g_top_cg_dis_cnt = g_self_test_cnt = 0;
	g_ipi_clk_ret = -EBUSY;
	dp_encoder_enable(&denc.base);
	CHECK(lp_pwr.is_lpm_enable == true && g_lpm_dis_cnt == 1 && g_lpm_en_cnt == 1 &&
	      disp.status.is_connector_enabled == false && disp.status.is_video_stream_on == false &&
	      g_top_cg_dis_cnt == 0 && g_self_test_cnt == 0 && atomic_load(&g_dpu_pwr_cnt) == 1,
	      "P1-1: dp_display_lp_exit fail restores LPM and skips connector enable");
	g_ipi_clk_ret = 0;
	dp_encoder_enable(&denc.base);
	CHECK(lp_pwr.is_lpm_enable == false && disp.status.is_connector_enabled == true &&
	      disp.status.is_video_stream_on == true && g_top_cg_dis_cnt == 1 &&
	      atomic_load(&g_dpu_pwr_cnt) == 2,
	      "P1-1: dp_display_lp_exit retry succeeds and enables stream");

	/* Concurrent stream_off race: only 1 thread performs put (TSan verified) */
	atomic_store(&g_dpu_pwr_put, 0);
	atomic_store(&g_ipi_clk_off_cnt, 0);
	pthread_t t1, t2;
	CHECK(pthread_create(&t1, NULL, stream_off_worker, &disp) == 0 &&
	      pthread_create(&t2, NULL, stream_off_worker, &disp) == 0,
	      "P1-1: spawn concurrent stream_off workers");
	pthread_join(t1, NULL);
	pthread_join(t2, NULL);
	CHECK(atomic_load(&g_dpu_pwr_put) == 1 && atomic_load(&g_ipi_clk_off_cnt) == 1 &&
	      atomic_load(&g_dpu_pwr_cnt) == 1 && !disp.status.is_video_stream_on,
	      "P1-1: concurrent stream_off executes single put/clk_off");
	pthread_mutex_destroy(&disp.lock);
	g_disp = NULL;
}

static void test_d5_d6_d7_d8(void)
{
	struct dp_hw_ctrl_ops cops = {
		.reset_module = mock_reset_mod,
		.default_config = mock_def_cfg,
		.set_per_lane_power_mode = mock_lane_pwr,
		.set_lane_count_link_rate = mock_set_lclr,
		.enable_intr = mock_en_intr,
		.write_aux_data = mock_wr_aux,
		.read_aux_data = mock_rd_aux,
		.send_aux_request = mock_send_aux,
		.enable_enhance_framing = mock_enh_f,
		.enable_enhance_frame_with_fec = mock_enh_ff,
		.disable_ssc = mock_dis_ssc,
		.enable_xmit = mock_en_xmit,
	};
	struct dp_hw_sctrl_ops sops = {
		.pll_request = dp_hw_sctrl_pll_request,
		.aux_enable = mock_aux_en,
		.hpd_trigger = mock_hpd_trig,
	};
	struct dp_hw_ctrl hc = { .ops = &cops };
	struct dp_hw_sctrl hs = { .ops = &sops };
	struct dp_hw_msgbus hm = { 0 };
	struct dp_aux aux = { .hw_ctrl = &hc };
	struct dp_power pwr = { .state = DP_POWER_STATE_ON };
	struct drm_connector conn = { 0 };
	struct dp_panel *panel = calloc(1, sizeof(*panel));
	panel->aux = &aux;
	struct dp_link link = { .hw_ctrl = &hc, .hw_sctrl = &hs, .aux = &aux };
	struct dp_ctrl_funcs cf = { .start_link_training = mock_train_start };
	struct dp_ctrl ctrl = { .link = &link, .funcs = &cf };
	struct dp_hpd hpd = { 0 };
	struct dp_display disp = {
		.connector = &conn, .aux = &aux, .hpd = &hpd, .ctrl = &ctrl,
		.panel = panel, .power = &pwr,
		.hw_modules = { .hw_ctrl = &hc, .hw_sctrl = &hs, .hw_msgbus = &hm },
		.status = { .hpd = DP_HPD_EVENT_PLUG_OUT, .combo_mode = DP_COMBO_MODE_DP4 },
	};
	hpd.display = &disp;
	aux.display = &disp;
	g_disp = &disp;

	/* D2 + D5: prepare resets last_link_rate, uses CONTROLLER, continues on soft reset fail, no early lane power on */
	ev_reset();
	g_reset_mod_ret = -EBUSY;
	dp_hpd_hardware_prepare(&hpd);
	CHECK(find_ev(0, EV_RESET_LAST_LR) == 0, "D5: prepare resets last_link_rate");
	int pr = find_ev(0, EV_CTRL_RST);
	CHECK(pr > 0 && g_ev[pr].a == DPTX_MODULE_CONTROLLER, "D2: prepare resets CONTROLLER");
	CHECK(find_ev(pr, EV_PLL_REQ) > pr && find_ev(pr, EV_AUX_EN) > pr &&
	      find_ev(pr, EV_HPD_TRIG) > pr && find_ev(pr, EV_IRQ_EN) > pr,
	      "D2: prepare continues after soft reset failure");
	CHECK(find_ev(0, EV_LANE_PWR) < 0, "D5: prepare does not early-power lanes");
	g_reset_mod_ret = 0;

	/* D5: link_training_init enables enhance framing and powers on lanes after 0x108 */
	ev_reset();
	link.phy_param.init_lane_count = DP_LANE_COUNT_4;
	link.phy_param.init_link_rate = DP_LINK_RATE_HBR2;
	link.phy_param.enhance_frame_en = true;
	link.phy_param.fec_en = false;
	g_dpcd_caps_ret = 0;
	g_lane_pwr_ret = 0;
	CHECK(dp_link_training_init(&link) == 0, "D5: training_init ok");
	int p_ef = find_ev(0, EV_ENH_FRAME);
	int p_eff = find_ev(0, EV_ENH_FRAME_FEC);
	int p_lp = find_ev(0, EV_LANE_PWR);
	CHECK(p_ef >= 0 && g_ev[p_ef].a == 1, "D5: enhance_framing enabled");
	CHECK(p_eff >= 0 && g_ev[p_eff].a == 0, "D5: enhance_frame_with_fec cleared when fec_en=false");
	CHECK(p_lp > p_ef && g_ev[p_lp].a == PHY_POWERDOWN_STATE_POWER_ON, "D5: lanes powered on in training_init");

	/* D5: lane power on failure propagates */
	g_lane_pwr_ret = -EBUSY;
	CHECK(dp_link_training_init(&link) == -EBUSY, "D5: lane power on failure propagated");
	g_lane_pwr_ret = 0;

	/* D5: dp_hw_ctrl_enable_enhance_framing clears/sets bit 1 */
	ev_reset();
	dp_hw_ctrl_enable_enhance_framing(&hc.hw, true);
	dp_hw_ctrl_enable_enhance_framing(&hc.hw, false);
	CHECK(g_ev[0].a == CCTL_OFFSET && g_ev[0].b == 1 && g_ev[1].b == 0,
	      "D5: enable_enhance_framing writes CCTL bit 1");

	/* D5: release resets to RBR (lane_count 0 -> 1) then POWER_DOWN -> hpd(0) -> aux(0) -> pll(0) */
	ev_reset();
	link.phy_status.lane_count = 0;
	dp_hpd_hardware_release(&hpd);
	int p_lclr = find_ev(0, EV_SET_LCLR);
	int p_pd = find_ev(0, EV_LANE_PWR);
	int p_ht = find_ev(0, EV_HPD_TRIG);
	CHECK(p_lclr >= 0 && g_ev[p_lclr].a == DP_LANE_COUNT_1 && g_ev[p_lclr].b == DP_LINK_RATE_RBR,
	      "D5: release drops to 1 lane RBR when lane_count==0");
	CHECK(p_pd > p_lclr && g_ev[p_pd].a == PHY_POWERDOWN_STATE_POWER_DOWN && p_ht > p_pd,
	      "D5: release powers down before hpd_trigger(0)");

	/* D6: plug-in with D0 retry, lttpr=-EINVAL ignored, base-block EDID fallback + checksum */
	ev_reset();
	g_dpcd_d3_ret = 1;
	g_dpcd_d0_fail_times = 2;
	g_dpcd_d0_calls = 0;
	g_lttpr_cnt_ret = -EINVAL;
	g_fec_rd_ret = -EIO;
	g_dsc_rd_ret = 16;
	g_feat_rd_ret = -EIO;
	g_train_ret = 0;
	g_full_edid = NULL;
	struct edid raw_e;
	memset(&raw_e, 0x11, sizeof(raw_e));
	raw_e.extensions = 3;
	raw_e.checksum = 0x99;
	struct drm_edid de = { .raw = &raw_e, .freed = false };
	g_base_drm_edid = &de;
	g_saw_training_done_in_edid = false;
	dp_hpd_handle_plug_in(&hpd);
	CHECK(g_dpcd_d0_calls == 3, "D6: D0 retried until 3rd attempt succeeds");
	CHECK(!panel->sink_caps.dsc_caps.dsc_supported, "D6: DSC cleared when FEC read fails");
	int p_lttpr_wr = -1;
	for (int i = 0; i < g_ev_n; i++)
		if (g_ev[i].kind == EV_DPCD_WR && g_ev[i].a == DP_PHY_REPEATER_MODE)
			p_lttpr_wr = i;
	CHECK(p_lttpr_wr < 0, "D6: negative lttpr_count does not write DP_PHY_REPEATER_MODE");
	CHECK(find_ev(0, EV_TRAIN_START) < find_ev(0, EV_REFRESH_EDID),
	      "D6: EDID refreshed AFTER link training");
	CHECK(!g_saw_training_done_in_edid && disp.status.is_training_done,
	      "D6: is_training_done set AFTER EDID refresh");
	CHECK(de.freed && panel->edid != NULL && panel->edid->extensions == 0,
	      "D6: base EDID fallback frees drm_edid and zeroes extensions");
	if (panel->edid) {
		u8 sum = 0;
		for (int i = 0; i < EDID_LENGTH; i++)
			sum += ((u8 *)panel->edid)[i];
		CHECK(sum == 0, "D6: base EDID checksum recomputed to 0 mod 256");
	}
	CHECK(conn.edid_prop == panel->edid && hpd.delayed_work.base.queued == 1,
	      "D6: EDID property updated and DP_HPD=1 queued");

	/* D6: EDID completely fails -> stale hdr/audio cleared, DP_HPD=1 STILL queued */
	disp.status.hpd = DP_HPD_EVENT_PLUG_OUT;
	disp.status.is_training_done = false;
	panel->sink_caps.audio_blk.basic_audio_supported = true;
	panel->sink_caps.hdr_caps.caps_valid = true;
	g_base_drm_edid = NULL;
	g_lttpr_cnt_ret = 2;
	g_dpcd_d0_fail_times = 0;
	g_dpcd_d0_calls = 0;
	ev_reset();
	dp_hpd_handle_plug_in(&hpd);
	p_lttpr_wr = -1;
	for (int i = 0; i < g_ev_n; i++)
		if (g_ev[i].kind == EV_DPCD_WR && g_ev[i].a == DP_PHY_REPEATER_MODE && g_ev[i].b == DP_PHY_REPEATER_MODE_TRANSPARENT)
			p_lttpr_wr = i;
	CHECK(p_lttpr_wr >= 0, "D6: positive lttpr_count sets transparent mode");
	CHECK(panel->edid == NULL && conn.edid_prop == NULL &&
	      !panel->sink_caps.audio_blk.basic_audio_supported &&
	      !panel->sink_caps.hdr_caps.caps_valid,
	      "D6: stale EDID/audio/HDR cleared on EDID failure");
	CHECK(disp.status.is_training_done && hpd.delayed_work.base.queued == 2,
	      "D6: EDID failure does not block DP_HPD=1");

	dp_panel_deinit(panel);
	disp.panel = NULL;

	/* D7: _dp_aux_rw timeout resets AUX, toggles DP_INTR_AUX, sleeps 100ms, ratelimits */
	ev_reset();
	g_wait_compl_ret = 0;
	g_ratelimit_budget = 1;
	g_dump_msg_calls = 0;
	aux.request_info.rw = AUX_REQ_READ;
	aux.request_info.address = 0x0;
	aux.request_info.size = 1;
	aux.request_info.is_i2c = false;
	u8 rt = 0, ps = 9;
	CHECK(_dp_aux_rw(&aux, &rt, &ps) == -ETIMEDOUT && ps == 0 && rt == AUX_REPLY_DEFER,
	      "D7: aux timeout returns -ETIMEDOUT");
	int a_rst = find_ev(0, EV_CTRL_RST);
	int a_id = find_ev(a_rst, EV_ENABLE_INTR);
	int a_ie = find_ev(a_id + 1, EV_ENABLE_INTR);
	int a_ms = find_ev(a_ie, EV_MSLEEP);
	CHECK(a_rst >= 0 && g_ev[a_rst].a == DPTX_MODULE_AUX &&
	      a_id > a_rst && g_ev[a_id].a == DP_INTR_AUX && g_ev[a_id].b == 0 &&
	      a_ie > a_id && g_ev[a_ie].a == DP_INTR_AUX && g_ev[a_ie].b == 1 &&
	      a_ms > a_ie && g_ev[a_ms].a == 100,
	      "D7: aux timeout recovery resets AUX, toggles IRQ, msleep(100)");
	CHECK(g_warn_cnt == 1 && g_dump_msg_calls == 0, "D7: first timeout logged, dump skipped");
	CHECK(_dp_aux_rw(&aux, &rt, &ps) == -ETIMEDOUT && g_warn_cnt == 1,
	      "D7: second timeout suppressed by ratelimit");

	/* D8: swing/preemp update comparison */
	bool upd = false;
	memset(&link.phy_status, 0, sizeof(link.phy_status));
	memset(g_adj_v, 0, sizeof(g_adj_v));
	memset(g_adj_p, 0, sizeof(g_adj_p));
	g_adj_v[0] = 1; g_adj_p[0] = 0; /* swing changed 0->1, preemp stayed 0 */
	dp_link_get_adjusted_vswing_preemp(&link, &upd);
	CHECK(upd == true && link.phy_status.swing_level[0] == 1,
	      "D8: swing-only change sets is_updated=true");
	/* Now swing=1, preemp=0; repeat same request -> must be false! */
	dp_link_get_adjusted_vswing_preemp(&link, &upd);
	CHECK(upd == false, "D8: unchanged (swing=1, preemp=0) sets is_updated=false");
	/* dp_handle_hpd_event gating & diagnostic info */
	pwr.state = DP_POWER_STATE_OFF;
	CHECK(dp_handle_hpd_event(DP_HPD_EVENT_PLUG_IN) == -EBUSY, "hpd_event rejects power-off");
	pwr.state = DP_POWER_STATE_ON;
	g_hpd_event_calls = 0;
	CHECK(dp_handle_hpd_event(DP_HPD_EVENT_IRQ) == 0 && g_hpd_event_calls == 1 &&
	      g_hpd_last_event == DP_HPD_EVENT_IRQ, "hpd_event forwards when power-on");
	(void)g_info_cnt;
	(void)g_parse_cta_calls;
	g_disp = NULL;
}

int main(void)
{
	test_d1_d2_d3();
	test_d4_d9_d10();
	test_d5_d6_d7_d8();
	printf("TEST_R8R7_DP checks=%d failures=%d\n", g_checks, g_fails);
	return g_fails ? 42 : 0;
}
