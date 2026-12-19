// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host-side real-source regression test for:
 *   1. Continuous display invalidation and one-shot cold handoff reset when
 *      regulator_init_complete() has disabled OLED panel LDOs before delayed
 *      xring-drm.ko load (dpu_cont_display.c, dsi_panel.c, dsi_power.c,
 *      dsi_display.c).
 *   2. HyperOS 4 enum idle_mode bit layout alignment and legacy OS3 policy
 *      normalization (dpu_idle_core.h, dpu_idle_cmd.c, dpu_idle_core.c,
 *      dpu_idle_utils.c).
 *   3. CMDList channel register read-modify-write preservation of
 *      CMDLIST_CH_OSD_DEP and ARCACHE (dpu_hw_cmdlist_ops.c).
 *   4. TE IRQ lifecycle symmetry (request_irq/free_irq, IRQ_DISABLE_UNLAZY
 *      cleanup, negative gpio_to_irq guard, and pinctrl restore on failure).
 *
 * All tested functions are extracted verbatim from the real driver sources
 * into "dpu_cont_idle_cmdlist_te_extracted.inc" by the Python test runner.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint64_t phys_addr_t;
typedef uint64_t ktime_t;
typedef int irqreturn_t;

#define __iomem
#define BIT(nr) (1U << (nr))
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define unlikely(x) __builtin_expect(!!(x), 0)
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))
#define READ_ONCE(x) (*(const volatile typeof(x) *)&(x))
#define WRITE_ONCE(x, val) do { *(volatile typeof(x) *)&(x) = (val); } while (0)

#define PAGE_SIZE 4096U
#ifndef EPROBE_DEFER
#define EPROBE_DEFER 517
#endif
#define IRQ_HANDLED 1
#define IRQF_TRIGGER_FALLING (1U << 1)
#define IRQF_ONESHOT (1U << 13)
#define IRQ_DISABLE_UNLAZY (1U << 19)

#define MAX_ERRNO 4095
#define IS_ERR_VALUE(x) ((unsigned long)(void *)(x) >= (unsigned long)-MAX_ERRNO)
static inline void *ERR_PTR(long error) { return (void *)(intptr_t)error; }
__attribute__((unused)) static inline long PTR_ERR(const void *ptr) { return (long)(intptr_t)ptr; }
static inline bool IS_ERR(const void *ptr) { return IS_ERR_VALUE((unsigned long)(uintptr_t)ptr); }
static inline bool IS_ERR_OR_NULL(const void *ptr) { return !ptr || IS_ERR(ptr); }

/* Spinlock and completion stubs */
typedef struct { int locked; } spinlock_t;
#define DEFINE_SPINLOCK(x) spinlock_t x = { 0 }
#define spin_lock_irqsave(lock, flags) do { (void)(lock); (flags) = 0; } while (0)
#define spin_unlock_irqrestore(lock, flags) do { (void)(lock); (void)(flags); } while (0)

struct completion { int done; };
static void init_completion(struct completion *c) { c->done = 0; }
static void reinit_completion(struct completion *c) { c->done = 0; }
static unsigned long msecs_to_jiffies(u32 ms) { return (unsigned long)ms; }

typedef struct { int counter; } atomic_t;
static inline void atomic_set(atomic_t *v, int i) { v->counter = i; }

/* Test assertion harness */
static int g_suites;
static int g_assertions;
static int g_failures;

#define EXPECT_TRUE(cond) do { \
	g_assertions++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: condition false: %s\n", __FILE__, __LINE__, #cond); \
		g_failures++; \
	} \
} while (0)

#define EXPECT_EQ_INT(a, b) do { \
	long long _a = (long long)(a); \
	long long _b = (long long)(b); \
	g_assertions++; \
	if (_a != _b) { \
		fprintf(stderr, "FAIL %s:%d: %s == %lld (expected %lld)\n", \
			__FILE__, __LINE__, #a, _a, _b); \
		g_failures++; \
	} \
} while (0)

#define EXPECT_EQ_U32(a, b) do { \
	u32 _a = (u32)(a); \
	u32 _b = (u32)(b); \
	g_assertions++; \
	if (_a != _b) { \
		fprintf(stderr, "FAIL %s:%d: %s == 0x%x (expected 0x%x)\n", \
			__FILE__, __LINE__, #a, _a, _b); \
		g_failures++; \
	} \
} while (0)

/* Log counters */
static int g_dpu_warn_logs;
static int g_dpu_err_logs;
static int g_dsi_warn_logs;
static int g_dsi_err_logs;
static int g_idle_err_logs;
static int g_idle_info_logs;

#define DPU_INFO(...) do { } while (0)
#define DPU_DEBUG(...) do { } while (0)
#define DPU_WARN(...) do { g_dpu_warn_logs++; } while (0)
#define DPU_ERROR(...) do { g_dpu_err_logs++; } while (0)
#define DSI_INFO(...) do { } while (0)
#define DSI_DEBUG(...) do { } while (0)
#define DSI_WARN(...) do { g_dsi_warn_logs++; } while (0)
#define DSI_ERROR(...) do { g_dsi_err_logs++; } while (0)
#define IDLE_INFO(...) do { g_idle_info_logs++; } while (0)
#define IDLE_DEBUG(...) do { } while (0)
#define IDLE_ERROR(...) do { g_idle_err_logs++; } while (0)
#define DPU_CMDLIST_DEBUG(...) do { } while (0)
#define DPU_REG_DEBUG(...) do { } while (0)
#define DISP_INFO(...) do { } while (0)
#define DISP_TIME_INFO(...) do { } while (0)
#define DISP_DEBUG(...) do { } while (0)
#define DISP_ERROR(...) do { } while (0)
#define INIT_START_TIMING(t) do { (t) = 0; } while (0)
#define END_TIMING_AND_PRINT_IF_EXCEEDS(name, thr, t) do { (void)(name); (void)(thr); (void)(t); } while (0)

/* =========================================================================
 * Mock kernel / DRM / DPU / DSI types
 * ========================================================================= */
struct device_node {
	bool has_cont_display;
	u32 cont_display_val;

	int seq_count;
	const char *seq_names[8];
	int type_count;
	const char *type_names[8];
	int on_state_count;
	u32 on_states[16];

	bool has_logo_reg;
	u64 logo_reg[2];
	int refcount;
};

struct device {
	struct device_node *of_node;
	void *drvdata;
};

struct platform_device {
	struct device dev;
};

static inline struct platform_device *to_platform_device(struct device *dev)
{
	return container_of(dev, struct platform_device, dev);
}
static inline void *dev_get_drvdata(const struct device *dev) { return dev->drvdata; }
static inline void *platform_get_drvdata(const struct platform_device *pdev) { return pdev->dev.drvdata; }

struct page { u64 phys; };
struct clk { const char *name; int enable_cnt; unsigned long rate; };
struct regulator { const char *name; int enabled; int refcnt; };
struct pinctrl { int id; };
struct pinctrl_state { const char *name; };

struct dpu_iomem { void *base; u32 addr; u32 len; };
struct dpu_cap { struct dpu_iomem dpu_mem; };
struct dpu_res_mgr_ctx { struct dpu_cap dpu_cap; };

struct dpu_power_ctrl { bool frame_ctrl_enabled; };
struct dpu_virt_pipeline { struct dpu_power_ctrl power_ctrl; };

struct dpu_kms {
	bool is_asic;
	struct dpu_res_mgr_ctx *res_mgr_ctx;
	struct dpu_virt_pipeline virt_pipeline[2];
};

struct drm_device { struct device *dev; };
struct dpu_drm_device {
	struct drm_device drm_dev;
	struct dpu_kms *dpu_kms;
};
static inline struct dpu_drm_device *to_dpu_drm_dev(struct drm_device *drm_dev)
{
	return container_of(drm_dev, struct dpu_drm_device, drm_dev);
}

struct drm_crtc_state {
	bool active;
	bool active_changed;
	bool connectors_changed;
	bool mode_changed;
};
struct drm_crtc {
	u32 index;
	struct drm_crtc_state *state;
};
static inline u32 drm_crtc_index(const struct drm_crtc *crtc) { return crtc->index; }
struct drm_connector_state {
	struct drm_crtc *crtc;
};
struct drm_encoder {
	struct drm_crtc *crtc;
};
struct drm_connector {
	struct drm_connector_state *state;
};
struct dsi_display;
struct dsi_encoder {
	struct drm_encoder base;
	struct drm_connector *connector;
	struct dsi_display *display;
};
static inline struct dsi_encoder *to_dsi_encoder(struct drm_encoder *enc)
{
	return container_of(enc, struct dsi_encoder, base);
}
struct dsi_connector {
	struct drm_connector base;
	u32 current_power_mode;
	struct dsi_display *display;
	struct drm_encoder *encoder;
};
static inline struct dsi_connector *to_dsi_connector(struct drm_connector *conn)
{
	return container_of(conn, struct dsi_connector, base);
}

/* Panel & DSI types */
#define PANEL_POWER_STATE_SIZE 2
enum {
	DSI_PANEL_POWER_TYPE_LDO = 0,
	DSI_PANEL_POWER_TYPE_GPIO = 1,
};

struct dsi_panel_power_state {
	u32 level;
	u32 delay_ms;
};

struct dsi_panel_power_supply {
	const char *name;
	u32 power_type;
	u32 gpio_id;
	struct dsi_panel_power_state on_state;
	struct dsi_panel_power_state off_state;
};

struct dsi_panel_power_seq {
	u32 supply_info_num;
	struct dsi_panel_power_supply *power_supply_infos;
};

struct dsi_panel_reset_ctrl {
	int gpio;
	bool reset_after_lp11;
};

struct dsi_panel_esd_info {
	int te_gpio;
};

struct dsi_panel_pinctrl_info {
	struct pinctrl *pinctrl_ptr;
	struct pinctrl_state *te_gpio_state;
	struct pinctrl_state *te_work_state;
};

struct dsi_panel_info {
	bool is_fake_panel;
	bool is_primary;
	struct dsi_panel_reset_ctrl reset_ctrl;
	struct dsi_panel_power_seq power_seq;
	struct dsi_panel_esd_info esd_info;
	struct dsi_panel_pinctrl_info pinctrl_info;
	bool dsc_en;
};

struct mipi_dsi_device { struct device dev; };
struct dsi_host { int dummy; };

/* Xiaomi panel extension mocks for mi_dsi_panel_enable / dsi_encoder_enable */
enum {
	DISP_FEATURE_DC = 0,
	DISP_FEATURE_FLAT_MODE = 1,
	DISP_FEATURE_DBI = 2,
	DISP_FEATURE_MAX = 8,
};
#define FEATURE_OFF 0
#define FEATURE_ON 1
#define O2S_PANEL_PA 0x42020aU
#define PANEL_P20 0x20U
#define MI_DISP_EVENT_POWER 1
#define MI_DISP_POWER_ON 1
#define PANEL_STATE_ON 1
#define DPU_POWER_MODE_ON 0
#define DRM_PANEL_EVENT_UNBLANK 2

struct flat_mode_cfg {
	int cur_flat_state;
};
struct mi_dsi_panel_cfg {
	bool ddic_round_corner_enabled;
	bool flatmode_default_on_enabled;
	bool dc_feature_enable;
	bool panel_build_id_read_needed;
	int feature_val[DISP_FEATURE_MAX];
	struct flat_mode_cfg flat_cfg;
	int panel_state;
};
struct drm_panel_build_id_config {
	u8 build_id;
};
struct mi_dsi_panel {
	const char *type;
	struct mi_dsi_panel_cfg mi_cfg;
	struct drm_panel_build_id_config id_config;
};

