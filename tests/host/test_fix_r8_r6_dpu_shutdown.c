// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode concurrency & regression suite for xring-drm.ko:
 *   - P1-3: dpu_pdev_shutdown concurrent 8-thread idempotency, NULL pdev /
 *     NULL drvdata guard, dpu_pdev_probe reset, dpu_pm_suspend shutdown fast-path
 *     (skipping suspend_state backup and DOZE -> DOZE_SUSPEND).
 *   - P2: dp_panel_update_dsc_caps stale dsc_caps zeroing on hotplug failure &
 *     dp_panel_get_caps conservative DSC clear when FEC read fails.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#define TEST_FAIL_EXIT_CODE 42
#define CONFIG_PM_SLEEP 1
#ifndef EPROBE_DEFER
#define EPROBE_DEFER 517
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

static _Atomic int g_failures = 0;
#define EXPECT_TRUE(tag, cond, fmt, ...) do { \
	if (!(cond)) { \
		fprintf(stderr, "[FAIL] %s: " fmt "\n", (tag), ##__VA_ARGS__); \
		atomic_fetch_add(&g_failures, 1); \
	} \
} while (0)

static int count_open_fds(void)
{
	DIR *d = opendir("/proc/self/fd");
	struct dirent *de;
	int cnt = 0;

	if (!d)
		return -1;
	while ((de = readdir(d)) != NULL)
		if (de->d_name[0] != '.')
			cnt++;
	closedir(d);
	return cnt;
}

