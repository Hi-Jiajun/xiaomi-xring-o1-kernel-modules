/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * XRING O1 K-5 Independent Pure-Logic Cores (VPU Codec & Audio ASoC/ADSP)
 *
 * Dual-environment header (Linux 6.18.32-4k kernel + host C11 L1 4-mode
 * unit tests + native KUnit + L3 golden binary replay) covering:
 *   1. xring_vdec : 2MiB VCMD pool tail 0x1fc000 + main_off + 0x4d4 (swreg[309])
 *                   hw_build_id poison detection & auto-refresh state machine
 *                   (eliminates cross-session dret=-27 after AXI/SMMU bus error),
 *                   IOCTL 0xc008762e (release_owners) / 0xc008762f (remove_owner)
 *                   with exact OS4 64-bucket hash, multi-level power/DVFS + low-temp clamp.
 *   2. xring_venc : IOCTL 0x40086b36 80B vcmd_core_reg_wr_cfg validation,
 *                   type bitmask 0x0c5f, submod mapping {1,1,1,5,3,0,6,0,0,0,8,0},
 *                   overflow-safe reg_id + reg_num <= (io_size >> 2), DVFS + low-temp clamp.
 *   3. xring_audio_asoc : /dev/xring_audio_cal IOCTL 0xc00843df (32B ctx -> 48B
 *                   scene_content -> 40B pipeline_ctx, cal_type mask 0x43,
 *                   stream mask 0xfd7f, 1MiB CAL SHM bound) & 0xc00843e4
 *                   (get_device_snd_type), 6-segment static SHM adjacency,
 *                   16KiB dual-ring mailbox (12 + 28 x 256B), and 39B/129B/79B/25B
 *                   ADSP IPC wire frames.
 *   4. xring_audio_hw_third : CS47L92 BCLK FLL1 clock params (48k*64 -> 98.304MHz)
 *                   and CS35L43 SmartPA speaker calibration safety window (VBST <= 64%).
 *
 * All offsets, bitmasks, IOCTL numbers, and tables are anchored directly to
 * OS4.0.5.0 disassembly and reconstructed o2s base.dts (zero proprietary code).
 */
#ifndef _XRING_K5_LOGIC_H_
#define _XRING_K5_LOGIC_H_

#ifndef _XRING_K5_STANDALONE_TYPES_
#include "xring_o1_abi_contracts.h"
#endif

#ifdef __KERNEL__
#include <linux/build_bug.h>
#include <linux/errno.h>
#include <linux/ioctl.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/types.h>
#ifndef XRING_K5_STATIC_ASSERT
#define XRING_K5_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#endif
#ifndef XRING_K5_PACKED
#define XRING_K5_PACKED __packed
#endif
#else
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef _XRING_K5_STANDALONE_TYPES_
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;
#endif
#ifndef XRING_K5_STATIC_ASSERT
#define XRING_K5_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif
#ifndef XRING_K5_PACKED
#define XRING_K5_PACKED __attribute__((packed))
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef EIO
#define EIO 5
#endif
#ifndef EFAULT
#define EFAULT 14
#endif
#ifndef ENOMEM
#define ENOMEM 12
#endif
#ifndef ENOENT
#define ENOENT 2
#endif
#ifndef ERANGE
#define ERANGE 34
#endif
#ifndef ENODEV
#define ENODEV 19
#endif
#ifndef ENOTTY
#define ENOTTY 25
#endif
#ifndef EOVERFLOW
#define EOVERFLOW 75
#endif
#ifndef EBUSY
#define EBUSY 16
#endif
#endif

/* =========================================================================
 * Part 1: VPU Decoder (xring_vdec.ko) Pool, hw_build_id Guard, IOCTLs & DVFS
 * ========================================================================= */
#define XRING_K5_VDEC_POOL_TOTAL_SIZE      0x200000U  /* 2 MiB coherent DMA pool */
#define XRING_K5_VDEC_CMDBUF_POOL_SIZE     0x0fe000U  /* 1 MiB - 8 KiB */
#define XRING_K5_VDEC_STATUS_POOL_OFF      0x0fe000U
#define XRING_K5_VDEC_REGBUF_POOL_OFF      0x1fc000U  /* 2 * 0xfe000 tail page */
#define XRING_K5_VDEC_REGBUF_POOL_SIZE     0x004000U  /* 16 KiB */
#define XRING_K5_VDEC_MAIN_OFF_DEFAULT     0x000800U  /* base.dts:4108 */
#define XRING_K5_VDEC_HW_BUILD_ID_SWREG    309U
#define XRING_K5_VDEC_HW_BUILD_ID_OFF      0x0004d4U  /* 309 * 4 */
#define XRING_K5_VDEC_HW_BUILD_ID_VC9000D  0x001fdeU
#define XRING_K5_VDEC_HW_BUILD_ID_2020_MSK 0x00ffffU
#define XRING_K5_VDEC_HW_BUILD_ID_2020_VAL 0x002020U
#define XRING_K5_VDEC_HW_ID_VCMD           0x4342U
#define XRING_K5_VDEC_HW_ID_VCD            0x9001U
#define XRING_K5_VDEC_SWREG_SYNTH0         50U
#define XRING_K5_VDEC_SWREG_SYNTH1         54U
#define XRING_K5_VDEC_SWREG_FUSE           56U

#define XRING_K5_VDEC_IOCTL_RELEASE_OWNERS 0xc008762eU /* _IOWR('v', 46, unsigned long) */
#define XRING_K5_VDEC_IOCTL_REMOVE_OWNER   0xc008762fU /* _IOWR('v', 47, unsigned long) */
#define XRING_K5_VDEC_OWNER_HASH_BITS      6U
#define XRING_K5_VDEC_OWNER_HASH_BUCKETS   (1U << XRING_K5_VDEC_OWNER_HASH_BITS) /* 64 */
#define XRING_K5_VDEC_HASH32_GOLDEN        0x80b583ebU
#define XRING_K5_VDEC_HASH64_GOLDEN        0x61c8864680b583ebULL

#define XRING_K5_VPU_DVFS_LEVELS           3U
#define XRING_K5_VDEC_BITRATE_FORMATS      8U
#define XRING_K5_VDEC_LOW_TEMP_RATE_HZ     0x18e70000U /* 417,792,000 Hz (base.dts:4091) */
#define XRING_K5_VDEC_WORK_RATE_HZ         0x18e71f40U /* base.dts:4089 */
#define XRING_K5_VDEC_DEFAULT_RATE_HZ      0x018e7000U /* base.dts:4090 */
#define XRING_K5_VDEC_CLK_MIN_HZ           0x109a0000U /* base.dts:4092 */
#define XRING_K5_VDEC_CLK_MID_HZ           0x18e70000U
#define XRING_K5_VDEC_CLK_MAX_HZ           0x31ce0000U

XRING_K5_STATIC_ASSERT(2U * XRING_K5_VDEC_CMDBUF_POOL_SIZE == XRING_K5_VDEC_REGBUF_POOL_OFF,
		       "vdec regbuf tail must start at 0x1fc000");
XRING_K5_STATIC_ASSERT(XRING_K5_VDEC_REGBUF_POOL_OFF + XRING_K5_VDEC_REGBUF_POOL_SIZE ==
		       XRING_K5_VDEC_POOL_TOTAL_SIZE,
		       "vdec pool segments must total 2 MiB");
XRING_K5_STATIC_ASSERT(XRING_K5_VDEC_HW_BUILD_ID_SWREG * 4U == XRING_K5_VDEC_HW_BUILD_ID_OFF,
		       "swreg[309] must equal byte offset 0x4d4");
XRING_K5_STATIC_ASSERT(XRING_K5_VDEC_OWNER_HASH_BUCKETS == 64U,
		       "vdec owner hash table must have 64 buckets");

enum xring_k5_bid_refresh_result {
	XRING_K5_BID_HEALTHY         = 0,
	XRING_K5_BID_REFRESHED_MMIO  = 1,
	XRING_K5_BID_RESTORED_GOLDEN = 2,
};

struct xring_k5_vdec_bid_state {
	u32 golden_hw_build_id;
	u32 golden_vcd_hwid;
	u32 golden_vcmd_hwid;
	u32 golden_synth50;
	u32 golden_synth54;
	u32 golden_fuse56;
	u8  golden_valid;
	u8  dirty;
	u16 reserved;
	u32 last_corrupted_bid;
	u64 bus_err_count;
	u64 recover_count;
	u64 mmio_refresh_count;
	u64 golden_restore_count;
	u64 unrecoverable_count;
};

static inline void xring_k5_vdec_bid_init(struct xring_k5_vdec_bid_state *st)
{
	if (!st)
		return;
	memset(st, 0, sizeof(*st));
}

static inline bool xring_k5_vdec_bid_known_valid(u32 bid)
{
	if (bid == 0U || bid == 0xffffffffU)
		return false;
	if (bid == XRING_K5_VDEC_HW_BUILD_ID_VC9000D)
		return true;
	if ((bid & XRING_K5_VDEC_HW_BUILD_ID_2020_MSK) == XRING_K5_VDEC_HW_BUILD_ID_2020_VAL &&
	    (bid >> 16) != 0xffffU)
		return true;
	return false;
}

