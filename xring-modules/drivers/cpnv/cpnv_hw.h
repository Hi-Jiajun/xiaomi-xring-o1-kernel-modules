/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room on-NV binary record definitions for X-Ring O1 CPNV driver.
 * Restores dt-bindings/xring/platform-specific/common/cpnv/cpnv_hw.h locally.
 *
 * Primary NV layout (280 bytes, little-endian, unaligned per-device records):
 *   [0..1]   uint16_t sys_header:
 *              bit  [0]     overclock_enable
 *              bit  [1]     need_test (cleared by bootloader after selfcheck)
 *              bit  [2]     reserved
 *              bits [5:3]   test_status
 *              bits [9:6]   efuse_sim (0..15)
 *              bits [11:10] reserved
 *              bits [15:12] device_cnt
 *   Repeated device_cnt times (each 15 + 2 * profile_cnt bytes):
 *     [+0..+7] uint64_t dev_header:
 *                bits [3:0]   device_id
 *                bits [11:4]  profile_cnt (<= 50)
 *                bits [14:12] diy_profile_cnt (<= 3)
 *                bit  [15]    is_modified
 *                bits [27:16] diy_base_volt[0] (mV)
 *                bits [39:28] diy_base_volt[1] (mV)
 *                bits [51:40] diy_base_volt[2] (mV)
 *                bits [55:52] reserved
 *                bits [63:56] magic ('c' = 0x63)
 *     [+8..+13] uint16_t diy_freq_mhz[3] (kHz / 1000)
 *     [+14..+14+2*N-1] uint16_t profile_entry[N]:
 *                bit  [0]     is_added
 *                bit  [1]     is_modified
 *                bit  [2]     need_test
 *                bit  [3]     reserved
 *                bits [15:4]  volt (mV, 12-bit)
 *     [+14+2*N] uint8_t tail (0)
 *
 * Backup NV occupies bytes [280..559] (exact mirror of [0..279] on boot success).
 */

#ifndef __CPNV_HW_H__
#define __CPNV_HW_H__

#include "cpnv_plat.h"

#define CPNV_NV_DEV_MAGIC		((uint8_t)'c')
#define CPNV_NV_SYS_HDR_SIZE		2U
#define CPNV_NV_DEV_HDR_SIZE		8U
#define CPNV_NV_DIY_FREQ_SIZE		(CPNV_MAX_DIY_PROFILE_NUM * 2U)
#define CPNV_NV_DEV_TAIL_SIZE		1U
#define CPNV_NV_DEV_FIXED_SIZE		(CPNV_NV_DEV_HDR_SIZE + CPNV_NV_DIY_FREQ_SIZE)
#define CPNV_NV_DEV_OVERHEAD		(CPNV_NV_DEV_FIXED_SIZE + CPNV_NV_DEV_TAIL_SIZE)

/* System header (uint16_t LE) */
#define CPNV_SYS_OC_ENABLE_BIT		(1U << 0)
#define CPNV_SYS_NEED_TEST_BIT		(1U << 1)
#define CPNV_SYS_TEST_STATUS_SHIFT	3U
#define CPNV_SYS_TEST_STATUS_MASK	0x07U
#define CPNV_SYS_EFUSE_SIM_SHIFT	6U
#define CPNV_SYS_EFUSE_SIM_MASK		0x0fU
#define CPNV_SYS_DEV_CNT_SHIFT		12U
#define CPNV_SYS_DEV_CNT_MASK		0x0fU

/* Device header (uint64_t LE) */
#define CPNV_DEV_HDR_ID_MASK		0x0fULL
#define CPNV_DEV_HDR_PROF_CNT_SHIFT	4U
#define CPNV_DEV_HDR_PROF_CNT_MASK	0xffULL
#define CPNV_DEV_HDR_DIY_CNT_SHIFT	12U
#define CPNV_DEV_HDR_DIY_CNT_MASK	0x07ULL
#define CPNV_DEV_HDR_MODIFIED_BIT	(1ULL << 15)
#define CPNV_DEV_HDR_BASE_VOLT_SHIFT(i)	(16U + ((unsigned int)(i) * 12U))
#define CPNV_DEV_HDR_BASE_VOLT_MASK	0x0fffULL
#define CPNV_DEV_HDR_MAGIC_SHIFT	56U
#define CPNV_DEV_HDR_MAGIC_MASK		0xffULL

