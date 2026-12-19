// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (c) 2023-2023 XRing Technologies Co., Ltd.
 */
#include <linux/module.h>
#include <linux/init.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/kobject.h>
#include <linux/slab.h>
#include <linux/units.h>
#include <linux/sysfs.h>
#include "ddr_info_internal.h"

#define DDR_INFO_REG_NUM	3
#define DDR_INFO_TUPLE_LEN	3
#define DDR_INFO_MAX_WIDTH_BITS	8
#define DDR_INFO_MAX_SHIFT	31U
#define DDR_INFO_MAX_RAW_RANK	254U
#undef pr_fmt
#define pr_fmt(fmt)		"ddr_info: " fmt

struct ddr_info {
	unsigned char rank_num;
	unsigned char vendor;
	unsigned char capacity;
	unsigned char type;
	unsigned char dram_type;
};

struct ddr_info_field {
	const char *name;
	unsigned char *dst;
	bool is_rank_num;
};

static struct ddr_info g_ddr_info;
static bool g_ddr_info_v2_fmt;

static int ddr_info_read_u32_exact(struct device_node *np, const char *prop,
				   unsigned int *out, size_t count)
{
	int ret;

	ret = of_property_read_variable_u32_array(np, prop, out, count, count);
	if (ret < 0)
		return ret;
	if ((size_t)ret != count)
		return -EOVERFLOW;
	return 0;
}

static size_t ddr_info_clamp_append(size_t cnt, int written)
{
	if (written <= 0 || cnt >= PAGE_SIZE)
		return cnt;
	if ((size_t)written >= PAGE_SIZE - cnt)
		return PAGE_SIZE - 1;
	return cnt + (size_t)written;
}

static ssize_t ddr_info_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	unsigned int i;
	size_t cnt = 0;

	if (g_ddr_info_v2_fmt) {
		cnt = ddr_info_clamp_append(cnt,
			snprintf(buf, PAGE_SIZE,
				"Dram type: %s\nRank Num: %d\nManufacturer ID: 0x%x\nCapacity: %dGB\n",
				g_ddr_info.dram_type ? "LPDDR5X" : "LPDDR5",
				g_ddr_info.rank_num, g_ddr_info.vendor,
				g_ddr_info.capacity));
		for (i = 0; i < g_ddr_info.rank_num && i < DDR_INFO_MAX_WIDTH_BITS; i++) {
			cnt = ddr_info_clamp_append(cnt,
				snprintf(buf + cnt, PAGE_SIZE - cnt, "Rank%u: %s\n",
					i, (g_ddr_info.type & (1U << i)) != 0 ? "x8" : "x16"));
		}
		return (ssize_t)cnt;
	}

	cnt = ddr_info_clamp_append(cnt,
		snprintf(buf + cnt, PAGE_SIZE - cnt, "Rank Num: %d\n", g_ddr_info.rank_num));
	for (i = 0; i < g_ddr_info.rank_num && i < DDR_INFO_MAX_WIDTH_BITS; i++) {
		cnt = ddr_info_clamp_append(cnt,
			snprintf(buf + cnt, PAGE_SIZE - cnt, "Rank%u: %s\n",
				i, (g_ddr_info.type & (1U << i)) != 0 ? "x8" : "x16"));
	}

	cnt = ddr_info_clamp_append(cnt,
		snprintf(buf + cnt, PAGE_SIZE - cnt, "Manufacturer ID: 0x%x\n", g_ddr_info.vendor));
	cnt = ddr_info_clamp_append(cnt,
		snprintf(buf + cnt, PAGE_SIZE - cnt, "Capacity: %dGB\n", g_ddr_info.capacity));

	return (ssize_t)cnt;
}

static DEVICE_ATTR_RO(ddr_info);

static struct attribute *g_ddr_info_attrs[] = {
	&dev_attr_ddr_info.attr,
	NULL,
};

static struct attribute_group g_ddr_info_attr_group = {
	.attrs = g_ddr_info_attrs,
};

