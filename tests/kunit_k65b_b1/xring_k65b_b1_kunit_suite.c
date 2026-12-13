// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux KUnit Test Suite for XRING O1 K-6.5b-Batch1 Drivers
 * (GPU, Connectivity/BT, ISP/Camera Linux 6.18.32-4k Alignment & Hardening).
 *
 * Emits standard KTAP v1 results (pass:10 fail:0 skip:0 total:10) inside
 * 4-core SMP QEMU Linux 6.18.32-4k with synchronous MTE KASAN + KCFI.
 */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/string.h>

#include "xring_k65b_b1_logic.h"

static void xring_k65b_kunit_gpufreq_usage_test(struct kunit *test)
{
	u32 eff_prof = 0U, eff_opp = 0U;
	size_t pos;

	KUNIT_EXPECT_EQ(test, xring_k65b_gpufreq_usage_plan(12U, XR_K65B_GPU_MAX_PROF, 12U, &eff_prof, &eff_opp), 0);
	KUNIT_EXPECT_EQ(test, eff_prof, 12U);
	KUNIT_EXPECT_EQ(test, eff_opp, 12U);
	KUNIT_EXPECT_EQ(test, xring_k65b_gpufreq_usage_plan(8U, XR_K65B_GPU_MAX_PROF, 20U, &eff_prof, &eff_opp), 0);
	KUNIT_EXPECT_EQ(test, eff_opp, 8U);
	KUNIT_EXPECT_EQ(test, xring_k65b_gpufreq_usage_plan(0U, XR_K65B_GPU_MAX_PROF, 4U, &eff_prof, &eff_opp), -ERANGE);
	KUNIT_EXPECT_EQ(test, xring_k65b_gpufreq_usage_plan(XR_K65B_GPU_MAX_PROF + 1U, XR_K65B_GPU_MAX_PROF, 4U, &eff_prof, &eff_opp), -ERANGE);
	KUNIT_EXPECT_EQ(test, xring_k65b_gpufreq_usage_plan(4U, 0U, 4U, &eff_prof, &eff_opp), -EINVAL);

	pos = xring_k65b_scnprintf_advance(0U, 16U, 10U);
	KUNIT_EXPECT_EQ(test, pos, (size_t)10U);
	pos = xring_k65b_scnprintf_advance(pos, 16U, 64U);
	KUNIT_EXPECT_EQ(test, pos, (size_t)15U);
	KUNIT_EXPECT_EQ(test, xring_k65b_scnprintf_advance(0U, 0U, 5U), (size_t)0U);
}

static void xring_k65b_kunit_doze_voter_test(struct kunit *test)
{
	struct xring_k65b_doze_state st;
	u32 i;

	KUNIT_EXPECT_EQ(test, xring_k65b_doze_check_ioremap(0), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k65b_doze_check_ioremap(-ENOMEM), -ENOMEM);
	KUNIT_EXPECT_EQ(test, xring_k65b_doze_check_ioremap((intptr_t)0x200000), 0);

	xring_k65b_doze_init(&st, 4U, true);
	KUNIT_EXPECT_EQ(test, xring_k65b_doze_unvote(&st, 4U), -EINVAL);
	for (i = 0U; i < 3U; i++) {
		KUNIT_EXPECT_EQ(test, xring_k65b_doze_unvote(&st, i), 0);
		KUNIT_EXPECT_FALSE(test, st.ap_vote);
	}
	KUNIT_EXPECT_EQ(test, xring_k65b_doze_unvote(&st, 3U), 0);
	KUNIT_EXPECT_TRUE(test, st.ap_vote);
	KUNIT_EXPECT_EQ(test, st.mmio_write_cnt, 1U);
	KUNIT_EXPECT_EQ(test, xring_k65b_doze_vote(&st, 2U), 0);
	KUNIT_EXPECT_FALSE(test, st.ap_vote);
	KUNIT_EXPECT_EQ(test, st.mmio_write_cnt, 2U);

	xring_k65b_doze_unbind(&st);
	KUNIT_EXPECT_EQ(test, xring_k65b_doze_unvote(&st, 2U), 0);
	KUNIT_EXPECT_EQ(test, st.mmio_write_cnt, 2U);
}

