// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host-side real-source regression test for cold power-on CRST root cause,
 * IDLE_DSI_POWER_OFF exit symmetry, DOZE_SUSPEND -> OFF PHY wait-ready,
 * dsi_power.c error/concurrency hardening, and normal OS screen-off -> on:
 *
 *   1. dsi_panel_create() & dsi_panel_mode_update() cold-boot mode pointer
 *      init (stock 0xd2990..0xd2a20 & 0xc93a8), display_frame_timeout_get(),
 *      dsi_display_finish(), and cold-boot NULL guards across display/mi_disp.
 *   2. dsi_power_up() stock clock->rate->power_up ordering with zero
 *      dsi_hw_power_down() while UEFI DPU is live, plus
 *      dsi_backup_ipi_clk_set_rate() rate==0 & 6-bit HW divider max guards.
 *   3. dsi_hw_sctrl_phy_reset(), dsi_hw_ctrl_deinit(), dsi_ctrl_hw_deinit(),
 *      and dsi_display_ctrl_deinit() exact stock MMIO teardown sequence.
 *   4. Degraded UEFI handoff (t > 35s) full cold power-on lifecycle verifying
 *      TMG-disable-before-DSI-SCTRL-deinit HW constraint and error-path cleanup.
 *   5. Normal OS screen-off -> screen-on (dsi_power_put -> dsi_power_get)
 *      2 full cycles with dijun DSI_PIXEL_CLOCK_DPU_PLL (26.154 MHz).
 *   6. Early load (t < 30s) seamless continuous display lifecycle with real
 *      dsi_power_mgr_init() followed by clean transition to screen-off/on.
 *   7. IDLE_DSI_POWER_OFF (BIT(4)) enter -> exit ctrl/PHY reinit symmetry and
 *      dsi_display_ctrl_enable() (DOZE_SUSPEND -> OFF) PHY wait-ready check.
 *   8. dsi_power.c hardening: clk_dsi_sys enable failure rollback, backup IPI
 *      failure zero-underflow clk_dpu_pll tracking, cold-boot dsi_power_mgr_init()
 *      error unwind, and mutex-protected dsi_power_put() count==0 guard.
 *
 * All tested driver functions are extracted verbatim from real sources into
 * "dsi_cold_poweron_crst_extracted.inc" by run_dsi_cold_poweron_crst_tests.py.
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
typedef unsigned long long u64;
typedef int64_t s64;
typedef uint64_t ktime_t;

#define BIT(nr) (1U << (nr))
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define unlikely(x) __builtin_expect(!!(x), 0)
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))
#define READ_ONCE(x) (*(const volatile typeof(x) *)&(x))
#define WRITE_ONCE(x, val) do { *(volatile typeof(x) *)&(x) = (val); } while (0)

#ifndef ENOTSUPP
#define ENOTSUPP 524
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif

#define GFP_KERNEL 0
#define MAX_ERRNO 4095
#define IS_ERR_VALUE(x) ((unsigned long)(void *)(x) >= (unsigned long)-MAX_ERRNO)
static inline void *ERR_PTR(long error) { return (void *)(intptr_t)error; }
static inline bool IS_ERR(const void *ptr) { return IS_ERR_VALUE((unsigned long)(uintptr_t)ptr); }

#define DIRECT_WRITE 0
#define USE_CMDLIST 0
#define USE_CPU 1
#define ENTER_ULPS 1
#define EXIT_ULPS 0
#define DSI_MIPI_DYN_FREQ_POWERON 1
#define DSI_PORT_MAX 2
#define DSI_CMD_SET_DAMAGE_AREA 0
#define DSI_CMD_SET_STATE_HS 1
#define MIPI_DCS_SET_COLUMN_ADDRESS 0x2a
#define MIPI_DCS_SET_PAGE_ADDRESS 0x2b
#define MIPI_DSI_MSG_USE_LPM BIT(0)
#define DPU_LP_HW_ULPS BIT(4)
#define DRM_MODE_CONNECTOR_DSI 16
#define DPU_INTR_ONLINE0 0
#define DPU_PARTITION_0 0
#define DPU_POWER_MODE_ON 0
#define DPU_POWER_MODE_DOZE 1
#define DPU_POWER_MODE_DOZE_SUSPEND 2
#define DPU_POWER_MODE_OFF 3
#define DDIC_MODE_IDLE 1
#define DDIC_MODE_AUTO 2
#define DRM_PANEL_EVENT_FPS_CHANGE 1
#define XRING_PANEL_EVENT_TAG_PRIMARY 0
#define XRING_PANEL_EVENT_TAG_SECONDARY 1
#define MI_DISP_EVENT_FPS 1
#define MI_SYSFS_DYNAMIC_FPS 1

/* Spinlock, mutex, atomic stubs */
typedef struct { int locked; } spinlock_t;
#define DEFINE_SPINLOCK(x) spinlock_t x = { 0 }
#define spin_lock_irqsave(lock, flags) do { (void)(lock); (flags) = 0; } while (0)
#define spin_unlock_irqrestore(lock, flags) do { (void)(lock); (void)(flags); } while (0)

struct mutex { int depth; };
static void mutex_init(struct mutex *m) { m->depth = 0; }
static void mutex_lock(struct mutex *m) { m->depth++; }
static void mutex_unlock(struct mutex *m) { m->depth--; }

static struct mutex *g_warn_tracked_mutex;
static int g_warn_seen_mutex_depth = -1;
static int g_warn_trigger_count;
static inline bool test_warn_on(bool cond)
{
	if (cond) {
		g_warn_trigger_count++;
		if (g_warn_tracked_mutex)
			g_warn_seen_mutex_depth = g_warn_tracked_mutex->depth;
	}
	return cond;
}
#define WARN_ON(cond) test_warn_on(!!(cond))

typedef struct { int counter; } atomic_t;
static inline void atomic_set(atomic_t *v, int i) { v->counter = i; }

static void *kzalloc(size_t sz, int flags) { (void)flags; return calloc(1, sz); }
static void kfree(const void *p) { free((void *)p); }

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

#define EXPECT_EQ_UL(a, b) do { \
	unsigned long _a = (unsigned long)(a); \
	unsigned long _b = (unsigned long)(b); \
	g_assertions++; \
	if (_a != _b) { \
		fprintf(stderr, "FAIL %s:%d: %s == %lu (expected %lu)\n", \
			__FILE__, __LINE__, #a, _a, _b); \
		g_failures++; \
	} \
} while (0)

/* Log macros (evaluate arguments so NULL dereferences in debug logs are caught!) */
static int g_dpu_warn_logs;
static int g_dpu_err_logs;
static int g_dsi_warn_logs;
static int g_dsi_err_logs;
static int g_dsi_debug_logs;
static int g_idle_err_logs;
static int g_disp_err_logs;
static char g_last_debug_buf[256];

#define DPU_INFO(...) do { } while (0)
#define DPU_DEBUG(...) do { } while (0)
#define DPU_WARN(...) do { g_dpu_warn_logs++; } while (0)
#define DPU_ERROR(...) do { g_dpu_err_logs++; } while (0)
#define DSI_INFO(...) do { } while (0)
#define DSI_WARN(...) do { g_dsi_warn_logs++; } while (0)
#define DSI_ERROR(...) do { g_dsi_err_logs++; } while (0)
#define DSI_DEBUG(fmt, ...) do { \
	g_dsi_debug_logs++; \
	snprintf(g_last_debug_buf, sizeof(g_last_debug_buf), fmt, ##__VA_ARGS__); \
} while (0)
#define IDLE_DEBUG(...) do { } while (0)
#define IDLE_ERROR(...) do { g_idle_err_logs++; } while (0)
#define DISP_ERROR(...) do { g_disp_err_logs++; } while (0)
#define DISP_TIME_INFO(...) do { } while (0)
#define INIT_START_TIMING(t) do { (t) = 0; } while (0)
#define END_TIMING_AND_PRINT_IF_EXCEEDS(name, thr, t) do { (void)(name); (void)(thr); (void)(t); } while (0)

/* Minimal kernel / DRM / DPU / DSI types */
struct device_node { int id; };
struct device {
	struct device_node *of_node;
	void (*release)(struct device *dev);
};
struct platform_device { struct device dev; };
struct drm_device { int id; };
struct drm_crtc { struct drm_device *dev; int index; };
struct drm_encoder { struct drm_crtc *crtc; };
struct drm_connector { int id; };
struct drm_panel { struct device *dev; };

struct clk {
	const char *name;
	int enable_cnt;
	unsigned long rate;
	int fail_enable;
	int fail_set_rate;
};

struct dsi_display;
struct dsi_encoder {
	struct drm_encoder base;
	struct dsi_display *display;
};
struct dsi_connector {
	struct drm_connector base;
	struct drm_encoder *encoder;
	struct dsi_display *display;
	bool cmd_mode;
	int current_power_mode;
};
static inline struct dsi_connector *to_dsi_connector(struct drm_connector *conn)
{
	return container_of(conn, struct dsi_connector, base);
}
static inline struct dsi_encoder *to_dsi_encoder(struct drm_encoder *enc)
{
	return container_of(enc, struct dsi_encoder, base);
}

struct dsi_panel_timing {
	u32 framerate;
	u32 hdisplay;
	u32 vdisplay;
	u32 vbp;
	u32 vfp;
	u32 vpw;
	u32 base_rate;
};

struct mipi_dsi_msg {
	u8 channel;
	u8 type;
	u16 flags;
	size_t tx_len;
	const void *tx_buf;
	size_t rx_len;
	void *rx_buf;
};

struct dsi_cmd_desc {
	struct mipi_dsi_msg msg;
};

struct dsi_cmd_set {
	u32 cmd_state;
	u32 type;
	u32 num_infos;
	u32 num_cmds;
	u32 port_index;
	struct dsi_cmd_desc *cmds;
	u32 payload_size;
};

struct mi_dsi_panel_timing {
	u32 ddic_mode;
	u32 ddic_min_refresh_rate;
};

struct dsi_panel_mode {
	struct dsi_panel_timing timing;
	struct dsi_panel_timing *cur_timing;
	struct mi_dsi_panel_timing mi_timing;
	struct dsi_cmd_set cmd_sets[2];
	u32 frame_timeout_ms;
};

struct dsi_panel_reset_ctrl {
	int gpio;
	bool reset_after_lp11;
};

struct dsc_parms {
	bool dsc_en;
	u32 bits_per_pixel;
};

struct dsi_host_info {
	struct dsc_parms dsc_cfg;
	u32 bpp;
};

struct dsi_backlight_config {
	u32 brightness_init_level;
	u32 current_brightness;
};

struct dsi_panel_esd_info {
	bool err_irq_enabled;
};

struct dsi_panel_info {
	bool is_asic;
	bool is_primary;
	u32 num_modes;
	struct dsi_panel_mode *modes;
	struct dsi_panel_mode *current_mode;
	struct dsi_panel_mode *old_mode;
	struct dsi_panel_mode *max_fps_mode;
	struct dsi_panel_reset_ctrl reset_ctrl;
	struct dsi_host_info host_info;
	struct dsi_backlight_config bl_config;
	struct dsi_panel_esd_info esd_info;
	int te_scanline;
};

struct mipi_dsi_device {
	struct device dev;
};

struct mi_dsi_panel_cfg {
	bool fps_change_notify_enabled;
};

struct mi_dsi_panel {
	const char *type;
	struct mi_dsi_panel_cfg mi_cfg;
};

struct dsi_panel {
	struct mipi_dsi_device mipi_device;
	struct drm_panel drm_panel;
	struct mutex panel_lock;
	struct dsi_panel_info panel_info;
	struct mi_dsi_panel mi_panel;
	atomic_t panel_recovery_pending;
	bool panel_dead;
	bool cmd_mgr_enabled;
	bool initialized;
};

