/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * XRING O1 K-6 Independent Pure-Logic Cores (Display, SensorHub, USB/DP & Tail)
 *
 * Dual-environment header (Linux 6.18.32-4k kernel + host C11 L1 4-mode
 * unit tests + native KUnit + L3 golden binary replay) covering:
 *   1. xring-drm : OS4.0.5.0 plane_ext_state (16B), crtc_ext_state (72B),
 *                  source_split (24B), cmdlist_node_id (0x7b01 user magic vs
 *                  auto rch_id), private DRM IOCTLs 0x44..0x49, /dev/mi_display
 *                  MI_DISP_IOCTL_SET_DP_IN_STATE (0xc0104412), and o2s panel
 *                  DT property parsers (esd-mode="err_int", frame-power-*,
 *                  hw-ulps-max-refresh-rate).
 *   2. SensorHub : 0x45478000 32 KiB SHM ring (64B shub_shm_manager + 32B
 *                  shub_shm_pkt_hdr, 0xAA1234BB magic, 0xFF1234EE wrap marker),
 *                  chip_name ("xring_o1") index parser, and FIRQ channel mask
 *                  bounds validator (0 <= chan < channel_num <= 16).
 *   3. USB/DP & Redriver : xring_usb lpmode / suspend_late vote_status guard,
 *                  PTN3222 eUSB2 repeater even-pair parameter validator,
 *                  PS5169/redriver gadget bind/unbind/connect state machine,
 *                  and protocol_pd_manager DP connect event filter (evt 0x0b).
 *   4. Tail & Thermal : nuvolta_1652 auth flag helper, npu_freq_drv SMC
 *                  0xc3002501 profile decoder & 0xc3002502 usage table parser
 *                  (divisor 2730375, max 8 OPP levels), xring-hpc NPU power
 *                  status word [3:2] & masked write (0xc0000), and
 *                  mi_thermal_interface ipa_cdev_limits parser.
 *
 * All offsets, bitmasks, IOCTL encodings, and constants are anchored directly
 * to OS4.0.5.0 disassembly and reconstructed o2s DTS (zero proprietary code).
 */
#ifndef _XRING_K6_LOGIC_H_
#define _XRING_K6_LOGIC_H_

#ifndef _XRING_K6_STANDALONE_TYPES_
#include "xring_o1_abi_contracts.h"
#endif

#ifdef __KERNEL__
#include <linux/build_bug.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/types.h>
#ifndef XRING_K6_STATIC_ASSERT
#define XRING_K6_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#endif
#else
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef _XRING_K6_STANDALONE_TYPES_
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;
#endif
#ifndef XRING_K6_STATIC_ASSERT
#define XRING_K6_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif
#endif

/* =========================================================================
 * 1. Display Pipeline (xring-drm.ko) OS4.0.5.0 ABI & DT Contracts
 * ========================================================================= */
#define XRING_DPU_RCH_MAX                  10U
#define XRING_DPU_MIXER_MAX                3U
#define XRING_DPU_WB_MAX                   2U
#define XRING_DPU_DEBUG_CTRL_MAX_TYPE      0x11U
#define XRING_DPU_HW_CAPS_ENTRY_SIZE       56U
#define XRING_DPU_HW_CAPS_MAX_ENTRIES      32U
#define XRING_DPU_HW_BLK_INFO_MAX_COUNT    128U

#define XRING_MI_DISP_IOCTL_SET_DP_IN      0xc0104412U
#define XRING_MI_DISP_MAX_ID               2U
#define XRING_MI_DISP_DP_IN_MAX_STATE      3U

/* 24-byte plane source_split payload */
struct xring_dpu_source_split {
	u16 left_x;
	u16 left_y;
	u16 left_w;
	u16 left_h;
	u16 right_x;
	u16 right_y;
	u16 right_w;
	u16 right_h;
	u32 flags;
	u32 reserved;
};

/* IOCTL 0x44 (0x40106444): 16B DPU_DEBUG_CTRL */
struct xring_dpu_debug_ctrl {
	u16 type;
	u16 sub_type;
	u32 flags;
	u64 value;
};

/* IOCTL 0x45 (0xc0046445): 4B DPU_HW_BLK_NUM */
struct xring_dpu_hw_blk_num {
	u32 num;
};

/* IOCTL 0x46 (0xc0106446): 16B DPU_HW_BLK_INFO */
struct xring_dpu_hw_blk_info {
	u32 count;
	u32 reserved;
	u64 user_ptr;
};

/* 56-byte (0x38) hardware capability descriptor matching OS4 g_dpu_hw_caps_info */
struct xring_dpu_hw_cap_entry {
	char name[32];     /* +0x00..+0x1f */
	u32  blk_count;    /* +0x20: summed by dpu_ioctl_get_resource_num */
	u32  blk_type;     /* +0x24 */
	u32  feature_mask; /* +0x28 */
	u32  version;      /* +0x2c */
	u64  reserved;     /* +0x30..+0x37 */
};

/*
 * 16-byte (0x10) per-instance hardware block record copied to userspace by
 * OS4 dpu_ioctl_get_resource_info (0xc0106446, total * 16 bytes):
 *   stp w14(blk_type), w16(blk_id), [dst+0x00]
 *   str w1(dpu_hw_base.addr),       [dst+0x08]
 *   str w0(dpu_hw_base.len),        [dst+0x0c]
 */
struct xring_dpu_hw_blk_entry {
	u32 blk_type; /* +0x00 */
	u32 blk_id;   /* +0x04 */
	u32 addr;     /* +0x08 */
	u32 len;      /* +0x0c */
};

