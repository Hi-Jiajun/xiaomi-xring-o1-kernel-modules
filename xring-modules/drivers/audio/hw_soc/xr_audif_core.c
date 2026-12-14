// SPDX-License-Identifier: Dual BSD/GPL
/*
 * Cleanroom XRING O1 AUDIF platform driver and AP/AR/DA3 CPU+DMA data paths.
 *
 * Matches OS4.0.5.0 xring_audio_hw_soc.ko ABI (17 exported symbols, KCFI
 * hashes, byte-exact sample pack/unpack layouts, and "xr-audif" driver name)
 * while fixing verified stock defects:
 *  - IS_ERR_OR_NULL check on devm_platform_get_and_ioremap_resource()
 *  - Reverse free_irq() + reg/irqno cleanup when request_irq() fails (e.g.
 *    2-IRQ o2s DTB where irqno_da3 == 0 returns -EINVAL without leaking IRQs)
 *  - cancel_work_sync() & dma_release_channel() in xr_audif_remove()
 *  - Omission of bogus snd_soc_unregister_component_by_driver(dev, NULL)
 *  - Bounds check on use_dma_mode >= 2 (eliminates stock brk #0x5512)
 *  - Null-pointer, u64 overflow, and divide-by-zero checks across data paths
 *  - Missing cur_buf update before kfree() in xr_audif_da3_dma_handle()
 */

#include "xr_audio_hw_soc.h"

#ifdef XR_AUDIO_HW_SOC_HOST_TEST
#define XR_STATIC_TESTABLE
#else
#define XR_STATIC_TESTABLE static
#endif

static struct xr_audif_dev g_xr_audif = {
	.dev_info = {
		[AUDIF_AP] = {
			.lock = __MUTEX_INITIALIZER(g_xr_audif.dev_info[AUDIF_AP].lock),
			.work = __WORK_INITIALIZER(g_xr_audif.dev_info[AUDIF_AP].work,
						   xr_audif_ap_fifo_workqueue),
			.dma_lock = __MUTEX_INITIALIZER(g_xr_audif.dev_info[AUDIF_AP].dma_lock),
		},
		[AUDIF_AR] = {
			.lock = __MUTEX_INITIALIZER(g_xr_audif.dev_info[AUDIF_AR].lock),
			.work = __WORK_INITIALIZER(g_xr_audif.dev_info[AUDIF_AR].work,
						   xr_audif_ar_fifo_workqueue),
			.dma_lock = __MUTEX_INITIALIZER(g_xr_audif.dev_info[AUDIF_AR].dma_lock),
		},
		[AUDIF_DA3] = {
			.lock = __MUTEX_INITIALIZER(g_xr_audif.dev_info[AUDIF_DA3].lock),
			.work = __WORK_INITIALIZER(g_xr_audif.dev_info[AUDIF_DA3].work,
						   xr_audif_da3_fifo_workqueue),
			.dma_lock = __MUTEX_INITIALIZER(g_xr_audif.dev_info[AUDIF_DA3].dma_lock),
		},
	},
};
static uint16_t audif_ap_fifo_empty_ms = AUDIF_DEFAULT_EMPTY_MS;

static int xr_audif_ap_dma_data_set_len(void *buf, size_t max_bytes);
static int xr_audif_da3_dma_data_set_len(void *buf, size_t max_bytes);

static void xr_audif_dt_store_locked(struct xr_audif_dev_info *info,
				     const struct audif_data_type *dt)
{
	WRITE_ONCE(info->dt.sample_rate, dt->sample_rate);
	WRITE_ONCE(info->dt.format, dt->format);
	WRITE_ONCE(info->dt.channels, dt->channels);
}

static const audif_data_cb g_ap_callbacks[2] = {
	xr_audif_ap_cpu_trigger,
	xr_audif_ap_dma_handle,
};

static const audif_data_cb g_ar_callbacks[2] = {
	xr_audif_ar_cpu_trigger,
	xr_audif_ar_dma_handle,
};

static const audif_data_cb g_da3_callbacks[2] = {
	xr_audif_da3_cpu_trigger,
	xr_audif_da3_dma_handle,
};

struct xr_audif_dev *xr_audif_dev_get(void)
{
	return &g_xr_audif;
}

void __iomem *xr_audif_reg_get(void)
{
	return READ_ONCE(g_xr_audif.reg);
}

uint16_t xr_audif_ap_fifo_empty_ms_get(void)
{
	return READ_ONCE(audif_ap_fifo_empty_ms);
}
EXPORT_SYMBOL(xr_audif_ap_fifo_empty_ms_get);

void xr_audif_ap_fifo_empty_ms_set(uint16_t val)
{
	WRITE_ONCE(audif_ap_fifo_empty_ms, val);
}
EXPORT_SYMBOL(xr_audif_ap_fifo_empty_ms_set);

uint16_t xr_audif_use_dma_mode_get(void)
{
	return READ_ONCE(g_xr_audif.use_dma_mode);
}
EXPORT_SYMBOL(xr_audif_use_dma_mode_get);

void xr_audif_use_dma_mode_set(uint16_t val)
{
	WRITE_ONCE(g_xr_audif.use_dma_mode, val);
}
EXPORT_SYMBOL(xr_audif_use_dma_mode_set);

void xr_audif_dma_ap_lock(void)
{
	mutex_lock(&g_xr_audif.dev_info[AUDIF_AP].dma_lock);
}

void xr_audif_dma_ap_unlock(void)
{
	mutex_unlock(&g_xr_audif.dev_info[AUDIF_AP].dma_lock);
}

void xr_audif_dma_ar_lock(void)
{
	mutex_lock(&g_xr_audif.dev_info[AUDIF_AR].dma_lock);
}

void xr_audif_dma_ar_unlock(void)
{
	mutex_unlock(&g_xr_audif.dev_info[AUDIF_AR].dma_lock);
}

void xr_audif_data_type_fill(const struct stream_format *fmt,
			     struct audif_data_type *dt)
{
	if (!fmt || !dt)
		return;

	switch (fmt->samples) {
	case 8000:
		dt->sample_rate = AUDIF_RATE_8K;
		break;
	case 12000:
		dt->sample_rate = AUDIF_RATE_12K;
		break;
	case 16000:
		dt->sample_rate = AUDIF_RATE_16K;
		break;
	case 24000:
		dt->sample_rate = AUDIF_RATE_24K;
		break;
	case 32000:
		dt->sample_rate = AUDIF_RATE_32K;
		break;
	case 44100:
		dt->sample_rate = AUDIF_RATE_44K1;
		break;
	case 48000:
		dt->sample_rate = AUDIF_RATE_48K;
		break;
	default:
		AUD_LOG_INFO(AUD_COMM, "unsupported sample rate %u, fallback 48k",
			     fmt->samples);
		dt->sample_rate = AUDIF_RATE_48K;
		break;
	}

	switch (fmt->bit_width) {
	case 8:
		dt->format = AUDIF_FMT_8BIT;
		break;
	case 16:
		dt->format = AUDIF_FMT_16BIT;
		break;
	case 24:
		dt->format = AUDIF_FMT_24BIT;
		break;
	case 32:
		dt->format = AUDIF_FMT_32BIT;
		break;
	default:
		AUD_LOG_INFO(AUD_COMM, "unsupported bit_width %u, fallback 16b",
			     fmt->bit_width);
		dt->format = AUDIF_FMT_16BIT;
		break;
	}

	switch (fmt->channels) {
	case 1:
		dt->channels = 1;
		break;
	case 2:
		dt->channels = 2;
		break;
	default:
		AUD_LOG_INFO(AUD_COMM, "unsupported channels %u, fallback 2ch",
			     fmt->channels);
		dt->channels = 2;
		break;
	}
}

static u32 xr_audif_bytes_to_frames(u32 bytes, int fmt, int channels)
{
	u32 frame_bytes;

	if (channels <= 0 || (u32)channels > UINT_MAX / 4U)
		return 0;

	switch (fmt) {
	case AUDIF_FMT_16BIT:
		frame_bytes = (u32)channels * 2U;
		break;
	case AUDIF_FMT_24BIT:
		frame_bytes = (u32)channels * 3U;
		break;
	case AUDIF_FMT_32BIT:
		frame_bytes = (u32)channels * 4U;
		break;
	default:
		AUD_LOG_INFO(AUD_COMM, "unsupported format %d, assume 16-bit",
			     fmt);
		frame_bytes = (u32)channels * 2U;
		break;
	}

	if (frame_bytes == 0U)
		return 0;

	return bytes / frame_bytes;
}