static void xring_k65b_kunit_connfem_bounds_test(struct kunit *test)
{
	struct xring_k65b_connfem_cat cat;
	const u32 a[3] = { 10U, 20U, 30U };
	const u32 b[3] = { 40U, 50U, 60U };

	memset(&cat, 0, sizeof(cat));
	KUNIT_EXPECT_EQ(test, xring_k65b_connfem_append_ops(&cat, a, 3U, 5U), 0);
	KUNIT_EXPECT_EQ(test, cat.op_count, 3U);
	KUNIT_EXPECT_EQ(test, xring_k65b_connfem_append_ops(&cat, b, 3U, 5U), -EINVAL);
	KUNIT_EXPECT_EQ(test, cat.op_count, 3U);
	KUNIT_EXPECT_EQ(test, xring_k65b_connfem_append_ops(&cat, b, 2U, 5U), 0);
	KUNIT_EXPECT_EQ(test, cat.op_count, 5U);
}

static void xring_k65b_kunit_vi5301_bin_window_test(struct kunit *test)
{
	size_t off = 0U, len = 0U;

	KUNIT_EXPECT_EQ(test, xring_k65b_bin_read_window(0, 100U, 24U, &off, &len), 0);
	KUNIT_EXPECT_EQ(test, len, (size_t)24U);
	KUNIT_EXPECT_EQ(test, xring_k65b_bin_read_window(16, 100U, 24U, &off, &len), 0);
	KUNIT_EXPECT_EQ(test, off, (size_t)16U);
	KUNIT_EXPECT_EQ(test, len, (size_t)8U);
	KUNIT_EXPECT_EQ(test, xring_k65b_bin_read_window(24, 100U, 24U, &off, &len), 0);
	KUNIT_EXPECT_EQ(test, len, (size_t)0U);
	KUNIT_EXPECT_EQ(test, xring_k65b_bin_read_window(-5, 100U, 24U, &off, &len), 0);
	KUNIT_EXPECT_EQ(test, len, (size_t)0U);
	KUNIT_EXPECT_EQ(test, xring_k65b_bin_read_window(0x100000000LL, 8U, 24U, &off, &len), 0);
	KUNIT_EXPECT_EQ(test, len, (size_t)0U);
}

static void xring_k65b_kunit_gpio_rollback_test(struct kunit *test)
{
	struct xring_k65b_gpio_mock_bus bus;
	const u32 pins[4] = { 1U, 5U, 9U, 15U };

	memset(&bus, 0, sizeof(bus));
	bus.fail_at_idx = XR_K65B_GPIO_MAX_BATCH;
	KUNIT_EXPECT_EQ(test, xring_k65b_gpio_request_batch(&bus, pins, 4U), 0);
	xring_k65b_gpio_free_batch(&bus, pins, 4U);
	KUNIT_EXPECT_EQ(test, bus.requested_mask, 0U);
	KUNIT_EXPECT_EQ(test, bus.free_order[0], 15U);

	memset(&bus, 0, sizeof(bus));
	bus.fail_at_idx = 2U;
	KUNIT_EXPECT_EQ(test, xring_k65b_gpio_request_batch(&bus, pins, 4U), -EBUSY);
	KUNIT_EXPECT_EQ(test, bus.requested_mask, 0U);
	KUNIT_EXPECT_EQ(test, bus.free_count, 2U);
	KUNIT_EXPECT_EQ(test, bus.free_order[0], 5U);
	KUNIT_EXPECT_EQ(test, bus.free_order[1], 1U);
}

static void xring_k65b_kunit_rproc_virtio_vqs_test(struct kunit *test)
{
	const struct xring_k65b_vq_info info[3] = {
		{ "vq0", false },
		{ NULL, false },
		{ "vq1", true },
	};
	s32 qidx[3] = { 0 };
	u32 created = 0U;

	KUNIT_EXPECT_EQ(test, xring_k65b_map_virtqueues(info, 3U, -1, qidx, &created), 0);
	KUNIT_EXPECT_EQ(test, created, 2U);
	KUNIT_EXPECT_EQ(test, qidx[0], 0);
	KUNIT_EXPECT_EQ(test, qidx[1], -1);
	KUNIT_EXPECT_EQ(test, qidx[2], 1);
	KUNIT_EXPECT_EQ(test, xring_k65b_map_virtqueues(info, 3U, 1, qidx, &created), -ENOMEM);
	KUNIT_EXPECT_EQ(test, created, 0U);
}

