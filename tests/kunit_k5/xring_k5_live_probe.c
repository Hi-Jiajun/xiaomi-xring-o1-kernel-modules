// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only live symbol probe exercising exported runtime entrypoints across
 * the loaded real K-5 modules (xring_vpu_memmap, xring_vdec, xring_venc,
 * xring_audio_hw_third, xring_audio_asoc) under 4-core SMP + MTE KASAN + KCFI.
 */
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/types.h>

#include "memmap.h"
#include "adsp_boot_driver.h"
#include "adsp_ssr_driver.h"
#include "fk-audio-ipc.h"
#include "madera.h"

extern struct adsp_ssr_action *xr_adsp_ssr_register(struct recovery_ops *ops, void *priv);
extern int xr_adsp_ssr_unregister(struct adsp_ssr_action *action);
extern void xr_audio_ipc_register(unsigned int source_id, recv_msg_cb cb, void *priv);
extern void xr_audio_ipc_unregister(unsigned int source_id);
extern void *xr_audio_memory_alloc(int mem_id, struct device *dev, void *phy_addr, size_t size);
extern int spk_reg_debugs_read(unsigned int reg);
extern int spk_reg_debugs_write(unsigned int reg, unsigned int val);

static void probe_dummy_ipc_cb(void *msg, int len, void *priv)
{
	(void)msg;
	(void)len;
	(void)priv;
}

static struct recovery_ops probe_ssr_ops = { 0 };

static int __init xring_k5_live_probe_init(void)
{
	unsigned long off = 0;
	struct dma_buf *db = NULL;
	struct adsp_ssr_action *act;
	int rc;

	/* 1. xring_vpu_memmap fail-closed bounds & NULL checks */
	rc = xring_memmap_set_device(NULL, 0);
	if (rc != -EINVAL) {
		pr_err("K5_PROBE_FAIL: xring_memmap_set_device(0) rc=%d\n", rc);
		return -EIO;
	}
	if (get_dma_buf_by_iova(0x1000, NULL, &db) != -EINVAL ||
	    get_dma_buf_by_iova(0x1000, &off, NULL) != -EINVAL ||
	    get_dma_buf_by_iova(0xdead0000UL, &off, &db) != -EINVAL) {
		pr_err("K5_PROBE_FAIL: get_dma_buf_by_iova negative check failed\n");
		return -EIO;
	}

	/* 2. xring_audio_hw_third NULL regmap fail-closed checks */
	if (codec_reg_debugs_read(0x0) != -ENODEV ||
	    codec_reg_debugs_write(0x0, 0x0) != -ENODEV ||
	    spk_reg_debugs_read(0x0) != -ENODEV ||
	    spk_reg_debugs_write(0x0, 0x0) != -ENODEV) {
		pr_err("K5_PROBE_FAIL: codec/spk reg debugs expected -ENODEV\n");
		return -EIO;
	}

	/* 3. xring_audio_asoc OS4 export aliases + unprobed get_device_snd_type */
	if (get_device_snd_type() != -EINVAL) {
		pr_err("K5_PROBE_FAIL: unprobed get_device_snd_type != -EINVAL\n");
		return -EIO;
	}
	if (xr_adsp_ssr_register(NULL, NULL) != NULL ||
	    xr_adsp_ssr_unregister(NULL) != -EINVAL) {
		pr_err("K5_PROBE_FAIL: xr_adsp_ssr NULL guard failed\n");
		return -EIO;
	}
	act = xr_adsp_ssr_register(&probe_ssr_ops, NULL);
	if (!act || xr_adsp_ssr_unregister(act) != 0) {
		pr_err("K5_PROBE_FAIL: xr_adsp_ssr register/unregister roundtrip failed\n");
		return -EIO;
	}
	xr_audio_ipc_register(AP_USB_MSG, probe_dummy_ipc_cb, NULL);
	xr_audio_ipc_unregister(AP_USB_MSG);
	{
		uint32_t dummy_pa = 0;
		dma_addr_t dummy_dma = 0;

		if (xr_audio_memory_alloc(0, NULL, NULL, 64) != NULL ||
		    xr_audio_memory_alloc(-1, NULL, &dummy_pa, 64) != NULL ||
		    xr_audio_memory_alloc(0x14, NULL, &dummy_pa, 64) != NULL ||
		    xr_audio_memory_alloc(16, NULL, &dummy_pa, 64) != NULL ||
		    xr_audio_memory_alloc(2, NULL, &dummy_pa, 0) != NULL) {
			pr_err("K5_PROBE_FAIL: xr_audio_memory_alloc boundary guard failed\n");
			return -EIO;
		}
		/* Dynamic CMA mask (5, 7) with NULL dev must fail-closed without Oops */
		if (xr_audio_memory_alloc(7, NULL, &dummy_dma, 64) != NULL ||
		    xr_audio_memory_alloc(5, NULL, &dummy_dma, 64) != NULL) {
			pr_err("K5_PROBE_FAIL: xr_audio_memory_alloc dynamic NULL dev failed\n");
			return -EIO;
		}
		/* OS4 static mem_id=11 (MMAP_OFFSET, max 0x20): oversize 0x21 skips ioremap_wc and populates 0x492f1800 */
		dummy_pa = 0;
		if (xr_audio_memory_alloc(11, NULL, &dummy_pa, 0x21) != NULL ||
		    dummy_pa != 0x492f1800U) {
			pr_err("K5_PROBE_FAIL: xr_audio_memory_alloc(11) map mismatch pa=0x%x\n",
			       dummy_pa);
			return -EIO;
		}
		/* Deferred mailbox SRAM map must return -ENODEV without NULL deref */
		if (fk_mbx_msg_param_get(0, 0, &dummy_pa) != -ENODEV) {
			pr_err("K5_PROBE_FAIL: fk_mbx_msg_param_get unmapped expected -ENODEV\n");
			return -EIO;
		}
	}

	pr_info("K5_LIVE_PROBE_PASS memmap=4/4 third=4/4 asoc=8/8\n");
	return 0;
}

static void __exit xring_k5_live_probe_exit(void)
{
}

module_init(xring_k5_live_probe_init);
module_exit(xring_k5_live_probe_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only live exported symbol probe for K-5 modules");
