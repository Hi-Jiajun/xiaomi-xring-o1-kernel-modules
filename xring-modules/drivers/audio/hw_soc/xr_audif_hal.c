// SPDX-License-Identifier: Dual BSD/GPL
/*
 * Cleanroom low-level AUDIF MMIO HAL for XRING O1 (base 0xe1310000).
 *
 * Implements all 21 active MMIO register routines verified against OS4.0.5.0
 * xring_audio_hw_soc.ko plus explicit NULL-base protection and the fix for
 * invalid mode NULL-pointer dereference in audif_dac_src_module_config().
 * Also retains the verified O1 stock no-op stubs (8B/12B in OS4.0.5.0).
 */

#include "xr_audio_hw_soc.h"

/*
 * Serializes MMIO read-modify-write sequences on shared AUDIF registers
 * (notably AUDIF_REG_IRQ_MASK 0x584 accessed concurrently from AP/AR hard
 * IRQ handlers, workqueues, and start/stop, plus AUDIF_REG_ALL_SLOT_UPDATE).
 */
static DEFINE_SPINLOCK(g_audif_reg_lock);

static inline u32 audif_readl(void __iomem *addr)
{
	return readl_relaxed(addr);
}

static inline void audif_writel(u32 val, void __iomem *addr)
{
	writel_relaxed(val, addr);
}

static inline void audif_all_slot_update_locked(void __iomem *base)
{
	void __iomem *r = base + AUDIF_REG_ALL_SLOT_UPDATE;

	audif_writel(audif_readl(r) | 0x1U, r);
}

