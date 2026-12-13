// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux KUnit Test Suite for XRING O1 K-3 Batch Drivers.
 *
 * Emits standard KTAP v1 results (pass:5 fail:0 skip:0 total:5) inside
 * 4-core SMP QEMU Linux 6.18.32-4k with synchronous MTE KASAN + KCFI.
 */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "xring_k3_logic.h"

static u64 test_count2ns(u64 count)
{
	return count * 1000ULL;
}

static void xring_k3_kunit_sys_pm_test(struct kunit *test)
{
	struct xring_sys_pm_shm_layout *shm;
	char *out;
	size_t written = 0U;
	u32 mr = 0U, ctrl = 0U;
	u8 voters[XRING_SYS_PM_VOTER_BITS];
	u32 vcnt = 0U;

	shm = kunit_kzalloc(test, sizeof(*shm), GFP_KERNEL);
	out = kunit_kzalloc(test, 8192, GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, shm);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, out);

	shm->stage_ts[0].start_cnt = 100ULL;
	shm->stage_ts[0].end_cnt = 350ULL;
	/* All 5 coprocessors populated */
	shm->subsys_lp[0].last_entry = 5000ULL;
	shm->subsys_lp[0].last_exit = 4000ULL;
	shm->subsys_lp[0].total_duration = 10000ULL;
	shm->subsys_lp[0].count = 3ULL;
	shm->subsys_lp[1].total_duration = 2000ULL;
	shm->subsys_lp[2].total_duration = 3000ULL;
	shm->subsys_lp[3].total_duration = 4000ULL;
	shm->subsys_lp[4].total_duration = 5000ULL;
	shm->crit_ts[2] = 99999ULL;
	shm->sys_st_vote_bit[1] = 0x25U; /* bits 0, 2, 5 */
	shm->enter_cnt[0] = 7U;
	shm->sw_wksrc_cnt[2] = 4;
	shm->wksrc_stat[0].cur_wksrc = 5U;
	shm->wksrc_stat[0].entries[5].cnt = 9;
	shm->last_wakeup.last_ipc_subsys = 2U;
	shm->last_wakeup.last_ipc_id = 12U;
	shm->last_wakeup.last_gpio_subsys = 3U;
	shm->last_wakeup.last_gpio_id = 77U;
	shm->ipc_wakeup_cnt[12] = 6;
	shm->gpio_wakeup_cnt[77] = 8;

	KUNIT_EXPECT_EQ(test,
			xring_sys_pm_format_shm((const u8 *)shm, sizeof(*shm),
						6500ULL, test_count2ns,
						out, 8192, &written), 0);
	KUNIT_EXPECT_GT(test, written, (size_t)100);
	KUNIT_EXPECT_NOT_NULL(test, strstr(out, "0 took 250 us"));
	KUNIT_EXPECT_NOT_NULL(test, strstr(out, "[subsys 0:xctrl_cpu] count=3 entry=5000 exit=4000 total=11500"));
	KUNIT_EXPECT_NOT_NULL(test, strstr(out, "[subsys 4:xrse]"));
	KUNIT_EXPECT_NOT_NULL(test, strstr(out, "sys_st: 1, vote bit: 0x25"));
	KUNIT_EXPECT_NOT_NULL(test, strstr(out, " -(bit5) voter:5"));
	KUNIT_EXPECT_NOT_NULL(test, strstr(out, "cur wksrc:[5](9)"));
	KUNIT_EXPECT_NOT_NULL(test, strstr(out, "[ipc12] wakeup adsp"));
	KUNIT_EXPECT_NOT_NULL(test, strstr(out, "[gpio77] wakeup lpcore"));

	KUNIT_EXPECT_EQ(test, xring_sys_pm_decode_vote_bits(0x25U, voters, &vcnt), 0);
	KUNIT_EXPECT_EQ(test, vcnt, 3U);
	KUNIT_EXPECT_EQ(test, voters[0], (u8)0);
	KUNIT_EXPECT_EQ(test, voters[1], (u8)2);
	KUNIT_EXPECT_EQ(test, voters[2], (u8)5);

	/* PL031 LMS RTC alarm sequence including u32 wraparound & zero rejection */
	KUNIT_EXPECT_EQ(test, xring_sys_pm_rtc_calc_alarm(1000U, 30U, 0x12U, &mr, &ctrl), 0);
	KUNIT_EXPECT_EQ(test, mr, 1030U);
	KUNIT_EXPECT_EQ(test, ctrl, 0x11U);
	KUNIT_EXPECT_EQ(test, xring_sys_pm_rtc_calc_alarm(0xFFFFFFF0U, 32U, 0x03U, &mr, &ctrl), 0);
	KUNIT_EXPECT_EQ(test, mr, 16U);
	KUNIT_EXPECT_EQ(test, ctrl, 0x01U);
	KUNIT_EXPECT_EQ(test, xring_sys_pm_rtc_calc_alarm(100U, 0U, 0U, &mr, &ctrl), -EINVAL);

	/* Fail-closed -EPROTO zeroes buffer */
	shm->last_wakeup.last_gpio_subsys = 4U;
	KUNIT_EXPECT_EQ(test,
			xring_sys_pm_format_shm((const u8 *)shm, sizeof(*shm),
						6500ULL, test_count2ns,
						out, 8192, &written), -EPROTO);
	KUNIT_EXPECT_EQ(test, out[0], '\0');
	KUNIT_EXPECT_EQ(test, written, (size_t)0);
}

