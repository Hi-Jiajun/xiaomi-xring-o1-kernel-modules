// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode host test suite for P0-8: Linux 6.18
 * drm_dp_dpcd_read_link_status() return-value semantics and DP CR/EQ training.
 * Functions are extracted verbatim from dp_link.c and dp_ctrl.c by
 * run_dp_link_status_618_tests.py.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define KERNEL_VERSION(a, b, c) (((a) << 16) + ((b) << 8) + ((c) > 255 ? 255 : (c)))
#ifndef LINUX_VERSION_CODE
#define LINUX_VERSION_CODE KERNEL_VERSION(6, 18, 67)
#endif

#define DP_LINK_STATUS_SIZE 6
#define DP_LANE_COUNT_MAX 4
#define DP_TRAIN_VOLTAGE_SWING_SHIFT 0
#define DP_TRAIN_PRE_EMPHASIS_SHIFT 3
#define MAX_VOLTAGE_SWING_LEVEL 3
#define MAX_PRE_EMPHASIS_LEVEL 3
#define DP_LANE_CR_DONE 0x1
#define DP_CHANNEL_EQ_BITS 0x7
#define DP_INTERLANE_ALIGN_DONE 0x1
#define DP_LINK_TRAINING_CR_RETRY_CNT 10
#define DP_LINK_TRAINING_CR_NOT_UPDATED_CNT 5
#define DP_LINK_TRAINING_EQ_RETRY_CNT 5

enum dp_link_rate {
	DP_LINK_RATE_RBR = 0,
	DP_LINK_RATE_HBR = 1,
	DP_LINK_RATE_HBR2 = 2,
	DP_LINK_RATE_HBR3 = 3,
};

enum dp_lane_count {
	DP_LANE_COUNT_1 = 1,
	DP_LANE_COUNT_2 = 2,
	DP_LANE_COUNT_4 = 4,
};

enum dp_training_pattern {
	TPS_IDLE = 0,
	TPS_TPS1 = 1,
	TPS_TPS2 = 2,
};

struct drm_dp_aux {
	int dummy;
};

struct dp_aux {
	struct drm_dp_aux base;
};

struct dp_link_phy_param {
	enum dp_link_rate init_link_rate;
	enum dp_lane_count init_lane_count;
	u8 init_preemp_level[DP_LANE_COUNT_MAX];
	u8 init_swing_level[DP_LANE_COUNT_MAX];
	enum dp_training_pattern eq_pattern;
};

struct dp_link_phy_status {
	enum dp_link_rate link_rate;
	enum dp_lane_count lane_count;
	u8 preemp_level[DP_LANE_COUNT_MAX];
	u8 swing_level[DP_LANE_COUNT_MAX];
};

struct dp_link;
struct dp_link_funcs {
	int (*training_init)(struct dp_link *link);
	int (*training_cr)(struct dp_link *link);
	int (*training_eq)(struct dp_link *link);
	int (*training_completed)(struct dp_link *link, bool success);
};

struct dp_link {
	struct dp_aux *aux;
	struct dp_link_phy_param phy_param;
	struct dp_link_phy_status phy_status;
	u8 dpcd_caps[16];
	u8 link_status[DP_LINK_STATUS_SIZE];
	struct dp_link_funcs *funcs;
};

struct dp_ctrl {
	struct dp_link *link;
};

static int g_checks, g_fails;
#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "[FAIL] %s:%d: %s\n", __func__, __LINE__, msg); \
		g_fails++; \
	} \
} while (0)

static int g_warn_cnt, g_dbg_cnt, g_err_cnt, g_info_cnt;
static char g_last_warn[256];

static void record_warn(const char *fmt, ...)
{
	va_list ap;

	g_warn_cnt++;
	va_start(ap, fmt);
	vsnprintf(g_last_warn, sizeof(g_last_warn), fmt, ap);
	va_end(ap);
}

