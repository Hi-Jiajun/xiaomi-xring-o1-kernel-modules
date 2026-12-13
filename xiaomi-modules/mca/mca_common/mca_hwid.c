// SPDX-License-Identifier: GPL-2.0
/*
 * mca_hwid.c
 *
 * get hwid infomation interface for power module
 *
 * Copyright (c) 2024-2024 Xiaomi Technologies Co., Ltd.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 */
#include <linux/module.h>
#include <mca/common/mca_hwid.h>
#include <mca/common/mca_log.h>
#include <hwid.h>

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_hwid"
#endif

static struct mca_hwid *phwid;
static DEFINE_MUTEX(g_mca_hwid_lock);

const struct mca_hwid *mca_get_hwid_info(void)
{
	struct mca_hwid *tmp;

	tmp = smp_load_acquire(&phwid);
	if (tmp)
		return tmp;

	mutex_lock(&g_mca_hwid_lock);
	if (!phwid) {
		tmp = kzalloc(sizeof(struct mca_hwid), GFP_KERNEL);
		if (!tmp) {
			mutex_unlock(&g_mca_hwid_lock);
			mca_log_err("kzalloc phwid failed\n");
			return NULL;
		}
		tmp->platform_version = get_hw_version_platform();
		tmp->country_version = get_hw_country_version();
		tmp->major_version = get_hw_version_major();
		tmp->minor_version = get_hw_version_minor();
		tmp->build_version = get_hw_version_build();
		tmp->hwid_value = get_hw_id_value();
		tmp->product_name = product_name_get();
		mca_log_err("platform_version: %d, country_version: %d, major_version: %d, minor_version: %d, build_version: %d",
			tmp->platform_version, tmp->country_version,
			tmp->major_version, tmp->minor_version, tmp->build_version);
		smp_store_release(&phwid, tmp);
	}
	tmp = phwid;
	mutex_unlock(&g_mca_hwid_lock);
	return tmp;
}
EXPORT_SYMBOL(mca_get_hwid_info);

static void __exit mca_hwid_exit(void)
{
	mutex_lock(&g_mca_hwid_lock);
	kfree(phwid);
	phwid = NULL;
	mutex_unlock(&g_mca_hwid_lock);
}
module_exit(mca_hwid_exit);

MODULE_DESCRIPTION("mca get hwid info");
MODULE_AUTHOR("wangyun5@xiaomi.com");
MODULE_LICENSE("GPL v2");
