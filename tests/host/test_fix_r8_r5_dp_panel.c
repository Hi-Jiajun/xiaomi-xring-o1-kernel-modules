// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode host test suite for dp_panel_get_caps() optional extended
 * DPCD degradation (xring-drm.ko).
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

static int g_failures = 0;
#define EXPECT_TRUE(tag, cond, fmt, ...) do { \
	if (!(cond)) { \
		fprintf(stderr, "[FAIL] %s: " fmt "\n", (tag), ##__VA_ARGS__); \
		g_failures++; \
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
		if (de->d_name[0] != '.') cnt++;
	closedir(d);
	return cnt;
}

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
struct drm_connector { int id; };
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

static int g_edid_ret = 0;
static int g_dpcd_ret = 0;
static int g_lttpr_ret = 0;
static ssize_t g_fec_ret = 1;
static u8 g_fec_val = 0x1;
static ssize_t g_dsc_ret = SINK_DSC_CAP_SIZE;
static u8 g_dsc_val[SINK_DSC_CAP_SIZE];
static ssize_t g_dprx_ret = 1;
static u8 g_dprx_val = DP_VSC_EXT_CEA_SDP_SUPPORTED | DP_VSC_EXT_CEA_SDP_CHAINING_SUPPORTED;
static int g_warn_cnt = 0;
static int g_err_cnt = 0;
static int g_hdr_prop_calls = 0;
static struct edid g_edid = { .extensions = 0 };

#define DP_ERROR(fmt, ...) do { g_err_cnt++; (void)(fmt); } while (0)
#define DP_WARN(fmt, ...) do { g_warn_cnt++; (void)(fmt); } while (0)
#define DP_INFO(fmt, ...) do { (void)(fmt); } while (0)

static int dp_panel_get_edid(struct dp_panel *panel, struct drm_connector *conn)
{
	(void)conn;
	if (g_edid_ret)
		return g_edid_ret;
	panel->edid = &g_edid;
	return 0;
}
static int drm_dp_read_dpcd_caps(struct drm_dp_aux *aux, u8 dpcd[DP_RECEIVER_CAP_SIZE])
{
	(void)aux;
	if (g_dpcd_ret)
		return g_dpcd_ret;
	memset(dpcd, 0, DP_RECEIVER_CAP_SIZE);
	dpcd[DP_DPCD_REV] = 0x14;
	dpcd[DP_MAX_LINK_RATE] = 0x1e;
	return 0;
}
static int drm_dp_read_lttpr_common_caps(struct drm_dp_aux *aux, const u8 *dpcd, u8 *lttpr)
{
	(void)aux; (void)dpcd; (void)lttpr;
	return g_lttpr_ret;
}
static ssize_t drm_dp_dpcd_readb(struct drm_dp_aux *aux, unsigned int offset, u8 *valuep)
{
	(void)aux;
	if (offset == DP_FEC_CAPABILITY) {
		if (g_fec_ret >= 1) *valuep = g_fec_val;
		return g_fec_ret;
	}
	if (offset == DP_DPRX_FEATURE_ENUMERATION_LIST) {
		if (g_dprx_ret >= 1) *valuep = g_dprx_val;
		return g_dprx_ret;
	}
	return -EIO;
}
static ssize_t drm_dp_dpcd_read(struct drm_dp_aux *aux, unsigned int offset, void *buf, size_t size)
{
	(void)aux;
	if (offset == DP_DSC_SUPPORT) {
		if (g_dsc_ret > 0) {
			size_t cp = (size_t)g_dsc_ret < size ? (size_t)g_dsc_ret : size;
			memcpy(buf, g_dsc_val, cp);
		}
		return g_dsc_ret;
	}
	return -EIO;
}
static u32 drm_dp_dsc_sink_line_buf_depth(const u8 *d) { (void)d; return 13; }
static u8 dp_panel_sink_supported_slice_counts(const u8 *d, u8 *out) { (void)d; out[0] = 4; return 1; }
static u8 drm_dp_dsc_sink_supported_input_bpcs(const u8 *d, u8 *out) { (void)d; out[0] = 8; return 1; }
static u8 drm_dp_max_lane_count(const u8 *d) { (void)d; return 4; }
static u8 dp_link_rate_to_dptx_code(u8 r) { return r; }
static bool drm_dp_sink_supports_fec(u8 v) { return (v & 1U) != 0; }
static bool drm_dp_max_downspread(const u8 *d) { (void)d; return false; }
static bool drm_dp_tps3_supported(const u8 *d) { (void)d; return true; }
static bool drm_dp_tps4_supported(const u8 *d) { (void)d; return true; }
static bool drm_dp_enhanced_frame_cap(const u8 *d) { (void)d; return true; }
static void dp_panel_parse_edid_cta(struct dp_panel *p)
{
	p->sink_caps.hdr_caps.caps_valid = true;
	p->sink_caps.hdr_caps.hdr10_plus_supported = true;
}
static void dp_panel_dump_dsc_caps(struct dp_panel *p) { (void)p; }
static void dp_panel_dump_hdr_caps(struct dp_panel *p, u8 f) { (void)p; (void)f; }
static void dp_connector_update_hdr_caps_property(struct drm_connector *c) { (void)c; g_hdr_prop_calls++; }

#include "dp_panel_extracted.inc"

static void reset_case(struct dp_panel *p, struct dp_aux *aux)
{
	memset(p, 0, sizeof(*p));
	p->aux = aux;
	/* Pre-populate stale values to confirm zeroing on read failure */
	p->fec_dpcd = 0x55;
	memset(p->dsc_dpcd, 0xaa, sizeof(p->dsc_dpcd));
	memset(g_dsc_val, 0, sizeof(g_dsc_val));
	g_dsc_val[0] = DP_DSC_DECOMPRESSION_IS_SUPPORTED;
	g_edid_ret = 0;
	g_dpcd_ret = 0;
	g_lttpr_ret = 0;
	g_fec_ret = 1;
	g_fec_val = 0x1;
	g_dsc_ret = SINK_DSC_CAP_SIZE;
	g_dprx_ret = 1;
	g_dprx_val = DP_VSC_EXT_CEA_SDP_SUPPORTED | DP_VSC_EXT_CEA_SDP_CHAINING_SUPPORTED;
	g_warn_cnt = 0;
	g_err_cnt = 0;
	g_hdr_prop_calls = 0;
}

static bool all_zero(const u8 *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (b[i] != 0) return false;
	return true;
}

int main(void)
{
	int fd_before = count_open_fds();
	struct dp_aux aux = { 0 };
	struct drm_connector conn = { .id = 1 };
	struct dp_panel p;
	int r;

	/* 1. All capabilities supported */
	reset_case(&p, &aux);
	r = dp_panel_get_caps(&p, &conn);
	EXPECT_TRUE("DP_ALL_CAPS_OK",
		    r == 0 && p.sink_caps.link_caps.fec_supported &&
		    p.sink_caps.dsc_caps.dsc_supported &&
		    p.sink_caps.max_ext_sdp_cnt == DP_MAX_EXT_SDP_COUNT &&
		    g_warn_cnt == 0 && g_err_cnt == 0 && g_hdr_prop_calls == 1,
		    "r=%d fec=%d dsc=%d sdp=%u", r, p.sink_caps.link_caps.fec_supported,
		    p.sink_caps.dsc_caps.dsc_supported, p.sink_caps.max_ext_sdp_cnt);

	/* 2. FEC read -EIO -> non-fatal, clears stale fec_dpcd and keeps DSC disabled */
	reset_case(&p, &aux);
	g_fec_ret = -EIO;
	r = dp_panel_get_caps(&p, &conn);
	EXPECT_TRUE("DP_FEC_EIO_NONFATAL",
		    r == 0 && p.fec_dpcd == 0 && !p.sink_caps.link_caps.fec_supported &&
		    all_zero(p.dsc_dpcd, SINK_DSC_CAP_SIZE) &&
		    !p.sink_caps.dsc_caps.dsc_supported &&
		    g_warn_cnt == 1 && g_err_cnt == 0 && g_hdr_prop_calls == 1,
		    "r=%d fec_raw=0x%x dsc=%d warn=%d err=%d", r, p.fec_dpcd,
		    p.sink_caps.dsc_caps.dsc_supported, g_warn_cnt, g_err_cnt);

	/* 3. DSC read -EIO -> non-fatal, clears stale dsc_dpcd */
	reset_case(&p, &aux);
	g_dsc_ret = -EIO;
	r = dp_panel_get_caps(&p, &conn);
	EXPECT_TRUE("DP_DSC_EIO_NONFATAL",
		    r == 0 && all_zero(p.dsc_dpcd, SINK_DSC_CAP_SIZE) &&
		    !p.sink_caps.dsc_caps.dsc_supported && g_warn_cnt == 1 && g_err_cnt == 0,
		    "r=%d dsc0=0x%x warn=%d", r, p.dsc_dpcd[0], g_warn_cnt);

	/* 4. DPRX feature enum read -EIO -> non-fatal, resets ext SDP & HDR10+ */
	reset_case(&p, &aux);
	g_dprx_ret = -EIO;
	r = dp_panel_get_caps(&p, &conn);
	EXPECT_TRUE("DP_DPRX_EIO_NONFATAL",
		    r == 0 && p.sink_caps.max_ext_sdp_cnt == 1 &&
		    !p.sink_caps.hdr_caps.hdr10_plus_supported && g_warn_cnt == 1 && g_err_cnt == 0,
		    "r=%d sdp=%u hdr10p=%d", r, p.sink_caps.max_ext_sdp_cnt,
		    p.sink_caps.hdr_caps.hdr10_plus_supported);

	/* 5. Short reads & simultaneous -ETIMEDOUT */
	reset_case(&p, &aux);
	g_fec_ret = 0;
	g_dsc_ret = 8;
	g_dprx_ret = -ETIMEDOUT;
	r = dp_panel_get_caps(&p, &conn);
	EXPECT_TRUE("DP_ALL_OPT_FAIL_STILL_ALLOWS_HPD",
		    r == 0 && p.fec_dpcd == 0 && all_zero(p.dsc_dpcd, SINK_DSC_CAP_SIZE) &&
		    p.sink_caps.max_ext_sdp_cnt == 1 && g_warn_cnt == 3 &&
		    g_err_cnt == 0 && g_hdr_prop_calls == 1,
		    "r=%d warn=%d err=%d", r, g_warn_cnt, g_err_cnt);

	/* 6. Mandatory EDID failure remains -EPROTO */
	reset_case(&p, &aux);
	g_edid_ret = -EPROTO;
	r = dp_panel_get_caps(&p, &conn);
	EXPECT_TRUE("DP_EDID_FAIL_STAYS_EPROTO", r == -EPROTO && g_err_cnt == 1,
		    "r=%d err=%d", r, g_err_cnt);

	/* 7. Mandatory base DPCD caps failure remains -EPROTO */
	reset_case(&p, &aux);
	g_dpcd_ret = -EIO;
	r = dp_panel_get_caps(&p, &conn);
	EXPECT_TRUE("DP_BASE_DPCD_FAIL_STAYS_EPROTO", r == -EPROTO && g_err_cnt == 1,
		    "r=%d err=%d", r, g_err_cnt);

	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "before=%d after=%d", fd_before, fd_after);
	if (g_failures > 0) {
		printf("DP_PANEL_CAPS_FAILED failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("DP_PANEL_CAPS_SUITE_PASS fd_delta=0\n");
	return 0;
}