/* IOCTL 0x47 (0x40206447): 32B DPU_FENCE_CREATE (OS4 disassembly verified) */
struct xring_dpu_fence_create_arg {
	u32 crtc_id;         /* +0x00 */
	u32 reserved;        /* +0x04 */
	u64 frame_no;        /* +0x08 */
	u64 out_fence_ptr_a; /* +0x10 */
	u64 out_fence_ptr_b; /* +0x18 */
};

/* IOCTL 0x48 (0x40186448): 24B DPU_FENCE_SIGNAL (OS4 disassembly verified) */
struct xring_dpu_fence_signal_arg {
	u32 crtc_id;          /* +0x00 */
	u32 reserved;         /* +0x04 */
	u64 frame_no;         /* +0x08 */
	s32 release_fence_fd; /* +0x10 */
	s32 present_fence_fd; /* +0x14 */
};

/* IOCTL 0x49 (0x40046449): 4B DPU_RESET_CTRL */
struct xring_dpu_reset_ctrl_arg {
	u32 reset_flag;
};

/* /dev/mi_display/disp_feature IOCTL 0x12 (0xc0104412): 16B */
struct xring_mi_disp_dp_in_req {
	u32 version;
	u32 disp_id;
	u32 state;
	u32 reserved;
};

/* Compile-time layout lock */
XRING_K6_STATIC_ASSERT(sizeof(struct xring_plane_ext_state) == 16,
		       "plane_ext_state must be 16 bytes");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, layer_side) == 0x00,
		       "plane_ext_state.layer_side at +0x00");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, extender_mode) == 0x04,
		       "plane_ext_state.extender_mode at +0x04");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, axi_id) == 0x08,
		       "plane_ext_state.axi_id at +0x08");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, stripe_count) == 0x0c,
		       "plane_ext_state.stripe_count at +0x0c");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, source_split_en) == 0x0e,
		       "plane_ext_state.source_split_en at +0x0e");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, protected_en) == 0x0f,
		       "plane_ext_state.protected_en at +0x0f");

XRING_K6_STATIC_ASSERT(sizeof(struct xring_crtc_ext_state) == 72,
		       "crtc_ext_state must be 72 bytes (0x48)");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, bg_color) == 0x00,
		       "crtc_ext_state.bg_color at +0x00");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, pu_cfg) == 0x08,
		       "crtc_ext_state.pu_cfg at +0x08");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, wb_reserve_info) == 0x10,
		       "crtc_ext_state.wb_reserve_info at +0x10");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, expect_present_time) == 0x18,
		       "crtc_ext_state.expect_present_time at +0x18");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, mixer_type) == 0x20,
		       "crtc_ext_state.mixer_type at +0x20");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, keep_power_on) == 0x24,
		       "crtc_ext_state.keep_power_on at +0x24");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, lm_width) == 0x28,
		       "crtc_ext_state.lm_width at +0x28");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, lm_height) == 0x2a,
		       "crtc_ext_state.lm_height at +0x2a");

XRING_K6_STATIC_ASSERT(sizeof(struct xring_dpu_source_split) == 24,
		       "source_split must be 24 bytes");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_dpu_debug_ctrl) == 16,
		       "DPU_DEBUG_CTRL payload must be 16 bytes");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_dpu_hw_blk_num) == 4,
		       "DPU_HW_BLK_NUM payload must be 4 bytes");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_dpu_hw_blk_info) == 16,
		       "DPU_HW_BLK_INFO payload must be 16 bytes");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_dpu_hw_cap_entry) == 56,
		       "dpu_hw_cap_entry must be 56 bytes (0x38)");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_dpu_hw_cap_entry, blk_count) == 0x20,
		       "dpu_hw_cap_entry.blk_count must be at +0x20");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_dpu_fence_create_arg) == 32,
		       "DPU_FENCE_CREATE payload must be 32 bytes");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_dpu_fence_create_arg, out_fence_ptr_a) == 0x10,
		       "DPU_FENCE_CREATE out_fence_ptr_a at +0x10");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_dpu_fence_create_arg, out_fence_ptr_b) == 0x18,
		       "DPU_FENCE_CREATE out_fence_ptr_b at +0x18");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_dpu_fence_signal_arg) == 24,
		       "DPU_FENCE_SIGNAL payload must be 24 bytes");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_dpu_fence_signal_arg, release_fence_fd) == 0x10,
		       "DPU_FENCE_SIGNAL release_fence_fd at +0x10");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_dpu_fence_signal_arg, present_fence_fd) == 0x14,
		       "DPU_FENCE_SIGNAL present_fence_fd at +0x14");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_dpu_reset_ctrl_arg) == 4,
		       "DPU_RESET_CTRL payload must be 4 bytes");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_mi_disp_dp_in_req) == 16,
		       "MI_DISP_IOCTL_SET_DP_IN payload must be 16 bytes");

XRING_K6_STATIC_ASSERT(sizeof(struct xring_shub_shm_manager) == 64,
		       "shub_shm_manager must be 64 bytes (0x40)");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_shub_shm_pkt_hdr) == 32,
		       "shub_shm_pkt_hdr must be 32 bytes (0x20)");

struct xring_dpu_cmdlist_decoded {
	bool is_user_handle;
	u8   rch_id;
	u64  handle;
};