#define DP_WARN(fmt, ...)  record_warn(fmt, ##__VA_ARGS__)
#define DP_DEBUG(fmt, ...) do { g_dbg_cnt++; (void)(fmt); } while (0)
#define DP_ERROR(fmt, ...) do { g_err_cnt++; (void)(fmt); } while (0)
#define DP_INFO(fmt, ...)  do { g_info_cnt++; (void)(fmt); } while (0)

static const char *to_link_rate_str(enum dp_link_rate r)
{
	switch (r) {
	case DP_LINK_RATE_RBR:  return "RBR";
	case DP_LINK_RATE_HBR:  return "HBR";
	case DP_LINK_RATE_HBR2: return "HBR2";
	case DP_LINK_RATE_HBR3: return "HBR3";
	default:                return "UNK";
	}
}

struct link_status_step {
	int ret;
	u8 status[DP_LINK_STATUS_SIZE];
};

#define MAX_STEPS 64
static struct link_status_step g_steps[MAX_STEPS];
static int g_step_count, g_step_idx, g_read_ls_calls;
static int g_set_lclr_calls, g_set_pat_calls, g_delay_cr_calls, g_delay_eq_calls;
static int g_train_init_calls, g_train_done_calls;
static bool g_train_done_success;
static enum dp_training_pattern g_last_pat;
static enum dp_link_rate g_lclr_rates[32];
static enum dp_lane_count g_lclr_lanes[32];
static int g_lclr_hist_n;

static void reset_mocks(void)
{
	g_warn_cnt = 0;
	g_dbg_cnt = 0;
	g_err_cnt = 0;
	g_info_cnt = 0;
	g_last_warn[0] = '\0';
	memset(g_steps, 0, sizeof(g_steps));
	g_step_count = 0;
	g_step_idx = 0;
	g_read_ls_calls = 0;
	g_set_lclr_calls = 0;
	g_set_pat_calls = 0;
	g_delay_cr_calls = 0;
	g_delay_eq_calls = 0;
	g_train_init_calls = 0;
	g_train_done_calls = 0;
	g_train_done_success = false;
	g_last_pat = TPS_IDLE;
	g_lclr_hist_n = 0;
}

static void push_step(int ret, u8 b0, u8 b1, u8 b2, u8 b3, u8 b4, u8 b5)
{
	struct link_status_step *s;

	if (g_step_count >= MAX_STEPS)
		abort();
	s = &g_steps[g_step_count++];
	s->ret = ret;
	s->status[0] = b0;
	s->status[1] = b1;
	s->status[2] = b2;
	s->status[3] = b3;
	s->status[4] = b4;
	s->status[5] = b5;
}

static int drm_dp_dpcd_read_link_status(struct drm_dp_aux *aux,
					u8 status[DP_LINK_STATUS_SIZE])
{
	struct link_status_step *s;

	(void)aux;
	g_read_ls_calls++;
	if (g_step_count == 0)
		return -ENODEV;
	if (g_step_idx < g_step_count)
		s = &g_steps[g_step_idx++];
	else
		s = &g_steps[g_step_count - 1];
	memcpy(status, s->status, DP_LINK_STATUS_SIZE);
	return s->ret;
}

static u8 dp_get_lane_status(const u8 link_status[DP_LINK_STATUS_SIZE], int lane)
{
	int i = lane >> 1;
	int shift = (lane & 1) * 4;

	return (link_status[i] >> shift) & 0xf;
}

static bool drm_dp_clock_recovery_ok(const u8 link_status[DP_LINK_STATUS_SIZE],
				     int lane_count)
{
	int lane;

	for (lane = 0; lane < lane_count; lane++) {
		if ((dp_get_lane_status(link_status, lane) & DP_LANE_CR_DONE) == 0)
			return false;
	}
	return true;
}

