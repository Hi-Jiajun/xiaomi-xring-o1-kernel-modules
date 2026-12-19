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
#include <linux/slab.h>
#include <linux/platform_device.h>
#include "venc_clk_manager.h"
#include "venc_clk.h"

extern struct platform_device *platformdev;

venc_clk_mgr* venc_clk_mgr_init(struct clk *clk) {
    venc_clk_mgr *cm = NULL;

    if (!clk) {
        venc_cm_klog(LOGLVL_ERROR, "clk is NULL, invalid para!\n");
        return NULL;
    }

    cm = kzalloc(sizeof(venc_clk_mgr), GFP_KERNEL);
    if (!cm) {
        venc_cm_klog(LOGLVL_ERROR, "venc_clk_mgr kzalloc failed!\n");
        return NULL;
    }

    cm->clk = clk;
    spin_lock_init(&cm->lock);
    cm->clk_rates[0] = VENC_CLK_MIN_RATE;
    cm->clk_rates[1] = VENC_CLK_MID_RATE;
    cm->clk_rates[2] = VENC_CLK_MAX_RATE;

    return cm;
}

void venc_clk_mgr_set_levels(venc_clk_mgr *cm, const u32 rates[3]) {
    unsigned long flags;

    if (!cm || !rates)
        return;
    if (rates[0] && rates[1] >= rates[0] && rates[2] >= rates[1]) {
        spin_lock_irqsave(&cm->lock, flags);
        cm->clk_rates[0] = rates[0];
        cm->clk_rates[1] = rates[1];
        cm->clk_rates[2] = rates[2];
        spin_unlock_irqrestore(&cm->lock, flags);
    }
}

void venc_clk_mgr_set_fixed_freq(venc_clk_mgr *cm, bool enable) {
    unsigned long flags;

    if (!cm)
        return;
    spin_lock_irqsave(&cm->lock, flags);
    if (enable) {
        cm->fixed_clk_rate++;
    } else if (cm->fixed_clk_rate > 0) {
        cm->fixed_clk_rate--;
    }
    spin_unlock_irqrestore(&cm->lock, flags);
}

u32 venc_clk_mgr_get_fixed_freq(venc_clk_mgr *cm) {
    unsigned long flags;
    u32 val;

    if (!cm)
        return 0;
    spin_lock_irqsave(&cm->lock, flags);
    val = cm->fixed_clk_rate;
    spin_unlock_irqrestore(&cm->lock, flags);
    return val;
}

void venc_clk_mgr_deinit(venc_clk_mgr *cm) {
    if (!cm) {
        venc_cm_klog(LOGLVL_ERROR, "clk_mgr is NULL, invalid para!\n");
        return;
    }
    // cm->clk will free in hantroenc_power_mgr_deinit
    if (cm) {
        kfree(cm);
    }
}

static void venc_clk_mgr_push(venc_clk_mgr  *cm, u64 rate) {
    if (!cm) {
        venc_cm_klog(LOGLVL_ERROR, "clk_mgr is NULL, invalid para!\n");
        return;
    }
    if (rate == cm->clk_rates[2] || rate == VENC_CLK_MAX_RATE)
        cm->clk_rate_mgr.max_clk_rate_num++;
    else if (rate == cm->clk_rates[1] || rate == VENC_CLK_MID_RATE)
        cm->clk_rate_mgr.mid_clk_rate_num++;
    else if (rate == cm->clk_rates[0] || rate == VENC_CLK_MIN_RATE)
        cm->clk_rate_mgr.min_clk_rate_num++;
}

static void venc_clk_mgr_pop(venc_clk_mgr *cm, u64 rate) {
    if (!cm) {
        venc_cm_klog(LOGLVL_ERROR, "clk_mgr is NULL, invalid para!\n");
        return;
    }
    if (rate == cm->clk_rates[2] || rate == VENC_CLK_MAX_RATE) {
        if (cm->clk_rate_mgr.max_clk_rate_num > 0)
            cm->clk_rate_mgr.max_clk_rate_num--;
    } else if (rate == cm->clk_rates[1] || rate == VENC_CLK_MID_RATE) {
        if (cm->clk_rate_mgr.mid_clk_rate_num > 0)
            cm->clk_rate_mgr.mid_clk_rate_num--;
    } else if (rate == cm->clk_rates[0] || rate == VENC_CLK_MIN_RATE) {
        if (cm->clk_rate_mgr.min_clk_rate_num > 0)
            cm->clk_rate_mgr.min_clk_rate_num--;
    }
}

void venc_clk_mgr_update(venc_clk_mgr *cm, u64 clk_rate, enum clk_mgr_update_mode mode) {
    unsigned long flags;
    unsigned int max_num, mid_num, min_num;

    if (!cm) {
        venc_cm_klog(LOGLVL_ERROR, "clk_mgr is NULL!\n");
        return;
    }
    // Maintain the maximum frequency in cmdbuf of all work linked
    // lists.
    spin_lock_irqsave(&cm->lock, flags);
    if (mode == CLK_MGR_PUSH) {
        venc_clk_mgr_push(cm, clk_rate);
    } else if (mode == CLK_MGR_POP) {
        venc_clk_mgr_pop(cm, clk_rate);
    }
    max_num = cm->clk_rate_mgr.max_clk_rate_num;
    mid_num = cm->clk_rate_mgr.mid_clk_rate_num;
    min_num = cm->clk_rate_mgr.min_clk_rate_num;
    spin_unlock_irqrestore(&cm->lock, flags);
    venc_cm_klog(LOGLVL_DEBUG,
                 "[runtime_freq] venc_clk_mgr_update mode = %d, max mid min [%u %u %u]",
                 mode, max_num, mid_num, min_num);
}

u64 venc_clk_mgr_get_rate(venc_clk_mgr *cm) {
    unsigned long flags;
    unsigned int max_num, mid_num, min_num;
    u64 desire_rate = 0;

    if (!cm) {
        venc_cm_klog(LOGLVL_ERROR, "invalid parameter:clk_mgr NULL!\n");
        return 0;
    }
    // return max rate
    spin_lock_irqsave(&cm->lock, flags);
    max_num = cm->clk_rate_mgr.max_clk_rate_num;
    mid_num = cm->clk_rate_mgr.mid_clk_rate_num;
    min_num = cm->clk_rate_mgr.min_clk_rate_num;
    if (max_num) {
      desire_rate = cm->clk_rates[2];
    } else if (mid_num) {
      desire_rate = cm->clk_rates[1];
    } else if (min_num) {
      desire_rate = cm->clk_rates[0];
    } else {
      desire_rate = 0;
    }
    spin_unlock_irqrestore(&cm->lock, flags);
    venc_cm_klog(LOGLVL_DEBUG,
                 "[runtime_freq]venc_clk_mgr_get_rate max mid min [%u %u %u] "
                 "desire_rate = %llu",
                 max_num, mid_num, min_num, desire_rate);
    return desire_rate;
}