enum dsi_pixel_clock_mode {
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

enum dsi_port_type {
	DSI_PORT_0 = 0,
	DSI_PORT_1 = 1,
};

struct obuf_depth_info {
	u32 width;
	u32 vtotal;
	u32 fps;
	u32 bpp;
	u32 obufen;
};

struct dpu_power_ctrl {
	u32 lowpower_ctrl;
};

struct partial_parms {
	u32 xs;
	u32 ys;
	u32 width;
	u32 height;
};

struct dsi_display_info {
	u32 dsi_id;
	bool is_dual_port;
	enum dsi_pixel_clock_mode ipi_pll_sel;
	unsigned long pixel_clk_rate;
	u32 hw_ulps_max_refresh_rate;
	u32 hdisplay;
};

struct dpu_hw_blk {
	int blk_id;
	u32 regs[0x100];
};

struct dsi_ctrl_hw_blk {
	struct dpu_hw_blk *ctrl_blk;
	struct dpu_hw_blk *sctrl_blk;
	struct dpu_hw_blk *phy_blk;
};

struct dsi_ctrl_cfg {
	u32 dummy;
};

struct dsi_ctrl_hw_ops {
	void (*deinit)(struct dsi_ctrl_hw_blk *hw, struct dsi_ctrl_cfg *cfg);
};

struct dsi_ctrl_hw {
	struct dsi_ctrl_hw_blk ctrl_blks;
	struct dsi_ctrl_hw_ops ops;
};

struct dsi_ctrl {
	int id;
	struct dsi_ctrl_hw ctrl_hw;
};

struct dsi_tmg_hw {
	struct dpu_hw_blk hw_blk;
};

struct dsi_tmg {
	int id;
	struct dsi_tmg_hw tmg_hw;
};

struct dsi_tmg_cfg {
	struct partial_parms partial;
};

struct dsi_display_port {
	struct dsi_ctrl *ctrl;
	struct dsi_tmg *tmg;
	bool enabled;
};

struct dsi_mipi_dyn_freq {
	atomic_t dyn_freq_state;
};

struct mipi_dsi_host {
	int id;
};

struct dsi_display {
	struct platform_device *pdev;
	struct drm_connector *connector;
	struct dsi_panel *panel;
	struct mipi_dsi_host host;
	struct dsi_display_info display_info;
	struct dsi_tmg_cfg tmg_cfg;
	struct dsi_display_port port[DSI_PORT_MAX];
	struct dsi_mipi_dyn_freq mipi_dyn_freq;
	bool initialized;
	int display_type;
};

#define display_for_each_active_port(i, display) \
	for ((i) = 0; (i) < DSI_PORT_MAX; (i)++) \
		if ((display)->port[(i)].enabled)

struct dsi_power_mgr {
	u32 count;
	struct mutex lock;
	struct clk *clk_dsi_sys;
	struct clk *clk_dpu_pll;
	struct dsi_display *display;
	bool clk_dpu_pll_enabled;
};

struct dpu_kms { int dummy; };
struct dpu_intr_context { int dummy; };
struct dpu_idle_ctx {
	struct dpu_kms *dpu_kms;
	struct dpu_intr_context *intr_ctx;
	struct drm_connector *conn;
	struct drm_crtc *crtc;
	struct mutex idle_lock;
	u32 idle_policy;
	bool ulps_status;
};

struct xring_panel_event_data {
	u32 early_trigger;
	u32 new_fps;
};
struct xring_panel_event_notification {
	u32 type;
	struct device_node *panel_node;
	struct xring_panel_event_data data;
};

/* =========================================================================
 * Event trace & hardware register / clock mocks
 * ========================================================================= */
enum event_kind {
	EV_CLK_ENABLE = 1,
	EV_CLK_DISABLE,
	EV_CLK_SET_RATE,
	EV_DSI_HW_POWER_UP,
	EV_DSI_HW_POWER_DOWN,
	EV_IPI_GT_OFF,
	EV_IPI_GT_ON,
	EV_MAIN_IPI_MUX,
	EV_BACKUP_IPI_DIV,
	EV_BACKUP_IPI_MUX,
	EV_ULPS_ENTER,
	EV_ULPS_EXIT,
	EV_MMIO_REG_WRITE,
	EV_MMIO_BITMASK_WRITE,
	EV_CTRL_PWR_UP_WRITE,
	EV_USLEEP,
	EV_CTRL_HW_INIT,
	EV_CTRL_HW_WAIT_READY,
	EV_CTRL_ENABLE,
	EV_PANEL_RESET,
	EV_PANEL_ENABLE,
	EV_TMG_DISABLE,
	EV_TMG_ENABLE,
	EV_TMG_HW_INIT,
	EV_IDLE_POWER_DISABLE,
	EV_IDLE_POWER_ENABLE,
	EV_DPU_POWER_GET,
	EV_DPU_POWER_PUT,
	EV_HOST_CMD_TRANSFER,
};

struct event_rec {
	int kind;
	u32 arg0;
	u32 arg1;
	int extra;
};

static struct event_rec g_events[256];
static int g_event_cnt;

static void push_event(int kind, u32 a0, u32 a1, int extra)
{
	if (g_event_cnt < (int)ARRAY_SIZE(g_events)) {
		g_events[g_event_cnt].kind = kind;
		g_events[g_event_cnt].arg0 = a0;
		g_events[g_event_cnt].arg1 = a1;
		g_events[g_event_cnt].extra = extra;
		g_event_cnt++;
	}
}

static int find_event_from(int kind, int start)
{
	int i;
	for (i = start; i < g_event_cnt; i++) {
		if (g_events[i].kind == kind)
			return i;
	}
	return -1;
}

static int find_mmio_event_from(int kind, u32 offset, u32 val, int start)
{
	int i;
	for (i = start; i < g_event_cnt; i++) {
		if (g_events[i].kind == kind &&
		    g_events[i].arg0 == offset &&
		    g_events[i].arg1 == val)
			return i;
	}
	return -1;
}

static int g_dsi_hw_power_up_calls;
static int g_dsi_hw_power_down_calls;
static int g_ulps_enter_calls;
static int g_ulps_exit_calls;
static int g_ctrl_pwr_up_writes;
static int g_ctrl_hw_init_calls;
static int g_ctrl_hw_wait_ready_calls;
static int g_ctrl_enable_calls;
static int g_panel_reset_calls;
static int g_panel_enable_calls;
static int g_tmg_disable_calls;
static int g_tmg_enable_calls;
static int g_tmg_hw_init_calls;
static int g_esd_ctrl_enable_calls;
static int g_dpu_power_get_calls;
static int g_dpu_power_put_calls;
static int g_host_cmd_transfer_calls;
static int g_dsi_display_lock_depth;
static int g_dsi_display_lock_calls;
static int g_idle_lock_depth;
static int g_dsi_display_lock_while_idle_lock_held;
static int g_ctrl_deinit_seen_power_lock_depth;
static int g_ctrl_reinit_seen_power_lock_depth;
static bool g_powered_on_seen_during_power_up;
static struct dsi_power_mgr *g_tracked_power_mgr;
static int g_mock_panel_enable_ret;
static int g_mock_ctrl_hw_init_ret;
static int g_mock_ctrl_wait_ready_ret;
static int g_mock_tmg_cfg_update_ret;
static int g_mock_tmg_hw_init_ret;
static int g_mock_ctrl_cfg_get_ret;
static int g_mock_host_cmd_transfer_ret;
static u32 g_last_backup_div;
static enum dsi_ipi_clk_mode g_last_backup_mux_mode;
static enum dsi_ipi_clk_mode g_last_main_mux_mode;
static u32 g_panel_enable_observed_timeout;
static struct dsi_display *g_panel_enable_disp;
static bool g_clk_dsi_sys_on_during_sctrl_write;
static struct clk *g_tracked_clk_dsi_sys;
static struct clk *g_mock_devm_clk_sys;
static struct clk *g_mock_devm_clk_pll;
static struct dsi_panel_mode *g_mock_parse_modes;
static u32 g_mock_parse_num_modes;
static u32 g_mock_parse_init_bl;
static struct dpu_power_ctrl g_mock_power_ctrl;
static int g_force_refresh_calls;
static int g_cmd_set_send_calls;
static int g_mi_event_notify_calls;

static void reset_mocks(void)
{
	memset(g_events, 0, sizeof(g_events));
	g_event_cnt = 0;
	g_dpu_warn_logs = 0;
	g_dpu_err_logs = 0;
	g_dsi_warn_logs = 0;
	g_dsi_err_logs = 0;
	g_dsi_debug_logs = 0;
	g_idle_err_logs = 0;
	g_disp_err_logs = 0;
	g_last_debug_buf[0] = '\0';

	g_warn_tracked_mutex = NULL;
	g_warn_seen_mutex_depth = -1;
	g_warn_trigger_count = 0;

	g_dsi_hw_power_up_calls = 0;
	g_dsi_hw_power_down_calls = 0;
	g_ulps_enter_calls = 0;
	g_ulps_exit_calls = 0;
	g_ctrl_pwr_up_writes = 0;
	g_ctrl_hw_init_calls = 0;
	g_ctrl_hw_wait_ready_calls = 0;
	g_ctrl_enable_calls = 0;
	g_panel_reset_calls = 0;
	g_panel_enable_calls = 0;
	g_tmg_disable_calls = 0;
	g_tmg_enable_calls = 0;
	g_tmg_hw_init_calls = 0;
	g_esd_ctrl_enable_calls = 0;
	g_dpu_power_get_calls = 0;
	g_dpu_power_put_calls = 0;
	g_host_cmd_transfer_calls = 0;
	g_dsi_display_lock_depth = 0;
	g_dsi_display_lock_calls = 0;
	g_idle_lock_depth = 0;
	g_dsi_display_lock_while_idle_lock_held = 0;
	g_ctrl_deinit_seen_power_lock_depth = -1;
	g_ctrl_reinit_seen_power_lock_depth = -1;
	g_powered_on_seen_during_power_up = false;
	g_tracked_power_mgr = NULL;
	g_mock_panel_enable_ret = 0;
	g_mock_ctrl_hw_init_ret = 0;
	g_mock_ctrl_wait_ready_ret = 0;
	g_mock_tmg_cfg_update_ret = 0;
	g_mock_tmg_hw_init_ret = 0;
	g_mock_ctrl_cfg_get_ret = 0;
	g_mock_host_cmd_transfer_ret = 0;
	g_last_backup_div = 0xdeadbeefU;
	g_last_backup_mux_mode = DSI_IPI_MAIN_PORT0;
	g_last_main_mux_mode = DSI_IPI_MAIN_PORT0;
	g_panel_enable_observed_timeout = 0;
	g_panel_enable_disp = NULL;
	g_clk_dsi_sys_on_during_sctrl_write = true;
	g_tracked_clk_dsi_sys = NULL;
	g_mock_devm_clk_sys = NULL;
	g_mock_devm_clk_pll = NULL;
	g_mock_parse_modes = NULL;
	g_mock_parse_num_modes = 0;
	g_mock_parse_init_bl = 2048;
	g_mock_power_ctrl.lowpower_ctrl = DPU_LP_HW_ULPS;
	g_force_refresh_calls = 0;
	g_cmd_set_send_calls = 0;
	g_mi_event_notify_calls = 0;
}

/* Register access macros used verbatim by dsi_hw_sctrl_ops.c */
__attribute__((unused)) static void DPU_REG_WRITE(struct dpu_hw_blk *hw, u32 offset, u32 val, int mode)
{
	(void)mode;
	if (g_tracked_clk_dsi_sys && g_tracked_clk_dsi_sys->enable_cnt <= 0)
		g_clk_dsi_sys_on_during_sctrl_write = false;
	if (g_tracked_power_mgr && g_ctrl_deinit_seen_power_lock_depth < 0)
		g_ctrl_deinit_seen_power_lock_depth = g_tracked_power_mgr->lock.depth;
	if (hw && (offset >> 2) < ARRAY_SIZE(hw->regs))
		hw->regs[offset >> 2] = val;
	push_event(EV_MMIO_REG_WRITE, offset, val, hw ? hw->blk_id : -1);
}

__attribute__((unused)) static void DPU_BITMASK_WRITE(struct dpu_hw_blk *hw, u32 offset, u32 val,
		u32 shift, u32 mask, int mode)
{
	(void)mode;
	if (g_tracked_clk_dsi_sys && g_tracked_clk_dsi_sys->enable_cnt <= 0)
		g_clk_dsi_sys_on_during_sctrl_write = false;
	if (hw && (offset >> 2) < ARRAY_SIZE(hw->regs)) {
		u32 cur = hw->regs[offset >> 2];
		cur = (cur & ~mask) | ((val << shift) & mask);
		hw->regs[offset >> 2] = cur;
	}
	push_event(EV_MMIO_BITMASK_WRITE, offset, val, hw ? hw->blk_id : -1);
}

__attribute__((unused)) static void DPU_USLEEP(u32 us)
{
	push_event(EV_USLEEP, us, 0, 0);
}

/* Mocked ONLY for unpatched 8fe42e6 dsi_hw_ctrl_deinit() compilation */
__attribute__((unused)) static void dsi_ctrl_power_up(struct dpu_hw_blk *hw, u8 pwr_up)
{
	g_ctrl_pwr_up_writes++;
	push_event(EV_CTRL_PWR_UP_WRITE, pwr_up, 0, hw ? hw->blk_id : -1);
}

/* Clock & power HW mocks */
static struct clk *devm_clk_get(struct device *dev, const char *id)
{
	(void)dev;
	if (id && strcmp(id, "clk_dsi_sys") == 0)
		return g_mock_devm_clk_sys ? g_mock_devm_clk_sys : ERR_PTR(-ENOENT);
	if (id && strcmp(id, "clk_dpu_pll") == 0)
		return g_mock_devm_clk_pll ? g_mock_devm_clk_pll : ERR_PTR(-ENOENT);
	return ERR_PTR(-ENOENT);
}

static void devm_clk_put(struct device *dev, struct clk *clk)
{
	(void)dev; (void)clk;
}

static int clk_prepare_enable(struct clk *clk)
{
	if (!clk)
		return -EINVAL;
	if (g_tracked_power_mgr && clk->name &&
	    strcmp(clk->name, "clk_dsi_sys") == 0 &&
	    READ_ONCE(g_tracked_power_mgr->count) > 0)
		g_powered_on_seen_during_power_up = true;
	if (clk->fail_enable)
		return clk->fail_enable;
	clk->enable_cnt++;
	push_event(EV_CLK_ENABLE, (u32)clk->enable_cnt, 0,
		   (clk->name && strcmp(clk->name, "clk_dpu_pll") == 0) ? 1 : 0);
	return 0;
}

static void clk_disable_unprepare(struct clk *clk)
{
	if (!clk)
		return;
	clk->enable_cnt--;
	push_event(EV_CLK_DISABLE, (u32)clk->enable_cnt, 0,
		   (clk->name && strcmp(clk->name, "clk_dpu_pll") == 0) ? 1 : 0);
}

static int clk_set_rate(struct clk *clk, unsigned long rate)
{
	if (!clk)
		return -EINVAL;
	if (clk->fail_set_rate)
		return clk->fail_set_rate;
	clk->rate = rate;
	push_event(EV_CLK_SET_RATE, (u32)rate, 0,
		   (clk->name && strcmp(clk->name, "clk_dpu_pll") == 0) ? 1 : 0);
	return 0;
}

static unsigned long clk_get_rate(struct clk *clk)
{
	return clk ? clk->rate : 0;
}

static void dsi_hw_power_up(void)
{
	if (g_tracked_power_mgr && READ_ONCE(g_tracked_power_mgr->count) > 0)
		g_powered_on_seen_during_power_up = true;
	g_dsi_hw_power_up_calls++;
	push_event(EV_DSI_HW_POWER_UP, (u32)g_dsi_hw_power_up_calls, 0, 0);
}

static void dsi_hw_power_down(void)
{
	g_dsi_hw_power_down_calls++;
	push_event(EV_DSI_HW_POWER_DOWN, (u32)g_dsi_hw_power_down_calls, 0, 0);
}

static void dsi_clk_dpu_dsi_ipi_gt_off(u32 port)
{
	push_event(EV_IPI_GT_OFF, port, 0, 0);
}

static void dsi_clk_dpu_dsi_ipi_gt_on(u32 port)
{
	push_event(EV_IPI_GT_ON, port, 0, 0);
}

static void dsi_hw_set_main_ipi_mux(enum dsi_ipi_clk_mode mode)
{
	g_last_main_mux_mode = mode;
	push_event(EV_MAIN_IPI_MUX, (u32)mode, 0, 0);
}

static void dsi_hw_set_backup_ipi_gt_div(u32 div, enum dsi_ipi_clk_mode mode)
{
	g_last_backup_div = div;
	push_event(EV_BACKUP_IPI_DIV, div, (u32)mode, 0);
}

static void dsi_set_ipi_mux_backup(enum dsi_ipi_clk_mode mode)
{
	g_last_backup_mux_mode = mode;
	push_event(EV_BACKUP_IPI_MUX, (u32)mode, 0, 0);
}

static bool dsi_connector_is_cmd_mode(struct drm_connector *conn)
{
	return conn ? to_dsi_connector(conn)->cmd_mode : false;
}

static int dsi_display_ulps_ctrl(struct dsi_display *display, u8 ulps_enable,
		u8 transfer_type, s64 node_id)
{
	(void)display; (void)transfer_type; (void)node_id;
	if (ulps_enable == ENTER_ULPS) {
		g_ulps_enter_calls++;
		push_event(EV_ULPS_ENTER, 0, 0, 0);
	} else {
		g_ulps_exit_calls++;
		push_event(EV_ULPS_EXIT, 0, 0, 0);
	}
	return 0;
}

static const char *dsi_display_type_name_get(int display_type)
{
	return display_type == 0 ? "primary" : "secondary";
}

static bool dsi_display_initialized_get(struct dsi_display *display)
{
	return READ_ONCE(display->initialized);
}

static void dsi_display_initialized_set(struct dsi_display *display, bool en)
{
	WRITE_ONCE(display->initialized, en);
}

static bool dsi_panel_initialized(struct dsi_panel *panel)
{
	return panel ? panel->initialized : false;
}

static void dpu_power_get_helper(u32 mask)
{
	g_dpu_power_get_calls++;
	push_event(EV_DPU_POWER_GET, mask, 0, 0);
}

static void dpu_power_put_helper(u32 mask)
{
	g_dpu_power_put_calls++;
	push_event(EV_DPU_POWER_PUT, mask, 0, 0);
}

static int dsi_host_cmd_transfer(struct mipi_dsi_host *host,
		struct dsi_cmd_desc *cmd_desc, u8 transfer_type, u32 transfer_flag)
{
	(void)host; (void)cmd_desc; (void)transfer_type; (void)transfer_flag;
	g_host_cmd_transfer_calls++;
	push_event(EV_HOST_CMD_TRANSFER, transfer_type, transfer_flag, 0);
	return g_mock_host_cmd_transfer_ret;
}

__attribute__((unused)) static void dsi_display_lock(struct dsi_display *display)
{
	(void)display;
	g_dsi_display_lock_calls++;
	g_dsi_display_lock_depth++;
	if (g_idle_lock_depth > 0)
		g_dsi_display_lock_while_idle_lock_held++;
}

__attribute__((unused)) static void dsi_display_unlock(struct dsi_display *display)
{
	(void)display;
	g_dsi_display_lock_depth--;
}

static int dsi_display_ctrl_cfg_get(struct dsi_display *display, struct dsi_ctrl_cfg *cfg)
{
	(void)display; (void)cfg;
	return g_mock_ctrl_cfg_get_ret;
}

static int dsi_ctrl_hw_init(struct dsi_ctrl *ctrl, struct dsi_ctrl_cfg *cfg)
{
	(void)cfg;
	if (g_tracked_power_mgr)
		g_ctrl_reinit_seen_power_lock_depth = g_tracked_power_mgr->lock.depth;
	g_ctrl_hw_init_calls++;
	push_event(EV_CTRL_HW_INIT, (u32)(ctrl ? ctrl->id : -1), 0, 0);
	return g_mock_ctrl_hw_init_ret;
}

static int dsi_ctrl_hw_wait_ready(struct dsi_ctrl *ctrl, struct dsi_ctrl_cfg *cfg)
{
	(void)cfg;
	g_ctrl_hw_wait_ready_calls++;
	push_event(EV_CTRL_HW_WAIT_READY, (u32)(ctrl ? ctrl->id : -1), 0, 0);
	return g_mock_ctrl_wait_ready_ret;
}

static int dsi_ctrl_enable(struct dsi_ctrl *ctrl, struct dsi_ctrl_cfg *cfg)
{
	(void)cfg;
	g_ctrl_enable_calls++;
	push_event(EV_CTRL_ENABLE, (u32)(ctrl ? ctrl->id : -1), 0, 0);
	return 0;
}

static int dsi_panel_reset(struct dsi_panel_info *panel_info)
{
	(void)panel_info;
	g_panel_reset_calls++;
	push_event(EV_PANEL_RESET, 0, 0, 0);
	return 0;
}

static void dsi_display_esd_ctrl_locked(struct dsi_display *display, bool en)
{
	(void)display;
	if (en)
		g_esd_ctrl_enable_calls++;
}

static int dsi_display_tmg_cfg_update(struct dsi_display *display, int mode)
{
	(void)display; (void)mode;
	return g_mock_tmg_cfg_update_ret;
}

static int dsi_tmg_disable(struct dsi_tmg *tmg)
{
	g_tmg_disable_calls++;
	push_event(EV_TMG_DISABLE, (u32)(tmg ? tmg->id : -1), 0, 0);
	return 0;
}

static u32 dpu_obuf_get_obufen(int port) { (void)port; return 1; }
static void dsi_hw_tmg_obufen_config(struct dpu_hw_blk *blk, u32 en) { (void)blk; (void)en; }
static void dsi_display_line_buf_level_cfg(struct dsi_display *d, int port) { (void)d; (void)port; }

static int dsi_tmg_hw_init(struct dsi_tmg *tmg, struct dsi_tmg_cfg *cfg)
{
	(void)cfg;
	g_tmg_hw_init_calls++;
	push_event(EV_TMG_HW_INIT, (u32)(tmg ? tmg->id : -1), 0, 0);
	return g_mock_tmg_hw_init_ret;
}

/* dsi_panel_create() helper stubs */
static void dsi_panel_device_release(struct device *dev) { (void)dev; }
static int dev_set_name(struct device *dev, const char *name) { (void)dev; (void)name; return 0; }
static int device_register(struct device *dev) { (void)dev; return 0; }
static int dsi_panel_info_parse(struct dsi_panel *panel)
{
	panel->panel_info.modes = g_mock_parse_modes;
	panel->panel_info.num_modes = g_mock_parse_num_modes;
	panel->panel_info.bl_config.brightness_init_level = g_mock_parse_init_bl;
	return 0;
}
static void drm_panel_init(struct drm_panel *p, struct device *dev, void *f, int type)
{
	(void)f; (void)type;
	p->dev = dev;
}
static void drm_panel_add(struct drm_panel *p) { (void)p; }
static void backlight_ktz8866_init(void) { }
static int dsi_cmd_mgr_init(struct dsi_panel *p) { (void)p; return 0; }

/* dsi_display_cmd_flush / damage / mi_dsi_panel_timing_switch stubs */
static struct dpu_power_ctrl *get_power_ctrl_inst(struct drm_crtc *crtc)
{
	(void)crtc;
	return &g_mock_power_ctrl;
}
static bool is_dpu_lp_enabled(u32 bit) { (void)bit; return true; }
static void dpu_force_refresh_event_notify(struct drm_device *dev)
{
	(void)dev;
	g_force_refresh_calls++;
}
static int dsi_panel_cmd_set_send(struct dsi_panel *p, u32 t, struct dsi_cmd_set *s, u8 tt)
{
	(void)p; (void)t; (void)s; (void)tt;
	g_cmd_set_send_calls++;
	return 0;
}
__attribute__((unused)) static const char *dsi_panel_cmd_set_name_get(u32 t) { (void)t; return "damage"; }
__attribute__((unused)) static const char *get_ddic_mode_name(u32 m) { (void)m; return "normal"; }
static void xring_panel_event_notifier_trigger(u32 tag, struct xring_panel_event_notification *n)
{
	(void)tag; (void)n;
}
static int mi_get_disp_id(const char *t) { (void)t; return 0; }
static void mi_disp_feature_event_notify_by_type(int id, int ev, size_t sz, u32 v)
{
	(void)id; (void)ev; (void)sz; (void)v;
	g_mi_event_notify_calls++;
}
static void mi_disp_feature_sysfs_notify(int id, int ev) { (void)id; (void)ev; }

/* dpu_cmd_idle_enter / dpu_cmd_idle_exit helper stubs */
static void dsi_connector_ulps_enter(struct drm_connector *conn)
{
	g_ulps_enter_calls++;
	push_event(EV_ULPS_ENTER, conn ? (u32)conn->id : 0U, 0, 1);
}
static void dsi_connector_ulps_exit(struct drm_connector *conn)
{
	g_ulps_exit_calls++;
	push_event(EV_ULPS_EXIT, conn ? (u32)conn->id : 0U, 0, 1);
}
static void dpu_intr_pipe_irq_disable(struct dpu_intr_context *ctx, u32 type) { (void)ctx; (void)type; }
static void dpu_intr_pipe_irq_restore(struct dpu_intr_context *ctx, u32 type) { (void)ctx; (void)type; }
static void dpu_interrupt_irq_direct_ctrl(struct dpu_intr_context *ctx, u32 type, bool en)
{
	(void)ctx; (void)type; (void)en;
}
static void dpu_idle_power_disable(struct dpu_idle_ctx *ctx)
{
	(void)ctx;
	push_event(EV_IDLE_POWER_DISABLE, 0, 0, 0);
}
static void dpu_idle_power_enable(struct dpu_idle_ctx *ctx)
{
	(void)ctx;
	push_event(EV_IDLE_POWER_ENABLE, 0, 0, 0);
}
static u32 get_crtc_desired_power_mask(struct dpu_kms *kms, struct drm_crtc *crtc)
{
	(void)kms; (void)crtc;
	return 0x7U;
}
static void dsi_connector_clk_ctrl(struct drm_connector *conn, bool en) { (void)conn; (void)en; }
static void dsi_encoder_tmg_enable(struct dsi_encoder *enc)
{
	(void)enc;
	g_tmg_enable_calls++;
	push_event(EV_TMG_ENABLE, 0, 0, 0);
}
static void trace_dpu_cmd_idle_enter(const char *s, u32 p) { (void)s; (void)p; }
static void trace_dpu_cmd_idle_exit(const char *s, u32 p) { (void)s; (void)p; }

/* Forward declaration for dsi_panel_enable() simulating dsi_host_cmd_transfer() */
static int dsi_panel_enable(struct dsi_panel *panel);

/* =========================================================================
 * Verbatim extracted driver functions
 * ========================================================================= */
#include "dsi_cold_poweron_crst_extracted.inc"

/* Simulates dsi_panel_enable -> dsi_panel_cmd_set_send(DSI_CMD_SET_ON) ->
 * dsi_host_cmd_transfer() -> display_frame_timeout_get(). */
static int dsi_panel_enable(struct dsi_panel *panel)
{
	g_panel_enable_calls++;
	push_event(EV_PANEL_ENABLE, 0, 0, 0);
	if (g_panel_enable_disp && panel) {
		if (panel->panel_info.old_mode != NULL &&
		    panel->panel_info.current_mode != NULL) {
			display_frame_timeout_get(g_panel_enable_disp,
						  &g_panel_enable_observed_timeout);
		} else {
#ifdef HAVE_FRAME_TIMEOUT_NULL_GUARD
			display_frame_timeout_get(g_panel_enable_disp,
						  &g_panel_enable_observed_timeout);
#else
			g_panel_enable_observed_timeout = 0;
#endif
		}
	}
	return g_mock_panel_enable_ret;
}

static void reset_cont_display_state(u32 ctrl_val)
{
	g_cont_display_ctrl = ctrl_val;
	g_cont_display_hw_handoff_mask = 0;
}

/* =========================================================================
 * Suite 1: P0 CRST root cause - dsi_panel_create, dsi_panel_mode_update,
 *          display_frame_timeout_get, dsi_display_finish, and NULL guards
 * ========================================================================= */
static void test_suite_cold_mode_update_and_frame_timeout(void)
{
	struct dsi_display disp;
	struct dsi_panel panel;
	struct dsi_panel_mode mode_120hz;
	struct dsi_panel_mode mode_60hz;
	struct dsi_panel_mode panel_modes[2];
	struct dsi_panel_timing t120;
	struct device_node panel_np;
	struct dsi_panel *created;
	struct dsi_connector conn;
	struct dsi_encoder enc;
	struct drm_crtc crtc;
	struct drm_device drm_dev;
	struct obuf_depth_info obuf;
	u32 timeout_ms = 0;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(0);

	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));
	memset(&mode_120hz, 0, sizeof(mode_120hz));
	memset(&mode_60hz, 0, sizeof(mode_60hz));
	memset(panel_modes, 0, sizeof(panel_modes));
	memset(&t120, 0, sizeof(t120));
	memset(&panel_np, 0, sizeof(panel_np));
	memset(&conn, 0, sizeof(conn));
	memset(&enc, 0, sizeof(enc));
	memset(&crtc, 0, sizeof(crtc));
	memset(&drm_dev, 0, sizeof(drm_dev));
	memset(&obuf, 0, sizeof(obuf));

	t120.framerate = 120;
	t120.hdisplay = 1440;
	t120.vdisplay = 3200;
	t120.base_rate = 120;
	mode_120hz.timing = t120;
	mode_120hz.cur_timing = &t120;
	mode_120hz.frame_timeout_ms = 25;
	mode_60hz.timing.framerate = 60;
	mode_60hz.frame_timeout_ms = 50;

	panel_modes[0] = mode_120hz;
	panel_modes[1] = mode_60hz;

	/* 1A: Real dsi_panel_create() on COLD BOOT (!is_cont_display_enabled()) MUST
	 * initialize current_mode and old_mode to &modes[0] (stock 0xd2990..0xd2a20)
	 * while keeping initialized=false and current_brightness=0. */
	g_mock_parse_modes = panel_modes;
	g_mock_parse_num_modes = 2;
	g_mock_parse_init_bl = 2048;
	created = dsi_panel_create(&panel_np, true, "primary");
	EXPECT_TRUE(created != NULL && !IS_ERR(created));
	if (created && !IS_ERR(created)) {
		EXPECT_TRUE(!created->initialized);
		EXPECT_EQ_U32(created->panel_info.bl_config.current_brightness, 0U);
		EXPECT_TRUE(created->panel_info.current_mode == &panel_modes[0]);
		EXPECT_TRUE(created->panel_info.old_mode == &panel_modes[0]);
		kfree(created);
	}

	/* 1B: Real dsi_panel_create() with num_modes == 0 must warn safely without crash */
	g_mock_parse_modes = NULL;
	g_mock_parse_num_modes = 0;
	g_dsi_warn_logs = 0;
	created = dsi_panel_create(&panel_np, true, "primary");
	EXPECT_TRUE(created != NULL && !IS_ERR(created));
	if (created && !IS_ERR(created)) {
		EXPECT_TRUE(created->panel_info.current_mode == NULL);
		EXPECT_TRUE(created->panel_info.old_mode == NULL);
		kfree(created);
	}

	/* 1C: dsi_panel_mode_update() when starting from NULL old_mode */
	reset_mocks();
	disp.panel = &panel;
	disp.display_type = 0;
	EXPECT_TRUE(panel.panel_info.current_mode == NULL);
	EXPECT_TRUE(panel.panel_info.old_mode == NULL);

	dsi_panel_mode_update(&panel, &mode_120hz);
	EXPECT_TRUE(panel.panel_info.old_mode == &mode_120hz);
	EXPECT_TRUE(panel.panel_info.current_mode == &mode_120hz);

	if (panel.panel_info.old_mode != NULL) {
		display_frame_timeout_get(&disp, &timeout_ms);
		EXPECT_EQ_U32(timeout_ms, 25U);
	}

	/* Refresh switch 120Hz -> 60Hz: old_mode stays 120Hz while current_mode becomes 60Hz */
	dsi_panel_mode_update(&panel, &mode_60hz);
	EXPECT_TRUE(panel.panel_info.old_mode == &mode_120hz);
	EXPECT_TRUE(panel.panel_info.current_mode == &mode_60hz);
	if (panel.panel_info.old_mode != NULL) {
		display_frame_timeout_get(&disp, &timeout_ms);
		EXPECT_EQ_U32(timeout_ms, 50U);
	}

	EXPECT_EQ_INT(dsi_display_finish(&disp), 0);
	EXPECT_TRUE(panel.panel_info.old_mode == &mode_60hz);
	EXPECT_TRUE(g_dsi_debug_logs > 0);
	EXPECT_EQ_INT(g_dsi_warn_logs, 0);
	EXPECT_EQ_INT(g_dpu_err_logs, 0);

	/* Reverse switch 60Hz -> 120Hz: max(old=50, new=25) == 50 */
	dsi_panel_mode_update(&panel, &mode_120hz);
	EXPECT_TRUE(panel.panel_info.old_mode == &mode_60hz);
	EXPECT_TRUE(panel.panel_info.current_mode == &mode_120hz);
	display_frame_timeout_get(&disp, &timeout_ms);
	EXPECT_EQ_U32(timeout_ms, 50U);

	EXPECT_EQ_INT(dsi_display_finish(&disp), 0);
	EXPECT_TRUE(panel.panel_info.old_mode == &mode_120hz);
	display_frame_timeout_get(&disp, &timeout_ms);
	EXPECT_EQ_U32(timeout_ms, 25U);

	/* Invalid parameter guards */
	dsi_panel_mode_update(NULL, &mode_120hz);
	dsi_panel_mode_update(&panel, NULL);
	EXPECT_EQ_INT(g_dsi_err_logs, 2);
	EXPECT_EQ_INT(dsi_display_finish(NULL), -EINVAL);

	/* Explicit NULL-safety boundary tests for display_frame_timeout_get() */