static inline int xring_k6_drm_decode_cmdlist_node(u64 val,
						   struct xring_dpu_cmdlist_decoded *out)
{
	u8 rch;

	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));
	if ((val >> 48) == XRING_DPU_CMDLIST_USER_MAGIC) {
		out->is_user_handle = true;
		out->handle = val;
		return 0;
	}
	rch = (u8)((val >> 32) & 0xFFU);
	if (rch >= XRING_DPU_RCH_MAX)
		return -ERANGE;
	out->is_user_handle = false;
	out->rch_id = rch;
	out->handle = val;
	return 0;
}

static inline int xring_k6_drm_validate_plane_ext(const struct xring_plane_ext_state *st)
{
	if (!st)
		return -EINVAL;
	if (st->layer_side > 2U)
		return -EINVAL;
	if (st->extender_mode > 3U)
		return -EINVAL;
	if (st->axi_id > 3U)
		return -EINVAL;
	if (st->stripe_count > 16U)
		return -ERANGE;
	if (st->source_split_en > 1U || st->protected_en > 1U)
		return -EINVAL;
	return 0;
}

static inline int xring_k6_drm_validate_crtc_ext(const struct xring_crtc_ext_state *st)
{
	if (!st)
		return -EINVAL;
	if (st->mixer_type > XRING_DPU_MIXER_MAX)
		return -EINVAL;
	if (st->keep_power_on > 1U)
		return -EINVAL;
	if (st->lm_width > 7680U || st->lm_height > 4320U)
		return -ERANGE;
	return 0;
}

static inline int xring_k6_drm_validate_debug_ctrl(const struct xring_dpu_debug_ctrl *arg)
{
	if (!arg)
		return -EINVAL;
	if (arg->type >= XRING_DPU_DEBUG_CTRL_MAX_TYPE)
		return -EINVAL;
	return 0;
}

static inline u32 xring_k6_drm_sum_hw_blk_num(const struct xring_dpu_hw_cap_entry *caps,
					      u32 cap_len)
{
	u32 total = 0U;
	u32 i;

	if (!caps || cap_len > XRING_DPU_HW_CAPS_MAX_ENTRIES)
		return 0U;
	for (i = 0U; i < cap_len; i++) {
		if (caps[i].blk_count > 0xFFFFFFFFU - total)
			return 0xFFFFFFFFU;
		total += caps[i].blk_count;
	}
	return total;
}

static inline int xring_k6_drm_validate_hw_blk_info(const struct xring_dpu_hw_blk_info *arg,
						    u32 avail_count,
						    u32 *copy_count_out)
{
	u32 n;

	if (!arg || !copy_count_out)
		return -EINVAL;
	if (arg->count == 0U || arg->user_ptr == 0ULL)
		return -EINVAL;
	if (arg->count > XRING_DPU_HW_BLK_INFO_MAX_COUNT)
		return -ERANGE;
	n = (arg->count < avail_count) ? arg->count : avail_count;
	*copy_count_out = n;
	return 0;
}

static inline int xring_k6_drm_validate_dp_in_req(const struct xring_mi_disp_dp_in_req *req,
						  bool has_lt2204)
{
	if (!req)
		return -EINVAL;
	if (req->disp_id >= XRING_MI_DISP_MAX_ID)
		return -EINVAL;
	if (req->state > XRING_MI_DISP_DP_IN_MAX_STATE)
		return -EINVAL;
	if (!has_lt2204)
		return -ENODEV;
	return 0;
}

XRING_K6_STATIC_ASSERT(sizeof(struct xring_dpu_hw_blk_entry) == 16,
		       "xring_dpu_hw_blk_entry must be 16 bytes");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_dpu_hw_blk_entry, blk_type) == 0x00,
		       "xring_dpu_hw_blk_entry.blk_type at +0x00");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_dpu_hw_blk_entry, blk_id) == 0x04,
		       "xring_dpu_hw_blk_entry.blk_id at +0x04");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_dpu_hw_blk_entry, addr) == 0x08,
		       "xring_dpu_hw_blk_entry.addr at +0x08");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_dpu_hw_blk_entry, len) == 0x0c,
		       "xring_dpu_hw_blk_entry.len at +0x0c");

static inline int xring_k6_drm_validate_hw_blk_info_bytes(
	const struct xring_dpu_hw_blk_info *info,
	u32 available_instances,
	u32 *out_copy,
	size_t *out_bytes)
{
	u32 to_copy;

	if (!info || !out_copy || !out_bytes)
		return -EINVAL;
	if (info->count == 0U || info->user_ptr == 0ULL)
		return -EINVAL;
	if (available_instances == 0U || available_instances > (1U << 20))
		return -EINVAL;
	to_copy = (info->count < available_instances) ? info->count : available_instances;
	*out_copy = to_copy;
	*out_bytes = (size_t)to_copy * sizeof(struct xring_dpu_hw_blk_entry);
	return 0;
}

static inline bool xring_k6_shub_ring_has_pending(u32 write_cnt, u32 read_cnt)
{
	return write_cnt != read_cnt;
}

enum xring_dsi_esd_mode {
	XRING_DSI_ESD_NONE             = 0,
	XRING_DSI_ESD_TE_IRQ           = 1,
	XRING_DSI_ESD_REG_RD           = 2,
	XRING_DSI_ESD_ERR_INT          = 3,
	XRING_DSI_ESD_ERR_INT_AND_READ = 4,
};

static inline int xring_k6_drm_parse_esd_mode(const char *mode_str)
{
	if (!mode_str || mode_str[0] == '\0')
		return -EINVAL;
	if (strcmp(mode_str, "err_int") == 0)
		return XRING_DSI_ESD_ERR_INT;
	if (strcmp(mode_str, "err_int_and_reg_read") == 0)
		return XRING_DSI_ESD_ERR_INT_AND_READ;
	if (strcmp(mode_str, "reg_read") == 0)
		return XRING_DSI_ESD_REG_RD;
	if (strcmp(mode_str, "panel_te") == 0 || strcmp(mode_str, "te_signal") == 0)
		return XRING_DSI_ESD_TE_IRQ;
	if (strcmp(mode_str, "none") == 0)
		return XRING_DSI_ESD_NONE;
	return -EINVAL;
}

