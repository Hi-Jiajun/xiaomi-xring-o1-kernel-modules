// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only mock provider of external vendor symbols required to load and
 * 20-cycle insmod/rmmod stress-test the 5 real self-built K-5 modules inside
 * 4-core SMP QEMU Linux 6.18.32-4k (MTE KASAN + KCFI).
 *
 * NEVER shipped in production k5_kos/.
 */
#include <linux/dma-buf.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/string.h>
#include <linux/types.h>

#include "mdr_pub.h"
#include "xrisp_common.h"
#include <display/xring_xplayer_uapi.h>
#include <soc/xring/display/dp_audio_interface.h>
#include <soc/xring/fsa4480-i2c.h>
#include <soc/xring/ipc/xr_ipc_prot.h>
#include <soc/xring/ipc/xr_rproc.h>
#include <soc/xring/securelib/securec.h>
#include <soc/xring/xring_smmu_wrapper.h>
#include "fk-audio-log.h"

/* 1. xr_dfx MDR + EDR */
u32 mdr_register_exception(struct mdr_exception_info_s *e)
{
	return e ? (e->e_modid ? e->e_modid : 1U) : 0U;
}
EXPORT_SYMBOL(mdr_register_exception);

int mdr_unregister_exception(u32 modid)
{
	(void)modid;
	return 0;
}
EXPORT_SYMBOL(mdr_unregister_exception);

int mdr_register_module_ops(u64 coreid,
			    struct mdr_module_ops *ops,
			    struct mdr_register_module_result *retinfo)
{
	(void)coreid;
	if (!ops || !retinfo)
		return -EINVAL;
	return 0;
}
EXPORT_SYMBOL(mdr_register_module_ops);

int mdr_unregister_module_ops(u64 coreid)
{
	(void)coreid;
	return 0;
}
EXPORT_SYMBOL(mdr_unregister_module_ops);

void mdr_system_error(u32 modid, u32 arg1, u32 arg2)
{
	(void)modid;
	(void)arg1;
	(void)arg2;
}
EXPORT_SYMBOL(mdr_system_error);

int mdr_filesys_write_log(u64 core_id, char *node_name, char *log_name, u32 log_size)
{
	(void)core_id;
	(void)node_name;
	(void)log_name;
	(void)log_size;
	return 0;
}
EXPORT_SYMBOL(mdr_filesys_write_log);

int edr_drv_submit_api_sync(uint16_t type, uint16_t subtype, uint32_t loginfo, char *path)
{
	(void)type;
	(void)subtype;
	(void)loginfo;
	(void)path;
	return 0;
}
EXPORT_SYMBOL(edr_drv_submit_api_sync);

/* 2. securelib */
errno_t strncpy_s(char *strDest, size_t destMax, const char *strSrc, size_t count)
{
	size_t n;

	if (!strDest || !strSrc || destMax == 0)
		return EINVAL;
	n = strnlen(strSrc, count);
	if (n >= destMax) {
		strDest[0] = '\0';
		return ERANGE;
	}
	memcpy(strDest, strSrc, n);
	strDest[n] = '\0';
	return EOK;
}
EXPORT_SYMBOL(strncpy_s);

/* 3. SMMU wrapper (5-arg OS4 DOMAIN_SHARE ABI) */
int xring_smmu_tcu_ctrl(struct device *dev, enum xring_smmu_tcu_option option)
{
	(void)dev;
	(void)option;
	return 0;
}
EXPORT_SYMBOL(xring_smmu_tcu_ctrl);

int xring_smmu_tbu_ctrl(struct device *dev, char *tbu_name, enum xring_smmu_tbu_option option)
{
	(void)dev;
	(void)tbu_name;
	(void)option;
	return 0;
}
EXPORT_SYMBOL(xring_smmu_tbu_ctrl);

int xring_smmu_sid_set(struct device *dev, char *sid_name, int sid, int ssid, int ssidv)
{
	(void)dev;
	(void)sid_name;
	(void)sid;
	(void)ssid;
	(void)ssidv;
	return 0;
}
EXPORT_SYMBOL(xring_smmu_sid_set);

/* 4. xplayer WFD bridge */
void xplayer_get_cmdlist(struct xplayer_cmdlist_addr *info);
void xplayer_set_display_dma_buf(struct dma_buf *buf,
				 struct xplayer_cmdlist_config *config,
				 struct xplayer_iommu_format_info *iommu_info);
void xplayer_slice_enc_done(struct dma_buf *buf, int offset,
			    int length, int slice_index, u64 timestamp);

void xplayer_get_cmdlist(struct xplayer_cmdlist_addr *info)
{
	if (info)
		memset(info, 0, sizeof(*info));
}
EXPORT_SYMBOL(xplayer_get_cmdlist);

void xplayer_set_display_dma_buf(struct dma_buf *buf,
				 struct xplayer_cmdlist_config *config,
				 struct xplayer_iommu_format_info *iommu_info)
{
	(void)buf;
	(void)config;
	(void)iommu_info;
}
EXPORT_SYMBOL(xplayer_set_display_dma_buf);

void xplayer_slice_enc_done(struct dma_buf *buf, int offset,
			    int length, int slice_index, u64 timestamp)
{
	(void)buf;
	(void)offset;
	(void)length;
	(void)slice_index;
	(void)timestamp;
}
EXPORT_SYMBOL(xplayer_slice_enc_done);

/* 5. Type-C audio switch notifier (fsa4480) */
int acore_reg_notifier(struct notifier_block *nb)
{
	(void)nb;
	return 0;
}
EXPORT_SYMBOL(acore_reg_notifier);

int acore_unreg_notifier(struct notifier_block *nb)
{
	(void)nb;
	return 0;
}
EXPORT_SYMBOL(acore_unreg_notifier);