static bool drm_dp_channel_eq_ok(const u8 link_status[DP_LINK_STATUS_SIZE],
				 int lane_count)
{
	int lane;

	if ((link_status[2] & DP_INTERLANE_ALIGN_DONE) == 0)
		return false;
	for (lane = 0; lane < lane_count; lane++) {
		if ((dp_get_lane_status(link_status, lane) & DP_CHANNEL_EQ_BITS) !=
		    DP_CHANNEL_EQ_BITS)
			return false;
	}
	return true;
}

static u8 drm_dp_get_adjust_request_voltage(const u8 link_status[DP_LINK_STATUS_SIZE],
					    int lane)
{
	int i = 4 + (lane >> 1);
	int shift = (lane & 1) ? 4 : 0;

	return ((link_status[i] >> shift) & 0x3) << DP_TRAIN_VOLTAGE_SWING_SHIFT;
}

static u8 drm_dp_get_adjust_request_pre_emphasis(const u8 link_status[DP_LINK_STATUS_SIZE],
						 int lane)
{
	int i = 4 + (lane >> 1);
	int shift = (lane & 1) ? 6 : 2;

	return ((link_status[i] >> shift) & 0x3) << DP_TRAIN_PRE_EMPHASIS_SHIFT;
}

static void drm_dp_link_train_clock_recovery_delay(const struct drm_dp_aux *aux,
						   const u8 dpcd[16])
{
	(void)aux;
	(void)dpcd;
	g_delay_cr_calls++;
}

static void drm_dp_link_train_channel_eq_delay(const struct drm_dp_aux *aux,
					       const u8 dpcd[16])
{
	(void)aux;
	(void)dpcd;
	g_delay_eq_calls++;
}

static int dp_link_set_lane_count_link_rate(struct dp_link *link)
{
	g_set_lclr_calls++;
	if (g_lclr_hist_n < 32) {
		g_lclr_rates[g_lclr_hist_n] = link->phy_status.link_rate;
		g_lclr_lanes[g_lclr_hist_n] = link->phy_status.lane_count;
		g_lclr_hist_n++;
	}
	return 0;
}

static int dp_link_training_set_pattern(struct dp_link *link,
					const enum dp_training_pattern pattern)
{
	(void)link;
	g_set_pat_calls++;
	g_last_pat = pattern;
	return 0;
}

static int mock_training_init(struct dp_link *link)
{
	g_train_init_calls++;
	link->phy_status.lane_count = link->phy_param.init_lane_count;
	link->phy_status.link_rate = link->phy_param.init_link_rate;
	return 0;
}

static int mock_training_completed(struct dp_link *link, bool success)
{
	(void)link;
	g_train_done_calls++;
	g_train_done_success = success;
	return success ? 0 : -EPROTO;
}

/* Extracted verbatim from xring-modules/drivers/display/dpu/dp/dp_link.c */
#include "dp_link_status.inc"
/* Extracted verbatim from xring-modules/drivers/display/dpu/dp/dp_ctrl.c */
#include "dp_ctrl_lt.inc"

static void init_link(struct dp_link *link, struct dp_aux *aux,
		      enum dp_lane_count lanes, enum dp_link_rate rate)
{
	memset(link, 0, sizeof(*link));
	memset(aux, 0, sizeof(*aux));
	link->aux = aux;
	link->phy_param.init_lane_count = lanes;
	link->phy_param.init_link_rate = rate;
	link->phy_param.eq_pattern = TPS_TPS2;
	link->phy_status.lane_count = lanes;
	link->phy_status.link_rate = rate;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
static void test_update_and_check_618(void)
{
	struct dp_aux aux;
	struct dp_link link;

	/* 6.18 success: read_link_status returns 0 with valid CR+EQ bytes */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_update_link_status(&link) == 0,
	      "6.18 update_link_status accepts ret==0");
	CHECK(g_warn_cnt == 0 && link.link_status[0] == 0x77 &&
	      link.link_status[2] == 0x01,
	      "6.18 update_link_status copies 6 bytes without warning");

