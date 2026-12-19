// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host real-source unit tests for xring-modules/drivers/ddr/ddr_info/ddr_info.c.
 * Compiled with normal and ASan+UBSan flags via -I<mock_linux_inc>.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#define PAGE_SIZE 4096U
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define __iomem
#define THIS_MODULE ((void *)0)
#define MODULE_DEVICE_TABLE(type, name)

typedef uint32_t u32;
typedef unsigned long phys_addr_t;

struct kobject { int dummy; };
struct device_node { int id; };
struct device {
	struct device_node *of_node;
	struct kobject kobj;
};
struct platform_device {
	struct device dev;
};
struct attribute {
	const char *name;
	unsigned int mode;
};
struct device_attribute {
	struct attribute attr;
	ssize_t (*show)(struct device *, struct device_attribute *, char *);
};
struct attribute_group {
	struct attribute **attrs;
};
struct of_device_id {
	const char *compatible;
};
struct device_driver {
	void *owner;
	const char *name;
	const struct of_device_id *of_match_table;
};
struct platform_driver {
	int (*probe)(struct platform_device *);
	void (*remove)(struct platform_device *);
	struct device_driver driver;
};

#define DEVICE_ATTR_RO(_name) \
	struct device_attribute dev_attr_##_name = { \
		.attr = { .name = #_name, .mode = 0444 }, \
		.show = _name##_show, \
	}

#define pr_fmt(fmt) fmt
#define pr_err(fmt, ...) do { (void)sizeof(fmt); } while (0)
#define pr_info(fmt, ...) do { (void)sizeof(fmt); } while (0)

/* Mock DT property table */
#define MAX_PROPS 32
#define MAX_VALS 8
struct mock_prop {
	const char *name;
	u32 vals[MAX_VALS];
	size_t count;
	bool present;
	bool null_val;
};

static struct mock_prop g_props[MAX_PROPS];
static size_t g_prop_cnt;

static void mock_props_reset(void)
{
	memset(g_props, 0, sizeof(g_props));
	g_prop_cnt = 0;
}

static void mock_prop_set(const char *name, const u32 *vals, size_t cnt)
{
	size_t i;

	for (i = 0; i < g_prop_cnt; i++) {
		if (strcmp(g_props[i].name, name) == 0)
			break;
	}
	if (i == g_prop_cnt) {
		if (g_prop_cnt >= MAX_PROPS)
			abort();
		g_prop_cnt++;
	}
	g_props[i].name = name;
	g_props[i].count = cnt;
	g_props[i].present = true;
	g_props[i].null_val = (vals == NULL);
	if (vals && cnt > 0) {
		if (cnt > MAX_VALS)
			abort();
		memcpy(g_props[i].vals, vals, cnt * sizeof(u32));
	}
}

static void mock_prop_del(const char *name)
{
	size_t i;

	for (i = 0; i < g_prop_cnt; i++) {
		if (g_props[i].present && strcmp(g_props[i].name, name) == 0)
			g_props[i].present = false;
	}
}

static int of_property_read_variable_u32_array(const struct device_node *np,
					       const char *propname,
					       u32 *out_values,
					       size_t sz_min, size_t sz_max)
{
	size_t i, copy_n;

	if (!np || !propname || !out_values)
		return -EINVAL;
	for (i = 0; i < g_prop_cnt; i++) {
		if (g_props[i].present && strcmp(g_props[i].name, propname) == 0) {
			if (g_props[i].null_val)
				return -ENODATA;
			if (g_props[i].count < sz_min)
				return -EOVERFLOW;
			if (sz_max && g_props[i].count > sz_max)
				return -EOVERFLOW;
			copy_n = sz_max ? g_props[i].count : sz_min;
			memcpy(out_values, g_props[i].vals, copy_n * sizeof(u32));
			return (int)copy_n;
		}
	}
	return -EINVAL;
}

/* Mock MMIO + ioremap/iounmap tracker */
#define MAX_REGS 8
struct mock_reg {
	u32 phys;
	u32 val;
	bool active;
};

static struct mock_reg g_regs[MAX_REGS];
static size_t g_reg_cnt;
static int g_ioremap_calls;
static int g_iounmap_calls;
static int g_ioremap_fail_on_call; /* 1-based; 0 = never fail */
static int g_live_maps;

static void mock_mmio_reset(void)
{
	memset(g_regs, 0, sizeof(g_regs));
	g_reg_cnt = 0;
	g_ioremap_calls = 0;
	g_iounmap_calls = 0;
	g_ioremap_fail_on_call = 0;
	g_live_maps = 0;
}