/* Profile entry (uint16_t LE) */
#define CPNV_PROF_IS_ADDED_BIT		(1U << 0)
#define CPNV_PROF_IS_MODIFIED_BIT	(1U << 1)
#define CPNV_PROF_NEED_TEST_BIT		(1U << 2)
#define CPNV_PROF_VOLT_SHIFT		4U
#define CPNV_PROF_VOLT_MASK		0x0fffU

static inline uint16_t cpnv_get_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void cpnv_put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffU);
	p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static inline uint64_t cpnv_get_le64(const uint8_t *p)
{
	return (uint64_t)p[0] |
	       ((uint64_t)p[1] << 8) |
	       ((uint64_t)p[2] << 16) |
	       ((uint64_t)p[3] << 24) |
	       ((uint64_t)p[4] << 32) |
	       ((uint64_t)p[5] << 40) |
	       ((uint64_t)p[6] << 48) |
	       ((uint64_t)p[7] << 56);
}

static inline void cpnv_put_le64(uint8_t *p, uint64_t v)
{
	p[0] = (uint8_t)(v & 0xffULL);
	p[1] = (uint8_t)((v >> 8) & 0xffULL);
	p[2] = (uint8_t)((v >> 16) & 0xffULL);
	p[3] = (uint8_t)((v >> 24) & 0xffULL);
	p[4] = (uint8_t)((v >> 32) & 0xffULL);
	p[5] = (uint8_t)((v >> 40) & 0xffULL);
	p[6] = (uint8_t)((v >> 48) & 0xffULL);
	p[7] = (uint8_t)((v >> 56) & 0xffULL);
}

static inline bool cpnv_buf_get_le16(const uint8_t *buf, uint32_t cap,
				     uint32_t off, uint16_t *out)
{
	if (cap < 2U || off > cap - 2U)
		return false;
	*out = (uint16_t)((uint16_t)buf[off] | ((uint16_t)buf[off + 1U] << 8));
	return true;
}

static inline bool cpnv_buf_put_le16(uint8_t *buf, uint32_t cap,
				     uint32_t off, uint16_t v)
{
	if (cap < 2U || off > cap - 2U)
		return false;
	buf[off] = (uint8_t)(v & 0xffU);
	buf[off + 1U] = (uint8_t)((v >> 8) & 0xffU);
	return true;
}

static inline bool cpnv_buf_get_le64(const uint8_t *buf, uint32_t cap,
				     uint32_t off, uint64_t *out)
{
	if (cap < 8U || off > cap - 8U)
		return false;
	*out = (uint64_t)buf[off] |
	       ((uint64_t)buf[off + 1U] << 8) |
	       ((uint64_t)buf[off + 2U] << 16) |
	       ((uint64_t)buf[off + 3U] << 24) |
	       ((uint64_t)buf[off + 4U] << 32) |
	       ((uint64_t)buf[off + 5U] << 40) |
	       ((uint64_t)buf[off + 6U] << 48) |
	       ((uint64_t)buf[off + 7U] << 56);
	return true;
}

static inline bool cpnv_buf_put_le64(uint8_t *buf, uint32_t cap,
				     uint32_t off, uint64_t v)
{
	if (cap < 8U || off > cap - 8U)
		return false;
	buf[off] = (uint8_t)(v & 0xffULL);
	buf[off + 1U] = (uint8_t)((v >> 8) & 0xffULL);
	buf[off + 2U] = (uint8_t)((v >> 16) & 0xffULL);
	buf[off + 3U] = (uint8_t)((v >> 24) & 0xffULL);
	buf[off + 4U] = (uint8_t)((v >> 32) & 0xffULL);
	buf[off + 5U] = (uint8_t)((v >> 40) & 0xffULL);
	buf[off + 6U] = (uint8_t)((v >> 48) & 0xffULL);
	buf[off + 7U] = (uint8_t)((v >> 56) & 0xffULL);
	return true;
}

#endif /* __CPNV_HW_H__ */