typedef struct { int counter; } atomic_t;
#define ATOMIC_INIT(i) { (i) }
static inline int atomic_read(const atomic_t *v) { return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST); }
static inline void atomic_set(atomic_t *v, int i) { __atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST); }
static inline int atomic_cmpxchg(atomic_t *v, int oldv, int newv)
{
	int cur = oldv;
	__atomic_compare_exchange_n(&v->counter, &cur, newv, false,
				    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	return cur;
}

#define IS_ERR_OR_NULL(p) (!(p) || ((unsigned long)(p) >= (unsigned long)-4095L))
#define PTR_ERR(p) ((p) ? (long)(p) : -ENOMEM)
#define DMA_BIT_MASK(n) ((n) >= 64 ? ~0ULL : ((1ULL << ((n) & 63)) - 1ULL))

struct list_head { struct list_head *next, *prev; };
static inline void INIT_LIST_HEAD(struct list_head *l) { l->next = l; l->prev = l; }
struct mutex { int dummy; };
static inline void mutex_init(struct mutex *m) { m->dummy = 0; }

enum {
	DPU_POWER_MODE_ON = 0,
	DPU_POWER_MODE_DOZE = 1,
	DPU_POWER_MODE_DOZE_SUSPEND = 2,
	DPU_POWER_MODE_OFF = 3,
};
#define DRM_MODE_CONNECTOR_DSI 16

static _Atomic int g_dpu_warn_cnt = 0;
static _Atomic int g_dpu_err_cnt = 0;
#define DPU_INFO(fmt, ...) ((void)0)
#define DPU_WARN(fmt, ...) do { atomic_fetch_add(&g_dpu_warn_cnt, 1); } while (0)
#define DPU_ERROR(fmt, ...) do { atomic_fetch_add(&g_dpu_err_cnt, 1); } while (0)

struct device { void *drvdata; };
struct platform_device { struct device dev; };
static inline void *dev_get_drvdata(const struct device *d) { return d ? d->drvdata : NULL; }
static inline void dev_set_drvdata(struct device *d, void *p) { if (d) d->drvdata = p; }
static inline void *platform_get_drvdata(const struct platform_device *p) { return p ? p->dev.drvdata : NULL; }

struct drm_modeset_acquire_ctx { int dummy; };
struct drm_atomic_state { struct drm_modeset_acquire_ctx *acquire_ctx; int tag; };
struct drm_mode_object { int id; };
struct drm_crtc_state { bool active; };
struct drm_crtc { struct drm_mode_object base; struct drm_crtc_state *state; int idx; };
struct drm_connector;
struct drm_connector_state { struct drm_crtc *crtc; };
struct drm_connector_funcs {
	int (*atomic_set_property)(struct drm_connector *, struct drm_connector_state *, void *, u32);
};
struct drm_connector {
	int connector_type;
	struct drm_connector_state *state;
	const struct drm_connector_funcs *funcs;
};
struct dsi_connector {
	struct drm_connector base;
	u32 current_power_mode;
	void *power_mode_prop;
};
static inline struct dsi_connector *to_dsi_connector(struct drm_connector *c)
{
	return (struct dsi_connector *)c;
}
struct drm_plane { int dummy; };
struct drm_plane_state { int dummy; };
struct drm_connector_list_iter { struct drm_connector *conn; bool done; };
struct dpu_kms;
struct dpu_kms_funcs {
	int (*init)(struct dpu_kms *);
	void (*deinit)(struct dpu_kms *);
};
struct dpu_kms {
	const struct dpu_kms_funcs *funcs;
	void *power_mgr;
	struct drm_atomic_state *suspend_state;
	u32 dsi_pm_mode_backup;
	bool deinited;
};
struct drm_mode_config { int num_crtc; };
struct drm_device {
	struct device *dev;
	struct drm_mode_config mode_config;
	struct drm_connector *only_conn;
};
struct dpu_drm_device {
	struct drm_device drm_dev;
	struct list_head event_list;
	struct mutex event_list_lock;
	struct dpu_kms *dpu_kms;
	bool freed_by_put;
};
static inline struct dpu_drm_device *to_dpu_drm_dev(struct drm_device *d)
{
	return (struct dpu_drm_device *)d;
}

static _Atomic int g_dup_state_cnt = 0;
static _Atomic int g_commit_cnt = 0;
static _Atomic int g_power_suspend_cnt = 0;
static _Atomic int g_set_prop_cnt = 0;
static _Atomic u32 g_last_prop_val = 0;
static _Atomic int g_state_put_cnt = 0;
static _Atomic int g_modeset_lock_depth = 0;
static _Atomic int g_conn_iter_depth = 0;
static _Atomic int g_kms_obj_init_ret = 0;
static _Atomic int g_kms_funcs_init_ret = 0;
static _Atomic int g_comp_bind_ret = 0;
static _Atomic int g_drm_dev_put_cnt = 0;
static _Atomic int g_kms_deinit_cnt = 0;
static _Atomic int g_kms_obj_deinit_cnt = 0;
static _Atomic int g_suspend_on_stale_kms = 0;
static struct dpu_drm_device *g_last_alloc_ddev = NULL;
static struct drm_crtc_state g_new_crtc_state;
static struct drm_connector_state g_new_conn_state;
static struct drm_atomic_state g_dup_state = { .tag = 1 };
static struct drm_atomic_state g_alloc_state = { .tag = 2 };

static int dpu_drm_drv = 0;
static void drm_kms_helper_poll_disable(struct drm_device *d) { (void)d; }
static void drm_kms_helper_poll_init(struct drm_device *d) { (void)d; }
static void drm_kms_helper_poll_fini(struct drm_device *d) { (void)d; }
static void dpu_idle_enable_ctrl(bool en) { (void)en; }
#define DRM_MODESET_LOCK_ALL_BEGIN(d, c, f, r) do { \
	(void)(d); (void)(c); (void)(f); (r) = 0; \
	atomic_fetch_add(&g_modeset_lock_depth, 1); \
} while (0)
#define DRM_MODESET_LOCK_ALL_END(d, c, r) do { \
	(void)(d); (void)(c); (void)(r); \
	atomic_fetch_sub(&g_modeset_lock_depth, 1); \
} while (0)
static bool is_cont_display_enabled(void) { return false; }
static void dpu_cont_display_res_force_release(void *p) { (void)p; }
static int mock_kms_init(struct dpu_kms *k)
{
	(void)k;
	return atomic_load(&g_kms_funcs_init_ret);
}
static void mock_kms_deinit(struct dpu_kms *k)
{
	if (k)
		k->deinited = true;
	atomic_fetch_add(&g_kms_deinit_cnt, 1);
}
static const struct dpu_kms_funcs g_mock_kms_funcs = {
	.init = mock_kms_init,
	.deinit = mock_kms_deinit,
};
static struct dpu_drm_device *mock_devm_drm_dev_alloc(struct device *dev)
{
	struct dpu_drm_device *dd = calloc(1, sizeof(*dd));
	if (dd) {
		dd->drm_dev.dev = dev;
		dd->drm_dev.mode_config.num_crtc = 1;
	}
	g_last_alloc_ddev = dd;
	return dd;
}
#define devm_drm_dev_alloc(dev, drv, type, member) ((void)(drv), mock_devm_drm_dev_alloc(dev))
static void dpu_drm_mode_config_init(struct drm_device *d) { (void)d; }
static void drm_mode_config_reset(struct drm_device *d) { (void)d; }
static void drm_mode_config_cleanup(struct drm_device *d) { (void)d; }
static int dpu_kms_obj_init(struct drm_device *d)
{
	struct dpu_drm_device *dd = to_dpu_drm_dev(d);
	int r = atomic_load(&g_kms_obj_init_ret);
	if (r != 0)
		return r;
	dd->dpu_kms = calloc(1, sizeof(*dd->dpu_kms));
	dd->dpu_kms->funcs = &g_mock_kms_funcs;
	return 0;
}
static void dpu_kms_obj_deinit(struct drm_device *d)
{
	struct dpu_drm_device *dd = to_dpu_drm_dev(d);
	if (dd && dd->dpu_kms)
		dd->dpu_kms->deinited = true;
	atomic_fetch_add(&g_kms_obj_deinit_cnt, 1);
}
static int component_bind_all(struct device *d, void *m) { (void)d; (void)m; return atomic_load(&g_comp_bind_ret); }
static void component_unbind_all(struct device *d, void *m) { (void)d; (void)m; }
static int drm_vblank_init(struct drm_device *d, unsigned int n) { (void)d; (void)n; return 0; }
static int drm_dev_register(struct drm_device *d, unsigned long f) { (void)d; (void)f; return 0; }
static void drm_dev_unregister(struct drm_device *d) { (void)d; }
static void drm_dev_put(struct drm_device *d)
{
	struct dpu_drm_device *dd = to_dpu_drm_dev(d);
	if (dd)
		dd->freed_by_put = true;
	atomic_fetch_add(&g_drm_dev_put_cnt, 1);
}
static int dpu_idle_ctx_init(struct dpu_kms *k) { (void)k; return 0; }
static void dpu_idle_ctx_deinit(void) {}
static int dpu_cont_display_init(struct drm_device *d) { (void)d; return 0; }
static int dpu_exception_dbg_ctx_init(struct dpu_kms *k) { (void)k; return 0; }
static void dpu_exception_dbg_ctx_deinit(struct dpu_kms *k) { (void)k; }
static void device_init_wakeup(struct device *d, bool en) { (void)d; (void)en; }
static struct drm_atomic_state *drm_atomic_helper_duplicate_state(struct drm_device *d, struct drm_modeset_acquire_ctx *c)
{
	(void)d; (void)c;
	atomic_fetch_add(&g_dup_state_cnt, 1);
	return &g_dup_state;
}
static struct drm_atomic_state *drm_atomic_state_alloc(struct drm_device *d) { (void)d; return &g_alloc_state; }
static void drm_atomic_state_put(struct drm_atomic_state *s) { (void)s; atomic_fetch_add(&g_state_put_cnt, 1); }
static void drm_connector_list_iter_begin(struct drm_device *d, struct drm_connector_list_iter *it)
{
	atomic_fetch_add(&g_conn_iter_depth, 1);
	it->conn = d->only_conn;
	it->done = false;
}
static void drm_connector_list_iter_end(struct drm_connector_list_iter *it)
{
	(void)it;
	atomic_fetch_sub(&g_conn_iter_depth, 1);
}
#define drm_for_each_connector_iter(c, it) \
	for ((c) = (it)->conn; (c) && !(it)->done; (it)->done = true)