static int ddr_info_proccess_v2(struct device_node *ddr_info_node,
				const unsigned int regs[DDR_INFO_REG_NUM])
{
	void __iomem *addrs[DDR_INFO_REG_NUM] = { NULL, NULL, NULL };
	struct ddr_info parsed = { 0 };
	const struct ddr_info_field fields[] = {
		{ "rank_num", &parsed.rank_num, true },
		{ "dram_type", &parsed.dram_type, false },
		{ "vendor", &parsed.vendor, false },
		{ "capacity", &parsed.capacity, false },
		{ "width_type", &parsed.type, false },
	};
	unsigned int tuple[DDR_INFO_TUPLE_LEN];
	unsigned int val, raw;
	size_t i;
	int ret = 0;

	for (i = 0; i < DDR_INFO_REG_NUM; i++) {
		addrs[i] = ioremap(regs[i], sizeof(unsigned int));
		if (!addrs[i]) {
			pr_err("Failed to ioremap reg 0x%x\n", regs[i]);
			ret = -ENOMEM;
			goto out_unmap;
		}
	}

	for (i = 0; i < ARRAY_SIZE(fields); i++) {
		ret = ddr_info_read_u32_exact(ddr_info_node, fields[i].name,
					      tuple, DDR_INFO_TUPLE_LEN);
		if (ret) {
			pr_err("Failed to get %s: %d\n", fields[i].name, ret);
			goto out_unmap;
		}
		if (tuple[0] >= DDR_INFO_REG_NUM) {
			pr_err("Invalid reg index for %s: %u\n",
			       fields[i].name, tuple[0]);
			ret = -EINVAL;
			goto out_unmap;
		}
		if (tuple[1] > DDR_INFO_MAX_SHIFT) {
			pr_err("Invalid shift for %s: %u\n",
			       fields[i].name, tuple[1]);
			ret = -EINVAL;
			goto out_unmap;
		}
		val = readl(addrs[tuple[0]]);
		raw = (val & tuple[2]) >> tuple[1];
		if (fields[i].is_rank_num) {
			if (raw > DDR_INFO_MAX_RAW_RANK) {
				pr_err("Invalid rank_num value: %u\n", raw);
				ret = -EINVAL;
				goto out_unmap;
			}
			*fields[i].dst = (unsigned char)(raw + 1U);
		} else {
			*fields[i].dst = (unsigned char)raw;
		}
	}

	g_ddr_info = parsed;
	g_ddr_info_v2_fmt = true;

out_unmap:
	for (i = 0; i < DDR_INFO_REG_NUM; i++) {
		if (addrs[i])
			iounmap(addrs[i]);
	}
	return ret;
}

static int ddr_info_proccess_legacy(struct device_node *ddr_info_node,
				    unsigned int ddr_info_reg)
{
	int ret;
	void __iomem *ddr_info_addr = NULL;
	void __iomem *ddr_rank_num_addr = NULL;
	struct ddr_info parsed = { 0 };
	unsigned int ddr_rank_num_reg;
	unsigned int ddr_info, ddr_rank_num;
	unsigned int vendor_shift, vendor_mask;
	unsigned int capacity_shift, capacity_mask;
	unsigned int type_shift, type_mask;
	unsigned int rank_num_shift, rank_num_mask;

	ret = ddr_info_read_u32_exact(ddr_info_node, "ddr_rank_num_reg", &ddr_rank_num_reg, 1);
	if (ret) {
		pr_err("Failed to get ddr_rank_num_reg!\n");
		return -EINVAL;
	}

	ret = ddr_info_read_u32_exact(ddr_info_node, "vendor_shift", &vendor_shift, 1);
	if (ret || vendor_shift > DDR_INFO_MAX_SHIFT) {
		pr_err("Failed to get vendor_shift!\n");
		return -EINVAL;
	}

	ret = ddr_info_read_u32_exact(ddr_info_node, "vendor_mask", &vendor_mask, 1);
	if (ret) {
		pr_err("Failed to get vendor_mask!\n");
		return -EINVAL;
	}

	ret = ddr_info_read_u32_exact(ddr_info_node, "capacity_shift", &capacity_shift, 1);
	if (ret || capacity_shift > DDR_INFO_MAX_SHIFT) {
		pr_err("Failed to get capacity_shift!\n");
		return -EINVAL;
	}

	ret = ddr_info_read_u32_exact(ddr_info_node, "capacity_mask", &capacity_mask, 1);
	if (ret) {
		pr_err("Failed to get capacity_mask!\n");
		return -EINVAL;
	}

	ret = ddr_info_read_u32_exact(ddr_info_node, "type_shift", &type_shift, 1);
	if (ret || type_shift > DDR_INFO_MAX_SHIFT) {
		pr_err("Failed to get type_shift!\n");
		return -EINVAL;
	}

	ret = ddr_info_read_u32_exact(ddr_info_node, "type_mask", &type_mask, 1);
	if (ret) {
		pr_err("Failed to get type_mask!\n");
		return -EINVAL;
	}

	ret = ddr_info_read_u32_exact(ddr_info_node, "rank_num_shift", &rank_num_shift, 1);
	if (ret || rank_num_shift > DDR_INFO_MAX_SHIFT) {
		pr_err("Failed to get rank_num_shift!\n");
		return -EINVAL;
	}

	ret = ddr_info_read_u32_exact(ddr_info_node, "rank_num_mask", &rank_num_mask, 1);
	if (ret) {
		pr_err("Failed to get rank_num_mask!\n");
		return -EINVAL;
	}

	ddr_info_addr = ioremap(ddr_info_reg, sizeof(unsigned int));
	if (!ddr_info_addr) {
		pr_err("Failed to ioremap ddr_info_addr!\n");
		return -ENOMEM;
	}

	ddr_rank_num_addr = ioremap(ddr_rank_num_reg, sizeof(unsigned int));
	if (!ddr_rank_num_addr) {
		iounmap(ddr_info_addr);
		pr_err("Failed to ioremap ddr_rank_num_addr!\n");
		return -ENOMEM;
	}

	ddr_info = readl(ddr_info_addr);
	iounmap(ddr_info_addr);
	pr_info("ddr_info = 0x%x\n", ddr_info);

	ddr_rank_num = readl(ddr_rank_num_addr);
	iounmap(ddr_rank_num_addr);

	/* vendor: bit[0:7], capacity: bit[8:13], type: bit[14:15] */
	parsed.vendor = (unsigned char)((ddr_info & vendor_mask) >> vendor_shift);
	parsed.capacity = (unsigned char)((ddr_info & capacity_mask) >> capacity_shift);
	parsed.type = (unsigned char)((ddr_info & type_mask) >> type_shift);
	parsed.rank_num = ((ddr_rank_num & rank_num_mask) >> rank_num_shift) ? 2 : 1;

	g_ddr_info = parsed;
	g_ddr_info_v2_fmt = false;

	return 0;
}

