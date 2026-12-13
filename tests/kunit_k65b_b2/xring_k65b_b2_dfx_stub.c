// SPDX-License-Identifier: GPL-2.0-only
/*
 * Isolated QEMU-only post-rollback stub for the 2 shub_dfx.ko symbols imported
 * by shub_boot.ko, loaded ONLY AFTER real shub_dfx.ko passes its x5 fail-closed
 * DT rollback check (exact analogue of Batch1 xring_k65b_b1_edr_stub.ko).
 *
 * NEVER shipped in production k65b_b2_kos/.
 */
#include <linux/module.h>

void sh_log_ddr_rd_ptr_init(void)
{
}
EXPORT_SYMBOL(sh_log_ddr_rd_ptr_init);

int recovery_msg_handler(unsigned long action)
{
	(void)action;
	return 0;
}
EXPORT_SYMBOL(recovery_msg_handler);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Isolated QEMU-only post-rollback shub_dfx stub for K-6.5b-Batch2");