#ifdef HAVE_FRAME_TIMEOUT_NULL_GUARD
	display_frame_timeout_get(&disp, NULL);

	timeout_ms = 0;
	display_frame_timeout_get(NULL, &timeout_ms);
	EXPECT_EQ_U32(timeout_ms, DSI_DEFAULT_FRAME_TIMEOUT_MS);

	disp.panel = NULL;
	timeout_ms = 0;
	display_frame_timeout_get(&disp, &timeout_ms);
	EXPECT_EQ_U32(timeout_ms, DSI_DEFAULT_FRAME_TIMEOUT_MS);
	disp.panel = &panel;

	panel.panel_info.old_mode = NULL;
	panel.panel_info.current_mode = &mode_120hz;
	timeout_ms = 0;
	display_frame_timeout_get(&disp, &timeout_ms);
	EXPECT_EQ_U32(timeout_ms, 25U);

	panel.panel_info.old_mode = &mode_60hz;
	panel.panel_info.current_mode = NULL;
	timeout_ms = 0;
	display_frame_timeout_get(&disp, &timeout_ms);
	EXPECT_EQ_U32(timeout_ms, 50U);

	panel.panel_info.old_mode = NULL;
	panel.panel_info.current_mode = NULL;
	timeout_ms = 0;
	display_frame_timeout_get(&disp, &timeout_ms);
	EXPECT_EQ_U32(timeout_ms, DSI_DEFAULT_FRAME_TIMEOUT_MS);
