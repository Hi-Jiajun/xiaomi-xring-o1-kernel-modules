/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024 Xiaomi Technologies Co., Ltd.
 * Bitmask values verified against OS4.0.5.0 mca_path_control.ko.
 */
#ifndef __HW_PATH_CONTROL_H__
#define __HW_PATH_CONTROL_H__

#include <linux/bits.h>
#include <linux/types.h>

typedef enum control_src {
	PATH_CONTROL_USB = BIT(0),      /* 0x01 */
	PATH_CONTROL_WLS = BIT(1),      /* 0x02 */
	PATH_CONTROL_WLS_REV = BIT(2),  /* 0x04 */
	PATH_CONTROL_OTG = BIT(3),      /* 0x08 */
	PATH_CONTROL_VDD = BIT(4),      /* 0x10 */
} CONTROL_SRC;

int mca_path_control_enable_gate(CONTROL_SRC src, bool enable);

#endif /* __HW_PATH_CONTROL_H__ */