static int ddr_info_proccess(struct device_node *ddr_info_node)
{
	unsigned int regs[DDR_INFO_REG_NUM] = { 0 };
	unsigned int legacy_rank_reg = 0;
	int reg_cnt;

	if (!ddr_info_node)
		return -EINVAL;

	reg_cnt = of_property_read_variable_u32_array(ddr_info_node, "ddr_info_reg",
						      regs, 1, DDR_INFO_REG_NUM);
	if (reg_cnt < 0) {
		pr_err("Failed to get ddr_info_reg: %d\n", reg_cnt);
		return -EINVAL;
	}

	if (reg_cnt == DDR_INFO_REG_NUM) {
		if (ddr_info_read_u32_exact(ddr_info_node, "ddr_rank_num_reg",
					    &legacy_rank_reg, 1) == 0) {
			pr_err("Conflicting OS4 ddr_info_reg and legacy ddr_rank_num_reg!\n");
			return -EINVAL;
		}
		return ddr_info_proccess_v2(ddr_info_node, regs);
	}

	if (reg_cnt == 1)
		return ddr_info_proccess_legacy(ddr_info_node, regs[0]);

	pr_err("Unsupported ddr_info_reg count: %d\n", reg_cnt);
	return -EINVAL;
}

static int ddr_info_probe(struct platform_device *pdev)
{
	int ret;
	struct device *dev = &pdev->dev;

	ret = ddr_info_proccess(dev->of_node);
	if (ret) {
		pr_err("Failed to parse ddr info\n");
		return ret;
	}

	ret = sysfs_create_group(&dev->kobj, &g_ddr_info_attr_group);
	if (ret) {
		pr_err("Failed to create sysfs group\n");
		return ret;
	}

	pr_info("ddr info probe success!\n");
	return 0;
}

static void ddr_info_remove(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;

	sysfs_remove_group(&dev->kobj, &g_ddr_info_attr_group);
	pr_info("ddr info remove success!\n");
}

static const struct of_device_id g_ddr_info_table[] = {
	{.compatible = "xring,ddr_info"},
	{},
};

MODULE_DEVICE_TABLE(of, g_ddr_info_table);

static struct platform_driver g_ddr_info_driver = {
	.probe = ddr_info_probe,
	.remove = ddr_info_remove,
	.driver = {
		.owner = THIS_MODULE,
		.name = "ddr_info",
		.of_match_table = g_ddr_info_table,
	},
};

int ddr_info_init(void)
{
	return platform_driver_register(&g_ddr_info_driver);
}

void ddr_info_exit(void)
{
	platform_driver_unregister(&g_ddr_info_driver);
}