struct dsi_panel {
	struct mipi_dsi_device mipi_device;
	struct dsi_panel_info panel_info;
	struct dsi_host *host;
	struct mi_dsi_panel mi_panel;
};

enum {
	DSI_CMD_MODE = 0,
	DSI_VIDEO_MODE = 1,
};

enum dsi_ipi_pll_sel {
	DSI_PIXEL_CLOCK_PHY_PLL = 0,
	DSI_PIXEL_CLOCK_DPU_PLL = 1,
};

enum dsi_ipi_clk_mode {
	DSI_IPI_MAIN_PORT0 = 0,
	DSI_IPI_MAIN_PORT1 = 1,
	DSI_IPI_MAIN_DUAL_PORT = 2,
	DSI_IPI_BACKUP_PORT0 = 3,
	DSI_IPI_BACKUP_PORT1 = 4,
	DSI_IPI_BACKUP_DUAL_PORT = 5,
};

struct dsi_display_info {
	u32 dsi_id;
	bool is_dual_port;
	u32 ctrl_mode;
	enum dsi_ipi_pll_sel ipi_pll_sel;
	unsigned long pixel_clk_rate;
};

struct dpu_hw_blk { u32 blk_offset; };
struct dsi_tmg_hw { struct dpu_hw_blk hw_blk; };
struct dsi_tmg { struct dsi_tmg_hw tmg_hw; int id; };
struct dsi_tmg_cfg { u32 dummy; };
struct dsi_ctrl { int id; };
struct dsi_ctrl_cfg { u32 dummy; };
struct dsi_display_port { struct dsi_ctrl *ctrl; struct dsi_tmg *tmg; bool enabled; };
struct dsi_panel_power_mgr { int count; };
struct dsi_mipi_dyn_freq { atomic_t dyn_freq_state; };

#define DSI_MIPI_DYN_FREQ_POWERON 1
#define DSI_PORT_MAX 2
#define USE_CPU 0
#define DPU_OBUF_SCENE_DSI_PORT_SINGLE 0
#define DPU_OBUF_SCENE_DSI_PORT_DUAL 1

struct dsi_display {
	struct platform_device *pdev;
	struct dsi_panel *panel;
	struct dsi_display_info display_info;
	struct dsi_tmg_cfg tmg_cfg;
	struct dsi_display_port port[DSI_PORT_MAX];
	struct dsi_host host;
	struct drm_connector *connector;
	struct dsi_panel_power_mgr *dsi_panel_power_mgr;
	struct dsi_mipi_dyn_freq mipi_dyn_freq;
	struct completion te_completion;
	bool esd_te_irq_enabled;
	bool is_asic;
	bool initialized;
	u32 display_type;
};

#define display_for_each_active_port(i, display) \
	for ((i) = 0; (i) < DSI_PORT_MAX; (i)++) \
		if ((display)->port[(i)].enabled)

struct dsi_power_mgr {
	struct dsi_display *display;
	struct clk *clk_dsi_sys;
	struct clk *clk_dpu_pll;
	bool clk_dpu_pll_enabled;
};
static struct dsi_power_mgr *g_dsi_power_mgr;

/* Idle types */
#define DPU_PARTITION_0 0
#define DPU_PARTITION_1 1
#define DPU_PARTITION_2 2
#define IDLE_POWER_REQUEST 1
#define CTRL_CH 0
#define DPU_INTR_ONLINE0 0

struct dpu_intr_context { int dummy; };
struct dpu_idle_ctx;
struct dpu_idle_ops {
	bool (*check_idle_policy)(u32 idle_policy);
	u32 (*get_basic_policy)(void);
};

struct dpu_idle_ctx {
	struct dpu_kms *dpu_kms;
	struct dpu_intr_context *intr_ctx;
	struct drm_connector *conn;
	struct drm_crtc *crtc;
	struct dpu_idle_ops ops;
	u32 idle_policy;
	u32 restore_mode;
	bool ulps_status;
};
static struct dpu_idle_ctx *g_idle_ctx_singleton;
static struct dpu_idle_ctx *dpu_get_idle_ctx(void) { return g_idle_ctx_singleton; }

/* CMDList types */
struct cmdlist_base {
	u8 *dpu_base;
	u32 dpu_phy_addr;
	u32 cmdlist_offset;
	u32 ctl_top_offset;
};
static struct cmdlist_base g_cmdlist_inst;
static struct cmdlist_base *get_cmdlist_instance(void) { return &g_cmdlist_inst; }

/* =========================================================================
 * Event trace log & mocks for sequencing / leak / failure assertions
 * ========================================================================= */
enum event_kind {
	EV_DSI_HW_POWER_DOWN = 1,
	EV_CLK_DSI_SYS_ON,
	EV_CLK_DSI_SYS_RATE,
	EV_DSI_HW_POWER_UP,
	EV_DSI_CTRL_DEINIT,
	EV_DSI_CTRL_REINIT,
	EV_DSI_CTRL_HW_INIT,
	EV_TMG_DISABLE,
	EV_TMG_OBUFEN,
	EV_TMG_HW_INIT,
	EV_GPIO_OUT,
	EV_PANEL_CREATE,
	EV_DISP_INIT_SET,
	EV_PINCTRL_SELECT,
	EV_IRQ_REQUEST,
	EV_IRQ_FREE,
	EV_DSI_POWER_PUT,
	EV_DSI_POWER_GET,
	EV_DSI_CLK_CTRL,
	EV_DPU_POWER_ENABLE,
	EV_DPU_POWER_DISABLE,
	EV_DSI_DISPLAY_ENABLE,
	EV_MI_READ_PANEL_INFOS,
};

struct event_rec {
	int kind;
	int arg0;
	int arg1;
};

static struct event_rec g_events[128];
static int g_event_cnt;
static void push_event(int kind, int a0, int a1)
{
	if (g_event_cnt < (int)ARRAY_SIZE(g_events)) {
		g_events[g_event_cnt].kind = kind;
		g_events[g_event_cnt].arg0 = a0;
		g_events[g_event_cnt].arg1 = a1;
		g_event_cnt++;
	}
}

/* Mock state */
static struct device_node *g_logo_np;
static int g_logo_memblock_freed;
static int g_logo_pages_freed;
static int g_of_node_puts;

static struct regulator g_mock_regs[4];
static int g_mock_reg_count;
static const char *g_mock_reg_err_name;
static int g_mock_reg_err_code;
__attribute__((unused)) static bool g_mock_reg_null_hit;
static const char *g_mock_reg_null_name;
static int g_reg_get_calls;
static int g_reg_put_calls;
static int g_reg_enable_calls;

static int g_gpio_out_calls;
static int g_gpio_last_val[512];
static u32 g_mdelay_total;

static int g_dsi_hw_power_down_calls;
static int g_dsi_hw_power_up_calls;
static int g_dsi_ctrl_deinit_calls;
static int g_dsi_ctrl_reinit_calls;
static int g_dsi_ctrl_hw_init_calls;
static int g_tmg_disable_calls;
static int g_tmg_hw_init_calls;

static int g_disp_init_set_calls;
static bool g_disp_init_set_last;

static u32 g_idle_vote_stop_calls;
static u32 g_idle_vote_restart_calls;
static u32 g_crtc_desired_power_mask;
static u32 g_last_power_disable_mask;
static int g_power_disable_calls;
static u32 g_last_power_enable_mask;
static int g_power_enable_calls;
static int g_dsi_power_put_calls;
static int g_dsi_power_get_calls;
static bool g_mock_dsi_power_put_ret;
static int g_dsi_clk_ctrl_calls;
static int g_dsi_display_lock_depth;
static int g_dsi_display_lock_calls;
static int g_ulps_enter_calls;
static int g_ulps_exit_calls;
static int g_intr_pipe_disable_calls;
static int g_intr_pipe_restore_calls;
static int g_intr_direct_ctrl_calls;
static int g_encoder_tmg_enable_calls;

static int g_mock_dsi_display_enable_ret;
static int g_dsi_display_enable_calls;
static int g_read_panel_infos_calls;
static int g_round_corner_calls;
static int g_dc_mode_calls;
static int g_csc_temper_comp_calls;
static int g_csc_temper_comp_last_val;
static u32 g_mock_mi_panel_id;
static int g_mi_disp_event_notify_calls;
static int g_esd_ctrl_calls;
static int g_panel_notifier_calls;

static int g_mock_gpio_to_irq_ret;
static int g_mock_request_irq_ret;
static bool g_mock_wait_te_hit;
static int g_request_irq_calls;
static int g_devm_request_irq_calls;
static int g_free_irq_calls;
static int g_irq_set_unlazy_calls;
static int g_irq_clear_unlazy_calls;
static int g_enable_irq_calls;
static int g_disable_irq_calls;
static struct pinctrl_state *g_last_pinctrl_state;
static int g_pinctrl_select_calls;

static u8 g_dpu_mmio[0x1000];

static void (*g_panel_create_hook)(struct dsi_display *display, struct device_node *np);

static void reset_mocks(void)
{
	memset(g_events, 0, sizeof(g_events));
	g_event_cnt = 0;

	g_dpu_warn_logs = 0;
	g_dpu_err_logs = 0;
	g_dsi_warn_logs = 0;
	g_dsi_err_logs = 0;
	g_idle_err_logs = 0;
	g_idle_info_logs = 0;

	g_logo_np = NULL;
	g_logo_memblock_freed = 0;
	g_logo_pages_freed = 0;
	g_of_node_puts = 0;

	memset(g_mock_regs, 0, sizeof(g_mock_regs));
	g_mock_reg_count = 0;
	g_mock_reg_err_name = NULL;
	g_mock_reg_err_code = 0;
	g_mock_reg_null_hit = false;
	g_mock_reg_null_name = NULL;
	g_reg_get_calls = 0;
	g_reg_put_calls = 0;
	g_reg_enable_calls = 0;

	g_gpio_out_calls = 0;
	memset(g_gpio_last_val, -1, sizeof(g_gpio_last_val));
	g_mdelay_total = 0;

	g_dsi_hw_power_down_calls = 0;
	g_dsi_hw_power_up_calls = 0;
	g_dsi_ctrl_deinit_calls = 0;
	g_dsi_ctrl_reinit_calls = 0;
	g_dsi_ctrl_hw_init_calls = 0;
	g_tmg_disable_calls = 0;
	g_tmg_hw_init_calls = 0;

	g_disp_init_set_calls = 0;
	g_disp_init_set_last = false;

	g_idle_vote_stop_calls = 0;
	g_idle_vote_restart_calls = 0;
	g_crtc_desired_power_mask = 0x7;
	g_last_power_disable_mask = 0xdeadbeefU;
	g_power_disable_calls = 0;
	g_last_power_enable_mask = 0xdeadbeefU;
	g_power_enable_calls = 0;
	g_dsi_power_put_calls = 0;
	g_dsi_power_get_calls = 0;
	g_mock_dsi_power_put_ret = true;
	g_dsi_clk_ctrl_calls = 0;
	g_dsi_display_lock_depth = 0;
	g_dsi_display_lock_calls = 0;
	g_ulps_enter_calls = 0;
	g_ulps_exit_calls = 0;
	g_intr_pipe_disable_calls = 0;
	g_intr_pipe_restore_calls = 0;
	g_intr_direct_ctrl_calls = 0;
	g_encoder_tmg_enable_calls = 0;

	g_mock_dsi_display_enable_ret = 0;
	g_dsi_display_enable_calls = 0;
	g_read_panel_infos_calls = 0;
	g_round_corner_calls = 0;
	g_dc_mode_calls = 0;
	g_csc_temper_comp_calls = 0;
	g_csc_temper_comp_last_val = -1;
	g_mock_mi_panel_id = O2S_PANEL_PA;
	g_mi_disp_event_notify_calls = 0;
	g_esd_ctrl_calls = 0;
	g_panel_notifier_calls = 0;

	g_mock_gpio_to_irq_ret = 300;
	g_mock_request_irq_ret = 0;
	g_mock_wait_te_hit = true;
	g_request_irq_calls = 0;
	g_devm_request_irq_calls = 0;
	g_free_irq_calls = 0;
	g_irq_set_unlazy_calls = 0;
	g_irq_clear_unlazy_calls = 0;
	g_enable_irq_calls = 0;
	g_disable_irq_calls = 0;
	g_last_pinctrl_state = NULL;
	g_pinctrl_select_calls = 0;

	memset(g_dpu_mmio, 0, sizeof(g_dpu_mmio));
	g_cmdlist_inst.dpu_base = g_dpu_mmio;
	g_cmdlist_inst.dpu_phy_addr = 0xE7000000U;
	g_cmdlist_inst.cmdlist_offset = 0x500U;
	g_cmdlist_inst.ctl_top_offset = 0x100U;

	g_panel_create_hook = NULL;
}

