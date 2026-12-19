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

#include "venc_power_manager.h"
#include <soc/xring/securelib/securec.h>
#include "linux/clk-provider.h"
#include "linux/clk.h"
#include "linux/err.h"
#include "linux/node.h"
#include "linux/of.h"
#include "linux/slab.h"
#include <soc/xring/xring_smmu_wrapper.h>
#include <linux/regulator/consumer.h>
#include "venc_clk_manager.h"
#include <soc/xring/xr-clk-provider.h>
#define ptr_null_and_return(ptr) {\
	if (ptr == NULL) {   \
		venc_pm_klog(LOGLVL_ERROR, "venc_pm: " fmt, ##__VA_ARGS__);  \
		return; \
	}  \
}
extern u32 always_on;

int venc_clk_init(venc_power_mgr *pm) {
	int ret = 0;
	struct device_node *node = NULL;
	const char *power_always_on = NULL;
	venc_clock *venc_clk;
	u32 work_rate = 0;
	u32 default_rate = 0;
	const char *name = NULL;

	venc_clk = kzalloc(sizeof(venc_clock), GFP_KERNEL);
	if (!venc_clk) {
		venc_pm_klog(LOGLVL_ERROR, "venc_clk kzalloc failed!\n");
		return -ENOMEM;
	}

	xring_k5_venc_dvfs_defaults(&pm->dvfs_cfg);
	strscpy(pm->tbu_name, "media2_smmu_tbu4", sizeof(pm->tbu_name));
	strscpy(pm->sid_name, "media2_smmu_sid3", sizeof(pm->sid_name));
	pm->sid = 4;
	pm->ssid = 8;

	node = of_find_compatible_node(NULL, NULL, "xring,vpu-enc");
	if (!node) {
		venc_pm_klog(LOGLVL_ERROR, "find xring vpu-enc node fail\n");
		ret = -ENODEV;
		goto err;
	}

	ret = of_property_read_string(node, "clock-names", &name);
	if (ret || !name || !strlen(name)) {
		venc_pm_klog(LOGLVL_ERROR, " %s node's clock name is empty, %d\n", node->name, ret);
		ret = ret ? ret : -EINVAL;
		goto err;
	}
	if (strncpy_s(venc_clk->clk_name, VENC_CLK_NAME_LEN, name, strlen(name))) {
		ret = -EINVAL;
		goto err;
	}

	ret = of_property_read_u32(node, "work-rate", &work_rate);
	if (ret || !work_rate) {
		venc_pm_klog(LOGLVL_ERROR, " %u node work_rate is empty, %d\n", work_rate, ret);
		ret = ret ? ret : -EINVAL;
		goto err;
	}
	ret = of_property_read_u32(node, "default-rate", &default_rate);
	if (ret || !default_rate) {
		venc_pm_klog(LOGLVL_ERROR, " %u node default_rate is empty, %d\n", default_rate, ret);
		ret = ret ? ret : -EINVAL;
		goto err;
	}

	pm->dvfs_cfg.work_rate = work_rate;
	pm->dvfs_cfg.default_rate = default_rate;
	of_property_read_u32(node, "low-temp-rate", &pm->dvfs_cfg.low_temp_rate);
	of_property_read_u32_array(node, "clk-rate", pm->dvfs_cfg.clk_rate,
				   XRING_K5_VPU_DVFS_LEVELS);
	of_property_read_u32_array(node, "pixel-level", pm->dvfs_cfg.pixel_level,
				   XRING_K5_VPU_DVFS_LEVELS);
	{
		const char *sval = NULL;
		u32 iommus_data[3] = { 0 };
		int cnt = of_property_count_strings(node, "power-levels-array");
		bool en = false;
		int idx;
		u32 parsed = 0;

		if (cnt > 0) {
			if (cnt > (int)XRING_K5_VPU_DVFS_LEVELS)
				cnt = (int)XRING_K5_VPU_DVFS_LEVELS;
			for (idx = 0; idx < cnt; idx++) {
				const char *lvl_str = NULL;
				u32 pbit = 0;

				if (of_property_read_string_index(node, "power-levels-array",
								  idx, &lvl_str) || !lvl_str)
					continue;
				if (!xring_k5_venc_parse_power_level(lvl_str, &pbit)) {
					strscpy(pm->power_levels_names[parsed], lvl_str,
						sizeof(pm->power_levels_names[parsed]));
					pm->power_levels_mask |= pbit;
					parsed++;
				} else {
					venc_pm_klog(LOGLVL_WARNING,
						     "unknown venc power-level[%d]=%s\n",
						     idx, lvl_str);
				}
			}
			pm->power_levels_num = parsed;
		}
		if (!of_property_read_string(node, "power-runtime-enable", &sval) &&
		    !xring_k5_parse_enable_str(sval, &en))
			pm->power_runtime_enable = en;
		if (!of_property_read_string(node, "tbu", &sval) && sval && sval[0])
			strscpy(pm->tbu_name, sval, sizeof(pm->tbu_name));
		if (!of_property_read_string(node, "sid", &sval) && sval && sval[0])
			strscpy(pm->sid_name, sval, sizeof(pm->sid_name));
		if (!of_property_read_u32_array(node, "iommus", iommus_data,
						ARRAY_SIZE(iommus_data))) {
			pm->sid = iommus_data[1];
			pm->ssid = iommus_data[2];
		}
	}

	if (of_property_read_string(node, "power-always-on",
			&power_always_on)) {
		venc_pm_klog(LOGLVL_INFO, "failed to get string power-always-on\n");
	} else {
		if (!strcmp(power_always_on, "enable")) {
			always_on = 1;
			pm->always_on_curr_state = 1;
		} else if (!strcmp(power_always_on, "disable")) {
			always_on = 0;
			pm->always_on_curr_state = 0;
		} else {
			venc_pm_klog(LOGLVL_INFO, "power-always-on invalid!\n");
		}
	}
	of_node_put(node);
	node = NULL;

	venc_clk->clk = devm_clk_get(pm->dev, venc_clk->clk_name);

	if (IS_ERR_OR_NULL(venc_clk->clk)) {
		venc_pm_klog(LOGLVL_ERROR, "failed to get %s\n", venc_clk->clk_name);
		ret = -EFAULT;
		goto err;
	}
	venc_clk->work_rate = work_rate;
	venc_clk->default_rate = default_rate;
	pm->venc_clk = venc_clk;

	return 0;
err:
	of_node_put(node);
	kfree(venc_clk);
	return ret;
}