static void xr_audif_ap_sample_extract(const u8 *src, size_t idx, int fmt,
				       int ch, u32 *out_l, u32 *out_r)
{
	u32 l = 0, r = 0;

	if (fmt == AUDIF_FMT_16BIT && ch == 1) {
		u16 s;

		memcpy(&s, src + idx * 2, sizeof(s));
		l = s;
		r = s;
	} else if (fmt == AUDIF_FMT_16BIT && ch == 2) {
		u16 sr, sl;

		memcpy(&sr, src + idx * 4, sizeof(sr));
		memcpy(&sl, src + idx * 4 + 2, sizeof(sl));
		l = sl;
		r = sr;
	} else if (fmt == AUDIF_FMT_24BIT && ch == 1) {
		l = src[idx * 3];
		r = src[idx * 3];
	} else if (fmt == AUDIF_FMT_24BIT && ch == 2) {
		l = src[idx * 6];
		r = src[idx * 6 + 3];
	} else if (fmt == AUDIF_FMT_32BIT && ch == 1) {
		memcpy(&l, src + idx * 4, sizeof(l));
		r = l;
	} else if (fmt == AUDIF_FMT_32BIT && ch == 2) {
		memcpy(&l, src + idx * 8, sizeof(l));
		memcpy(&r, src + idx * 8 + 4, sizeof(r));
	}

	*out_l = l;
	*out_r = r;
}

static u32 xr_audif_da3_sample_extract(const u8 *src, size_t idx, int fmt,
				       int ch)
{
	u32 val = 0;

	if (fmt == AUDIF_FMT_16BIT && ch == 1) {
		u16 s;

		memcpy(&s, src + idx * 2, sizeof(s));
		val = (u32)s << 16;
	} else if (fmt == AUDIF_FMT_16BIT && ch == 2) {
		u16 sl;

		memcpy(&sl, src + idx * 4 + 2, sizeof(sl));
		val = (u32)sl << 16;
	} else if (fmt == AUDIF_FMT_24BIT && ch == 1) {
		val = (u32)src[idx * 3] << 8;
	} else if (fmt == AUDIF_FMT_24BIT && ch == 2) {
		val = (u32)src[idx * 6] << 8;
	} else if (fmt == AUDIF_FMT_32BIT && ch == 1) {
		memcpy(&val, src + idx * 4, sizeof(val));
	} else if (fmt == AUDIF_FMT_32BIT && ch == 2) {
		memcpy(&val, src + idx * 8, sizeof(val));
	}

	return val;
}

static void xr_audif_ar_data_set_fmt(void *buf, u32 idx, u32 data_l, u32 data_r,
				     int fmt, int ch)
{
	u8 *dst = buf;

	if (!dst)
		return;

	if (fmt == AUDIF_FMT_16BIT && ch == 1) {
		u16 s = (u16)(data_l >> 8);

		memcpy(dst + (size_t)idx * 2, &s, sizeof(s));
	} else if (fmt == AUDIF_FMT_16BIT && ch == 2) {
		u32 packed = ((data_l << 8) & 0xffff0000U) |
			     ((data_r >> 8) & 0x0000ffffU);

		memcpy(dst + (size_t)idx * 4, &packed, sizeof(packed));
	} else if (fmt == AUDIF_FMT_24BIT && ch == 1) {
		dst[(size_t)idx * 3] = (u8)data_l;
	} else if (fmt == AUDIF_FMT_24BIT && ch == 2) {
		dst[(size_t)idx * 6] = (u8)data_l;
		dst[(size_t)idx * 6 + 3] = (u8)data_r;
	} else if (fmt == AUDIF_FMT_32BIT && ch == 1) {
		memcpy(dst + (size_t)idx * 4, &data_l, sizeof(data_l));
	} else if (fmt == AUDIF_FMT_32BIT && ch == 2) {
		memcpy(dst + (size_t)idx * 8, &data_l, sizeof(data_l));
		memcpy(dst + (size_t)idx * 8 + 4, &data_r, sizeof(data_r));
	} else {
		AUD_LOG_DBG(AUD_COMM, "unsupported ar fmt=%d ch=%d", fmt, ch);
	}
}

static u16 xr_audif_ar_frame_get_fmt(u32 bytes, int fmt, int ch)
{
	u32 frames = xr_audif_bytes_to_frames(bytes, fmt, ch);

	if (frames > U16_MAX)
		frames = U16_MAX;
	AUD_LOG_DBG_LIM(AUD_COMM, "ar frames=%u", frames);
	return (u16)frames;
}

static void xr_audif_irq_sync_on_reg_locked(struct xr_audif_dev_info *info)
{
	uint16_t dma_mode = xr_audif_use_dma_mode_get();

	if (info->irqno > 0) {
		if (dma_mode) {
			if (info->irq_enable) {
				disable_irq_nosync(info->irqno);
				info->irq_enable = 0;
			}
		} else {
			if (!info->irq_enable) {
				enable_irq(info->irqno);
				info->irq_enable = 1;
			}
		}
	}
}

static void xr_audif_irq_disable_on_unreg_locked(struct xr_audif_dev_info *info)
{
	/*
	 * Always disable an armed IRQ on unregister even if use_dma_mode was
	 * toggled 0 -> 1 between start() and stop().
	 */
	if (info->irqno > 0 && info->irq_enable) {
		disable_irq_nosync(info->irqno);
		info->irq_enable = 0;
	}
}

static void xr_audif_notify_cb(struct acore_stream *ac_strm, enum op_code op,
			       phys_addr_t phy_addr, uint32_t size)
{
	fk_acore_cb cb = READ_ONCE(ac_strm->cb);
	struct rsp_payload rsp;

	if (!cb)
		return;

	memset(&rsp, 0, sizeof(rsp));
	rsp.opCode = op;
	rsp.payload.buf_info.phy_addr = phy_addr;
	rsp.payload.buf_info.size = size;
	rsp.payload.buf_info.result = 0;

	cb(ac_strm->sess_id, ac_strm->priv, rsp);
}

static int xr_audif_buf_put_common(struct acore_stream *ac_strm,
				   struct buf_blk p_buf, int expected_dir,
				   struct mutex *lock,
				   enum xr_audif_chan chan)
{
	struct list_head staged;
	struct audif_buf_node *node, *tmp;
	u64 period_bits, period_bytes;
	u32 blk_cnt, i;
	u64 offset = 0;

	if (!ac_strm)
		return -EINVAL;

	if (ac_strm->strm_dir != expected_dir) {
		AUD_LOG_ERR_LIM(AUD_CORE, "invalid strm_dir=%d expected=%d",
				ac_strm->strm_dir, expected_dir);
		return -EINVAL;
	}

	if (ac_strm->fmt.channels == 0 || ac_strm->periods_size == 0 ||
	    ac_strm->fmt.bit_width == 0) {
		AUD_LOG_ERR_LIM(AUD_CORE, "zero stream format parameter");
		return -EINVAL;
	}

	if ((u64)ac_strm->fmt.channels > U64_MAX / ac_strm->periods_size)
		return -EINVAL;
	period_bits = (u64)ac_strm->fmt.channels * ac_strm->periods_size;
	if (period_bits > U64_MAX / ac_strm->fmt.bit_width)
		return -EINVAL;
	period_bits *= ac_strm->fmt.bit_width;
	period_bytes = period_bits >> 3;
	if (period_bytes == 0 || period_bytes > UINT_MAX) {
		AUD_LOG_ERR_LIM(AUD_CORE, "invalid period_bytes=%llu",
				(unsigned long long)period_bytes);
		return -EINVAL;
	}

	blk_cnt = p_buf.size / (u32)period_bytes;
	if (blk_cnt == 0)
		return 0;

	INIT_LIST_HEAD(&staged);
	for (i = 0; i < blk_cnt; i++) {
		node = kzalloc(sizeof(*node), GFP_KERNEL);
		if (!node) {
			AUD_LOG_ERR_LIM(AUD_CORE, "alloc buf node failed");
			list_for_each_entry_safe(node, tmp, &staged, list) {
				list_del(&node->list);
				kfree(node);
			}
			return -ENOMEM;
		}
		node->buf.vir_addr = p_buf.vir_addr ?
			(u8 *)p_buf.vir_addr + offset : NULL;
		node->buf.phy_addr = p_buf.phy_addr + (phys_addr_t)offset;
		node->buf.size = (u32)period_bytes;
		node->buf.result = 0;
		list_add_tail(&node->list, &staged);
		offset += period_bytes;
	}

	list_for_each_entry_safe(node, tmp, &staged, list) {
		int put_no;

		list_del(&node->list);
		if (xr_audif_use_dma_mode_get()) {
			if (chan == AUDIF_AP)
				xr_audif_ap_dma_data_set_len(node->buf.vir_addr,
							     node->buf.size);
			else if (chan == AUDIF_DA3)
				xr_audif_da3_dma_data_set_len(node->buf.vir_addr,
							      node->buf.size);
		}

		mutex_lock(lock);
		list_add_tail(&node->list, &ac_strm->strm_data_list);
		mutex_unlock(lock);

		put_no = atomic_inc_return(&ac_strm->put_block_no);
		if ((put_no % 50) == 1)
			AUD_LOG_DBG(AUD_CORE, "blk_cnt=%u size=%u put=%d",
				    blk_cnt, p_buf.size, put_no);
	}

