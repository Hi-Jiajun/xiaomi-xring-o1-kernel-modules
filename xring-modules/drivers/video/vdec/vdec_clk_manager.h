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

#ifndef _VDEC_CLK_MANAGER_H_
#define _VDEC_CLK_MANAGER_H_

#include <linux/clk.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include "hantrovcmd_priv.h"

#define VDEC_CLK_MAX_RATE 835584000
#define VDEC_CLK_MID_RATE 417792000
#define VDEC_CLK_MIN_RATE 278528000
#define VDEC_CLK_MAX_RATE_LOW_TEMP VDEC_CLK_MID_RATE

enum clk_mgr_update_mode{
    CLK_MGR_PUSH,
    CLK_MGR_POP
};

typedef struct {
    unsigned int max_clk_rate_num;
    unsigned int mid_clk_rate_num;
    unsigned int min_clk_rate_num;
} cmdbuf_clk_rate_mgr;

struct vdec_clk_owner_node {
    unsigned long owner;
    void *po;
    u64 clk_rate;
    struct hlist_node hnode;
};

typedef struct {
    struct clk *clk;
    cmdbuf_clk_rate_mgr clk_rate_mgr;
    spinlock_t owner_lock;
    struct hlist_head owner_ht[XRING_K5_VDEC_OWNER_HASH_BUCKETS];
    struct xring_k5_vpu_dvfs_cfg dvfs_cfg;
} vdec_clk_mgr;

vdec_clk_mgr* vdec_clk_mgr_init(struct clk *clk);

void vdec_clk_mgr_deinit(vdec_clk_mgr* cm);

void vdec_clk_mgr_update(vdec_clk_mgr* cm, u64 clk_rate, enum clk_mgr_update_mode mode);

u64 vdec_clk_mgr_get_rate(vdec_clk_mgr* cm);

int xring_vdec_clk_mgr_update_owner(vdec_clk_mgr *cm, unsigned long owner, u64 clk_rate);

int xring_vdec_clk_mgr_update_owner_po(vdec_clk_mgr *cm, void *po,
                                       unsigned long owner, u64 clk_rate);

int xring_vdec_clk_mgr_remove_owner(vdec_clk_mgr *cm, unsigned long owner);

void xring_vdec_clk_mgr_remove_by_po(vdec_clk_mgr *cm, void *po);

#endif