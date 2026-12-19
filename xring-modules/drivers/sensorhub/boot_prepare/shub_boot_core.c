// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2022-2025, X-Ring technologies Inc., All rights reserved.
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/debugfs.h>
#include <linux/io.h>
#include <soc/xring/sensorhub/shub_boot_prepare.h>
#include <soc/xring/sensorhub/shub_notifier.h>
#include <soc/xring/securelib/securec.h>
#include <dt-bindings/xring/platform-specific/sensorhub_ddr_layout.h>
#include <dt-bindings/xring/platform-specific/fcm_acpu_address_map.h>
#include <dt-bindings/xring/platform-specific/lpis_actrl.h>
#include "shub_private_dts.h"
#include "soc/xring/sensorhub/sensor_power/shub_sensor_power.h"
#include <linux/delay.h>
#include <xring_k6_logic.h>

#define SH_SHM_PRINTF_NUM       0x36
#define SH_SWITCH_ON            0xAB34
#define SH_BOOT_DONE_STATE      1
#define BOARD_APP_INIT_END      0xCB12
#define SH_SYS_STATUS_BIT       29

enum {
	GET_BSP_DTS_ADDR = 1,
	GET_APP_DTS_ADDR,
	GET_DTS_INFO,
	GET_SHUB_BOOT_STATE,
	GET_SHUB_SWITCH_STATE
};

static atomic_t g_shub_boot_state = ATOMIC_INIT(0);
static atomic_t g_shub_dts_bringup_state = ATOMIC_INIT(0);
static struct device_node *g_shub_used_regs_np;
static int g_shub_chip_index;

u32 get_shub_regs_addr(const char *reg_name)
{
	struct device_node *np = READ_ONCE(g_shub_used_regs_np);
	u32 val = 0;
	int ret;

	if (!reg_name || !np)
		return 0;

	ret = of_property_read_u32(np, reg_name, &val);
	if (ret < 0) {
		pr_err("shub: failed to read used_reg %s ret=%d\n", reg_name, ret);
		return 0;
	}
	return val;
}
EXPORT_SYMBOL(get_shub_regs_addr);

int shub_get_chip_index(void)
{
	return READ_ONCE(g_shub_chip_index);
}
EXPORT_SYMBOL(shub_get_chip_index);

int sh_boot_core_set(void *data, u64 val)
{
	struct sh_bsp_dts *bsp = shub_get_bsp_dts();
	struct sh_app_dts *app = shub_get_app_dts();

	(void)data;
	switch (val) {
	case GET_BSP_DTS_ADDR:
		pr_info("shub bsp_dts=%pK\n", bsp);
		break;
	case GET_APP_DTS_ADDR:
		pr_info("shub app_dts=%pK\n", app);
		break;
	case GET_DTS_INFO:
		pr_info("shub chip_index=%d\n", shub_get_chip_index());
		break;
	case GET_SHUB_BOOT_STATE:
		pr_info("shub boot_state=0x%x\n", atomic_read(&g_shub_boot_state));
		break;
	case GET_SHUB_SWITCH_STATE:
		pr_info("shub switch_state=0x%x\n", atomic_read(&g_shub_dts_bringup_state));
		break;
	default:
		break;
	}
	return 0;
}
EXPORT_SYMBOL(sh_boot_core_set);

bool is_shub_boot_done(void)
{
	uint32_t sh_sys_status_val1;
	uint32_t sh_sys_status_val2;
	bool sh_sys_status;
	int boot_state;
	uint32_t *shmem_sh_sys_status_addr = NULL;

	if (!is_shub_dts_enable())
		return false;

	shmem_sh_sys_status_addr = (uint32_t *)ioremap(ACPU_LPIS_ACTRL + LPIS_ACTRL_SH_DFX_SYS_STATUS, 4);
	if (shmem_sh_sys_status_addr == NULL) {
		pr_err("ioremap shub mem failed\n");
		return false;
	}

	sh_sys_status_val1 = readl(shmem_sh_sys_status_addr) & (1 << SH_SYS_STATUS_BIT);
	udelay(3);
	sh_sys_status_val2 = readl(shmem_sh_sys_status_addr) & (1 << SH_SYS_STATUS_BIT);
	sh_sys_status = sh_sys_status_val1 & sh_sys_status_val2 ? true : false;

	iounmap(shmem_sh_sys_status_addr);

	boot_state = atomic_read(&g_shub_boot_state);

	return ((boot_state == SH_BOOT_DONE_STATE ||
		 boot_state == BOARD_APP_INIT_END) && sh_sys_status);
}
EXPORT_SYMBOL(is_shub_boot_done);

bool is_shub_dts_enable(void)
{
	return (atomic_read(&g_shub_dts_bringup_state) == SH_SWITCH_ON);
}
EXPORT_SYMBOL(is_shub_dts_enable);

static int shub_boot_atomic_cb(struct notifier_block *nb, unsigned long action, void *data)
{
	pr_warn("boot_state_cb action = 0x%lx\n", action);
	atomic_set(&g_shub_boot_state, (int)action);
	return 0;
}

static struct notifier_block g_boot_state_notifier = {
	.notifier_call = shub_boot_atomic_cb,
	.priority = 1,
};

static int shub_boot_prepare_drv_init(void)
{
	int ret = 0;
	struct device_node *shub_node = NULL;
	const char *chip_name = NULL;
	int chip_idx;

	shub_node = of_find_compatible_node(NULL, NULL, "xring,sensorhub");
	if (!shub_node) {
		pr_info("sensorhub node not present; standby disabled mode\n");
		return 0;
	}

	if (!of_device_is_available(shub_node)) {
		pr_info("%s: status property is not okay; standby disabled mode\n", __func__);
		of_node_put(shub_node);
		return 0;
	}

	if (of_property_read_string(shub_node, "chip_name", &chip_name) == 0 && chip_name) {
		chip_idx = xring_k6_shub_parse_chip_name(chip_name);
		if (chip_idx >= 0)
			WRITE_ONCE(g_shub_chip_index, chip_idx);
	}
	WRITE_ONCE(g_shub_used_regs_np,
		   of_get_compatible_child(shub_node, "xring,sh_used_regs"));
	of_node_put(shub_node);

	atomic_set(&g_shub_dts_bringup_state, SH_SWITCH_ON);
	shub_shm_addr_map();
	shub_run_bsp_dts_cb();
	sensor_power_init();
	sensor_power_on_all();
	ret = shub_boot_atomic_notifier_register(&g_boot_state_notifier);
	if (ret < 0)
		pr_err("notifier register failed,ret=0x%x!\n", ret);

	pr_info("%s end\n", __func__);
	return 0;
}

static void shub_boot_prepare_drv_exit(void)
{
	struct device_node *used_np;
	int ret = 0;

	if (is_shub_dts_enable()) {
		ret = shub_boot_atomic_notifier_unregister(&g_boot_state_notifier);
		if (ret < 0)
			pr_err("notifier unregister failed!,ret=0x%x\n", ret);
		sensor_power_off_all();
		sensor_power_deinit();
		shub_shm_addr_unmap();
		atomic_set(&g_shub_dts_bringup_state, 0);
	}
	used_np = xchg(&g_shub_used_regs_np, NULL);
	if (used_np)
		of_node_put(used_np);

	pr_info("%s exit\n", __func__);
}

module_init(shub_boot_prepare_drv_init);
module_exit(shub_boot_prepare_drv_exit);
MODULE_DESCRIPTION("XRing SensorHub Boot Prepare Driver");
MODULE_LICENSE("Dual BSD/GPL");
