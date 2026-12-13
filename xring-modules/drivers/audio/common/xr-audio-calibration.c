// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room OS4.0.5.0 /dev/xring_audio_cal miscdevice, xring,audio-ipc-drv
 * and xring,audio-mbx-drv platform driver shells, and xring_usb_adsp_v1.ko
 * export compatibility aliases.
 *
 * Verified against OS4.0.5.0 xring_audio_asoc.ko disassembly:
 *   - IOCTL 0xc00843df (_IOWR('C', 223, void *)):
 *       32B ctx -> 48B SneceContent -> 40B _pipeline_context_t -> 39B IPC frame
 *   - IOCTL 0xc00843e4 (_IOWR('C', 228, void *)):
 *       put_user(get_device_snd_type(), (u32 __user *)arg)
 */
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#ifndef _XRING_K5_STANDALONE_TYPES_
#define _XRING_K5_STANDALONE_TYPES_
#endif
#include "xring_k5_logic.h"

#include "../adsp/adsp_boot_driver.h"
#include "../adsp/adsp_ssr_driver.h"
#include "fk-audio-ipc.h"
#include "fk-audio-log.h"
#include "fk-audio-mailbox.h"
#include "fk-audio-memlayout.h"
#include "fk-audio-tool-core.h"
#include "xr-audio-calibration.h"

#define XR_AUD_CAL_DEV_NAME "xring_audio_cal"

#define XR_AUD_CAL_SET_IOCTL     _IOWR('C', 223, void *)
#define XR_AUD_CAL_GET_SND_IOCTL _IOWR('C', 228, void *)

static_assert(XR_AUD_CAL_SET_IOCTL == XRING_K5_AUD_CAL_IOCTL_SET_CAL,
	      "0xc00843df mismatch");
static_assert(XR_AUD_CAL_GET_SND_IOCTL == XRING_K5_AUD_CAL_IOCTL_GET_SND_TYP,
	      "0xc00843e4 mismatch");
static_assert(sizeof(struct SneceContent) == sizeof(struct xring_k5_aud_scene_content),
	      "SneceContent must be 48B");
static_assert(sizeof(struct _pipeline_context_t) == sizeof(struct xring_k5_aud_pipeline_ctx),
	      "_pipeline_context_t must be 40B");
static_assert(sizeof(struct cal_param_info) == sizeof(struct xring_k5_aud_cal_param_info),
	      "cal_param_info must be 31B");

static DEFINE_MUTEX(g_xr_cal_lock);
static bool g_xr_cal_registered;

static int xr_audio_cal_open(struct inode *inode, struct file *filp)
{
	return 0;
}

static int xr_audio_cal_release(struct inode *inode, struct file *filp)
{
	return 0;
}

