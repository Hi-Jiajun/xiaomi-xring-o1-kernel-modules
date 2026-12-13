// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2024-2024, X-Ring technologies Inc., All rights reserved.
 * Description: xrse driver
 * Modify time: 2024-04-03
 */

#include "dfx/xrse_mdr.h"
#include "xrse_cmd.h"
#include "xrse_internal.h"
#include "secboot/secboot_status_check.h"
#include "soc/xring/xrse/xrse.h"
#include "soc/xring/xrse/secboot_verify.h"
#include <linux/arm-smccc.h>
#include <linux/preempt.h>
#include <linux/memory.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/seq_file.h>
#include <linux/arm-smccc.h>
#include <linux/module.h>
#include <linux/stat.h>
#include <linux/types.h>
#include <linux/debugfs.h>
#include <linux/irqreturn.h>
#include <linux/version.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <soc/xring/securelib/securec.h>
#include <dt-bindings/xring/platform-specific/fcm_acpu_address_map.h>
#include <dt-bindings/xring/platform-specific/lpis_actrl.h>

#define MODULE_NAME (256)
#define XRSE_READY_STATUS_REG      (ACPU_LPIS_ACTRL + LPIS_ACTRL_SC_RSV_NS_1)
#define XRSE_READY_STATUS_REG_SIZE (4) /* 4Bytes */
#define USRRW_GRPRW_MODE           (0660)

static void __iomem *g_xrse_status_reg;
static struct platform_device *g_xrse_dev;

static ssize_t xrse_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int ret = 0;

	xrse_debug("enter xrse show\n");

	ret = xrse_cmd_res_show(buf);
	if (ret < 0) {
		xrse_err("result show fail. ret:%d\n", ret);
		return ret;
	}

	xrse_debug("result show success\n");
	return ret;
}

static ssize_t xrse_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
	int ret;

	xrse_debug("enter xrse store, buf:%s, count:%zu", buf, count);

	/* reading out xrse show cmd input */
	ret = xrse_parse_cmd_store(buf, count);
	if (ret) {
		xrse_err("failed to parse and exec cmd input, ret:%d\n", ret);
		return ret;
	}

	xrse_debug("store success\n");

	return count;
}

static DEVICE_ATTR(xrse, USRRW_GRPRW_MODE, xrse_show, xrse_store);

static struct attribute *g_xrse_attrs[] = {
	&dev_attr_xrse.attr,
	NULL,
};

static struct attribute_group g_xrse_attr_group = {
	.attrs = g_xrse_attrs,
};

static bool g_xrse_dfx_registered;
#if IS_ENABLED(CONFIG_XRING_MITEE_SUPPORT)
static bool g_xrse_secboot_registered;
#endif
static bool g_xrse_basic_registered;

bool is_xrse_ready(void)
{
	if (!g_xrse_status_reg)
		return false;

	return (readl(g_xrse_status_reg) & (1 << XRSE_READY_STATUS_SHIFT)) ? true : false;
}

static int xrse_register_sub_pdev(bool hw_present)
{
	int ret;

	ret = xrse_dfx_init();
	if (ret != 0) {
		pr_err("fail to register xrse dfx: %d\n", ret);
		return ret;
	}
	g_xrse_dfx_registered = true;

#if IS_ENABLED(CONFIG_XRING_MITEE_SUPPORT)
	if (hw_present) {
		ret = secboot_verify_ca_init();
		if (ret != 0) {
			pr_err("fail to register xrse secboot: %d\n", ret);
			xrse_dfx_exit();
			g_xrse_dfx_registered = false;
			return ret;
		}
		g_xrse_secboot_registered = true;
	}
#endif

	if (hw_present) {
		ret = kernel_rodata_rip_request();
		if (ret != 0)
			pr_err("fail to request kernel rodata rip\n");
	}

	return 0;
}

static void xrse_unregister_sub_pdev(void)
{
#if IS_ENABLED(CONFIG_XRING_MITEE_SUPPORT)
	if (g_xrse_secboot_registered) {
		secboot_verify_ca_exit();
		g_xrse_secboot_registered = false;
	}
#endif
	if (g_xrse_dfx_registered) {
		xrse_dfx_exit();
		g_xrse_dfx_registered = false;
	}
}

static int xrse_dev_probe(struct platform_device *pdev)
{
	int ret;

	pr_info("xrse dev probe\n");

	ret = of_platform_populate(pdev->dev.of_node, NULL, NULL, &pdev->dev);
	if (ret)
		pr_info("xrse add child nodes failed, ret=%d\n", ret);
	else
		pr_info("xrse add child nodes success\n");

	ret = sysfs_create_group(&pdev->dev.kobj, &g_xrse_attr_group);
	if (ret) {
		pr_err("xrse failed to create sysfs group!\n");
		return ret;
	}

	g_xrse_dev = pdev;

	return ret;
}

static void xrse_dev_remove(struct platform_device *pdev)
{
	pr_info("xrse dev remove\n");
	sysfs_remove_group(&pdev->dev.kobj, &g_xrse_attr_group);
	if (g_xrse_dev == pdev)
		g_xrse_dev = NULL;
}

static const struct of_device_id xrse_of_match[] = {
	{ .compatible = "xring,xrse" },
	{ /* Sentinel */ }
};
MODULE_DEVICE_TABLE(of, xrse_of_match);

static struct platform_driver xrse_driver = {
	.probe = xrse_dev_probe,
	.remove = xrse_dev_remove,
	.driver = {
		.name = "xrse-dev",
		.of_match_table = of_match_ptr(xrse_of_match),
	},
};

static int xrse_basic_init(void)
{
	return platform_driver_register(&xrse_driver);
}

static void xrse_basic_exit(void)
{
	platform_driver_unregister(&xrse_driver);
}

static int __init xrse_init(void)
{
	struct device_node *np;
	bool hw_present = false;
	int ret;

	pr_info("xrse driver init++\n");

	np = of_find_compatible_node(NULL, NULL, "xring,xrse");
	if (np && of_device_is_available(np))
		hw_present = true;
	of_node_put(np);

	if (hw_present) {
		g_xrse_status_reg = ioremap(XRSE_READY_STATUS_REG, XRSE_READY_STATUS_REG_SIZE);
		if (!g_xrse_status_reg) {
			pr_err("xrse status reg ioremap failed\n");
			return -ENOMEM;
		}
	}

	ret = xrse_register_sub_pdev(hw_present);
	if (ret) {
		if (g_xrse_status_reg) {
			iounmap(g_xrse_status_reg);
			g_xrse_status_reg = NULL;
		}
		return ret;
	}

	ret = xrse_basic_init();
	if (ret) {
		xrse_unregister_sub_pdev();
		if (g_xrse_status_reg) {
			iounmap(g_xrse_status_reg);
			g_xrse_status_reg = NULL;
		}
		return ret;
	}
	g_xrse_basic_registered = true;

	pr_info("xrse driver init--\n");

	return 0;
}

static void __exit xrse_exit(void)
{
	if (g_xrse_basic_registered) {
		xrse_basic_exit();
		g_xrse_basic_registered = false;
	}
	xrse_unregister_sub_pdev();

	if (g_xrse_status_reg != NULL) {
		iounmap(g_xrse_status_reg);
		g_xrse_status_reg = NULL;
	}
}

struct platform_device *xrse_get_device(void)
{
	return g_xrse_dev;
}

MODULE_DESCRIPTION("XRing xrse driver");
MODULE_LICENSE("GPL v2");
module_init(xrse_init);
module_exit(xrse_exit);