static struct drm_crtc_state *drm_atomic_get_crtc_state(struct drm_atomic_state *s, struct drm_crtc *c)
{
	(void)s; (void)c;
	g_new_crtc_state.active = true;
	return &g_new_crtc_state;
}
static struct drm_connector_state *drm_atomic_get_connector_state(struct drm_atomic_state *s, struct drm_connector *c)
{
	(void)s; (void)c;
	return &g_new_conn_state;
}
static int drm_atomic_add_affected_planes(struct drm_atomic_state *s, struct drm_crtc *c) { (void)s; (void)c; return 0; }
static int drm_atomic_set_crtc_for_connector(struct drm_connector_state *s, struct drm_crtc *c) { s->crtc = c; return 0; }
static int drm_atomic_set_mode_for_crtc(struct drm_crtc_state *s, void *m) { (void)s; (void)m; return 0; }
static int drm_crtc_index(struct drm_crtc *c) { return c->idx; }
#define for_each_new_plane_in_state(s, p, ps, i) \
	for ((i) = 0, (p) = NULL, (ps) = NULL; (void)(s), (i) < 0; (i)++)
static int drm_atomic_set_crtc_for_plane(struct drm_plane_state *ps, void *c) { (void)ps; (void)c; return 0; }
static void drm_atomic_set_fb_for_plane(struct drm_plane_state *ps, void *fb) { (void)ps; (void)fb; }
static int drm_atomic_commit(struct drm_atomic_state *s)
{
	(void)s;
	atomic_fetch_add(&g_commit_cnt, 1);
	usleep(500); /* widen concurrency window for TSan */
	return 0;
}
static void dpu_power_suspend(void) { atomic_fetch_add(&g_power_suspend_cnt, 1); }
static int dma_coerce_mask_and_coherent(struct device *d, u64 m) { (void)d; (void)m; return 0; }
static int dpu_drm_components_add(struct device *d) { (void)d; return 0; }