static long xr_audio_calibration_ioctl(struct file *filp, unsigned int cmd,
				       unsigned long arg)
{
	int ret;

	if (_IOC_TYPE(cmd) != XRING_K5_AUD_CAL_MAGIC)
		return -ENOTTY;

	switch (cmd) {
	case XR_AUD_CAL_GET_SND_IOCTL: {
		int snd_type;
		u32 out_val = 0;

		if (!arg)
			return -EINVAL;
		snd_type = get_device_snd_type();
		if (snd_type < 0)
			return snd_type;
		out_val = (u32)snd_type;
		if (put_user(out_val, (u32 __user *)arg))
			return -EFAULT;
		return 0;
	}
	case XR_AUD_CAL_SET_IOCTL: {
		struct xring_k5_aud_cal_ctx ctx = { 0 };
		struct xring_k5_aud_scene_content sc = { 0 };
		struct xring_k5_aud_pipeline_ctx pl = { 0 };
		struct SneceContent sc_k = { 0 };
		struct _pipeline_context_t pl_k = { 0 };
		int i;

		if (!arg)
			return -EINVAL;
		if (copy_from_user(&ctx, (const void __user *)arg, sizeof(ctx)))
			return -EFAULT;
		ret = xring_k5_aud_cal_validate_ctx(&ctx);
		if (ret)
			return ret;
		if (copy_from_user(&sc, (const void __user *)(uintptr_t)ctx.data_ptr,
				   sizeof(sc)))
			return -EFAULT;
		ret = xring_k5_aud_cal_validate_scene(&sc);
		if (ret)
			return ret;
		if (copy_from_user(&pl, (const void __user *)(uintptr_t)sc.pipeline_addr,
				   sizeof(pl)))
			return -EFAULT;
		ret = xring_k5_aud_cal_validate_pipeline(&pl);
		if (ret)
			return ret;

		/*
		 * Single-fetch handoff into fk_audio_tool_set_cal_k() eliminates
		 * double-fetch TOCTOU on sc and pl user pointers.
		 */
		sc_k.param.stream = sc.param.stream;
		sc_k.param.port = sc.param.port;
		sc_k.param.audifFlag = sc.param.audif_flag != 0;
		sc_k.param.reserved = sc.param.reserved;
		memcpy(sc_k.crc, sc.crc, sizeof(sc_k.crc));
		sc_k.piplelineAddr = (void *)(uintptr_t)sc.pipeline_addr;
		sc_k.pipelineSize = sc.pipeline_size;
		for (i = 0; i < CAL_ID_MAX; i++) {
			if (pl.data_len[i] > 0xffffU)
				return -ERANGE;
			pl_k.pPipelineData[i] = (uint8_t *)(uintptr_t)pl.data_ptr[i];
			pl_k.pipelineLen[i] = pl.data_len[i];
		}

		mutex_lock(&g_xr_cal_lock);
		ret = fk_audio_tool_set_cal_k(ctx.cal_type, &sc_k, &pl_k);
		mutex_unlock(&g_xr_cal_lock);
		return ret;
	}
	default:
		return -ENOTTY;
	}
}

static const struct file_operations xr_audio_cal_fops = {
	.owner          = THIS_MODULE,
	.open           = xr_audio_cal_open,
	.release        = xr_audio_cal_release,
	.unlocked_ioctl = xr_audio_calibration_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl   = xr_audio_calibration_ioctl,
#endif
};

static struct miscdevice xr_audio_cal_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name  = XR_AUD_CAL_DEV_NAME,
	.fops  = &xr_audio_cal_fops,
};

int xr_audio_calibration_init(void)
{
	int ret;

	mutex_init(&g_xr_cal_lock);
	ret = misc_register(&xr_audio_cal_misc);
	if (ret) {
		AUD_LOG_ERR(AUD_COMM, "register %s failed: %d",
			    XR_AUD_CAL_DEV_NAME, ret);
		mutex_destroy(&g_xr_cal_lock);
		return ret;
	}
	g_xr_cal_registered = true;
	return 0;
}

void xr_audio_calibration_exit(void)
{
	if (g_xr_cal_registered) {
		misc_deregister(&xr_audio_cal_misc);
		g_xr_cal_registered = false;
	}
	mutex_destroy(&g_xr_cal_lock);
}

/* -------------------------------------------------------------------------
 * OS4.0.5.0 DT platform driver shells: xring,audio-ipc-drv & xring,audio-mbx-drv
 * ------------------------------------------------------------------------- */
struct xr_audio_ipc_dt_cfg {
	u32 channel_num;
	u32 aon_chan_id;
	u32 peri_chan_id;
	u32 peri_virt_chan_id;
	bool has_virt_chan;
};

struct xr_audio_mbx_dt_cfg {
	u32 mbx_id;
	u32 mbx_base_offset;
};

static struct xr_audio_ipc_dt_cfg g_ipc_dt_cfg = {
	.channel_num  = 2,
	.aon_chan_id  = XRING_K5_AUD_IPC_AON_CHAN_DEFAULT,
	.peri_chan_id = XRING_K5_AUD_IPC_PERI_CHAN_DEFAULT,
};