static inline int xring_k6_drm_validate_frame_power(u32 mask, u32 max_fps, u32 ulps_max_fps)
{
	if (mask > 0xFFU)
		return -EINVAL;
	if (max_fps > 240U || ulps_max_fps > 240U)
		return -ERANGE;
	return 0;
}

/* =========================================================================
 * 2. SensorHub (shub_boot_prepare / xr_firq / shub_app_router)
 * ========================================================================= */
#define XRING_FIRQ_MAX_CHANNELS 16U

enum xring_shub_chip_idx {
	XRING_SHUB_CHIP_O1 = 0,
	XRING_SHUB_CHIP_O3 = 1,
	XRING_SHUB_CHIP_UNKNOWN = -1,
};

static inline int xring_k6_shub_parse_chip_name(const char *chip_name)
{
	if (!chip_name || strlen(chip_name) < 8U)
		return XRING_SHUB_CHIP_UNKNOWN;
	if (strncmp(chip_name, "xring_o1", 8U) == 0)
		return XRING_SHUB_CHIP_O1;
	if (strncmp(chip_name, "xring_o3", 8U) == 0)
		return XRING_SHUB_CHIP_O3;
	return XRING_SHUB_CHIP_UNKNOWN;
}

static inline int xring_k6_firq_validate_chan(int chan, int chan_num)
{
	if (chan_num <= 0 || chan_num > (int)XRING_FIRQ_MAX_CHANNELS)
		return -ENODEV;
	if (chan < 0 || chan >= chan_num)
		return -ERANGE;
	return 0;
}

static inline u32 xring_k6_firq_clear_mask(int chan)
{
	if (chan < 0 || chan >= (int)XRING_FIRQ_MAX_CHANNELS)
		return 0U;
	return 1U << ((u32)chan + 16U);
}

/* =========================================================================
 * 3. USB 3.2 Gen 2 (10Gbps) / DP-1 / Redriver (PS5169) / PTN3222 / PD
 * ========================================================================= */
#define XRING_USB_LP_STATE_L0        0U
#define XRING_USB_LP_STATE_L1        1U
#define XRING_USB_LP_STATE_STANDBY   2U
#define XRING_USB_FLAG_GLOBAL_VOTE   (1U << 1)
#define XRING_PD_EVT_DP_CONNECT      0x0BU

enum xring_usb_lp_action {
	XRING_USB_LP_ACT_UNVOTE        = 1,
	XRING_USB_LP_ACT_MEM_SDDS      = 2,
	XRING_USB_LP_ACT_STANDBY_SDDS  = 3,
};

static inline int xring_k6_usb_suspend_late_check(u32 vote_status)
{
	return (vote_status != 0U) ? -EBUSY : 0;
}

static inline int xring_k6_usb_lpmode_plan(u16 flags, u32 lpstate)
{
	if ((flags & XRING_USB_FLAG_GLOBAL_VOTE) != 0U)
		return XRING_USB_LP_ACT_UNVOTE;
	if (lpstate < XRING_USB_LP_STATE_STANDBY)
		return XRING_USB_LP_ACT_MEM_SDDS;
	if (lpstate == XRING_USB_LP_STATE_STANDBY)
		return XRING_USB_LP_ACT_STANDBY_SDDS;
	return -EINVAL;
}

static inline int xring_k6_repeater_validate_pairs(const u32 *seq, int cnt, u8 max_reg)
{
	int i;

	if (cnt == 0)
		return 0;
	if (!seq || cnt < 0 || (cnt & 1) != 0)
		return -EINVAL;
	for (i = 0; i < cnt; i += 2) {
		if (seq[i] > 0xFFU || seq[i + 1] > (u32)max_reg)
			return -ERANGE;
	}
	return 0;
}

enum xring_ps5169_mode {
	XRING_PS5169_MODE_NONE   = 0,
	XRING_PS5169_MODE_USB    = 1,
	XRING_PS5169_MODE_DP     = 2,
	XRING_PS5169_MODE_USB_DP = 3,
	XRING_PS5169_MODE_MAX    = 4,
};

struct xring_ps5169_sm {
	bool present;
	u32  op_mode;
	u32  orientation;
	bool enabled;
};

static inline int xring_k6_ps5169_notify_usb_dev(struct xring_ps5169_sm *sm, u32 ort)
{
	if (!sm || ort > 1U)
		return -EINVAL;
	if (!sm->present)
		return -ENODEV;
	if (sm->op_mode > XRING_PS5169_MODE_MAX)
		return -EPROTO;
	sm->orientation = ort;
	if (sm->op_mode == XRING_PS5169_MODE_NONE)
		sm->op_mode = XRING_PS5169_MODE_USB;
	return 0;
}

static inline int xring_k6_ps5169_gadget_bind(struct xring_ps5169_sm *sm, bool *need_cfg)
{
	if (need_cfg)
		*need_cfg = false;
	if (!sm)
		return -EINVAL;
	if (!sm->present)
		return -ENODEV;
	if (sm->op_mode > XRING_PS5169_MODE_MAX)
		return -EPROTO;
	if (sm->op_mode == XRING_PS5169_MODE_USB) {
		sm->enabled = true;
		if (need_cfg)
			*need_cfg = true;
	}
	return 0;
}