static int mock_set_prop(struct drm_connector *c, struct drm_connector_state *s, void *p, u32 v)
{
	(void)c; (void)s; (void)p;
	atomic_fetch_add(&g_set_prop_cnt, 1);
	atomic_store(&g_last_prop_val, v);
	return 0;
}

#ifndef DP_ONLY
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "dpu_shutdown_extracted.inc"
#pragma GCC diagnostic pop
#endif

/* ---- DP panel caps stubs ---- */
#define DP_DPCD_REV 0
#define DP_MAX_LINK_RATE 1
#define DP_RECEIVER_CAP_SIZE 15
#define DP_LTTPR_COMMON_CAP_SIZE 8
#define DP_FEC_CAPABILITY 0x090
#define DP_DSC_SUPPORT 0x060
#define DP_DSC_REV 0x061
#define DP_DSC_RC_BUF_BLK_SIZE 0x062
#define DP_DSC_RC_BUF_SIZE 0x063
#define DP_DSC_MAX_SLICE_WIDTH 0x068
#define DP_DSC_DEC_COLOR_FORMAT_CAP 0x069
#define DP_DSC_PEAK_THROUGHPUT 0x06b
#define DP_DSC_BLK_PREDICTION_SUPPORT 0x06c
#define DP_DSC_DECOMPRESSION_IS_SUPPORTED 0x01
#define DP_DSC_BLK_PREDICTION_IS_SUPPORTED 0x01
#define DP_DSC_SLICE_WIDTH_MULTIPLIER 320
#define DP_DSC_RGB 0x01
#define DP_DSC_THROUGHPUT_MODE_0_MASK 0x0f
#define SINK_DSC_CAP_SIZE 16
#define DP_DPRX_FEATURE_ENUMERATION_LIST 0x2210
#define DP_VSC_EXT_CEA_SDP_SUPPORTED (1U << 3)
#define DP_VSC_EXT_CEA_SDP_CHAINING_SUPPORTED (1U << 4)
#define DP_MAX_EXT_SDP_COUNT 4
#define DP_SDP_PAYLOAD_SIZE 32
#define GET_BITS_VAL(v, s, w) (((v) >> (s)) & ((1U << (w)) - 1U))

static const u16 DSC_THROUGHPUT_TABLE[] = {
	0, 340, 400, 450, 500, 550, 600, 650, 700, 750, 800, 850, 900, 950, 1000, 170
};
struct drm_dp_aux { int dummy; };
struct dp_aux { struct drm_dp_aux base; };
struct edid { u8 extensions; };
struct dsc_caps_sink {
	bool dsc_supported;
	u8 dsc_version_minor;
	u8 dsc_version_major;
	u8 block_predication_supported;
	u32 max_slice_width;
	u8 rgb_supported;
	u32 rate_buffer_size_kbytes;
	u32 max_line_buffer_depth;
	u8 slice_counts[8];
	u8 slice_counts_size;
	u8 bpcs[8];
	u8 bpcs_size;
	u32 throughput_0_MP;
};
struct dp_link_caps_sink {
	u8 max_lane_count;
	u8 max_link_rate;
	bool fec_supported;
	bool ssc_supported;
	bool tps3_supported;
	bool tps4_supported;
	bool enhance_frame_supported;
};
struct dp_hdr_caps_sink {
	bool caps_valid;
	u8 hdr10_plus_metadata_version;
	bool hdr10_plus_supported;
	u8 hdr_spatial_dap_metadata_version;
	bool hdr_spatial_dap_supported;
	u32 max_metadata_size;
};
struct dp_panel_caps {
	u8 dpcd_version;
	struct dsc_caps_sink dsc_caps;
	struct dp_link_caps_sink link_caps;
	struct dp_hdr_caps_sink hdr_caps;
	u8 max_ext_sdp_cnt;
};
struct dp_panel {
	struct dp_aux *aux;
	struct edid *edid;
	u8 dpcd_caps[DP_RECEIVER_CAP_SIZE];
	u8 lttpr_common_dpcd[DP_LTTPR_COMMON_CAP_SIZE];
	u8 fec_dpcd;
	u8 dsc_dpcd[SINK_DSC_CAP_SIZE];
	struct dp_panel_caps sink_caps;
};

