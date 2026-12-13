// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux KUnit Test Suite for XRING O1 K-6.5b-Batch3A Drivers
 * (Touch/TEE/HPC, Power/PD/USB, SoC/Bus/DFX).
 *
 * Emits standard KTAP v1 results inside 4-core SMP QEMU Linux 6.18.32-4k
 * with synchronous MTE KASAN + KCFI.
 */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/string.h>

#include "xring_k65b_b3a_logic.h"

static void xring_b3a_kunit_dump_append_test(struct kunit *test)
{
	char buf[12];
	size_t pos = 0U;

	memset(buf, 0x5A, sizeof(buf));
	KUNIT_EXPECT_EQ(test, xring_b3a_dump_append(buf, sizeof(buf), &pos, "BOOT:", 5U), (size_t)5U);
	KUNIT_EXPECT_EQ(test, pos, (size_t)5U);
	KUNIT_EXPECT_STREQ(test, buf, "BOOT:");
	KUNIT_EXPECT_EQ(test, xring_b3a_dump_append(buf, sizeof(buf), &pos, "1234567890", 10U), (size_t)6U);
	KUNIT_EXPECT_EQ(test, pos, (size_t)11U);
	KUNIT_EXPECT_STREQ(test, buf, "BOOT:123456");
	KUNIT_EXPECT_EQ(test, xring_b3a_dump_append(buf, sizeof(buf), &pos, "X", 1U), (size_t)0U);
	KUNIT_EXPECT_EQ(test, xring_b3a_dump_append(buf, 0U, &pos, "X", 1U), (size_t)0U);
}

static void xring_b3a_kunit_dmd_registry_test(struct kunit *test)
{
	struct xring_b3a_dmd_reg reg;
	u32 s0 = 99U, t0 = 0U, s1 = 99U, t1 = 0U, s2 = 99U, t2 = 0U;
	size_t avail = 0U;

	memset(&reg, 0, sizeof(reg));
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_register(&reg, NULL, 64U, &s0, &t0), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_register(&reg, "noc", 1U, &s0, &t0), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_register(&reg, "noc", 64U, &s0, &t0), 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_register(&reg, "lpctrl", 32U, &s1, &t1), 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_unregister(&reg, s0, t0 + 1U), -ENOENT);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_unregister(&reg, s0, t0), 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_register(&reg, "lpctrl", 32U, &s2, &t2), -EEXIST);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_register(&reg, "wdt", 16U, &s2, &t2), 0);
	KUNIT_EXPECT_EQ(test, s2, 0U);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_record_len(&reg, s2, -1, &avail), -E2BIG);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_record_len(&reg, s2, 16, &avail), -E2BIG);
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_record_len(&reg, s2, 15, &avail), 0);
	reg.exiting = true;
	KUNIT_EXPECT_EQ(test, xring_b3a_dmd_register(&reg, "new", 16U, &s0, &t0), -EINVAL);
}

static void xring_b3a_kunit_xm_power_rate_test(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3a_xm_power_safe_rate(1000U, 0U, 100U), (u64)0U);
	KUNIT_EXPECT_EQ(test, xring_b3a_xm_power_safe_rate(1000U, 50U, 0U), (u64)0U);
	KUNIT_EXPECT_EQ(test, xring_b3a_xm_power_safe_rate(250U, 1000U, 100U), (u64)25U);
	KUNIT_EXPECT_GT(test, xring_b3a_xm_power_safe_rate(U64_MAX - 10U, 1000U, 100U), (u64)0U);
}

static void xring_b3a_kunit_ocm_lock_balance_test(struct kunit *test)
{
	int depth = 0;

	KUNIT_EXPECT_EQ(test, xring_b3a_ocm_free_locked(false, false, &depth), -ENODEV);
	KUNIT_EXPECT_EQ(test, depth, 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_ocm_free_locked(true, false, &depth), -ENOENT);
	KUNIT_EXPECT_EQ(test, depth, 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_ocm_free_locked(true, true, &depth), 0);
	KUNIT_EXPECT_EQ(test, depth, 0);
}