static void mock_reg_add(u32 phys, u32 val)
{
	if (g_reg_cnt >= MAX_REGS)
		abort();
	g_regs[g_reg_cnt].phys = phys;
	g_regs[g_reg_cnt].val = val;
	g_regs[g_reg_cnt].active = false;
	g_reg_cnt++;
}

static void __iomem *ioremap(phys_addr_t phys, size_t size)
{
	size_t i;

	g_ioremap_calls++;
	if (size != sizeof(u32))
		abort();
	if (g_ioremap_fail_on_call > 0 && g_ioremap_calls == g_ioremap_fail_on_call)
		return NULL;
	for (i = 0; i < g_reg_cnt; i++) {
		if (g_regs[i].phys == (u32)phys) {
			u32 *slot = malloc(sizeof(u32));
			if (!slot)
				abort();
			*slot = g_regs[i].val;
			g_live_maps++;
			return slot;
		}
	}
	return NULL;
}

static void iounmap(void __iomem *addr)
{
	if (!addr)
		abort();
	g_iounmap_calls++;
	g_live_maps--;
	free(addr);
}

static u32 readl(const volatile void __iomem *addr)
{
	return *(const volatile u32 *)addr;
}

/* Mock sysfs + platform driver */
static int g_sysfs_create_ret;
static int g_sysfs_created;
static int g_sysfs_removed;
static int g_drv_reg_calls;
static int g_drv_unreg_calls;
static int g_drv_reg_ret;

static int sysfs_create_group(struct kobject *kobj, const struct attribute_group *grp)
{
	(void)kobj;
	if (!grp || !grp->attrs || !grp->attrs[0])
		abort();
	g_sysfs_created++;
	return g_sysfs_create_ret;
}

static void sysfs_remove_group(struct kobject *kobj, const struct attribute_group *grp)
{
	(void)kobj;
	(void)grp;
	g_sysfs_removed++;
}

static int platform_driver_register(struct platform_driver *drv)
{
	(void)drv;
	g_drv_reg_calls++;
	return g_drv_reg_ret;
}

static void platform_driver_unregister(struct platform_driver *drv)
{
	(void)drv;
	g_drv_unreg_calls++;
}

#define MOCK_LINUX_HEADERS_DEFINED 1
#include "../../xring-modules/drivers/ddr/ddr_info/ddr_info.c"

static int g_pass;
static int g_fail;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __func__, __LINE__, msg); \
	} \
} while (0)

static void setup_os4_dtb(u32 r0, u32 r1, u32 r2)
{
	const u32 regs[3] = { 0xe1508788U, 0xe1508794U, 0xe1508798U };
	const u32 rank_num[3] = { 0U, 1U, 0x2U };
	const u32 dram_type[3] = { 1U, 15U, 0x8000U };
	const u32 vendor[3] = { 2U, 0U, 0xffU };
	const u32 capacity[3] = { 2U, 8U, 0x3f00U };
	const u32 width_type[3] = { 2U, 14U, 0xc000U };

	mock_props_reset();
	mock_mmio_reset();
	mock_prop_set("ddr_info_reg", regs, 3);
	mock_prop_set("rank_num", rank_num, 3);
	mock_prop_set("dram_type", dram_type, 3);
	mock_prop_set("vendor", vendor, 3);
	mock_prop_set("capacity", capacity, 3);
	mock_prop_set("width_type", width_type, 3);
	mock_reg_add(0xe1508788U, r0);
	mock_reg_add(0xe1508794U, r1);
	mock_reg_add(0xe1508798U, r2);
}

static void setup_os3_dtb(u32 info_val, u32 rank_val)
{
	const u32 info_reg[1] = { 0xe1508798U };
	const u32 rank_reg[1] = { 0xe1508788U };
	const u32 v_sh[1] = { 0U }, v_mk[1] = { 0xffU };
	const u32 c_sh[1] = { 8U }, c_mk[1] = { 0x3f00U };
	const u32 t_sh[1] = { 14U }, t_mk[1] = { 0xc000U };
	const u32 r_sh[1] = { 1U }, r_mk[1] = { 0x2U };

	mock_props_reset();
	mock_mmio_reset();
	mock_prop_set("ddr_info_reg", info_reg, 1);
	mock_prop_set("ddr_rank_num_reg", rank_reg, 1);
	mock_prop_set("vendor_shift", v_sh, 1);
	mock_prop_set("vendor_mask", v_mk, 1);
	mock_prop_set("capacity_shift", c_sh, 1);
	mock_prop_set("capacity_mask", c_mk, 1);
	mock_prop_set("type_shift", t_sh, 1);
	mock_prop_set("type_mask", t_mk, 1);
	mock_prop_set("rank_num_shift", r_sh, 1);
	mock_prop_set("rank_num_mask", r_mk, 1);
	mock_reg_add(0xe1508798U, info_val);
	mock_reg_add(0xe1508788U, rank_val);
}

