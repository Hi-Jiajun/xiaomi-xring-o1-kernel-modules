/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room local platform definitions for X-Ring O1 CPNV driver.
 * Restores dt-bindings/xring/platform-specific/cpnv/cpnv_plat.h locally
 * within xring-modules/drivers/cpnv/ with zero cross-directory edits.
 */

#ifndef __CPNV_PLAT_H__
#define __CPNV_PLAT_H__

/* XRING O1 xr_nv item allocation: items 44..48 (0x2c..0x30), 5 * 116 = 580 B */
#define CPNV_NV_ITEM_START		0x2cU
#define CPNV_NV_ITEM_COUNT		5U
#define CPNV_NV_ITEM_KEY		1U

/* Primary (280 B) + backup (280 B) = 560 B <= 580 B */
#define CPNV_ACTIVE_NV_SIZE		0x118U
#define CPNV_BACKUP_NV_SIZE		0x118U
#define CPNV_TOTAL_NV_SIZE		(CPNV_ACTIVE_NV_SIZE + CPNV_BACKUP_NV_SIZE)

/* Profile and frequency/voltage scaling bounds */
#define CPNV_MAX_PROFILE_NUM		50U
#define CPNV_MAX_DIY_PROFILE_NUM	3U
#define CPNV_MAX_EFUSE_SIM		16U

#define CPNV_MIN_FREQ_GAP_KHZ		38400U
#define CPNV_FREQ_MATCH_TOL_KHZ		1000U
#define CPNV_FREQ_ROUND_KHZ		1000U
#define CPNV_MAX_VOLT_STEP_MV		1000U

/* Bitfield encoding limits inside on-NV binary records */
#define CPNV_NV_VOLT_MAX		0x0fffU
#define CPNV_NV_FREQ_MHZ_MAX		0xffffU
#define CPNV_NV_MAX_DEV_CNT		0x0fU

enum cpnv_device_id {
	CPNV_DEV_INVALID = 0,
	CPNV_DEV_GPU = 1,
	CPNV_DEV_CPU_CLUSTER_0 = 2,
	CPNV_DEV_CPU_CLUSTER_1 = 3,
	CPNV_DEV_CPU_CLUSTER_2 = 4,
	CPNV_DEV_CPU_CLUSTER_3 = 5,
	CPNV_DEV_MAX = 6,
};

#define CPNV_CPU_CLUSTER_ID_BASE	CPNV_DEV_CPU_CLUSTER_0

#endif /* __CPNV_PLAT_H__ */