/* Kernel API mocks */
static int of_property_read_u32(const struct device_node *np, const char *prop, u32 *out)
{
	if (!np || !prop || !out)
		return -EINVAL;
	if (strcmp(prop, "fastboot-display-continuous") == 0 && np->has_cont_display) {
		*out = np->cont_display_val;
		return 0;
	}
	return -ENOENT;
}

__attribute__((unused)) static int of_property_count_strings(const struct device_node *np, const char *prop)
{
	if (!np || !prop)
		return -EINVAL;
	if (strcmp(prop, "dsi-panel-power-seq") == 0)
		return np->seq_count;
	if (strcmp(prop, "dsi-panel-power-type") == 0)
		return np->type_count;
	return -EINVAL;
}

__attribute__((unused)) static int of_property_count_u32_elems(const struct device_node *np, const char *prop)
{
	if (!np || !prop)
		return -EINVAL;
	if (strcmp(prop, "dsi-panel-power-on-state") == 0)
		return np->on_state_count;
	return -EINVAL;
}

__attribute__((unused)) static int of_property_read_string_index(const struct device_node *np, const char *prop,
		int idx, const char **out)
{
	if (!np || !prop || !out || idx < 0)
		return -EINVAL;
	if (strcmp(prop, "dsi-panel-power-seq") == 0 && idx < np->seq_count) {
		*out = np->seq_names[idx];
		return 0;
	}
	if (strcmp(prop, "dsi-panel-power-type") == 0 && idx < np->type_count) {
		*out = np->type_names[idx];
		return 0;
	}
	return -ENOENT;
}

__attribute__((unused)) static int of_property_read_u32_index(const struct device_node *np, const char *prop,
		int idx, u32 *out)
{
	if (!np || !prop || !out || idx < 0)
		return -EINVAL;
	if (strcmp(prop, "dsi-panel-power-on-state") == 0 && idx < np->on_state_count) {
		*out = np->on_states[idx];
		return 0;
	}
	return -ENOENT;
}

static struct device_node *of_find_node_by_path(const char *path)
{
	(void)path;
	if (g_logo_np)
		g_logo_np->refcount++;
	return g_logo_np;
}

static int of_property_read_u64_array(const struct device_node *np, const char *prop,
		unsigned long long *out, size_t sz)
{
	(void)prop;
	if (!np) {
		/* Unpatched release_logo_buffer() only checks IS_ERR(np) so NULL reaches here */
		fprintf(stderr, "FAIL mock of_property_read_u64_array: NULL device_node dereferenced!\n");
		g_failures++;
		return -EINVAL;
	}
	if (!np->has_logo_reg || sz != 2)
		return -ENOENT;
	out[0] = np->logo_reg[0];
	out[1] = np->logo_reg[1];
	return 0;
}

__attribute__((unused)) static void of_node_put(struct device_node *np)
{
	if (np) {
		np->refcount--;
		g_of_node_puts++;
	}
}

static void *__va(phys_addr_t pa) { return (void *)(uintptr_t)pa; }
static void memblock_free(void *ptr, size_t size) { (void)ptr; (void)size; g_logo_memblock_freed++; }
static struct page g_dummy_page;
static struct page *phys_to_page(phys_addr_t pa) { g_dummy_page.phys = pa; return &g_dummy_page; }
static void free_reserved_page(struct page *p) { (void)p; g_logo_pages_freed++; }

__attribute__((unused)) static struct regulator *regulator_get(struct device *dev, const char *id)
{
	int i;
	(void)dev;
	g_reg_get_calls++;
	if (g_mock_reg_err_name && id && strcmp(id, g_mock_reg_err_name) == 0)
		return ERR_PTR(g_mock_reg_err_code);
	if (g_mock_reg_null_name && id && strcmp(id, g_mock_reg_null_name) == 0) {
		g_mock_reg_null_hit = true;
		return NULL;
	}
	for (i = 0; i < g_mock_reg_count; i++) {
		if (g_mock_regs[i].name && id && strcmp(g_mock_regs[i].name, id) == 0) {
			g_mock_regs[i].refcnt++;
			return &g_mock_regs[i];
		}
	}
	return ERR_PTR(-ENODEV);
}

__attribute__((unused)) static struct regulator *regulator_get_optional(struct device *dev, const char *id)
{
	return regulator_get(dev, id);
}

__attribute__((unused)) static int regulator_is_enabled(struct regulator *reg)
{
	return reg ? reg->enabled : -EINVAL;
}

__attribute__((unused)) static void regulator_put(struct regulator *reg)
{
	if (reg) {
		reg->refcnt--;
		g_reg_put_calls++;
	}
}

static bool gpio_is_valid(int gpio) { return gpio >= 0 && gpio < 512; }
__attribute__((unused)) static int gpio_direction_output(unsigned int gpio, int val)
{
	if (gpio >= 512)
		return -EINVAL;
	g_gpio_out_calls++;
	g_gpio_last_val[gpio] = val;
	push_event(EV_GPIO_OUT, (int)gpio, val);
	return 0;
}
__attribute__((unused)) static void mdelay(u32 ms) { g_mdelay_total += ms; }

/* DSI power / TMG / bind helper mocks */
__attribute__((unused)) static void dsi_hw_power_down(void)
{
	g_dsi_hw_power_down_calls++;
	push_event(EV_DSI_HW_POWER_DOWN, 0, 0);
}
static void dsi_hw_power_up(void)
{
	g_dsi_hw_power_up_calls++;
	push_event(EV_DSI_HW_POWER_UP, 0, 0);
}
static int clk_prepare_enable(struct clk *clk)
{
	if (clk)
		clk->enable_cnt++;
	push_event(EV_CLK_DSI_SYS_ON, 0, 0);
	return 0;
}
static void set_clk_dsi_sys_rate(struct clk *clk)
{
	(void)clk;
	push_event(EV_CLK_DSI_SYS_RATE, 0, 0);
}
static bool dsi_display_initialized_get(struct dsi_display *display)
{
	return display->initialized;
}
static int dsi_display_ctrl_cfg_get(struct dsi_display *display, struct dsi_ctrl_cfg *cfg)
{
	(void)display; (void)cfg;
	return 0;
}
__attribute__((unused)) static int dsi_display_ctrl_deinit(struct dsi_display *display)
{
	(void)display;
	g_dsi_ctrl_deinit_calls++;
	push_event(EV_DSI_CTRL_DEINIT, 0, 0);
	return 0;
}
__attribute__((unused)) static int dsi_display_ctrl_reinit(struct dsi_display *display)
{
	g_dsi_ctrl_reinit_calls++;
	push_event(EV_DSI_CTRL_REINIT, g_dsi_display_lock_depth, 0);
	if (display)
		display->initialized = true;
	return 0;
}
__attribute__((unused)) static bool is_dsi_powered_on(void)
{
	return true;
}
static int dsi_ctrl_hw_init(struct dsi_ctrl *ctrl, struct dsi_ctrl_cfg *cfg)
{
	(void)cfg;
	g_dsi_ctrl_hw_init_calls++;
	push_event(EV_DSI_CTRL_HW_INIT, ctrl ? ctrl->id : -1, 0);
	return 0;
}
static int dsi_panel_reset(struct dsi_panel_info *panel_info) { (void)panel_info; return 0; }
static int dsi_ctrl_hw_wait_ready(struct dsi_ctrl *ctrl, struct dsi_ctrl_cfg *cfg)
{
	(void)ctrl; (void)cfg;
	return 0;
}
static int dsi_panel_enable(struct dsi_panel *panel) { (void)panel; return 0; }
static void dsi_display_esd_ctrl_locked(struct dsi_display *display, bool en)
{
	(void)display; (void)en;
}
static enum dsi_ipi_clk_mode dsi_ipi_clk_mode_get(u32 dsi_id, bool is_dual)
{
	(void)dsi_id; (void)is_dual;
	return DSI_IPI_MAIN_PORT0;
}
static void dsi_clk_dpu_dsi_ipi_gt_off(u32 id) { (void)id; }
static void dsi_clk_dpu_dsi_ipi_gt_on(u32 id) { (void)id; }
static void dsi_hw_set_main_ipi_mux(enum dsi_ipi_clk_mode m) { (void)m; }
static int dsi_backup_ipi_clk_set_rate(struct clk *c, unsigned long r, enum dsi_ipi_clk_mode m)
{
	(void)c; (void)r; (void)m;
	return 0;
}

static int dsi_display_tmg_cfg_update(struct dsi_display *d, int mode) { (void)d; (void)mode; return 0; }
__attribute__((unused)) static int dsi_tmg_disable(struct dsi_tmg *tmg)
{
	g_tmg_disable_calls++;
	push_event(EV_TMG_DISABLE, tmg ? tmg->id : -1, 0);
	return 0;
}
static u32 dpu_obuf_get_obufen(int port) { (void)port; return 1; }
static void dsi_hw_tmg_obufen_config(struct dpu_hw_blk *blk, u32 en)
{
	(void)blk; (void)en;
	push_event(EV_TMG_OBUFEN, 0, 0);
}
static void dsi_display_line_buf_level_cfg(struct dsi_display *d, int port) { (void)d; (void)port; }
static int dsi_tmg_hw_init(struct dsi_tmg *tmg, struct dsi_tmg_cfg *cfg)
{
	(void)cfg;
	g_tmg_hw_init_calls++;
	push_event(EV_TMG_HW_INIT, tmg ? tmg->id : -1, 0);
	return 0;
}

