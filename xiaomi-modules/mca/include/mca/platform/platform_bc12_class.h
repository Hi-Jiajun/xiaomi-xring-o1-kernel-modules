/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA platform BC1.2 class header reconstructed from
 * xiaomi-modules/mca/mca_platform/mca_platform_bc12_class.c and OS4 disassembly
 * (BC12_MAX_ROLE=2, ops offsets 0x00/0x08/0x10).
 */
#ifndef _MCA_PLATFORM_BC12_CLASS_H_
#define _MCA_PLATFORM_BC12_CLASS_H_

#include <linux/types.h>

enum platform_bc12_role {
	BC12_MAIN_ROLE = 0,
	BC12_AUX_ROLE = 1,
	BC12_MAX_ROLE = 2,
};

struct platform_bc12_class_ops {
	int (*bc12_det_en)(int en, void *data);
	int (*get_charge_type)(int *value, void *data);
	int (*bc12_det_done)(void *data, bool *value);
};

int platform_bc12_class_ops_register(unsigned int role,
	struct platform_bc12_class_ops *ops, void *data);

#endif /* _MCA_PLATFORM_BC12_CLASS_H_ */