static inline bool xring_k5_vdec_regbuf_range_ok(u32 reg_mem_bytes, u32 main_off)
{
	u64 end;

	if ((main_off & 0x3U) != 0U)
		return false;
	end = (u64)main_off + (u64)XRING_K5_VDEC_HW_BUILD_ID_OFF + sizeof(u32);
	return end <= (u64)reg_mem_bytes;
}

/*
 * Latch the known-good hardware identity snapshot right after initial VCMD
 * read_main_module_all_registers() during probe. Accepts known XRING O1 build
 * IDs (0x1fde or 0x????2020) or any non-zero/non-0xffffffff ID paired with a
 * genuine VC9000D VCD_HW_ID (0x9001xxxx) in swreg[0].
 */
static inline int xring_k5_vdec_bid_latch(struct xring_k5_vdec_bid_state *st,
					  const u32 *reg_mem_va,
					  u32 reg_mem_bytes,
					  u32 vcmd_off,
					  u32 main_off)
{
	u32 base_idx;
	u32 vcmd_hwid;
	u32 vcd_hwid;
	u32 bid;

	if (!st || !reg_mem_va)
		return -EINVAL;
	if ((vcmd_off & 0x3U) != 0U || (u64)vcmd_off + sizeof(u32) > (u64)reg_mem_bytes)
		return -EINVAL;
	if (!xring_k5_vdec_regbuf_range_ok(reg_mem_bytes, main_off))
		return -EINVAL;

	vcmd_hwid = reg_mem_va[vcmd_off >> 2];
	base_idx = main_off >> 2;
	vcd_hwid = reg_mem_va[base_idx + 0U];
	bid = reg_mem_va[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG];

	if (bid == 0U || bid == 0xffffffffU)
		return -EIO;
	if (!xring_k5_vdec_bid_known_valid(bid) &&
	    ((vcd_hwid >> 16) != XRING_K5_VDEC_HW_ID_VCD))
		return -EIO;

	st->golden_hw_build_id = bid;
	st->golden_vcd_hwid = vcd_hwid;
	st->golden_vcmd_hwid = vcmd_hwid;
	st->golden_synth50 = reg_mem_va[base_idx + XRING_K5_VDEC_SWREG_SYNTH0];
	st->golden_synth54 = reg_mem_va[base_idx + XRING_K5_VDEC_SWREG_SYNTH1];
	st->golden_fuse56 = reg_mem_va[base_idx + XRING_K5_VDEC_SWREG_FUSE];
	st->golden_valid = 1U;
	st->dirty = 0U;
	return 0;
}

static inline void xring_k5_vdec_bid_mark_bus_err(struct xring_k5_vdec_bid_state *st)
{
	if (!st)
		return;
	st->bus_err_count++;
	st->dirty = 1U;
}

/*
 * Check and atomically refresh main_regs_va[309] (0x1fc000 + main_off + 0x4d4)
 * plus key fuse/identity registers (swreg[0, 50, 54, 56]) after a bus error,
 * ASIC/VCMD reset, watchdog abort, or new session query.
 * Caller must hold an IRQ-safe spinlock (spin_lock_irqsave).
 *
 * Returns:
 *   XRING_K5_BID_HEALTHY (0)         - tail page intact and clean
 *   XRING_K5_BID_REFRESHED_MMIO (1)  - rewritten from live MMIO swreg[309]
 *   XRING_K5_BID_RESTORED_GOLDEN (2) - MMIO unavailable/invalid; restored from boot snapshot
 *   -EINVAL                          - NULL pointer, misaligned, or OOB main_off
 *   -EIO                             - corrupted/dirty and neither MMIO nor golden valid
 */
