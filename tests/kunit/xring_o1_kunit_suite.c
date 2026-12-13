// SPDX-License-Identifier: GPL-2.0-only
/*
 * Genuine Linux KUnit Test Suite for XRING O1 Core Contracts & Codecs (K-2).
 *
 * Emits standard KTAP v1 results when loaded alongside lib/kunit/kunit.ko
 * inside 4-core SMP QEMU Linux 6.18.32-4k.
 */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/slab.h>

#include "xring_o1_abi_contracts.h"
#include "xring_bbml2_policy.h"
#include "xring_protocol_codecs.h"

static void xring_kunit_bbml2_policy_test(struct kunit *test)
{
	const u64 bbm2 = 2ULL << XRING_MMFR2_BBM_SHIFT;
	const u64 bbm3 = 3ULL << XRING_MMFR2_BBM_SHIFT;
	const u32 dijun_midrs[10] = {
		XRING_O1_MIDR_A520_R0P1, XRING_O1_MIDR_A520_R0P1,
		XRING_O1_MIDR_A725_R0P1, XRING_O1_MIDR_A725_R0P1,
		XRING_O1_MIDR_A725_R0P1, XRING_O1_MIDR_A725_R0P1,
		XRING_O1_MIDR_A725_R0P1, XRING_O1_MIDR_A725_R0P1,
		XRING_O1_MIDR_X925_R0P1, XRING_O1_MIDR_X925_R0P1,
	};
	const u64 dijun_mmfr2[10] = {
		bbm2, bbm2, bbm2, bbm2, bbm2,
		bbm2, bbm2, bbm2, bbm2, bbm2,
	};

	KUNIT_EXPECT_FALSE(test, xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_X925_R0P1, bbm2));
	KUNIT_EXPECT_TRUE(test, xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_A725_R0P1, bbm2));
	KUNIT_EXPECT_FALSE(test, xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_A520_R0P1, bbm2));
	KUNIT_EXPECT_TRUE(test, xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_X925_R0P1, bbm3));
	KUNIT_EXPECT_FALSE(test, xring_system_supports_bbml2_noabort(dijun_midrs, dijun_mmfr2, 10));
	KUNIT_EXPECT_FALSE(test, xring_force_pte_mapping(false, false, false, true, false));
	KUNIT_EXPECT_TRUE(test, xring_force_pte_mapping(false, false, true, true, false));
}

static void xring_kunit_mpam_and_vpu_test(struct kunit *test)
{
	u8 *pool;
	bool healed = false;

	KUNIT_EXPECT_EQ(test, xring_mpam_validate_write(XRING_MPAMCFG_CPBM, 0xff, true), 0);
	KUNIT_EXPECT_EQ(test, xring_mpam_validate_write(XRING_MPAMCFG_MBW_PROP, 63, true), 0);
	KUNIT_EXPECT_EQ(test, xring_mpam_validate_write(XRING_MPAMCFG_MBW_MAX_FORBIDDEN, 1, true), -EOPNOTSUPP);
	KUNIT_EXPECT_EQ(test, xring_mpam_validate_write(XRING_MPAMCFG_CPBM, 0xff, false), -EPERM);

	pool = kunit_kzalloc(test, 4096, GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, pool);
	memset(pool, 0x5A, 4096);
	KUNIT_EXPECT_EQ(test, xring_vdec_heal_hw_build_id(pool, 4096, 0, XRING_VDEC_HW_BUILD_ID_VC9000D, &healed), 0);
	KUNIT_EXPECT_TRUE(test, healed);
	KUNIT_EXPECT_EQ(test, xring_vdec_heal_hw_build_id(pool, 4096, 0, XRING_VDEC_HW_BUILD_ID_VC9000D, &healed), 0);
	KUNIT_EXPECT_FALSE(test, healed);
}

static void xring_kunit_pm_shm_10seg_test(struct kunit *test)
{
	struct xring_sys_pm_shm_layout *pm_shm;
	struct xring_pm_shm_summary sum;

	pm_shm = kunit_kzalloc(test, sizeof(*pm_shm), GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, pm_shm);
	pm_shm->stage_ts[0].start_cnt = 100;
	pm_shm->stage_ts[0].end_cnt = 400;
	pm_shm->sw_wksrc_cnt[1] = 8;
	pm_shm->wksrc_stat[3].cur_wksrc = 6;
	pm_shm->wksrc_stat[3].entries[6].cnt = 11;
	pm_shm->last_wakeup.last_ipc_subsys = 2;
	pm_shm->last_wakeup.last_ipc_id = 15;

	KUNIT_EXPECT_EQ(test, xring_sys_pm_parse_shm((const u8 *)pm_shm, sizeof(*pm_shm), 1000, &sum), 0);
	KUNIT_EXPECT_EQ(test, sum.active_stages, 1U);
	KUNIT_EXPECT_EQ(test, sum.total_sw_wksrc, 8U);
	KUNIT_EXPECT_EQ(test, sum.wksrc_cur[3], 6U);
	KUNIT_EXPECT_EQ(test, sum.wksrc_total_cnt[3], 11U);

	pm_shm->last_wakeup.last_ipc_subsys = 4;
	KUNIT_EXPECT_EQ(test, xring_sys_pm_parse_shm((const u8 *)pm_shm, sizeof(*pm_shm), 1000, &sum), -EPROTO);
	KUNIT_EXPECT_EQ(test, sum.active_stages, 0U);
	KUNIT_EXPECT_EQ(test, sum.total_sw_wksrc, 0U);
}