	return 0;
}

static int xr_audif_flush_common(struct acore_stream *ac_strm,
				 struct mutex *lock)
{
	struct audif_buf_node *node, *tmp;

	if (!ac_strm)
		return -EINVAL;

	AUD_LOG_INFO(AUD_CORE, "enter");
	mutex_lock(lock);
	list_for_each_entry_safe(node, tmp, &ac_strm->strm_data_list, list) {
		AUD_LOG_DBG(AUD_CORE, "free node=%p size=%u", node,
			    node->buf.size);
		list_del(&node->list);
		kfree(node);
	}
	mutex_unlock(lock);
	AUD_LOG_DBG(AUD_CORE, "done");
	return 0;
}

static int xr_audif_dma_alloc_common(struct xr_audif_dev_info *info,
				     struct acore_stream *ac_strm,
				     u32 shift, bool set_mask64,
				     bool clear_xfer)
{
	struct audif_data_type dt = { 0 };
	struct device *dev;
	u64 period_bytes, total_bytes;
	uint16_t period_num;

	if (!ac_strm)
		return -EINVAL;

	xr_audif_data_type_fill(&ac_strm->fmt, &dt);

	if (!xr_audif_use_dma_mode_get()) {
		mutex_lock(&info->dma_lock);
		xr_audif_dt_store_locked(info, &dt);
		mutex_unlock(&info->dma_lock);
		AUD_LOG_INFO(AUD_COMM, "cpu mode active, skip dma alloc");
		return 0;
	}

	dev = READ_ONCE(g_xr_audif.dev);
	if (!dev) {
		mutex_lock(&info->dma_lock);
		xr_audif_dt_store_locked(info, &dt);
		mutex_unlock(&info->dma_lock);
		AUD_LOG_ERR(AUD_COMM, "audif device not probed");
		return -ENODEV;
	}

	if (ac_strm->periods_num == 0 || ac_strm->periods_num > U16_MAX) {
		AUD_LOG_ERR(AUD_COMM, "invalid dma periods_num=%u",
			    ac_strm->periods_num);
		return -EINVAL;
	}
	period_num = (uint16_t)ac_strm->periods_num;
	period_bytes = (u64)ac_strm->periods_size << shift;
	if (period_bytes == 0 || period_bytes > (u64)INT_MAX / period_num) {
		AUD_LOG_ERR(AUD_COMM, "invalid dma alloc geometry size=%u num=%u",
			    ac_strm->periods_size, ac_strm->periods_num);
		return -EINVAL;
	}
	total_bytes = period_bytes * period_num;

	mutex_lock(&info->dma_lock);
	xr_audif_dt_store_locked(info, &dt);
	dev = READ_ONCE(g_xr_audif.dev);
	if (!dev) {
		mutex_unlock(&info->dma_lock);
		AUD_LOG_ERR(AUD_COMM, "audif device removed");
		return -ENODEV;
	}
	if (info->dma_vir) {
		u64 old_bytes = info->period_bytes * info->period_num;

		dma_free_coherent(dev, (size_t)old_bytes,
				  info->dma_vir, info->dma_phy);
		info->dma_vir = NULL;
		info->dma_phy = 0;
		info->dma_active = false;
		info->period_num = 0;
		info->period_bytes = 0;
	}

	atomic_set(&info->wr_cnt, 0);
	atomic_set(&info->rd_cnt, 0);
	if (clear_xfer)
		info->xfer_cnt = 0;

	if (set_mask64) {
		AUD_LOG_INFO(AUD_COMM, "ar period_bytes=%llu",
			     (unsigned long long)period_bytes);
		if (dma_set_mask_and_coherent(dev, DMA_BIT_MASK(64))) {
			AUD_LOG_ERR(AUD_COMM, "dma_set_mask_and_coherent failed");
			mutex_unlock(&info->dma_lock);
			return -1;
		}
	}

	info->dma_vir = dma_alloc_coherent(dev, (size_t)total_bytes,
					   &info->dma_phy, GFP_KERNEL);
	if (!info->dma_vir) {
		AUD_LOG_ERR(AUD_COMM, "dma_alloc_coherent failed");
		mutex_unlock(&info->dma_lock);
		return -1;
	}

	info->dma_active = true;
	info->period_num = period_num;
	info->period_bytes = period_bytes;
	AUD_LOG_INFO(AUD_COMM, "dma phy=%pad vir=%p", &info->dma_phy,
		     info->dma_vir);
	mutex_unlock(&info->dma_lock);
	return 0;
}

static void xr_audif_dma_free_unlocked(struct xr_audif_dev_info *info)
{
	struct device *dev = READ_ONCE(g_xr_audif.dev);

	if (!info->dma_vir) {
		info->dma_active = false;
		info->period_num = 0;
		info->period_bytes = 0;
		if (!xr_audif_use_dma_mode_get())
			AUD_LOG_INFO(AUD_COMM, "cpu mode active, nothing to free");
		return;
	}

	if (dev) {
		size_t total = (size_t)(info->period_bytes * info->period_num);

		dma_free_coherent(dev, total, info->dma_vir, info->dma_phy);
	}
	info->dma_vir = NULL;
	info->dma_phy = 0;
	info->dma_active = false;
	info->period_num = 0;
	info->period_bytes = 0;
}

/* ---------------- AP channel (playback, stereo 2x4B DMA) ---------------- */

int xr_audif_ap_dma_alloc(struct acore_stream *ac_strm)
{
	return xr_audif_dma_alloc_common(&g_xr_audif.dev_info[AUDIF_AP],
					 ac_strm, 3, false, true);
}
EXPORT_SYMBOL(xr_audif_ap_dma_alloc);

void xr_audif_ap_dma_free(void)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AP];

	mutex_lock(&info->dma_lock);
	xr_audif_dma_free_unlocked(info);
	mutex_unlock(&info->dma_lock);
}
EXPORT_SYMBOL(xr_audif_ap_dma_free);

void xr_audif_ap_register(audif_data_cb cb, void *strm)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AP];

	mutex_lock(&info->lock);
	WRITE_ONCE(info->strm, strm);
	WRITE_ONCE(info->cb, cb);
	xr_audif_irq_sync_on_reg_locked(info);
	mutex_unlock(&info->lock);
}

int xr_audif_ap_unregister(void)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AP];

	mutex_lock(&info->lock);
	WRITE_ONCE(info->cb, NULL);
	WRITE_ONCE(info->strm, NULL);
	xr_audif_irq_disable_on_unreg_locked(info);
	mutex_unlock(&info->lock);
	return 0;
}

int xr_audif_ap_buf_put(struct acore_stream *ac_strm, struct buf_blk p_buf)
{
	if (!ac_strm)
		return -EINVAL;
	return xr_audif_buf_put_common(ac_strm, p_buf, XR_AUDIF_DIR_PLAYBACK,
				       &ac_strm->play_lock, AUDIF_AP);
}
EXPORT_SYMBOL(xr_audif_ap_buf_put);

int xr_audif_ap_data_flush(struct acore_stream *ac_strm)
{
	if (!ac_strm)
		return -EINVAL;
	return xr_audif_flush_common(ac_strm, &ac_strm->play_lock);
}

static int xr_audif_ap_dma_data_set_len(void *buf, size_t max_bytes)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AP];
	u32 wr, rd;
	size_t period_frames, copy_frames, i;
	int fmt, ch;
	u32 *dst_l, *dst_r;
	bool under;

	if (!buf)
		return 0;

	mutex_lock(&info->dma_lock);
	if (!info->dma_vir || info->period_num == 0 ||
	    info->period_bytes < 8ULL) {
		mutex_unlock(&info->dma_lock);
		return 0;
	}

	wr = (u32)atomic_read(&info->wr_cnt);
	rd = (u32)atomic_read(&info->rd_cnt);
	under = ((int)wr < (int)rd);
	fmt = READ_ONCE(info->dt.format);
	ch = READ_ONCE(info->dt.channels);

	period_frames = (size_t)((info->period_bytes >> 3) & 0xffffffffULL);
	copy_frames = period_frames;
	if (max_bytes != SIZE_MAX) {
		u32 cap = (max_bytes > UINT_MAX) ? UINT_MAX : (u32)max_bytes;
		size_t avail = xr_audif_bytes_to_frames(cap, fmt, ch);

		if (copy_frames > avail)
			copy_frames = avail;
	}
	if (period_frames > 0) {
		u32 slot = wr % info->period_num;
		u8 *base = (u8 *)info->dma_vir +
			   (size_t)(info->period_bytes * slot);

		dst_l = (u32 *)base;
		dst_r = (u32 *)(base + (size_t)(info->period_bytes >> 1));
		for (i = 0; i < copy_frames; i++) {
			u32 l, r;

			xr_audif_ap_sample_extract(buf, i, fmt, ch, &l, &r);
			dst_l[i] = l;
			dst_r[i] = r;
		}
		for (; i < period_frames; i++) {
			dst_l[i] = 0;
			dst_r[i] = 0;
		}
	}
	atomic_inc(&info->wr_cnt);
	mutex_unlock(&info->dma_lock);

	if (under)
		AUD_LOG_ERR_LIM(AUD_COMM, "ap dma wr_cnt < rd_cnt");
	AUD_LOG_DBG_LIM(AUD_COMM, "ap dma wr_cnt=%u", wr);
	return 0;
}