static inline int xring_k5_vdec_bid_check_and_refresh(struct xring_k5_vdec_bid_state *st,
						      u32 *reg_mem_va,
						      u32 reg_mem_bytes,
						      u32 main_off,
						      bool allow_mmio,
						      u32 mmio_bid_val,
						      u32 mmio_vcd_val)
{
	u32 base_idx;
	u32 cur_bid;
	u32 target_bid = 0U;
	bool mmio_usable = false;
	bool identity_clobbered = false;

	if (!st || !reg_mem_va)
		return -EINVAL;
	if (!xring_k5_vdec_regbuf_range_ok(reg_mem_bytes, main_off))
		return -EINVAL;

	base_idx = main_off >> 2;
	cur_bid = reg_mem_va[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG];

	if (allow_mmio && mmio_bid_val != 0U && mmio_bid_val != 0xffffffffU) {
		if (st->golden_valid) {
			/* Accept live MMIO if it matches the latched silicon ID or known valid ID */
			if (mmio_bid_val == st->golden_hw_build_id)
				mmio_usable = true;
		} else if (xring_k5_vdec_bid_known_valid(mmio_bid_val) ||
			   ((mmio_vcd_val >> 16) == XRING_K5_VDEC_HW_ID_VCD)) {
			mmio_usable = true;
			st->golden_hw_build_id = mmio_bid_val;
			if (mmio_vcd_val != 0U && mmio_vcd_val != 0xffffffffU)
				st->golden_vcd_hwid = mmio_vcd_val;
			st->golden_valid = 1U;
		}
	}

	if (mmio_usable) {
		target_bid = mmio_bid_val;
	} else if (st->golden_valid) {
		target_bid = st->golden_hw_build_id;
	} else {
		st->unrecoverable_count++;
		return -EIO;
	}

	if (cur_bid != target_bid) {
		st->last_corrupted_bid = cur_bid;
		identity_clobbered = true;
	}
	if (st->golden_vcd_hwid != 0U && reg_mem_va[base_idx + 0U] != st->golden_vcd_hwid)
		identity_clobbered = true;
	if (st->golden_synth50 != 0U &&
	    reg_mem_va[base_idx + XRING_K5_VDEC_SWREG_SYNTH0] != st->golden_synth50)
		identity_clobbered = true;
	if (st->golden_synth54 != 0U &&
	    reg_mem_va[base_idx + XRING_K5_VDEC_SWREG_SYNTH1] != st->golden_synth54)
		identity_clobbered = true;
	if (st->golden_fuse56 != 0U &&
	    reg_mem_va[base_idx + XRING_K5_VDEC_SWREG_FUSE] != st->golden_fuse56)
		identity_clobbered = true;

	if (!identity_clobbered && !st->dirty)
		return XRING_K5_BID_HEALTHY;

	reg_mem_va[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = target_bid;
	if (st->golden_vcd_hwid != 0U)
		reg_mem_va[base_idx + 0U] =
			(mmio_usable && ((mmio_vcd_val >> 16) == XRING_K5_VDEC_HW_ID_VCD)) ?
			mmio_vcd_val : st->golden_vcd_hwid;
	if (st->golden_synth50 != 0U)
		reg_mem_va[base_idx + XRING_K5_VDEC_SWREG_SYNTH0] = st->golden_synth50;
	if (st->golden_synth54 != 0U)
		reg_mem_va[base_idx + XRING_K5_VDEC_SWREG_SYNTH1] = st->golden_synth54;
	if (st->golden_fuse56 != 0U)
		reg_mem_va[base_idx + XRING_K5_VDEC_SWREG_FUSE] = st->golden_fuse56;

	if (identity_clobbered)
		st->recover_count++;

	if (mmio_usable) {
		st->mmio_refresh_count++;
		st->dirty = 0U;
		return XRING_K5_BID_REFRESHED_MMIO;
	}

	st->golden_restore_count++;
	/* If MMIO read was attempted and returned bogus data mid-reset, keep dirty.
	 * When allow_mmio is false (e.g. power-gated or IOCTL query path), preserve
	 * any pre-existing dirty=1 so the next powered-on reset still re-verifies
	 * directly against live silicon MMIO.
	 */
	if (allow_mmio)
		st->dirty = 1U;
	return XRING_K5_BID_RESTORED_GOLDEN;
}

/*
 * Exact OS4.0.5.0 xring_vdec.ko::xring_vdec_clk_mgr_remove_owner hash bucket
 * (disassembly 0x158f0..0x15914):
 *   w8 = (u32)owner * 0x80b583ebU;
 *   x8 = (u64)w8 * 0x61c8864680b583ebULL;
 *   bucket = (u32)(x8 >> 58);  // 0..63
 */
static inline u32 xring_k5_vdec_owner_hash_os4(u64 owner)
{
	u32 h32 = (u32)((u32)owner * XRING_K5_VDEC_HASH32_GOLDEN);
	u64 h64 = (u64)h32 * XRING_K5_VDEC_HASH64_GOLDEN;

	return (u32)(h64 >> (64U - XRING_K5_VDEC_OWNER_HASH_BITS));
}

/* Direct 64-bit golden-ratio hash variant (owner * 0x61c8864680b583ebULL) >> 58 */
static inline u32 xring_k5_vdec_owner_hash64(u64 owner)
{
	return (u32)((owner * XRING_K5_VDEC_HASH64_GOLDEN) >>
		     (64U - XRING_K5_VDEC_OWNER_HASH_BITS));
}

static inline int xring_k5_parse_enable_str(const char *s, bool *out_en)
{
	if (!s || !out_en)
		return -EINVAL;
	if (strcmp(s, "enable") == 0) {
		*out_en = true;
		return 0;
	}
	if (strcmp(s, "disable") == 0) {
		*out_en = false;
		return 0;
	}
	return -EINVAL;
}

/*
 * OS4.0.5.0 base.dts power-levels-array string domain masks
 * (verified by disassembly of xring_vdec_power_mgr_init / xring_venc_power_mgr_init
 * and reconstructed o2s base.dts:4081, 4121):
 *   - VDEC: "vdec_core", "vdec_subsys", "media1_subsys"
 *   - VENC: "venc_core", "venc_subsys", "media2_subsys"
 */
#define XRING_K5_VDEC_PWR_BIT_CORE      (1U << 0)
#define XRING_K5_VDEC_PWR_BIT_SUBSYS    (1U << 1)
#define XRING_K5_VDEC_PWR_BIT_MEDIA1    (1U << 2)

#define XRING_K5_VENC_PWR_BIT_CORE      (1U << 0)
#define XRING_K5_VENC_PWR_BIT_SUBSYS    (1U << 1)
#define XRING_K5_VENC_PWR_BIT_MEDIA2    (1U << 2)

static inline int xring_k5_vdec_parse_power_level(const char *s, u32 *out_bit)
{
	if (!s || !out_bit)
		return -EINVAL;
	if (strcmp(s, "vdec_core") == 0) {
		*out_bit = XRING_K5_VDEC_PWR_BIT_CORE;
		return 0;
	}
	if (strcmp(s, "vdec_subsys") == 0) {
		*out_bit = XRING_K5_VDEC_PWR_BIT_SUBSYS;
		return 0;
	}
	if (strcmp(s, "media1_subsys") == 0) {
		*out_bit = XRING_K5_VDEC_PWR_BIT_MEDIA1;
		return 0;
	}
	return -EINVAL;
}

static inline int xring_k5_venc_parse_power_level(const char *s, u32 *out_bit)
{
	if (!s || !out_bit)
		return -EINVAL;
	if (strcmp(s, "venc_core") == 0) {
		*out_bit = XRING_K5_VENC_PWR_BIT_CORE;
		return 0;
	}
	if (strcmp(s, "venc_subsys") == 0) {
		*out_bit = XRING_K5_VENC_PWR_BIT_SUBSYS;
		return 0;
	}
	if (strcmp(s, "media2_subsys") == 0) {
		*out_bit = XRING_K5_VENC_PWR_BIT_MEDIA2;
		return 0;
	}
	return -EINVAL;
}

struct xring_k5_vpu_dvfs_cfg {
	u32 clk_rate[XRING_K5_VPU_DVFS_LEVELS];
	u32 pixel_level[XRING_K5_VPU_DVFS_LEVELS];
	u32 sec_pixel_level[XRING_K5_VPU_DVFS_LEVELS];
	u32 bitrate[XRING_K5_VDEC_BITRATE_FORMATS];
	u32 sec_bitrate[XRING_K5_VDEC_BITRATE_FORMATS];
	u32 low_temp_rate;
	u32 work_rate;
	u32 default_rate;
	bool has_sec_levels;
	bool bitrate_enabled;
};

static inline void xring_k5_vdec_dvfs_defaults(struct xring_k5_vpu_dvfs_cfg *cfg)
{
	if (!cfg)
		return;
	memset(cfg, 0, sizeof(*cfg));
	cfg->work_rate = XRING_K5_VDEC_WORK_RATE_HZ;
	cfg->default_rate = XRING_K5_VDEC_DEFAULT_RATE_HZ;
	cfg->low_temp_rate = XRING_K5_VDEC_LOW_TEMP_RATE_HZ;
	cfg->clk_rate[0] = XRING_K5_VDEC_CLK_MIN_HZ;
	cfg->clk_rate[1] = XRING_K5_VDEC_CLK_MID_HZ;
	cfg->clk_rate[2] = XRING_K5_VDEC_CLK_MAX_HZ;
	/* base.dts:4093-4096 */
	cfg->pixel_level[0] = 0x13c68000U;
	cfg->pixel_level[1] = 0x1da9c000U;
	cfg->pixel_level[2] = 0x1e285000U;
	cfg->sec_pixel_level[0] = 0x09e34000U;
	cfg->sec_pixel_level[1] = 0x0ed4e000U;
	cfg->sec_pixel_level[2] = 0x0f537000U;
	cfg->bitrate[0] = 0x17cU;
	cfg->bitrate[3] = 0x17cU;
	cfg->bitrate[4] = 0x17cU;
	cfg->bitrate[5] = 0x0beU;
	cfg->bitrate[6] = 0x096U;
	cfg->sec_bitrate[0] = 0x17cU;
	cfg->sec_bitrate[3] = 0x0beU;
	cfg->sec_bitrate[4] = 0x0beU;
	cfg->sec_bitrate[5] = 0x05fU;
	cfg->sec_bitrate[6] = 0x04bU;
	cfg->has_sec_levels = true;
	cfg->bitrate_enabled = true;
}

static inline int xring_k5_vpu_dvfs_select_rate(const struct xring_k5_vpu_dvfs_cfg *cfg,
						u64 total_pixels,
						u32 total_bitrate_mbps,
						u32 fmt_idx,
						bool is_secure,
						bool low_temp,
						u32 *out_rate_hz)
{
	const u32 *px_tbl;
	const u32 *br_tbl;
	u32 selected;

	if (!cfg || !out_rate_hz)
		return -EINVAL;
	if (cfg->clk_rate[0] == 0U || cfg->clk_rate[1] < cfg->clk_rate[0] ||
	    cfg->clk_rate[2] < cfg->clk_rate[1])
		return -EINVAL;

	if (total_pixels == 0ULL && total_bitrate_mbps == 0U) {
		selected = cfg->default_rate ? cfg->default_rate : cfg->clk_rate[0];
	} else {
		px_tbl = (is_secure && cfg->has_sec_levels) ?
			 cfg->sec_pixel_level : cfg->pixel_level;
		if (total_pixels <= (u64)px_tbl[0])
			selected = cfg->clk_rate[0];
		else if (total_pixels <= (u64)px_tbl[1])
			selected = cfg->clk_rate[1];
		else
			selected = cfg->clk_rate[2];

		if (cfg->bitrate_enabled && total_bitrate_mbps > 0U &&
		    fmt_idx < XRING_K5_VDEC_BITRATE_FORMATS) {
			br_tbl = (is_secure && cfg->has_sec_levels) ?
				 cfg->sec_bitrate : cfg->bitrate;
			if (br_tbl[fmt_idx] > 0U && total_bitrate_mbps > br_tbl[fmt_idx])
				selected = cfg->clk_rate[2];
		}
	}

	if (low_temp && cfg->low_temp_rate > 0U && selected > cfg->low_temp_rate)
		selected = cfg->low_temp_rate;

	*out_rate_hz = selected;
	return 0;
}

/* Fixed-capacity 64-bucket owner table for deterministic L1/KUnit validation */
#define XRING_K5_VDEC_MAX_OWNERS 32U
struct xring_k5_vdec_owner_slot {
	u64  owner;
	u64  pixels;
	u32  bitrate_mbps;
	u32  fmt_idx;
	u8   is_secure;
	u8   in_use;
	u8   bucket;
	u8   pad;
};

struct xring_k5_vdec_owner_mgr {
	struct xring_k5_vdec_owner_slot slots[XRING_K5_VDEC_MAX_OWNERS];
	u32 active_count;
	u32 sec_count;
	u32 released_flag;
	u32 wake_count;
	u32 bucket_counts[XRING_K5_VDEC_OWNER_HASH_BUCKETS];
};

static inline void xring_k5_vdec_owner_mgr_init(struct xring_k5_vdec_owner_mgr *mgr)
{
	if (!mgr)
		return;
	memset(mgr, 0, sizeof(*mgr));
}

static inline int xring_k5_vdec_owner_upsert(struct xring_k5_vdec_owner_mgr *mgr,
					     u64 owner,
					     u64 pixels,
					     u32 bitrate_mbps,
					     u32 fmt_idx,
					     bool is_secure)
{
	u32 i;
	int free_idx = -1;
	u32 bkt;

	if (!mgr || owner == 0ULL)
		return -EINVAL;
	if (fmt_idx >= XRING_K5_VDEC_BITRATE_FORMATS)
		return -EINVAL;

	bkt = xring_k5_vdec_owner_hash_os4(owner);
	for (i = 0U; i < XRING_K5_VDEC_MAX_OWNERS; i++) {
		if (mgr->slots[i].in_use) {
			if (mgr->slots[i].owner == owner) {
				if (mgr->slots[i].is_secure && !is_secure && mgr->sec_count > 0U)
					mgr->sec_count--;
				else if (!mgr->slots[i].is_secure && is_secure)
					mgr->sec_count++;
				mgr->slots[i].pixels = pixels;
				mgr->slots[i].bitrate_mbps = bitrate_mbps;
				mgr->slots[i].fmt_idx = fmt_idx;
				mgr->slots[i].is_secure = is_secure ? 1U : 0U;
				return 0;
			}
		} else if (free_idx < 0) {
			free_idx = (int)i;
		}
	}
	if (free_idx < 0)
		return -ENOMEM;

	mgr->slots[free_idx].owner = owner;
	mgr->slots[free_idx].pixels = pixels;
	mgr->slots[free_idx].bitrate_mbps = bitrate_mbps;
	mgr->slots[free_idx].fmt_idx = fmt_idx;
	mgr->slots[free_idx].is_secure = is_secure ? 1U : 0U;
	mgr->slots[free_idx].in_use = 1U;
	mgr->slots[free_idx].bucket = (u8)bkt;
	mgr->active_count++;
	if (is_secure)
		mgr->sec_count++;
	mgr->bucket_counts[bkt]++;
	return 0;
}

/* Matches OS4 0xc008762f (xring_vdec_clk_mgr_remove_owner): returns -EINVAL if absent */
static inline int xring_k5_vdec_owner_remove(struct xring_k5_vdec_owner_mgr *mgr, u64 owner)
{
	u32 i;
	u32 bkt;

	if (!mgr || owner == 0ULL)
		return -EINVAL;
	bkt = xring_k5_vdec_owner_hash_os4(owner);
	if (mgr->bucket_counts[bkt] == 0U)
		return -EINVAL;
	for (i = 0U; i < XRING_K5_VDEC_MAX_OWNERS; i++) {
		if (mgr->slots[i].in_use && mgr->slots[i].bucket == (u8)bkt &&
		    mgr->slots[i].owner == owner) {
			if (mgr->slots[i].is_secure && mgr->sec_count > 0U)
				mgr->sec_count--;
			memset(&mgr->slots[i], 0, sizeof(mgr->slots[i]));
			mgr->active_count--;
			mgr->bucket_counts[bkt]--;
			return 0;
		}
	}
	return -EINVAL;
}

/* Matches OS4 0xc008762e (release_owners): sets released=1 and wakes waiters */
static inline int xring_k5_vdec_release_owners(struct xring_k5_vdec_owner_mgr *mgr)
{
	if (!mgr)
		return -EINVAL;
	mgr->released_flag = 1U;
	mgr->wake_count++;
	return 0;
}

/* =========================================================================
 * Part 2: VPU Encoder (xring_venc.ko) IOCTL 0x40086b36 & DVFS
 * ========================================================================= */
#define XRING_K5_VENC_IOCTL_CORE_REG_WR  0x40086b36U /* _IOW('k', 54, struct xring_k5_vcmd_reg_wr_cfg *) */
#define XRING_K5_VENC_CORE_TYPE_MASK     0x0c5fU     /* bits 0,1,2,3,4,6,10,11 */
#define XRING_K5_VENC_MAX_CORES          4U
#define XRING_K5_VENC_MAX_TYPES          12U
#define XRING_K5_VENC_MAX_REGS           16U
#define XRING_K5_VENC_LOW_TEMP_RATE_HZ   0x23c34600U /* 600,000,000 Hz (base.dts:4131) */
#define XRING_K5_VENC_WORK_RATE_HZ       0x23c34600U /* base.dts:4129 */
#define XRING_K5_VENC_DEFAULT_RATE_HZ    0x063a8b20U /* base.dts:4130 */
#define XRING_K5_VENC_CLK_MIN_HZ         0x13ec0000U /* base.dts:4132 */
#define XRING_K5_VENC_CLK_MID_HZ         0x23c34600U
#define XRING_K5_VENC_CLK_MAX_HZ         0x39387000U

struct xring_k5_vcmd_reg_wr_cfg {
	u32 id;       /* +0x00: < 4 */
	u32 type;     /* +0x04: < 12, bitmask 0x0c5f */
	u32 reg_num;  /* +0x08: < 16 */
	u32 reg_id;   /* +0x0c: 4B-stride start index */
	u32 regs[16]; /* +0x10..+0x4f */
};

XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_vcmd_reg_wr_cfg) == 80U,
		       "xring_k5_vcmd_reg_wr_cfg must be 80B (0x50)");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vcmd_reg_wr_cfg, id) == 0x00U, "id +0x00");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vcmd_reg_wr_cfg, type) == 0x04U, "type +0x04");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vcmd_reg_wr_cfg, reg_num) == 0x08U, "reg_num +0x08");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vcmd_reg_wr_cfg, reg_id) == 0x0cU, "reg_id +0x0c");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vcmd_reg_wr_cfg, regs) == 0x10U, "regs +0x10");