static inline int xring_k6_ps5169_gadget_unbind(struct xring_ps5169_sm *sm, bool *need_off)
{
	if (need_off)
		*need_off = false;
	if (!sm)
		return -EINVAL;
	if (!sm->present)
		return -ENODEV;
	if (sm->op_mode > XRING_PS5169_MODE_MAX)
		return -EPROTO;
	if (sm->op_mode == XRING_PS5169_MODE_USB) {
		sm->enabled = false;
		if (need_off)
			*need_off = true;
	}
	return 0;
}

static inline int xring_k6_pd_dp_connect_event(u32 event, int value, u8 *dp_connected)
{
	if (!dp_connected)
		return -EINVAL;
	if (event == XRING_PD_EVT_DP_CONNECT)
		*dp_connected = (value != 0) ? 1U : 0U;
	return 0;
}

/* =========================================================================
 * 4. Tail Drivers: NPU Freq SMC, HPC Power Status, NuVolta, Thermal
 * ========================================================================= */
#define XRING_NPU_SMC_PROFILE_INFO      0xC3002501U
#define XRING_NPU_SMC_USAGE_SHM         0xC3002502U
#define XRING_NPU_USAGE_SHM_KEY         0x5F375A87U
#define XRING_NPU_USAGE_SHM_MIN_SIZE    0x80U
#define XRING_NPU_USAGE_MAX_OPPS        8U
#define XRING_NPU_USAGE_TICK_DIV        2730375ULL

struct xring_npu_profile_info {
	u32 cur_profile;
	u32 min_profile;
	u32 max_profile;
	u32 vote_mask;
};

struct xring_npu_usage_shm {
	u32 count;                                /* +0x00: <= 8 */
	u32 freqs[XRING_NPU_USAGE_MAX_OPPS];      /* +0x04..+0x23 */
	u32 reserved_24[7];                       /* +0x24..+0x3f */
	u64 ticks[XRING_NPU_USAGE_MAX_OPPS];      /* +0x40..+0x7f */
};

XRING_K6_STATIC_ASSERT(sizeof(struct xring_npu_profile_info) == 16,
		       "npu_profile_info must be 16 bytes");
XRING_K6_STATIC_ASSERT(sizeof(struct xring_npu_usage_shm) == 0x80,
		       "npu_usage_shm must be 128 bytes (0x80)");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_npu_usage_shm, freqs) == 0x04,
		       "npu_usage_shm.freqs at +0x04");
XRING_K6_STATIC_ASSERT(offsetof(struct xring_npu_usage_shm, ticks) == 0x40,
		       "npu_usage_shm.ticks at +0x40");

static inline int xring_k6_npu_decode_profile(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4,
					      struct xring_npu_profile_info *out)
{
	if (!out)
		return -EINVAL;
	if (a0 != 0ULL)
		return -ECOMM;
	out->cur_profile = (u32)a1;
	out->min_profile = (u32)a2;
	out->max_profile = (u32)a3;
	out->vote_mask   = (u32)a4;
	return 0;
}

static inline u64 xring_k6_npu_ticks_to_ms(u64 ticks)
{
	if (ticks > (0xFFFFFFFFFFFFFFFFULL / 1000ULL)) {
		u64 q = ticks / XRING_NPU_USAGE_TICK_DIV;
		u64 r = ticks % XRING_NPU_USAGE_TICK_DIV;

		return q * 1000ULL + (r * 1000ULL) / XRING_NPU_USAGE_TICK_DIV;
	}
	return (ticks * 1000ULL) / XRING_NPU_USAGE_TICK_DIV;
}

static inline int xring_k6_npu_parse_usage_shm(const u8 *buf, size_t len,
					       u32 *count_out,
					       u32 freqs_out[XRING_NPU_USAGE_MAX_OPPS],
					       u64 ms_out[XRING_NPU_USAGE_MAX_OPPS])
{
	u32 cnt = 0U;
	u32 i;

	if (!buf || !count_out || !freqs_out || !ms_out || len < XRING_NPU_USAGE_SHM_MIN_SIZE)
		return -EIO;
	memcpy(&cnt, buf, sizeof(cnt));
	if (cnt > XRING_NPU_USAGE_MAX_OPPS)
		return -EIO;
	for (i = 0U; i < cnt; i++) {
		u32 fq = 0U;
		u64 tk = 0ULL;

		memcpy(&fq, buf + 0x04U + (size_t)i * 4U, sizeof(fq));
		memcpy(&tk, buf + 0x40U + (size_t)i * 8U, sizeof(tk));
		freqs_out[i] = fq;
		ms_out[i] = xring_k6_npu_ticks_to_ms(tk);
	}
	*count_out = cnt;
	return 0;
}

/* xring-hpc NPU status word: bits [3:2] state, bits [19:18] (0xc0000) write-enable */
#define XRING_HPC_NPU_STAT_SHIFT   2U
#define XRING_HPC_NPU_STAT_MASK    0x3U
#define XRING_HPC_NPU_STAT_WE      0x000C0000U

static inline u32 xring_k6_hpc_extract_npu_status(u32 reg_val)
{
	return (reg_val >> XRING_HPC_NPU_STAT_SHIFT) & XRING_HPC_NPU_STAT_MASK;
}

static inline bool xring_k6_hpc_can_powerup(u32 reg_val)
{
	return xring_k6_hpc_extract_npu_status(reg_val) < 2U;
}

static inline bool xring_k6_hpc_can_powerdown(u32 reg_val)
{
	return xring_k6_hpc_extract_npu_status(reg_val) == 1U;
}