int xr_audif_ap_dma_data_set(void *buf)
{
	return xr_audif_ap_dma_data_set_len(buf, SIZE_MAX);
}

static void xr_audif_ap_cpu_write_frames(void *buf, size_t frames,
					 int fmt, int ch)
{
	size_t i;

	if (!buf || frames == 0)
		return;

	for (i = 0; i < frames; i++) {
		u32 l, r;

		if (audif_ap_fifo_full())
			udelay(5);
		xr_audif_ap_sample_extract(buf, i, fmt, ch, &l, &r);
		audif_ap_fifo_write(l, r);
	}
}

int xr_audif_ap_cpu_write_data(void *buf, phys_addr_t pa, size_t frames)
{
	struct audif_data_type *dt = &g_xr_audif.dev_info[AUDIF_AP].dt;
	int fmt = READ_ONCE(dt->format);
	int ch = READ_ONCE(dt->channels);

	(void)pa;
	xr_audif_ap_cpu_write_frames(buf, frames, fmt, ch);
	return 0;
}

void xr_audif_ap_cpu_trigger(void *priv)
{
	struct acore_stream *ac_strm = priv;
	struct audif_buf_node *node;
	phys_addr_t phy;
	uint32_t sz;
	u32 frames;

	if (!ac_strm) {
		AUD_LOG_INFO(AUD_CORE, "ac_strm is NULL");
		return;
	}

	if (READ_ONCE(ac_strm->state) != XR_AUDIF_STATE_RUN) {
		AUD_LOG_INFO(AUD_CORE, "stream state=%d not running",
			     READ_ONCE(ac_strm->state));
		udelay(1000);
		return;
	}

	mutex_lock(&ac_strm->play_lock);
	if (list_empty(&ac_strm->strm_data_list)) {
		AUD_LOG_INFO(AUD_CORE, "ap data list empty");
		mutex_unlock(&ac_strm->play_lock);
		usleep_range(1000, 2000);
		return;
	}

	node = list_first_entry(&ac_strm->strm_data_list,
				struct audif_buf_node, list);
	ac_strm->cur_buf.phy_addr = node->buf.phy_addr;
	ac_strm->cur_buf.vir_addr = node->buf.vir_addr;
	ac_strm->cur_buf.size = node->buf.size;
	ac_strm->cur_buf.result = 0;
	list_del(&node->list);
	kfree(node);

	{
		int fmt = READ_ONCE(g_xr_audif.dev_info[AUDIF_AP].dt.format);
		int ch = READ_ONCE(g_xr_audif.dev_info[AUDIF_AP].dt.channels);

		sz = ac_strm->cur_buf.size;
		phy = ac_strm->cur_buf.phy_addr;
		frames = xr_audif_bytes_to_frames(sz, fmt, ch);
		xr_audif_ap_cpu_write_frames(ac_strm->cur_buf.vir_addr, frames,
					     fmt, ch);
	}
	mutex_unlock(&ac_strm->play_lock);

	if (sz != 0) {
		atomic_inc(&ac_strm->rel_block_no);
		xr_audif_notify_cb(ac_strm, OP_PLAYBACK_COPY, phy, sz);
	}
}

void xr_audif_ap_dma_handle(void *priv)
{
	struct acore_stream *ac_strm = priv;
	struct audif_buf_node *node;
	phys_addr_t phy;
	uint32_t sz;

	if (!ac_strm) {
		AUD_LOG_INFO(AUD_CORE, "ac_strm is NULL");
		return;
	}

	if (READ_ONCE(ac_strm->state) != XR_AUDIF_STATE_RUN) {
		AUD_LOG_INFO(AUD_CORE, "stream state=%d not running",
			     READ_ONCE(ac_strm->state));
		udelay(1000);
		return;
	}

	mutex_lock(&ac_strm->play_lock);
	if (list_empty(&ac_strm->strm_data_list)) {
		AUD_LOG_INFO_LIM(AUD_CORE, "ap dma data list empty");
		mutex_unlock(&ac_strm->play_lock);
		usleep_range(1000, 2000);
		return;
	}

	node = list_first_entry(&ac_strm->strm_data_list,
				struct audif_buf_node, list);
	ac_strm->cur_buf.phy_addr = node->buf.phy_addr;
	ac_strm->cur_buf.vir_addr = node->buf.vir_addr;
	ac_strm->cur_buf.size = node->buf.size;
	ac_strm->cur_buf.result = 0;
	phy = node->buf.phy_addr;
	sz = node->buf.size;
	list_del(&node->list);
	kfree(node);
	mutex_unlock(&ac_strm->play_lock);

	atomic_inc(&ac_strm->rel_block_no);
	xr_audif_notify_cb(ac_strm, OP_PLAYBACK_COPY, phy, sz);
}

void xr_audif_ap_fifo_workqueue(struct work_struct *work)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AP];
	audif_data_cb cb;
	void *strm;

	(void)work;
	mutex_lock(&info->lock);
	cb = info->cb;
	strm = info->strm;
	mutex_unlock(&info->lock);
	if (!cb)
		return;
	cb(strm);
	mutex_lock(&info->lock);
	if (!xr_audif_use_dma_mode_get() && info->cb)
		audif_aempty_ap_mask_enable(true);
	mutex_unlock(&info->lock);
}

irqreturn_t xr_audif_ap_handler(int irq, void *dev_id)
{
	(void)irq;
	(void)dev_id;
	audif_aempty_ap_mask_enable(false);
	schedule_work(&g_xr_audif.dev_info[AUDIF_AP].work);
	return IRQ_HANDLED;
}

/* ---------------- AR channel (capture, stereo 2x4B DMA) ---------------- */

int xr_audif_ar_dma_alloc(struct acore_stream *ac_strm)
{
	return xr_audif_dma_alloc_common(&g_xr_audif.dev_info[AUDIF_AR],
					 ac_strm, 3, true, true);
}
EXPORT_SYMBOL(xr_audif_ar_dma_alloc);

void xr_audif_ar_dma_free(void)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AR];

	mutex_lock(&info->dma_lock);
	xr_audif_dma_free_unlocked(info);
	mutex_unlock(&info->dma_lock);
}
EXPORT_SYMBOL(xr_audif_ar_dma_free);

void xr_audif_ar_register(audif_data_cb cb, void *strm)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AR];

	mutex_lock(&info->lock);
	WRITE_ONCE(info->strm, strm);
	WRITE_ONCE(info->cb, cb);
	xr_audif_irq_sync_on_reg_locked(info);
	mutex_unlock(&info->lock);
}

int xr_audif_ar_unregister(void)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AR];

	mutex_lock(&info->lock);
	WRITE_ONCE(info->cb, NULL);
	WRITE_ONCE(info->strm, NULL);
	xr_audif_irq_disable_on_unreg_locked(info);
	mutex_unlock(&info->lock);
	return 0;
}

int xr_audif_ar_buf_put(struct acore_stream *ac_strm, struct buf_blk p_buf)
{
	if (!ac_strm)
		return -EINVAL;
	return xr_audif_buf_put_common(ac_strm, p_buf, XR_AUDIF_DIR_CAPTURE,
				       &ac_strm->cap_lock, AUDIF_AR);
}
EXPORT_SYMBOL(xr_audif_ar_buf_put);

int xr_audif_ar_data_flush(struct acore_stream *ac_strm)
{
	if (!ac_strm)
		return -EINVAL;
	return xr_audif_flush_common(ac_strm, &ac_strm->cap_lock);
}

