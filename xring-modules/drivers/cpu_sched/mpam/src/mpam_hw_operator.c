// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2022-2023, X-Ring technologies Inc., All rights reserved.
 *
 * ARM DSU-120 TRM 102547 r2p1 hardened MSC MMIO operator:
 *   - Hardware implements ONLY CPOR (8-way CPBM) + MBW_PROP (6-bit stride).
 *   - NEVER writes unimplemented MBW_MAX, MBW_MIN, MBW_PBM, PRI, CMAX,
 *     INTPARTID, or MSMON registers (enforced by whitelist guard + static gate).
 *   - Holds cpuidle_pause_and_lock() across every non-IRQ MSC MMIO access to
 *     prevent DSU power-down SError.
 */

#include "mpam_internal.h"
#include "mpam_partid_map_mgr.h"
#include "mpam_register.h"
#include "xring_k3_logic.h"
#include <linux/cpuidle.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/stddef.h>

#define TAG "xring-mpam-msc: "

static const char * const mpam_errcode_name[16] = {
	[0] = "No",
	[1] = "PARTID_SEL_Range",
	[2] = "Req_PARTID_Range",
	[3] = "MSMONCFG_ID_Range",
	[4] = "Req_PMG_Range",
	[5] = "Monitor_Range",
	[6] = "intPARTID_Range",
	[7] = "Unexpected_INTERNAL",
	[8] = "Undefined_RIS_PART_SEL",
	[9] = "RIS_No_Control",
	[10] = "Undefined_RIS_MON_SEL",
	[11] = "RIS_No_Monitor",
	[12 ... 15] = "Reserved",
};

static inline u32 __mpam_read_reg(struct mpam_msc *msc, u16 reg)
{
	if (WARN_ON_ONCE(((size_t)reg + sizeof(u32)) > msc->mapped_hwpage_sz))
		return 0U;
	return readl(msc->mapped_hwpage + reg);
}

static inline void __mpam_write_reg(struct mpam_msc *msc, u16 reg, u32 val)
{
	if (WARN_ON_ONCE(!xring_mpam_dsu120_reg_write_allowed(reg)))
		return;
	if (WARN_ON_ONCE(((size_t)reg + sizeof(u32)) > msc->mapped_hwpage_sz))
		return;
	writel(val, msc->mapped_hwpage + reg);
}

static u64 mpam_msc_read_idr_locked(struct mpam_msc *msc)
{
	u64 idr_high = 0;
	u64 idr_low = __mpam_read_reg(msc, MPAMF_IDR);

	if (FIELD_GET(MPAMF_IDR_HAS_EXT, idr_low))
		idr_high = __mpam_read_reg(msc, MPAMF_IDR + 4);

	return (idr_high << 32) | idr_low;
}

static void mpam_msc_zero_esr_raw(struct mpam_msc *msc)
{
	__mpam_write_reg(msc, MPAMF_ESR, 0U);
	if (msc->has_extd_esr)
		__mpam_write_reg(msc, MPAMF_ESR + 4, 0U);
}

static inline void mpam_msc_read_esr_raw(struct mpam_msc *msc)
{
	u64 esr_high = 0;
	u32 esr_low = __mpam_read_reg(msc, MPAMF_ESR);

	if (msc->has_extd_esr)
		esr_high = __mpam_read_reg(msc, MPAMF_ESR + 4);
	msc->error_state.reg = (esr_high << 32) | esr_low;
}

static void mpam_enable_msc_ecr(struct mpam_msc *msc)
{
	unsigned long flags;

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	__mpam_write_reg(msc, MPAMF_ECR, 1U);
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
}

static void mpam_disable_msc_irq_locked(struct mpam_msc *msc)
{
	unsigned long flags;

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	__mpam_write_reg(msc, MPAMF_ECR, 0U);
	mpam_msc_zero_esr_raw(msc);
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
}