/* dsi_display_bind mocks */
static void dsi_display_initialized_set(struct dsi_display *display, bool en)
{
	display->initialized = en;
	g_disp_init_set_calls++;
	g_disp_init_set_last = en;
	push_event(EV_DISP_INIT_SET, en ? 1 : 0, 0);
}
static int dsi_display_panel_create(struct dsi_display *display, struct device_node *np)
{
	push_event(EV_PANEL_CREATE, 0, 0);
	if (g_panel_create_hook)
		g_panel_create_hook(display, np);
	return 0;
}
static void dsi_display_info_init(struct dsi_display *d, struct dsi_display_info *i) { (void)d; (void)i; }
static void dsi_display_tmg_cfg_init(struct dsi_display *d, struct dsi_tmg_cfg *c) { (void)d; (void)c; }
static int dsi_host_init(struct dsi_host *h, struct device *dev) { (void)h; (void)dev; return 0; }
static int dsi_host_deinit(struct dsi_host *h) { (void)h; return 0; }
static struct dsi_encoder g_mock_encoder;
static struct drm_connector g_mock_connector;
static struct drm_encoder *dsi_encoder_create(struct drm_device *drm, struct dsi_display *d)
{
	(void)drm; (void)d;
	return &g_mock_encoder.base;
}
static void dsi_encoder_destroy(struct drm_encoder *e) { (void)e; }
static struct drm_connector *dsi_connector_create(struct drm_device *drm, struct drm_encoder *e, struct dsi_display *d)
{
	(void)drm; (void)e; (void)d;
	return &g_mock_connector;
}
static void dsi_connector_destroy(struct drm_connector *c) { (void)c; }
static int drm_connector_attach_encoder(struct drm_connector *c, struct drm_encoder *e) { (void)c; (void)e; return 0; }
static int dpu_backlight_init(struct dsi_display *d, struct drm_device *drm, struct drm_connector *c) { (void)d; (void)drm; (void)c; return 0; }
static void dpu_backlight_deinit(struct dsi_display *d) { (void)d; }
static int dsi_power_mgr_init(struct dsi_display *d) { (void)d; return 0; }
static void dsi_power_mgr_deinit(void) { }
static int dsi_panel_power_mgr_init(struct dsi_panel_power_mgr **m) { (void)m; return 0; }
static void dsi_panel_power_mgr_deinit(struct dsi_panel_power_mgr *m) { (void)m; }
static int dsi_display_post_init(const struct dpu_iomem *m) { (void)m; return 0; }
static int dsi_display_esd_init(struct dsi_display *d) { (void)d; return 0; }
static void dpu_obuf_scene_trigger_dsi_port(int mode) { (void)mode; }
static void dsi_panel_destroy(struct dsi_panel *p) { (void)p; }

/* Idle mocks */
static void dpu_idle_vote_stop(u32 ch) { (void)ch; g_idle_vote_stop_calls++; }
static void dpu_idle_vote_restart(u32 ch) { (void)ch; g_idle_vote_restart_calls++; }
static u32 get_crtc_desired_power_mask(struct dpu_kms *kms, struct drm_crtc *crtc)
{
	(void)kms; (void)crtc;
	return g_crtc_desired_power_mask;
}
static void dpu_power_disable_for_crtc(struct drm_crtc *crtc, u32 mask, u32 req)
{
	(void)crtc; (void)req;
	g_power_disable_calls++;
	g_last_power_disable_mask = mask;
	push_event(EV_DPU_POWER_DISABLE, (int)mask, 0);
}
static void dpu_power_enable_for_crtc(struct drm_crtc *crtc, u32 mask, u32 req)
{
	(void)crtc; (void)req;
	g_power_enable_calls++;
	g_last_power_enable_mask = mask;
	push_event(EV_DPU_POWER_ENABLE, (int)mask, 0);
}
static void dsi_connector_ulps_enter(struct drm_connector *c) { (void)c; g_ulps_enter_calls++; }
static void dsi_connector_ulps_exit(struct drm_connector *c) { (void)c; g_ulps_exit_calls++; }
static void dpu_intr_pipe_irq_disable(struct dpu_intr_context *ctx, int t)
{
	(void)ctx; (void)t;
	g_intr_pipe_disable_calls++;
}
static void dpu_intr_pipe_irq_restore(struct dpu_intr_context *ctx, int t)
{
	(void)ctx; (void)t;
	g_intr_pipe_restore_calls++;
}
static void dpu_interrupt_irq_direct_ctrl(struct dpu_intr_context *ctx, int t, bool en)
{
	(void)ctx; (void)t; (void)en;
	g_intr_direct_ctrl_calls++;
}
__attribute__((unused)) static void dsi_display_lock(struct dsi_display *d)
{
	(void)d;
	g_dsi_display_lock_calls++;
	g_dsi_display_lock_depth++;
}
__attribute__((unused)) static void dsi_display_unlock(struct dsi_display *d)
{
	(void)d;
	g_dsi_display_lock_depth--;
}
__attribute__((unused)) static bool dsi_power_put(struct drm_connector *c)
{
	g_dsi_power_put_calls++;
	push_event(EV_DSI_POWER_PUT, g_dsi_display_lock_depth, 0);
	if (g_mock_dsi_power_put_ret && c && to_dsi_connector(c)->display)
		dsi_display_initialized_set(to_dsi_connector(c)->display, false);
	return g_mock_dsi_power_put_ret;
}
__attribute__((unused)) static void dsi_power_get(struct drm_connector *c)
{
	(void)c;
	g_dsi_power_get_calls++;
	push_event(EV_DSI_POWER_GET, 0, 0);
}
__attribute__((unused)) static int dsi_power_get_and_reinit(struct drm_connector *c)
{
	dsi_power_get(c);
	if (c && to_dsi_connector(c)->display &&
	    !to_dsi_connector(c)->display->initialized)
		return dsi_display_ctrl_reinit(to_dsi_connector(c)->display);
	return 0;
}
static void dsi_connector_clk_ctrl(struct drm_connector *c, bool en)
{
	(void)c;
	g_dsi_clk_ctrl_calls++;
	push_event(EV_DSI_CLK_CTRL, en ? 1 : 0, 0);
}
static void dsi_encoder_tmg_enable(struct dsi_encoder *e)
{
	(void)e;
	g_encoder_tmg_enable_calls++;
}
static void trace_dpu_cmd_idle_enter(const char *s, u32 p) { (void)s; (void)p; }
static void trace_dpu_cmd_idle_exit(const char *s, u32 p) { (void)s; (void)p; }

/* Encoder & Xiaomi panel enable mocks */
static int dsi_display_enable(struct dsi_display *d)
{
	(void)d;
	g_dsi_display_enable_calls++;
	push_event(EV_DSI_DISPLAY_ENABLE, g_mock_dsi_display_enable_ret, 0);
	return g_mock_dsi_display_enable_ret;
}
static void dsi_panel_event_notifier_trigger(u32 ev, struct dsi_panel *p)
{
	(void)ev; (void)p;
	g_panel_notifier_calls++;
}
static void dsi_display_esd_ctrl(struct dsi_display *d, bool en)
{
	(void)d; (void)en;
	g_esd_ctrl_calls++;
}
static int mi_dsi_display_read_panel_infos(struct dsi_display *d)
{
	(void)d;
	g_read_panel_infos_calls++;
	push_event(EV_MI_READ_PANEL_INFOS, 0, 0);
	return 0;
}
static int mi_dsi_panel_set_round_corner_locked(struct dsi_panel *p, bool en)
{
	(void)p; (void)en;
	g_round_corner_calls++;
	return 0;
}
static int mi_dsi_panel_set_dc_mode_locked(struct dsi_panel *p, bool en, bool sync)
{
	(void)p; (void)en; (void)sync;
	g_dc_mode_calls++;
	return 0;
}
static u32 mi_get_panel_id_by_dsi_panel(struct dsi_panel *p)
{
	(void)p;
	return g_mock_mi_panel_id;
}
static int mi_dsi_panel_csc_by_temper_comp_locked(struct dsi_panel *p, int val, bool sync)
{
	(void)p; (void)sync;
	g_csc_temper_comp_calls++;
	g_csc_temper_comp_last_val = val;
	return 0;
}
static int mi_get_disp_id(const char *type)
{
	return (type && strcmp(type, "secondary") == 0) ? 1 : 0;
}
static void mi_disp_feature_event_notify_by_type(int id, u32 ev, size_t sz, int val)
{
	(void)id; (void)ev; (void)sz; (void)val;
	g_mi_disp_event_notify_calls++;
}

/* TE IRQ & pinctrl mocks */
static int gpio_to_irq(unsigned int gpio)
{
	(void)gpio;
	return g_mock_gpio_to_irq_ret;
}
static void irq_set_status_flags(unsigned int irq, unsigned long set)
{
	(void)irq;
	if (set & IRQ_DISABLE_UNLAZY)
		g_irq_set_unlazy_calls++;
}
static void irq_clear_status_flags(unsigned int irq, unsigned long clr)
{
	(void)irq;
	if (clr & IRQ_DISABLE_UNLAZY)
		g_irq_clear_unlazy_calls++;
}
static irqreturn_t dsi_display_te_irq_handler(int irq, void *data)
{
	(void)irq; (void)data;
	return IRQ_HANDLED;
}
__attribute__((unused))
static int request_irq(unsigned int irq, irqreturn_t (*handler)(int, void *),
		unsigned long flags, const char *name, void *dev)
{
	(void)handler; (void)flags; (void)name; (void)dev;
	g_request_irq_calls++;
	push_event(EV_IRQ_REQUEST, (int)irq, g_mock_request_irq_ret);
	return g_mock_request_irq_ret;
}
__attribute__((unused))
static int devm_request_irq(struct device *dev, unsigned int irq,
		irqreturn_t (*handler)(int, void *), unsigned long flags,
		const char *name, void *dev_id)
{
	(void)dev; (void)handler; (void)flags; (void)name; (void)dev_id;
	g_devm_request_irq_calls++;
	push_event(EV_IRQ_REQUEST, (int)irq, g_mock_request_irq_ret);
	return g_mock_request_irq_ret;
}
static void free_irq(unsigned int irq, void *dev_id)
{
	(void)dev_id;
	g_free_irq_calls++;
	push_event(EV_IRQ_FREE, (int)irq, 0);
}
static void enable_irq(unsigned int irq) { (void)irq; g_enable_irq_calls++; }
static void disable_irq(unsigned int irq) { (void)irq; g_disable_irq_calls++; }
static unsigned long wait_for_completion_timeout(struct completion *c, unsigned long timeout)
{
	(void)c;
	return g_mock_wait_te_hit ? timeout : 0UL;
}
static int pinctrl_select_state(struct pinctrl *p, struct pinctrl_state *st)
{
	if (IS_ERR_OR_NULL(p) || IS_ERR_OR_NULL(st)) {
		fprintf(stderr, "FAIL mock pinctrl_select_state: invalid pinctrl/state passed to pinctrl_select_state!\n");
		g_failures++;
		return -EINVAL;
	}
	g_pinctrl_select_calls++;
	g_last_pinctrl_state = st;
	push_event(EV_PINCTRL_SELECT, st->name && strcmp(st->name, "work") == 0 ? 1 : 0, 0);
	return 0;
}
__attribute__((unused))
static const char *dsi_display_type_name_get(u32 t) { (void)t; return "primary"; }

/* MMIO readl / writel */
static u32 readl(const void *addr)
{
	u32 v = 0;
	memcpy(&v, addr, sizeof(v));
	return v;
}
static void writel(u32 val, void *addr)
{
	memcpy(addr, &val, sizeof(val));
}

/* Forward declaration needed by extracted dpu_hw_cmdlist_ops.c */
void cmdlist_outp32(struct cmdlist_base *cmdlist, u32 offset, u32 val);

/* Pull in verbatim extracted real driver code */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "dpu_cont_idle_cmdlist_te_extracted.inc"
#pragma GCC diagnostic pop

/* Helper to reset static cont_display state cleanly between suites */
static void reset_cont_display_state(u32 ctrl_val)
{
	g_cont_display_ctrl = ctrl_val;
#ifdef HAVE_CONT_DISPLAY_INVALIDATE
	g_cont_display_hw_handoff_mask = 0;
#endif
}

/* Helper hook invoked during mock dsi_display_panel_create() */
__attribute__((unused)) static struct device_node *g_hook_panel_np;
static void call_validate_supplies(struct device_node *np, struct dsi_panel *panel)
{
#ifdef HAVE_CONT_DISPLAY_INVALIDATE
#ifdef HAVE_VALIDATE_IS_PRIMARY
	dsi_panel_validate_cont_display_supplies(np, panel ? &panel->mipi_device.dev : NULL,
			panel ? panel->panel_info.is_primary : false);
#else
	dsi_panel_validate_cont_display_supplies(np, panel ? &panel->mipi_device.dev : NULL);
#endif
#else
	(void)np; (void)panel;
#endif
}