static inline int xring_k5_venc_type_to_submod(u32 core_type, u32 *out_submod)
{
	/* Verified from OS4.0.5.0 xring_venc.ko .rodata+0x8c38 */
	static const u32 submod_map[XRING_K5_VENC_MAX_TYPES] = {
		1U, 1U, 1U, 5U, 3U, 0U, 6U, 0U, 0U, 0U, 8U, 0U
	};

	if (!out_submod)
		return -EINVAL;
	if (core_type >= XRING_K5_VENC_MAX_TYPES)
		return -EINVAL;
	if (((XRING_K5_VENC_CORE_TYPE_MASK >> core_type) & 1U) == 0U)
		return -EINVAL;
	*out_submod = submod_map[core_type];
	return 0;
}

static inline int xring_k5_venc_validate_reg_wr(const struct xring_k5_vcmd_reg_wr_cfg *cfg,
						u32 submod_io_size,
						u32 *out_submod)
{
	u32 submod = 0U;
	u64 max_regs;
	u64 end_reg;
	int ret;

	if (!cfg || !out_submod)
		return -EINVAL;
	if (cfg->id >= XRING_K5_VENC_MAX_CORES)
		return -EINVAL;
	if (cfg->reg_num >= XRING_K5_VENC_MAX_REGS)
		return -EINVAL;
	ret = xring_k5_venc_type_to_submod(cfg->type, &submod);
	if (ret)
		return ret;
	max_regs = (u64)(submod_io_size >> 2);
	end_reg = (u64)cfg->reg_id + (u64)cfg->reg_num;
	if (cfg->reg_num > 0U && end_reg > max_regs)
		return -ERANGE;
	*out_submod = submod;
	return 0;
}

static inline void xring_k5_venc_dvfs_defaults(struct xring_k5_vpu_dvfs_cfg *cfg)
{
	if (!cfg)
		return;
	memset(cfg, 0, sizeof(*cfg));
	cfg->work_rate = XRING_K5_VENC_WORK_RATE_HZ;
	cfg->default_rate = XRING_K5_VENC_DEFAULT_RATE_HZ;
	cfg->low_temp_rate = XRING_K5_VENC_LOW_TEMP_RATE_HZ;
	cfg->clk_rate[0] = XRING_K5_VENC_CLK_MIN_HZ;
	cfg->clk_rate[1] = XRING_K5_VENC_CLK_MID_HZ;
	cfg->clk_rate[2] = XRING_K5_VENC_CLK_MAX_HZ;
	/* base.dts:4133 */
	cfg->pixel_level[0] = 0x0ed4e000U;
	cfg->pixel_level[1] = 0x1da9c000U;
	cfg->pixel_level[2] = 0x2f760000U;
	cfg->has_sec_levels = false;
	cfg->bitrate_enabled = false;
}

/*
 * Part 2b: VENC OS4.0.5.0 Dual-ABI (64B libvpuenc.so + 48B legacy/U-3a),
 * prologue RREG/JMP synthesis, and DVFS pixel-rate selection helpers.
 */
#define XRING_K5_VENC_HW_ID_1_5_5           0x43421505U
#define XRING_K5_VENC_PROLOGUE_RREG_OPCODE  0xb0010068U
#define XRING_K5_VENC_WAIT_FREEZING_RET     0x100
#define XRING_K5_VENC_WAIT_ERESTARTSYS      (-512)
#define XRING_K5_VENC_UFBC_WREG_HEADER      0x08081c08U
#define XRING_K5_VENC_OS4_FLAG_PRIORITY     (1U << 0)
#define XRING_K5_VENC_OS4_FLAG_HAS_END_CMD  (1U << 1)

#define XRING_K5_VENC_ABI_UNKNOWN           0U
#define XRING_K5_VENC_ABI_LEGACY_48B        1U
#define XRING_K5_VENC_ABI_OS4_64B           2U

struct xring_k5_venc_clk_info {
	u32 format;
	u32 width;
	u32 height;
	u32 fps;
	u8 boost;
	u8 boost_pad[3];
};

struct xring_k5_venc_wfd_offsets {
	u32 out_lsb;
	u32 out_msb;
	u32 tbl_lsb;
	u32 tbl_msb;
	u32 min_bytes;
};

struct xring_k5_venc_exchange_legacy {
	u64 interrupt_ctrl;
	u16 module_type;
	u16 cmdbuf_size;
	u16 priority;
	u16 cmdbuf_id;
	u16 core_id;
	u16 core_mask;
	u16 has_end_cmd;
	u32 slice_num;
	u32 slice_en;
	u64 frequency;
	u64 timestamp;
};

struct xring_k5_venc_exchange_os4 {
	u64 interrupt_ctrl;
	u16 module_type;
	u16 cmdbuf_size;
	u16 cmdbuf_id;
	u16 core_id;
	u16 core_mask;
	u16 flags;
	u32 slice_num;
	u32 slice_en;
	struct xring_k5_venc_clk_info clk_info;
	u64 timestamp;
	u64 reserved;
};

XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_venc_clk_info) == 20U,
		       "xring_k5_venc_clk_info must be 20B");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_clk_info, boost) == 0x10U,
		       "clk_info boost +0x10");
XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_venc_exchange_legacy) == 48U,
		       "xring_k5_venc_exchange_legacy must be 48B");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_legacy, priority) == 0x0cU,
		       "legacy priority +0x0c");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_legacy, cmdbuf_id) == 0x0eU,
		       "legacy cmdbuf_id +0x0e");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_legacy, core_id) == 0x10U,
		       "legacy core_id +0x10");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_legacy, core_mask) == 0x12U,
		       "legacy core_mask +0x12");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_legacy, has_end_cmd) == 0x14U,
		       "legacy has_end_cmd +0x14");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_legacy, slice_num) == 0x18U,
		       "legacy slice_num +0x18");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_legacy, frequency) == 0x20U,
		       "legacy frequency +0x20");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_legacy, timestamp) == 0x28U,
		       "legacy timestamp +0x28");

XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_venc_exchange_os4) == 64U,
		       "xring_k5_venc_exchange_os4 must be 64B");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, interrupt_ctrl) == 0x00U,
		       "os4 interrupt_ctrl +0x00");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, module_type) == 0x08U,
		       "os4 module_type +0x08");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, cmdbuf_size) == 0x0aU,
		       "os4 cmdbuf_size +0x0a");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, cmdbuf_id) == 0x0cU,
		       "os4 cmdbuf_id +0x0c");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, core_id) == 0x0eU,
		       "os4 core_id +0x0e");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, core_mask) == 0x10U,
		       "os4 core_mask +0x10");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, flags) == 0x12U,
		       "os4 flags +0x12");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, slice_num) == 0x14U,
		       "os4 slice_num +0x14");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, slice_en) == 0x18U,
		       "os4 slice_en +0x18");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, clk_info) == 0x1cU,
		       "os4 clk_info +0x1c");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, timestamp) == 0x30U,
		       "os4 timestamp +0x30");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_venc_exchange_os4, reserved) == 0x38U,
		       "os4 reserved +0x38");

static inline u16 xring_k5_le16_read(const u8 *p)
{
	return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

/*
 * Unambiguously classify RESERVE_CMDBUF payload from its 48-byte common prefix
 * before reading bytes [48..63]:
 *   - OS4 libvpuenc.so::EWLReserveCmdbuf unconditionally writes cmdbuf_id=0xFFFF
 *     at +0x0c (where legacy/U-3a stores priority in {0, 1}).
 *   - Even if an OS4 caller passes cmdbuf_id=0 at +0x0c, OS4 sets core_mask!=0
 *     at +0x10 and flags in [0..3] at +0x12, whereas legacy/U-3a keeps core_id=0
 *     at +0x10 during RESERVE_CMDBUF.
 */
static inline u8 xring_k5_venc_detect_exchange_abi(const u8 raw48[48])
{
	u16 field_0c;
	u16 field_10;
	u16 field_12;

	if (!raw48)
		return XRING_K5_VENC_ABI_UNKNOWN;

	field_0c = xring_k5_le16_read(raw48 + 0x0cU);
	field_10 = xring_k5_le16_read(raw48 + 0x10U);
	field_12 = xring_k5_le16_read(raw48 + 0x12U);

	if (field_0c >= 2U)
		return XRING_K5_VENC_ABI_OS4_64B;
	if (field_10 != 0U && field_12 <= 3U)
		return XRING_K5_VENC_ABI_OS4_64B;
	return XRING_K5_VENC_ABI_LEGACY_48B;
}

static inline u16 xring_k5_venc_os4_reserve_prologue_words(u32 hw_version_id)
{
	return (hw_version_id < XRING_K5_VENC_HW_ID_1_5_5) ? 8U : 4U;
}

static inline u16 xring_k5_venc_prologue_rreg_offset(u32 hw_version_id,
						     bool has_jmp_cmd)
{
	return (hw_version_id < XRING_K5_VENC_HW_ID_1_5_5 && has_jmp_cmd) ?
	       16U : 0U;
}

static inline u16 xring_k5_venc_link_next_len(u32 hw_version_id,
					      u32 cmdbuf_size_bytes,
					      bool has_jmp_cmd)
{
	if (hw_version_id < XRING_K5_VENC_HW_ID_1_5_5 && has_jmp_cmd)
		return 2U;
	return (u16)(((u64)cmdbuf_size_bytes + 7ULL) >> 3);
}

static inline int xring_k5_venc_wait_freezing_ret(u8 abi_mode)
{
	/*
	 * OS4 libvpuenc.so::EWLWaitCmdbuf explicitly checks rc == 0x100 to
	 * retry across task freezer events. Legacy/U-3a treats any rc >= 0 as
	 * job completion, so it MUST receive -ERESTARTSYS for kernel restart.
	 */
	if (abi_mode == XRING_K5_VENC_ABI_OS4_64B)
		return XRING_K5_VENC_WAIT_FREEZING_RET;
	return XRING_K5_VENC_WAIT_ERESTARTSYS;
}

static inline int xring_k5_venc_wfd_cmdbuf_offsets(u32 word12,
						   struct xring_k5_venc_wfd_offsets *out)
{
	if (!out)
		return -EINVAL;
	if (word12 == XRING_K5_VENC_UFBC_WREG_HEADER) {
		out->out_lsb = 30U;
		out->out_msb = 81U;
		out->tbl_lsb = 32U;
		out->tbl_msb = 80U;
		out->min_bytes = 82U * 4U;
	} else {
		out->out_lsb = 20U;
		out->out_msb = 71U;
		out->tbl_lsb = 22U;
		out->tbl_msb = 70U;
		out->min_bytes = 72U * 4U;
	}
	return 0;
}

static inline int xring_k5_venc_select_dvfs_rate(const struct xring_k5_vpu_dvfs_cfg *cfg,
						 u32 width,
						 u32 height,
						 u32 fps,
						 u8 boost,
						 bool low_temp,
						 u32 *out_rate_hz)
{
	u64 wh;
	u64 pps;
	u32 selected;

	if (!cfg || !out_rate_hz)
		return -EINVAL;
	if (cfg->clk_rate[0] == 0U || cfg->clk_rate[1] < cfg->clk_rate[0] ||
	    cfg->clk_rate[2] < cfg->clk_rate[1])
		return -EINVAL;

	if (boost != 0U) {
		selected = cfg->clk_rate[2];
	} else if (width == 0U || height == 0U || fps == 0U) {
		selected = cfg->clk_rate[0];
	} else {
		wh = (u64)width * (u64)height;
		if (wh > ((~0ULL) / (u64)fps))
			pps = ~0ULL;
		else
			pps = wh * (u64)fps;

		if (pps <= (u64)cfg->pixel_level[0])
			selected = cfg->clk_rate[0];
		else if (pps <= (u64)cfg->pixel_level[1])
			selected = cfg->clk_rate[1];
		else
			selected = cfg->clk_rate[2];
	}

	if (low_temp && cfg->low_temp_rate > 0U && selected > cfg->low_temp_rate)
		selected = cfg->low_temp_rate;

	*out_rate_hz = selected;
	return 0;
}

/*
 * Part 2c: VDEC OS4.0.5.0 Dual-ABI (56B libvpudec.so + 40B legacy/U-3a),
 * prologue RREG/JMP synthesis, and DVFS rate selection helpers.
 */
#define XRING_K5_VDEC_HW_ID_1_5_5           0x43421505U
#define XRING_K5_VDEC_PROLOGUE_RREG_OPCODE  0xb0010068U
#define XRING_K5_VDEC_OS4_FLAG_PRIORITY     (1U << 0)
#define XRING_K5_VDEC_OS4_FLAG_HAS_END_CMD  (1U << 1)

#define XRING_K5_VDEC_ABI_UNKNOWN           0U
#define XRING_K5_VDEC_ABI_LEGACY_40B        1U
#define XRING_K5_VDEC_ABI_OS4_56B           2U

struct xring_k5_vdec_clk_info {
	u8 boost;
	u8 secure;
	u8 pad[2];
	u32 format;
	u32 width;
	u32 height;
	u32 fps;
	u32 bitrate;
};

struct xring_k5_vdec_exchange_legacy {
	u64 interrupt_ctrl;
	u16 module_type;
	u16 cmdbuf_size;
	u16 priority;
	u16 cmdbuf_id;
	u16 core_id;
	u16 core_mask;
	u16 has_end_cmd;
	u16 pad0;
	u64 owner;
	u64 frequency;
};

struct xring_k5_vdec_exchange_os4 {
	u64 owner;
	u64 interrupt_ctrl;
	u16 module_type;
	u16 cmdbuf_size;
	u16 cmdbuf_id;
	u16 core_id;
	u16 core_mask;
	u16 flags;
	struct xring_k5_vdec_clk_info clk_info;
	u8 pad[4];
};

XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_vdec_clk_info) == 24U,
		       "xring_k5_vdec_clk_info must be 24B");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_clk_info, boost) == 0x00U,
		       "vdec clk_info boost +0x00");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_clk_info, secure) == 0x01U,
		       "vdec clk_info secure +0x01");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_clk_info, format) == 0x04U,
		       "vdec clk_info format +0x04");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_clk_info, width) == 0x08U,
		       "vdec clk_info width +0x08");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_clk_info, height) == 0x0cU,
		       "vdec clk_info height +0x0c");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_clk_info, fps) == 0x10U,
		       "vdec clk_info fps +0x10");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_clk_info, bitrate) == 0x14U,
		       "vdec clk_info bitrate +0x14");

XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_vdec_exchange_legacy) == 40U,
		       "xring_k5_vdec_exchange_legacy must be 40B");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_legacy, module_type) == 0x08U,
		       "vdec legacy module_type +0x08");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_legacy, cmdbuf_size) == 0x0aU,
		       "vdec legacy cmdbuf_size +0x0a");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_legacy, cmdbuf_id) == 0x0eU,
		       "vdec legacy cmdbuf_id +0x0e");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_legacy, core_id) == 0x10U,
		       "vdec legacy core_id +0x10");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_legacy, core_mask) == 0x12U,
		       "vdec legacy core_mask +0x12");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_legacy, owner) == 0x18U,
		       "vdec legacy owner +0x18");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_legacy, frequency) == 0x20U,
		       "vdec legacy frequency +0x20");

XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_vdec_exchange_os4) == 56U,
		       "xring_k5_vdec_exchange_os4 must be 56B");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, owner) == 0x00U,
		       "vdec os4 owner +0x00");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, interrupt_ctrl) == 0x08U,
		       "vdec os4 interrupt_ctrl +0x08");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, module_type) == 0x10U,
		       "vdec os4 module_type +0x10");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, cmdbuf_size) == 0x12U,
		       "vdec os4 cmdbuf_size +0x12");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, cmdbuf_id) == 0x14U,
		       "vdec os4 cmdbuf_id +0x14");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, core_id) == 0x16U,
		       "vdec os4 core_id +0x16");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, core_mask) == 0x18U,
		       "vdec os4 core_mask +0x18");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, flags) == 0x1aU,
		       "vdec os4 flags +0x1a");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, clk_info) == 0x1cU,
		       "vdec os4 clk_info +0x1c");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_vdec_exchange_os4, pad) == 0x34U,
		       "vdec os4 pad +0x34");

/*
 * Classify VDEC RESERVE_CMDBUF payload strictly from its 40-byte common prefix
 * before reading bytes [40..55]:
 *   - OS4 libvpudec.so::DWLReserveCmdBuf writes module_type=2 (VCD) at +0x10,
 *     cmdbuf_size=0x2000 at +0x12, core_id=0 at +0x16, and flags in [0..3] at +0x1a.
 *   - Legacy / U-3a 40B callers keep core_id=0 at +0x10 and core_mask (typically
 *     0x0001) at +0x12 during RESERVE_CMDBUF, and store a 64-bit owner pointer
 *     across [+0x18..+0x1f].
 */
static inline u8 xring_k5_vdec_detect_exchange_abi(const u8 raw40[40])
{
	u16 field_10;
	u16 field_12;
	u16 field_16;
	u16 field_1a;

	if (!raw40)
		return XRING_K5_VDEC_ABI_UNKNOWN;

	field_10 = xring_k5_le16_read(raw40 + 0x10U);
	field_12 = xring_k5_le16_read(raw40 + 0x12U);
	field_16 = xring_k5_le16_read(raw40 + 0x16U);
	field_1a = xring_k5_le16_read(raw40 + 0x1aU);

	if ((field_16 == 0U || field_16 == 0xffffU) && field_1a <= 3U) {
		if (field_10 == 2U && field_12 >= 0x20U && field_12 <= 0x2000U)
			return XRING_K5_VDEC_ABI_OS4_56B;
		if (field_10 > 0U && field_10 < 5U &&
		    field_12 >= 0x100U && field_12 <= 0x2000U)
			return XRING_K5_VDEC_ABI_OS4_56B;
	}
	return XRING_K5_VDEC_ABI_LEGACY_40B;
}

static inline u16 xring_k5_vdec_os4_reserve_prologue_words(u32 hw_version_id)
{
	return (hw_version_id < XRING_K5_VDEC_HW_ID_1_5_5) ? 8U : 4U;
}

static inline u16 xring_k5_vdec_prologue_rreg_offset(u32 hw_version_id,
						     bool has_jmp_cmd)
{
	return (hw_version_id < XRING_K5_VDEC_HW_ID_1_5_5 && has_jmp_cmd) ?
	       16U : 0U;
}

static inline u16 xring_k5_vdec_link_next_len(u32 hw_version_id,
					      u32 cmdbuf_size_bytes,
					      bool has_jmp_cmd)
{
	if (hw_version_id < XRING_K5_VDEC_HW_ID_1_5_5 && has_jmp_cmd)
		return 2U;
	return (u16)(((u64)cmdbuf_size_bytes + 7ULL) >> 3);
}

static inline int xring_k5_vdec_select_dvfs_rate(const struct xring_k5_vpu_dvfs_cfg *cfg,
						 const struct xring_k5_vdec_clk_info *info,
						 bool low_temp,
						 u32 *out_rate_hz)
{
	u64 wh;
	u64 pps;
	u32 selected;

	if (!cfg || !info || !out_rate_hz)
		return -EINVAL;
	if (cfg->clk_rate[0] == 0U || cfg->clk_rate[1] < cfg->clk_rate[0] ||
	    cfg->clk_rate[2] < cfg->clk_rate[1])
		return -EINVAL;

	if (info->boost != 0U) {
		selected = cfg->clk_rate[2];
		if (low_temp && cfg->low_temp_rate > 0U && selected > cfg->low_temp_rate)
			selected = cfg->low_temp_rate;
		*out_rate_hz = selected;
		return 0;
	}
	if (info->width == 0U || info->height == 0U || info->fps == 0U) {
		if (info->bitrate == 0U) {
			selected = cfg->clk_rate[0];
			if (low_temp && cfg->low_temp_rate > 0U &&
			    selected > cfg->low_temp_rate)
				selected = cfg->low_temp_rate;
			*out_rate_hz = selected;
			return 0;
		}
		return xring_k5_vpu_dvfs_select_rate(cfg, 0ULL, info->bitrate,
						     info->format, info->secure != 0U,
						     low_temp, out_rate_hz);
	}

	wh = (u64)info->width * (u64)info->height;
	if (wh > ((~0ULL) / (u64)info->fps))
		pps = ~0ULL;
	else
		pps = wh * (u64)info->fps;

	return xring_k5_vpu_dvfs_select_rate(cfg, pps, info->bitrate,
					     info->format, info->secure != 0U,
					     low_temp, out_rate_hz);
}

/* =========================================================================
 * Part 3: Audio ASoC / ADSP (/dev/xring_audio_cal, SHM, Mailbox, IPC Wire)
 * ========================================================================= */
#define XRING_K5_AUD_CAL_MAGIC             'C'
#define XRING_K5_AUD_CAL_IOCTL_SET_CAL     0xc00843dfU /* _IOWR('C', 223, void *) */
#define XRING_K5_AUD_CAL_IOCTL_GET_SND_TYP 0xc00843e4U /* _IOWR('C', 228, void *) */
#define XRING_K5_AUD_CAL_TYPE_MASK         0x0043U     /* bits 0, 1, 6 (PIPE/AUDIF/DYN) */
#define XRING_K5_AUD_CAL_TYPE_MAX          6U
#define XRING_K5_AUD_CAL_STREAM_MASK       0xfd7fU     /* OS4 0x2ce28: 0..15 excl 7,9 */
#define XRING_K5_AUD_CAL_STREAM_MAX        15U
#define XRING_K5_AUD_CAL_ID_MAX            3U
#define XRING_K5_AUD_CAL_MAX_PAYLOAD       0x0ffffeU   /* OS4 0x2d4bc: < 1MiB CAL SHM */

#define XRING_K5_AUD_SHM_CAL_PHYS          0x49180000ULL
#define XRING_K5_AUD_SHM_CAL_SIZE          0x00100000U /* 1 MiB */
#define XRING_K5_AUD_SHM_MBX_PHYS          0x49280000ULL
#define XRING_K5_AUD_SHM_MBX_SIZE          0x00004000U /* 16 KiB */
#define XRING_K5_AUD_SHM_USB_PHYS          0x49284000ULL
#define XRING_K5_AUD_SHM_USB_SIZE          0x00002800U /* 10 KiB */
#define XRING_K5_AUD_SHM_KWS_PHYS          0x49286800ULL
#define XRING_K5_AUD_SHM_KWS_SIZE          0x0004b000U /* 300 KiB */
#define XRING_K5_AUD_SHM_LOG_PHYS          0x492d1800ULL
#define XRING_K5_AUD_SHM_LOG_SIZE          0x00020000U /* 128 KiB */
#define XRING_K5_AUD_SHM_MMAP_PHYS         0x492f1800ULL
#define XRING_K5_AUD_SHM_MMAP_SIZE         0x00000020U /* 32 B */

#define XRING_K5_AUD_MBX_HDR_SIZE          32U
#define XRING_K5_AUD_MBX_BLK_SIZE          256U
#define XRING_K5_AUD_MBX_AP2DSP_BLKS       12U
#define XRING_K5_AUD_MBX_AP2DSP_OFF        0x0000U
#define XRING_K5_AUD_MBX_DSP2AP_BLKS       28U
#define XRING_K5_AUD_MBX_DSP2AP_OFF        0x0c20U