static int xr_audio_ipc_drv_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct xr_audio_ipc_dt_cfg *cfg;

	cfg = devm_kzalloc(&pdev->dev, sizeof(*cfg), GFP_KERNEL);
	if (!cfg)
		return -ENOMEM;

	cfg->channel_num = 2;
	cfg->aon_chan_id = XRING_K5_AUD_IPC_AON_CHAN_DEFAULT;
	cfg->peri_chan_id = XRING_K5_AUD_IPC_PERI_CHAN_DEFAULT;
	if (np) {
		of_property_read_u32(np, "channel-num", &cfg->channel_num);
		of_property_read_u32(np, "aon-chan-id", &cfg->aon_chan_id);
		of_property_read_u32(np, "peri-chan-id", &cfg->peri_chan_id);
		if (!of_property_read_u32(np, "peri-virt-chan-id",
					  &cfg->peri_virt_chan_id))
			cfg->has_virt_chan = true;
	}
	g_ipc_dt_cfg = *cfg;
	platform_set_drvdata(pdev, cfg);
	AUD_LOG_INFO(AUD_COMM, "audio-ipc-drv ch=%u aon=0x%x peri=0x%x",
		     cfg->channel_num, cfg->aon_chan_id, cfg->peri_chan_id);
	return 0;
}

static void xr_audio_ipc_drv_remove(struct platform_device *pdev)
{
	platform_set_drvdata(pdev, NULL);
}

static const struct of_device_id xr_audio_ipc_of_match[] = {
	{ .compatible = "xring,audio-ipc-drv" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, xr_audio_ipc_of_match);

static struct platform_driver xr_audio_ipc_platform_driver = {
	.probe  = xr_audio_ipc_drv_probe,
	.remove = xr_audio_ipc_drv_remove,
	.driver = {
		.name           = "xr-audio-ipc-drv",
		.of_match_table = xr_audio_ipc_of_match,
	},
};

static int xr_audio_mbx_drv_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct xr_audio_mbx_dt_cfg *cfg;

	cfg = devm_kzalloc(&pdev->dev, sizeof(*cfg), GFP_KERNEL);
	if (!cfg)
		return -ENOMEM;

	if (np) {
		of_property_read_u32(np, "mbx-id", &cfg->mbx_id);
		of_property_read_u32(np, "mbx-base-offset", &cfg->mbx_base_offset);
	}
	platform_set_drvdata(pdev, cfg);
	fk_mbx_msg_init();
	AUD_LOG_INFO(AUD_COMM, "audio-mbx-drv id=%u base_off=0x%x",
		     cfg->mbx_id, cfg->mbx_base_offset);
	return 0;
}

static void xr_audio_mbx_drv_remove(struct platform_device *pdev)
{
	fk_mbx_msg_deinit();
	platform_set_drvdata(pdev, NULL);
}

