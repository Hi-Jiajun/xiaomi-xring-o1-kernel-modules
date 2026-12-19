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

#include <linux/io.h>
#include <linux/limits.h>
#include <linux/of.h>

#include "dsi_ctrl_hw.h"
#include "dsi_common.h"
#include "dpu_log.h"

static noinline int dsi_ctrl_hw_blk_parse_sub(struct platform_device *pdev,
		struct dpu_hw_blk *hw_blk, const char *name, bool need_remap)
{
	void __iomem *iomem_ptr;
	struct resource *res;
	resource_size_t size;
	u32 blk_offset = 0;
	u32 index;
	int ret;

	if (!pdev || !hw_blk || !name)
		return -EINVAL;

	if (of_property_read_u32(pdev->dev.of_node, "cell-index", &index))
		index = 0;

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);
	if (!res) {
		DSI_ERROR("failed to get memory resource: %s\n", name);
		return -EINVAL;
	}

	if (res->end < res->start) {
		DSI_ERROR("invalid %s resource bounds: start=0x%llx end=0x%llx\n",
				name, (unsigned long long)res->start,
				(unsigned long long)res->end);
		return -EINVAL;
	}

	size = resource_size(res);

	if (need_remap) {
		if (size == 0 || (u64)size > U32_MAX) {
			DSI_ERROR("invalid remap size for %s: size=0x%llx\n",
					name, (unsigned long long)size);
			return -EINVAL;
		}
		iomem_ptr = ioremap(res->start, size);
		if (!iomem_ptr) {
			DSI_ERROR("failed to remap blk: %s\n", name);
			return -ENOMEM;
		}
		hw_blk->iomem_base = iomem_ptr;
		hw_blk->base_addr = (u32)res->start;
		hw_blk->blk_id = index;
		hw_blk->blk_offset = 0;
		hw_blk->blk_len = (u32)size;
	} else {
		ret = dsi_resolve_dpu_blk_offset(res->start, size, &blk_offset);
		if (ret) {
			DSI_ERROR("invalid %s memory resource: start=0x%llx size=0x%llx ret=%d\n",
					name, (unsigned long long)res->start,
					(unsigned long long)size, ret);
			return ret;
		}
		hw_blk->base_addr = MEM_DPU_BASE_ADDR;
		hw_blk->blk_id = index;
		hw_blk->blk_offset = blk_offset;
		hw_blk->blk_len = (u32)size;
		DSI_INFO("%s-%u blk: base=0x%x offset=0x%x len=0x%x (dt_start=0x%llx)\n",
				name, index, hw_blk->base_addr,
				hw_blk->blk_offset, hw_blk->blk_len,
				(unsigned long long)res->start);
	}

	DSI_DEBUG("%s base_addr: 0x%x, len:%d, offset:0x%x\n",
			name, hw_blk->base_addr, hw_blk->blk_len,
			hw_blk->blk_offset);
	return 0;
}

void dsi_ctrl_hw_blk_unmap(struct dsi_ctrl_hw *ctrl_hw)
{
	if (!ctrl_hw)
		return;

	if (ctrl_hw->sctrl_blk.iomem_base) {
		iounmap(ctrl_hw->sctrl_blk.iomem_base);
		ctrl_hw->sctrl_blk.iomem_base = NULL;
	}
	if (ctrl_hw->ctrl_blk.iomem_base) {
		iounmap(ctrl_hw->ctrl_blk.iomem_base);
		ctrl_hw->ctrl_blk.iomem_base = NULL;
	}
}

static int dsi_ctrl_hw_blk_parse(struct platform_device *pdev,
		struct dsi_ctrl_hw *ctrl_hw)
{
	static const char *ctrl_base_name = "ctrl_base";
	static const char *sctrl_base_name = "sctrl_base";
	static const char *dctrl_base_name = "dctrl_base";
	static const char *dsctrl_base_name = "dsctrl_base";

	int ret = 0;

	ctrl_hw->ctrl_blk.iomem_base = NULL;
	ctrl_hw->sctrl_blk.iomem_base = NULL;

	/* TODO: avoid remap the ctrl/sctrl twice */
	ret = dsi_ctrl_hw_blk_parse_sub(pdev,
			&ctrl_hw->ctrl_blk, ctrl_base_name, true);
	if (ret) {
		DSI_ERROR("parse ctrl hw blk failed, ret=%d\n", ret);
		goto err_unmap;
	}

	/* TODO: avoid remap the ctrl/sctrl twice */
	ret = dsi_ctrl_hw_blk_parse_sub(pdev,
			&ctrl_hw->sctrl_blk, sctrl_base_name, true);
	if (ret) {
		DSI_ERROR("parse sctrl hw blk failed, ret=%d\n", ret);
		goto err_unmap;
	}

	ret = dsi_ctrl_hw_blk_parse_sub(pdev,
			&ctrl_hw->dctrl_blk, dctrl_base_name, false);
	if (ret) {
		DSI_ERROR("parse dctrl hw blk failed, ret=%d\n", ret);
		goto err_unmap;
	}

	ret = dsi_ctrl_hw_blk_parse_sub(pdev,
			&ctrl_hw->dsctrl_blk, dsctrl_base_name, false);
	if (ret) {
		DSI_ERROR("parse dsctrl hw blk failed, ret=%d\n", ret);
		goto err_unmap;
	}

	return 0;

err_unmap:
	dsi_ctrl_hw_blk_unmap(ctrl_hw);
	return ret;
}

int dsi_ctrl_hw_parse(struct platform_device *pdev,
		struct dsi_ctrl_hw *ctrl_hw)
{
	const char *ctrl_hw_version;
	int ret;

	if (!pdev || !ctrl_hw)
		return -EINVAL;

	ret = dsi_ctrl_hw_blk_parse(pdev, ctrl_hw);
	if (ret) {
		DSI_ERROR("failed to parse ctrl hw blks, ret=%d\n", ret);
		return ret;
	}

	ctrl_hw->ctrl_blks.ctrl_blk = &ctrl_hw->ctrl_blk;
	ctrl_hw->ctrl_blks.sctrl_blk = &ctrl_hw->sctrl_blk;

	ctrl_hw->ctrl_blks.dctrl_blk = &ctrl_hw->dctrl_blk;
	ctrl_hw->ctrl_blks.dsctrl_blk = &ctrl_hw->dsctrl_blk;

	ctrl_hw_version = of_get_property(pdev->dev.of_node, "vesrion", NULL);
	if (!ctrl_hw_version) {
		ctrl_hw->version = DSI_CTRL_VERSION_UNKNOWN;
		DSI_ERROR("unable to get ctrl version dts property\n");
	} else {
		if (!strcmp(ctrl_hw_version, "v2.0"))
			ctrl_hw->version = DSI_CTRL_VERSION_2_0;
	}

	DSI_DEBUG("get ctrl version :%d\n", ctrl_hw->version);

	return 0;
}