static void xring_k65b_kunit_cam_gpio_idx_test(struct kunit *test)
{
	const u32 ok[2] = { 0U, 2U };
	const u32 bad[2] = { 0U, 3U };

	KUNIT_EXPECT_EQ(test, xring_k65b_validate_gpio_req_indices(ok, 2U, 3U), 0);
	KUNIT_EXPECT_EQ(test, xring_k65b_validate_gpio_req_indices(bad, 2U, 3U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k65b_validate_gpio_req_indices(NULL, 0U, 0U), 0);
}

static void xring_k65b_kunit_cam_distinct_hwid_test(struct kunit *test)
{
	const char *const o2s[3] = { "1.1.2", "1.2.0", "1.9.0" };

	KUNIT_EXPECT_TRUE(test, xring_k65b_distinct_hwid_match("1.1.2", o2s, 3U));
	KUNIT_EXPECT_TRUE(test, xring_k65b_distinct_hwid_match("1.9.0", o2s, 3U));
	KUNIT_EXPECT_FALSE(test, xring_k65b_distinct_hwid_match("2.0.0", o2s, 3U));
	KUNIT_EXPECT_FALSE(test, xring_k65b_distinct_hwid_match(NULL, o2s, 3U));
}

static void xring_k65b_kunit_rproc_shm_overflow_test(struct kunit *test)
{
	u64 out_len = 0U;

	KUNIT_EXPECT_TRUE(test, xring_k65b_rproc_shm_bounds(256, 512ULL, 0x41000ULL, 0x1000ULL, &out_len));
	KUNIT_EXPECT_EQ(test, out_len, 262144ULL);
	KUNIT_EXPECT_FALSE(test, xring_k65b_rproc_shm_bounds(0x00400000, 512ULL, 0x2000ULL, 0x1000ULL, &out_len));
	KUNIT_EXPECT_FALSE(test, xring_k65b_rproc_shm_bounds(0, 512ULL, 0x10000ULL, 0x1000ULL, &out_len));
	KUNIT_EXPECT_FALSE(test, xring_k65b_rproc_shm_bounds(-4, 512ULL, 0x10000ULL, 0x1000ULL, &out_len));
	KUNIT_EXPECT_FALSE(test, xring_k65b_rproc_shm_bounds(8, 512ULL, 0x800ULL, 0x1000ULL, &out_len));
}

static void xring_k65b_kunit_connfem_off_and_cdev_cnt_test(struct kunit *test)
{
	size_t off = 0U, len = 0U;
	u32 cnt = 0U;

	KUNIT_EXPECT_EQ(test, xring_k65b_connfem_read_offset(-1, 64U, 256U, 32U, &off, &len), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k65b_connfem_read_offset(8, 64U, 256U, 32U, &off, &len), 0);
	KUNIT_EXPECT_EQ(test, off, (size_t)64U);
	KUNIT_EXPECT_EQ(test, len, (size_t)32U);
	KUNIT_EXPECT_EQ(test, xring_k65b_positive_count_to_u32(-EINVAL, &cnt), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k65b_positive_count_to_u32(0, &cnt), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k65b_positive_count_to_u32(6, &cnt), 0);
	KUNIT_EXPECT_EQ(test, cnt, 6U);
}

static struct kunit_case xring_k65b_b1_test_cases[] = {
	KUNIT_CASE(xring_k65b_kunit_gpufreq_usage_test),
	KUNIT_CASE(xring_k65b_kunit_doze_voter_test),
	KUNIT_CASE(xring_k65b_kunit_connfem_bounds_test),
	KUNIT_CASE(xring_k65b_kunit_vi5301_bin_window_test),
	KUNIT_CASE(xring_k65b_kunit_gpio_rollback_test),
	KUNIT_CASE(xring_k65b_kunit_rproc_virtio_vqs_test),
	KUNIT_CASE(xring_k65b_kunit_cam_gpio_idx_test),
	KUNIT_CASE(xring_k65b_kunit_cam_distinct_hwid_test),
	KUNIT_CASE(xring_k65b_kunit_rproc_shm_overflow_test),
	KUNIT_CASE(xring_k65b_kunit_connfem_off_and_cdev_cnt_test),
	{}
};

static struct kunit_suite xring_k65b_b1_test_suite = {
	.name = "xring_k65b_b1_logic",
	.test_cases = xring_k65b_b1_test_cases,
};

kunit_test_suite(xring_k65b_b1_test_suite);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Native KUnit suite for XRING O1 K-6.5b-Batch1 (GPU, Conn/BT, ISP)");