static ssize_t g_fec_ret = 1, g_dsc_ret = SINK_DSC_CAP_SIZE, g_dprx_ret = 1;
static u8 g_fec_val = 1, g_dsc_val[SINK_DSC_CAP_SIZE], g_dprx_val = 0x18;
static int g_dp_warn_cnt = 0;
static struct edid g_edid = { 0 };
#define DP_ERROR(fmt, ...) ((void)0)
#define DP_WARN(fmt, ...) do { g_dp_warn_cnt++; } while (0)
#define DP_INFO(fmt, ...) ((void)0)
static int dp_panel_get_edid(struct dp_panel *p, struct drm_connector *c) { (void)c; p->edid = &g_edid; return 0; }
static int drm_dp_read_dpcd_caps(struct drm_dp_aux *a, u8 d[DP_RECEIVER_CAP_SIZE])
{
	(void)a; memset(d, 0, DP_RECEIVER_CAP_SIZE); d[0] = 0x14; d[1] = 0x1e; return 0;
}
static int drm_dp_read_lttpr_common_caps(struct drm_dp_aux *a, const u8 *d, u8 *l) { (void)a; (void)d; (void)l; return 0; }
static ssize_t drm_dp_dpcd_readb(struct drm_dp_aux *a, unsigned int off, u8 *vp)
{
	(void)a;
	if (off == DP_FEC_CAPABILITY) { if (g_fec_ret >= 1) *vp = g_fec_val; return g_fec_ret; }
	if (off == DP_DPRX_FEATURE_ENUMERATION_LIST) { if (g_dprx_ret >= 1) *vp = g_dprx_val; return g_dprx_ret; }
	return -EIO;
}
static ssize_t drm_dp_dpcd_read(struct drm_dp_aux *a, unsigned int off, void *b, size_t sz)
{
	(void)a; (void)off;
	if (g_dsc_ret > 0) memcpy(b, g_dsc_val, (size_t)g_dsc_ret < sz ? (size_t)g_dsc_ret : sz);
	return g_dsc_ret;
}
static u32 drm_dp_dsc_sink_line_buf_depth(const u8 *d) { (void)d; return 13; }
static u8 dp_panel_sink_supported_slice_counts(const u8 *d, u8 *o) { (void)d; o[0] = 4; return 1; }
static u8 drm_dp_dsc_sink_supported_input_bpcs(const u8 *d, u8 *o) { (void)d; o[0] = 10; return 1; }
static u8 drm_dp_max_lane_count(const u8 *d) { (void)d; return 4; }
static u8 dp_link_rate_to_dptx_code(u8 r) { return r; }
static bool drm_dp_sink_supports_fec(u8 v) { return (v & 1U) != 0; }
static bool drm_dp_max_downspread(const u8 *d) { (void)d; return false; }
static bool drm_dp_tps3_supported(const u8 *d) { (void)d; return true; }
static bool drm_dp_tps4_supported(const u8 *d) { (void)d; return true; }
static bool drm_dp_enhanced_frame_cap(const u8 *d) { (void)d; return true; }
static void dp_panel_parse_edid_cta(struct dp_panel *p) { (void)p; }
static void dp_panel_dump_dsc_caps(struct dp_panel *p) { (void)p; }
static void dp_panel_dump_hdr_caps(struct dp_panel *p, u8 f) { (void)p; (void)f; }
static void dp_connector_update_hdr_caps_property(struct drm_connector *c) { (void)c; }

#include "dp_panel_extracted.inc"

#ifndef DP_ONLY
struct sd_arg {
	struct platform_device *pdev;
	pthread_barrier_t *bar;
};

static void *sd_worker(void *p)
{
	struct sd_arg *a = (struct sd_arg *)p;
	pthread_barrier_wait(a->bar);
	dpu_pdev_shutdown(a->pdev);
	return NULL;
}

static void reset_dpu_counters(void)
{
	atomic_store(&g_dpu_warn_cnt, 0);
	atomic_store(&g_dpu_err_cnt, 0);
	atomic_store(&g_dup_state_cnt, 0);
	atomic_store(&g_commit_cnt, 0);
	atomic_store(&g_power_suspend_cnt, 0);
	atomic_store(&g_set_prop_cnt, 0);
	atomic_store(&g_last_prop_val, 0);
	atomic_store(&g_state_put_cnt, 0);
	atomic_store(&g_modeset_lock_depth, 0);
	atomic_store(&g_conn_iter_depth, 0);
	atomic_store(&g_kms_obj_init_ret, 0);
	atomic_store(&g_kms_funcs_init_ret, 0);
	atomic_store(&g_comp_bind_ret, 0);
	atomic_store(&g_drm_dev_put_cnt, 0);
	atomic_store(&g_kms_deinit_cnt, 0);
	atomic_store(&g_kms_obj_deinit_cnt, 0);
	atomic_store(&g_suspend_on_stale_kms, 0);
}