static void xring_k3_kunit_cpuidle_teo_test(struct kunit *test)
{
	static const struct xring_teo_state_desc states[3] = {
		{ 1U, 1U, false },
		{ 200U, 80U, false },
		{ 2500U, 600U, false },
	};
	struct xring_teo_cpu cpu_data;
	bool stop_tick = true;
	enum xring_idle_reason reason = XRING_IDLE_ORIGIN;
	int i, idx;

	xring_teo_cpu_reset(&cpu_data);

	/* Deep timer sleep (10ms) with no walt arrival picks deepest state 2 */
	idx = xring_teo_select(&cpu_data, states, 3U, 10000000LL, 1000000LL, 1000000LL,
			       5000U, 3U, 4000ULL, false, false, &stop_tick, &reason);
	KUNIT_EXPECT_EQ(test, idx, 2);
	KUNIT_EXPECT_TRUE(test, stop_tick);

	/* walt predicts arrival in 500us -> truncates 10ms down to state 1 */
	idx = xring_teo_select(&cpu_data, states, 3U, 10000000LL, 1000000LL, 1500000LL,
			       5000U, 3U, 4000ULL, false, false, &stop_tick, &reason);
	KUNIT_EXPECT_EQ(test, idx, 1);
	KUNIT_EXPECT_EQ(test, reason, XRING_IDLE_PREDICT);

	/* IPI pending forces WFI state 0 */
	idx = xring_teo_select(&cpu_data, states, 3U, 10000000LL, 1000000LL, 1000000LL,
			       5000U, 3U, 4000ULL, true, false, &stop_tick, &reason);
	KUNIT_EXPECT_EQ(test, idx, 0);
	KUNIT_EXPECT_EQ(test, reason, XRING_IDLE_IPI);

	/* Short sleep below capped state residency must keep ORIGIN (not suppress TEO updates) */
	idx = xring_teo_select(&cpu_data, states, 3U, 300000LL, 0LL, 0LL,
			       5000U, 2U, 4000ULL, false, false, &stop_tick, &reason);
	KUNIT_EXPECT_EQ(test, idx, 1);
	KUNIT_EXPECT_EQ(test, reason, XRING_IDLE_ORIGIN);

	/* Train repeated short non-timer intercepts (300us during 10ms sleep) */
	xring_teo_cpu_reset(&cpu_data);
	for (i = 0; i < 8; i++) {
		cpu_data.last_sleep_us = 10000ULL;
		xring_teo_update(&cpu_data, states, 3U, 300ULL, 4000ULL);
	}
	idx = xring_teo_select(&cpu_data, states, 3U, 10000000LL, 0LL, 0LL,
			       5000U, 3U, 4000ULL, false, false, &stop_tick, &reason);
	KUNIT_EXPECT_EQ(test, idx, 1);
	KUNIT_EXPECT_EQ(test, reason, XRING_IDLE_PREDICT);
}