#else
	EXPECT_TRUE(0 && "display_frame_timeout_get lacks NULL guard");
#endif

	/* Explicit NULL-safety boundary tests for dsi_display_finish() */
#ifdef HAVE_DISPLAY_FINISH_NULL_GUARD
	disp.panel = NULL;
	EXPECT_EQ_INT(dsi_display_finish(&disp), -EINVAL);

	disp.panel = &panel;
	panel.panel_info.current_mode = NULL;
	panel.panel_info.old_mode = &mode_120hz;
	EXPECT_EQ_INT(dsi_display_finish(&disp), 0);
	EXPECT_TRUE(panel.panel_info.old_mode == NULL);
#else
	EXPECT_TRUE(0 && "dsi_display_finish lacks NULL panel/old_mode guard");
#endif

	/* 1D: Residual cold-boot current_mode / cur_timing NULL guards */
	crtc.dev = &drm_dev;
	enc.base.crtc = &crtc;
	conn.encoder = &enc.base;
	conn.display = &disp;
	disp.connector = &conn.base;
	disp.panel = &panel;
	panel.drm_panel.dev = &panel.mipi_device.dev;
	panel.panel_info.current_mode = NULL;
	panel.panel_info.host_info.bpp = 24;

#ifdef HAVE_OBUF_NULL_GUARD
	EXPECT_EQ_INT(dsi_display_get_obuf_depth_info(&disp, DSI_PORT_0, &obuf), -EINVAL);
	panel.panel_info.current_mode = &mode_120hz;
	EXPECT_EQ_INT(dsi_display_get_obuf_depth_info(&disp, DSI_PORT_0, &obuf), 0);
	EXPECT_EQ_U32(obuf.width, 1440U);
	panel.panel_info.current_mode = NULL;
#else
	(void)dsi_display_get_obuf_depth_info;
	EXPECT_TRUE(0 && "dsi_display_get_obuf_depth_info lacks current_mode NULL guard");
#endif

#ifdef HAVE_CMD_FLUSH_NULL_GUARD
	dsi_display_cmd_flush(&disp);
	EXPECT_EQ_INT(g_force_refresh_calls, 0);
#else
	EXPECT_TRUE(0 && "dsi_display_cmd_flush lacks current_mode NULL guard");
#endif

#ifdef HAVE_DAMAGE_NULL_GUARD
	EXPECT_EQ_INT(dsi_display_damage_area_update(&disp), -EINVAL);
	EXPECT_EQ_INT(g_cmd_set_send_calls, 0);
#else
	EXPECT_TRUE(0 && "dsi_display_damage_area_update lacks current_mode NULL guard");
#endif

#ifdef HAVE_MI_TIMING_SWITCH_NULL_GUARD
	EXPECT_EQ_INT(mi_dsi_panel_timing_switch(&panel), -EINVAL);
	panel.panel_info.current_mode = &mode_60hz; /* cur_timing == NULL, non-IDLE */
	EXPECT_EQ_INT(mi_dsi_panel_timing_switch(&panel), -EINVAL);
	EXPECT_EQ_INT(g_mi_event_notify_calls, 0);
#else
	EXPECT_TRUE(0 && "mi_dsi_panel_timing_switch lacks current_mode/cur_timing NULL guard");
#endif
}

/* =========================================================================
 * Suite 2: dsi_power_up() stock ordering + rate==0 & 6-bit div max guards
 * ========================================================================= */
static void test_suite_dsi_power_up_and_ipi_rate(void)
{
	struct dsi_display disp;
	struct dsi_power_mgr pmgr;
	struct clk clk_sys;
	struct clk clk_pll;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(1);

	memset(&disp, 0, sizeof(disp));
	memset(&pmgr, 0, sizeof(pmgr));
	memset(&clk_sys, 0, sizeof(clk_sys));
	memset(&clk_pll, 0, sizeof(clk_pll));

	clk_sys.name = "clk_dsi_sys";
	clk_pll.name = "clk_dpu_pll";
	disp.display_info.dsi_id = 0;
	disp.display_info.is_dual_port = false;
	disp.display_info.ipi_pll_sel = DSI_PIXEL_CLOCK_PHY_PLL;

	pmgr.display = &disp;
	pmgr.clk_dsi_sys = &clk_sys;
	pmgr.clk_dpu_pll = &clk_pll;
	g_dsi_power_mgr = &pmgr;

	/* Arm stale UEFI handoff flags as in Window #4 */
	dpu_cont_display_invalidate("dsi-panel-vddio");
	EXPECT_TRUE(!is_cont_display_enabled());
	EXPECT_EQ_INT(g_dpu_warn_logs, 1);

	/* dsi_power_up() MUST NOT call dsi_hw_power_down() while UEFI DPU is live,
	 * MUST set clk_dsi_sys rate (208.9MHz) BEFORE dsi_hw_power_up(), and MUST
	 * leave DPU_CONT_DISPLAY_RESET_DSI_HW armed for __dsi_display_enable() */
	dsi_power_up();
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	EXPECT_EQ_INT(g_dsi_hw_power_up_calls, 1);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 1);
	EXPECT_EQ_UL(clk_sys.rate, F1_CLK_DSI_SYS_208_M_9);
	EXPECT_EQ_INT((int)g_last_main_mux_mode, (int)DSI_IPI_MAIN_PORT0);
	{
		int ev_clk = find_event_from(EV_CLK_ENABLE, 0);
		int ev_rate = find_event_from(EV_CLK_SET_RATE, 0);
		int ev_up = find_event_from(EV_DSI_HW_POWER_UP, 0);
		int ev_off = find_event_from(EV_IPI_GT_OFF, 0);
		int ev_mux = find_event_from(EV_MAIN_IPI_MUX, 0);
		int ev_on = find_event_from(EV_IPI_GT_ON, 0);
		EXPECT_TRUE(ev_clk >= 0 && ev_rate > ev_clk && ev_up > ev_rate);
		EXPECT_TRUE(ev_off > ev_up && ev_mux > ev_off && ev_on > ev_mux);
	}
	EXPECT_TRUE((g_cont_display_hw_handoff_mask & DPU_CONT_DISPLAY_RESET_DSI_HW) != 0);

	/* Error path: clk_prepare_enable failure must abort before set_rate / hw_power_up */
	reset_mocks();
	clk_sys.enable_cnt = 0;
	clk_sys.rate = 0;
	clk_sys.fail_enable = -EIO;
	dsi_power_up();
	EXPECT_EQ_INT(clk_sys.enable_cnt, 0);
	EXPECT_EQ_INT(g_dsi_hw_power_up_calls, 0);
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	EXPECT_EQ_UL(clk_sys.rate, 0UL);
	EXPECT_TRUE(g_dsi_err_logs > 0);
	clk_sys.fail_enable = 0;

	/* dsi_backup_ipi_clk_set_rate() boundary tests */
	reset_mocks();