static const struct of_device_id xr_audio_mbx_of_match[] = {
	{ .compatible = "xring,audio-mbx-drv" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, xr_audio_mbx_of_match);

static struct platform_driver xr_audio_mbx_platform_driver = {
	.probe  = xr_audio_mbx_drv_probe,
	.remove = xr_audio_mbx_drv_remove,
	.driver = {
		.name           = "xr-audio-mbx-drv",
		.of_match_table = xr_audio_mbx_of_match,
	},
};

static bool g_ipc_drv_reg;
static bool g_mbx_drv_reg;

int xr_audio_dt_shells_init(void)
{
	int ret;

	ret = platform_driver_register(&xr_audio_mbx_platform_driver);
	if (ret)
		return ret;
	g_mbx_drv_reg = true;

	ret = platform_driver_register(&xr_audio_ipc_platform_driver);
	if (ret) {
		platform_driver_unregister(&xr_audio_mbx_platform_driver);
		g_mbx_drv_reg = false;
		return ret;
	}
	g_ipc_drv_reg = true;
	return 0;
}

void xr_audio_dt_shells_exit(void)
{
	if (g_ipc_drv_reg) {
		platform_driver_unregister(&xr_audio_ipc_platform_driver);
		g_ipc_drv_reg = false;
	}
	if (g_mbx_drv_reg) {
		platform_driver_unregister(&xr_audio_mbx_platform_driver);
		g_mbx_drv_reg = false;
	}
}

/* -------------------------------------------------------------------------
 * OS4.0.5.0 external export aliases consumed by xring_usb_adsp_v1.ko.
 * Note: exact MODVERSIONS CRCs differ under K-1 kernel config / refactored
 * OS4 channel-table ABI and are audited transparently in K-5 reports.
 * ------------------------------------------------------------------------- */
struct adsp_ssr_action *xr_adsp_ssr_register(struct recovery_ops *ops, void *priv)
{
	if (!ops)
		return NULL;
	return fk_adsp_ssr_register(ops, priv);
}
EXPORT_SYMBOL(xr_adsp_ssr_register);

int xr_adsp_ssr_unregister(struct adsp_ssr_action *action)
{
	if (!action)
		return -EINVAL;
	return fk_adsp_ssr_unregister(action);
}
EXPORT_SYMBOL(xr_adsp_ssr_unregister);

void xr_audio_ipc_register(unsigned int source_id, recv_msg_cb cb, void *priv)
{
	int ret = fk_audio_ipc_recv_register(source_id, cb, priv);

	if (ret)
		AUD_LOG_ERR(AUD_COMM, "xr_audio_ipc_register(%u) failed: %d",
			    source_id, ret);
}
EXPORT_SYMBOL(xr_audio_ipc_register);

void xr_audio_ipc_unregister(unsigned int source_id)
{
	int ret = fk_audio_ipc_recv_unregister(source_id);

	if (ret)
		AUD_LOG_ERR(AUD_COMM, "xr_audio_ipc_unregister(%u) failed: %d",
			    source_id, ret);
}
EXPORT_SYMBOL(xr_audio_ipc_unregister);

int xr_audio_ipc_data_send(unsigned int source_id, unsigned int *msg, unsigned int len)
{
	return fk_audio_ipc_send_sync(source_id, msg, len);
}
EXPORT_SYMBOL(xr_audio_ipc_data_send);

/*
 * Verified against OS4.0.5.0 xring_audio_asoc.ko (0x30380) and caller
 * xring_usb_adsp_v1.ko (xr_usb_adsp_shared_buf_init):
 *   - 4 args: (mem_id, dev, phy_addr, size), mem_id in [0..0x13].
 *   - Dynamic CMA mask 0x000ef7e0 -> fk_acore_smem_alloc(dev, (dma_addr_t *)phy_addr, size).
 *   - Static SRAM mask 0x0000081f -> fk_get_audio_static_mem(mem_id, (uint32_t *)phy_addr, size)
 *     (writes 4 bytes only so xring_usb_adsp_v1 stack u32 slot is never overrun).
 */
void *xr_audio_memory_alloc(int mem_id, struct device *dev, void *phy_addr, size_t size)
{
	u32 bit;
	int legacy_id = 0;

	if (mem_id < 0 || mem_id > XRING_K5_AUD_MEM_ID_MAX || !phy_addr || size == 0)
		return NULL;
	bit = BIT(mem_id);
	if (bit & XRING_K5_AUD_MEM_DYN_MASK) {
		if (!dev)
			return NULL;
		return fk_acore_smem_alloc(dev, (dma_addr_t *)phy_addr, size);
	}
	if (xring_k5_aud_mem_id_to_static(mem_id, &legacy_id) == 0)
		return fk_get_audio_static_mem(legacy_id, (uint32_t *)phy_addr, size);
	return NULL;
}
EXPORT_SYMBOL(xr_audio_memory_alloc);