int xr_audif_ar_dma_data_set(void *buf, phys_addr_t pa, size_t bytes)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AR];
	u32 cap, frames, max_frames, i;
	u32 wr, rd;
	int fmt, ch;
	bool empty_ring;

	(void)pa;
	if (!buf)
		return 0;

	cap = (bytes > UINT_MAX) ? UINT_MAX : (u32)bytes;

	mutex_lock(&info->dma_lock);
	if (!info->dma_vir || info->period_num == 0 ||
	    info->period_bytes < 8ULL) {
		mutex_unlock(&info->dma_lock);
		return 0;
	}

	fmt = READ_ONCE(info->dt.format);
	ch = READ_ONCE(info->dt.channels);
	frames = xr_audif_ar_frame_get_fmt(cap, fmt, ch);
	wr = (u32)atomic_read(&info->wr_cnt);
	rd = (u32)atomic_read(&info->rd_cnt);
	empty_ring = ((int)rd >= (int)wr);

	max_frames = (u32)min_t(u64, info->period_bytes >> 3, (u64)U16_MAX);
	if (frames > max_frames)
		frames = max_frames;

	if (frames > 0) {
		u32 slot = rd % info->period_num;
		const u8 *base = (const u8 *)info->dma_vir +
				 (size_t)(info->period_bytes * slot);
		const u32 *src_l = (const u32 *)base;
		const u32 *src_r = (const u32 *)(base +
						 (size_t)(info->period_bytes >> 1));

		for (i = 0; i < frames; i++)
			xr_audif_ar_data_set_fmt(buf, i, src_l[i], src_r[i],
						 fmt, ch);
		atomic_inc(&info->rd_cnt);
	}
	mutex_unlock(&info->dma_lock);

	if (empty_ring)
		AUD_LOG_ERR(AUD_COMM, "ar dma rd_cnt >= wr_cnt");
	AUD_LOG_DBG_LIM(AUD_COMM, "ar dma rd_cnt=%u", rd);
	return (int)frames;
}

int xr_audif_ar_cpu_read_data(void *buf, phys_addr_t pa, size_t bytes)
{
	struct audif_data_type *dt = &g_xr_audif.dev_info[AUDIF_AR].dt;
	int fmt = READ_ONCE(dt->format);
	int ch = READ_ONCE(dt->channels);
	u32 cap = (bytes > UINT_MAX) ? UINT_MAX : (u32)bytes;
	u16 req_frames, avail, count, i;

	(void)pa;
	if (!buf)
		return 0;

	req_frames = xr_audif_ar_frame_get_fmt(cap, fmt, ch);
	avail = audif_fifo_status_ar_l_get();
	count = (req_frames < avail) ? req_frames : avail;

	for (i = 0; i < count; i++) {
		u32 l = 0, r = 0;

		audif_ar_fifo_read(&l, &r);
		xr_audif_ar_data_set_fmt(buf, i, l, r, fmt, ch);
	}
	return (int)count;
}

void xr_audif_ar_cpu_trigger(void *priv)
{
	struct acore_stream *ac_strm = priv;
	struct audif_buf_node *node;
	phys_addr_t phy;
	u32 count;

	if (!ac_strm) {
		AUD_LOG_INFO(AUD_CORE, "ac_strm is NULL");
		return;
	}

	mutex_lock(&ac_strm->cap_lock);
	if (list_empty(&ac_strm->strm_data_list)) {
		AUD_LOG_INFO_LIM(AUD_CORE, "ar data list empty %d", 0);
		mutex_unlock(&ac_strm->cap_lock);
		usleep_range(1000, 2000);
		return;
	}

	node = list_first_entry(&ac_strm->strm_data_list,
				struct audif_buf_node, list);
	count = (u32)xr_audif_ar_cpu_read_data(node->buf.vir_addr,
					       node->buf.phy_addr,
					       node->buf.size);
	if (count == 0) {
		/*
		 * Cleanroom fix: preserve node->buf.size when keeping node
		 * queued for retry (stock zeroed size, causing permanent
		 * capture stall on an empty FIFO / spurious IRQ).
		 */
		mutex_unlock(&ac_strm->cap_lock);
		AUD_LOG_DBG_LIM(AUD_CORE, "ar cpu read count=%u", 0U);
		return;
	}

	phy = node->buf.phy_addr;
	node->buf.size = count;
	list_del(&node->list);
	AUD_LOG_DBG_LIM(AUD_CORE, "ar dequeue node=%p", node);
	kfree(node);
	ac_strm->total_len += (int)count;
	mutex_unlock(&ac_strm->cap_lock);

	xr_audif_notify_cb(ac_strm, OP_CAPTURE_COPY, phy, count);
	atomic_inc(&ac_strm->rel_block_no);
}

void xr_audif_ar_dma_handle(void *priv)
{
	struct acore_stream *ac_strm = priv;
	struct audif_buf_node *node;
	phys_addr_t phy;
	u32 count;

	if (!ac_strm) {
		AUD_LOG_INFO(AUD_CORE, "ac_strm is NULL");
		return;
	}

	mutex_lock(&ac_strm->cap_lock);
	if (list_empty(&ac_strm->strm_data_list)) {
		AUD_LOG_INFO_LIM(AUD_CORE, "ar dma data list empty %d", 0);
		mutex_unlock(&ac_strm->cap_lock);
		usleep_range(1000, 2000);
		return;
	}

	node = list_first_entry(&ac_strm->strm_data_list,
				struct audif_buf_node, list);
	count = (u32)xr_audif_ar_dma_data_set(node->buf.vir_addr,
					      node->buf.phy_addr,
					      node->buf.size);
	if (count == 0) {
		/* Preserve node->buf.size for retry (avoid permanent stall). */
		mutex_unlock(&ac_strm->cap_lock);
		AUD_LOG_DBG_LIM(AUD_CORE, "ar dma read count=%u", 0U);
		return;
	}

	phy = node->buf.phy_addr;
	node->buf.size = count;
	list_del(&node->list);
	AUD_LOG_DBG_LIM(AUD_CORE, "ar dma dequeue node=%p", node);
	kfree(node);
	ac_strm->total_len += (int)count;
	mutex_unlock(&ac_strm->cap_lock);

	xr_audif_notify_cb(ac_strm, OP_CAPTURE_COPY, phy, count);
	atomic_inc(&ac_strm->rel_block_no);
}

void xr_audif_ar_fifo_workqueue(struct work_struct *work)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AR];
	audif_data_cb cb;
	void *strm;

	(void)work;
	mutex_lock(&info->lock);
	cb = info->cb;
	strm = info->strm;
	mutex_unlock(&info->lock);
	if (!cb)
		return;
	cb(strm);
	mutex_lock(&info->lock);
	if (!xr_audif_use_dma_mode_get() && info->cb)
		audif_afull_ar_mask_enable(true);
	mutex_unlock(&info->lock);
}

irqreturn_t xr_audif_ar_handler(int irq, void *dev_id)
{
	(void)irq;
	(void)dev_id;
	audif_afull_ar_mask_enable(false);
	schedule_work(&g_xr_audif.dev_info[AUDIF_AR].work);
	return IRQ_HANDLED;
}

/* ---------------- DA3 channel (playback, mono 4B DMA) ---------------- */

int xr_audif_da3_dma_alloc(struct acore_stream *ac_strm)
{
	return xr_audif_dma_alloc_common(&g_xr_audif.dev_info[AUDIF_DA3],
					 ac_strm, 2, false, false);
}
EXPORT_SYMBOL(xr_audif_da3_dma_alloc);

void xr_audif_da3_dma_free(void)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_DA3];

	mutex_lock(&info->dma_lock);
	xr_audif_dma_free_unlocked(info);
	mutex_unlock(&info->dma_lock);
}
EXPORT_SYMBOL(xr_audif_da3_dma_free);

int xr_audif_da3_register(audif_data_cb cb, void *strm)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_DA3];

	AUD_LOG_INFO(AUD_COMM, "enter");
	if (!cb) {
		AUD_LOG_ERR(AUD_COMM, "cb is NULL");
		return -EINVAL;
	}
	mutex_lock(&info->lock);
	WRITE_ONCE(info->strm, strm);
	WRITE_ONCE(info->cb, cb);
	xr_audif_irq_sync_on_reg_locked(info);
	mutex_unlock(&info->lock);
	return 0;
}

int xr_audif_da3_unregister(void)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_DA3];

	AUD_LOG_INFO(AUD_COMM, "enter");
	mutex_lock(&info->lock);
	WRITE_ONCE(info->cb, NULL);
	WRITE_ONCE(info->strm, NULL);
	xr_audif_irq_disable_on_unreg_locked(info);
	mutex_unlock(&info->lock);
	return 0;
}

int xr_audif_da3_buf_put(struct acore_stream *ac_strm, struct buf_blk p_buf)
{
	if (!ac_strm)
		return -EINVAL;
	return xr_audif_buf_put_common(ac_strm, p_buf, XR_AUDIF_DIR_PLAYBACK,
				       &ac_strm->play_lock, AUDIF_DA3);
}
EXPORT_SYMBOL(xr_audif_da3_buf_put);