static void xring_b3a_kunit_ptr_errno_test(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3a_ptr_or_errno(true, false, 0, -ENOMEM), -ENOMEM);
	KUNIT_EXPECT_EQ(test, xring_b3a_ptr_or_errno(true, false, 0, -ENODEV), -ENODEV);
	KUNIT_EXPECT_EQ(test, xring_b3a_ptr_or_errno(false, true, -EPROBE_DEFER, -ENODEV), -EPROBE_DEFER);
	KUNIT_EXPECT_EQ(test, xring_b3a_ptr_or_errno(false, false, 0, -ENOMEM), 0);
}

static void xring_b3a_kunit_syna_rawdiff_test(struct kunit *test)
{
	u32 sel = 0U;

	KUNIT_EXPECT_EQ(test, xring_b3a_syna_select_rawdiff(XR_B3A_SYNA_TEST_PT85, true, false, &sel), 0);
	KUNIT_EXPECT_EQ(test, sel, XR_B3A_SYNA_TEST_PT85);
	KUNIT_EXPECT_EQ(test, xring_b3a_syna_select_rawdiff(XR_B3A_SYNA_TEST_PT86, false, true, &sel), 0);
	KUNIT_EXPECT_EQ(test, sel, XR_B3A_SYNA_TEST_PT86);
	KUNIT_EXPECT_EQ(test, xring_b3a_syna_select_rawdiff(99U, true, true, &sel), -EINVAL);
}

static void xring_b3a_kunit_fts_hex_test(struct kunit *test)
{
	size_t out_b = 0U;

	KUNIT_EXPECT_EQ(test, xring_b3a_fts_hex_format_len(-1, 64U, &out_b), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_fts_hex_format_len(22, 64U, &out_b), -EOVERFLOW);
	KUNIT_EXPECT_EQ(test, xring_b3a_fts_hex_format_len(21, 64U, &out_b), 0);
	KUNIT_EXPECT_EQ(test, out_b, (size_t)63U);
}

static void xring_b3a_kunit_teardown_and_helpers_test(struct kunit *test)
{
	const u8 good[] = {
		XR_B3A_TD_DEREGISTER_DEV,
		XR_B3A_TD_STOP_TIMER_OR_WORK,
		XR_B3A_TD_STOP_KTHREAD,
		XR_B3A_TD_PUT_TASK,
		XR_B3A_TD_DESTROY_RESOURCES,
	};
	const u8 bad[] = {
		XR_B3A_TD_DESTROY_RESOURCES,
		XR_B3A_TD_DEREGISTER_DEV,
	};

	KUNIT_EXPECT_TRUE(test, xring_b3a_teardown_order_valid(good, sizeof(good)));
	KUNIT_EXPECT_FALSE(test, xring_b3a_teardown_order_valid(bad, sizeof(bad)));
	KUNIT_EXPECT_EQ(test, xring_b3a_rndis_ida_valid(0), 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_rndis_ida_valid(999), 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_rndis_ida_valid(1000), -ENOSPC);
	KUNIT_EXPECT_FALSE(test, xring_b3a_spi_xfer_dma_mapped(false, false));
	KUNIT_EXPECT_TRUE(test, xring_b3a_spi_xfer_dma_mapped(true, false));
	KUNIT_EXPECT_TRUE(test, xring_b3a_spi_xfer_dma_mapped(false, true));
}

static void xring_b3a_kunit_tui_ack_and_font_test(struct kunit *test)
{
	size_t cp = 0U;
	bool done = false;

	KUNIT_EXPECT_EQ(test, xring_b3a_tui_ack_len_valid(XR_B3A_TUI_RSP_SIZE, XR_B3A_TUI_RSP_SIZE), 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_tui_ack_len_valid(4096U, XR_B3A_TUI_RSP_SIZE), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_tui_font_slice(-1, 65536U, 0U, 4096U, &cp, &done), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_tui_font_slice(70000, 65536U, 0U, 4096U, &cp, &done), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_tui_font_slice(4096, 65536U, 4096U, 64U, &cp, &done), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_tui_font_slice(4096, 65536U, 3000U, 4096U, &cp, &done), 0);
	KUNIT_EXPECT_EQ(test, cp, (size_t)1096U);
	KUNIT_EXPECT_TRUE(test, done);
}