	/* 6.18 failure: -EPROTO propagates and logs DP_WARN with ret */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(-EPROTO, 0, 0, 0, 0, 0, 0);
	CHECK(dp_link_update_link_status(&link) == -EPROTO,
	      "6.18 update_link_status propagates -EPROTO");
	CHECK(g_warn_cnt == 1 && g_dbg_cnt == 0 &&
	      strstr(g_last_warn, "ret -71") != NULL,
	      "6.18 update_link_status emits DP_WARN with ret -71");

	/* 6.18 failure: -EIO propagates (not swallowed into -EPROTO) */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(-EIO, 0, 0, 0, 0, 0, 0);
	CHECK(dp_link_update_link_status(&link) == -EIO,
	      "6.18 update_link_status propagates -EIO");
	CHECK(g_warn_cnt == 1 && strstr(g_last_warn, "ret -5") != NULL,
	      "6.18 update_link_status emits DP_WARN with ret -5");

	/* check_link_status: ret==0 + CR ok + EQ ok -> true */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_check_link_status(&link) == true && g_warn_cnt == 0,
	      "6.18 check_link_status returns true on ret==0 and CR+EQ ok");

	/* check_link_status: ret==-EPROTO -> false + DP_WARN with ret */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(-EPROTO, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_check_link_status(&link) == false &&
	      g_warn_cnt == 1 && strstr(g_last_warn, "ret -71") != NULL,
	      "6.18 check_link_status fails cleanly on -EPROTO");

	/* check_link_status: ret==0 + CR missing -> false */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x77, 0x70, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_check_link_status(&link) == false &&
	      strstr(g_last_warn, "clock_recovery") != NULL,
	      "6.18 check_link_status detects CR failure when ret==0");

	/* check_link_status: ret==0 + CR ok + EQ missing -> false */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x11, 0x11, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_check_link_status(&link) == false &&
	      strstr(g_last_warn, "channel_eq") != NULL,
	      "6.18 check_link_status detects EQ failure when ret==0");
}

