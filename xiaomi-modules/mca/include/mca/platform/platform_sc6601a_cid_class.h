/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA subpmic SC6601A CID class header reconstructed from
 * xiaomi-modules/mca/mca_platform/mca_platform_subpmic_cid_class.c.
 */
#ifndef _MCA_PLATFORM_SC6601A_CID_CLASS_H_
#define _MCA_PLATFORM_SC6601A_CID_CLASS_H_

#include <linux/types.h>

struct platform_class_buckchg_sc6601a_cid_ops {
	bool (*get_cid_status)(bool *status, void *data);
};

struct platform_class_buckchg_sc6601a_cid_strict_ops {
	int (*get_cid_status_strict)(bool *status, void *data);
};

bool platform_class_buckchg_cid_is_init_ok(void);
int platform_class_buckchg_ops_cid_register(unsigned int role, void *data,
	struct platform_class_buckchg_sc6601a_cid_ops *ops);
int platform_class_buckchg_ops_get_cid_status(unsigned int role, bool *status);
int platform_class_buckchg_ops_cid_register_strict(unsigned int role, void *data,
	const struct platform_class_buckchg_sc6601a_cid_strict_ops *ops);
int platform_class_buckchg_ops_get_cid_status_strict(unsigned int role, bool *status);

#endif /* _MCA_PLATFORM_SC6601A_CID_CLASS_H_ */