#define XRING_K5_AUD_IPC_AON_CHAN_DEFAULT  0x48U
#define XRING_K5_AUD_IPC_PERI_CHAN_DEFAULT 0x05U
#define XRING_K5_AUD_IPC_HW_FRAME_MAX      60U
#define XRING_K5_AUD_IPC_MSG_MAX           264U
#define XRING_K5_AUD_MSG_CAL_LEN           39U  /* 0x27: 8B hdr + 31B cal_param_info */
#define XRING_K5_AUD_MSG_STARTUP_LEN       129U /* 0x81 */
#define XRING_K5_AUD_MSG_LOOPBACK_LEN      79U  /* 0x4f */
#define XRING_K5_AUD_BT_CODEC_CFG_LEN      25U
#define XRING_K5_AUD_BT_CODEC_PORT_OFF     0x4bU
#define XRING_K5_AUD_SCENE_LOOPBACK        0x11U
#define XRING_K5_AUD_CMD_PARAM_CTRL        0x05U
#define XRING_K5_AUD_CMD_HW_MODULE_CTRL    0x06U
#define XRING_K5_AUD_FUNC_VOICE_ALGO       0x60U
#define XRING_K5_AUD_FUNC_AUDIO_ALGO       0x61U
#define XRING_K5_AUD_FUNC_DYN_PARAM        0x65U
#define XRING_K5_AUD_FUNC_SET_AUDIF        0x80U
#define XRING_K5_AUD_OP_AUDIO_ALGO_LE16    0x6105U /* cmd=0x05, func=0x61 */
#define XRING_K5_AUD_OP_AUDIF_LE16         0x8006U /* cmd=0x06, func=0x80 */

/* 6-segment static SHM adjacency assertions */
XRING_K5_STATIC_ASSERT(XRING_K5_AUD_SHM_CAL_PHYS + XRING_K5_AUD_SHM_CAL_SIZE ==
		       XRING_K5_AUD_SHM_MBX_PHYS, "CAL->MBX SHM adjacency");
XRING_K5_STATIC_ASSERT(XRING_K5_AUD_SHM_MBX_PHYS + XRING_K5_AUD_SHM_MBX_SIZE ==
		       XRING_K5_AUD_SHM_USB_PHYS, "MBX->USB SHM adjacency");
XRING_K5_STATIC_ASSERT(XRING_K5_AUD_SHM_USB_PHYS + XRING_K5_AUD_SHM_USB_SIZE ==
		       XRING_K5_AUD_SHM_KWS_PHYS, "USB->KWS SHM adjacency");
XRING_K5_STATIC_ASSERT(XRING_K5_AUD_SHM_KWS_PHYS + XRING_K5_AUD_SHM_KWS_SIZE ==
		       XRING_K5_AUD_SHM_LOG_PHYS, "KWS->LOG SHM adjacency");
XRING_K5_STATIC_ASSERT(XRING_K5_AUD_SHM_LOG_PHYS + XRING_K5_AUD_SHM_LOG_SIZE ==
		       XRING_K5_AUD_SHM_MMAP_PHYS, "LOG->MMAP SHM adjacency");
XRING_K5_STATIC_ASSERT(XRING_K5_AUD_MBX_HDR_SIZE +
		       XRING_K5_AUD_MBX_AP2DSP_BLKS * XRING_K5_AUD_MBX_BLK_SIZE ==
		       XRING_K5_AUD_MBX_DSP2AP_OFF, "AP->DSP ring ends at 0x0c20");
XRING_K5_STATIC_ASSERT(XRING_K5_AUD_MBX_DSP2AP_OFF + XRING_K5_AUD_MBX_HDR_SIZE +
		       XRING_K5_AUD_MBX_DSP2AP_BLKS * XRING_K5_AUD_MBX_BLK_SIZE <=
		       XRING_K5_AUD_SHM_MBX_SIZE, "dual-ring fits inside 16 KiB");

/* Exact OS4.0.5.0 /dev/xring_audio_cal 32B ioctl context (xr_audio_calibration_ioctl) */
struct xring_k5_aud_cal_ctx {
	s32 size;      /* +0x00: must equal 32 (0x20) */
	s32 version;   /* +0x04 */
	s32 cal_type;  /* +0x08: valid bitmask 0x43 (0, 1, 6) */
	s32 reserved;  /* +0x0c */
	s32 data_size; /* +0x10: must equal 48 (0x30) */
	s32 pad;       /* +0x14 */
	u64 data_ptr;  /* +0x18: user pointer to struct xring_k5_aud_scene_content */
};

struct xring_k5_aud_scene_param {
	u32 stream;     /* +0x00 */
	u32 port;       /* +0x04 */
	u8  audif_flag; /* +0x08 */
	s32 reserved;   /* +0x09 */
} XRING_K5_PACKED;

struct xring_k5_aud_scene_content {
	struct xring_k5_aud_scene_param param; /* +0x00..+0x0c (13B) */
	u8  crc[12];                           /* +0x0d..+0x18 (12B) */
	u8  pad_19[7];                         /* +0x19..+0x1f (align 8) */
	u64 pipeline_addr;                     /* +0x20 */
	u32 pipeline_size;                     /* +0x28 */
	u32 pad_2c;                            /* +0x2c */
};

struct xring_k5_aud_pipeline_ctx {
	u64 data_ptr[XRING_K5_AUD_CAL_ID_MAX]; /* +0x00..+0x17 */
	u32 data_len[XRING_K5_AUD_CAL_ID_MAX]; /* +0x18..+0x23 */
	u32 pad_24;                            /* +0x24 */
};

struct xring_k5_aud_msg_hdr {
	u8  scene_id;   /* +0x00 */
	u8  ins_id;     /* +0x01 */
	u8  cmd_id;     /* +0x02 */
	u8  func_id;    /* +0x03 */
	u16 len;        /* +0x04 */
	u8  result;     /* +0x06 */
	u8  msg_source; /* +0x07 */
} XRING_K5_PACKED;

struct xring_k5_aud_cal_param_info {
	struct xring_k5_aud_scene_param param; /* +0x00..+0x0c (13B) */
	u16 size;                              /* +0x0d..+0x0e (2B) */
	u64 phy_addr;                          /* +0x0f..+0x16 (8B) */
	u64 vir_addr;                          /* +0x17..+0x1e (8B) */
} XRING_K5_PACKED;

struct xring_k5_aud_cal_msg_39 {
	struct xring_k5_aud_msg_hdr        hdr;  /* +0x00..+0x07 (8B) */
	struct xring_k5_aud_cal_param_info info; /* +0x08..+0x26 (31B) */
} XRING_K5_PACKED;

struct xring_k5_aud_bt_codec_cfg {
	u8  codec_type;   /* +0x00 */
	u8  channels;     /* +0x01 */
	u8  bit_width;    /* +0x02 */
	u8  frame_dur;    /* +0x03 */
	u32 sample_rate;  /* +0x04 */
	u32 bit_rate;     /* +0x08 */
	u16 frame_bytes;  /* +0x0c */
	u8  extra[11];    /* +0x0e..+0x18 */
} XRING_K5_PACKED;

struct xring_k5_aud_mbx_hdr {
	u32 data_phys;    /* +0x00 */
	u16 blk_num;      /* +0x04 */
	u16 blk_size;     /* +0x06 */
	u32 put_msg_cnt;  /* +0x08 */
	u32 put_msg_idx;  /* +0x0c (verified OS4 xr_mbx_msg_put: cmp w8, #0xc) */
	u32 get_msg_cnt;  /* +0x10 */
	u32 get_msg_idx;  /* +0x14 */
	u32 ov_flag;      /* +0x18 */
	u32 reserved;     /* +0x1c */
} XRING_K5_PACKED;

XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_aud_cal_ctx) == 32U, "aud_cal_ctx 32B");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_aud_cal_ctx, size) == 0x00U, "size +0x00");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_aud_cal_ctx, cal_type) == 0x08U, "cal_type +0x08");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_aud_cal_ctx, data_size) == 0x10U, "data_size +0x10");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_aud_cal_ctx, data_ptr) == 0x18U, "data_ptr +0x18");
XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_aud_scene_param) == 13U, "scene_param 13B");
XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_aud_scene_content) == 48U, "scene_content 48B");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_aud_scene_content, pipeline_addr) == 0x20U, "pipeline_addr +0x20");
XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_aud_pipeline_ctx) == 40U, "pipeline_ctx 40B");
XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_aud_msg_hdr) == 8U, "aud_msg_hdr 8B");
XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_aud_cal_param_info) == 31U, "cal_param_info 31B");
XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_aud_cal_msg_39) == 39U, "cal_msg_39 39B");
XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_aud_bt_codec_cfg) == 25U, "bt_codec_cfg 25B");
XRING_K5_STATIC_ASSERT(sizeof(struct xring_k5_aud_mbx_hdr) == 32U, "aud_mbx_hdr 32B");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_aud_mbx_hdr, put_msg_idx) == 0x0cU, "put_msg_idx +0x0c");
XRING_K5_STATIC_ASSERT(offsetof(struct xring_k5_aud_mbx_hdr, get_msg_cnt) == 0x10U, "get_msg_cnt +0x10");

static inline int xring_k5_aud_cal_validate_ctx(const struct xring_k5_aud_cal_ctx *ctx)
{
	u32 ct;

	if (!ctx)
		return -EINVAL;
	if (ctx->size != (s32)sizeof(*ctx))
		return -EINVAL;
	if (ctx->cal_type < 0 || (u32)ctx->cal_type > XRING_K5_AUD_CAL_TYPE_MAX)
		return -EINVAL;
	ct = (u32)ctx->cal_type;
	if (((1U << ct) & XRING_K5_AUD_CAL_TYPE_MASK) == 0U)
		return -EINVAL;
	if (ctx->data_size != (s32)sizeof(struct xring_k5_aud_scene_content))
		return -EFAULT;
	if (ctx->data_ptr == 0ULL)
		return -EFAULT;
	return 0;
}

