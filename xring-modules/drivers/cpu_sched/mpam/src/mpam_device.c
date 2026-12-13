// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2022-2023, X-Ring technologies Inc., All rights reserved.
 */

#include "mpam_partid_map_mgr.h"
#include "mpam_user_interface.h"
#include <linux/of.h>

#define TAG "xring-mpam: "

/* MPAM isn't available until all the MSC have been probed. */
static int s_fw_num_msc;
static u32 s_mpam_num_msc;

static u16 s_mpam_partid_max = 0xffffU;
static bool s_partid_max_published;

bool mpam_partid_check(u16 partid)
{
	bool ret = true;

	if (!s_partid_max_published || partid > s_mpam_partid_max)
		ret = false;

	return ret;
}

int mpam_get_max_partid(void)
{
	return s_partid_max_published ? s_mpam_partid_max : -EPERM;
}

/*
 * Return positive New max partid if input is valid
 * else return negative.
 * THIS FUNCTION NOT SUPPORT PARALLELISM
 */
int mpam_update_max_partid(u16 device_max_partid)
{
	if (s_partid_max_published)
		return -EPERM;

	if (device_max_partid == 0) {
		pr_err(TAG "Input partid_max zero\n");
		return -EINVAL;
	}

	if (device_max_partid < s_mpam_partid_max)
		s_mpam_partid_max = device_max_partid;

	return s_mpam_partid_max;
}

static int mpam_msc_init(struct mpam_msc *msc)
{
	int ret = 0;

	mutex_lock(&msc->lock);
	if (msc->probed) {
		dev_warn(mpam_msc_dev(msc), "MPAM MSC %d has been inited!\n", msc->id);
		goto unlock_out;
	}

	ret = mpam_msc_hw_probe(msc);
	if (ret)
		goto unlock_out;

	ret = mpam_msc_register_irqs(msc);
	if (ret)
		goto unlock_out;

	ret = mpam_msc_sysfs_interface_init(msc);
	if (ret)
		mpam_msc_free_irqs(msc);

unlock_out:
	mutex_unlock(&msc->lock);
	return ret;
}

int mpam_enable_once(void)
{
	int err = 0;

	s_partid_max_published = true;

	err = mpam_map_mgr_init();
	if (err)
		return err;

	err = mpam_sysfs_interface_init();
	if (err)
		return err;

	return 0;
}

static bool s_core_checked;
static bool s_enabled_once;

static int platform_mpam_probe(struct platform_device *pdev)
{
	struct mpam_msc *msc = NULL;
	struct resource *res = NULL;
	int ret = 0;

	if (!s_core_checked) {
		ret = mpam_core_function_check();
		if (ret)
			return ret;
		s_core_checked = true;
	}

	msc = devm_kzalloc(&pdev->dev, sizeof(*msc), GFP_KERNEL);
	if (IS_ERR_OR_NULL(msc)) {
		dev_err(&pdev->dev, "alloc error\n");
		return -ENOMEM;
	}

	msc->id = s_mpam_num_msc++;
	msc->pdev = pdev;

	mutex_init(&msc->lock);
	spin_lock_init(&msc->part_sel_lock);

	msc->mapped_hwpage =
		devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(msc->mapped_hwpage)) {
		ret = PTR_ERR(msc->mapped_hwpage);
		s_mpam_num_msc--;
		dev_err(&pdev->dev, "Failed to map MPAM base address\n");
		return ret;
	}

	msc->mapped_hwpage_sz = resource_size(res);

	/* Publish drvdata before mpam_msc_init() creates sysfs attributes. */
	platform_set_drvdata(pdev, msc);

	ret = mpam_msc_init(msc);
	if (ret) {
		platform_set_drvdata(pdev, NULL);
		s_mpam_num_msc--;
		return ret;
	}

	if (!s_enabled_once && s_fw_num_msc > 0 && s_mpam_num_msc == (u32)s_fw_num_msc) {
		ret = mpam_enable_once();
		if (ret) {
			pr_err(TAG "MPAM Enable Failed, errcode=%d\n", ret);
		} else {
			s_enabled_once = true;
			(void)mpam_apply_tier_profiles(msc);
		}
	}
	return 0;
}

static void platform_mpam_remove(struct platform_device *pdev)
{
	struct mpam_msc *msc = platform_get_drvdata(pdev);

	if (!msc)
		return;
	mutex_lock(&msc->lock);
	mpam_msc_sysfs_interface_exit(msc);
	mpam_msc_free_irqs(msc);
	mutex_unlock(&msc->lock);
	platform_set_drvdata(pdev, NULL);
	if (s_mpam_num_msc > 0U)
		s_mpam_num_msc--;
}

static int mpam_dt_count_msc(void)
{
	struct device_node *np = NULL;
	int count = 0;

	for_each_compatible_node(np, NULL, "xring,mpam") {
		if (of_device_is_available(np))
			++count;
	}

	return count;
}

static const struct of_device_id g_mpam_of_match[] = {
	{
		.compatible = "xring,mpam",
	},
	{},
};
MODULE_DEVICE_TABLE(of, g_mpam_of_match);

static struct platform_driver g_mpam_driver = {
	.probe = platform_mpam_probe,
	.remove = platform_mpam_remove,
	.driver = { .name = "mpam",
		    .owner = THIS_MODULE,
		    .of_match_table = g_mpam_of_match },
};

static int __init mpam_device_init(void)
{
	s_fw_num_msc = mpam_dt_count_msc();
	s_mpam_num_msc = 0;
	s_mpam_partid_max = 0xffffU;
	s_partid_max_published = false;
	s_core_checked = false;
	s_enabled_once = false;

	if (s_fw_num_msc <= 0)
		pr_info(TAG "No xring,mpam DT node present; registering idle platform_driver\n");

	return platform_driver_register(&g_mpam_driver);
}

static void __exit mpam_device_exit(void)
{
	if (s_enabled_once) {
		mpam_sysfs_interface_exit();
		mpam_map_mgr_exit();
		s_enabled_once = false;
	}
	platform_driver_unregister(&g_mpam_driver);
}

module_init(mpam_device_init);
module_exit(mpam_device_exit);

MODULE_AUTHOR("Yimin Lou <louyimin@xiaomi.com>");
MODULE_DESCRIPTION("X-ring DynamIQ Shared Unit MPAM driver");
MODULE_LICENSE("GPL v2");