static inline u32 xring_k6_hpc_encode_npu_status(u32 status)
{
	return ((status & XRING_HPC_NPU_STAT_MASK) << XRING_HPC_NPU_STAT_SHIFT) |
	       XRING_HPC_NPU_STAT_WE;
}

/* mi_thermal_interface ipa_cdev_limits parser: "cpu0:%u cpu2:%u cpu4:%u cpu8:%u gpu:%u" */
struct xring_ipa_cdev_limits {
	u32 cpu0;
	u32 cpu2;
	u32 cpu4;
	u32 cpu8;
	u32 gpu;
};

static inline int xring_k6_parse_u32_token(const char *s, const char *prefix,
					   u32 *out, const char **end_out)
{
	size_t plen = strlen(prefix);
	u64 acc = 0ULL;
	const char *p = s;

	while (*p == ' ' || *p == '\t')
		p++;
	if (strncmp(p, prefix, plen) != 0)
		return -EINVAL;
	p += plen;
	if (*p < '0' || *p > '9')
		return -EINVAL;
	while (*p >= '0' && *p <= '9') {
		acc = acc * 10ULL + (u64)(*p - '0');
		if (acc > 0xFFFFFFFFULL)
			return -ERANGE;
		p++;
	}
	*out = (u32)acc;
	*end_out = p;
	return 0;
}

static inline int xring_k6_thermal_parse_ipa_limits(const char *buf,
						    struct xring_ipa_cdev_limits *out)
{
	const char *p;
	struct xring_ipa_cdev_limits tmp;
	int rc;

	if (!buf || !out)
		return -EINVAL;
	memset(&tmp, 0, sizeof(tmp));
	p = buf;
	rc = xring_k6_parse_u32_token(p, "cpu0:", &tmp.cpu0, &p);
	if (rc)
		return rc;
	rc = xring_k6_parse_u32_token(p, "cpu2:", &tmp.cpu2, &p);
	if (rc)
		return rc;
	rc = xring_k6_parse_u32_token(p, "cpu4:", &tmp.cpu4, &p);
	if (rc)
		return rc;
	rc = xring_k6_parse_u32_token(p, "cpu8:", &tmp.cpu8, &p);
	if (rc)
		return rc;
	rc = xring_k6_parse_u32_token(p, "gpu:", &tmp.gpu, &p);
	if (rc)
		return rc;
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	if (*p != '\0')
		return -EINVAL;
	*out = tmp;
	return 0;
}

/* =========================================================================
 * Part 6: K-6.5a OS4 xring,dpu-cmdlist DT & 2-Channel WFD Contract Helpers
 * ========================================================================= */
#define XRING_K6_CMDLIST_DEFAULT_ALIGN   16U
#define XRING_K6_CMDLIST_MAX_CHANNELS    32U
#define XRING_K6_WFD_TLB_COUNT           3U
#define XRING_K6_WFD_TLB_REG_OFFSET      0xC104U
#define XRING_K6_XPLAYER_EVENT_VSYNC     1U
#define XRING_K6_XPLAYER_EVENT_FRM_BEGIN 2U
#define XRING_K6_XPLAYER_EVENT_FRM_DONE  3U

static inline int xring_k6_cmdlist_validate_dt(const char *prefix,
					       u64 reg_base, u32 reg_len,
					       u32 ch_cnt, u32 mem_align_in,
					       u32 *mem_align_out)
{
	if (!prefix || !mem_align_out)
		return -EINVAL;
	if (strcmp(prefix, "dpu") != 0 && strcmp(prefix, "veu") != 0)
		return -EINVAL;
	if (reg_base == 0ULL || reg_len == 0U)
		return -EINVAL;
	if (ch_cnt == 0U || ch_cnt > XRING_K6_CMDLIST_MAX_CHANNELS)
		return -EINVAL;
	*mem_align_out = (mem_align_in == 0U) ? XRING_K6_CMDLIST_DEFAULT_ALIGN : mem_align_in;
	return 0;
}

static inline int xring_k6_cmdlist_validate_offsets(u32 reg_len,
						    u32 cmdlist_offset,
						    u32 ctl_top_offset)
{
	if (reg_len == 0U)
		return -EINVAL;
	if (cmdlist_offset >= reg_len || ctl_top_offset >= reg_len)
		return -EINVAL;
	return 0;
}

static inline u32 xring_k6_wfd_event_slot(bool is_source)
{
	return is_source ? 0U : 1U;
}

static inline u32 xring_k6_wfd_event_dispatch_slot(u32 ev)
{
	return (ev == XRING_K6_XPLAYER_EVENT_VSYNC) ? 1U : 0U;
}

static inline u32 xring_k6_wfd_tlb_word0(void)
{
	return (XRING_K6_WFD_TLB_REG_OFFSET >> 2) | (0xFFFU << 19);
}

static inline int xring_k6_wfd_encode_tlb_words(u64 tlb_pa, u32 out_words[4])
{
	if (!out_words)
		return -EINVAL;
	out_words[0] = xring_k6_wfd_tlb_word0();
	out_words[1] = (u32)(tlb_pa & 0xFFFFFFFFULL);
	out_words[2] = (u32)(tlb_pa >> 32);
	out_words[3] = (u32)(tlb_pa & 0xFFFFFFFFULL);
	return 0;
}