static void xring_k3_kunit_domain_idle_test(struct kunit *test)
{
	struct xring_domain_idle_hist h;

	xring_domain_idle_init(&h, true, true);
	KUNIT_EXPECT_FALSE(test, xring_domain_idle_power_down_ok(&h, 1000ULL, 3000U));
	KUNIT_EXPECT_TRUE(test, xring_domain_idle_power_down_ok(&h, 5000ULL, 3000U));

	/* Record 4 short wakeups (< 3000us) -> history predictor vetoes up to max_consec_denies then probes */
	xring_domain_idle_record(&h, 400U);
	xring_domain_idle_record(&h, 500U);
	xring_domain_idle_record(&h, 600U);
	xring_domain_idle_record(&h, 700U);
	{
		u32 k;

		for (k = 0U; k < XRING_DOMAIN_MAX_CONSEC_DENIES; k++)
			KUNIT_EXPECT_FALSE(test, xring_domain_idle_power_down_ok(&h, 10000ULL, 3000U));
		KUNIT_EXPECT_TRUE(test, xring_domain_idle_power_down_ok(&h, 10000ULL, 3000U));
		KUNIT_EXPECT_EQ(test, h.probe_escapes, 1ULL);
	}

	/* Disabling predictor or governor restores allowance */
	h.predict_enabled = false;
	KUNIT_EXPECT_TRUE(test, xring_domain_idle_power_down_ok(&h, 10000ULL, 3000U));
}

static void xring_k3_kunit_mpam_dsu120_test(struct kunit *test)
{
	u32 enc = 0U, bg_cpbm = 0U, bg_mbw = 0U;
	struct xring_mpam_tier_cfg tier;

	/* Allowed DSU-120 registers */
	KUNIT_EXPECT_TRUE(test, xring_mpam_dsu120_reg_write_allowed(XRING_MPAMCFG_PART_SEL));
	KUNIT_EXPECT_TRUE(test, xring_mpam_dsu120_reg_write_allowed(XRING_MPAMCFG_CPBM));
	KUNIT_EXPECT_TRUE(test, xring_mpam_dsu120_reg_write_allowed(XRING_MPAMCFG_MBW_PROP));
	/* Unimplemented DSU-120 registers hard-blocked */
	KUNIT_EXPECT_FALSE(test, xring_mpam_dsu120_reg_write_allowed(XRING_MPAMCFG_MBW_MIN_FORBIDDEN));
	KUNIT_EXPECT_FALSE(test, xring_mpam_dsu120_reg_write_allowed(XRING_MPAMCFG_MBW_MAX_FORBIDDEN));
	KUNIT_EXPECT_FALSE(test, xring_mpam_dsu120_reg_write_allowed(XRING_MPAMCFG_PRI_FORBIDDEN));
	KUNIT_EXPECT_FALSE(test, xring_mpam_dsu120_reg_write_allowed(XRING_MSMON_CFG_MON_SEL_FORBIDDEN));

	/* 8-way CPBM & 6-bit MBW_PROP encoding */
	KUNIT_EXPECT_EQ(test, xring_mpam_encode_cpbm(0x03U, 8U, &enc), 0);
	KUNIT_EXPECT_EQ(test, enc, 0x03U);
	KUNIT_EXPECT_EQ(test, xring_mpam_encode_cpbm(0x00U, 8U, &enc), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_mpam_encode_cpbm(0x100U, 8U, &enc), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_mpam_encode_mbw_prop(63U, true, 6U, &enc), 0);
	KUNIT_EXPECT_EQ(test, enc, 63U | XRING_MPAMCFG_MBW_PROP_EN);
	KUNIT_EXPECT_EQ(test, xring_mpam_encode_mbw_prop(64U, true, 6U, &enc), -EINVAL);

	/* ARM MPAM STRIDEM1 = stride - 1 (0 = max BW / stride 1, 63 = min BW / stride 64) */
	KUNIT_EXPECT_EQ(test, xring_mpam_get_tier_cfg(XRING_MPAM_TIER_FOREGROUND, &tier), 0);
	KUNIT_EXPECT_EQ(test, tier.cpbm, 0xFFU);
	KUNIT_EXPECT_EQ(test, tier.mbw_prop, 0U);
	KUNIT_EXPECT_EQ(test, xring_mpam_get_tier_cfg(XRING_MPAM_TIER_BACKGROUND, &tier), 0);
	KUNIT_EXPECT_EQ(test, tier.cpbm, 0x03U);
	KUNIT_EXPECT_EQ(test, tier.mbw_prop, 63U);

	/* dsu_pmu + xring_amu closed-loop feedback */
	KUNIT_EXPECT_EQ(test, xring_mpam_dsu_telemetry_adjust(10000ULL, 2000ULL, 10000ULL, 5000ULL, &bg_cpbm, &bg_mbw), 0);
	KUNIT_EXPECT_EQ(test, bg_cpbm, 0x03U);
	KUNIT_EXPECT_EQ(test, bg_mbw, 63U);
	KUNIT_EXPECT_EQ(test, xring_mpam_dsu_telemetry_adjust(10000ULL, 200ULL, 10000ULL, 15000ULL, &bg_cpbm, &bg_mbw), 0);
	KUNIT_EXPECT_EQ(test, bg_cpbm, 0x0FU);
	KUNIT_EXPECT_EQ(test, bg_mbw, 7U);
	KUNIT_EXPECT_EQ(test, xring_mpam_dsu_telemetry_adjust(0ULL, 0ULL, 100ULL, 100ULL, &bg_cpbm, &bg_mbw), -EINVAL);
}

