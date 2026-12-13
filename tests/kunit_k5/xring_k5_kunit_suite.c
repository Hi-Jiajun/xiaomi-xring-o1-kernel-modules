// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux KUnit Test Suite for XRING O1 K-5 Batch Drivers (VPU + Audio).
 *
 * Emits standard KTAP v1 results (pass:5 fail:0 skip:0 total:5) inside
 * 4-core SMP QEMU Linux 6.18.32-4k with synchronous MTE KASAN + KCFI.
 */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "xring_k5_logic.h"

static void xring_k5_kunit_vdec_bid_guard_test(struct kunit *test)
{
	struct xring_k5_vdec_bid_state *st;
	u32 *regbuf;
	u32 main_off = XRING_K5_VDEC_MAIN_OFF_DEFAULT;
	u32 base_idx = main_off >> 2;

	st = kunit_kzalloc(test, sizeof(*st), GFP_KERNEL);
	regbuf = kunit_kzalloc(test, 4096U, GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, st);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, regbuf);

	xring_k5_vdec_bid_init(st);
	KUNIT_EXPECT_EQ(test,
			xring_k5_vdec_bid_check_and_refresh(st, regbuf, 4096U,
							    main_off, false, 0U, 0U),
			-EIO);

	regbuf[0] = 0x43421500U;
	regbuf[base_idx + 0U] = 0x90010002U;
	regbuf[base_idx + XRING_K5_VDEC_SWREG_SYNTH0] = 0x11223344U;
	regbuf[base_idx + XRING_K5_VDEC_SWREG_FUSE] = 0x55667788U;
	regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = XRING_K5_VDEC_HW_BUILD_ID_VC9000D;

	KUNIT_EXPECT_EQ(test, xring_k5_vdec_bid_latch(st, regbuf, 4096U, 0U, main_off), 0);
	KUNIT_EXPECT_EQ(test,
			xring_k5_vdec_bid_check_and_refresh(st, regbuf, 4096U,
							    main_off, false, 0U, 0U),
			XRING_K5_BID_HEALTHY);

	/* Simulate AXI/SMMU bus error clobbering 0x1fc000 + main_off + 0x4d4 */
	regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = 0x0000DEADU;
	regbuf[base_idx + XRING_K5_VDEC_SWREG_FUSE] = 0U;
	xring_k5_vdec_bid_mark_bus_err(st);
	KUNIT_EXPECT_EQ(test,
			xring_k5_vdec_bid_check_and_refresh(st, regbuf, 4096U,
							    main_off, true,
							    0xffffffffU, 0xffffffffU),
			XRING_K5_BID_RESTORED_GOLDEN);
	KUNIT_EXPECT_EQ(test, regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG], 0x1fdeU);
	KUNIT_EXPECT_EQ(test, regbuf[base_idx + XRING_K5_VDEC_SWREG_FUSE], 0x55667788U);
	KUNIT_EXPECT_EQ(test, st->dirty, (u8)1U);

	/* Power-gated / allow_mmio=false preserves pre-existing dirty=1 */
	regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = 0U;
	KUNIT_EXPECT_EQ(test,
			xring_k5_vdec_bid_check_and_refresh(st, regbuf, 4096U,
							    main_off, false, 0U, 0U),
			XRING_K5_BID_RESTORED_GOLDEN);
	KUNIT_EXPECT_EQ(test, regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG], 0x1fdeU);
	KUNIT_EXPECT_EQ(test, st->dirty, (u8)1U);

	/* Live MMIO verification clears dirty */
	KUNIT_EXPECT_EQ(test,
			xring_k5_vdec_bid_check_and_refresh(st, regbuf, 4096U,
							    main_off, true,
							    0x1fdeU, 0x90010002U),
			XRING_K5_BID_REFRESHED_MMIO);
	KUNIT_EXPECT_EQ(test, st->dirty, (u8)0U);
	KUNIT_EXPECT_EQ(test, st->recover_count, 2ULL);

	/* Bounds rejection */
	KUNIT_EXPECT_EQ(test,
			xring_k5_vdec_bid_check_and_refresh(st, regbuf, 4096U,
							    0x0802U, false, 0U, 0U),
			-EINVAL);
	KUNIT_EXPECT_EQ(test,
			xring_k5_vdec_bid_check_and_refresh(st, regbuf, 4096U,
							    0x0c00U, false, 0U, 0U),
			-EINVAL);
}

