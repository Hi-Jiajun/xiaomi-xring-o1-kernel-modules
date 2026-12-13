/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room minimal header for QTI ADSP glink references guarded out on
 * XRING O1 (OS4.0.5.0 wireless/monitor modules carry zero glink undefs).
 */
#ifndef _MCA_COMMON_MCA_ADSP_GLINK_H_
#define _MCA_COMMON_MCA_ADSP_GLINK_H_

#include <linux/errno.h>
#include <linux/types.h>

enum mca_adsp_prop_id {
	ADSP_PROP_ID_DC_INPUT_CURR_LIMIT = 0,
};

static inline int mca_adsp_glink_write_prop(int prop_id, const void *buf, size_t len)
{
	return -EOPNOTSUPP;
}

#endif /* _MCA_COMMON_MCA_ADSP_GLINK_H_ */