#ifdef HAVE_BACKUP_IPI_ZERO_RATE_GUARD
	EXPECT_EQ_INT(dsi_backup_ipi_clk_set_rate(&clk_pll, 0, DSI_IPI_BACKUP_PORT0), -EINVAL);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 0);
#else
	EXPECT_TRUE(0 && "dsi_backup_ipi_clk_set_rate lacks zero-rate guard");
#endif

#ifdef HAVE_BACKUP_IPI_DIV_MAX_GUARD
	/* Tiny non-zero rates must fail fast instead of spinning 24M iterations / overflowing 6-bit div */
	EXPECT_EQ_INT(dsi_backup_ipi_clk_set_rate(&clk_pll, 1UL, DSI_IPI_BACKUP_PORT0), -ENOTSUPP);
	EXPECT_EQ_INT(dsi_backup_ipi_clk_set_rate(&clk_pll, 374999UL, DSI_IPI_BACKUP_PORT0), -ENOTSUPP);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 0);
	/* Exact 6-bit boundary: 375000 * 64 == 24000000 -> div == 63 (0x3f) */
	EXPECT_EQ_INT(dsi_backup_ipi_clk_set_rate(&clk_pll, 375000UL, DSI_IPI_BACKUP_PORT0), 0);
	EXPECT_EQ_UL(clk_pll.rate, 24000000UL);
	EXPECT_EQ_U32(g_last_backup_div, 0x3fU);
	clk_pll.enable_cnt = 0;
#else
	EXPECT_TRUE(0 && "dsi_backup_ipi_clk_set_rate lacks 6-bit div max guard");
#endif

	/* Exact dijun DT pixel clock (26.154 MHz): div == 0 */
	EXPECT_EQ_INT(dsi_backup_ipi_clk_set_rate(&clk_pll, 26154000UL, DSI_IPI_BACKUP_PORT0), 0);
	EXPECT_EQ_UL(clk_pll.rate, 26154000UL);
	EXPECT_EQ_U32(g_last_backup_div, 0U);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 1);
	clk_pll.enable_cnt = 0;

	/* rate = 12MHz -> needs 1 doubling (div = 1) to reach 24MHz == DPU_PLL_MIN */
	EXPECT_EQ_INT(dsi_backup_ipi_clk_set_rate(&clk_pll, 12000000UL, DSI_IPI_BACKUP_PORT0), 0);
	EXPECT_EQ_UL(clk_pll.rate, 24000000UL);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 1);
	EXPECT_EQ_U32(g_last_backup_div, 1U);
	EXPECT_EQ_INT((int)g_last_backup_mux_mode, (int)DSI_IPI_BACKUP_PORT0);

	/* rate > DPU_PLL_MAX returns -ENOTSUPP */
	EXPECT_EQ_INT(dsi_backup_ipi_clk_set_rate(&clk_pll, DPU_PLL_MAX + 1UL, DSI_IPI_BACKUP_PORT0),
		      -ENOTSUPP);
}

/* =========================================================================
 * Suite 3: dsi_hw_sctrl_phy_reset / dsi_hw_ctrl_deinit / dsi_ctrl_hw_deinit /
 *          dsi_display_ctrl_deinit exact stock MMIO teardown sequence
 * ========================================================================= */
static void test_suite_sctrl_phy_reset_and_ctrl_deinit(void)
{
	struct dsi_display disp;
	struct dsi_ctrl ctrl0, ctrl1;
	struct dpu_hw_blk ctrl_blk0, sctrl_blk0, ctrl_blk1, sctrl_blk1;

	g_suites++;
	reset_mocks();
	memset(&disp, 0, sizeof(disp));
	memset(&ctrl0, 0, sizeof(ctrl0));
	memset(&ctrl1, 0, sizeof(ctrl1));
	memset(&ctrl_blk0, 0, sizeof(ctrl_blk0));
	memset(&sctrl_blk0, 0, sizeof(sctrl_blk0));
	memset(&ctrl_blk1, 0, sizeof(ctrl_blk1));
	memset(&sctrl_blk1, 0, sizeof(sctrl_blk1));

	ctrl_blk0.blk_id = 10;
	sctrl_blk0.blk_id = 20;
	sctrl_blk0.regs[PHY_IF_CFG0 >> 2] = 0x55AA0003U; /* bit0=1 + upper bits set */
	ctrl0.id = 0;
	ctrl0.ctrl_hw.ctrl_blks.ctrl_blk = &ctrl_blk0;
	ctrl0.ctrl_hw.ctrl_blks.sctrl_blk = &sctrl_blk0;
	ctrl0.ctrl_hw.ops.deinit = dsi_hw_ctrl_deinit;

	ctrl_blk1.blk_id = 11;
	sctrl_blk1.blk_id = 21;
	sctrl_blk1.regs[PHY_IF_CFG0 >> 2] = 0x12340001U;
	ctrl1.id = 1;
	ctrl1.ctrl_hw.ctrl_blks.ctrl_blk = &ctrl_blk1;
	ctrl1.ctrl_hw.ctrl_blks.sctrl_blk = &sctrl_blk1;
	ctrl1.ctrl_hw.ops.deinit = dsi_hw_ctrl_deinit;

	/* Direct call to dsi_hw_ctrl_deinit() must invoke stock dsi_hw_sctrl_phy_reset() */
	dsi_hw_ctrl_deinit(&ctrl0.ctrl_hw.ctrl_blks, NULL);
	EXPECT_EQ_INT(g_ctrl_pwr_up_writes, 0);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk0.regs[PHY_IF_CFG0 >> 2], 0x55AA0002U);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_SRESET_W1C >> 2], 0xffffU);
	{
		int e_cg = find_mmio_event_from(EV_MMIO_REG_WRITE, DSI_CLKGATE_W1C, 0xffffU, 0);
		int e_d1 = find_event_from(EV_USLEEP, e_cg >= 0 ? e_cg + 1 : 0);
		int e_sd = find_mmio_event_from(EV_MMIO_BITMASK_WRITE, PHY_IF_CFG0, 0U, e_d1 >= 0 ? e_d1 + 1 : 0);
		int e_d2 = find_event_from(EV_USLEEP, e_sd >= 0 ? e_sd + 1 : 0);
		int e_sr = find_mmio_event_from(EV_MMIO_REG_WRITE, DSI_SRESET_W1C, 0xffffU, e_d2 >= 0 ? e_d2 + 1 : 0);
		EXPECT_TRUE(e_cg >= 0 && e_d1 > e_cg && e_sd > e_d1 && e_d2 > e_sd && e_sr > e_d2);
	}

	/* Dual-port dsi_display_ctrl_deinit() and NULL guards */
#ifdef HAVE_DSI_DISPLAY_CTRL_DEINIT
	reset_mocks();
	sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2] = 0;
	sctrl_blk0.regs[DSI_SRESET_W1C >> 2] = 0;
	sctrl_blk0.regs[PHY_IF_CFG0 >> 2] = 0x1U;
	disp.port[0].ctrl = &ctrl0;
	disp.port[0].enabled = true;
	disp.port[1].ctrl = &ctrl1;
	disp.port[1].enabled = true;

	EXPECT_EQ_INT(dsi_display_ctrl_deinit(&disp), 0);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_SRESET_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk1.regs[DSI_CLKGATE_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk1.regs[DSI_SRESET_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk1.regs[PHY_IF_CFG0 >> 2], 0x12340000U);

	/* Error propagation when port 0 ctrl is NULL while port 1 still gets deinitialized */
	sctrl_blk1.regs[DSI_SRESET_W1C >> 2] = 0;
	disp.port[0].ctrl = NULL;
	EXPECT_EQ_INT(dsi_display_ctrl_deinit(&disp), -EINVAL);
	EXPECT_EQ_U32(sctrl_blk1.regs[DSI_SRESET_W1C >> 2], 0xffffU);

	EXPECT_EQ_INT(dsi_display_ctrl_deinit(NULL), -EINVAL);
	EXPECT_EQ_INT(dsi_ctrl_hw_deinit(NULL), -EINVAL);
	dsi_hw_ctrl_deinit(NULL, NULL);
	dsi_hw_sctrl_phy_reset(NULL, NULL);
#else
	EXPECT_TRUE(0 && "dsi_display_ctrl_deinit missing");
#endif
}

/* =========================================================================
 * Suite 4: Degraded UEFI handoff (t > 35s) full cold power-on lifecycle
 *          including strict TMG-before-DSI-deinit HW constraint & error path
 * ========================================================================= */
static void test_suite_degraded_uefi_t_gt_35s_full_lifecycle(void)
{
	struct dsi_display disp;
	struct dsi_panel panel;
	struct dsi_panel_mode mode_120hz;
	struct dsi_ctrl ctrl0;
	struct dpu_hw_blk ctrl_blk0, sctrl_blk0;
	struct dsi_tmg tmg0;
	struct dsi_connector conn;
	struct dsi_power_mgr pmgr;
	struct clk clk_sys;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(1);

	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));
	memset(&mode_120hz, 0, sizeof(mode_120hz));
	memset(&ctrl0, 0, sizeof(ctrl0));
	memset(&ctrl_blk0, 0, sizeof(ctrl_blk0));
	memset(&sctrl_blk0, 0, sizeof(sctrl_blk0));
	memset(&tmg0, 0, sizeof(tmg0));
	memset(&conn, 0, sizeof(conn));
	memset(&pmgr, 0, sizeof(pmgr));
	memset(&clk_sys, 0, sizeof(clk_sys));

	clk_sys.name = "clk_dsi_sys";
	mode_120hz.timing.framerate = 120;
	mode_120hz.frame_timeout_ms = 25;

	ctrl_blk0.blk_id = 10;
	sctrl_blk0.blk_id = 20;
	sctrl_blk0.regs[PHY_IF_CFG0 >> 2] = 0x1U; /* UEFI left PHY powered on */
	ctrl0.id = 0;
	ctrl0.ctrl_hw.ctrl_blks.ctrl_blk = &ctrl_blk0;
	ctrl0.ctrl_hw.ctrl_blks.sctrl_blk = &sctrl_blk0;
	ctrl0.ctrl_hw.ops.deinit = dsi_hw_ctrl_deinit;
	tmg0.id = 0;

	disp.panel = &panel;
	disp.display_info.dsi_id = 0;
	disp.display_info.is_dual_port = false;
	disp.display_info.ipi_pll_sel = DSI_PIXEL_CLOCK_PHY_PLL;
	disp.port[0].ctrl = &ctrl0;
	disp.port[0].tmg = &tmg0;
	disp.port[0].enabled = true;

	conn.display = &disp;
	conn.cmd_mode = true;
	pmgr.display = &disp;
	pmgr.clk_dsi_sys = &clk_sys;
	g_dsi_power_mgr = &pmgr;
	g_tracked_clk_dsi_sys = &clk_sys;
	g_panel_enable_disp = &disp;

	/* 1. Probe invalidated continuous display (t > 35s, panel LDOs off, UEFI DPU/DSI/TMG live) */
	dpu_cont_display_invalidate("dsi-panel-vddio");
	EXPECT_TRUE(!is_cont_display_enabled());

	/* 2. dpu_power_prepare_for_connector -> dsi_power_get -> dsi_power_up */
	dsi_power_get(&conn.base);
	EXPECT_EQ_U32(pmgr.count, 1U);
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	EXPECT_EQ_INT(g_dsi_hw_power_up_calls, 1);

	/* 3. drm_atomic_helper_commit_modeset_disables -> dsi_panel_mode_update */
	dsi_panel_mode_update(&panel, &mode_120hz);
	EXPECT_TRUE(panel.panel_info.old_mode == &mode_120hz);

	/* 4. drm_atomic_helper_commit_modeset_enables -> __dsi_display_enable
	 * HW constraint: stale UEFI TMG MUST be disabled BEFORE DSI SCTRL clocks/resets! */
	EXPECT_EQ_INT(__dsi_display_enable(&disp, true), 0);
	EXPECT_TRUE(disp.initialized);
	EXPECT_TRUE(g_clk_dsi_sys_on_during_sctrl_write);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_SRESET_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk0.regs[PHY_IF_CFG0 >> 2], 0U);
	EXPECT_EQ_INT(g_ctrl_hw_init_calls, 1);
	EXPECT_EQ_INT(g_panel_enable_calls, 1);
	EXPECT_EQ_U32(g_panel_enable_observed_timeout, 25U);
	EXPECT_EQ_INT(g_tmg_disable_calls, 1);
	EXPECT_EQ_INT(g_tmg_hw_init_calls, 1);
	{
		int e_tdis = find_event_from(EV_TMG_DISABLE, 0);
		int e_cg = find_mmio_event_from(EV_MMIO_REG_WRITE, DSI_CLKGATE_W1C, 0xffffU, 0);
		int e_sreset = find_mmio_event_from(EV_MMIO_REG_WRITE, DSI_SRESET_W1C, 0xffffU, 0);
		int e_cinit = find_event_from(EV_CTRL_HW_INIT, 0);
		int e_pen = find_event_from(EV_PANEL_ENABLE, 0);
		int e_tinit = find_event_from(EV_TMG_HW_INIT, 0);
		EXPECT_TRUE(e_tdis >= 0 && e_cg > e_tdis && e_sreset > e_cg);
		EXPECT_TRUE(e_cinit > e_sreset && e_pen > e_cinit && e_tinit > e_pen);
	}

	/* 5. Commit finish */
	EXPECT_EQ_INT(dsi_display_finish(&disp), 0);

	/* 6. One-shot handoff flags must NOT re-fire on a subsequent enable */
	disp.initialized = false;
	sctrl_blk0.regs[DSI_SRESET_W1C >> 2] = 0;
	EXPECT_EQ_INT(__dsi_display_enable(&disp, true), 0);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_SRESET_W1C >> 2], 0U);
	EXPECT_EQ_INT(g_tmg_disable_calls, 1);
	EXPECT_EQ_INT(g_tmg_hw_init_calls, 2);

	/* 7. Subcase 4B: If dsi_panel_enable() fails, stale UEFI TMG must ALREADY
	 *    have been disabled and DPU_CONT_DISPLAY_RESET_TMG_HW consumed (no leak). */
	reset_mocks();
	reset_cont_display_state(1);
	dpu_cont_display_invalidate("dsi-panel-vddio");
	disp.initialized = false;
	g_tracked_clk_dsi_sys = &clk_sys;
	g_panel_enable_disp = &disp;
	g_mock_panel_enable_ret = -ETIMEDOUT;
	EXPECT_EQ_INT(__dsi_display_enable(&disp, true), -ETIMEDOUT);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_tmg_disable_calls, 1);
	EXPECT_TRUE(!dpu_cont_display_consume_hw_reset(DPU_CONT_DISPLAY_RESET_TMG_HW));
	EXPECT_TRUE(!dpu_cont_display_consume_hw_reset(DPU_CONT_DISPLAY_RESET_DSI_HW));

	/* 8. Subcase 4C: Direct dsi_display_tmg_init() still consumes RESET_TMG_HW */
	reset_mocks();
	reset_cont_display_state(1);
	dpu_cont_display_invalidate("dsi-panel-vddio");
	EXPECT_EQ_INT(dsi_display_tmg_init(&disp), 0);
	EXPECT_EQ_INT(g_tmg_disable_calls, 1);
	EXPECT_EQ_INT(g_tmg_hw_init_calls, 1);
}