static void xring_b3a_kunit_mmap_wrap_test(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3a_mmap_pages_valid(0x80000000ULL, true, 65536U, 0U, 16U, 12U), 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_mmap_pages_valid(0ULL, true, 65536U, 0U, 1U, 12U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_mmap_pages_valid(0ULL, false, 65536U, U64_MAX - 2ULL, 4U, 12U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_mmap_pages_valid(0ULL, false, 65536U, 12U, 5U, 12U), -EINVAL);
}

static void xring_b3a_kunit_refcount_uaf_test(struct kunit *test)
{
	struct xring_b3a_ref_node n;

	xring_b3a_ref_init(&n, true);
	KUNIT_EXPECT_TRUE(test, xring_b3a_ref_get(&n));
	KUNIT_EXPECT_FALSE(test, xring_b3a_ref_unlink_once(&n));
	KUNIT_EXPECT_FALSE(test, n.freed);
	KUNIT_EXPECT_FALSE(test, xring_b3a_ref_unlink_once(&n));
	KUNIT_EXPECT_TRUE(test, xring_b3a_ref_put(&n));
	KUNIT_EXPECT_TRUE(test, n.freed);
	KUNIT_EXPECT_FALSE(test, xring_b3a_ref_get(&n));
}

static void xring_b3a_kunit_fts_ab_hwinfo_rpmsg_test(struct kunit *test)
{
	size_t out_c = 0U;

	KUNIT_EXPECT_EQ(test, xring_b3a_fts_proc_slice(-1, 100, 64U, 1024U, true, &out_c), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_fts_proc_slice(10, 100, 8U, 1024U, true, &out_c), 0);
	KUNIT_EXPECT_EQ(test, out_c, (size_t)8U);
	KUNIT_EXPECT_EQ(test, xring_b3a_ab_slot_validate_write(32U, 32U, 0U, 1U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_ab_slot_validate_write(3U, 32U, 99U, 1U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_ab_slot_validate_write(3U, 32U, 1U, 0U), 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_hwinfo_can_append(4094U, 1U, 4096U), -ENOSPC);
	KUNIT_EXPECT_EQ(test, xring_b3a_hwinfo_can_append(4090U, 4U, 4096U), 0);
	KUNIT_EXPECT_EQ(test, xring_b3a_rpmsg_write_len_valid(0U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_rpmsg_write_len_valid(65537U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_rpmsg_write_len_valid(65536U), 0);
}

static void xring_b3a_kunit_tcpc_trng_dfx_test(struct kunit *test)
{
	const u8 one[1] = { 0x5CU };
	const u8 two[2] = { 0x78U, 0x56U };
	u32 s1 = 0U, s2 = 0U;
	size_t n1 = 0U, n2 = 0U;

	KUNIT_EXPECT_EQ(test, xring_b3a_tcpc_peek_log_val(one, 1), (u16)0x005CU);
	KUNIT_EXPECT_EQ(test, xring_b3a_tcpc_peek_log_val(two, 2), (u16)0x5678U);
	KUNIT_EXPECT_EQ(test, xring_b3a_tcpc_peek_log_val(NULL, 2), (u16)0U);
	KUNIT_EXPECT_EQ(test, xring_b3a_fastbootlog_range_valid(0x3FFF0U, 0x10U, 0x40000U, 20U, &s1, &s2), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_fastbootlog_range_valid(0x3FFE0U, 0x10U, 0x40000U, 20U, &s1, &s2), 0);
	KUNIT_EXPECT_EQ(test, s1, (u32)0x0CU);
	KUNIT_EXPECT_EQ(test, s2, (u32)0x10U);
	KUNIT_EXPECT_EQ(test, xring_b3a_mdr_dump_slice(-1, 16U, 4096U, 2048U, &n1, &n2), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3a_mdr_dump_slice(4090, 16U, 4096U, 2048U, &n1, &n2), 0);
	KUNIT_EXPECT_EQ(test, n1, (size_t)6U);
	KUNIT_EXPECT_EQ(test, n2, (size_t)10U);
	KUNIT_EXPECT_EQ(test, xring_b3a_trng_validate_msg(false, 0, 0ULL, 1ULL, 0ULL, 0ULL, 0ULL), -ENODEV);
	KUNIT_EXPECT_EQ(test, xring_b3a_trng_validate_msg(true, -EAGAIN, 0ULL, 1ULL, 0ULL, 0ULL, 0ULL), -EAGAIN);
	KUNIT_EXPECT_EQ(test, xring_b3a_trng_validate_msg(true, 0, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL), -EIO);
	KUNIT_EXPECT_EQ(test, xring_b3a_trng_validate_msg(true, 0, 0ULL, 0x1ULL, 0ULL, 0ULL, 0ULL), 0);
}

static void xring_b3a_kunit_tui_r7_bounds_test(struct kunit *test)
{
	size_t cp = 0U;
	bool done = false;
	u64 fb = 0ULL;

	KUNIT_EXPECT_EQ(test, xring_b3a_tui_font_slice_bounded(4096, 8192U, 0U, 4096U, 256U, &cp, &done), 0);
	KUNIT_EXPECT_EQ(test, cp, (size_t)256U);
	KUNIT_EXPECT_FALSE(test, done);
	KUNIT_EXPECT_EQ(test, xring_b3a_tui_display_buf_size(1440ULL, 3200ULL, &fb), 0);
	KUNIT_EXPECT_EQ(test, fb, (u64)18432000ULL);
	KUNIT_EXPECT_EQ(test, xring_b3a_tui_display_buf_size(0x100000001ULL, 0x100000001ULL, &fb), -EOVERFLOW);
	KUNIT_EXPECT_EQ(test, xring_b3a_tui_display_buf_size(0x4000000000000001ULL, 1ULL, &fb), -EOVERFLOW);
}

static struct kunit_case xring_k65b_b3a_cases[] = {
	KUNIT_CASE(xring_b3a_kunit_dump_append_test),
	KUNIT_CASE(xring_b3a_kunit_dmd_registry_test),
	KUNIT_CASE(xring_b3a_kunit_xm_power_rate_test),
	KUNIT_CASE(xring_b3a_kunit_ocm_lock_balance_test),
	KUNIT_CASE(xring_b3a_kunit_ptr_errno_test),
	KUNIT_CASE(xring_b3a_kunit_syna_rawdiff_test),
	KUNIT_CASE(xring_b3a_kunit_fts_hex_test),
	KUNIT_CASE(xring_b3a_kunit_teardown_and_helpers_test),
	KUNIT_CASE(xring_b3a_kunit_tui_ack_and_font_test),
	KUNIT_CASE(xring_b3a_kunit_mmap_wrap_test),
	KUNIT_CASE(xring_b3a_kunit_refcount_uaf_test),
	KUNIT_CASE(xring_b3a_kunit_fts_ab_hwinfo_rpmsg_test),
	KUNIT_CASE(xring_b3a_kunit_tcpc_trng_dfx_test),
	KUNIT_CASE(xring_b3a_kunit_tui_r7_bounds_test),
	{}
};

static struct kunit_suite xring_k65b_b3a_suite = {
	.name = "xring_k65b_b3a_logic",
	.test_cases = xring_k65b_b3a_cases,
};

kunit_test_suite(xring_k65b_b3a_suite);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Native KUnit suite for XRING O1 K-6.5b-Batch3A");