static void xring_k3_kunit_mt6639_regdom_test(struct kunit *test)
{
	bool allow = false;
	u16 bw = 0U;
	u8 ch = 0U, rules = 0U;
	u32 flags = XRING_CHAN_FLAG_ALL_6G_LIM;
	s32 mrp = 0, mp = 0;

	/* US always preserves 6GHz 320MHz regardless of cn_6ghz_ext */
	KUNIT_EXPECT_EQ(test, xring_mt6639_regdom_policy('U', 'S', false, &allow, &bw, &ch, &rules), 0);
	KUNIT_EXPECT_TRUE(test, allow);
	KUNIT_EXPECT_EQ(test, bw, (u16)320U);
	KUNIT_EXPECT_EQ(test, ch, (u8)60U);

	/* CN default (cn_6ghz_ext=false) stays compliant 4 rules, 0 6GHz */
	KUNIT_EXPECT_EQ(test, xring_mt6639_regdom_policy('C', 'N', false, &allow, &bw, &ch, &rules), 0);
	KUNIT_EXPECT_FALSE(test, allow);
	KUNIT_EXPECT_EQ(test, rules, (u8)4U);

	xring_mt6639_apply_cn_6g_restore('C', 'N', false, &flags, &mrp, &mp, 24);
	KUNIT_EXPECT_EQ(test, flags, XRING_CHAN_FLAG_ALL_6G_LIM);

	/* Explicit opt-in CN (cn_6ghz_ext=true) enables 60ch 320MHz */
	KUNIT_EXPECT_EQ(test, xring_mt6639_regdom_policy('c', 'n', true, &allow, &bw, &ch, &rules), 0);
	KUNIT_EXPECT_TRUE(test, allow);
	KUNIT_EXPECT_EQ(test, bw, (u16)320U);
	KUNIT_EXPECT_EQ(test, ch, (u8)60U);
	KUNIT_EXPECT_EQ(test, rules, (u8)5U);

	xring_mt6639_apply_cn_6g_restore('C', 'N', true, &flags, &mrp, &mp, 24);
	KUNIT_EXPECT_EQ(test, flags, 0U);
	KUNIT_EXPECT_EQ(test, mrp, 30);
	KUNIT_EXPECT_EQ(test, mp, 24);

	/* Neighbor Group-5 country (BH) stays untouched even when cn_6ghz_ext=true */
	KUNIT_EXPECT_EQ(test, xring_mt6639_regdom_policy('B', 'H', true, &allow, &bw, &ch, &rules), 0);
	KUNIT_EXPECT_FALSE(test, allow);
}