static void panel_create_validate_and_reset_hook(struct dsi_display *display, struct device_node *np)
{
	(void)np;
#ifdef HAVE_CONT_DISPLAY_INVALIDATE
	call_validate_supplies(g_hook_panel_np, display->panel);
	dsi_panel_reset_degraded_cont_display_gpios(display->panel);
#else
	(void)display;
#endif
}

static int find_event_index(int kind, int start_idx)
{
	int i;
	for (i = start_idx; i < g_event_cnt; i++) {
		if (g_events[i].kind == kind)
			return i;
	}
	return -1;
}

/* =========================================================================
 * Suite 1: Delayed load (mldo7/hldo9 disabled) -> full cold-start handoff
 * ========================================================================= */
static void test_suite_delayed_load_cont_display_degrade(void)
{
	struct dpu_drm_device dpu_drm;
	struct dpu_kms kms;
	struct dpu_res_mgr_ctx res_ctx;
	struct platform_device dpu_pdev;
	struct platform_device dsi_pdev;
	struct device_node dpu_np;
	struct device_node panel_np;
	struct dsi_display disp;
	struct dsi_panel panel;
	struct dsi_panel_power_supply supplies[3];
	struct dsi_power_mgr dsi_pmgr;
	struct clk clk_sys;
	struct dsi_tmg tmg0;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(1);

	memset(&dpu_drm, 0, sizeof(dpu_drm));
	memset(&kms, 0, sizeof(kms));
	memset(&res_ctx, 0, sizeof(res_ctx));
	memset(&dpu_pdev, 0, sizeof(dpu_pdev));
	memset(&dsi_pdev, 0, sizeof(dsi_pdev));
	memset(&dpu_np, 0, sizeof(dpu_np));
	memset(&panel_np, 0, sizeof(panel_np));
	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));
	memset(supplies, 0, sizeof(supplies));
	memset(&dsi_pmgr, 0, sizeof(dsi_pmgr));
	memset(&clk_sys, 0, sizeof(clk_sys));
	memset(&tmg0, 0, sizeof(tmg0));

	/* Match real dijun DT: fastboot-display-continuous = <1>, mldo7 + dvdd_en + hldo9 */
	dpu_np.has_cont_display = true;
	dpu_np.cont_display_val = 1;
	dpu_pdev.dev.of_node = &dpu_np;
	dpu_pdev.dev.drvdata = &dpu_drm.drm_dev;
	dpu_drm.drm_dev.dev = &dpu_pdev.dev;
	dpu_drm.dpu_kms = &kms;
	kms.is_asic = true;
	kms.res_mgr_ctx = &res_ctx;

	panel_np.seq_count = 3;
	panel_np.seq_names[0] = "vddio";
	panel_np.seq_names[1] = "dvdd_en";
	panel_np.seq_names[2] = "vci";
	panel_np.type_count = 3;
	panel_np.type_names[0] = "LDO";
	panel_np.type_names[1] = "GPIO";
	panel_np.type_names[2] = "LDO";
	panel_np.on_state_count = 6;
	panel_np.on_states[0] = 1800000; panel_np.on_states[1] = 1;
	panel_np.on_states[2] = 1;       panel_np.on_states[3] = 1;
	panel_np.on_states[4] = 3000000; panel_np.on_states[5] = 10;

	/* Window #3 exact silicon state: regulator_init_complete disabled mldo7 and hldo9 */
	g_mock_regs[0].name = "vddio"; g_mock_regs[0].enabled = 0;
	g_mock_regs[1].name = "vci";   g_mock_regs[1].enabled = 0;
	g_mock_reg_count = 2;

	panel.panel_info.is_fake_panel = false;
	panel.panel_info.is_primary = true;
	panel.panel_info.reset_ctrl.gpio = 142;
	supplies[0].name = "vddio";   supplies[0].power_type = DSI_PANEL_POWER_TYPE_LDO;
	supplies[1].name = "dvdd_en"; supplies[1].power_type = DSI_PANEL_POWER_TYPE_GPIO;
	supplies[1].gpio_id = 145;    supplies[1].off_state.level = 0; supplies[1].off_state.delay_ms = 5;
	supplies[2].name = "vci";     supplies[2].power_type = DSI_PANEL_POWER_TYPE_LDO;
	panel.panel_info.power_seq.supply_info_num = 3;
	panel.panel_info.power_seq.power_supply_infos = supplies;

	disp.pdev = &dsi_pdev;
	disp.panel = &panel;
	disp.display_info.dsi_id = 0;
	disp.display_info.is_dual_port = false;
	disp.display_info.ipi_pll_sel = DSI_PIXEL_CLOCK_PHY_PLL;
	tmg0.id = 0;
	disp.port[0].tmg = &tmg0;
	disp.port[0].enabled = true;
	dsi_pdev.dev.of_node = &panel_np;
	dsi_pdev.dev.drvdata = &disp;

	dsi_pmgr.display = &disp;
	dsi_pmgr.clk_dsi_sys = &clk_sys;
	g_dsi_power_mgr = &dsi_pmgr;

	/* Step 1: dpu_cont_display_status_get() reads DT = 1 */
	dpu_cont_display_status_get(&dpu_drm.drm_dev);
	EXPECT_TRUE(is_cont_display_enabled());

	/* Step 2: dsi_display_bind() invokes panel_create -> supply validate -> gpio reset, then sets initialized */
	g_hook_panel_np = &panel_np;
	g_panel_create_hook = panel_create_validate_and_reset_hook;
	EXPECT_EQ_INT(dsi_display_bind(&dsi_pdev.dev, &dpu_pdev.dev, NULL), 0);

	/* Must have degraded cont_display synchronously before dsi_display_initialized_set() */
	EXPECT_TRUE(!is_cont_display_enabled());
	EXPECT_EQ_INT(g_dpu_warn_logs, 1);
	EXPECT_EQ_INT(g_dsi_warn_logs, 1);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_disp_init_set_calls, 1);
	EXPECT_TRUE(!g_disp_init_set_last);
	{
		int ev_panel = find_event_index(EV_PANEL_CREATE, 0);
		int ev_init = find_event_index(EV_DISP_INIT_SET, 0);
		EXPECT_TRUE(ev_panel >= 0 && ev_init > ev_panel);
	}
	/* Regulator get/put balanced with zero enable calls */
	EXPECT_EQ_INT(g_reg_get_calls, 1);
	EXPECT_EQ_INT(g_reg_put_calls, 1);
	EXPECT_EQ_INT(g_mock_regs[0].refcnt, 0);
	EXPECT_EQ_INT(g_reg_enable_calls, 0);
	/* Stale panel reset and dvdd_en GPIOs pulled low */
	EXPECT_EQ_INT(g_gpio_out_calls, 2);
	EXPECT_EQ_INT(g_gpio_last_val[142], 0);
	EXPECT_EQ_INT(g_gpio_last_val[145], 0);
	EXPECT_EQ_U32(g_mdelay_total, 5U);

	/* Step 3: dsi_power_up() follows stock clock->rate->power_up order without
	 * calling dsi_hw_power_down() while UEFI DPU partitions are still active */
	dsi_power_up();
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	EXPECT_EQ_INT(g_dsi_hw_power_up_calls, 1);
	{
		int ev_clk = find_event_index(EV_CLK_DSI_SYS_ON, 0);
		int ev_rate = find_event_index(EV_CLK_DSI_SYS_RATE, 0);
		int ev_up = find_event_index(EV_DSI_HW_POWER_UP, 0);
		EXPECT_TRUE(ev_clk >= 0 && ev_rate > ev_clk && ev_up > ev_rate);
	}
	dsi_power_up();
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	EXPECT_EQ_INT(g_dsi_hw_power_up_calls, 2);

	/* Step 4: First __dsi_display_enable() safely deinits stale UEFI DSI SCTRL/PHY
	 * once before ctrl_hw_init and disables stale UEFI TMG0 once before obufen + hw_init */
	EXPECT_EQ_INT(__dsi_display_enable(&disp, true), 0);
	EXPECT_EQ_INT(g_dsi_ctrl_deinit_calls, 1);
	EXPECT_EQ_INT(g_dsi_ctrl_hw_init_calls, 1);
	EXPECT_EQ_INT(g_tmg_disable_calls, 1);
	EXPECT_EQ_INT(g_tmg_hw_init_calls, 1);
	{
		int ev_deinit = find_event_index(EV_DSI_CTRL_DEINIT, 0);
		int ev_init = find_event_index(EV_DSI_CTRL_HW_INIT, 0);
		int ev_td = find_event_index(EV_TMG_DISABLE, 0);
		int ev_ob = find_event_index(EV_TMG_OBUFEN, 0);
		int ev_ti = find_event_index(EV_TMG_HW_INIT, 0);
		EXPECT_TRUE(ev_td >= 0 && ev_deinit > ev_td && ev_init > ev_deinit);
		EXPECT_TRUE(ev_ob > ev_init && ev_ti > ev_ob);
	}
	/* Second enable cycle must NOT repeat stale UEFI DSI deinit or TMG disable */
	disp.initialized = false;
	EXPECT_EQ_INT(__dsi_display_enable(&disp, true), 0);
	EXPECT_EQ_INT(g_dsi_ctrl_deinit_calls, 1);
	EXPECT_EQ_INT(g_dsi_ctrl_hw_init_calls, 2);
	EXPECT_EQ_INT(g_tmg_disable_calls, 1);
	EXPECT_EQ_INT(g_tmg_hw_init_calls, 2);

	/* Subcase 1B: Only second LDO (vci/hldo9) dropped + -EPROBE_DEFER retry preserves unconsumed reset bits */
	reset_mocks();
	reset_cont_display_state(1);
	disp.initialized = false;
	g_mock_regs[0].name = "vddio"; g_mock_regs[0].enabled = 1;
	g_mock_regs[1].name = "vci";   g_mock_regs[1].enabled = 0;
	g_mock_reg_count = 2;

	dpu_cont_display_status_get(&dpu_drm.drm_dev);
	EXPECT_TRUE(is_cont_display_enabled());
#ifdef HAVE_CONT_DISPLAY_INVALIDATE
	call_validate_supplies(&panel_np, &panel);
	dsi_panel_reset_degraded_cont_display_gpios(&panel);
#endif
	EXPECT_TRUE(!is_cont_display_enabled());
	EXPECT_EQ_INT(g_reg_get_calls, 2);
	EXPECT_EQ_INT(g_reg_put_calls, 2);
	EXPECT_EQ_INT(g_mock_regs[0].refcnt, 0);
	EXPECT_EQ_INT(g_mock_regs[1].refcnt, 0);

	/* Simulate -EPROBE_DEFER retry calling dpu_cont_display_status_get() again before power_up/enable */
	dpu_cont_display_status_get(&dpu_drm.drm_dev);
	EXPECT_TRUE(!is_cont_display_enabled());
	dsi_power_up();
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	EXPECT_EQ_INT(__dsi_display_enable(&disp, true), 0);
	EXPECT_EQ_INT(g_dsi_ctrl_deinit_calls, 1);
	EXPECT_EQ_INT(g_tmg_disable_calls, 1);
}

/* =========================================================================
 * Suite 2: Early load (LDOs intact), DT=0, boundaries, and release_logo_buffer
 * ========================================================================= */
