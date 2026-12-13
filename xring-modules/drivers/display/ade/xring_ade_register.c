// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2023-2024 XRing Technologies Co., Ltd.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

#include <soc/xring/display/dpu_mdr.h>
#include "xplayer/xring_xplayer_drv.h"
#include "dpu_helper/dpu_drv.h"

static int __init xring_ade_register(void)
{
	int ret;

	if (g_dpu_mdr)
		WRITE_ONCE(g_dpu_mdr->edr_dump, edr_drv_submit_api_sync);

	ret = xplayer_drv_register();
	if (ret) {
		if (g_dpu_mdr)
			WRITE_ONCE(g_dpu_mdr->edr_dump, NULL);
		pr_err("xplayer register fail\n");
		return -EINVAL;
	}

	return 0;
}

static void __exit xring_ade_unregister(void)
{
	xplayer_drv_unregister();
	if (g_dpu_mdr)
		WRITE_ONCE(g_dpu_mdr->edr_dump, NULL);
}

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("XRING O1 Display ADE XPlayer Driver");
module_init(xring_ade_register);
module_exit(xring_ade_unregister);