static void test_dpu_shutdown(void)
{
	struct drm_crtc_state cs = { .active = true };
	struct drm_crtc crtc = { .base = { .id = 10 }, .state = &cs, .idx = 0 };
	struct drm_connector_state cons = { .crtc = &crtc };
	static const struct drm_connector_funcs cfuncs = { .atomic_set_property = mock_set_prop };
	struct dsi_connector dsi = {
		.base = { .connector_type = DRM_MODE_CONNECTOR_DSI, .state = &cons, .funcs = &cfuncs },
		.current_power_mode = DPU_POWER_MODE_DOZE,
	};
	struct dpu_kms kms = { 0 };
	struct dpu_drm_device ddev = { .drm_dev = { .only_conn = &dsi.base }, .dpu_kms = &kms };
	struct platform_device pdev = { .dev = { .drvdata = NULL } };

	/* 1. NULL pdev & NULL drvdata */
	reset_dpu_counters();
	dpu_pdev_probe(&pdev);
	dpu_pdev_shutdown(NULL);
	dpu_pdev_shutdown(&pdev);
	EXPECT_TRUE("P13_NULL_GUARDS",
		    atomic_read(&dpu_platform_shutdown_done) == 0 &&
		    atomic_load(&g_power_suspend_cnt) == 0 &&
		    atomic_load(&g_dpu_warn_cnt) == 1,
		    "done=%d susp=%d warn=%d",
		    atomic_read(&dpu_platform_shutdown_done),
		    atomic_load(&g_power_suspend_cnt),
		    atomic_load(&g_dpu_warn_cnt));

	pdev.dev.drvdata = &ddev.drm_dev;

	/* 2. Normal suspend (not shutdown) in DOZE backs up state & switches to DOZE_SUSPEND */
	reset_dpu_counters();
	EXPECT_TRUE("P13_NORMAL_SUSPEND",
		    dpu_pm_suspend(&pdev.dev) == 0 &&
		    atomic_load(&g_dup_state_cnt) == 1 &&
		    atomic_load(&g_set_prop_cnt) == 1 &&
		    atomic_load(&g_last_prop_val) == DPU_POWER_MODE_DOZE_SUSPEND &&
		    atomic_load(&g_power_suspend_cnt) == 1,
		    "dup=%d prop=%d val=%u susp=%d",
		    atomic_load(&g_dup_state_cnt), atomic_load(&g_set_prop_cnt),
		    atomic_load(&g_last_prop_val), atomic_load(&g_power_suspend_cnt));
	EXPECT_TRUE("P13_NORMAL_SUSPEND_LOCKS_BALANCED",
		    atomic_load(&g_modeset_lock_depth) == 0 &&
		    atomic_load(&g_conn_iter_depth) == 0,
		    "ms=%d iter=%d", atomic_load(&g_modeset_lock_depth),
		    atomic_load(&g_conn_iter_depth));

	/* 3. 20 rounds of 8-thread concurrent shutdown idempotency (with probe reset) */
	for (int r = 0; r < 20; r++) {
		reset_dpu_counters();
		dpu_pdev_probe(&pdev);
		pthread_barrier_t bar;
		pthread_barrier_init(&bar, NULL, 8);
		pthread_t th[8];
		struct sd_arg args[8];
		for (int i = 0; i < 8; i++) {
			args[i] = (struct sd_arg){ .pdev = &pdev, .bar = &bar };
			pthread_create(&th[i], NULL, sd_worker, &args[i]);
		}
		for (int i = 0; i < 8; i++)
			pthread_join(th[i], NULL);
		pthread_barrier_destroy(&bar);
		EXPECT_TRUE("P13_CONCURRENT_SHUTDOWN_ONCE",
			    atomic_read(&dpu_platform_shutdown_done) == 1 &&
			    atomic_load(&g_power_suspend_cnt) == 1 &&
			    atomic_load(&g_commit_cnt) == 1 &&
			    atomic_load(&g_dup_state_cnt) == 0 &&
			    atomic_load(&g_set_prop_cnt) == 0 &&
			    !g_new_crtc_state.active,
			    "r=%d done=%d susp=%d com=%d dup=%d prop=%d",
			    r, atomic_read(&dpu_platform_shutdown_done),
			    atomic_load(&g_power_suspend_cnt), atomic_load(&g_commit_cnt),
			    atomic_load(&g_dup_state_cnt), atomic_load(&g_set_prop_cnt));
		EXPECT_TRUE("P13_SHUTDOWN_LOCKS_BALANCED",
			    atomic_load(&g_modeset_lock_depth) == 0 &&
			    atomic_load(&g_conn_iter_depth) == 0,
			    "r=%d ms=%d iter=%d", r, atomic_load(&g_modeset_lock_depth),
			    atomic_load(&g_conn_iter_depth));
	}
}