/* Hard-IRQ context: DSU is awake while asserting SPI 350; cannot sleep here. */
static irqreturn_t mpam_irq_handler(int irq, void *dev_id)
{
	struct mpam_msc *msc = dev_id;
	unsigned long flags;
	u8 errcode;

	if (IS_ERR_OR_NULL(dev_id))
		return IRQ_NONE;

	spin_lock_irqsave(&msc->part_sel_lock, flags);
	mpam_msc_read_esr_raw(msc);
	errcode = msc->error_state.info.errcode;
	if (errcode == MPAM_ERRCODE_NONE) {
		spin_unlock_irqrestore(&msc->part_sel_lock, flags);
		return IRQ_NONE;
	}
	__mpam_write_reg(msc, MPAMF_ECR, 0U);
	mpam_msc_zero_esr_raw(msc);
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	return IRQ_WAKE_THREAD;
}

static irqreturn_t mpam_disable_thread(int irq, void *dev_id)
{
	struct mpam_msc *msc = dev_id;
	union mpam_error_state snap;
	unsigned long flags;

	spin_lock_irqsave(&msc->part_sel_lock, flags);
	snap = msc->error_state;
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);

	mpam_msc_unregister_irq(msc);

	dev_err(mpam_msc_dev(msc), "MPAM Error: error code = %u %s\n",
		snap.info.errcode, mpam_errcode_name[snap.info.errcode]);
	dev_err(mpam_msc_dev(msc),
		"MPAM Error: pmg = %u, partid_mon = %u, ris = %u\n", snap.info.pmg,
		snap.info.parid_mon, snap.info.ris);

	if (snap.info.ovrwr)
		dev_err(mpam_msc_dev(msc), "MPAM Error: Multiple errors occurred\n");

	if (snap.info.errcode == MPAM_ERRCODE_NONE) {
		mpam_enable_msc_ecr(msc);
		return IRQ_NONE;
	}

	spin_lock_irqsave(&msc->part_sel_lock, flags);
	msc->config_lock = true;
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	mpam_set_cpu_enable(false);
	return IRQ_HANDLED;
}

int mpam_msc_register_irqs(struct mpam_msc *msc)
{
	int err;
	int irq;
	struct device *dev = mpam_msc_dev(msc);

	lockdep_assert_held(&msc->lock);

	irq = platform_get_irq_byname_optional(msc->pdev, "error");
	if (irq <= 0) {
		dev_info(dev, "No error IRQ configured (rc=%d)\n", irq);
		return 0;
	}

	err = devm_request_threaded_irq(dev, irq, &mpam_irq_handler,
					&mpam_disable_thread, IRQF_SHARED,
					dev_name(dev), msc);
	if (err) {
		dev_err(dev, "Request IRQ error, errcode=%d\n", err);
		return err;
	}

	msc->err_irq = irq;
	mpam_enable_msc_ecr(msc);
	return 0;
}

void mpam_msc_unregister_irq(struct mpam_msc *msc)
{
	if (IS_ERR_OR_NULL(msc))
		pr_err(TAG "Input error, %ld\n", PTR_ERR(msc));
	else
		mpam_disable_msc_irq_locked(msc);
}

void mpam_msc_free_irqs(struct mpam_msc *msc)
{
	if (IS_ERR_OR_NULL(msc))
		return;
	mpam_disable_msc_irq_locked(msc);
	if (msc->err_irq > 0) {
		devm_free_irq(mpam_msc_dev(msc), msc->err_irq, msc);
		msc->err_irq = 0;
	}
}

static void __mpam_set_cfgs(struct mpam_msc *msc, const u16 reg, const u32 val)
{
	unsigned long flags;
	bool locked;

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	locked = msc->config_lock;
	if (!locked)
		__mpam_write_reg(msc, reg, val);
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
	if (locked)
		dev_warn(mpam_msc_dev(msc), "Write after lock ignored\n");
}