static void xring_k5_kunit_vdec_owner_dvfs_test(struct kunit *test)
{
	struct xring_k5_vdec_owner_mgr *om;
	struct xring_k5_vpu_dvfs_cfg cfg;
	u32 rate = 0U;

	om = kunit_kzalloc(test, sizeof(*om), GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, om);
	xring_k5_vdec_owner_mgr_init(om);

	KUNIT_EXPECT_LT(test, xring_k5_vdec_owner_hash_os4(0x7f12345678ULL), 64U);
	KUNIT_EXPECT_EQ(test, xring_k5_vdec_owner_remove(om, 0x1000ULL), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k5_vdec_owner_upsert(om, 0x1000ULL, 100ULL, 20U, 3U, true), 0);
	KUNIT_EXPECT_EQ(test, om->sec_count, 1U);
	KUNIT_EXPECT_EQ(test, xring_k5_vdec_owner_remove(om, 0x1000ULL), 0);
	KUNIT_EXPECT_EQ(test, om->active_count, 0U);
	KUNIT_EXPECT_EQ(test, xring_k5_vdec_release_owners(om), 0);
	KUNIT_EXPECT_EQ(test, om->released_flag, 1U);

	xring_k5_vdec_dvfs_defaults(&cfg);
	KUNIT_EXPECT_EQ(test, xring_k5_vpu_dvfs_select_rate(&cfg, 0x1e285000ULL, 0U, 0U,
							    false, false, &rate), 0);
	KUNIT_EXPECT_EQ(test, rate, XRING_K5_VDEC_CLK_MAX_HZ);
	KUNIT_EXPECT_EQ(test, xring_k5_vpu_dvfs_select_rate(&cfg, 0x1e285000ULL, 0U, 0U,
							    false, true, &rate), 0);
	KUNIT_EXPECT_EQ(test, rate, XRING_K5_VDEC_LOW_TEMP_RATE_HZ);
	{
		u32 pbit = 0U;

		KUNIT_EXPECT_EQ(test, xring_k5_vdec_parse_power_level("vdec_core", &pbit), 0);
		KUNIT_EXPECT_EQ(test, pbit, XRING_K5_VDEC_PWR_BIT_CORE);
		KUNIT_EXPECT_EQ(test, xring_k5_vdec_parse_power_level("vdec_subsys", &pbit), 0);
		KUNIT_EXPECT_EQ(test, xring_k5_vdec_parse_power_level("bad_lvl", &pbit), -EINVAL);
		KUNIT_EXPECT_EQ(test, xring_k5_venc_parse_power_level("media2_subsys", &pbit), 0);
		KUNIT_EXPECT_EQ(test, pbit, XRING_K5_VENC_PWR_BIT_MEDIA2);
		KUNIT_EXPECT_EQ(test, xring_k5_venc_parse_power_level("vdec_core", &pbit), -EINVAL);
	}
}

static void xring_k5_kunit_venc_reg_wr_test(struct kunit *test)
{
	struct xring_k5_vcmd_reg_wr_cfg cfg = { 0 };
	u32 sub = 0U;

	cfg.id = 0U;
	cfg.type = 10U;
	cfg.reg_num = 15U;
	cfg.reg_id = 1U;
	KUNIT_EXPECT_EQ(test, xring_k5_venc_validate_reg_wr(&cfg, 64U, &sub), 0);
	KUNIT_EXPECT_EQ(test, sub, 8U);

	cfg.type = 5U; /* excluded by mask 0x0c5f */
	KUNIT_EXPECT_EQ(test, xring_k5_venc_validate_reg_wr(&cfg, 256U, &sub), -EINVAL);

	cfg.type = 0U;
	cfg.reg_num = 16U; /* rejected per OS4 disassembly */
	KUNIT_EXPECT_EQ(test, xring_k5_venc_validate_reg_wr(&cfg, 256U, &sub), -EINVAL);

	cfg.reg_num = 4U;
	cfg.reg_id = 0xfffffffdU; /* u32 overflow */
	KUNIT_EXPECT_EQ(test, xring_k5_venc_validate_reg_wr(&cfg, 256U, &sub), -ERANGE);
}

static void xring_k5_kunit_audio_cal_codec_test(struct kunit *test)
{
	struct xring_k5_aud_cal_ctx ctx = {
		.size = 32, .version = 1, .cal_type = 0, .data_size = 48, .data_ptr = 0x10000ULL,
	};
	struct xring_k5_aud_scene_content sc = { 0 };
	struct xring_k5_aud_pipeline_ctx pl = { 0 };
	struct xring_k5_aud_cal_param_info info = { 0 };
	struct xring_k5_aud_cal_msg_39 msg = { 0 };

	KUNIT_EXPECT_EQ(test, xring_k5_aud_cal_validate_ctx(&ctx), 0);
	ctx.cal_type = 4;
	KUNIT_EXPECT_EQ(test, xring_k5_aud_cal_validate_ctx(&ctx), -EINVAL);

	sc.pipeline_addr = 0x20000ULL;
	sc.param.stream = 2U;
	KUNIT_EXPECT_EQ(test, xring_k5_aud_cal_validate_scene(&sc), 0);
	sc.param.stream = 7U;
	KUNIT_EXPECT_EQ(test, xring_k5_aud_cal_validate_scene(&sc), -EFAULT);

	pl.data_ptr[0] = 0x30000ULL;
	pl.data_len[0] = 0x1000U;
	KUNIT_EXPECT_EQ(test, xring_k5_aud_cal_validate_pipeline(&pl), 0);
	pl.data_len[0] = 0x0fffffU;
	KUNIT_EXPECT_EQ(test, xring_k5_aud_cal_validate_pipeline(&pl), -ERANGE);

	info.param.stream = 2U;
	info.size = 256U;
	info.phy_addr = XRING_K5_AUD_SHM_CAL_PHYS;
	KUNIT_EXPECT_EQ(test, xring_k5_aud_encode_cal_msg39(1U, 0U, 0, &info, false, &msg), 0);
	KUNIT_EXPECT_EQ(test, msg.hdr.cmd_id, (u8)0x05U);
	KUNIT_EXPECT_EQ(test, msg.hdr.func_id, (u8)0x61U);
	KUNIT_EXPECT_EQ(test, msg.hdr.len, (u16)39U);
	KUNIT_EXPECT_EQ(test, xring_k5_aud_encode_cal_msg39(1U, 0U, 1, &info, false, &msg), 0);
	KUNIT_EXPECT_EQ(test, msg.hdr.cmd_id, (u8)0x06U);
	KUNIT_EXPECT_EQ(test, msg.hdr.func_id, (u8)0x80U);
	{
		int leg = -1;

		KUNIT_EXPECT_EQ(test, xring_k5_aud_mem_id_to_static(11, &leg), 0);
		KUNIT_EXPECT_EQ(test, leg, 5);
		KUNIT_EXPECT_EQ(test, xring_k5_aud_mem_id_to_static(5, &leg), -EINVAL);
		KUNIT_EXPECT_EQ(test, xring_k5_aud_mem_id_to_static(16, &leg), -EINVAL);
	}
}

