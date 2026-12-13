/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024-2026 XRing Technologies Co., Ltd.
 *
 * Clean-room DPU MDR/EDR dump hook shared between xring-drm and xring-ade.
 */

#ifndef _XRING_DISPLAY_DPU_MDR_H_
#define _XRING_DISPLAY_DPU_MDR_H_

#include <linux/types.h>

struct dpu_mdr {
	int (*edr_dump)(uint16_t type, uint16_t subtype, uint32_t loginfo, char *path);
};

extern struct dpu_mdr *g_dpu_mdr;

#endif /* _XRING_DISPLAY_DPU_MDR_H_ */