static void xring_kunit_shub_ring_wrap_test(struct kunit *test)
{
	u8 *shm;
	struct xring_shub_ring ring;
	u8 pkt[48], out[64];
	u32 out_len = 0, out_seq = 0;
	u32 s;

	shm = kunit_kzalloc(test, XRING_SHUB_SHM_HDR_SIZE + 280, GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, shm);
	KUNIT_ASSERT_EQ(test, xring_shub_ring_init(&ring, shm, XRING_SHUB_SHM_HDR_SIZE + 280, true), 0);

	for (s = 1; s <= 3; s++) {
		memset(pkt, (int)s, sizeof(pkt));
		KUNIT_EXPECT_EQ(test, xring_shub_ring_push(&ring, pkt, sizeof(pkt), s), 0);
	}
	KUNIT_EXPECT_EQ(test, xring_shub_ring_push(&ring, pkt, sizeof(pkt), 4), -ENOSPC);

	/* Advance read_pos to tail wrap marker while refilling ring to exact capacity */
	for (s = 1; s <= 3; s++) {
		KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq), 0);
		KUNIT_EXPECT_EQ(test, out_seq, s);
		memset(pkt, (int)(s + 3), sizeof(pkt));
		KUNIT_EXPECT_EQ(test, xring_shub_ring_push(&ring, pkt, sizeof(pkt), s + 3), 0);
	}
	/* wpos == rpos == 240: must reject -ENOSPC without overwriting pkt #4 */
	KUNIT_EXPECT_EQ(test, xring_shub_ring_push(&ring, pkt, sizeof(pkt), 7), -ENOSPC);
	for (s = 4; s <= 6; s++) {
		KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq), 0);
		KUNIT_EXPECT_EQ(test, out_seq, s);
		KUNIT_EXPECT_EQ(test, out[0], (u8)s);
	}
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq), -ENODATA);
}