static u32 __mpam_get_cfgs(struct mpam_msc *msc, const u16 reg)
{
	unsigned long flags;
	u32 ret;

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	ret = msc->config_lock ? 0U : __mpam_read_reg(msc, reg);
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
	return ret;
}

int mpam_set_partid_sel(struct mpam_msc *msc, const u16 partid)
{
	unsigned long flags;
	u32 reg;

	if (IS_ERR_OR_NULL(msc))
		return -ENODEV;
	if (!mpam_partid_check(partid)) {
		dev_err(mpam_msc_dev(msc), "Input partid err, max=%d, input=%u\n",
			mpam_get_max_partid(), partid);
		return -EINVAL;
	}

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	if (!msc->config_lock) {
		reg = __mpam_read_reg(msc, MPAMCFG_PART_SEL);
		FIELD_SET(reg, MPAMCFG_PART_SEL_PARTID_SEL, partid);
		__mpam_write_reg(msc, MPAMCFG_PART_SEL, reg);
	}
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
	return 0;
}

int mpam_get_partid_sel(struct mpam_msc *msc, u16 *partid)
{
	u32 reg;

	if (IS_ERR_OR_NULL(msc) || !partid)
		return -ENODEV;

	reg = __mpam_get_cfgs(msc, MPAMCFG_PART_SEL);
	*partid = FIELD_GET(MPAMCFG_PART_SEL_PARTID_SEL, reg);
	return 0;
}

static int mpam_cpor_part_check(struct mpam_msc *msc, const u32 val, u32 *encoded)
{
	if (IS_ERR_OR_NULL(msc))
		return -ENODEV;
	if (!mpam_has_feature(mpam_feat_cpor_part, &msc->prop))
		return -EOPNOTSUPP;
	if (xring_mpam_encode_cpbm(val, msc->prop.cpbm_wd, encoded) != 0) {
		dev_err(mpam_msc_dev(msc),
			"CPBM input error: val=0x%08x width=%u\n",
			val, msc->prop.cpbm_wd);
		return -EINVAL;
	}
	return 0;
}

int mpam_set_cpor_part_config(struct mpam_msc *msc, const u32 val)
{
	u32 encoded = 0U;
	int ret = mpam_cpor_part_check(msc, val, &encoded);

	if (ret)
		return ret;
	__mpam_set_cfgs(msc, MPAMCFG_CPBM, encoded);
	return 0;
}

int mpam_get_cpor_part_config(struct mpam_msc *msc, u32 *reg)
{
	if (IS_ERR_OR_NULL(msc) || !reg)
		return -ENODEV;
	if (!mpam_has_feature(mpam_feat_cpor_part, &msc->prop))
		return -EOPNOTSUPP;
	*reg = __mpam_get_cfgs(msc, MPAMCFG_CPBM);
	return 0;
}

static int mpam_mbw_part_check(struct mpam_msc *msc, const u32 val, u32 *encoded)
{
	bool en;
	u32 stride;

	if (IS_ERR_OR_NULL(msc))
		return -ENODEV;
	if (!mpam_has_feature(mpam_feat_mbw_prop, &msc->prop))
		return -EOPNOTSUPP;
	en = (val & MPAMCFG_MBW_PROP_EN) != 0U;
	stride = val & ~MPAMCFG_MBW_PROP_EN;
	if (xring_mpam_encode_mbw_prop(stride, en, msc->prop.bwa_wd, encoded) != 0) {
		dev_err(mpam_msc_dev(msc),
			"MBW_PROP input error: val=0x%08x bwa_wd=%u\n",
			val, msc->prop.bwa_wd);
		return -EINVAL;
	}
	return 0;
}

int mpam_set_mbw_part_config(struct mpam_msc *msc, const u32 val)
{
	u32 encoded = 0U;
	int ret = mpam_mbw_part_check(msc, val, &encoded);

	if (ret)
		return ret;
	__mpam_set_cfgs(msc, MPAMCFG_MBW_PROP, encoded);
	return 0;
}

