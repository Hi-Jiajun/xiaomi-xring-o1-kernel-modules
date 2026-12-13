// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only isolated stubs for DT/SMCCC fail-closed provider modules
 * (xr_ffa-module.ko and xr_bootup_stage1.ko), loaded AFTER both real modules
 * complete their x5 fail-closed rollback checks so downstream real modules
 * (xrsp_driver.ko, xr_bootup_stage2.ko, dw_wdt.ko) execute full live tests.
 *
 * NEVER shipped in production k65b_b3a_kos/.
 */
#include <linux/module.h>
#include <soc/xring/dfx_bootup.h>
#include "arm_ffa.h"

int ffa_driver_register(struct ffa_driver *driver, struct module *owner,
			const char *mod_name)
{
	(void)driver;
	(void)owner;
	(void)mod_name;
	return 0;
}
EXPORT_SYMBOL_GPL(ffa_driver_register);

void ffa_driver_unregister(struct ffa_driver *driver)
{
	(void)driver;
}
EXPORT_SYMBOL_GPL(ffa_driver_unregister);

static u32 g_mock_bootup_status;

int bootup_keypoint_addr_init(void)
{
	return 0;
}
EXPORT_SYMBOL(bootup_keypoint_addr_init);

int set_bootup_status(u32 value)
{
	g_mock_bootup_status = value;
	return 0;
}
EXPORT_SYMBOL(set_bootup_status);

u32 get_bootup_status(void)
{
	return g_mock_bootup_status;
}
EXPORT_SYMBOL(get_bootup_status);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Isolated QEMU-only FF-A and bootup_stage1 stubs for K-6.5b-Batch3A");