static void free_last_ddev(void)
{
	if (g_last_alloc_ddev) {
		free(g_last_alloc_ddev->dpu_kms);
		free(g_last_alloc_ddev);
		g_last_alloc_ddev = NULL;
	}
}

static void test_dpu_bind_unbind_drvdata(void)
{
	struct platform_device pdev;

	/* 1. dpu_drm_bind fails at dpu_kms_obj_init (line 1305) -> drvdata must be NULL */
	memset(&pdev, 0, sizeof(pdev));
	reset_dpu_counters();
	dpu_pdev_probe(&pdev);
	atomic_store(&g_kms_obj_init_ret, -ENOMEM);
	int r1 = dpu_drm_bind(&pdev.dev);
	void *dd1 = platform_get_drvdata(&pdev);
	/* Keep ddev alive until after check; do not call dpu_pm_suspend on NULL dpu_kms if stale */
	if (dd1 == NULL)
		dpu_pdev_shutdown(&pdev);
	EXPECT_TRUE("P13_BIND_KMS_INIT_FAIL_CLEARS_DRVDATA",
		    r1 == -ENOMEM && dd1 == NULL &&
		    atomic_load(&g_power_suspend_cnt) == 0 &&
		    atomic_read(&dpu_platform_shutdown_done) == 0,
		    "r1=%d drvdata=%p susp=%d", r1, dd1, atomic_load(&g_power_suspend_cnt));
	free_last_ddev();

	/* 2. dpu_drm_bind fails at dpu_kms->funcs->init (kms_fail line 1380) -> drvdata NULL */
	memset(&pdev, 0, sizeof(pdev));
	reset_dpu_counters();
	dpu_pdev_probe(&pdev);
	atomic_store(&g_kms_funcs_init_ret, -EIO);
	int r2 = dpu_drm_bind(&pdev.dev);
	void *dd2 = platform_get_drvdata(&pdev);
	dpu_pdev_shutdown(&pdev);
	EXPECT_TRUE("P13_BIND_FUNCS_INIT_FAIL_CLEARS_DRVDATA",
		    r2 == -EIO && dd2 == NULL &&
		    atomic_load(&g_kms_deinit_cnt) == 1 &&
		    atomic_load(&g_power_suspend_cnt) == 0,
		    "r2=%d drvdata=%p susp=%d", r2, dd2, atomic_load(&g_power_suspend_cnt));
	free_last_ddev();

	/* 3. dpu_drm_bind succeeds, then component_bind_all fail path -> drvdata NULL */
	memset(&pdev, 0, sizeof(pdev));
	reset_dpu_counters();
	dpu_pdev_probe(&pdev);
	atomic_store(&g_comp_bind_ret, -EPROBE_DEFER);
	int r3 = dpu_drm_bind(&pdev.dev);
	void *dd3 = platform_get_drvdata(&pdev);
	dpu_pdev_shutdown(&pdev);
	EXPECT_TRUE("P13_BIND_COMP_FAIL_CLEARS_DRVDATA",
		    r3 == -EPROBE_DEFER && dd3 == NULL &&
		    atomic_load(&g_power_suspend_cnt) == 0,
		    "r3=%d drvdata=%p susp=%d", r3, dd3, atomic_load(&g_power_suspend_cnt));
	free_last_ddev();

	/* 4. dpu_drm_bind succeeds -> dpu_drm_unbind -> drvdata NULL -> shutdown skips suspend */
	memset(&pdev, 0, sizeof(pdev));
	reset_dpu_counters();
	dpu_pdev_probe(&pdev);
	int r4 = dpu_drm_bind(&pdev.dev);
	void *dd4_bound = platform_get_drvdata(&pdev);
	dpu_drm_unbind(&pdev.dev);
	void *dd4_after = platform_get_drvdata(&pdev);
	dpu_pdev_shutdown(&pdev);
	EXPECT_TRUE("P13_UNBIND_CLEARS_DRVDATA",
		    r4 == 0 && dd4_bound != NULL && dd4_after == NULL &&
		    atomic_load(&g_kms_obj_deinit_cnt) == 1 &&
		    atomic_load(&g_power_suspend_cnt) == 0 &&
		    atomic_read(&dpu_platform_shutdown_done) == 0,
		    "r4=%d bound=%p after=%p susp=%d", r4, dd4_bound, dd4_after,
		    atomic_load(&g_power_suspend_cnt));
	free_last_ddev();
}
#endif

