// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only live symbol probe exercising exported runtime entrypoints across
 * the real loaded production K-4 modules (mitee.ko, xr_mem_s1.ko,
 * mitee_dynamic_secmem.ko, xr_ufs.ko) under 4-core SMP + MTE KASAN + KCFI.
 */
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/types.h>

#include <soc/xring/xr_dmabuf_helper.h>
#include "tee_drv.h"
#include "ufs-xring-fbo.h"

static int __init xring_k4_live_probe_init(void)
{
	u64 arg[4] = { 0 };
	const char *op_wb;
	const char *op_rb;
	int rc;

	/* 1. mitee + mitee_dynamic_secmem notifier fail-closed negative paths */
	arg[2] = (0x999ULL << 32) | 4096ULL; /* invalid heap */
	rc = mitee_secmem_notifiers_call_chain(6UL, arg);
	if (rc != -EINVAL) {
		pr_err("K4_PROBE_FAIL: bad heap expected -EINVAL, got %d\n", rc);
		return -EIO;
	}
	arg[2] = (0x100ULL << 32) | 0ULL; /* zero size */
	rc = mitee_secmem_notifiers_call_chain(6UL, arg);
	if (rc != -EINVAL) {
		pr_err("K4_PROBE_FAIL: zero size expected -EINVAL, got %d\n", rc);
		return -EIO;
	}
	arg[2] = 0ULL; /* free zero sfd */
	rc = mitee_secmem_notifiers_call_chain(7UL, arg);
	if (rc != -EINVAL) {
		pr_err("K4_PROBE_FAIL: free zero sfd expected -EINVAL, got %d\n", rc);
		return -EIO;
	}
	arg[2] = 0x70000000DEADBEEFULL; /* free unknown sfd */
	rc = mitee_secmem_notifiers_call_chain(7UL, arg);
	if (rc != -ENOENT) {
		pr_err("K4_PROBE_FAIL: free unknown sfd expected -ENOENT, got %d\n", rc);
		return -EIO;
	}

	/* 2. xr_mem_s1 exported helpers fail-closed on NULL */
	if (xr_dmabuf_helper_get_sfd(NULL) != 0ULL) {
		pr_err("K4_PROBE_FAIL: get_sfd(NULL) != 0\n");
		return -EIO;
	}
	if (xr_dmabuf_get_headersize(NULL) != -EINVAL) {
		pr_err("K4_PROBE_FAIL: get_headersize(NULL) != -EINVAL\n");
		return -EIO;
	}

	/* 3. xr_ufs exported helpers */
	op_wb = scsi_opcode_to_str(0x3B);
	op_rb = scsi_opcode_to_str(0x3C);
	if (!op_wb || strcmp(op_wb, "WRITE_BUFFER") != 0 ||
	    !op_rb || strcmp(op_rb, "READ_BUFFER") != 0) {
		pr_err("K4_PROBE_FAIL: scsi_opcode_to_str mismatch\n");
		return -EIO;
	}
	if (get_ufs_data() != NULL) {
		pr_err("K4_PROBE_FAIL: expected NULL ufs_hba on QEMU virt\n");
		return -EIO;
	}
	if (ufs_scsi_read_partition(NULL, arg, 0U, 1U) != -EINVAL) {
		pr_err("K4_PROBE_FAIL: ufs_scsi_read_partition(NULL) != -EINVAL\n");
		return -EIO;
	}

	pr_info("K4_LIVE_PROBE_PASS notifier=4/4 xrmem=2/2 xrufs=3/3\n");
	return 0;
}

static void __exit xring_k4_live_probe_exit(void)
{
}

module_init(xring_k4_live_probe_init);
module_exit(xring_k4_live_probe_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only live exported symbol probe for K-4 modules");
