// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only live exerciser for unmodified production xring_sys_pm.ko exports.
 *
 * Calls x_sys_pm_dfx_init() (registering /sys/kernel/debug/x_sys_pm/ files and
 * x_sys_pm_wksrc without performing any raw MMIO read/write on QEMU virt),
 * exercises is_system_in_suspend_resume() and idempotent double-init, and
 * tears down cleanly via x_sys_pm_dfx_deinit() on rmmod.
 *
 * NEVER installed on device; isolated strictly in qemu_test_kos/.
 */
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/types.h>

extern bool is_system_in_suspend_resume(void);
extern void sys_pm_wksrc_set(u64 val);
extern void x_sys_pm_dfx_init(void);
extern void x_sys_pm_dfx_deinit(void);

static int __init xring_k3_syspm_probe_init(void)
{
	if (is_system_in_suspend_resume())
		return -EBUSY;

	/* Verify idempotent double-init and invalid value rejection */
	x_sys_pm_dfx_init();
	x_sys_pm_dfx_init();
	sys_pm_wksrc_set(2ULL); /* must reject without oops */
	sys_pm_wksrc_set(1ULL);
	return 0;
}

static void __exit xring_k3_syspm_probe_exit(void)
{
	sys_pm_wksrc_set(0ULL);
	x_sys_pm_dfx_deinit();
	x_sys_pm_dfx_deinit(); /* idempotent double-deinit */
}

module_init(xring_k3_syspm_probe_init);
module_exit(xring_k3_syspm_probe_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only live debugfs/aws_show probe for xring_sys_pm.ko");