int xr_audif_da3_data_flush(struct acore_stream *ac_strm)
{
	if (!ac_strm)
		return -EINVAL;
	return xr_audif_flush_common(ac_strm, &ac_strm->play_lock);
}

static int xr_audif_da3_dma_data_set_len(void *buf, size_t max_bytes)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_DA3];
	u32 wr, rd;
	size_t period_frames, copy_frames, i;
	int fmt, ch;
	bool under;

	if (!buf)
		return 0;

	mutex_lock(&info->dma_lock);
	if (!info->dma_vir || info->period_num == 0 ||
	    info->period_bytes < 4ULL) {
		mutex_unlock(&info->dma_lock);
		return 0;
	}

	wr = (u32)atomic_read(&info->wr_cnt);
	rd = (u32)atomic_read(&info->rd_cnt);
	under = ((int)wr < (int)rd);
	fmt = READ_ONCE(info->dt.format);
	ch = READ_ONCE(info->dt.channels);

	period_frames = (size_t)((info->period_bytes >> 2) & 0xffffffffULL);
	copy_frames = period_frames;
	if (max_bytes != SIZE_MAX) {
		u32 cap = (max_bytes > UINT_MAX) ? UINT_MAX : (u32)max_bytes;
		size_t avail = xr_audif_bytes_to_frames(cap, fmt, ch);

		if (copy_frames > avail)
			copy_frames = avail;
	}
	if (period_frames > 0) {
		u32 slot = wr % info->period_num;
		u32 *dst = (u32 *)((u8 *)info->dma_vir +
				   (size_t)(info->period_bytes * slot));

		for (i = 0; i < copy_frames; i++)
			dst[i] = xr_audif_da3_sample_extract(buf, i, fmt, ch);
		for (; i < period_frames; i++)
			dst[i] = 0;
	}
	atomic_inc(&info->wr_cnt);
	mutex_unlock(&info->dma_lock);

	if (under)
		AUD_LOG_INFO_LIM(AUD_COMM, "da3 dma wr_cnt < rd_cnt");
	AUD_LOG_DBG_LIM(AUD_COMM, "da3 dma wr_cnt=%u", wr);
	return 0;
}

int xr_audif_da3_dma_data_set(void *buf)
{
	return xr_audif_da3_dma_data_set_len(buf, SIZE_MAX);
}

static void xr_audif_da3_cpu_write_frames(void *buf, size_t frames,
					  int fmt, int ch)
{
	size_t i;

	if (!buf || frames == 0)
		return;

	for (i = 0; i < frames; i++) {
		u32 val;

		if (audif_da3_fifo_full())
			udelay(5);
		val = xr_audif_da3_sample_extract(buf, i, fmt, ch);
		audif_da3_fifo_write(val);
	}
}

int xr_audif_da3_cpu_write_data(void *buf, phys_addr_t pa, size_t frames)
{
	struct audif_data_type *dt = &g_xr_audif.dev_info[AUDIF_DA3].dt;
	int fmt = READ_ONCE(dt->format);
	int ch = READ_ONCE(dt->channels);

	(void)pa;
	AUD_LOG_DBG(AUD_COMM, "enter");
	xr_audif_da3_cpu_write_frames(buf, frames, fmt, ch);
	return 0;
}

void xr_audif_da3_cpu_trigger(void *priv)
{
	struct acore_stream *ac_strm = priv;
	struct audif_buf_node *node;
	phys_addr_t phy;
	uint32_t sz;
	u32 frames;

	if (!ac_strm) {
		AUD_LOG_INFO(AUD_CORE, "ac_strm is NULL");
		return;
	}

	if (READ_ONCE(ac_strm->state) != XR_AUDIF_STATE_RUN) {
		AUD_LOG_INFO(AUD_CORE, "stream state=%d not running",
			     READ_ONCE(ac_strm->state));
		udelay(1000);
		return;
	}

	mutex_lock(&ac_strm->play_lock);
	if (list_empty(&ac_strm->strm_data_list)) {
		AUD_LOG_INFO(AUD_CORE, "da3 data list empty");
		mutex_unlock(&ac_strm->play_lock);
		usleep_range(1000, 2000);
		return;
	}

	node = list_first_entry(&ac_strm->strm_data_list,
				struct audif_buf_node, list);
	ac_strm->cur_buf.phy_addr = node->buf.phy_addr;
	ac_strm->cur_buf.vir_addr = node->buf.vir_addr;
	ac_strm->cur_buf.size = node->buf.size;
	ac_strm->cur_buf.result = 0;
	list_del(&node->list);
	kfree(node);

	{
		int fmt = READ_ONCE(g_xr_audif.dev_info[AUDIF_DA3].dt.format);
		int ch = READ_ONCE(g_xr_audif.dev_info[AUDIF_DA3].dt.channels);

		sz = ac_strm->cur_buf.size;
		phy = ac_strm->cur_buf.phy_addr;
		frames = xr_audif_bytes_to_frames(sz, fmt, ch);
		xr_audif_da3_cpu_write_frames(ac_strm->cur_buf.vir_addr, frames,
					      fmt, ch);
	}
	mutex_unlock(&ac_strm->play_lock);

	if (sz != 0) {
		atomic_inc(&ac_strm->rel_block_no);
		xr_audif_notify_cb(ac_strm, OP_PLAYBACK_COPY, phy, sz);
	}
}

void xr_audif_da3_dma_handle(void *priv)
{
	struct acore_stream *ac_strm = priv;
	struct audif_buf_node *node;
	phys_addr_t phy;
	uint32_t sz;

	if (!ac_strm) {
		AUD_LOG_INFO(AUD_CORE, "ac_strm is NULL");
		return;
	}

	if (READ_ONCE(ac_strm->state) != XR_AUDIF_STATE_RUN) {
		AUD_LOG_INFO(AUD_CORE, "stream state=%d not running",
			     READ_ONCE(ac_strm->state));
		udelay(1000);
		return;
	}

	mutex_lock(&ac_strm->play_lock);
	if (list_empty(&ac_strm->strm_data_list)) {
		AUD_LOG_INFO_LIM(AUD_CORE, "da3 dma data list empty");
		mutex_unlock(&ac_strm->play_lock);
		usleep_range(1000, 2000);
		return;
	}

	node = list_first_entry(&ac_strm->strm_data_list,
				struct audif_buf_node, list);
	/*
	 * Cleanroom fix: stock OS4.0.5.0 (0x3504) omitted updating cur_buf
	 * before freeing node, causing stale phy_addr/size to be reported.
	 */
	ac_strm->cur_buf.phy_addr = node->buf.phy_addr;
	ac_strm->cur_buf.vir_addr = node->buf.vir_addr;
	ac_strm->cur_buf.size = node->buf.size;
	ac_strm->cur_buf.result = 0;
	phy = node->buf.phy_addr;
	sz = node->buf.size;
	list_del(&node->list);
	kfree(node);
	mutex_unlock(&ac_strm->play_lock);

	atomic_inc(&ac_strm->rel_block_no);
	xr_audif_notify_cb(ac_strm, OP_PLAYBACK_COPY, phy, sz);
}

void xr_audif_da3_fifo_workqueue(struct work_struct *work)
{
	struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_DA3];
	audif_data_cb cb;
	void *strm;

	(void)work;
	mutex_lock(&info->lock);
	cb = info->cb;
	strm = info->strm;
	mutex_unlock(&info->lock);
	if (!cb)
		return;
	cb(strm);
	mutex_lock(&info->lock);
	if (!xr_audif_use_dma_mode_get() && info->cb)
		audif_aempty_da3_mask_enable(true);
	mutex_unlock(&info->lock);
}

irqreturn_t xr_audif_da3_handler(int irq, void *dev_id)
{
	(void)irq;
	(void)dev_id;
	audif_aempty_da3_mask_enable(false);
	schedule_work(&g_xr_audif.dev_info[AUDIF_DA3].work);
	return IRQ_HANDLED;
}

/* ---------------- Lifecycle API (open/close/start/stop) ---------------- */

int xr_audif_clk_status_read(void)
{
	if (!g_xr_audif.audsys_poweroff_state || !g_xr_audif.audif_clk_state)
		return 0;

	return audif_clk_status_read(g_xr_audif.audsys_poweroff_state,
				     g_xr_audif.audif_clk_state);
}

int xr_audif_open(struct acore_stream *ac_strm)
{
	if (!ac_strm)
		return -EINVAL;

	AUD_LOG_INFO(AUD_CORE, "enter");
	INIT_LIST_HEAD(&ac_strm->strm_data_list);
	ac_strm->cur_buf.vir_addr = NULL;
	ac_strm->cur_buf.phy_addr = (phys_addr_t)0xffffffffU;
	ac_strm->cur_buf.size = 0;
	return 0;
}
EXPORT_SYMBOL(xr_audif_open);