int mpam_get_mbw_part_config(struct mpam_msc *msc, u32 *reg)
{
	if (IS_ERR_OR_NULL(msc) || !reg)
		return -ENODEV;
	if (!mpam_has_feature(mpam_feat_mbw_prop, &msc->prop))
		return -EOPNOTSUPP;
	*reg = __mpam_get_cfgs(msc, MPAMCFG_MBW_PROP);
	return 0;
}

int mpam_set_partid_cpor_config(struct mpam_msc *msc, u16 partid, u32 val)
{
	unsigned long flags;
	u32 encoded = 0U;
	u32 sel;
	int ret;

	if (IS_ERR_OR_NULL(msc))
		return -ENODEV;
	if (!mpam_partid_check(partid))
		return -EINVAL;
	ret = mpam_cpor_part_check(msc, val, &encoded);
	if (ret)
		return ret;

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	if (!msc->config_lock) {
		sel = __mpam_read_reg(msc, MPAMCFG_PART_SEL);
		FIELD_SET(sel, MPAMCFG_PART_SEL_PARTID_SEL, partid);
		__mpam_write_reg(msc, MPAMCFG_PART_SEL, sel);
		__mpam_write_reg(msc, MPAMCFG_CPBM, encoded);
	}
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
	return 0;
}

int mpam_get_partid_cpor_config(struct mpam_msc *msc, u16 partid, u32 *reg)
{
	unsigned long flags;
	u32 orig_sel;
	u32 sel;
	u32 val = 0U;

	if (IS_ERR_OR_NULL(msc) || !reg)
		return -ENODEV;
	if (!mpam_partid_check(partid))
		return -EINVAL;
	if (!mpam_has_feature(mpam_feat_cpor_part, &msc->prop))
		return -EOPNOTSUPP;

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	if (!msc->config_lock) {
		orig_sel = __mpam_read_reg(msc, MPAMCFG_PART_SEL);
		sel = orig_sel;
		FIELD_SET(sel, MPAMCFG_PART_SEL_PARTID_SEL, partid);
		__mpam_write_reg(msc, MPAMCFG_PART_SEL, sel);
		val = __mpam_read_reg(msc, MPAMCFG_CPBM);
		__mpam_write_reg(msc, MPAMCFG_PART_SEL, orig_sel);
	}
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
	*reg = val;
	return 0;
}

int mpam_set_partid_mbw_config(struct mpam_msc *msc, u16 partid, u32 val)
{
	unsigned long flags;
	u32 encoded = 0U;
	u32 sel;
	int ret;

	if (IS_ERR_OR_NULL(msc))
		return -ENODEV;
	if (!mpam_partid_check(partid))
		return -EINVAL;
	ret = mpam_mbw_part_check(msc, val, &encoded);
	if (ret)
		return ret;

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	if (!msc->config_lock) {
		sel = __mpam_read_reg(msc, MPAMCFG_PART_SEL);
		FIELD_SET(sel, MPAMCFG_PART_SEL_PARTID_SEL, partid);
		__mpam_write_reg(msc, MPAMCFG_PART_SEL, sel);
		__mpam_write_reg(msc, MPAMCFG_MBW_PROP, encoded);
	}
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
	return 0;
}

int mpam_get_partid_mbw_config(struct mpam_msc *msc, u16 partid, u32 *reg)
{
	unsigned long flags;
	u32 orig_sel;
	u32 sel;
	u32 val = 0U;

	if (IS_ERR_OR_NULL(msc) || !reg)
		return -ENODEV;
	if (!mpam_partid_check(partid))
		return -EINVAL;
	if (!mpam_has_feature(mpam_feat_mbw_prop, &msc->prop))
		return -EOPNOTSUPP;

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	if (!msc->config_lock) {
		orig_sel = __mpam_read_reg(msc, MPAMCFG_PART_SEL);
		sel = orig_sel;
		FIELD_SET(sel, MPAMCFG_PART_SEL_PARTID_SEL, partid);
		__mpam_write_reg(msc, MPAMCFG_PART_SEL, sel);
		val = __mpam_read_reg(msc, MPAMCFG_MBW_PROP);
		__mpam_write_reg(msc, MPAMCFG_PART_SEL, orig_sel);
	}
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
	*reg = val;
	return 0;
}