static void test_os4_lpddr5x_2rank(void)
{
	struct device_node np = { 1 };
	char buf[PAGE_SIZE];
	/* rank bit1=1 -> 2, dram_type bit15=1 -> LPDDR5X, vendor=0x01, cap=16 (0x10), width=0b10 (rank0=x16, rank1=x8) */
	u32 r2 = 0x01U | (16U << 8) | (0x2U << 14);
	ssize_t n;
	int ret;

	setup_os4_dtb(0x00000002U, 0x00008000U, r2);
	ret = ddr_info_proccess(&np);
	CHECK(ret == 0, "os4 lpddr5x proccess rc==0");
	CHECK(g_ioremap_calls == 3 && g_iounmap_calls == 3 && g_live_maps == 0, "os4 3 maps unmapped");
	CHECK(g_ddr_info.rank_num == 2, "os4 rank_num==2");
	CHECK(g_ddr_info.dram_type == 1, "os4 dram_type==1");
	CHECK(g_ddr_info.vendor == 0x01, "os4 vendor==0x01");
	CHECK(g_ddr_info.capacity == 16, "os4 capacity==16");
	CHECK(g_ddr_info.type == 0x02, "os4 width_type==2");
	CHECK(g_ddr_info_v2_fmt == true, "os4 v2_fmt==true");

	memset(buf, 0, sizeof(buf));
	n = ddr_info_show(NULL, NULL, buf);
	const char *exp =
		"Dram type: LPDDR5X\n"
		"Rank Num: 2\n"
		"Manufacturer ID: 0x1\n"
		"Capacity: 16GB\n"
		"Rank0: x16\n"
		"Rank1: x8\n";
	CHECK(n == (ssize_t)strlen(exp) && strcmp(buf, exp) == 0, "os4 lpddr5x show exact match");
}

static void test_os4_lpddr5_1rank(void)
{
	struct device_node np = { 1 };
	char buf[PAGE_SIZE];
	u32 r2 = 0x06U | (12U << 8) | (0x1U << 14);
	int ret;

	setup_os4_dtb(0x0U, 0x0U, r2);
	ret = ddr_info_proccess(&np);
	CHECK(ret == 0, "os4 lpddr5 rc==0");
	CHECK(g_live_maps == 0, "os4 lpddr5 zero live maps");
	CHECK(g_ddr_info.rank_num == 1 && g_ddr_info.dram_type == 0, "os4 lpddr5 rank=1 dram=0");
	memset(buf, 0, sizeof(buf));
	ddr_info_show(NULL, NULL, buf);
	const char *exp =
		"Dram type: LPDDR5\n"
		"Rank Num: 1\n"
		"Manufacturer ID: 0x6\n"
		"Capacity: 12GB\n"
		"Rank0: x8\n";
	CHECK(strcmp(buf, exp) == 0, "os4 lpddr5 show exact match");
}

static void test_os4_ioremap_failures_no_leak(void)
{
	struct device_node np = { 1 };
	struct ddr_info saved;
	int fail_idx;

	setup_os4_dtb(0x2U, 0x8000U, 0x01U | (16U << 8));
	CHECK(ddr_info_proccess(&np) == 0, "seed valid state");
	saved = g_ddr_info;

	for (fail_idx = 1; fail_idx <= 3; fail_idx++) {
		int ret;
		setup_os4_dtb(0x0U, 0x0U, 0x0U);
		g_ioremap_fail_on_call = fail_idx;
		ret = ddr_info_proccess(&np);
		CHECK(ret == -ENOMEM, "ioremap fail returns -ENOMEM");
		CHECK(g_ioremap_calls == fail_idx, "ioremap stops at failed call");
		CHECK(g_iounmap_calls == fail_idx - 1 && g_live_maps == 0, "all prior maps unmapped");
		CHECK(memcmp(&g_ddr_info, &saved, sizeof(saved)) == 0, "g_ddr_info untouched on error");
	}
}