static inline int xring_k6_wfd_next_tlb_index(u32 *cursor_io, int *tlb_idx_out)
{
	if (!cursor_io || !tlb_idx_out)
		return -EINVAL;
	*tlb_idx_out = (int)(*cursor_io % XRING_K6_WFD_TLB_COUNT);
	*cursor_io = (*cursor_io + 1U) % XRING_K6_WFD_TLB_COUNT;
	return 0;
}

/* xring-ade xplayer kfifo + dma_buf refcount, kref & remove lifecycle model */
#define XRING_K6_XPLAYER_INFO_ENC_SLICE  0U
#define XRING_K6_XPLAYER_FLAG_SINK       0x1U
#define XRING_K6_XPLAYER_FLAG_SOURCE     0x2U
#define XRING_K6_XPLAYER_FLAG_EVENT      0x4U
#define XRING_K6_XPLAYER_FIFO_BYTES      1024U
#define XRING_K6_XPLAYER_ENTRY_BYTES     40U
#define XRING_K6_XPLAYER_MAX_ENTRIES     (XRING_K6_XPLAYER_FIFO_BYTES / XRING_K6_XPLAYER_ENTRY_BYTES)

struct xring_k6_xplayer_dmabuf_ref {
	s32  refcnt;
	bool freed;
	bool uaf;
};

struct xring_k6_xplayer_fifo_entry {
	u32 type;
	struct xring_k6_xplayer_dmabuf_ref *buf;
};

struct xring_k6_xplayer_fifo_model {
	bool chrdev_registered;
	bool kfifo_inited;
	bool released;
	bool removing;
	u32  flags;
	s32  priv_refcnt;
	bool priv_freed;
	bool priv_uaf;
	u32  head;
	u32  count;
	u32  used_bytes;
	struct xring_k6_xplayer_fifo_entry entries[XRING_K6_XPLAYER_MAX_ENTRIES];
};

static inline void xring_k6_xplayer_buf_init(struct xring_k6_xplayer_dmabuf_ref *b)
{
	if (!b)
		return;
	b->refcnt = 1;
	b->freed = false;
	b->uaf = false;
}

static inline void xring_k6_xplayer_buf_get(struct xring_k6_xplayer_dmabuf_ref *b)
{
	if (!b)
		return;
	if (b->freed || b->refcnt <= 0) {
		b->uaf = true;
		return;
	}
	b->refcnt++;
}

static inline void xring_k6_xplayer_buf_put(struct xring_k6_xplayer_dmabuf_ref *b)
{
	if (!b)
		return;
	if (b->freed || b->refcnt <= 0) {
		b->uaf = true;
		return;
	}
	b->refcnt--;
	if (b->refcnt == 0)
		b->freed = true;
}

static inline void xring_k6_xplayer_fifo_init(struct xring_k6_xplayer_fifo_model *f)
{
	if (!f)
		return;
	memset(f, 0, sizeof(*f));
	f->chrdev_registered = true;
	f->kfifo_inited = true;
	f->released = false;
	f->removing = false;
	f->flags = XRING_K6_XPLAYER_FLAG_SOURCE | XRING_K6_XPLAYER_FLAG_EVENT;
	f->priv_refcnt = 1;
}

static inline int xring_k6_xplayer_slice_init_flags(struct xring_k6_xplayer_fifo_model *f,
						    u32 flags)
{
	if (!f || flags == 0U)
		return -EINVAL;
	if (f->removing)
		return -ENODEV;
	if (f->flags != 0U)
		return -EBUSY;
	f->flags = flags;
	f->kfifo_inited = (flags & (XRING_K6_XPLAYER_FLAG_SOURCE | XRING_K6_XPLAYER_FLAG_EVENT)) != 0U;
	f->released = false;
	return 0;
}

static inline int xring_k6_xplayer_enqueue_slice(struct xring_k6_xplayer_fifo_model *f,
						 struct xring_k6_xplayer_dmabuf_ref *buf)
{
	u32 tail;

	if (!f || !buf)
		return -EINVAL;
	xring_k6_xplayer_buf_get(buf);
	if (!f->kfifo_inited || f->released ||
	    (f->flags & XRING_K6_XPLAYER_FLAG_SOURCE) == 0U) {
		xring_k6_xplayer_buf_put(buf);
		return -EINVAL;
	}
	if ((XRING_K6_XPLAYER_FIFO_BYTES - f->used_bytes) < XRING_K6_XPLAYER_ENTRY_BYTES ||
	    f->count >= XRING_K6_XPLAYER_MAX_ENTRIES) {
		xring_k6_xplayer_buf_put(buf);
		return -ENOSPC;
	}
	tail = (f->head + f->count) % XRING_K6_XPLAYER_MAX_ENTRIES;
	f->entries[tail].type = XRING_K6_XPLAYER_INFO_ENC_SLICE;
	f->entries[tail].buf = buf;
	f->count++;
	f->used_bytes += XRING_K6_XPLAYER_ENTRY_BYTES;
	return 0;
}

static inline int xring_k6_xplayer_enqueue_event(struct xring_k6_xplayer_fifo_model *f,
						 u32 ev_type)
{
	u32 tail;

	if (!f || ev_type == XRING_K6_XPLAYER_INFO_ENC_SLICE)
		return -EINVAL;
	if (!f->kfifo_inited || f->released ||
	    (f->flags & XRING_K6_XPLAYER_FLAG_EVENT) == 0U)
		return -EINVAL;
	if ((XRING_K6_XPLAYER_FIFO_BYTES - f->used_bytes) < XRING_K6_XPLAYER_ENTRY_BYTES ||
	    f->count >= XRING_K6_XPLAYER_MAX_ENTRIES)
		return -ENOSPC;
	tail = (f->head + f->count) % XRING_K6_XPLAYER_MAX_ENTRIES;
	f->entries[tail].type = ev_type;
	f->entries[tail].buf = NULL;
	f->count++;
	f->used_bytes += XRING_K6_XPLAYER_ENTRY_BYTES;
	return 0;
}