static void xring_kunit_shub_corrupt_cap_test(struct kunit *test)
{
	static const u32 bad_caps[] = {
		0U, 1U, 16U, (u32)sizeof(struct xring_shub_shm_pkt_hdr) - 1U,
	};
	u8 *shm;
	struct xring_shub_ring ring;
	struct xring_shub_shm_manager mgr;
	struct xring_shub_shm_pkt_hdr fake_hdr;
	u8 pkt[16], out[64];
	u32 out_len = 0, out_seq = 0;
	size_t i;

	shm = kunit_kzalloc(test, XRING_SHUB_SHM_HDR_SIZE + 128, GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, shm);
	memset(pkt, 0x33, sizeof(pkt));

	for (i = 0; i < ARRAY_SIZE(bad_caps); i++) {
		memset(shm, 0xCC, XRING_SHUB_SHM_HDR_SIZE + 128);
		KUNIT_ASSERT_EQ(test, xring_shub_ring_init(&ring, shm, XRING_SHUB_SHM_HDR_SIZE + 128, true), 0);
		memset(&fake_hdr, 0, sizeof(fake_hdr));
		fake_hdr.magic = XRING_SHUB_PKT_MAGIC;
		fake_hdr.data_len = 48U;
		fake_hdr.seq_or_type = 9U;
		memcpy(shm + XRING_SHUB_SHM_HDR_SIZE, &fake_hdr, sizeof(fake_hdr));
		shm[XRING_SHUB_SHM_HDR_SIZE + sizeof(fake_hdr)] = 0xA5U;

		memcpy(&mgr, shm, sizeof(mgr));
		mgr.buffer_size = bad_caps[i];
		mgr.write_pos = 0U;
		mgr.read_pos = 0U;
		mgr.write_cnt = 1U;
		mgr.read_cnt = 0U;
		mgr.shub_init_ready = 1U;
		memcpy(shm, &mgr, sizeof(mgr));

		KUNIT_EXPECT_EQ(test, xring_shub_ring_push(&ring, pkt, sizeof(pkt), 1U), -EINVAL);
		KUNIT_EXPECT_EQ(test, shm[XRING_SHUB_SHM_HDR_SIZE + sizeof(fake_hdr)], (u8)0xA5U);
		memset(out, 0x5A, sizeof(out));
		out_len = 0xDEADU;
		KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq), -EINVAL);
		KUNIT_EXPECT_EQ(test, out[0], (u8)0x5AU);
		KUNIT_EXPECT_EQ(test, out_len, 0xDEADU);
	}

	/* Boundary buffer_size == sizeof(pkt_hdr) (32B): zero payload room, zero u32 underflow */
	KUNIT_ASSERT_EQ(test, xring_shub_ring_init(&ring, shm, XRING_SHUB_SHM_HDR_SIZE + 128, true), 0);
	memset(&fake_hdr, 0, sizeof(fake_hdr));
	fake_hdr.magic = XRING_SHUB_PKT_MAGIC;
	fake_hdr.data_len = 1U;
	memcpy(shm + XRING_SHUB_SHM_HDR_SIZE, &fake_hdr, sizeof(fake_hdr));
	memcpy(&mgr, shm, sizeof(mgr));
	mgr.buffer_size = (u32)sizeof(struct xring_shub_shm_pkt_hdr);
	mgr.write_cnt = 1U;
	mgr.read_cnt = 0U;
	mgr.shub_init_ready = 1U;
	memcpy(shm, &mgr, sizeof(mgr));
	KUNIT_EXPECT_EQ(test, xring_shub_ring_push(&ring, pkt, 1U, 2U), -ENOMEM);
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq), -EFAULT);

	/* OOB read_pos (>= data_cap), inverted counters, double wrap drain, and UINT32_MAX overflow */
	memset(shm, 0, XRING_SHUB_SHM_HDR_SIZE + 128);
	KUNIT_ASSERT_EQ(test, xring_shub_ring_init(&ring, shm, XRING_SHUB_SHM_HDR_SIZE + 128, true), 0);
	KUNIT_EXPECT_EQ(test, xring_shub_ring_push(&ring, pkt, 4U, 10U), 0);
	memcpy(&mgr, shm, sizeof(mgr));
	mgr.read_pos = 0xDEADBEEFU;
	mgr.write_pos = 0x9999U;
	memcpy(shm, &mgr, sizeof(mgr));
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq), -EFAULT);
	memcpy(&mgr, shm, sizeof(mgr));
	KUNIT_EXPECT_EQ(test, mgr.read_pos, 0U);
	KUNIT_EXPECT_EQ(test, mgr.write_pos, 0U);

	mgr.write_cnt = 1U;
	mgr.read_cnt = 4U;
	memcpy(shm, &mgr, sizeof(mgr));
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq), -EFAULT);

	memset(&fake_hdr, 0, sizeof(fake_hdr));
	fake_hdr.magic = XRING_SHUB_PKT_MAGIC;
	fake_hdr.wrap_marker = XRING_SHUB_PKT_WRAP_MARKER;
	memcpy(shm + XRING_SHUB_SHM_HDR_SIZE + 0U, &fake_hdr, sizeof(fake_hdr));
	memcpy(shm + XRING_SHUB_SHM_HDR_SIZE + 96U, &fake_hdr, sizeof(fake_hdr));
	mgr.read_pos = 96U;
	mgr.write_pos = 32U;
	mgr.write_cnt = 1U;
	mgr.read_cnt = 0U;
	memcpy(shm, &mgr, sizeof(mgr));
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq), -EFAULT);
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq), -ENODATA);

	mgr.write_cnt = 0xFFFFFFFFU;
	mgr.read_cnt = 0xFFFFFFFFU;
	memcpy(shm, &mgr, sizeof(mgr));
	KUNIT_EXPECT_EQ(test, xring_shub_ring_push(&ring, pkt, 4U, 11U), -EOVERFLOW);
}

static struct kunit_case xring_o1_kunit_cases[] = {
	KUNIT_CASE(xring_kunit_bbml2_policy_test),
	KUNIT_CASE(xring_kunit_mpam_and_vpu_test),
	KUNIT_CASE(xring_kunit_pm_shm_10seg_test),
	KUNIT_CASE(xring_kunit_shub_ring_wrap_test),
	KUNIT_CASE(xring_kunit_shub_corrupt_cap_test),
	{}
};

static struct kunit_suite xring_o1_kunit_suite = {
	.name = "xring_o1_core_contracts",
	.test_cases = xring_o1_kunit_cases,
};

kunit_test_suite(xring_o1_kunit_suite);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("XRING O1 K-2 Native Linux KUnit Test Suite");