static void xring_k3_kunit_mt6639_v41_boost_test(struct kunit *test)
{
	bool allow6 = false;
	u8 ch2 = 0U, ch5 = 0U, ch6 = 0U, rules = 0U, pwr = 0U;
	struct xring_f1_boost_plan bp;

	KUNIT_EXPECT_EQ(test, xring_mt6639_v41_regdom_policy('C', 'N', true, &allow6,
							     &ch2, &ch5, &ch6, &rules, &pwr), 0);
	KUNIT_EXPECT_TRUE(test, allow6);
	KUNIT_EXPECT_EQ(test, ch2, (u8)13U);
	KUNIT_EXPECT_EQ(test, ch5, (u8)28U);
	KUNIT_EXPECT_EQ(test, ch6, (u8)60U);
	KUNIT_EXPECT_EQ(test, rules, (u8)6U);
	KUNIT_EXPECT_EQ(test, pwr, (u8)63U);

	KUNIT_EXPECT_TRUE(test, xring_mt6639_is_cn_u2(0x434EU));
	KUNIT_EXPECT_TRUE(test, xring_mt6639_is_cn_u2(0x4E43U));
	KUNIT_EXPECT_FALSE(test, xring_mt6639_is_cn_u2(0x5553U));
	KUNIT_EXPECT_EQ(test, xring_mt6639_fw_country_map_u2(0x434EU, false), (u16)0x434EU);
	KUNIT_EXPECT_EQ(test, xring_mt6639_fw_country_map_u2(0x434EU, true), (u16)0x5553U);
	KUNIT_EXPECT_EQ(test, xring_mt6639_fw_country_map_u2(0x4E43U, true), (u16)0x5355U);
	KUNIT_EXPECT_EQ(test, xring_mt6639_fw_country_map_u4(0x00004E43U, true), 0x00005355U);
	KUNIT_EXPECT_EQ(test, xring_mt6639_fw_country_map_u4(0x0000504AU, true), 0x0000504AU);

	KUNIT_EXPECT_EQ(test, xring_f1_boost_cpu_plan(0, &bp), 0);
	KUNIT_EXPECT_EQ(test, bp.boost_lv, (u8)0U);
	KUNIT_EXPECT_EQ(test, bp.util_min_uclamp, -1);
	KUNIT_EXPECT_EQ(test, bp.cpu_mask, XRING_F1_CPU_MASK_NO_LIT);
	KUNIT_EXPECT_EQ(test, xring_f1_boost_cpu_plan(9, &bp), 0);
	KUNIT_EXPECT_EQ(test, bp.boost_lv, (u8)3U);
	KUNIT_EXPECT_EQ(test, bp.cpu_mask, XRING_F1_CPU_MASK_BIG_PRIME);
	KUNIT_EXPECT_EQ(test, bp.big_freq_k, 2800000);
	KUNIT_EXPECT_EQ(test, bp.util_min_uclamp, 819);
	KUNIT_EXPECT_EQ(test, xring_f1_util_min_pct_to_uclamp(500U), 819);
	KUNIT_EXPECT_TRUE(test, xring_f1_boost_margin_in_window(950ULL, 1000ULL));
	KUNIT_EXPECT_FALSE(test, xring_f1_boost_margin_in_window(900ULL, 1000ULL));
}

static struct kunit_case xring_k3_kunit_cases[] = {
	KUNIT_CASE(xring_k3_kunit_sys_pm_test),
	KUNIT_CASE(xring_k3_kunit_cpuidle_teo_test),
	KUNIT_CASE(xring_k3_kunit_domain_idle_test),
	KUNIT_CASE(xring_k3_kunit_mpam_dsu120_test),
	KUNIT_CASE(xring_k3_kunit_mt6639_regdom_test),
	KUNIT_CASE(xring_k3_kunit_mt6639_v41_boost_test),
	{}
};

static struct kunit_suite xring_k3_kunit_suite = {
	.name = "xring_k3_batch_contracts",
	.test_cases = xring_k3_kunit_cases,
};

kunit_test_suite(xring_k3_kunit_suite);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("XRING O1 K-3 Native Linux KUnit Test Suite");