static inline int xring_k5_aud_cal_validate_scene(const struct xring_k5_aud_scene_content *sc)
{
	if (!sc)
		return -EFAULT;
	if (sc->param.stream > XRING_K5_AUD_CAL_STREAM_MAX)
		return -EFAULT;
	if (((1U << sc->param.stream) & XRING_K5_AUD_CAL_STREAM_MASK) == 0U)
		return -EFAULT;
	if (sc->pipeline_addr == 0ULL)
		return -EFAULT;
	return 0;
}

static inline int xring_k5_aud_cal_validate_pipeline(const struct xring_k5_aud_pipeline_ctx *pl)
{
	u32 i;
	u64 total = 0ULL;

	if (!pl)
		return -EFAULT;
	for (i = 0U; i < XRING_K5_AUD_CAL_ID_MAX; i++) {
		if (pl->data_len[i] > XRING_K5_AUD_CAL_MAX_PAYLOAD)
			return -ERANGE;
		if (pl->data_len[i] > 0U && pl->data_ptr[i] == 0ULL)
			return -EFAULT;
		total += (u64)pl->data_len[i];
	}
	if (total > (u64)XRING_K5_AUD_SHM_CAL_SIZE)
		return -ENOMEM;
	return 0;
}

static inline int xring_k5_aud_encode_cal_msg39(u8 scene_id,
						u8 ins_id,
						s32 cal_type,
						const struct xring_k5_aud_cal_param_info *info,
						bool is_voice,
						struct xring_k5_aud_cal_msg_39 *out)
{
	if (!info || !out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));
	out->hdr.scene_id = scene_id;
	out->hdr.ins_id = ins_id;
	out->hdr.len = XRING_K5_AUD_MSG_CAL_LEN;
	out->hdr.result = 0U;
	out->hdr.msg_source = 0U;

	switch (cal_type) {
	case 0: /* TOOL_TYPE_PIPE_PARAM */
		out->hdr.cmd_id = XRING_K5_AUD_CMD_PARAM_CTRL;
		out->hdr.func_id = is_voice ? XRING_K5_AUD_FUNC_VOICE_ALGO :
					      XRING_K5_AUD_FUNC_AUDIO_ALGO;
		break;
	case 1: /* TOOL_TYPE_AUDIF_PARAM */
		out->hdr.cmd_id = XRING_K5_AUD_CMD_HW_MODULE_CTRL;
		out->hdr.func_id = XRING_K5_AUD_FUNC_SET_AUDIF;
		break;
	case 6: /* TOOL_TYPE_DYN_PARAM */
		out->hdr.cmd_id = XRING_K5_AUD_CMD_PARAM_CTRL;
		out->hdr.func_id = XRING_K5_AUD_FUNC_AUDIO_ALGO;
		break;
	default:
		return -EINVAL;
	}

	memcpy(&out->info, info, sizeof(*info));
	return 0;
}

/*
 * OS4.0.5.0 xring_audio_asoc.ko::xr_audio_memory_alloc() (0x30380..0x30530)
 * mem_id domain masks and static SRAM enum translation:
 *   - Dynamic CMA mask : 0x000ef7e0 (mem_id 5..10, 12..15, 17..19)
 *   - Static SRAM mask : 0x0000081f (mem_id 0..4, 11)
 *   - Legacy fk-audio-memlayout.h defines MMAP_OFFSET = 5 (NOT 11), so OS4
 *     mem_id=11 (0x0b -> 0x492f1800, 0x20B) must translate to legacy id 5.
 */
#define XRING_K5_AUD_MEM_ID_MAX         0x13
#define XRING_K5_AUD_MEM_DYN_MASK       0x000ef7e0U
#define XRING_K5_AUD_MEM_STATIC_MASK    0x0000081fU
#define XRING_K5_AUD_MEM_OS4_MMAP_OFF   11
#define XRING_K5_AUD_MEM_LEG_MMAP_OFF   5

static inline int xring_k5_aud_mem_id_to_static(int os4_mem_id, int *out_legacy_id)
{
	if (!out_legacy_id || os4_mem_id < 0 || os4_mem_id > XRING_K5_AUD_MEM_ID_MAX)
		return -EINVAL;
	if (((1U << (unsigned int)os4_mem_id) & XRING_K5_AUD_MEM_STATIC_MASK) == 0U)
		return -EINVAL;
	if (os4_mem_id == XRING_K5_AUD_MEM_OS4_MMAP_OFF) {
		*out_legacy_id = XRING_K5_AUD_MEM_LEG_MMAP_OFF;
		return 0;
	}
	*out_legacy_id = os4_mem_id;
	return 0;
}

/* =========================================================================
 * Part 4: Third-Party Audio Codecs (CS47L92 BCLK + CS35L43 Safety Window)
 * ========================================================================= */
#define XRING_K5_CS47L92_FLL_SRC_AIF1BCLK   8U
#define XRING_K5_CS47L92_BCLK_FREF_HZ       (48000U * 64U)   /* 3,072,000 Hz (0x2ee000) */
#define XRING_K5_CS47L92_SYSCLK_FOUT_HZ     (48000U * 2048U) /* 98,304,000 Hz (0x5dc0000) */
#define XRING_K5_CS47L92_CLK_SYSCLK_1       1U
#define XRING_K5_CS47L92_CLK_SRC_FLL1       4U
#define XRING_K5_CS47L92_REG_CLOCK_32K_1    0x0100U
#define XRING_K5_CS47L92_REG_32K_MASK       0x0043U
#define XRING_K5_CS47L92_REG_32K_VAL        0x0042U

/* CS35L43 Q13 calibration scale (DEFAULT_CALR = 9790 ~= 7.0 Ohm * 8192 / 5.85714) */
#define XRING_K5_CS35L43_DEFAULT_CALR       9790U
#define XRING_K5_CS35L43_CALR_MIN_SAFE      2797U   /* ~2.0 Ohm */
#define XRING_K5_CS35L43_CALR_MAX_SAFE      22378U  /* ~16.0 Ohm */
#define XRING_K5_CS35L43_CTL_24BIT_MAX      0x00ffffffU
#define XRING_K5_CS35L43_AMBIENT_MIN_C      (-20)
#define XRING_K5_CS35L43_AMBIENT_MAX_C      85
#define XRING_K5_CS35L43_VBST_MAX_PCT       64U     /* Hard coil/boost protection cap */

struct xring_k5_cs35l43_cal_params {
	u32 cal_r;          /* 0 -> fallback to DEFAULT_CALR; else [2797..22378] */
	s32 ambient_temp_c; /* [-20..85] */
	u32 cal_status;     /* 0=uncalibrated, 1=passed */
	u32 vbst_pct;       /* [0..64] */
	u32 ch_bal;         /* 24-bit DSP word <= 0x00ffffff */
};

static inline int xring_k5_cs35l43_validate_cal(const struct xring_k5_cs35l43_cal_params *p,
						u32 *out_effective_calr)
{
	u32 eff;

	if (!p || !out_effective_calr)
		return -EINVAL;
	if (p->vbst_pct > XRING_K5_CS35L43_VBST_MAX_PCT)
		return -ERANGE;
	if (p->ambient_temp_c < XRING_K5_CS35L43_AMBIENT_MIN_C ||
	    p->ambient_temp_c > XRING_K5_CS35L43_AMBIENT_MAX_C)
		return -ERANGE;
	if (p->ch_bal > XRING_K5_CS35L43_CTL_24BIT_MAX)
		return -ERANGE;
	if (p->cal_status > 1U)
		return -EINVAL;

	if (p->cal_r == 0U) {
		eff = XRING_K5_CS35L43_DEFAULT_CALR;
	} else {
		if (p->cal_r > XRING_K5_CS35L43_CTL_24BIT_MAX ||
		    p->cal_r < XRING_K5_CS35L43_CALR_MIN_SAFE ||
		    p->cal_r > XRING_K5_CS35L43_CALR_MAX_SAFE)
			return -ERANGE;
		eff = p->cal_r;
	}

	*out_effective_calr = eff;
	return 0;
}

/* =========================================================================
 * Part 5: Audio xring_audio_asoc vs xring_audio_hw_soc Zero-Collision Guard
 * ========================================================================= */
static inline bool xring_k5_aud_is_hwsoc_owned_log_sym(const char *sym)
{
	static const char *const hwsoc_syms[] = {
		"aud_dbg_trace",
		"aud_log_dev_dbg",
		"aud_log_dev_err",
		"aud_log_dev_info",
		"aud_log_dev_warn",
		"aud_log_info",
		"aud_log_init",
	};
	size_t i;

	if (!sym)
		return false;
	for (i = 0; i < (sizeof(hwsoc_syms) / sizeof(hwsoc_syms[0])); i++) {
		if (strcmp(sym, hwsoc_syms[i]) == 0)
			return true;
	}
	return false;
}

static inline int xring_k5_audif_drv_transition(bool *registered, int reg_rc,
						bool do_register, bool *should_unreg_out)
{
	if (!registered || !should_unreg_out)
		return -EINVAL;
	*should_unreg_out = false;
	if (do_register) {
		if (reg_rc == 0) {
			*registered = true;
			return 0;
		}
		*registered = false;
		/* driver_register returns -EBUSY when stock xring_audio_hw_soc owns xr-audif */
		return (reg_rc == -EBUSY || reg_rc == -EEXIST) ? 0 : reg_rc;
	}
	if (*registered) {
		*registered = false;
		*should_unreg_out = true;
	}
	return 0;
}

#endif /* _XRING_K5_LOGIC_H_ */
