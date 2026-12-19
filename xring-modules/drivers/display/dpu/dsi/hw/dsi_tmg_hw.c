// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2023-2023 XRing Technologies Co., Ltd.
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

#include <linux/of_address.h>
#include <linux/of.h>

#include "dsi_tmg_hw.h"
#include "dsi_common.h"
#include "dpu_log.h"

static int dsi_tmg_hw_parse_hw_blk(struct platform_device *pdev,
		struct device_node *np, struct dpu_hw_blk *hw_blk)
{
	struct resource res;
	resource_size_t size;
	u32 blk_offset = 0;
	u32 index;
	int ret;

	if (!np || !hw_blk)
		return -EINVAL;

	if (of_property_read_u32(np, "cell-index", &index))
		index = 0;

	ret = of_address_to_resource(np, 0, &res);
	if (ret != 0) {
		DSI_ERROR("failed to get memory resource\n");
		return -EINVAL;
	}

	if (res.end < res.start) {
		DSI_ERROR("invalid tmg resource bounds: start=0x%llx end=0x%llx\n",
				(unsigned long long)res.start,
				(unsigned long long)res.end);
		return -EINVAL;
	}

	size = resource_size(&res);
	ret = dsi_resolve_dpu_blk_offset(res.start, size, &blk_offset);
	if (ret) {
		DSI_ERROR("invalid tmg memory resource: start=0x%llx size=0x%llx ret=%d\n",
				(unsigned long long)res.start,
				(unsigned long long)size, ret);
		return ret;
	}

	hw_blk->blk_len = (u32)size;
	hw_blk->blk_id = index;
	hw_blk->base_addr = MEM_DPU_BASE_ADDR;
	hw_blk->blk_offset = blk_offset;
	DSI_INFO("tmg-%u blk: base=0x%x offset=0x%x len=0x%x (dt_start=0x%llx)\n",
			index, hw_blk->base_addr, hw_blk->blk_offset,
			hw_blk->blk_len, (unsigned long long)res.start);

	return 0;
}

int dsi_tmg_hw_parse(struct platform_device *pdev,
		struct device_node *np, struct dsi_tmg_hw *tmg_hw)
{
	int ret = 0;

	if (!np || !tmg_hw)
		return -EINVAL;

	ret = dsi_tmg_hw_parse_hw_blk(pdev, np, &tmg_hw->hw_blk);
	if (ret) {
		DSI_ERROR("parse tmg hw blk failed\n");
		return ret;
	}

	return 0;
}