static bool is_all_zero(const void *p, size_t n)
{
	const u8 *b = (const u8 *)p;
	for (size_t i = 0; i < n; i++)
		if (b[i] != 0)
			return false;
	return true;
}

static void test_dp_stale_dsc_and_fec(void)
{
	struct dp_aux aux = { 0 };
	struct drm_connector conn = { 0 };
	struct dp_panel p;
	memset(&p, 0, sizeof(p));
	p.aux = &aux;

	/* Plug 1: full DSC + FEC sink */
	memset(g_dsc_val, 0, sizeof(g_dsc_val));
	g_dsc_val[0] = DP_DSC_DECOMPRESSION_IS_SUPPORTED;
	g_dsc_val[1] = 0x12;
	g_dsc_val[2] = 0x01;
	g_dsc_val[3] = 0x10;
	g_dsc_val[8] = 0x08;
	g_dsc_val[9] = DP_DSC_RGB;
	g_dsc_val[11] = 0x03;
	g_dsc_val[12] = DP_DSC_BLK_PREDICTION_IS_SUPPORTED;
	g_fec_ret = 1; g_fec_val = 1; g_dsc_ret = SINK_DSC_CAP_SIZE; g_dp_warn_cnt = 0;
	EXPECT_TRUE("P2_DP_PLUG1_OK",
		    dp_panel_get_caps(&p, &conn) == 0 &&
		    p.sink_caps.dsc_caps.dsc_supported &&
		    p.sink_caps.dsc_caps.max_slice_width > 0 &&
		    p.sink_caps.dsc_caps.slice_counts_size == 1,
		    "dsc=%d w=%u sc=%u", p.sink_caps.dsc_caps.dsc_supported,
		    p.sink_caps.dsc_caps.max_slice_width, p.sink_caps.dsc_caps.slice_counts_size);

	/* Plug 2: DSC read fails -> ENTIRE dsc_caps struct zeroed (no hotplug stale fields!) */
	g_dsc_ret = -EIO; g_dp_warn_cnt = 0;
	EXPECT_TRUE("P2_DP_PLUG2_STALE_DSC_WIPED",
		    dp_panel_get_caps(&p, &conn) == 0 &&
		    is_all_zero(&p.sink_caps.dsc_caps, sizeof(p.sink_caps.dsc_caps)) &&
		    is_all_zero(p.dsc_dpcd, SINK_DSC_CAP_SIZE) && g_dp_warn_cnt == 1,
		    "dsc=%d w=%u sc=%u warn=%d", p.sink_caps.dsc_caps.dsc_supported,
		    p.sink_caps.dsc_caps.max_slice_width, p.sink_caps.dsc_caps.slice_counts_size,
		    g_dp_warn_cnt);

	/* Plug 3: re-enable DSC, then FEC fails while DSC succeeds -> DSC conservatively wiped */
	g_dsc_ret = SINK_DSC_CAP_SIZE; g_fec_ret = 1;
	dp_panel_get_caps(&p, &conn);
	g_fec_ret = -EIO; g_dp_warn_cnt = 0;
	EXPECT_TRUE("P2_DP_FEC_FAIL_CLEARS_DSC",
		    dp_panel_get_caps(&p, &conn) == 0 &&
		    !p.sink_caps.link_caps.fec_supported &&
		    is_all_zero(p.dsc_dpcd, SINK_DSC_CAP_SIZE) &&
		    is_all_zero(&p.sink_caps.dsc_caps, sizeof(p.sink_caps.dsc_caps)) &&
		    g_dp_warn_cnt == 1,
		    "fec=%d dsc=%d warn=%d", p.sink_caps.link_caps.fec_supported,
		    p.sink_caps.dsc_caps.dsc_supported, g_dp_warn_cnt);
}

int main(int argc, char **argv)
{
	const char *only = (argc >= 3 && strcmp(argv[1], "--only") == 0) ? argv[2] : NULL;
	int fd_before = count_open_fds();
#ifndef DP_ONLY
	if (!only || strcmp(only, "shutdown") == 0)
		test_dpu_shutdown();
	if (!only || strcmp(only, "p13_drvdata") == 0)
		test_dpu_bind_unbind_drvdata();
#endif
	if (!only || strcmp(only, "dp") == 0)
		test_dp_stale_dsc_and_fec();
	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "before=%d after=%d", fd_before, fd_after);
	int fails = atomic_load(&g_failures);
	if (fails > 0) {
		printf("R8_R6_DPU_SHUTDOWN_FAILED failures=%d\n", fails);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("R8_R6_DPU_SHUTDOWN_SUITE_PASS fd_delta=0\n");
	return 0;
}