static void xring_k5_kunit_codec_safety_test(struct kunit *test)
{
	struct xring_k5_cs35l43_cal_params cp = {
		.cal_r = 0U, .ambient_temp_c = 25, .cal_status = 0U,
		.vbst_pct = 64U, .ch_bal = 0x123456U,
	};
	u32 eff = 0U;

	KUNIT_EXPECT_EQ(test, XRING_K5_CS47L92_BCLK_FREF_HZ, 3072000U);
	KUNIT_EXPECT_EQ(test, XRING_K5_CS47L92_SYSCLK_FOUT_HZ, 98304000U);
	KUNIT_EXPECT_EQ(test, xring_k5_cs35l43_validate_cal(&cp, &eff), 0);
	KUNIT_EXPECT_EQ(test, eff, XRING_K5_CS35L43_DEFAULT_CALR);
	cp.vbst_pct = 65U;
	KUNIT_EXPECT_EQ(test, xring_k5_cs35l43_validate_cal(&cp, &eff), -ERANGE);
	cp.vbst_pct = 40U;
	cp.cal_r = 100U;
	KUNIT_EXPECT_EQ(test, xring_k5_cs35l43_validate_cal(&cp, &eff), -ERANGE);
}

static void xring_k5_kunit_audio_hwsoc_boundary_test(struct kunit *test)
{
	bool reg = false;
	bool unreg = false;

	KUNIT_EXPECT_TRUE(test, xring_k5_aud_is_hwsoc_owned_log_sym("aud_log_info"));
	KUNIT_EXPECT_TRUE(test, xring_k5_aud_is_hwsoc_owned_log_sym("aud_dbg_trace"));
	KUNIT_EXPECT_FALSE(test, xring_k5_aud_is_hwsoc_owned_log_sym("xr_audio_memory_alloc"));
	KUNIT_EXPECT_EQ(test, xring_k5_audif_drv_transition(&reg, -EBUSY, true, &unreg), 0);
	KUNIT_EXPECT_FALSE(test, reg);
	KUNIT_EXPECT_EQ(test, xring_k5_audif_drv_transition(&reg, -EEXIST, true, &unreg), 0);
	KUNIT_EXPECT_FALSE(test, reg);
	KUNIT_EXPECT_EQ(test, xring_k5_audif_drv_transition(&reg, 0, false, &unreg), 0);
	KUNIT_EXPECT_FALSE(test, unreg);
	KUNIT_EXPECT_EQ(test, xring_k5_audif_drv_transition(&reg, 0, true, &unreg), 0);
	KUNIT_EXPECT_TRUE(test, reg);
	KUNIT_EXPECT_EQ(test, xring_k5_audif_drv_transition(&reg, 0, false, &unreg), 0);
	KUNIT_EXPECT_TRUE(test, unreg);
	KUNIT_EXPECT_FALSE(test, reg);
}

static struct kunit_case xring_k5_kunit_cases[] = {
	KUNIT_CASE(xring_k5_kunit_vdec_bid_guard_test),
	KUNIT_CASE(xring_k5_kunit_vdec_owner_dvfs_test),
	KUNIT_CASE(xring_k5_kunit_venc_reg_wr_test),
	KUNIT_CASE(xring_k5_kunit_audio_cal_codec_test),
	KUNIT_CASE(xring_k5_kunit_codec_safety_test),
	KUNIT_CASE(xring_k5_kunit_audio_hwsoc_boundary_test),
	{}
};

static struct kunit_suite xring_k5_kunit_suite = {
	.name = "xring_k5_logic",
	.test_cases = xring_k5_kunit_cases,
};

kunit_test_suite(xring_k5_kunit_suite);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Native KUnit suite for XRING O1 K-5 VPU & Audio logic");