/* =========================================================================
 * Suite 5: Normal OS screen-off -> screen-on (dsi_power_put -> dsi_power_get)
 * ========================================================================= */
static void test_suite_normal_os_screen_off_and_on_cycle(void)
{
	struct dsi_display disp;
	struct dsi_panel panel;
	struct dsi_panel_mode mode_120hz;
	struct dsi_ctrl ctrl0;
	struct dpu_hw_blk ctrl_blk0, sctrl_blk0;
	struct dsi_tmg tmg0;
	struct dsi_connector conn;
	struct dsi_power_mgr pmgr;
	struct clk clk_sys, clk_pll;
	int cycle;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(0);

	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));
	memset(&mode_120hz, 0, sizeof(mode_120hz));
	memset(&ctrl0, 0, sizeof(ctrl0));
	memset(&ctrl_blk0, 0, sizeof(ctrl_blk0));
	memset(&sctrl_blk0, 0, sizeof(sctrl_blk0));
	memset(&tmg0, 0, sizeof(tmg0));
	memset(&conn, 0, sizeof(conn));
	memset(&pmgr, 0, sizeof(pmgr));
	memset(&clk_sys, 0, sizeof(clk_sys));
	memset(&clk_pll, 0, sizeof(clk_pll));

	clk_sys.name = "clk_dsi_sys";
	clk_sys.enable_cnt = 1;
	clk_pll.name = "clk_dpu_pll";
	clk_pll.enable_cnt = 1;

	mode_120hz.timing.framerate = 120;
	mode_120hz.frame_timeout_ms = 25;
	panel.panel_info.current_mode = &mode_120hz;
	panel.panel_info.old_mode = &mode_120hz;

	ctrl_blk0.blk_id = 10;
	sctrl_blk0.blk_id = 20;
	ctrl0.id = 0;
	ctrl0.ctrl_hw.ctrl_blks.ctrl_blk = &ctrl_blk0;
	ctrl0.ctrl_hw.ctrl_blks.sctrl_blk = &sctrl_blk0;
	ctrl0.ctrl_hw.ops.deinit = dsi_hw_ctrl_deinit;
	tmg0.id = 0;

	disp.panel = &panel;
	disp.display_info.dsi_id = 0;
	disp.display_info.is_dual_port = false;
	disp.display_info.ipi_pll_sel = DSI_PIXEL_CLOCK_DPU_PLL;
	disp.display_info.pixel_clk_rate = 26154000UL; /* Exact dijun DT rate */
	disp.port[0].ctrl = &ctrl0;
	disp.port[0].tmg = &tmg0;
	disp.port[0].enabled = true;

	conn.display = &disp;
	conn.cmd_mode = true;
	pmgr.display = &disp;
	pmgr.clk_dsi_sys = &clk_sys;
	pmgr.clk_dpu_pll = &clk_pll;
	pmgr.clk_dpu_pll_enabled = true;
	pmgr.count = 2; /* Nested refcount test */
	g_dsi_power_mgr = &pmgr;
	g_tracked_clk_dsi_sys = &clk_sys;
	g_panel_enable_disp = &disp;

	/* Nested refcount 2 -> 1 must NOT power down */
	EXPECT_TRUE(!dsi_power_put(&conn.base));
	EXPECT_EQ_U32(pmgr.count, 1U);
	EXPECT_EQ_INT(g_ulps_enter_calls, 0);
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);

	for (cycle = 0; cycle < 2; cycle++) {
		int e_ulps, e_cg, e_sr, e_ipi, e_clkoff, e_pdown;
		int e_clkon, e_rate, e_pup;

		reset_mocks();
		g_tracked_clk_dsi_sys = &clk_sys;
		g_panel_enable_disp = &disp;
		sctrl_blk0.regs[PHY_IF_CFG0 >> 2] = 0x1U;
		sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2] = 0U;
		sctrl_blk0.regs[DSI_SRESET_W1C >> 2] = 0U;

		/* Screen-off: refcount 1 -> 0 matches stock 0xe08a4..0xe09a4 */
		EXPECT_TRUE(dsi_power_put(&conn.base));
		EXPECT_EQ_U32(pmgr.count, 0U);
		EXPECT_EQ_INT(clk_sys.enable_cnt, 0);
		EXPECT_EQ_INT(clk_pll.enable_cnt, 0);
		EXPECT_TRUE(g_clk_dsi_sys_on_during_sctrl_write);
		EXPECT_EQ_U32(sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2], 0xffffU);
		EXPECT_EQ_U32(sctrl_blk0.regs[DSI_SRESET_W1C >> 2], 0xffffU);
		EXPECT_EQ_U32(sctrl_blk0.regs[PHY_IF_CFG0 >> 2], 0U);

		e_ulps = find_event_from(EV_ULPS_ENTER, 0);
		e_cg = find_mmio_event_from(EV_MMIO_REG_WRITE, DSI_CLKGATE_W1C, 0xffffU, 0);
		e_sr = find_mmio_event_from(EV_MMIO_REG_WRITE, DSI_SRESET_W1C, 0xffffU, 0);
		e_ipi = find_event_from(EV_IPI_GT_OFF, 0);
		e_clkoff = -1;
		{
			int i;
			for (i = 0; i < g_event_cnt; i++) {
				if (g_events[i].kind == EV_CLK_DISABLE && g_events[i].extra == 0) {
					e_clkoff = i;
					break;
				}
			}
		}
		e_pdown = find_event_from(EV_DSI_HW_POWER_DOWN, 0);
		EXPECT_TRUE(e_ulps >= 0 && e_cg > e_ulps && e_sr > e_cg);
		EXPECT_TRUE(e_ipi > e_sr && e_clkoff > e_ipi && e_pdown > e_clkoff);

		/* Screen-on: refcount 0 -> 1 -> clk_dsi_sys on -> rate 208.9M -> hw_power_up */
		reset_mocks();
		g_tracked_clk_dsi_sys = &clk_sys;
		g_tracked_power_mgr = &pmgr;
		g_panel_enable_disp = &disp;
		disp.initialized = false;
		dsi_power_get(&conn.base);
		EXPECT_EQ_U32(pmgr.count, 1U);
		EXPECT_TRUE(!g_powered_on_seen_during_power_up);
		EXPECT_EQ_INT(clk_sys.enable_cnt, 1);
		EXPECT_EQ_INT(clk_pll.enable_cnt, 1);
		EXPECT_EQ_U32(g_last_backup_div, 0U);
		EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
		EXPECT_EQ_INT(g_dsi_hw_power_up_calls, 1);
		e_clkon = find_event_from(EV_CLK_ENABLE, 0);
		e_rate = find_event_from(EV_CLK_SET_RATE, 0);
		e_pup = find_event_from(EV_DSI_HW_POWER_UP, 0);
		EXPECT_TRUE(e_clkon >= 0 && e_rate > e_clkon && e_pup > e_rate);

		/* __dsi_display_enable runs clean init without redundant stale-UEFI reset */
		sctrl_blk0.regs[DSI_SRESET_W1C >> 2] = 0U;
		EXPECT_EQ_INT(__dsi_display_enable(&disp, true), 0);
		EXPECT_EQ_U32(sctrl_blk0.regs[DSI_SRESET_W1C >> 2], 0U);
		EXPECT_EQ_U32(g_panel_enable_observed_timeout, 25U);
	}
}

/* =========================================================================
 * Suite 6: Early load (t < 30s) seamless continuous display + real
 *          dsi_power_mgr_init() + later screen-off/on
 * ========================================================================= */
static void test_suite_early_load_t_lt_30s_seamless_cont_display(void)
{
	struct platform_device pdev;
	struct dsi_display disp;
	struct dsi_panel panel;
	struct dsi_panel_mode mode_120hz;
	struct dsi_ctrl ctrl0;
	struct dpu_hw_blk ctrl_blk0, sctrl_blk0;
	struct dsi_connector conn;
	struct clk clk_sys, clk_pll;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(1);

	memset(&pdev, 0, sizeof(pdev));
	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));
	memset(&mode_120hz, 0, sizeof(mode_120hz));
	memset(&ctrl0, 0, sizeof(ctrl0));
	memset(&ctrl_blk0, 0, sizeof(ctrl_blk0));
	memset(&sctrl_blk0, 0, sizeof(sctrl_blk0));
	memset(&conn, 0, sizeof(conn));
	memset(&clk_sys, 0, sizeof(clk_sys));
	memset(&clk_pll, 0, sizeof(clk_pll));

	clk_sys.name = "clk_dsi_sys";
	clk_pll.name = "clk_dpu_pll";
	mode_120hz.timing.framerate = 120;
	mode_120hz.frame_timeout_ms = 25;
	panel.panel_info.current_mode = &mode_120hz;
	panel.panel_info.old_mode = &mode_120hz;

	ctrl_blk0.blk_id = 10;
	sctrl_blk0.blk_id = 20;
	ctrl0.id = 0;
	ctrl0.ctrl_hw.ctrl_blks.ctrl_blk = &ctrl_blk0;
	ctrl0.ctrl_hw.ctrl_blks.sctrl_blk = &sctrl_blk0;
	ctrl0.ctrl_hw.ops.deinit = dsi_hw_ctrl_deinit;

	disp.pdev = &pdev;
	disp.panel = &panel;
	disp.display_info.dsi_id = 0;
	disp.display_info.is_dual_port = false;
	disp.display_info.ipi_pll_sel = DSI_PIXEL_CLOCK_DPU_PLL;
	disp.display_info.pixel_clk_rate = 26154000UL;
	disp.port[0].ctrl = &ctrl0;
	disp.port[0].enabled = true;

	conn.display = &disp;
	conn.cmd_mode = true;
	g_mock_devm_clk_sys = &clk_sys;
	g_mock_devm_clk_pll = &clk_pll;
	g_tracked_clk_dsi_sys = &clk_sys;
	g_dsi_power_mgr = NULL;

	/* Real dsi_power_mgr_init() on early load acquires both clocks + tracks clk_dpu_pll_enabled */
	EXPECT_EQ_INT(dsi_power_mgr_init(&disp), 0);
	EXPECT_TRUE(g_dsi_power_mgr != NULL);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 1);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 1);

	/* Early load: is_cont_display_enabled() == true -> dsi_power_get() MUST NOT touch HW */
	EXPECT_TRUE(is_cont_display_enabled());
	dsi_power_get(&conn.base);
	EXPECT_EQ_U32(g_dsi_power_mgr->count, 1U);
	EXPECT_EQ_INT(g_dsi_hw_power_up_calls, 0);
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_SRESET_W1C >> 2], 0U);

	/* First frames complete -> dpu_cont_display_disable() clears cont_display cleanly */
	dpu_cont_display_disable();
	EXPECT_TRUE(!is_cont_display_enabled());
	EXPECT_TRUE(!dpu_cont_display_consume_hw_reset(DPU_CONT_DISPLAY_RESET_DSI_HW));

	/* Later first screen-off -> full stock teardown balances both clocks to 0 */
	EXPECT_TRUE(dsi_power_put(&conn.base));
	EXPECT_EQ_U32(g_dsi_power_mgr->count, 0U);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 0);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 0);
	EXPECT_EQ_INT(g_ulps_enter_calls, 1);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_SRESET_W1C >> 2], 0xffffU);
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 1);

	/* Later screen-on -> full stock cold power-up */
	dsi_power_get(&conn.base);
	EXPECT_EQ_U32(g_dsi_power_mgr->count, 1U);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 1);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 1);
	EXPECT_EQ_INT(g_dsi_hw_power_up_calls, 1);
	EXPECT_EQ_UL(clk_sys.rate, F1_CLK_DSI_SYS_208_M_9);

	kfree(g_dsi_power_mgr);
	g_dsi_power_mgr = NULL;
}

static void idle_enter_under_idle_lock(struct dpu_idle_ctx *ctx)
{
	mutex_lock(&ctx->idle_lock);
	g_idle_lock_depth++;
	dpu_cmd_idle_enter(ctx);
	g_idle_lock_depth--;
	mutex_unlock(&ctx->idle_lock);
}