static inline int xring_k6_xplayer_read_consume(struct xring_k6_xplayer_fifo_model *f,
						bool fd_alloc_ok,
						struct xring_k6_xplayer_fifo_entry *out)
{
	struct xring_k6_xplayer_fifo_entry ent;

	if (!f || !out)
		return -EINVAL;
	if (!f->kfifo_inited || f->released)
		return -EINVAL;
	if (f->count == 0U)
		return 0;
	ent = f->entries[f->head];
	f->head = (f->head + 1U) % XRING_K6_XPLAYER_MAX_ENTRIES;
	f->count--;
	f->used_bytes -= XRING_K6_XPLAYER_ENTRY_BYTES;
	if (ent.type == XRING_K6_XPLAYER_INFO_ENC_SLICE) {
		if (!ent.buf)
			return -EINVAL;
		if (ent.buf->freed || ent.buf->refcnt <= 0) {
			ent.buf->uaf = true;
			return -EFAULT;
		}
		if (!fd_alloc_ok) {
			xring_k6_xplayer_buf_put(ent.buf);
			return -EMFILE;
		}
	}
	*out = ent;
	return 1;
}

static inline int xring_k6_xplayer_read_blocking_step(struct xring_k6_xplayer_fifo_model *f,
						      bool nonblock,
						      bool fd_alloc_ok,
						      struct xring_k6_xplayer_fifo_entry *out)
{
	if (!f || !out)
		return -EINVAL;
	if (f->priv_freed || f->priv_refcnt <= 0) {
		f->priv_uaf = true;
		return -EFAULT;
	}
	if (!f->kfifo_inited || f->released)
		return f->removing ? 0 : -EINVAL;
	if (f->count == 0U)
		return nonblock ? 0 : -EAGAIN; /* blocking reader loops instead of spurious EOF */
	return xring_k6_xplayer_read_consume(f, fd_alloc_ok, out);
}

static inline u32 xring_k6_xplayer_deinit_drain(struct xring_k6_xplayer_fifo_model *f)
{
	u32 drained_bufs = 0U;

	if (!f)
		return 0U;
	f->flags = 0U;
	f->released = true;
	if (!f->kfifo_inited)
		return 0U;
	f->kfifo_inited = false;
	while (f->count > 0U) {
		struct xring_k6_xplayer_fifo_entry ent = f->entries[f->head];

		f->head = (f->head + 1U) % XRING_K6_XPLAYER_MAX_ENTRIES;
		f->count--;
		f->used_bytes -= XRING_K6_XPLAYER_ENTRY_BYTES;
		if (ent.type == XRING_K6_XPLAYER_INFO_ENC_SLICE && ent.buf) {
			xring_k6_xplayer_buf_put(ent.buf);
			drained_bufs++;
		}
	}
	return drained_bufs;
}

static inline int xring_k6_xplayer_remove_order(struct xring_k6_xplayer_fifo_model *f,
						bool chrdev_first,
						bool concurrent_open_reinit)
{
	if (!f)
		return -EINVAL;
	if (chrdev_first) {
		f->chrdev_registered = false;
		f->removing = true;
		(void)xring_k6_xplayer_deinit_drain(f);
		if (concurrent_open_reinit &&
		    xring_k6_xplayer_slice_init_flags(f, XRING_K6_XPLAYER_FLAG_SOURCE) == 0)
			return -EBUSY;
		return (f->kfifo_inited || f->count != 0U) ? -EBUSY : 0;
	}
	(void)xring_k6_xplayer_deinit_drain(f);
	if (concurrent_open_reinit && f->chrdev_registered) {
		f->kfifo_inited = true;
		f->released = false;
	}
	f->chrdev_registered = false;
	return (f->kfifo_inited || f->count != 0U) ? -EBUSY : 0;
}

static inline int xring_k6_xplayer_unbind_with_open_reader(struct xring_k6_xplayer_fifo_model *f,
							   bool use_kref)
{
	struct xring_k6_xplayer_fifo_entry ent;
	int rd_rc;

	if (!f)
		return -EINVAL;
	/* Open fd takes a kref when kref lifetime is active */
	if (use_kref)
		f->priv_refcnt++;
	/* Driver remove/unbind unregisters chrdev, marks removing, drains, drops probe ref */
	f->chrdev_registered = false;
	f->removing = true;
	(void)xring_k6_xplayer_deinit_drain(f);
	f->priv_refcnt--;
	if (f->priv_refcnt == 0)
		f->priv_freed = true;
	/* Woken blocking reader finishes wait & observes EOF (or UAF if devm freed priv) */
	rd_rc = xring_k6_xplayer_read_blocking_step(f, false, true, &ent);
	if (rd_rc != 0)
		return rd_rc;
	/* Existing open fd attempting SLICE_INIT after unbind must fail with -ENODEV */
	if (xring_k6_xplayer_slice_init_flags(f, XRING_K6_XPLAYER_FLAG_SOURCE) != -ENODEV)
		return -EBUSY;
	/* close(fd) releases last kref cleanly */
	if (use_kref) {
		f->priv_refcnt--;
		if (f->priv_refcnt == 0)
			f->priv_freed = true;
	}
	return (f->priv_freed && !f->priv_uaf) ? 0 : -EFAULT;
}

#endif /* _XRING_K6_LOGIC_H_ */