static void test_os4_invalid_tuples_and_bounds(void)
{
	struct device_node np = { 1 };
	struct ddr_info saved;
	const char *fields[5] = { "rank_num", "dram_type", "vendor", "capacity", "width_type" };
	size_t i;

	setup_os4_dtb(0x2U, 0x8000U, 0x01U | (16U << 8));
	CHECK(ddr_info_proccess(&np) == 0, "seed valid state");
	saved = g_ddr_info;

	/* reg_idx >= 3 */
	{
		const u32 bad1[3] = { 3U, 0U, 0xffU };
		const u32 bad2[3] = { 0xffffffffU, 0U, 0xffU };
		setup_os4_dtb(0x0U, 0x0U, 0x0U);
		mock_prop_set("vendor", bad1, 3);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_live_maps == 0, "reg_idx==3 rejected + unmapped");

		setup_os4_dtb(0x0U, 0x0U, 0x0U);
		mock_prop_set("width_type", bad2, 3);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_live_maps == 0, "reg_idx==UINT_MAX rejected + unmapped");
	}

	/* shift >= 32 */
	{
		const u32 sh32[3] = { 2U, 32U, 0xffU };
		const u32 shmax[3] = { 1U, 0xffffffffU, 0x1U };
		setup_os4_dtb(0x0U, 0x0U, 0x0U);
		mock_prop_set("capacity", sh32, 3);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_live_maps == 0, "shift==32 rejected + unmapped");

		setup_os4_dtb(0x0U, 0x0U, 0x0U);
		mock_prop_set("dram_type", shmax, 3);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_live_maps == 0, "shift==UINT_MAX rejected + unmapped");
	}

	/* raw_rank == 255 wraparound guard */
	{
		const u32 rk_wrap[3] = { 0U, 0U, 0xffU };
		setup_os4_dtb(0xffU, 0x0U, 0x0U);
		mock_prop_set("rank_num", rk_wrap, 3);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_live_maps == 0, "raw_rank==255 rejected");
	}

	/* Missing / short / overlong tuple for each of the 5 fields */
	for (i = 0; i < 5; i++) {
		const u32 short2[2] = { 0U, 0U };
		const u32 long4[4] = { 0U, 0U, 1U, 2U };
		setup_os4_dtb(0U, 0U, 0U);
		mock_prop_del(fields[i]);
		CHECK(ddr_info_proccess(&np) < 0 && g_live_maps == 0, "missing os4 field rejected + unmapped");

		setup_os4_dtb(0U, 0U, 0U);
		mock_prop_set(fields[i], short2, 2);
		CHECK(ddr_info_proccess(&np) == -EOVERFLOW && g_live_maps == 0, "len==2 tuple rejected + unmapped");

		setup_os4_dtb(0U, 0U, 0U);
		mock_prop_set(fields[i], long4, 4);
		CHECK(ddr_info_proccess(&np) == -EOVERFLOW && g_live_maps == 0, "len==4 tuple rejected + unmapped");
	}

	CHECK(memcmp(&g_ddr_info, &saved, sizeof(saved)) == 0, "g_ddr_info preserved after all os4 errors");

	/* Invalid ddr_info_reg counts, NULL node, conflicting legacy property */
	{
		const u32 r2[2] = { 0xe1508788U, 0xe1508794U };
		const u32 r4[4] = { 0xe1508788U, 0xe1508794U, 0xe1508798U, 0xe150879cU };
		const u32 leg[1] = { 0xe1508788U };
		CHECK(ddr_info_proccess(NULL) == -EINVAL, "NULL node rejected");

		setup_os4_dtb(0U, 0U, 0U);
		mock_prop_del("ddr_info_reg");
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_ioremap_calls == 0, "missing ddr_info_reg rejected");

		setup_os4_dtb(0U, 0U, 0U);
		mock_prop_set("ddr_info_reg", r2, 2);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_ioremap_calls == 0, "2-reg ddr_info_reg rejected");

		setup_os4_dtb(0U, 0U, 0U);
		mock_prop_set("ddr_info_reg", r4, 4);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_ioremap_calls == 0, "4-reg ddr_info_reg rejected");

		setup_os4_dtb(0U, 0U, 0U);
		mock_prop_set("ddr_rank_num_reg", leg, 1);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_ioremap_calls == 0, "conflicting 3-reg + ddr_rank_num_reg rejected");
	}
}