static void idle_exit_under_idle_lock(struct dpu_idle_ctx *ctx)
{
	mutex_lock(&ctx->idle_lock);
	g_idle_lock_depth++;
	dpu_cmd_idle_exit(ctx);
	g_idle_lock_depth--;
	mutex_unlock(&ctx->idle_lock);
}

/* =========================================================================
 * Suite 7: IDLE_DSI_POWER_OFF (BIT(4)) AB-BA lock-order DAG, enter/exit
 *          ctrl/PHY reinit symmetry, failure fail-closed ULPS/TMG skip,
 *          and dsi_display_ctrl_enable() (DOZE_SUSPEND -> OFF) wait_ready
 * ========================================================================= */
static void test_suite_idle_dsi_power_off_and_doze_suspend_off(void)
{
	struct dpu_idle_ctx idle_ctx;
	struct dpu_kms kms;
	struct dpu_intr_context intr_ctx;
	struct drm_crtc crtc;
	struct dsi_connector conn;
	struct dsi_encoder enc;
	struct dsi_display disp;
	struct dsi_panel panel;
	struct dsi_ctrl ctrl0;
	struct dpu_hw_blk ctrl_blk0, sctrl_blk0;
	struct dsi_tmg tmg0;
	struct dsi_power_mgr pmgr;
	struct clk clk_sys, clk_pll;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(0);

	memset(&idle_ctx, 0, sizeof(idle_ctx));
	memset(&kms, 0, sizeof(kms));
	memset(&intr_ctx, 0, sizeof(intr_ctx));
	memset(&crtc, 0, sizeof(crtc));
	memset(&conn, 0, sizeof(conn));
	memset(&enc, 0, sizeof(enc));
	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));
	memset(&ctrl0, 0, sizeof(ctrl0));
	memset(&ctrl_blk0, 0, sizeof(ctrl_blk0));
	memset(&sctrl_blk0, 0, sizeof(sctrl_blk0));
	memset(&tmg0, 0, sizeof(tmg0));
	memset(&pmgr, 0, sizeof(pmgr));
	memset(&clk_sys, 0, sizeof(clk_sys));
	memset(&clk_pll, 0, sizeof(clk_pll));

	clk_sys.name = "clk_dsi_sys";
	clk_sys.enable_cnt = 1;
	clk_pll.name = "clk_dpu_pll";
	clk_pll.enable_cnt = 1;

	ctrl_blk0.blk_id = 10;
	sctrl_blk0.blk_id = 20;
	sctrl_blk0.regs[PHY_IF_CFG0 >> 2] = 0x1U;
	ctrl0.id = 0;
	ctrl0.ctrl_hw.ctrl_blks.ctrl_blk = &ctrl_blk0;
	ctrl0.ctrl_hw.ctrl_blks.sctrl_blk = &sctrl_blk0;
	ctrl0.ctrl_hw.ops.deinit = dsi_hw_ctrl_deinit;
	tmg0.id = 0;

	disp.panel = &panel;
	disp.initialized = true;
	disp.display_info.dsi_id = 0;
	disp.display_info.is_dual_port = false;
	disp.display_info.ipi_pll_sel = DSI_PIXEL_CLOCK_DPU_PLL;
	disp.display_info.pixel_clk_rate = 26154000UL;
	disp.port[0].ctrl = &ctrl0;
	disp.port[0].tmg = &tmg0;
	disp.port[0].enabled = true;

	enc.display = &disp;
	conn.display = &disp;
	conn.encoder = &enc.base;
	conn.cmd_mode = true;

	pmgr.display = &disp;
	pmgr.clk_dsi_sys = &clk_sys;
	pmgr.clk_dpu_pll = &clk_pll;
	pmgr.clk_dpu_pll_enabled = true;
	pmgr.count = 1;
	g_dsi_power_mgr = &pmgr;
	g_tracked_clk_dsi_sys = &clk_sys;
	g_tracked_power_mgr = &pmgr;

	mutex_init(&idle_ctx.idle_lock);
	idle_ctx.dpu_kms = &kms;
	idle_ctx.intr_ctx = &intr_ctx;
	idle_ctx.conn = &conn.base;
	idle_ctx.crtc = &crtc;
	idle_ctx.idle_policy = IDLE_MIPI_ULPS | IDLE_DSI_POWER_OFF;
	idle_ctx.ulps_status = false;

	/* 7A: Enter IDLE_DSI_POWER_OFF under idle_lock -> MUST NOT call dsi_display_lock()
	 *     (zero AB-BA deadlock), MUST serialize dsi_power_put() teardown + initialized=false
	 *     under leaf lock power_mgr->lock, and MUST leave ulps_status == true. */
	idle_enter_under_idle_lock(&idle_ctx);
	EXPECT_EQ_U32(pmgr.count, 0U);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_TRUE(idle_ctx.ulps_status);
	EXPECT_EQ_INT(g_dsi_display_lock_calls, 0);
	EXPECT_EQ_INT(g_dsi_display_lock_while_idle_lock_held, 0);
	EXPECT_EQ_INT(g_dsi_display_lock_depth, 0);
	EXPECT_EQ_INT(g_ctrl_deinit_seen_power_lock_depth, 1);
	EXPECT_EQ_INT(pmgr.lock.depth, 0);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_SRESET_W1C >> 2], 0xffffU);
	EXPECT_EQ_U32(sctrl_blk0.regs[PHY_IF_CFG0 >> 2], 0U);

	/* 7B: Exit IDLE_DSI_POWER_OFF under idle_lock -> MUST NOT call dsi_display_lock()
	 *     (zero AB-BA deadlock), MUST power on DSI AND reinit DSI ctrl/PHY under
	 *     power_mgr->lock WITHOUT resetting panel, strictly BEFORE tmg_enable & ulps_exit. */
	reset_mocks();
	g_tracked_clk_dsi_sys = &clk_sys;
	g_tracked_power_mgr = &pmgr;
	idle_exit_under_idle_lock(&idle_ctx);
	EXPECT_EQ_U32(pmgr.count, 1U);
	EXPECT_TRUE(disp.initialized);
	EXPECT_TRUE(!idle_ctx.ulps_status);
	EXPECT_TRUE(!g_powered_on_seen_during_power_up);
	EXPECT_EQ_INT(g_dsi_display_lock_calls, 0);
	EXPECT_EQ_INT(g_dsi_display_lock_while_idle_lock_held, 0);
	EXPECT_EQ_INT(g_dsi_display_lock_depth, 0);
	EXPECT_EQ_INT(g_ctrl_reinit_seen_power_lock_depth, 1);
	EXPECT_EQ_INT(pmgr.lock.depth, 0);
	EXPECT_EQ_INT(g_ctrl_hw_init_calls, 1);
	EXPECT_EQ_INT(g_ctrl_hw_wait_ready_calls, 1);
	EXPECT_EQ_INT(g_panel_reset_calls, 0);
	EXPECT_EQ_INT(g_tmg_enable_calls, 1);
	EXPECT_EQ_INT(g_ulps_exit_calls, 1);
	{
		int e_ien = find_event_from(EV_IDLE_POWER_ENABLE, 0);
		int e_pup = find_event_from(EV_DSI_HW_POWER_UP, 0);
		int e_ci = find_event_from(EV_CTRL_HW_INIT, 0);
		int e_wr = find_event_from(EV_CTRL_HW_WAIT_READY, 0);
		int e_te = find_event_from(EV_TMG_ENABLE, 0);
		int e_ue = find_event_from(EV_ULPS_EXIT, 0);
		EXPECT_TRUE(e_ien >= 0 && e_pup > e_ien && e_ci > e_pup &&
			    e_wr > e_ci && e_te > e_wr && e_ue > e_te);
	}

	/* 7C-1: dsi_power_get() failure during idle exit with REAL ulps_status == true ->
	 *       MUST skip tmg_enable & ulps_exit, keep ulps_status == true, zero display_lock. */
	reset_mocks();
	g_tracked_clk_dsi_sys = &clk_sys;
	g_tracked_power_mgr = &pmgr;
	pmgr.count = 0;
	clk_sys.enable_cnt = 0;
	clk_sys.fail_enable = -EIO;
	disp.initialized = false;
	idle_ctx.ulps_status = true;
	idle_exit_under_idle_lock(&idle_ctx);
	EXPECT_EQ_U32(pmgr.count, 0U);
	EXPECT_TRUE(!is_dsi_powered_on());
	EXPECT_TRUE(!g_powered_on_seen_during_power_up);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_ctrl_hw_init_calls, 0);
	EXPECT_EQ_INT(g_tmg_enable_calls, 0);
	EXPECT_EQ_INT(g_ulps_exit_calls, 0);
	EXPECT_TRUE(idle_ctx.ulps_status);
	EXPECT_EQ_INT(g_dsi_display_lock_calls, 0);
	EXPECT_EQ_INT(g_dsi_display_lock_while_idle_lock_held, 0);
	EXPECT_EQ_INT(pmgr.lock.depth, 0);
	EXPECT_TRUE(g_idle_err_logs > 0);
	clk_sys.fail_enable = 0;

	/* 7C-2: dsi_display_ctrl_reinit() failure during idle exit with REAL ulps_status == true ->
	 *       MUST skip tmg_enable & ulps_exit, keep ulps_status == true, zero display_lock. */
	reset_mocks();
	g_tracked_clk_dsi_sys = &clk_sys;
	g_tracked_power_mgr = &pmgr;
	pmgr.count = 0;
	clk_sys.enable_cnt = 0;
	clk_pll.enable_cnt = 0;
	pmgr.clk_dpu_pll_enabled = false;
	disp.initialized = false;
	idle_ctx.ulps_status = true;
	g_mock_ctrl_wait_ready_ret = -ETIMEDOUT;
	idle_exit_under_idle_lock(&idle_ctx);
	EXPECT_EQ_U32(pmgr.count, 1U);
	EXPECT_TRUE(is_dsi_powered_on());
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_ctrl_hw_init_calls, 1);
	EXPECT_EQ_INT(g_ctrl_hw_wait_ready_calls, 1);
	EXPECT_EQ_INT(g_tmg_enable_calls, 0);
	EXPECT_EQ_INT(g_ulps_exit_calls, 0);
	EXPECT_TRUE(idle_ctx.ulps_status);
	EXPECT_EQ_INT(g_dsi_display_lock_calls, 0);
	EXPECT_EQ_INT(g_dsi_display_lock_while_idle_lock_held, 0);
	EXPECT_EQ_INT(pmgr.lock.depth, 0);
	EXPECT_TRUE(g_idle_err_logs > 0);

	/* 7D: dsi_display_ctrl_enable() (DOZE_SUSPEND -> OFF) MUST wait for PHY ready
	 *     before dsi_ctrl_enable() and mark disp.initialized = true */
	reset_mocks();
	disp.initialized = false;
	EXPECT_EQ_INT(dsi_display_ctrl_enable(&disp), 0);
	EXPECT_EQ_INT(g_ctrl_hw_init_calls, 1);
	EXPECT_EQ_INT(g_ctrl_hw_wait_ready_calls, 1);
	EXPECT_EQ_INT(g_ctrl_enable_calls, 1);
	EXPECT_TRUE(disp.initialized);
	{
		int e_ci = find_event_from(EV_CTRL_HW_INIT, 0);
		int e_wr = find_event_from(EV_CTRL_HW_WAIT_READY, 0);
		int e_en = find_event_from(EV_CTRL_ENABLE, 0);
		EXPECT_TRUE(e_ci >= 0 && e_wr > e_ci && e_en > e_wr);
	}
	/* Failure in wait_ready aborts before ctrl_enable and keeps initialized=false */
	reset_mocks();
	disp.initialized = false;
	g_mock_ctrl_wait_ready_ret = -ETIMEDOUT;
	EXPECT_EQ_INT(dsi_display_ctrl_enable(&disp), -ETIMEDOUT);
	EXPECT_EQ_INT(g_ctrl_enable_calls, 0);
	EXPECT_TRUE(!disp.initialized);
}

/* =========================================================================
 * Suite 8: dsi_power.c error rollback, clk_dpu_pll_enabled tracking,
 *          cold-boot dsi_power_mgr_init() unwind, and dsi_power_put() mutex
 * ========================================================================= */