void audif_bit_set(void __iomem *reg, u32 bit)
{
	unsigned long flags;

	if (!reg || bit >= 32U)
		return;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	audif_writel(audif_readl(reg) | BIT(bit), reg);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_bit_clr(void __iomem *reg, u32 bit)
{
	unsigned long flags;

	if (!reg || bit >= 32U)
		return;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	audif_writel(audif_readl(reg) & ~BIT(bit), reg);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

int audif_bit_read(void __iomem *reg, u32 bit)
{
	if (!reg || bit >= 32U)
		return 0;
	return (audif_readl(reg) & BIT(bit)) ? 1 : 0;
}

void audif_reg_set(void __iomem *reg, u32 mask)
{
	unsigned long flags;

	if (!reg)
		return;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	audif_writel(audif_readl(reg) | mask, reg);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_reg_clr(void __iomem *reg, u32 mask)
{
	unsigned long flags;

	if (!reg)
		return;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	audif_writel(audif_readl(reg) & ~mask, reg);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_reg_val_write(void __iomem *reg, u32 mask, u32 shift, u32 val)
{
	unsigned long flags;
	u32 v;

	if (!reg || shift >= 32U)
		return;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	v = audif_readl(reg);
	v &= ~mask;
	v |= (val << shift) & mask;
	audif_writel(v, reg);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_all_slot_update(void)
{
	void __iomem *base = xr_audif_reg_get();
	unsigned long flags;

	if (!base)
		return;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	audif_all_slot_update_locked(base);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_fifo_empty_watermark_ap_set(uint16_t wm)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;
	u32 v;

	if (!base)
		return;
	r = base + AUDIF_REG_AP_EMPTY_WM;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	v = audif_readl(r);
	v &= 0xfc00ffffU;
	v |= ((u32)(wm & 0x3ffU)) << 16;
	audif_writel(v, r);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_fifo_full_watermark_ar_set(uint16_t wm)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;
	u32 v;

	if (!base)
		return;
	r = base + AUDIF_REG_AR_FULL_WM;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	v = audif_readl(r);
	v &= 0xfffffc00U;
	v |= (u32)(wm & 0x3ffU);
	audif_writel(v, r);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_aempty_ap_mask_enable(bool enable)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;
	u32 v;

	if (!base)
		return;
	r = base + AUDIF_REG_IRQ_MASK;
	/* Active-low mask bits: enable=true clears bits [1:0] */
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	v = audif_readl(r);
	if (enable)
		v &= ~0x1U;
	else
		v |= 0x1U;
	audif_writel(v, r);

	v = audif_readl(r);
	if (enable)
		v &= ~0x2U;
	else
		v |= 0x2U;
	audif_writel(v, r);

	audif_all_slot_update_locked(base);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_afull_ar_mask_enable(bool enable)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;
	u32 v;

	if (!base)
		return;
	r = base + AUDIF_REG_IRQ_MASK;
	/* Active-low mask bits: enable=true clears bits [3:2] */
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	v = audif_readl(r);
	if (enable)
		v &= ~0x4U;
	else
		v |= 0x4U;
	audif_writel(v, r);

	v = audif_readl(r);
	if (enable)
		v &= ~0x8U;
	else
		v |= 0x8U;
	audif_writel(v, r);

	audif_all_slot_update_locked(base);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_fifo_clr_ap_enable(void)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;

	if (!base)
		return;
	r = base + AUDIF_REG_AP_FIFO_CLR;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	audif_writel(audif_readl(r) & ~0x1U, r);
	audif_writel(audif_readl(r) & ~0x2U, r);
	audif_all_slot_update_locked(base);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_ad_fifo_enable_ar(bool enable)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;
	u32 v;

	if (!base)
		return;
	r = base + AUDIF_REG_AR_FIFO_EN;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	v = audif_readl(r);
	v = (v & ~0x1U) | (enable ? 0x1U : 0x0U);
	audif_writel(v, r);
	audif_all_slot_update_locked(base);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

bool audif_ap_fifo_full(void)
{
	void __iomem *base = xr_audif_reg_get();
	u32 stat;

	if (!base)
		return false;

	stat = audif_readl(base + AUDIF_REG_AP_FIFO_L_STAT);
	if (stat & 0x80000000U) {
		AUD_LOG_DBG(AUD_COMM, "ap l fifo full 0x%x",
			    stat & 0x80000000U);
		return true;
	}

	stat = audif_readl(base + AUDIF_REG_AP_FIFO_R_STAT);
	if (stat & 0x80000000U) {
		AUD_LOG_DBG(AUD_COMM, "ap r fifo full 0x%x",
			    stat & 0x80000000U);
		return true;
	}

	return false;
}

static void audif_dac_src_module_config_locked(void __iomem *base, int mode,
					       uint16_t src_mode,
					       uint16_t enable)
{
	void __iomem *coef_reg;
	void __iomem *frac0_reg = NULL;
	void __iomem *frac1_reg = NULL;
	void __iomem *frac2_reg = NULL;
	void __iomem *src_cfg;
	u32 orig_fs_mode;
	u32 en_mask;
	u32 field_mask;
	u32 shifted_src;
	u32 v;

	src_cfg = base + AUDIF_REG_DAC_SRC_CFG;
	orig_fs_mode = audif_readl(base + AUDIF_REG_FS_MODE_CFG);

	switch (mode) {
	case 0:
		coef_reg = base + AUDIF_REG_SRC_M0_COEF;
		frac0_reg = base + AUDIF_REG_SRC_M0_FRAC0;
		frac1_reg = base + AUDIF_REG_SRC_M0_FRAC1;
		frac2_reg = base + AUDIF_REG_SRC_M0_FRAC2;
		en_mask = 0x00000001U;
		field_mask = 0x000000f0U;
		shifted_src = ((u32)(src_mode & 0xfU)) << 4;
		break;
	case 1:
		coef_reg = base + AUDIF_REG_SRC_M1_COEF;
		frac0_reg = base + AUDIF_REG_SRC_M1_FRAC0;
		frac1_reg = base + AUDIF_REG_SRC_M1_FRAC1;
		frac2_reg = base + AUDIF_REG_SRC_M1_FRAC2;
		en_mask = 0x00000100U;
		field_mask = 0x0000f000U;
		shifted_src = ((u32)(src_mode & 0xfU)) << 12;
		break;
	case 2:
		coef_reg = base + AUDIF_REG_SRC_M2_COEF;
		frac0_reg = base + AUDIF_REG_SRC_M2_FRAC0;
		frac1_reg = base + AUDIF_REG_SRC_M2_FRAC1;
		frac2_reg = base + AUDIF_REG_SRC_M2_FRAC2;
		en_mask = 0x00010000U;
		field_mask = 0x00f00000U;
		shifted_src = ((u32)(src_mode & 0xfU)) << 20;
		break;
	case 3:
		coef_reg = base + AUDIF_REG_SRC_M3_COEF;
		src_mode = 0U;
		en_mask = 0x01000000U;
		field_mask = 0xf0000000U;
		shifted_src = 0U;
		break;
	default:
		return;
	}

	if (enable != 1U) {
		/*
		 * Cleanroom fix: do NOT assert en_mask before disabling
		 * (eliminates stock spurious SRC enable glitch on enable==0).
		 */
		audif_writel((orig_fs_mode == 1U) ? 0x01e02fffU : 0x03ca2fffU,
			     coef_reg);
		v = audif_readl(src_cfg) & ~en_mask;
		audif_writel(v, src_cfg);
		return;
	}

	if (src_mode > 9U)
		return;

	v = (audif_readl(src_cfg) & ~field_mask) | shifted_src;
	if (mode != 3 && src_mode != 0U)
		v |= en_mask;
	audif_writel(v, src_cfg);

	if (src_mode == 0U) {
		u32 cur_fs = audif_readl(base + AUDIF_REG_FS_MODE_CFG);
		u32 cval = (cur_fs & 1U) ? 0x01e02fffU : 0x03ca2fffU;

		audif_writel(cval, coef_reg);
		if (mode == 3) {
			if (orig_fs_mode == 1U)
				audif_writel(0x01e02fffU, coef_reg);
		} else {
			audif_writel(0U, frac0_reg);
			audif_writel(0U, frac1_reg);
			audif_writel(0U, frac2_reg);
		}
		return;
	}

	{
		u32 main_val, frac0 = 0U, frac1 = 0U, frac2 = 0U;

		switch (src_mode) {
		case 1U:
			main_val = 0x04262fffU;
			frac0 = 240U;
			frac1 = 40U;
			frac2 = 1U;
			break;
		case 2U:
			main_val = 0x05b82fffU;
			break;
		case 3U:
			main_val = 0x07a02fffU;
			break;
		case 4U:
			main_val = 0x084c2fffU;
			frac0 = 480U;
			frac1 = 80U;
			frac2 = 1U;
			break;
		case 5U:
			main_val = 0x0b702fffU;
			break;
		case 6U:
			main_val = 0x0f402fffU;
			break;
		case 7U:
			main_val = 0x10982fffU;
			frac0 = 960U;
			frac1 = 160U;
			frac2 = 1U;
			break;
		case 8U:
			main_val = 0x16e02fffU;
			break;
		case 9U:
			main_val = 0x01e02fffU;
			break;
		default:
			return;
		}

		audif_writel(main_val, coef_reg);
		if (mode != 3) {
			audif_writel(frac0, frac0_reg);
			audif_writel(frac1, frac1_reg);
			audif_writel(frac2, frac2_reg);
		}
	}
}

void audif_dac_src_module_config(int mode, uint16_t src_mode, uint16_t enable)
{
	void __iomem *base = xr_audif_reg_get();
	unsigned long flags;

	if (!base)
		return;

	if (mode < 0 || mode > 3) {
		/*
		 * Cleanroom fix: stock OS4 cleared register pointers to NULL
		 * and fell through to store into *coef_reg (NULL deref).
		 */
		AUD_LOG_ERR(AUD_COMM, "invalid dac src mode %d", mode);
		return;
	}

	if (enable == 1U && mode != 3 && src_mode > 9U) {
		AUD_LOG_ERR(AUD_COMM, "invalid dac src_mode %u", src_mode);
		return;
	}

	spin_lock_irqsave(&g_audif_reg_lock, flags);
	audif_dac_src_module_config_locked(base, mode, src_mode, enable);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_dac_format_set(const struct audif_data_type *dt)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;
	u32 v;

	if (!dt || !base)
		return;

	r = base + AUDIF_REG_DAC_FORMAT_CFG;
	switch (dt->format) {
	case AUDIF_FMT_16BIT:
		spin_lock_irqsave(&g_audif_reg_lock, flags);
		v = audif_readl(r) & ~0x300U;
		audif_writel(v, r);
		spin_unlock_irqrestore(&g_audif_reg_lock, flags);
		break;
	case AUDIF_FMT_24BIT:
	case AUDIF_FMT_32BIT:
		spin_lock_irqsave(&g_audif_reg_lock, flags);
		v = audif_readl(r) | 0x300U;
		audif_writel(v, r);
		spin_unlock_irqrestore(&g_audif_reg_lock, flags);
		break;
	default:
		AUD_LOG_INFO(AUD_COMM, "unsupported dac format %d", dt->format);
		break;
	}
}

void audif_src_daap_set(bool enable, uint16_t src_mode)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;
	u32 en = enable ? 1U : 0U;
	u32 v;

	if (!base)
		return;

	if (enable && src_mode > 9U) {
		AUD_LOG_ERR(AUD_COMM, "invalid daap src_mode %u", src_mode);
		return;
	}

	r = base + AUDIF_REG_DAC_SRC_CFG;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	v = audif_readl(r) & ~BIT(16);
	if (en)
		v |= BIT(16);
	audif_writel(v, r);

	v = audif_readl(r) & ~0x00f00000U;
	v |= ((u32)(src_mode & 0xfU)) << 20;
	audif_writel(v, r);

	audif_dac_src_module_config_locked(base, 2, src_mode, (uint16_t)en);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_ar_control_mux_src_set(bool enable, uint16_t mux, uint16_t src_mode)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;
	u32 m = (u32)(mux & 0x3U);
	u32 v;

	if (!base)
		return;

	r = base + AUDIF_REG_AR_MUX_SRC_CFG;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	v = (audif_readl(r) & ~0x3U) | m;
	audif_writel(v, r);

	v = (audif_readl(r) & ~0x30U) | (m << 4);
	audif_writel(v, r);

	v = (audif_readl(r) & ~0xf000U) | (((u32)(src_mode & 0xfU)) << 12);
	audif_writel(v, r);

	v = audif_readl(r) & ~BIT(8);
	if (enable)
		v |= BIT(8);
	audif_writel(v, r);

	audif_all_slot_update_locked(base);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

void audif_daap_dg_control_set(bool enable, uint8_t dg_l, uint8_t dg_r)
{
	void __iomem *base = xr_audif_reg_get();
	void __iomem *r;
	unsigned long flags;
	u32 v;

	if (!base)
		return;

	r = base + AUDIF_REG_AP_DG_CFG;
	spin_lock_irqsave(&g_audif_reg_lock, flags);
	v = (audif_readl(r) & 0xff00ffffU) | ((u32)dg_l << 16);
	audif_writel(v, r);

	v = (audif_readl(r) & 0x00ffffffU) | ((u32)dg_r << 24);
	audif_writel(v, r);

	v = (audif_readl(r) & ~0x1U) | (enable ? 0x1U : 0x0U);
	audif_writel(v, r);

	audif_all_slot_update_locked(base);
	spin_unlock_irqrestore(&g_audif_reg_lock, flags);
}

uint16_t audif_fifo_status_ap_l_get(void)
{
	void __iomem *base = xr_audif_reg_get();

	if (!base)
		return 0;
	return (uint16_t)((audif_readl(base + AUDIF_REG_AP_FIFO_L_STAT) >> 18) &
			  0x3ffU);
}

uint16_t audif_fifo_status_ar_l_get(void)
{
	void __iomem *base = xr_audif_reg_get();

	if (!base)
		return 0;
	return (uint16_t)((audif_readl(base + AUDIF_REG_AR_FIFO_L_STAT) >> 18) &
			  0x3ffU);
}

void audif_ap_format_config(const struct audif_data_type *dt)
{
	if (!dt)
		return;

	AUD_LOG_DBG_LIM(AUD_COMM, "rate=%d fmt=%d ch=%d",
			dt->sample_rate, dt->format, dt->channels);

	switch (dt->sample_rate) {
	case AUDIF_RATE_8K:
		audif_src_daap_set(true, 8);
		break;
	case AUDIF_RATE_12K:
		audif_src_daap_set(true, 6);
		break;
	case AUDIF_RATE_16K:
		audif_src_daap_set(true, 5);
		break;
	case AUDIF_RATE_24K:
		audif_src_daap_set(true, 3);
		break;
	case AUDIF_RATE_32K:
		audif_src_daap_set(true, 2);
		break;
	case AUDIF_RATE_48K:
		audif_src_daap_set(true, 0);
		break;
	default:
		AUD_LOG_INFO(AUD_COMM, "unsupported ap sample rate %d",
			     dt->sample_rate);
		audif_src_daap_set(false, 0);
		break;
	}

	audif_dac_format_set(dt);
}

void audif_ar_format_config(const struct audif_data_type *dt)
{
	if (!dt)
		return;

	AUD_LOG_DBG_LIM(AUD_COMM, "rate=%d fmt=%d ch=%d",
			dt->sample_rate, dt->format, dt->channels);

	switch (dt->sample_rate) {
	case AUDIF_RATE_8K:
		audif_ar_control_mux_src_set(true, 1, 8);
		break;
	case AUDIF_RATE_12K:
		audif_ar_control_mux_src_set(true, 1, 6);
		break;
	case AUDIF_RATE_16K:
		audif_ar_control_mux_src_set(true, 1, 5);
		break;
	case AUDIF_RATE_24K:
		audif_ar_control_mux_src_set(true, 1, 3);
		break;
	case AUDIF_RATE_32K:
		audif_ar_control_mux_src_set(true, 1, 2);
		break;
	case AUDIF_RATE_48K:
		audif_ar_control_mux_src_set(false, 1, 0);
		break;
	default:
		AUD_LOG_INFO(AUD_COMM, "unsupported ar sample rate %d",
			     dt->sample_rate);
		audif_ar_control_mux_src_set(false, 1, 0);
		break;
	}
}

void audif_ap_fifo_write(u32 data_l, u32 data_r)
{
	void __iomem *base = xr_audif_reg_get();

	if (!base)
		return;
	audif_writel(data_l, base + AUDIF_REG_AP_FIFO_L);
	audif_writel(data_r, base + AUDIF_REG_AP_FIFO_R);
}

void audif_ar_fifo_read(u32 *data_l, u32 *data_r)
{
	void __iomem *base = xr_audif_reg_get();

	if (!base || !data_l || !data_r)
		return;
	*data_l = audif_readl(base + AUDIF_REG_AR_FIFO_L);
	*data_r = audif_readl(base + AUDIF_REG_AR_FIFO_R);
}

/*
 * Verified OS4.0.5.0 XRING O1 stock no-op stubs (compiled to 8B/12B
 * `bti c; [mov x0/w0, #0;] ret` in stock xring_audio_hw_soc.ko because
 * ADSP owns audio power/clock/DMA/DA3 on O1 silicon).
 */
void __iomem *audsys_power_state_get(void)
{
	return NULL;
}

void __iomem *audif_clk_state_get(void)
{
	return NULL;
}

int audif_clk_status_read(void __iomem *pwr, void __iomem *clk)
{
	(void)pwr;
	(void)clk;
	return 0;
}

void audif_fifo_empty_watermark_da3_set(uint16_t wm)
{
	(void)wm;
}

void audif_da3_fifo_write(u32 data)
{
	(void)data;
}

bool audif_da3_fifo_full(void)
{
	return false;
}

void audif_da3_i2s_tx_cfg(void)
{
}

void audif_aempty_da3_mask_enable(bool enable)
{
	(void)enable;
}

void audif_enable_dma(void)
{
}

void audif_disable_dma(void)
{
}

int xr_audif_ap_handle_chan(void)
{
	return 0;
}

int xr_audif_ap_dma_start(int chan)
{
	(void)chan;
	return 0;
}

void xr_audif_ap_dma_stop(void)
{
}

void xr_audif_ar_handle_chan(void)
{
}

int xr_audif_ar_dma_start(int chan)
{
	(void)chan;
	return 0;
}

void xr_audif_ar_dma_stop(void)
{
}

int xr_audif_da3_config_dma_chan(void)
{
	return 0;
}

int xr_audif_da3_dma_start(void)
{
	return 0;
}

void xr_audif_da3_dma_stop(void)
{
}