/* 6. DisplayPort audio bridge */
int dp_get_audio_cta_blk(struct dp_audio_cta_blk *audio_blk)
{
	if (!audio_blk)
		return -EINVAL;
	memset(audio_blk, 0, sizeof(*audio_blk));
	return -ENODEV;
}
EXPORT_SYMBOL(dp_get_audio_cta_blk);

int dp_enable_audio(struct dp_audio_fmt_info *info, bool enable)
{
	(void)info;
	(void)enable;
	return 0;
}
EXPORT_SYMBOL(dp_enable_audio);

/* 7. XR IPC / rproc */
int ap_ipc_send_sync(u8 vc_id, u16 ipc_tag, u8 cmd, void *tx_buff, size_t tx_len)
{
	(void)vc_id;
	(void)ipc_tag;
	(void)cmd;
	(void)tx_buff;
	(void)tx_len;
	return 0;
}
EXPORT_SYMBOL(ap_ipc_send_sync);

int xr_rproc_send_async(unsigned int ipc_id, unsigned int *tx_buffer, unsigned int len,
			ack_callback_t cb, void *arg)
{
	(void)ipc_id;
	(void)tx_buffer;
	(void)len;
	(void)cb;
	(void)arg;
	return 0;
}
EXPORT_SYMBOL(xr_rproc_send_async);

int xr_rproc_async_fifo_reset(unsigned int ipc_id)
{
	(void)ipc_id;
	return 0;
}
EXPORT_SYMBOL(xr_rproc_async_fifo_reset);

int xr_rproc_send_sync(unsigned int ipc_id, unsigned int *tx_buffer, unsigned int len)
{
	(void)ipc_id;
	(void)tx_buffer;
	(void)len;
	return 0;
}
EXPORT_SYMBOL(xr_rproc_send_sync);

int xr_rproc_recv_register(unsigned int ipc_id, struct notifier_block *nb)
{
	(void)ipc_id;
	(void)nb;
	return 0;
}
EXPORT_SYMBOL(xr_rproc_recv_register);

int xr_rproc_recv_unregister(unsigned int ipc_id, struct notifier_block *nb)
{
	(void)ipc_id;
	(void)nb;
	return 0;
}
EXPORT_SYMBOL(xr_rproc_recv_unregister);

int xr_rproc_fast_ack_recv_register(unsigned int ipc_id, fast_ack_callback_t cb, void *arg)
{
	(void)ipc_id;
	(void)cb;
	(void)arg;
	return 0;
}
EXPORT_SYMBOL(xr_rproc_fast_ack_recv_register);

int xr_rproc_fast_ack_recv_unregister(unsigned int ipc_id)
{
	(void)ipc_id;
	return 0;
}
EXPORT_SYMBOL(xr_rproc_fast_ack_recv_unregister);

void xr_rproc_dump_async_cnt(unsigned int ipc_id)
{
	(void)ipc_id;
}
EXPORT_SYMBOL(xr_rproc_dump_async_cnt);

/* 8. xring_audio_hw_soc.ko audio log exports (consumed externally by xring_audio_asoc.ko) */
static char *const mock_aud_mod_names[AUD_MAX] = {
	[AUD_SOC] = "asoc",
	[AUD_CORE] = "acore",
	[AUD_COMM] = "acomm",
	[AUD_DSP] = "adsp",
};
static int mock_aud_log_en[AUD_MAX] = { 1, 1, 1, 1 };
static int mock_aud_log_lev[AUD_MAX] = { 0, 0, 0, 0 };

void aud_log_info_query(void)
{
}
EXPORT_SYMBOL(aud_log_info_query);

int aud_log_check(int id)
{
	if (id < 0 || id >= AUD_MAX)
		return -1;
	return mock_aud_log_en[id];
}
EXPORT_SYMBOL(aud_log_check);

void aud_log_enable(int id, int val)
{
	int i;

	if (id < 0 || id >= AUD_MAX) {
		for (i = 0; i < AUD_MAX; i++)
			mock_aud_log_en[i] = val ? 1 : 0;
	} else {
		mock_aud_log_en[id] = val ? 1 : 0;
	}
}
EXPORT_SYMBOL(aud_log_enable);

int aud_log_lev_up_get(int id)
{
	if (id < 0 || id >= AUD_MAX)
		return -1;
	return mock_aud_log_lev[id];
}
EXPORT_SYMBOL(aud_log_lev_up_get);

void aud_log_lev_up_set(int id, int lev)
{
	int i;

	if (lev >= 2)
		lev = 2;
	if (lev < 0)
		lev = 0;
	if (id < 0 || id >= AUD_MAX) {
		for (i = 0; i < AUD_MAX; i++)
			mock_aud_log_lev[i] = lev;
	} else {
		mock_aud_log_lev[id] = lev;
	}
}
EXPORT_SYMBOL(aud_log_lev_up_set);

char *aud_log_mod_name(int id)
{
	if (id < 0 || id >= AUD_MAX)
		return mock_aud_mod_names[0];
	return mock_aud_mod_names[id];
}
EXPORT_SYMBOL(aud_log_mod_name);

void aud_dbg_trace(void (*trace)(struct va_format *), const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	if (!trace || !fmt)
		return;
	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	trace(&vaf);
	va_end(args);
}
EXPORT_SYMBOL(aud_dbg_trace);

static int __init xring_k5_dep_mock_init(void)
{
	return 0;
}

static void __exit xring_k5_dep_mock_exit(void)
{
}

module_init(xring_k5_dep_mock_init);
module_exit(xring_k5_dep_mock_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only test mock for K-5 external vendor exports");
