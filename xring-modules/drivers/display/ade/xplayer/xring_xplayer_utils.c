// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2023-2024 XRing Technologies Co., Ltd.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

#include <linux/dma-buf.h>
#include <linux/errno.h>
#include <linux/dma-resv.h>

#include "xring_xplayer_drv.h"
#include "xring_xplayer_utils.h"

int g_xplayer_msg_level = 2;

void xplayer_slice_enc_done(struct dma_buf *buf, int offset,
		int length, int slice_index, u64 timestamp)
{
	struct xplayer_source_data tmp;
	struct xplayer_data *priv;
	unsigned long irq_flags;
	size_t ret = 0;

	if (!buf)
		return;
	priv = xplayer_get_priv();
	if (!priv)
		return;
	if (!(READ_ONCE(priv->flags) & XPLAYER_FLAG_SOURCE)) {
		XRING_XPLAYER_WARN("not init by source");
		xplayer_put_priv(priv);
		return;
	}

	XRING_XPLAYER_DBG("buf: %p, offset: %d, length: %d, slice_index: %d",
			buf, offset, length, slice_index);
	memset(&tmp, 0, sizeof(tmp));
	tmp.buf = buf;
	tmp.info.type = XPLAYER_INFO_ENC_SLICE;
	tmp.info.slice_info.offset = offset;
	tmp.info.slice_info.length = length;
	tmp.info.slice_info.slice_index = slice_index;
	tmp.info.slice_info.pts = timestamp;

	get_dma_buf(buf);
	spin_lock_irqsave(&priv->info_work.lock, irq_flags);
	if (!priv->kfifo_inited || atomic_read(&priv->released) ||
	    !(READ_ONCE(priv->flags) & XPLAYER_FLAG_SOURCE)) {
		spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);
		dma_buf_put(buf);
		xplayer_put_priv(priv);
		return;
	}
	if (kfifo_avail(&priv->info_work.data) < sizeof(tmp)) {
		spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);
		dma_buf_put(buf);
		xplayer_put_priv(priv);
		XRING_XPLAYER_ERR("kfifo is full");
		return;
	}
	ret = kfifo_in(&priv->info_work.data, &tmp, sizeof(tmp));
	spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);

	if (ret != sizeof(tmp)) {
		dma_buf_put(buf);
		XRING_XPLAYER_ERR("kfifo in error");
	} else {
		wake_up_interruptible(&priv->info_work.wq);
	}
	xplayer_put_priv(priv);
}
EXPORT_SYMBOL(xplayer_slice_enc_done);

int xplayer_sink_enqueue_buf(struct xplayer_data *priv, struct dma_buf *buf,
		int tlb_index, const struct xplayer_iommu_format_info *iommu_info)
{
	struct dma_buf *old_buf = NULL;
	unsigned long irq_flags;

	if (!priv || !buf || !iommu_info)
		return -EINVAL;
	if (tlb_index < 0 || tlb_index >= XPLAYER_WFD_TLB_MAX) {
		XRING_XPLAYER_ERR("invalid tlb_index %d", tlb_index);
		return -EINVAL;
	}

	get_dma_buf(buf);
	spin_lock_irqsave(&priv->sink_lock, irq_flags);
	if (READ_ONCE(priv->removing) || !priv->wq ||
	    !(READ_ONCE(priv->flags) & XPLAYER_FLAG_SINK)) {
		spin_unlock_irqrestore(&priv->sink_lock, irq_flags);
		dma_buf_put(buf);
		return READ_ONCE(priv->removing) ? -ENODEV : -EINVAL;
	}
	old_buf = priv->sink_work.data.buf;
	priv->sink_work.data.buf = buf;
	priv->sink_work.data.tlb_index = tlb_index;
	memcpy(&priv->sink_work.data.iommu_info, iommu_info, sizeof(*iommu_info));
	queue_work(priv->wq, &priv->sink_work.work);
	spin_unlock_irqrestore(&priv->sink_lock, irq_flags);

	if (old_buf)
		dma_buf_put(old_buf);

	return 0;
}

void xplayer_set_display_dma_buf(struct dma_buf *buf,
		struct xplayer_cmdlist_config *config,
		struct xplayer_iommu_format_info *iommu_info)
{
	struct xplayer_data *priv;
	int tlb_index = -1;

	priv = xplayer_get_priv();
	if (!priv)
		return;
	if (!(READ_ONCE(priv->flags) & XPLAYER_FLAG_SINK)) {
		XRING_XPLAYER_WARN("not init by sink");
		xplayer_put_priv(priv);
		return;
	}

	if (!buf || !iommu_info) {
		XRING_XPLAYER_WARN("buf or iommu_info is NULL");
		xplayer_put_priv(priv);
		return;
	}

	if (config)
		dpu_wfd_sink_get_cmdlist_config(config->write_value, &tlb_index);
	else
		dpu_wfd_sink_get_tlb_index(&tlb_index);

	if (xplayer_sink_enqueue_buf(priv, buf, tlb_index, iommu_info) == 0)
		XRING_XPLAYER_DBG("buf: %p, tlb index: %d", buf, tlb_index);
	xplayer_put_priv(priv);
}
EXPORT_SYMBOL(xplayer_set_display_dma_buf);

void xplayer_get_cmdlist(struct xplayer_cmdlist_addr *info)
{
	struct xplayer_data *priv;

	if (!info)
		return;
	priv = xplayer_get_priv();
	if (!priv)
		return;
	if (!(READ_ONCE(priv->flags) & XPLAYER_FLAG_SINK)) {
		XRING_XPLAYER_WARN("not init by sink");
		xplayer_put_priv(priv);
		return;
	}

	dpu_wfd_sink_get_cmdlist_addr(info->phy_addr);
	XRING_XPLAYER_DBG("info->phy_addr: 0x%llx, 0x%llx, 0x%llx, 0x%llx",
			info->phy_addr[0], info->phy_addr[1], info->phy_addr[2], info->phy_addr[3]);
	xplayer_put_priv(priv);
}
EXPORT_SYMBOL(xplayer_get_cmdlist);

void xplayer_notify_event(enum xplayer_event ev)
{
	struct xplayer_source_data tmp;
	struct xplayer_data *priv;
	unsigned long irq_flags;
	size_t ret = 0;

	XRING_XPLAYER_DBG("!");

	priv = xplayer_get_priv();
	if (!priv)
		return;
	memset(&tmp, 0, sizeof(tmp));
	tmp.info.type = (enum xplayer_info_type)ev;

	spin_lock_irqsave(&priv->info_work.lock, irq_flags);
	if (!priv->kfifo_inited || atomic_read(&priv->released) ||
	    !(READ_ONCE(priv->flags) & XPLAYER_FLAG_EVENT)) {
		spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);
		xplayer_put_priv(priv);
		return;
	}
	if (kfifo_avail(&priv->info_work.data) < sizeof(tmp)) {
		spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);
		xplayer_put_priv(priv);
		XRING_XPLAYER_DBG("kfifo is full");
		return;
	}
	ret = kfifo_in(&priv->info_work.data, &tmp, sizeof(tmp));
	spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);

	if (ret != sizeof(tmp))
		XRING_XPLAYER_DBG("kfifo in error");
	else
		wake_up_interruptible(&priv->info_work.wq);
	xplayer_put_priv(priv);
}

MODULE_IMPORT_NS("DMA_BUF");