int mpam_apply_tier_profiles(struct mpam_msc *msc)
{
	int t;
	int ret = 0;

	if (IS_ERR_OR_NULL(msc))
		return -ENODEV;

	for (t = 0; t < XRING_MPAM_TIER_MAX; t++) {
		struct xring_mpam_tier_cfg cfg;

		if (xring_mpam_get_tier_cfg((enum xring_mpam_tier)t, &cfg) != 0)
			continue;
		if (!mpam_partid_check(cfg.partid))
			continue;
		if (mpam_has_feature(mpam_feat_cpor_part, &msc->prop)) {
			u32 c_mask = cfg.cpbm & ((1U << msc->prop.cpbm_wd) - 1U);

			if (c_mask == 0U)
				c_mask = 1U;
			ret = mpam_set_partid_cpor_config(msc, cfg.partid, c_mask);
			if (ret)
				return ret;
		}
		if (mpam_has_feature(mpam_feat_mbw_prop, &msc->prop)) {
			u32 max_s = (1U << msc->prop.bwa_wd) - 1U;
			u32 stride = min(cfg.mbw_prop, max_s);

			ret = mpam_set_partid_mbw_config(msc, cfg.partid,
							 stride | MPAMCFG_MBW_PROP_EN);
			if (ret)
				return ret;
		}
	}
	return 0;
}

int mpam_apply_telemetry_hint(struct mpam_msc *msc, u64 l3_access, u64 l3_refill,
			      u64 amu_cycles, u64 amu_inst,
			      u32 *cpbm_out, u32 *mbw_out)
{
	struct xring_mpam_tier_cfg bg;
	u32 bg_cpbm = 0U, bg_mbw = 0U;
	int ret;

	if (IS_ERR_OR_NULL(msc))
		return -ENODEV;
	ret = xring_mpam_dsu_telemetry_adjust(l3_access, l3_refill,
					      amu_cycles, amu_inst,
					      &bg_cpbm, &bg_mbw);
	if (ret)
		return ret;
	ret = xring_mpam_get_tier_cfg(XRING_MPAM_TIER_BACKGROUND, &bg);
	if (ret)
		return ret;
	if (!mpam_partid_check(bg.partid))
		return -ERANGE;

	if (mpam_has_feature(mpam_feat_cpor_part, &msc->prop)) {
		u32 c_mask = bg_cpbm & ((1U << msc->prop.cpbm_wd) - 1U);

		if (c_mask == 0U)
			c_mask = 1U;
		ret = mpam_set_partid_cpor_config(msc, bg.partid, c_mask);
		if (ret)
			return ret;
		bg_cpbm = c_mask;
	}
	if (mpam_has_feature(mpam_feat_mbw_prop, &msc->prop)) {
		u32 max_s = (1U << msc->prop.bwa_wd) - 1U;
		u32 stride = min(bg_mbw, max_s);

		ret = mpam_set_partid_mbw_config(msc, bg.partid,
						 stride | MPAMCFG_MBW_PROP_EN);
		if (ret)
			return ret;
		bg_mbw = stride;
	}
	if (cpbm_out)
		*cpbm_out = bg_cpbm;
	if (mbw_out)
		*mbw_out = bg_mbw;
	return 0;
}

/*
 * DSU-120 TRM 102547 r2p1 probe: restrict strictly to implemented CPOR (CPBM)
 * and MBW_PROP proportional stride features. Never touch unimplemented
 * CCAP/PRI/MBW_MAX/MBW_MIN/MBW_PBM/MSMON registers.
 */