static void test_suite_dsi_power_hardening(void)
{
	struct platform_device pdev;
	struct dsi_display disp;
	struct dsi_ctrl ctrl0;
	struct dpu_hw_blk ctrl_blk0, sctrl_blk0;
	struct dsi_connector conn;
	struct dsi_power_mgr pmgr;
	struct clk clk_sys, clk_pll;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(0);

	memset(&pdev, 0, sizeof(pdev));
	memset(&disp, 0, sizeof(disp));
	memset(&ctrl0, 0, sizeof(ctrl0));
	memset(&ctrl_blk0, 0, sizeof(ctrl_blk0));
	memset(&sctrl_blk0, 0, sizeof(sctrl_blk0));
	memset(&conn, 0, sizeof(conn));
	memset(&pmgr, 0, sizeof(pmgr));
	memset(&clk_sys, 0, sizeof(clk_sys));
	memset(&clk_pll, 0, sizeof(clk_pll));

	clk_sys.name = "clk_dsi_sys";
	clk_pll.name = "clk_dpu_pll";
	ctrl_blk0.blk_id = 10;
	sctrl_blk0.blk_id = 20;
	ctrl0.id = 0;
	ctrl0.ctrl_hw.ctrl_blks.ctrl_blk = &ctrl_blk0;
	ctrl0.ctrl_hw.ctrl_blks.sctrl_blk = &sctrl_blk0;
	ctrl0.ctrl_hw.ops.deinit = dsi_hw_ctrl_deinit;

	disp.pdev = &pdev;
	disp.display_info.dsi_id = 0;
	disp.display_info.is_dual_port = false;
	disp.display_info.ipi_pll_sel = DSI_PIXEL_CLOCK_DPU_PLL;
	disp.display_info.pixel_clk_rate = 26154000UL;
	disp.port[0].ctrl = &ctrl0;
	disp.port[0].enabled = true;

	conn.display = &disp;
	conn.cmd_mode = true;
	pmgr.display = &disp;
	pmgr.clk_dsi_sys = &clk_sys;
	pmgr.clk_dpu_pll = &clk_pll;
	g_dsi_power_mgr = &pmgr;
	g_tracked_clk_dsi_sys = &clk_sys;

	/* 8A: clk_dsi_sys prepare_enable fails in dsi_power_get() -> MUST keep count == 0
	 *     throughout dsi_power_up() (zero 0->1->0 transient window!) so subsequent
	 *     dsi_power_put() does ZERO SCTRL MMIO writes & ZERO unbalanced disables */
	g_tracked_power_mgr = &pmgr;
	clk_sys.fail_enable = -EIO;
	dsi_power_get(&conn.base);
	EXPECT_EQ_U32(pmgr.count, 0U);
	EXPECT_TRUE(!is_dsi_powered_on());
	EXPECT_TRUE(!g_powered_on_seen_during_power_up);
	EXPECT_EQ_INT(pmgr.lock.depth, 0);
	EXPECT_TRUE(!dsi_power_put(&conn.base));
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 0);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 0);
	EXPECT_EQ_U32(sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2], 0U);
	clk_sys.fail_enable = 0;

	/* 8B: Backup IPI clock failure (clk_dpu_pll prepare_enable fails) during dsi_power_get() ->
	 *     subsequent dsi_power_put() MUST NOT call unbalanced clk_disable_unprepare(clk_dpu_pll)! */
	reset_mocks();
	pmgr.count = 0;
	pmgr.clk_dpu_pll_enabled = false;
	clk_sys.enable_cnt = 0;
	clk_pll.enable_cnt = 0;
	clk_pll.fail_enable = -EIO;
	g_tracked_clk_dsi_sys = &clk_sys;
	dsi_power_get(&conn.base);
	EXPECT_EQ_U32(pmgr.count, 1U);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 1);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 0);
	EXPECT_TRUE(dsi_power_put(&conn.base));
	EXPECT_EQ_U32(pmgr.count, 0U);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 0);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 0); /* Fails on unpatched (-1 underflow!) */
	clk_pll.fail_enable = 0;

	/* 8C: Real dsi_power_mgr_init() on cold boot when devm_clk_get("clk_dpu_pll") fails ->
	 *     MUST NOT call unbalanced clk_disable_unprepare(clk_dsi_sys)! */
	reset_mocks();
	reset_cont_display_state(0);
	clk_sys.enable_cnt = 0;
	g_mock_devm_clk_sys = &clk_sys;
	g_mock_devm_clk_pll = NULL; /* causes devm_clk_get("clk_dpu_pll") to return ERR_PTR(-ENOENT) */
	g_dsi_power_mgr = NULL;
	EXPECT_EQ_INT(dsi_power_mgr_init(&disp), -EINVAL);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 0); /* Fails on unpatched (-1 underflow!) */
	EXPECT_TRUE(g_dsi_power_mgr == NULL);

	/* 8D: dsi_power_put() when count == 0 MUST check WARN_ON INSIDE power_mgr->lock */
	reset_mocks();
	pmgr.count = 0;
	pmgr.lock.depth = 0;
	g_dsi_power_mgr = &pmgr;
	g_warn_tracked_mutex = &pmgr.lock;
	EXPECT_TRUE(!dsi_power_put(&conn.base));
	EXPECT_EQ_U32(pmgr.count, 0U);
	EXPECT_EQ_INT(pmgr.lock.depth, 0);
	EXPECT_EQ_INT(g_warn_trigger_count, 1);
	EXPECT_EQ_INT(g_warn_seen_mutex_depth, 1);
}

/* =========================================================================
 * Suite 9: dsi_display_cmd_power_prepare_locked() & __dsi_display_enable()
 *          failure-state consistency (P1-2)
 * ========================================================================= */
static void test_suite_cmd_power_prepare_and_enable_fail_states(void)
{
	struct dsi_display disp;
	struct dsi_panel panel;
	struct dsi_panel_mode mode_120hz;
	struct dsi_ctrl ctrl0;
	struct dpu_hw_blk ctrl_blk0, sctrl_blk0;
	struct dsi_tmg tmg0;
	struct dsi_connector conn;
	struct dsi_power_mgr pmgr;
	struct clk clk_sys, clk_pll;
	struct dsi_cmd_desc cmd_desc;

	g_suites++;
	reset_mocks();
	reset_cont_display_state(0);

	memset(&disp, 0, sizeof(disp));
	memset(&panel, 0, sizeof(panel));
	memset(&mode_120hz, 0, sizeof(mode_120hz));
	memset(&ctrl0, 0, sizeof(ctrl0));
	memset(&ctrl_blk0, 0, sizeof(ctrl_blk0));
	memset(&sctrl_blk0, 0, sizeof(sctrl_blk0));
	memset(&tmg0, 0, sizeof(tmg0));
	memset(&conn, 0, sizeof(conn));
	memset(&pmgr, 0, sizeof(pmgr));
	memset(&clk_sys, 0, sizeof(clk_sys));
	memset(&clk_pll, 0, sizeof(clk_pll));
	memset(&cmd_desc, 0, sizeof(cmd_desc));

	clk_sys.name = "clk_dsi_sys";
	clk_pll.name = "clk_dpu_pll";
	mode_120hz.timing.framerate = 120;
	mode_120hz.frame_timeout_ms = 25;
	panel.panel_info.current_mode = &mode_120hz;
	panel.panel_info.old_mode = &mode_120hz;
	panel.initialized = true;

	ctrl_blk0.blk_id = 10;
	sctrl_blk0.blk_id = 20;
	ctrl0.id = 0;
	ctrl0.ctrl_hw.ctrl_blks.ctrl_blk = &ctrl_blk0;
	ctrl0.ctrl_hw.ctrl_blks.sctrl_blk = &sctrl_blk0;
	ctrl0.ctrl_hw.ops.deinit = dsi_hw_ctrl_deinit;
	tmg0.id = 0;

	disp.panel = &panel;
	disp.connector = &conn.base;
	disp.display_info.dsi_id = 0;
	disp.display_info.is_dual_port = false;
	disp.display_info.ipi_pll_sel = DSI_PIXEL_CLOCK_DPU_PLL;
	disp.display_info.pixel_clk_rate = 26154000UL;
	disp.port[0].ctrl = &ctrl0;
	disp.port[0].tmg = &tmg0;
	disp.port[0].enabled = true;

	conn.display = &disp;
	conn.cmd_mode = true;
	conn.current_power_mode = DPU_POWER_MODE_ON;

	pmgr.display = &disp;
	pmgr.clk_dsi_sys = &clk_sys;
	pmgr.clk_dpu_pll = &clk_pll;
	g_dsi_power_mgr = &pmgr;

	/* 9A: dsi_display_cmd_transfer_locked() when dsi_power_get() fails ->
	 *     dsi_display_cmd_power_prepare_locked() MUST detect !is_dsi_powered_on()
	 *     and return error immediately without touching DPU power or DSI MMIO. */
	reset_mocks();
	g_tracked_clk_dsi_sys = &clk_sys;
	g_tracked_power_mgr = &pmgr;
	pmgr.count = 0;
	disp.initialized = false;
	clk_sys.enable_cnt = 0;
	clk_sys.fail_enable = -EIO;
	EXPECT_EQ_INT(dsi_display_cmd_transfer_locked(&disp, &cmd_desc, 0), -EIO);
	EXPECT_EQ_U32(pmgr.count, 0U);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_dpu_power_get_calls, 0);
	EXPECT_EQ_INT(g_dpu_power_put_calls, 0);
	EXPECT_EQ_INT(g_ctrl_hw_init_calls, 0);
	EXPECT_EQ_INT(g_host_cmd_transfer_calls, 0);
	EXPECT_EQ_INT(g_dsi_hw_power_down_calls, 0);
	clk_sys.fail_enable = 0;

	/* 9B: __dsi_display_enable() when dsi_ctrl_hw_wait_ready() fails ->
	 *     MUST return error and MUST NOT set initialized=true or call panel/tmg init. */
	reset_mocks();
	g_panel_enable_disp = &disp;
	disp.initialized = false;
	g_mock_ctrl_wait_ready_ret = -ETIMEDOUT;
	EXPECT_EQ_INT(__dsi_display_enable(&disp, false), -ETIMEDOUT);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_tmg_hw_init_calls, 0);

	reset_mocks();
	g_panel_enable_disp = &disp;
	disp.initialized = false;
	g_mock_ctrl_wait_ready_ret = -ETIMEDOUT;
	EXPECT_EQ_INT(__dsi_display_enable(&disp, true), -ETIMEDOUT);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_panel_enable_calls, 0);
	EXPECT_EQ_INT(g_tmg_hw_init_calls, 0);
	EXPECT_EQ_INT(g_esd_ctrl_enable_calls, 0);

	/* 9C: __dsi_display_enable() when dsi_display_tmg_init() fails ->
	 *     MUST return error and MUST NOT set initialized=true or enable ESD. */
	reset_mocks();
	g_panel_enable_disp = &disp;
	disp.initialized = false;
	g_mock_tmg_cfg_update_ret = -EINVAL;
	EXPECT_EQ_INT(__dsi_display_enable(&disp, true), -EINVAL);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_esd_ctrl_enable_calls, 0);

	reset_mocks();
	g_panel_enable_disp = &disp;
	disp.initialized = false;
	g_mock_tmg_hw_init_ret = -EIO;
	EXPECT_EQ_INT(__dsi_display_enable(&disp, true), -EIO);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_esd_ctrl_enable_calls, 0);

	/* 9D: dsi_display_cmd_transfer_locked() when dsi_power_get() succeeds but
	 *     __dsi_display_enable(display, false) fails -> MUST unwind DPU P0 + DSI
	 *     power cleanly and skip dsi_host_cmd_transfer(). */
	reset_mocks();
	g_tracked_clk_dsi_sys = &clk_sys;
	g_tracked_power_mgr = &pmgr;
	pmgr.count = 0;
	pmgr.clk_dpu_pll_enabled = false;
	clk_sys.enable_cnt = 0;
	clk_pll.enable_cnt = 0;
	disp.initialized = false;
	g_mock_ctrl_wait_ready_ret = -ETIMEDOUT;
	EXPECT_EQ_INT(dsi_display_cmd_transfer_locked(&disp, &cmd_desc, 0), -ETIMEDOUT);
	EXPECT_EQ_U32(pmgr.count, 0U);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 0);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 0);
	EXPECT_EQ_INT(g_dpu_power_get_calls, 1);
	EXPECT_EQ_INT(g_dpu_power_put_calls, 1);
	EXPECT_EQ_INT(g_host_cmd_transfer_calls, 0);
	EXPECT_TRUE(!disp.initialized);

	/* 9E: dsi_display_cmd_transfer_locked() happy path -> powers on, enables DSI,
	 *     transfers cmd, unprepares and atomically clears initialized=false in put. */
	reset_mocks();
	g_tracked_clk_dsi_sys = &clk_sys;
	g_tracked_power_mgr = &pmgr;
	pmgr.count = 0;
	pmgr.clk_dpu_pll_enabled = false;
	clk_sys.enable_cnt = 0;
	clk_pll.enable_cnt = 0;
	disp.initialized = false;
	EXPECT_EQ_INT(dsi_display_cmd_transfer_locked(&disp, &cmd_desc, 0), 0);
	EXPECT_EQ_U32(pmgr.count, 0U);
	EXPECT_EQ_INT(clk_sys.enable_cnt, 0);
	EXPECT_EQ_INT(clk_pll.enable_cnt, 0);
	EXPECT_EQ_INT(g_dpu_power_get_calls, 1);
	EXPECT_EQ_INT(g_dpu_power_put_calls, 1);
	EXPECT_EQ_INT(g_ctrl_hw_init_calls, 1);
	EXPECT_EQ_INT(g_ctrl_hw_wait_ready_calls, 1);
	EXPECT_EQ_INT(g_host_cmd_transfer_calls, 1);
	EXPECT_TRUE(!disp.initialized);
	EXPECT_EQ_INT(g_ctrl_deinit_seen_power_lock_depth, 1);
}

int main(void)
{
	test_suite_cold_mode_update_and_frame_timeout();
	test_suite_dsi_power_up_and_ipi_rate();
	test_suite_sctrl_phy_reset_and_ctrl_deinit();
	test_suite_degraded_uefi_t_gt_35s_full_lifecycle();
	test_suite_normal_os_screen_off_and_on_cycle();
	test_suite_early_load_t_lt_30s_seamless_cont_display();
	test_suite_idle_dsi_power_off_and_doze_suspend_off();
	test_suite_dsi_power_hardening();
	test_suite_cmd_power_prepare_and_enable_fail_states();

	if (g_failures != 0) {
		fprintf(stderr, "TESTS_FAILED suites=%d assertions=%d failures=%d\n",
			g_suites, g_assertions, g_failures);
		return 1;
	}
	printf("ALL_TESTS_PASS suites=%d assertions=%d\n", g_suites, g_assertions);
	return 0;
}