static void test_suite_early_load_and_boundary_cases(void)
{
	struct dpu_drm_device dpu_drm;
	struct dpu_kms kms;
	struct dpu_res_mgr_ctx res_ctx;
	struct platform_device dpu_pdev;
	struct platform_device dsi_pdev;
	struct device_node dpu_np;
	struct device_node panel_np;
	struct device_node logo_np;
	struct dsi_display disp;
	struct dsi_panel panel;
	struct dsi_power_mgr dsi_pmgr;
	struct clk clk_sys;
	struct dsi_tmg tmg0;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(1);

	memset(&dpu_drm, 0, sizeof(dpu_drm));
	memset(&kms, 0, sizeof(kms));
	memset(&res_ctx, 0, sizeof(res_ctx));
	memset(&dpu_pdev, 0, sizeof(dpu_pdev));
	memset(&dsi_pdev, 0, sizeof(dsi_pdev));
	memset(&dpu_np, 0, sizeof(dpu_np));
	memset(&panel_np, 0, sizeof(panel_np));
	memset(&logo_np, 0, sizeof(logo_np));
	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));
	memset(&dsi_pmgr, 0, sizeof(dsi_pmgr));
	memset(&clk_sys, 0, sizeof(clk_sys));
	memset(&tmg0, 0, sizeof(tmg0));

	dpu_np.has_cont_display = true;
	dpu_np.cont_display_val = 1;
	dpu_pdev.dev.of_node = &dpu_np;
	dpu_pdev.dev.drvdata = &dpu_drm.drm_dev;
	dpu_drm.drm_dev.dev = &dpu_pdev.dev;
	dpu_drm.dpu_kms = &kms;
	kms.res_mgr_ctx = &res_ctx;

	panel_np.seq_count = 3;
	panel_np.seq_names[0] = "vddio";
	panel_np.seq_names[1] = "dvdd_en";
	panel_np.seq_names[2] = "vci";
	panel_np.type_count = 3;
	panel_np.type_names[0] = "LDO";
	panel_np.type_names[1] = "GPIO";
	panel_np.type_names[2] = "LDO";
	panel_np.on_state_count = 6;
	panel_np.on_states[0] = 1800000; panel_np.on_states[1] = 1;
	panel_np.on_states[2] = 1;       panel_np.on_states[3] = 1;
	panel_np.on_states[4] = 3000000; panel_np.on_states[5] = 10;

	/* Early load: both mldo7 and hldo9 still enabled -> keep seamless cont_display */
	g_mock_regs[0].name = "vddio"; g_mock_regs[0].enabled = 1;
	g_mock_regs[1].name = "vci";   g_mock_regs[1].enabled = 1;
	g_mock_reg_count = 2;

	panel.panel_info.is_primary = true;
	panel.panel_info.reset_ctrl.gpio = 142;
	disp.pdev = &dsi_pdev;
	disp.panel = &panel;
	disp.port[0].tmg = &tmg0;
	disp.port[0].enabled = true;
	dsi_pdev.dev.of_node = &panel_np;
	dsi_pdev.dev.drvdata = &disp;
	dsi_pmgr.display = &disp;
	dsi_pmgr.clk_dsi_sys = &clk_sys;
	g_dsi_power_mgr = &dsi_pmgr;

	dpu_cont_display_status_get(&dpu_drm.drm_dev);
	g_hook_panel_np = &panel_np;
	g_panel_create_hook = panel_create_validate_and_reset_hook;
	EXPECT_EQ_INT(dsi_display_bind(&dsi_pdev.dev, &dpu_pdev.dev, NULL), 0);
	EXPECT_TRUE(is_cont_display_enabled());
	EXPECT_TRUE(disp.initialized);
	EXPECT_EQ_INT(g_gpio_out_calls, 0);
	dsi_power_up();
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	EXPECT_EQ_INT(dsi_display_tmg_init(&disp), 0);
	EXPECT_EQ_INT(g_tmg_disable_calls, 0);

	/* Normal continuous-display completion disables cont_display cleanly with zero hw reset */
	dpu_cont_display_disable();
	EXPECT_TRUE(!is_cont_display_enabled());
#ifdef HAVE_CONT_DISPLAY_INVALIDATE
	EXPECT_TRUE(!dpu_cont_display_consume_hw_reset(DPU_CONT_DISPLAY_RESET_DSI_HW));
#endif

	/* Boundary: DT fastboot-display-continuous = 0 -> no validation, no stale reset */
	reset_mocks();
	reset_cont_display_state(1);
	dpu_np.cont_display_val = 0;
	g_mock_regs[0].name = "vddio"; g_mock_regs[0].enabled = 0;
	g_mock_reg_count = 1;
	dpu_cont_display_status_get(&dpu_drm.drm_dev);
	EXPECT_TRUE(!is_cont_display_enabled());
#ifdef HAVE_CONT_DISPLAY_INVALIDATE
	call_validate_supplies(&panel_np, &panel);
	EXPECT_TRUE(!dpu_cont_display_consume_hw_reset(0));
	EXPECT_TRUE(!dpu_cont_display_consume_hw_reset(DPU_CONT_DISPLAY_RESET_DSI_HW));
#endif
	EXPECT_EQ_INT(g_reg_get_calls, 0);

	/* Boundary: regulator_get_optional returns ERR_PTR(-EPROBE_DEFER) or NULL -> log warn, no false invalidate */
	reset_mocks();
	reset_cont_display_state(1);
	dpu_np.cont_display_val = 1;
	dpu_cont_display_status_get(&dpu_drm.drm_dev);
	g_mock_reg_err_name = "vddio";
	g_mock_reg_err_code = -EPROBE_DEFER;
	g_mock_reg_null_name = "vci";
#ifdef HAVE_CONT_DISPLAY_INVALIDATE
	call_validate_supplies(&panel_np, &panel);
	EXPECT_TRUE(g_mock_reg_null_hit);
	EXPECT_EQ_INT(g_dsi_warn_logs, 2);
#endif
	EXPECT_TRUE(is_cont_display_enabled());
	EXPECT_EQ_INT(g_reg_put_calls, 0);

	/* Subcase 2B: Dual-panel isolation - secondary panel must NOT invalidate primary cont_display
	 * nor steal primary's one-shot DPU_CONT_DISPLAY_RESET_PANEL_GPIO reset bit */
	{
		struct dsi_panel panel_sec;

		reset_mocks();
		reset_cont_display_state(1);
		memset(&panel_sec, 0, sizeof(panel_sec));
		panel_sec.panel_info.is_primary = false;
		panel_sec.panel_info.reset_ctrl.gpio = 200;
		dpu_np.cont_display_val = 1;
		dpu_cont_display_status_get(&dpu_drm.drm_dev);
		g_mock_regs[0].name = "vddio"; g_mock_regs[0].enabled = 0;
		g_mock_regs[1].name = "vci";   g_mock_regs[1].enabled = 0;
		g_mock_reg_count = 2;

		call_validate_supplies(&panel_np, &panel_sec);
		EXPECT_TRUE(is_cont_display_enabled());
		EXPECT_EQ_INT(g_reg_get_calls, 0);

#ifdef HAVE_CONT_DISPLAY_INVALIDATE
		dpu_cont_display_invalidate("primary-ldo-drop");
		dsi_panel_reset_degraded_cont_display_gpios(&panel_sec);
		EXPECT_EQ_INT(g_gpio_out_calls, 0);
		/* Primary reset bit must remain intact for primary panel */
		dsi_panel_reset_degraded_cont_display_gpios(&panel);
		EXPECT_EQ_INT(g_gpio_out_calls, 1);
		EXPECT_EQ_INT(g_gpio_last_val[142], 0);
#endif
	}

	/* Malformed DT property counts (mismatched seq/type or odd on_state_size) */
	reset_mocks();
	reset_cont_display_state(1);
	dpu_np.cont_display_val = 1;
	dpu_cont_display_status_get(&dpu_drm.drm_dev);
	panel_np.on_state_count = 5;
#ifdef HAVE_CONT_DISPLAY_INVALIDATE
	call_validate_supplies(&panel_np, &panel);
	call_validate_supplies(NULL, &panel);
	dsi_panel_validate_cont_display_supplies(&panel_np, NULL
#ifdef HAVE_VALIDATE_IS_PRIMARY
			, true
#endif
	);
#endif
	EXPECT_EQ_INT(g_reg_get_calls, 0);

	/* release_logo_buffer(): NULL node must not dereference; valid node must of_node_put() */
	reset_mocks();
	g_logo_np = NULL;
	release_logo_buffer();
	EXPECT_EQ_INT(g_dpu_err_logs, 1);
	EXPECT_EQ_INT(g_logo_memblock_freed, 0);
	EXPECT_EQ_INT(g_of_node_puts, 0);

	reset_mocks();
	logo_np.has_logo_reg = true;
	logo_np.logo_reg[0] = 0x20000000ULL;
	logo_np.logo_reg[1] = 3ULL * PAGE_SIZE;
	logo_np.refcount = 0;
	g_logo_np = &logo_np;
	release_logo_buffer();
	EXPECT_EQ_INT(g_logo_memblock_freed, 1);
	EXPECT_EQ_INT(g_logo_pages_freed, 3);
	EXPECT_EQ_INT(logo_np.refcount, 0);
	EXPECT_EQ_INT(g_of_node_puts, 1);
}

/* =========================================================================
 * Suite 3: OS4 idle_policy bit layout, normalization, and power masks
 * ========================================================================= */
