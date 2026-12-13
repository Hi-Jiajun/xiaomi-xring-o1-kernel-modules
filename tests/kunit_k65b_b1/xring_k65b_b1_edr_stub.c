// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only isolated stub for edr_drv_submit_api_sync (exact OS4 CRC 0x39bc4e1a)
 * loaded ONLY after xr_isp.ko DT-absent rollback check so mali_kbase.ko can be
 * loaded and 20-cycle LIFO stress-tested inside QEMU virt (which lacks xrisp_cdm DT).
 *
 * NEVER shipped in production k65b_b1_kos/.
 */
#include <linux/module.h>
#include <linux/types.h>

int edr_drv_submit_api_sync(uint16_t type, uint16_t subtype, uint32_t loginfo, char *path);
int edr_drv_submit_api_sync(uint16_t type, uint16_t subtype, uint32_t loginfo, char *path)
{
	(void)type;
	(void)subtype;
	(void)loginfo;
	(void)path;
	return 0;
}
EXPORT_SYMBOL_GPL(edr_drv_submit_api_sync);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only edr_drv_submit_api_sync stub for mali_kbase loading without xrisp_cdm DT");