static void test_os3_legacy_fallback_and_errors(void)
{
	struct device_node np = { 1 };
	char buf[PAGE_SIZE];
	u32 info_val = 0xffU | (24U << 8) | (0x1U << 14);
	int ret;

	setup_os3_dtb(info_val, 0x2U);
	ret = ddr_info_proccess(&np);
	CHECK(ret == 0, "os3 2-rank rc==0");
	CHECK(g_ioremap_calls == 2 && g_iounmap_calls == 2 && g_live_maps == 0, "os3 2 maps unmapped");
	CHECK(g_ddr_info_v2_fmt == false, "os3 v2_fmt==false");
	CHECK(g_ddr_info.rank_num == 2 && g_ddr_info.vendor == 0xff && g_ddr_info.capacity == 24 && g_ddr_info.type == 1, "os3 fields");

	memset(buf, 0, sizeof(buf));
	ddr_info_show(NULL, NULL, buf);
	const char *exp =
		"Rank Num: 2\n"
		"Rank0: x8\n"
		"Rank1: x16\n"
		"Manufacturer ID: 0xff\n"
		"Capacity: 24GB\n";
	CHECK(strcmp(buf, exp) == 0, "os3 show exact match");

	/* OS3 1-rank */
	setup_os3_dtb(0x01U | (8U << 8), 0x0U);
	CHECK(ddr_info_proccess(&np) == 0 && g_ddr_info.rank_num == 1, "os3 1-rank");

	/* OS3 second ioremap fails -> first unmapped (fixes legacy leak) */
	setup_os3_dtb(info_val, 0x2U);
	g_ioremap_fail_on_call = 2;
	CHECK(ddr_info_proccess(&np) == -ENOMEM && g_iounmap_calls == 1 && g_live_maps == 0, "os3 2nd ioremap fail no leak");

	/* OS3 shift >= 32 rejected */
	{
		const u32 bad_sh[1] = { 32U };
		setup_os3_dtb(info_val, 0x2U);
		mock_prop_set("vendor_shift", bad_sh, 1);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_ioremap_calls == 0, "os3 vendor_shift==32 rejected");

		setup_os3_dtb(info_val, 0x2U);
		mock_prop_set("rank_num_shift", bad_sh, 1);
		CHECK(ddr_info_proccess(&np) == -EINVAL && g_ioremap_calls == 0, "os3 rank_num_shift==32 rejected");
	}

	/* OS3 missing ddr_rank_num_reg rejected */
	setup_os3_dtb(info_val, 0x2U);
	mock_prop_del("ddr_rank_num_reg");
	CHECK(ddr_info_proccess(&np) == -EINVAL && g_ioremap_calls == 0, "os3 missing ddr_rank_num_reg rejected");
}

static void test_show_large_rank_and_probe_lifecycle(void)
{
	struct platform_device pdev;
	struct device_node np = { 1 };
	char buf[PAGE_SIZE];
	ssize_t n;

	/* Large rank_num clamped to 8 width bits (no shift UB) */
	g_ddr_info.rank_num = 16;
	g_ddr_info.vendor = 1;
	g_ddr_info.capacity = 32;
	g_ddr_info.type = 0x55;
	g_ddr_info.dram_type = 1;
	g_ddr_info_v2_fmt = true;
	memset(buf, 0, sizeof(buf));
	n = ddr_info_show(NULL, NULL, buf);
	CHECK(n > 0 && (size_t)n < PAGE_SIZE, "show large rank fits PAGE_SIZE");
	CHECK(strstr(buf, "Rank7: x16\n") != NULL && strstr(buf, "Rank8:") == NULL, "show capped at 8 width bits");

	/* probe / remove / init / exit */
	memset(&pdev, 0, sizeof(pdev));
	pdev.dev.of_node = &np;
	g_sysfs_create_ret = 0;
	g_sysfs_created = 0;
	g_sysfs_removed = 0;
	setup_os4_dtb(0x2U, 0x8000U, 0x06U | (16U << 8));
	CHECK(ddr_info_probe(&pdev) == 0 && g_sysfs_created == 1, "probe success");
	ddr_info_remove(&pdev);
	CHECK(g_sysfs_removed == 1, "remove called sysfs_remove_group");

	g_sysfs_create_ret = -EEXIST;
	setup_os4_dtb(0x2U, 0x8000U, 0x06U | (16U << 8));
	CHECK(ddr_info_probe(&pdev) == -EEXIST && g_live_maps == 0, "probe propagates sysfs error");

	g_drv_reg_ret = 0;
	CHECK(ddr_info_init() == 0 && g_drv_reg_calls == 1, "ddr_info_init");
	ddr_info_exit();
	CHECK(g_drv_unreg_calls == 1, "ddr_info_exit");
}

int main(void)
{
	test_os4_lpddr5x_2rank();
	test_os4_lpddr5_1rank();
	test_os4_ioremap_failures_no_leak();
	test_os4_invalid_tuples_and_bounds();
	test_os3_legacy_fallback_and_errors();
	test_show_large_rank_and_probe_lifecycle();
	printf("DDR_INFO_HOST_TEST pass=%d fail=%d\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}