static void mpam_feature_config_locked(struct mpam_msc *msc)
{
	struct mpam_props *props = &msc->prop;

	mpam_clear_feature(props);

	if (FIELD_GET(MPAMF_IDR_HAS_CPOR_PART, msc->idr)) {
		u32 cpor_features = __mpam_read_reg(msc, MPAMF_CPOR_IDR);
		u16 wd = FIELD_GET(MPAMF_CPOR_IDR_CPBM_WD, cpor_features);

		if (wd > XRING_DSU120_MAX_CPBM_WD)
			wd = XRING_DSU120_MAX_CPBM_WD;
		props->cpbm_wd = wd;
		if (wd > 0U) {
			mpam_set_feature(mpam_feat_cpor_part, props);
			props->cpbm_reg_count = 1U;
		}
	}

	if (FIELD_GET(MPAMF_IDR_HAS_MBW_PART, msc->idr)) {
		u32 mbw_features = __mpam_read_reg(msc, MPAMF_MBW_IDR);
		u8 wd = FIELD_GET(MPAMF_MBW_IDR_BWA_WD, mbw_features);

		if (wd > XRING_DSU120_MAX_BWA_WD)
			wd = XRING_DSU120_MAX_BWA_WD;
		props->bwa_wd = wd;
		if (wd > 0U && FIELD_GET(MPAMF_MBW_IDR_HAS_PROP, mbw_features))
			mpam_set_feature(mpam_feat_mbw_prop, props);
	}
}

int mpam_msc_hw_probe(struct mpam_msc *msc)
{
	unsigned long flags;
	u64 aidr;
	u64 idr;
	u8 version;

	lockdep_assert_held(&msc->lock);

	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	aidr = __mpam_read_reg(msc, MPAMF_AIDR);
	version = aidr & (MPAMF_AIDR_ARCH_MAJOR_REV | MPAMF_AIDR_ARCH_MINOR_REV);
	if (version == 0U) {
		spin_unlock_irqrestore(&msc->part_sel_lock, flags);
		cpuidle_resume_and_unlock();
		dev_err(mpam_msc_dev(msc), "MSC does not match MPAM architecture\n");
		return -ENODEV;
	}

	idr = mpam_msc_read_idr_locked(msc);
	msc->partid_max = FIELD_GET(MPAMF_IDR_PARTID_MAX, idr);
	msc->pmg_max = FIELD_GET(MPAMF_IDR_PMG_MAX, idr);
	msc->has_extd_esr = FIELD_GET(MPAMF_IDR_HAS_EXT_ESR, idr) != 0U;
	msc->idr = idr;
	mpam_feature_config_locked(msc);
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();

	msc->probed = true;
	mpam_update_max_partid(msc->partid_max);
	dev_info(mpam_msc_dev(msc),
		 "DSU-120 MPAM probed: partid_max=%u cpbm_wd=%u bwa_wd=%u\n",
		 msc->partid_max, msc->prop.cpbm_wd, msc->prop.bwa_wd);
	return 0;
}

int mpam_set_msc_lock(struct mpam_msc *msc)
{
	unsigned long flags;
	bool newly_locked = false;

	if (IS_ERR_OR_NULL(msc))
		return -EINVAL;
	cpuidle_pause_and_lock();
	spin_lock_irqsave(&msc->part_sel_lock, flags);
	if (!msc->config_lock) {
		msc->config_lock = true;
		newly_locked = true;
	}
	spin_unlock_irqrestore(&msc->part_sel_lock, flags);
	cpuidle_resume_and_unlock();
	if (newly_locked)
		dev_info(mpam_msc_dev(msc), "MSC Locked\n");
	return 0;
}

int mpam_get_msc_lock(struct mpam_msc *msc)
{
	if (IS_ERR_OR_NULL(msc))
		return -EINVAL;
	return READ_ONCE(msc->config_lock) ? 1 : 0;
}