static void test_suite_os4_idle_policy_alignment(void)
{
	struct dpu_idle_ctx ctx;
	struct dpu_kms kms;
	struct dpu_intr_context intr_ctx;
	struct drm_crtc crtc;
	struct dsi_connector conn;
	struct dsi_encoder enc;
	struct dsi_display disp;
	struct dsi_tmg tmg0;

	g_suites++;
	reset_mocks();

	memset(&ctx, 0, sizeof(ctx));
	memset(&kms, 0, sizeof(kms));
	memset(&intr_ctx, 0, sizeof(intr_ctx));
	memset(&crtc, 0, sizeof(crtc));
	memset(&conn, 0, sizeof(conn));
	memset(&enc, 0, sizeof(enc));
	memset(&disp, 0, sizeof(disp));
	memset(&tmg0, 0, sizeof(tmg0));
	crtc.index = 0;
	disp.port[0].tmg = &tmg0;
	disp.port[0].enabled = true;
	disp.initialized = true;
	enc.display = &disp;
	enc.connector = &conn.base;
	conn.display = &disp;
	conn.encoder = &enc.base;
	ctx.dpu_kms = &kms;
	ctx.intr_ctx = &intr_ctx;
	ctx.conn = &conn.base;
	ctx.crtc = &crtc;
	ctx.ops.check_idle_policy = dpu_cmd_idle_check_idle_policy;
	ctx.ops.get_basic_policy = dpu_cmd_idle_get_basic_policy;
	g_idle_ctx_singleton = &ctx;

	/* Exact stock OS4 BASIC_POLICY = 0x04 (BIT(2) = IDLE_ISR_OFF) and BIT(4) = IDLE_DSI_POWER_OFF */
	EXPECT_EQ_U32(dpu_cmd_idle_get_basic_policy(), 0x04U);
	EXPECT_EQ_U32((u32)IDLE_ISR_OFF, BIT(2));
	EXPECT_EQ_U32((u32)IDLE_MIPI_ULPS, BIT(3));
	EXPECT_EQ_U32((u32)IDLE_DSI_POWER_OFF, BIT(4));
	EXPECT_EQ_U32((u32)IDLE_P0_POWER_OFF, BIT(5));
	EXPECT_EQ_U32((u32)IDLE_P1_POWER_OFF, BIT(6));
	EXPECT_EQ_U32((u32)IDLE_P2_POWER_OFF, BIT(7));
	EXPECT_TRUE((u32)IDLE_DSI_CLK_OFF != BIT(4));

	/* Stock OS4 panel DT idle-policy = <0xec> must pass without IDLE_ERROR */
	EXPECT_TRUE(dpu_cmd_idle_check_idle_policy(0xecU));
	EXPECT_TRUE(dpu_cmd_idle_check_idle_policy(0x04U));
	EXPECT_TRUE(dpu_cmd_idle_check_idle_policy(0x0cU));
	EXPECT_EQ_INT(g_idle_err_logs, 0);

	/* IDLE_NONE (0x0) returns false quietly; invalid masks emit IDLE_ERROR */
	EXPECT_TRUE(!dpu_cmd_idle_check_idle_policy(0x0U));
	EXPECT_EQ_INT(g_idle_err_logs, 0);
	EXPECT_TRUE(!dpu_cmd_idle_check_idle_policy(0xdeadU));
	EXPECT_EQ_INT(g_idle_err_logs, 1);

	/* dpu_idle_set_idle_policy: OS4 0xec directly accepted; legacy OS3 0x386/0x06 normalized */
	dpu_idle_set_idle_policy(0xecU);
	EXPECT_EQ_U32(ctx.idle_policy, 0xecU);
	EXPECT_EQ_U32(g_idle_vote_stop_calls, 1U);
	EXPECT_EQ_U32(g_idle_vote_restart_calls, 1U);

	dpu_idle_set_idle_policy(0x06U);
	EXPECT_EQ_U32(ctx.idle_policy, 0x0cU);

	dpu_idle_set_idle_policy(0x386U);
	EXPECT_EQ_U32(ctx.idle_policy, 0xecU);

	/* Invalid mask rejected without clobbering active policy */
	dpu_idle_set_idle_policy(0x1234U);
	EXPECT_EQ_U32(ctx.idle_policy, 0xecU);
	EXPECT_TRUE(g_idle_info_logs > 0);

	/* Power partition mask calculation under OS4 0xec -> P0|P1|P2 == 0x7 */
	g_crtc_desired_power_mask = 0x7U;
	dpu_idle_power_disable(&ctx);
	EXPECT_EQ_INT(g_power_disable_calls, 1);
	EXPECT_EQ_U32(g_last_power_disable_mask, 0x7U);
	dpu_idle_power_enable(&ctx);
	EXPECT_EQ_INT(g_power_enable_calls, 1);
	EXPECT_EQ_U32(g_last_power_enable_mask, 0x7U);

	/* Under 0x0c (ISR_OFF | MIPI_ULPS only) -> no partition power off (mask 0x0) */
	ctx.idle_policy = 0x0cU;
	dpu_idle_power_disable(&ctx);
	EXPECT_EQ_U32(g_last_power_disable_mask, 0x0U);

	/* Helper predicates truth table */
	EXPECT_TRUE(!need_disable_tmg_first(0x04U));
	EXPECT_TRUE(!need_disable_tmg_first(0x0cU));
	EXPECT_TRUE(need_disable_tmg_first(0x10U));
	EXPECT_TRUE(need_disable_tmg_first(0xecU));

	EXPECT_TRUE(!need_unmount_scene_ctrl(0x04U));
	EXPECT_TRUE(!need_unmount_scene_ctrl(0x0cU));
	EXPECT_TRUE(!need_unmount_scene_ctrl(0x10U));
	EXPECT_TRUE(need_unmount_scene_ctrl(0xecU));

	EXPECT_TRUE(!need_cfg_work(0x04U));
	EXPECT_TRUE(!need_cfg_work(0x0cU));
	EXPECT_TRUE(need_cfg_work(0x10U));
	EXPECT_TRUE(need_cfg_work(0xecU));

	/* Stock OS4 BIT(4) = IDLE_DSI_POWER_OFF enter/exit/restore dispatch (not IDLE_DSI_CLK_OFF) */
	reset_mocks();
	g_crtc_desired_power_mask = 0x7U;
	ctx.idle_policy = BIT(4);
	ctx.ulps_status = false;
	ctx.restore_mode = NO_NEED_RESTORE;
	disp.initialized = true;
	dpu_cmd_idle_enter(&ctx);
	EXPECT_EQ_INT(g_dsi_power_put_calls, 1);
	EXPECT_EQ_INT(g_dsi_clk_ctrl_calls, 0);
	EXPECT_EQ_INT(g_dsi_display_lock_calls, 0);
	EXPECT_EQ_INT(g_dsi_display_lock_depth, 0);
	EXPECT_TRUE(!disp.initialized);
	update_restore_mode(&ctx);
	EXPECT_TRUE((ctx.restore_mode & RESTART_DPU_DISPLAY) != 0);
	dpu_cmd_idle_exit(&ctx);
	EXPECT_EQ_INT(g_dsi_power_get_calls, 1);
	EXPECT_EQ_INT(g_dsi_ctrl_reinit_calls, 1);
	EXPECT_EQ_INT(g_dsi_display_lock_calls, 0);
	EXPECT_EQ_INT(g_dsi_display_lock_depth, 0);
	EXPECT_TRUE(disp.initialized);
	EXPECT_EQ_INT(g_dsi_clk_ctrl_calls, 0);
	{
		int ev_pw_on = find_event_index(EV_DPU_POWER_ENABLE, 0);
		int ev_dsi_get = find_event_index(EV_DSI_POWER_GET, 0);
		int ev_reinit = find_event_index(EV_DSI_CTRL_REINIT, 0);
		EXPECT_TRUE(ev_pw_on >= 0 && ev_dsi_get > ev_pw_on && ev_reinit > ev_dsi_get);
	}

	/* Stock OS4 0xec enter/exit path: ULPS + P0/P1/P2 power off, zero DSI_POWER_OFF/CLK_OFF */
	reset_mocks();
	g_crtc_desired_power_mask = 0x7U;
	ctx.idle_policy = 0xecU;
	ctx.ulps_status = false;
	ctx.restore_mode = NO_NEED_RESTORE;
	dpu_cmd_idle_enter(&ctx);
	EXPECT_EQ_INT(g_ulps_enter_calls, 1);
	EXPECT_EQ_INT(g_intr_pipe_disable_calls, 1);
	EXPECT_EQ_INT(g_dsi_power_put_calls, 0);
	EXPECT_EQ_INT(g_dsi_clk_ctrl_calls, 0);
	EXPECT_EQ_U32(g_last_power_disable_mask, 0x7U);
	update_restore_mode(&ctx);
	EXPECT_TRUE((ctx.restore_mode & RESTORE_REGISITER) != 0);
	EXPECT_TRUE((ctx.restore_mode & RESTART_DPU_DISPLAY) != 0);
	dpu_cmd_idle_exit(&ctx);
	EXPECT_EQ_U32(g_last_power_enable_mask, 0x7U);
	EXPECT_EQ_INT(g_dsi_power_get_calls, 0);
	EXPECT_EQ_INT(g_tmg_hw_init_calls, 1);
	EXPECT_EQ_INT(g_intr_pipe_restore_calls, 1);
	EXPECT_EQ_INT(g_encoder_tmg_enable_calls, 1);
	EXPECT_EQ_INT(g_ulps_exit_calls, 1);
	EXPECT_EQ_INT(g_intr_direct_ctrl_calls, 1);
}

/* =========================================================================
 * Suite 4: CMDList 0xc0 + ch*4 RMW preservation of OSD_DEP=4 and ARCACHE
 * ========================================================================= */
static void test_suite_cmdlist_rmw_preservation(void)
{
	const u32 ch0_off = g_cmdlist_inst.cmdlist_offset + CMDLIST_CH_ARCACHE_OFFSET + (0U << 2);
	const u32 ch1_off = g_cmdlist_inst.cmdlist_offset + CMDLIST_CH_ARCACHE_OFFSET + (1U << 2);
	const u32 ch15_off = g_cmdlist_inst.cmdlist_offset + CMDLIST_CH_ARCACHE_OFFSET + (15U << 2);
	/* OSD_DEP=4 ([28:25]) | Y_FIRST=0x123 ([24:12]) | ARREGION=0x2 ([11:8]) | ARQOS=0x1 ([7:4]) | ARCACHE=0x3 ([3:0]) */
	const u32 init_reg = (4U << CMDLIST_CH_OSD_DEP_SHIFT) |
		(0x123U << CMDLIST_CH_Y_FIRST_SHIFT) |
		(0x2U << CMDLIST_CH_ARREGION_SHIFT) |
		(0x1U << CMDLIST_CH_ARQOS_SHIFT) |
		(0x3U << CMDLIST_CH_ARCACHE_SHIFT);
	u32 got;

	g_suites++;
	reset_mocks();

	writel(init_reg, g_dpu_mmio + ch0_off);
	writel(init_reg, g_dpu_mmio + ch1_off);
	writel(init_reg, g_dpu_mmio + ch15_off);

	/* cmdlist_qos_config(1, 0x9) must preserve OSD_DEP=4, Y_FIRST=0x123, ARREGION=2, ARCACHE=3 */
	cmdlist_qos_config(1, 0x9U);
	got = readl(g_dpu_mmio + ch1_off);
	EXPECT_EQ_U32((got >> CMDLIST_CH_OSD_DEP_SHIFT) & 0xfU, 4U);
	EXPECT_EQ_U32((got >> CMDLIST_CH_Y_FIRST_SHIFT) & 0x1fffU, 0x123U);
	EXPECT_EQ_U32((got >> CMDLIST_CH_ARREGION_SHIFT) & 0xfU, 0x2U);
	EXPECT_EQ_U32((got >> CMDLIST_CH_ARQOS_SHIFT) & 0xfU, 0x9U);
	EXPECT_EQ_U32((got >> CMDLIST_CH_ARCACHE_SHIFT) & 0xfU, 0x3U);

	/* cmdlist_first_layer_y_setup(1, 0x456, 0x5) must preserve OSD_DEP=4, ARREGION=2, ARCACHE=3 */
	cmdlist_first_layer_y_setup(1, 0x456U, 0x5U);
	got = readl(g_dpu_mmio + ch1_off);
	EXPECT_EQ_U32((got >> CMDLIST_CH_OSD_DEP_SHIFT) & 0xfU, 4U);
	EXPECT_EQ_U32((got >> CMDLIST_CH_Y_FIRST_SHIFT) & 0x1fffU, 0x456U);
	EXPECT_EQ_U32((got >> CMDLIST_CH_ARREGION_SHIFT) & 0xfU, 0x2U);
	EXPECT_EQ_U32((got >> CMDLIST_CH_ARQOS_SHIFT) & 0xfU, 0x5U);
	EXPECT_EQ_U32((got >> CMDLIST_CH_ARCACHE_SHIFT) & 0xfU, 0x3U);

	/* Adjacent channels untouched */
	EXPECT_EQ_U32(readl(g_dpu_mmio + ch0_off), init_reg);
	EXPECT_EQ_U32(readl(g_dpu_mmio + ch15_off), init_reg);
}

/* =========================================================================
 * Suite 5: TE IRQ lifecycle symmetry (request_irq/free_irq, UNLAZY, pinctrl)
 * ========================================================================= */