int xr_audif_close(struct acore_stream *ac_strm)
{
	struct xr_audif_dev_info *info;
	bool should_drain;

	AUD_LOG_INFO(AUD_CORE, "enter");
	if (!ac_strm)
		return 0;

	switch (ac_strm->adsp_sc_t) {
	case XR_AUDIF_SCENE_AR:
		info = &g_xr_audif.dev_info[AUDIF_AR];
		break;
	case XR_AUDIF_SCENE_AP:
		info = &g_xr_audif.dev_info[AUDIF_AP];
		break;
	case XR_AUDIF_SCENE_DA3:
		info = &g_xr_audif.dev_info[AUDIF_DA3];
		break;
	default:
		return 0;
	}

	/*
	 * Unregister if caller closed without stop(), and drain any in-flight
	 * work before ac_strm is freed. Executed here rather than in
	 * xr_audif_stop() to avoid ABBA deadlock with ALSA nonatomic stream
	 * mutex inside snd_pcm_period_elapsed().
	 */
	mutex_lock(&info->lock);
	if (info->strm == ac_strm) {
		WRITE_ONCE(info->cb, NULL);
		WRITE_ONCE(info->strm, NULL);
		xr_audif_irq_disable_on_unreg_locked(info);
	}
	should_drain = (info->cb == NULL);
	mutex_unlock(&info->lock);

	if (should_drain)
		cancel_work_sync(&info->work);

	return 0;
}
EXPORT_SYMBOL(xr_audif_close);

void xr_audif_start(struct acore_stream *ac_strm)
{
	struct audif_data_type dt = { 0 };
	uint16_t dma_mode;
	u16 wm;

	if (!ac_strm) {
		AUD_LOG_ERR(AUD_CORE, "ac_strm is NULL");
		return;
	}

	dma_mode = xr_audif_use_dma_mode_get();
	if (dma_mode >= 2U) {
		/* Cleanroom fix: avoid stock OOB function-table brk #0x5512 */
		AUD_LOG_ERR(AUD_CORE, "invalid use_dma_mode=%u", dma_mode);
		return;
	}

	if (xr_audif_clk_status_read()) {
		AUD_LOG_INFO(AUD_CORE, "audif clock not ready");
		return;
	}

	AUD_LOG_INFO(AUD_CORE, "enter");
	xr_audif_data_type_fill(&ac_strm->fmt, &dt);

	switch (ac_strm->adsp_sc_t) {
	case XR_AUDIF_SCENE_AR:
		mutex_lock(&g_xr_audif.dev_info[AUDIF_AR].dma_lock);
		xr_audif_dt_store_locked(&g_xr_audif.dev_info[AUDIF_AR], &dt);
		mutex_unlock(&g_xr_audif.dev_info[AUDIF_AR].dma_lock);
		audif_ar_format_config(&dt);
		xr_audif_ar_register(g_ar_callbacks[dma_mode], ac_strm);
		if (ac_strm->periods_size >= 1U &&
		    ac_strm->periods_size <= AUDIF_MAX_AR_WM_EXACT)
			wm = (u16)ac_strm->periods_size;
		else
			wm = AUDIF_DEFAULT_AR_WM;
		audif_fifo_full_watermark_ar_set(wm);
		audif_ad_fifo_enable_ar(true);
		if (dma_mode) {
			audif_enable_dma();
			xr_audif_ar_dma_start(0);
		} else {
			audif_afull_ar_mask_enable(true);
		}
		break;

	case XR_AUDIF_SCENE_AP:
		mutex_lock(&g_xr_audif.dev_info[AUDIF_AP].dma_lock);
		xr_audif_dt_store_locked(&g_xr_audif.dev_info[AUDIF_AP], &dt);
		mutex_unlock(&g_xr_audif.dev_info[AUDIF_AP].dma_lock);
		audif_ap_format_config(&dt);
		xr_audif_ap_register(g_ap_callbacks[dma_mode], ac_strm);
		wm = (u16)(((u64)ac_strm->fmt.samples *
			    xr_audif_ap_fifo_empty_ms_get()) / 1000ULL);
		AUD_LOG_INFO(AUD_CORE, "ap empty watermark=%u", wm);
		audif_fifo_empty_watermark_ap_set(wm);
		if (dma_mode) {
			audif_enable_dma();
			xr_audif_ap_dma_start(0);
		} else {
			audif_aempty_ap_mask_enable(true);
		}
		break;

	case XR_AUDIF_SCENE_DA3:
		mutex_lock(&g_xr_audif.dev_info[AUDIF_DA3].dma_lock);
		xr_audif_dt_store_locked(&g_xr_audif.dev_info[AUDIF_DA3], &dt);
		mutex_unlock(&g_xr_audif.dev_info[AUDIF_DA3].dma_lock);
		audif_da3_i2s_tx_cfg();
		xr_audif_da3_register(g_da3_callbacks[dma_mode], ac_strm);
		wm = (u16)(((u64)ac_strm->fmt.samples *
			    xr_audif_ap_fifo_empty_ms_get()) / 1000ULL);
		AUD_LOG_INFO(AUD_CORE, "da3 empty watermark=%u", wm);
		audif_fifo_empty_watermark_da3_set(wm);
		if (dma_mode) {
			audif_enable_dma();
			if (xr_audif_da3_config_dma_chan() < 0) {
				AUD_LOG_ERR(AUD_CORE, "da3 dma config failed");
				return;
			}
			if (xr_audif_da3_dma_start())
				AUD_LOG_ERR(AUD_CORE, "da3 dma start failed");
		} else {
			audif_aempty_da3_mask_enable(true);
		}
		break;

	default:
		AUD_LOG_DBG(AUD_CORE, "unsupported scene %d",
			    ac_strm->adsp_sc_t);
		break;
	}
}
EXPORT_SYMBOL(xr_audif_start);

void xr_audif_stop(struct acore_stream *ac_strm)
{
	uint16_t dma_mode;

	if (!ac_strm) {
		AUD_LOG_ERR(AUD_CORE, "ac_strm is NULL");
		return;
	}

	dma_mode = xr_audif_use_dma_mode_get();
	if (xr_audif_clk_status_read()) {
		AUD_LOG_ERR(AUD_CORE, "audif clock not ready");
		return;
	}

	AUD_LOG_INFO(AUD_CORE, "enter");

	switch (ac_strm->adsp_sc_t) {
	case XR_AUDIF_SCENE_AR: {
		struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AR];

		xr_audif_ar_unregister();
		audif_afull_ar_mask_enable(false);
		audif_ad_fifo_enable_ar(false);
		xr_audif_ar_data_flush(ac_strm);
		mutex_lock(&info->dma_lock);
		if (dma_mode || info->dma_active || info->dma_vir) {
			info->dma_active = false;
			xr_audif_ar_dma_stop();
			xr_audif_dma_free_unlocked(info);
			AUD_LOG_INFO(AUD_CORE, "ar dma stopped");
		}
		mutex_unlock(&info->dma_lock);
		break;
	}

	case XR_AUDIF_SCENE_AP: {
		struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_AP];

		xr_audif_ap_unregister();
		audif_aempty_ap_mask_enable(false);
		xr_audif_ap_data_flush(ac_strm);
		mutex_lock(&info->dma_lock);
		if (dma_mode || info->dma_active || info->dma_vir) {
			info->dma_active = false;
			xr_audif_ap_dma_stop();
			xr_audif_dma_free_unlocked(info);
			AUD_LOG_DBG(AUD_CORE, "ap dma stopped");
		}
		mutex_unlock(&info->dma_lock);
		break;
	}

	case XR_AUDIF_SCENE_DA3: {
		struct xr_audif_dev_info *info = &g_xr_audif.dev_info[AUDIF_DA3];

		xr_audif_da3_unregister();
		audif_aempty_da3_mask_enable(false);
		xr_audif_da3_data_flush(ac_strm);
		mutex_lock(&info->dma_lock);
		if (dma_mode || info->dma_active || info->dma_vir) {
			info->dma_active = false;
			xr_audif_da3_dma_stop();
			xr_audif_dma_free_unlocked(info);
			AUD_LOG_INFO(AUD_CORE, "da3 dma stopped");
		}
		mutex_unlock(&info->dma_lock);
		break;
	}

	default:
		AUD_LOG_DBG(AUD_CORE, "unsupported scene %d",
			    ac_strm->adsp_sc_t);
		break;
	}
}
EXPORT_SYMBOL(xr_audif_stop);

/* ---------------- Platform driver (xr-audif) ---------------- */