static void test_cr_eq_and_full_training_618(void)
{
	struct dp_aux aux;
	struct dp_link link;
	struct dp_link_funcs funcs;
	struct dp_ctrl ctrl;
	int i;

	/* CR passes on first attempt */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x11, 0x11, 0x00, 0x00, 0x00, 0x00);
	CHECK(dp_link_training_cr(&link) == 0 && g_step_idx == 1 &&
	      g_delay_cr_calls == 1 && g_set_lclr_calls == 1 &&
	      g_set_pat_calls == 1 && g_last_pat == TPS_TPS1 &&
	      g_warn_cnt == 0,
	      "CR passes on 1st try with ret==0");

	/* CR fails after 10 retries with changing adjust requests -> reduces rate */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	for (i = 0; i < DP_LINK_TRAINING_CR_RETRY_CNT; i++) {
		u8 sw = (u8)((i + 1) & 0x3);
		u8 pe = (u8)(((i + 1) >> 2) & 0x3);
		u8 adj = (u8)(sw | (pe << 2) | (sw << 4) | (pe << 6));
		push_step(0, 0x00, 0x00, 0x00, 0x00, adj, adj);
	}
	CHECK(dp_link_training_cr(&link) == -EAGAIN &&
	      g_step_idx == DP_LINK_TRAINING_CR_RETRY_CNT &&
	      link.phy_status.link_rate == DP_LINK_RATE_HBR &&
	      strstr(g_last_warn, "CR failed") != NULL,
	      "CR reduces link rate after 10 changing retries");

	/* CR retries with swing/preemp updates and passes on 3rd attempt */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x00, 0x00, 0x00, 0x00, 0x11, 0x11); /* sw=1, pe=0 */
	push_step(0, 0x01, 0x00, 0x00, 0x00, 0x66, 0x66); /* sw=2, pe=1 */
	push_step(0, 0x11, 0x11, 0x00, 0x00, 0x66, 0x66); /* CR ok */
	CHECK(dp_link_training_cr(&link) == 0 && g_step_idx == 3 &&
	      link.phy_status.swing_level[0] == 2 &&
	      link.phy_status.preemp_level[0] == 1,
	      "CR adjusts vswing/preemp and passes on retry");

	/* CR fails after 5 unchanged adjusts -> reduces rate HBR2 -> HBR */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	CHECK(dp_link_training_cr(&link) == -EAGAIN &&
	      g_read_ls_calls == DP_LINK_TRAINING_CR_NOT_UPDATED_CNT &&
	      link.phy_status.link_rate == DP_LINK_RATE_HBR &&
	      link.phy_status.lane_count == DP_LANE_COUNT_4 &&
	      strstr(g_last_warn, "CR failed") != NULL,
	      "CR reduces link rate after 5 unchanged adjusts");

	/* CR fails at RBR / 4 lanes -> reduces lane count to 2, resets rate */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	link.phy_status.link_rate = DP_LINK_RATE_RBR;
	push_step(0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	CHECK(dp_link_training_cr(&link) == -EAGAIN &&
	      link.phy_status.lane_count == DP_LANE_COUNT_2 &&
	      link.phy_status.link_rate == DP_LINK_RATE_HBR2,
	      "CR reduces lane count and resets link rate at RBR");

	/* CR fails at RBR / 1 lane -> -EPROTO */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	link.phy_status.lane_count = DP_LANE_COUNT_1;
	link.phy_status.link_rate = DP_LINK_RATE_RBR;
	push_step(0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	CHECK(dp_link_training_cr(&link) == -EPROTO,
	      "CR returns -EPROTO when already at 1 lane RBR");

	/* CR AUX read error aborts immediately without retry or rate reduction */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(-EPROTO, 0x11, 0x11, 0x00, 0x00, 0x00, 0x00);
	CHECK(dp_link_training_cr(&link) == -EPROTO && g_step_idx == 1 &&
	      link.phy_status.link_rate == DP_LINK_RATE_HBR2 &&
	      strstr(g_last_warn, "ret -71") != NULL,
	      "CR aborts immediately on AUX -EPROTO with warning");

	/* EQ passes on first try */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_training_eq(&link) == 0 && g_step_idx == 1 &&
	      g_delay_eq_calls == 1 && g_warn_cnt == 0,
	      "EQ passes on 1st try with ret==0");

	/* EQ loses CR on 1st check -> breaks immediately and reduces rate */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	CHECK(dp_link_training_eq(&link) == -EAGAIN && g_step_idx == 1 &&
	      link.phy_status.link_rate == DP_LINK_RATE_HBR &&
	      strstr(g_last_warn, "EQ failed") != NULL,
	      "EQ breaks immediately on CR loss and reduces link rate");

	/* EQ retries 5 times when CR stays ok, then reduces rate */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	for (i = 0; i < DP_LINK_TRAINING_EQ_RETRY_CNT; i++)
		push_step(0, 0x11, 0x11, 0x00, 0x00, 0x00, 0x00);
	CHECK(dp_link_training_eq(&link) == -EAGAIN &&
	      g_step_idx == DP_LINK_TRAINING_EQ_RETRY_CNT &&
	      link.phy_status.link_rate == DP_LINK_RATE_HBR,
	      "EQ retries 5 times then reduces link rate");

	/* EQ AUX error aborts immediately */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(-EIO, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_training_eq(&link) == -EPROTO && g_step_idx == 1 &&
	      link.phy_status.link_rate == DP_LINK_RATE_HBR2 &&
	      strstr(g_last_warn, "ret -5") != NULL,
	      "EQ aborts immediately on AUX -EIO with warning");

	/* Full dp_ctrl_start_link_training: HBR2 CR ok -> EQ fail -> HBR CR+EQ ok */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	funcs.training_init = mock_training_init;
	funcs.training_cr = dp_link_training_cr;
	funcs.training_eq = dp_link_training_eq;
	funcs.training_completed = mock_training_completed;
	link.funcs = &funcs;
	ctrl.link = &link;
	push_step(0, 0x11, 0x11, 0x00, 0x00, 0x00, 0x00); /* HBR2 CR ok */
	push_step(0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00); /* HBR2 EQ loses CR -> HBR */
	push_step(0, 0x11, 0x11, 0x00, 0x00, 0x00, 0x00); /* HBR CR ok */
	push_step(0, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00); /* HBR EQ ok */
	CHECK(dp_ctrl_start_link_training(&ctrl) == 0 &&
	      g_train_init_calls == 1 &&
	      g_train_done_calls == 1 && g_train_done_success &&
	      link.phy_status.lane_count == DP_LANE_COUNT_4 &&
	      link.phy_status.link_rate == DP_LINK_RATE_HBR &&
	      g_lclr_hist_n == 2 &&
	      g_lclr_rates[0] == DP_LINK_RATE_HBR2 &&
	      g_lclr_rates[1] == DP_LINK_RATE_HBR,
	      "full start_link_training downgrades HBR2->HBR and succeeds");
}
#else
static void test_legacy_pre_617(void)
{
	struct dp_aux aux;
	struct dp_link link;

	/* Pre-6.17 (e.g. 6.6): 6 bytes read is success */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(DP_LINK_STATUS_SIZE, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_update_link_status(&link) == 0 && g_warn_cnt == 0,
	      "legacy update_link_status accepts ret==6");

	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(DP_LINK_STATUS_SIZE, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_check_link_status(&link) == true && g_warn_cnt == 0,
	      "legacy check_link_status accepts ret==6");

	/* Pre-6.17 short read (0 or 5 bytes) fails with -EPROTO */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(5, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_update_link_status(&link) == -EPROTO &&
	      g_warn_cnt == 1 && strstr(g_last_warn, "ret 5") != NULL,
	      "legacy update_link_status rejects short read 5");

	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(0, 0x77, 0x77, 0x01, 0x00, 0x00, 0x00);
	CHECK(dp_link_check_link_status(&link) == false &&
	      g_warn_cnt == 1 && strstr(g_last_warn, "ret 0") != NULL,
	      "legacy check_link_status rejects ret==0");

	/* Pre-6.17 negative errno propagates */
	reset_mocks();
	init_link(&link, &aux, DP_LANE_COUNT_4, DP_LINK_RATE_HBR2);
	push_step(-EIO, 0, 0, 0, 0, 0, 0);
	CHECK(dp_link_update_link_status(&link) == -EIO &&
	      g_warn_cnt == 1 && strstr(g_last_warn, "ret -5") != NULL,
	      "legacy update_link_status propagates -EIO");
}
#endif

int main(void)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
	test_update_and_check_618();
	test_cr_eq_and_full_training_618();
	printf("TEST_DP_LINK_STATUS_618 mode=6.18.67 checks=%d failures=%d\n",
	       g_checks, g_fails);
#else
	test_legacy_pre_617();
	printf("TEST_DP_LINK_STATUS_618 mode=6.6.0 checks=%d failures=%d\n",
	       g_checks, g_fails);
#endif
	(void)g_dbg_cnt;
	(void)g_err_cnt;
	(void)g_info_cnt;
	(void)g_delay_cr_calls;
	(void)g_delay_eq_calls;
	(void)g_set_lclr_calls;
	(void)g_set_pat_calls;
	(void)g_train_init_calls;
	(void)g_train_done_calls;
	(void)g_train_done_success;
	(void)g_last_pat;
	(void)g_read_ls_calls;
	return g_fails ? 42 : 0;
}