static void test_suite_te_irq_lifecycle_symmetry(void)
{
	struct dsi_display disp;
	struct dsi_panel panel;
	struct platform_device dsi_pdev;
	struct pinctrl pc;
	struct pinctrl_state st_gpio = { "gpio" };
	struct pinctrl_state st_work = { "work" };

	g_suites++;
	reset_mocks();

	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));
	memset(&dsi_pdev, 0, sizeof(dsi_pdev));
	memset(&pc, 0, sizeof(pc));

	disp.pdev = &dsi_pdev;
	disp.panel = &panel;
	disp.display_info.ctrl_mode = DSI_CMD_MODE;
	panel.panel_info.esd_info.te_gpio = 141;
	panel.panel_info.pinctrl_info.pinctrl_ptr = &pc;
	panel.panel_info.pinctrl_info.te_gpio_state = &st_gpio;
	panel.panel_info.pinctrl_info.te_work_state = &st_work;

	/* Case A: TE hit -> paired request_irq/free_irq, zero devm_request_irq, UNLAZY balanced */
	g_mock_wait_te_hit = true;
	EXPECT_EQ_INT(dsi_display_te_check_timeout(&disp, 30), 0);
	EXPECT_EQ_INT(g_request_irq_calls, 1);
	EXPECT_EQ_INT(g_devm_request_irq_calls, 0);
	EXPECT_EQ_INT(g_free_irq_calls, 1);
	EXPECT_EQ_INT(g_irq_set_unlazy_calls, 1);
	EXPECT_EQ_INT(g_irq_clear_unlazy_calls, 1);
	EXPECT_EQ_INT(g_enable_irq_calls, 1);
	EXPECT_EQ_INT(g_disable_irq_calls, 2);
	EXPECT_TRUE(g_last_pinctrl_state == &st_work);

	/* Case B: TE timeout -> returns -EINVAL, still cleanly unregistered & pinctrl restored */
	reset_mocks();
	g_mock_wait_te_hit = false;
	EXPECT_EQ_INT(dsi_display_te_check_timeout(&disp, 30), -EINVAL);
	EXPECT_TRUE(g_dsi_err_logs >= 1);
	EXPECT_EQ_INT(g_request_irq_calls, 1);
	EXPECT_EQ_INT(g_devm_request_irq_calls, 0);
	EXPECT_EQ_INT(g_free_irq_calls, 1);
	EXPECT_EQ_INT(g_irq_set_unlazy_calls, 1);
	EXPECT_EQ_INT(g_irq_clear_unlazy_calls, 1);
	EXPECT_TRUE(g_last_pinctrl_state == &st_work);

	/* Case C: request_irq fails (-EBUSY) -> UNLAZY cleared AND te_work_state pinctrl restored */
	reset_mocks();
	g_mock_request_irq_ret = -EBUSY;
	EXPECT_EQ_INT(dsi_display_te_check_timeout(&disp, 30), -EBUSY);
	EXPECT_EQ_INT(g_request_irq_calls, 1);
	EXPECT_EQ_INT(g_devm_request_irq_calls, 0);
	EXPECT_EQ_INT(g_free_irq_calls, 0);
	EXPECT_EQ_INT(g_irq_set_unlazy_calls, 1);
	EXPECT_EQ_INT(g_irq_clear_unlazy_calls, 1);
	EXPECT_TRUE(g_last_pinctrl_state == &st_work);
	EXPECT_EQ_INT(g_pinctrl_select_calls, 2);

	/* Case D: gpio_to_irq returns negative (-ENXIO) -> no irq_set_status_flags/request_irq, pinctrl restored */
	reset_mocks();
	g_mock_gpio_to_irq_ret = -ENXIO;
	EXPECT_EQ_INT(dsi_display_te_check_timeout(&disp, 30), -ENXIO);
	EXPECT_EQ_INT(g_irq_set_unlazy_calls, 0);
	EXPECT_EQ_INT(g_request_irq_calls, 0);
	EXPECT_TRUE(g_last_pinctrl_state == &st_work);

	/* Case E: video mode and NULL display / NULL panel */
	reset_mocks();
	disp.display_info.ctrl_mode = DSI_VIDEO_MODE;
	EXPECT_EQ_INT(dsi_display_te_check_timeout(&disp, 30), 0);
	EXPECT_EQ_INT(g_pinctrl_select_calls, 0);
	EXPECT_EQ_INT(dsi_display_te_check_timeout(NULL, 30), -EINVAL);

	/* Case F: symmetric guards in register/unregister/ctrl for invalid gpio & negative irq */
	reset_mocks();
	disp.display_info.ctrl_mode = DSI_CMD_MODE;
	disp.esd_te_irq_enabled = true;
	panel.panel_info.esd_info.te_gpio = -1;
	dsi_display_te_irq_unregister(&disp);
	dsi_display_te_irq_ctrl(&disp, false);
	EXPECT_EQ_INT(g_free_irq_calls, 0);
	EXPECT_EQ_INT(g_irq_clear_unlazy_calls, 0);
	EXPECT_EQ_INT(g_disable_irq_calls, 0);

	reset_mocks();
	disp.esd_te_irq_enabled = false;
	panel.panel_info.esd_info.te_gpio = 141;
	g_mock_gpio_to_irq_ret = -ENXIO;
	dsi_display_te_irq_unregister(&disp);
	dsi_display_te_irq_ctrl(&disp, true);
	EXPECT_EQ_INT(g_free_irq_calls, 0);
	EXPECT_EQ_INT(g_irq_clear_unlazy_calls, 0);
	EXPECT_EQ_INT(g_enable_irq_calls, 0);

	/* Case G: NULL/ERR pinctrl_ptr or state must never reach pinctrl_select_state() */
	reset_mocks();
	disp.panel = &panel;
	disp.display_info.ctrl_mode = DSI_CMD_MODE;
	panel.panel_info.esd_info.te_gpio = 141;
	g_mock_gpio_to_irq_ret = 300;
	g_mock_wait_te_hit = true;
	panel.panel_info.pinctrl_info.pinctrl_ptr = ERR_PTR(-ENODEV);
	panel.panel_info.pinctrl_info.te_gpio_state = NULL;
	panel.panel_info.pinctrl_info.te_work_state = ERR_PTR(-EINVAL);
	EXPECT_EQ_INT(dsi_display_te_check_timeout(&disp, 30), 0);
	EXPECT_EQ_INT(g_pinctrl_select_calls, 0);
	EXPECT_EQ_INT(g_request_irq_calls, 1);
	EXPECT_EQ_INT(g_free_irq_calls, 1);
	EXPECT_TRUE(g_dsi_warn_logs >= 2);
}

/* =========================================================================
 * Suite 6: Cold-start dsi_encoder_enable panel_infos & O2S_PANEL_PA build_id
 * ========================================================================= */
static void test_suite_cold_start_panel_infos_and_build_id(void)
{
	struct drm_crtc crtc;
	struct drm_crtc_state crtc_state;
	struct drm_connector_state conn_state;
	struct dsi_connector dsi_conn;
	struct dsi_encoder dsi_enc;
	struct dsi_display disp;
	struct dsi_panel panel;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(0);

	memset(&crtc, 0, sizeof(crtc));
	memset(&crtc_state, 0, sizeof(crtc_state));
	memset(&conn_state, 0, sizeof(conn_state));
	memset(&dsi_conn, 0, sizeof(dsi_conn));
	memset(&dsi_enc, 0, sizeof(dsi_enc));
	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));

	crtc.state = &crtc_state;
	conn_state.crtc = &crtc;
	dsi_conn.base.state = &conn_state;
	dsi_conn.display = &disp;
	dsi_conn.encoder = &dsi_enc.base;
	dsi_enc.base.crtc = &crtc;
	dsi_enc.connector = &dsi_conn.base;
	dsi_enc.display = &disp;
	disp.panel = &panel;
	panel.mi_panel.type = "primary";

	/* Case A: Cold start (cont_display == false) with active_changed && active ->
	 * dsi_display_enable() followed by mi_dsi_display_read_panel_infos() */
	crtc_state.active = true;
	crtc_state.active_changed = true;
	g_mock_dsi_display_enable_ret = 0;
	dsi_encoder_enable(&dsi_enc.base);
	EXPECT_EQ_INT(g_dsi_display_enable_calls, 1);
	EXPECT_EQ_INT(g_read_panel_infos_calls, 1);
	{
		int ev_en = find_event_index(EV_DSI_DISPLAY_ENABLE, 0);
		int ev_rd = find_event_index(EV_MI_READ_PANEL_INFOS, 0);
		EXPECT_TRUE(ev_en >= 0 && ev_rd > ev_en);
	}

	/* Case B: Cold start dsi_display_enable() failure -> must NOT call read_panel_infos */
	reset_mocks();
	g_mock_dsi_display_enable_ret = -ETIMEDOUT;
	dsi_encoder_enable(&dsi_enc.base);
	EXPECT_EQ_INT(g_dsi_display_enable_calls, 1);
	EXPECT_EQ_INT(g_read_panel_infos_calls, 0);

	/* Case C: O2S_PANEL_PA (dijun) first cold enable before build_id read:
	 * panel_build_id_read_needed==true && build_id==0 must NOT misclassify as < PANEL_P20 */
	reset_mocks();
	g_mock_mi_panel_id = O2S_PANEL_PA;
	panel.mi_panel.mi_cfg.ddic_round_corner_enabled = true;
	panel.mi_panel.mi_cfg.panel_build_id_read_needed = true;
	panel.mi_panel.id_config.build_id = 0;
	EXPECT_EQ_INT(mi_dsi_panel_enable(&panel), 0);
	EXPECT_EQ_INT(g_round_corner_calls, 1);
	EXPECT_EQ_INT(g_dc_mode_calls, 0);
	EXPECT_EQ_INT(g_csc_temper_comp_calls, 0);
	EXPECT_EQ_INT(g_mi_disp_event_notify_calls, 1);
	EXPECT_EQ_INT(panel.mi_panel.mi_cfg.panel_state, PANEL_STATE_ON);

	/* Case D: O2S_PANEL_PA with build_id=0xAA (dijun PAA >= PANEL_P20) and DBI feature active */
	reset_mocks();
	g_mock_mi_panel_id = O2S_PANEL_PA;
	panel.mi_panel.mi_cfg.panel_build_id_read_needed = false;
	panel.mi_panel.id_config.build_id = 0xAAU;
	panel.mi_panel.mi_cfg.feature_val[DISP_FEATURE_DBI] = 3;
	EXPECT_EQ_INT(mi_dsi_panel_enable(&panel), 0);
	EXPECT_EQ_INT(g_csc_temper_comp_calls, 1);
	EXPECT_EQ_INT(g_csc_temper_comp_last_val, 3);

	/* Case E: Legacy O2S_PANEL_PA with genuinely read build_id=0x10 (< PANEL_P20) */
	reset_mocks();
	g_mock_mi_panel_id = O2S_PANEL_PA;
	panel.mi_panel.mi_cfg.panel_build_id_read_needed = false;
	panel.mi_panel.id_config.build_id = 0x10U;
	panel.mi_panel.mi_cfg.feature_val[DISP_FEATURE_DBI] = 0;
	EXPECT_EQ_INT(mi_dsi_panel_enable(&panel), 0);
	EXPECT_EQ_INT(g_csc_temper_comp_calls, 1);
	EXPECT_EQ_INT(g_csc_temper_comp_last_val, 0);

	/* Case F: Early-load continuous display path still notifies UNBLANK, reads panel infos, and enables ESD */
	reset_mocks();
	reset_cont_display_state(1);
	dsi_encoder_enable(&dsi_enc.base);
	EXPECT_EQ_INT(g_dsi_display_enable_calls, 0);
	EXPECT_EQ_INT(g_panel_notifier_calls, 1);
	EXPECT_EQ_INT(g_read_panel_infos_calls, 1);
	EXPECT_EQ_INT(g_esd_ctrl_calls, 1);
}

int main(void)
{
	test_suite_delayed_load_cont_display_degrade();
	test_suite_early_load_and_boundary_cases();
	test_suite_os4_idle_policy_alignment();
	test_suite_cmdlist_rmw_preservation();
	test_suite_te_irq_lifecycle_symmetry();
	test_suite_cold_start_panel_infos_and_build_id();

	if (g_failures != 0) {
		fprintf(stderr, "TESTS_FAILED suites=%d assertions=%d failures=%d\n",
			g_suites, g_assertions, g_failures);
		return 1;
	}
	printf("ALL_TESTS_PASS suites=%d assertions=%d\n", g_suites, g_assertions);
	return 0;
}