int xr_audif_dma_init(struct platform_device *pdev)
{
	struct xr_audif_dev *adev = &g_xr_audif;
	int ret;

	if (!pdev || !pdev->dev.of_node)
		return -EINVAL;

	ret = of_property_count_strings(pdev->dev.of_node, "dma-names");
	if (ret < 0)
		return ret;

	adev->dev_info[AUDIF_AR].chan = dma_request_chan(&pdev->dev, "rx-lx");
	if (IS_ERR(adev->dev_info[AUDIF_AR].chan)) {
		AUD_LOG_ERR(AUD_COMM, "request rx-lx dma chan failed");
		adev->dev_info[AUDIF_AR].chan = NULL;
		return -1;
	}

	adev->dev_info[AUDIF_AP].chan = dma_request_chan(&pdev->dev, "tx-lx");
	if (IS_ERR(adev->dev_info[AUDIF_AP].chan)) {
		AUD_LOG_ERR(AUD_COMM, "request tx-lx dma chan failed");
		adev->dev_info[AUDIF_AP].chan = NULL;
		goto err_ar;
	}

	adev->dev_info[AUDIF_DA3].chan = dma_request_chan(&pdev->dev, "tx-da3");
	if (IS_ERR(adev->dev_info[AUDIF_DA3].chan)) {
		AUD_LOG_ERR(AUD_COMM, "request tx-da3 dma chan failed");
		adev->dev_info[AUDIF_DA3].chan = NULL;
		goto err_ap;
	}

	return 0;

err_ap:
	dma_release_channel(adev->dev_info[AUDIF_AP].chan);
	adev->dev_info[AUDIF_AP].chan = NULL;
err_ar:
	dma_release_channel(adev->dev_info[AUDIF_AR].chan);
	adev->dev_info[AUDIF_AR].chan = NULL;
	return -1;
}

XR_STATIC_TESTABLE int xr_audif_probe(struct platform_device *pdev)
{
	struct xr_audif_dev *adev = &g_xr_audif;
	struct resource *res = NULL;
	void __iomem *reg;
	int irq_ap, irq_ar, irq_da3;
	int ret;

	if (!pdev)
		return -EINVAL;

	AUD_LOG_INFO(AUD_COMM, "enter dev=%s", dev_name(&pdev->dev));

	reg = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	AUD_LOG_INFO(AUD_COMM, "xr_audif_dev reg=%p", reg);
	if (IS_ERR_OR_NULL(reg)) {
		AUD_LOG_ERR(AUD_COMM, "failed to ioremap audif resource");
		WRITE_ONCE(adev->reg, NULL);
		return IS_ERR(reg) ? (int)PTR_ERR(reg) : -ENODEV;
	}
	WRITE_ONCE(adev->reg, reg);

	irq_ap = irq_of_parse_and_map(pdev->dev.of_node, 0);
	irq_ar = irq_of_parse_and_map(pdev->dev.of_node, 1);
	irq_da3 = irq_of_parse_and_map(pdev->dev.of_node, 2);
	adev->dev_info[AUDIF_AP].irqno = irq_ap;
	adev->dev_info[AUDIF_AR].irqno = irq_ar;
	adev->dev_info[AUDIF_DA3].irqno = irq_da3;

	AUD_LOG_INFO(AUD_COMM, "irqno_ap = %d, irqno_ar = %d, irqno_da3 = %d",
		     irq_ap, irq_ar, irq_da3);

	/* Mutexes and work_structs are statically initialized at module load. */
	adev->dev_info[AUDIF_AP].dma_state = 0;
	adev->dev_info[AUDIF_AR].dma_state = 0;
	adev->dev_info[AUDIF_DA3].dma_state = 0;

	if (irq_ap <= 0 ||
	    request_irq(irq_ap, xr_audif_ap_handler, IRQF_TRIGGER_HIGH,
			"audif ap dev", adev)) {
		AUD_LOG_ERR(AUD_COMM, "request ap irq failed");
		ret = -EINVAL;
		goto err_none;
	}

	if (irq_ar <= 0 ||
	    request_irq(irq_ar, xr_audif_ar_handler, IRQF_TRIGGER_HIGH,
			"audif ar dev", adev)) {
		AUD_LOG_ERR(AUD_COMM, "request ar irq failed");
		ret = -EINVAL;
		goto err_free_ap;
	}

	if (irq_da3 <= 0 ||
	    request_irq(irq_da3, xr_audif_da3_handler, IRQF_TRIGGER_HIGH,
			"audif da3 dev", adev)) {
		ret = -EINVAL;
		goto err_free_ar;
	}

	adev->dev_info[AUDIF_AP].irq_enable = 1;
	adev->dev_info[AUDIF_AR].irq_enable = 1;
	adev->dev_info[AUDIF_DA3].irq_enable = 1;
	adev->audsys_poweroff_state = audsys_power_state_get();
	adev->audif_clk_state = audif_clk_state_get();
	WRITE_ONCE(adev->dev, &pdev->dev);

	if (xr_audif_dma_init(pdev))
		AUD_LOG_ERR(AUD_COMM, "xr_audif_dma_init failed");

	WRITE_ONCE(adev->use_dma_mode, 0);
	return 0;

err_free_ar:
	free_irq(irq_ar, adev);
	cancel_work_sync(&adev->dev_info[AUDIF_AR].work);
err_free_ap:
	free_irq(irq_ap, adev);
	cancel_work_sync(&adev->dev_info[AUDIF_AP].work);
err_none:
	adev->dev_info[AUDIF_AP].irqno = 0;
	adev->dev_info[AUDIF_AR].irqno = 0;
	adev->dev_info[AUDIF_DA3].irqno = 0;
	adev->dev_info[AUDIF_AP].irq_enable = 0;
	adev->dev_info[AUDIF_AR].irq_enable = 0;
	adev->dev_info[AUDIF_DA3].irq_enable = 0;
	/* devm will unmap reg when probe fails; clear pointer to prevent UAF */
	WRITE_ONCE(adev->reg, NULL);
	WRITE_ONCE(adev->dev, NULL);
	return ret;
}

XR_STATIC_TESTABLE void xr_audif_remove(struct platform_device *pdev)
{
	struct xr_audif_dev *adev = &g_xr_audif;
	int i;

	(void)pdev;

	for (i = 0; i < AUDIF_CHAN_MAX; i++) {
		struct xr_audif_dev_info *info = &adev->dev_info[i];

		if (info->irqno > 0) {
			free_irq(info->irqno, adev);
			info->irqno = 0;
			info->irq_enable = 0;
		}
		cancel_work_sync(&info->work);
		if (!IS_ERR_OR_NULL(info->chan)) {
			dma_release_channel(info->chan);
			info->chan = NULL;
		}
		mutex_lock(&info->dma_lock);
		xr_audif_dma_free_unlocked(info);
		mutex_unlock(&info->dma_lock);
	}

	if (adev->audsys_poweroff_state) {
		iounmap(adev->audsys_poweroff_state);
		adev->audsys_poweroff_state = NULL;
	}
	if (adev->audif_clk_state) {
		iounmap(adev->audif_clk_state);
		adev->audif_clk_state = NULL;
	}

	WRITE_ONCE(adev->reg, NULL);
	WRITE_ONCE(adev->dev, NULL);
}

static const struct of_device_id xr_audif_of_match[] = {
	{ .compatible = "xring,xr-audif" },
	{ }
};

static struct platform_driver xr_audif_driver = {
	.probe = xr_audif_probe,
	.remove = xr_audif_remove,
	.driver = {
		.name = "xr-audif",
		.owner = THIS_MODULE,
		.of_match_table = xr_audif_of_match,
	},
};

int xr_audif_init(void)
{
	return platform_driver_register(&xr_audif_driver);
}

void xr_audif_exit(void)
{
	platform_driver_unregister(&xr_audif_driver);
}


#ifdef XR_AUDIO_HW_SOC_HOST_TEST
void xr_audio_hw_soc_host_reset_audif(void)
{
	memset(&g_xr_audif, 0, sizeof(g_xr_audif));
	audif_ap_fifo_empty_ms = AUDIF_DEFAULT_EMPTY_MS;
	mutex_init(&g_xr_audif.dev_info[AUDIF_AP].lock);
	mutex_init(&g_xr_audif.dev_info[AUDIF_AR].lock);
	mutex_init(&g_xr_audif.dev_info[AUDIF_DA3].lock);
	mutex_init(&g_xr_audif.dev_info[AUDIF_AP].dma_lock);
	mutex_init(&g_xr_audif.dev_info[AUDIF_AR].dma_lock);
	mutex_init(&g_xr_audif.dev_info[AUDIF_DA3].dma_lock);
	INIT_WORK(&g_xr_audif.dev_info[AUDIF_AP].work, xr_audif_ap_fifo_workqueue);
	INIT_WORK(&g_xr_audif.dev_info[AUDIF_AR].work, xr_audif_ar_fifo_workqueue);
	INIT_WORK(&g_xr_audif.dev_info[AUDIF_DA3].work, xr_audif_da3_fifo_workqueue);
}
#endif
