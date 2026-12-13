/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA HWID header reconstructed from
 * xiaomi-modules/mca/mca_common/mca_hwid.c and OS4 mca_hwid.ko disassembly
 * (sizeof(struct mca_hwid) == 0x28).
 */
#ifndef _MCA_COMMON_MCA_HWID_H_
#define _MCA_COMMON_MCA_HWID_H_

#include <linux/slab.h>
#include <linux/types.h>

struct mca_hwid {
	unsigned int platform_version;
	unsigned int country_version;
	unsigned int major_version;
	unsigned int minor_version;
	unsigned int build_version;
	unsigned int product_adc;
	unsigned int build_adc;
	unsigned int hwid_value;
	const char *product_name;
};

const struct mca_hwid *mca_get_hwid_info(void);

#endif /* _MCA_COMMON_MCA_HWID_H_ */