void venc_clk_deinit(venc_clock *venc_clk) {
	if (!venc_clk) {
		venc_pm_klog(LOGLVL_ERROR, "venc_clock NULL, is already free!\n");
		return;
	}
	kfree(venc_clk);
}

static inline struct clk *_venc_get_clk(venc_power_mgr *pm) {
	if (!pm) {
		venc_pm_klog(LOGLVL_ERROR, "invalid parameter pm\n");
		return NULL;
	}
	if (!pm->venc_clk) {
		venc_pm_klog(LOGLVL_ERROR, "invalid parameter venc_clk\n");
		return NULL;
	}
	return pm->venc_clk->clk;
}

static inline char *_venc_get_clk_name(venc_clock *venc_clk) {
	if (!venc_clk) {
		venc_pm_klog(LOGLVL_ERROR, "invalid parameter venc_clk\n");
		return NULL;
	}
	return venc_clk->clk_name;
}


void venc_clk_rate_config(venc_power_mgr* power_mgr, unsigned long rate) {
	struct clk *clk;
	int ret = 0;
	int low_temp_state = media_dvs_is_low_temperature();
	unsigned long todo_rate = rate;
#ifdef VENC_CLK_ENABLE
	if (!power_mgr) {
		venc_pm_klog(LOGLVL_ERROR, "invalid parameter:power_mgr NULL！\n");
		return;
	}

	clk = _venc_get_clk(power_mgr);

	if (clk && __clk_is_enabled(clk)) {
		const char *clk_name = _venc_get_clk_name(power_mgr->venc_clk);
		unsigned long low_temp_cap = power_mgr->dvfs_cfg.low_temp_rate ?
					     power_mgr->dvfs_cfg.low_temp_rate :
					     VENC_CLK_MAX_RATE_LOW_TEMP;
		if (low_temp_state && rate > low_temp_cap) {
			todo_rate = low_temp_cap;
			venc_pm_klog(LOGLVL_INFO, "clk low temp protection!");
		}
		ret = clk_set_rate(clk, todo_rate);
		if (ret < 0) {
			venc_pm_klog(LOGLVL_ERROR, "failed to set clk %s to %lu, err:%d!\n",
			clk_name, todo_rate, ret);
		} else {
#ifdef CONFIG_ENC_CM_RUNTIME
			//Change the work frequency for the next power-on.
			if (todo_rate != power_mgr->venc_clk->default_rate) {
				power_mgr->venc_clk->work_rate = todo_rate;
			}
#endif
			venc_pm_klog(LOGLVL_DEBUG, "set rate: %lu Hz\n", todo_rate);
		}
		venc_pm_klog(LOGLVL_DEBUG, "clk_get_rate: %lu Hz\n", clk_get_rate(clk));
	}
#endif
}

/*
*0:success; !0:fail
*/
int venc_clk_enable(venc_power_mgr* power_mgr) {
	struct clk *clk;
	char *clk_name;
	int ret = 0;

#ifdef VENC_CLK_ENABLE
	if (!power_mgr) {
		venc_pm_klog(LOGLVL_ERROR, "invalid parameter:power_mgr NULL！\n");
		return -EINVAL;;
	}

	clk = _venc_get_clk(power_mgr);
	if (clk) {
		ret = clk_prepare_enable(clk);
		if (ret) {
			venc_pm_klog(LOGLVL_ERROR, "try to enable handrodec clk failed!\n");
		} else {
			clk_name = _venc_get_clk_name(power_mgr->venc_clk);
			venc_pm_klog(LOGLVL_INFO, "enable clk:%s success, to be set work rate\n", clk_name);
		}
	}
#endif
	return ret;
}

void venc_clk_disable(venc_power_mgr* power_mgr) {
	struct clk *clk;
	char *clk_name;
	unsigned long default_rate;
	int ret = 0;

#ifdef VENC_CLK_ENABLE
	if (!power_mgr) {
		venc_pm_klog(LOGLVL_ERROR, "invalid parameter:power_mgr NULL！\n");
		return;
	}

	clk = _venc_get_clk(power_mgr);

	if (clk) {
		clk_name = _venc_get_clk_name(power_mgr->venc_clk);
		clk_disable_unprepare(clk);
		venc_pm_klog(LOGLVL_INFO, "disable clk:%s, clk already be set default rate!\n", clk_name);
	}
#endif
}
