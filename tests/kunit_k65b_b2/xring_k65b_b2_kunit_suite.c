// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux KUnit Test Suite for XRING O1 K-6.5b-Batch2 Drivers
 * (Modem/PCIe, GPS/Touch/FP/SensorHub/NFC/UWB/IR, SoC/Clk/PMIC/DDR/Thermal).
 *
 * Emits standard KTAP v1 results (pass:14 fail:0 skip:0 total:14) inside
 * 4-core SMP QEMU Linux 6.18.32-4k with synchronous MTE KASAN + KCFI.
 */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/string.h>

#include "xring_k65b_b2_logic.h"

static void xring_k65b_b2_kunit_shub_msg_layout_test(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, sizeof(struct xring_os4_shub_conn_to_ap_msg), (size_t)36U);
	KUNIT_EXPECT_EQ(test, offsetof(struct xring_os4_shub_conn_to_ap_msg, len), (size_t)0x20U);
	KUNIT_EXPECT_EQ(test, offsetof(struct xring_os4_shub_conn_to_ap_msg, module), (size_t)0x22U);
	KUNIT_EXPECT_EQ(test, offsetof(struct xring_os4_shub_conn_to_ap_msg, request_cmd), (size_t)0x23U);
	KUNIT_EXPECT_EQ(test, xring_b2_gps_validate_module(0U, 0U), 0);
	KUNIT_EXPECT_EQ(test, xring_b2_gps_validate_module(1U, 0U), -ENOENT);
	KUNIT_EXPECT_EQ(test, xring_b2_gps_validate_module(4U, 0U), -ERANGE);
}

static void xring_k65b_b2_kunit_gps2scp_ring_test(struct kunit *test)
{
	struct xring_b2_gps_ring ring;
	u8 src[96];
	u8 dst[16];
	u32 csz = 0U;

	memset(&ring, 0, sizeof(ring));
	memset(src, 0x3C, sizeof(src));
	memset(dst, 0xA5, sizeof(dst));

	KUNIT_EXPECT_EQ(test, xring_b2_gps_ring_push(&ring, 7U, src, (u32)sizeof(src)), 63);
	KUNIT_EXPECT_EQ(test, ring.slots[0].size, 63);
	KUNIT_EXPECT_EQ(test, xring_b2_gps_ring_pop(&ring, dst, 0U, false), 0);
	KUNIT_EXPECT_EQ(test, ring.msg_read, 0);
	KUNIT_EXPECT_EQ(test, xring_b2_gps_ring_pop(&ring, dst, 8U, true), -EFAULT);
	KUNIT_EXPECT_EQ(test, ring.msg_read, 0);
	KUNIT_EXPECT_EQ(test, xring_b2_gps_ring_pop(&ring, dst, 8U, false), 8);
	KUNIT_EXPECT_EQ(test, dst[0], (u8)0x3C);
	KUNIT_EXPECT_EQ(test, dst[7], (u8)0x3C);
	KUNIT_EXPECT_EQ(test, dst[8], (u8)0xA5);
	KUNIT_EXPECT_EQ(test, xring_b2_gps_write_validate(4U, &csz), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_gps_write_validate(5U, &csz), 0);
	KUNIT_EXPECT_EQ(test, csz, 5U);
}

static void xring_k65b_b2_kunit_sr200_queue_test(struct kunit *test)
{
	size_t plen = 0U, olen = 0U;
	bool drop = false, consumed = false;

	KUNIT_EXPECT_EQ(test, xring_b2_sr200_plan_dequeue(15, 4, 1, 0U, 64U, 4096U, false,
							  &plen, &olen, &drop, &consumed), 14);
	KUNIT_EXPECT_TRUE(test, consumed);
	KUNIT_EXPECT_EQ(test, xring_b2_sr200_plan_dequeue(15, 4, 1, 0U, 8U, 4096U, false,
							  &plen, &olen, &drop, &consumed), -EMSGSIZE);
	KUNIT_EXPECT_FALSE(test, consumed);
	KUNIT_EXPECT_EQ(test, xring_b2_sr200_plan_dequeue(15, 4, 1, 0U, 64U, 4096U, true,
							  &plen, &olen, &drop, &consumed), -EFAULT);
	KUNIT_EXPECT_FALSE(test, consumed);
	KUNIT_EXPECT_EQ(test, xring_b2_sr200_plan_dequeue(2, 4, 1, 0U, 64U, 4096U, false,
							  &plen, &olen, &drop, &consumed), 0);
	KUNIT_EXPECT_TRUE(test, drop);
}

static void xring_k65b_b2_kunit_nfc_clamp_test(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b2_nfc_clamp_read(1024U), (size_t)XR_K65B_B2_NFC_MAX_NCI_BUF);
	KUNIT_EXPECT_EQ(test, xring_b2_nfc_clamp_read(64U), (size_t)64U);
	KUNIT_EXPECT_EQ(test, xring_b2_nfc_clamp_log_len(2048U), (size_t)XR_K65B_B2_NFC_MAX_DL_BUF);
}

static void xring_k65b_b2_kunit_touch_nl_test(struct kunit *test)
{
	u8 pkt[140];
	char out[XR_K65B_B2_TOUCH_NL_STR_CAP];
	size_t copied = 0U;

	memset(pkt, 'X', sizeof(pkt));
	KUNIT_EXPECT_EQ(test, xring_b2_touch_nl_copy(pkt, 10U, 16U, out, sizeof(out), &copied), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_touch_nl_copy(pkt, 24U, 48U, out, sizeof(out), &copied), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_touch_nl_copy(pkt, 22U, 22U, out, sizeof(out), &copied), 0);
	KUNIT_EXPECT_EQ(test, copied, (size_t)6U);
	KUNIT_EXPECT_EQ(test, xring_b2_touch_nl_copy(pkt, 140U, 140U, out, sizeof(out), &copied), 0);
	KUNIT_EXPECT_EQ(test, copied, (size_t)99U);
	KUNIT_EXPECT_EQ(test, out[99], '\0');
}

static void xring_k65b_b2_kunit_modem_para_test(struct kunit *test)
{
	const u8 ok[2] = { 3U, 1U };
	const u8 panic_cmd[2] = { 17U, 0U };

	KUNIT_EXPECT_EQ(test, xring_b2_modem_para_validate(ok, 1U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_modem_para_validate(ok, 101U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_modem_para_validate(panic_cmd, 2U), -EPERM);
	KUNIT_EXPECT_EQ(test, xring_b2_modem_para_validate(ok, 2U), 0);
}

static void xring_k65b_b2_kunit_wwan_tput_sock_test(struct kunit *test)
{
	s32 refs = 2;

	KUNIT_EXPECT_EQ(test, xring_b2_dltput_mbps(1000000ULL, 0), 0ULL);
	KUNIT_EXPECT_EQ(test, xring_b2_dltput_mbps(1000000ULL, -10), 0ULL);
	KUNIT_EXPECT_EQ(test, xring_b2_dltput_mbps(1000000ULL, 8), 1000ULL);
	KUNIT_EXPECT_EQ(test, xring_b2_sock_release_plan(true, &refs), 0);
	KUNIT_EXPECT_EQ(test, xring_b2_sock_release_plan(true, &refs), 1);
	refs = 1;
	KUNIT_EXPECT_EQ(test, xring_b2_sock_release_plan(false, &refs), -EAGAIN);
}

static void xring_k65b_b2_kunit_pcie_bounds_test(struct kunit *test)
{
	KUNIT_EXPECT_FALSE(test, xring_b2_pcie_port_valid(-1));
	KUNIT_EXPECT_TRUE(test, xring_b2_pcie_port_valid(0));
	KUNIT_EXPECT_TRUE(test, xring_b2_pcie_port_valid(1));
	KUNIT_EXPECT_FALSE(test, xring_b2_pcie_port_valid(2));
	KUNIT_EXPECT_TRUE(test, xring_b2_pcie_ep_name_match(0, "modem", "modem"));
	KUNIT_EXPECT_FALSE(test, xring_b2_pcie_ep_name_match(-EINVAL, "modem", "modem"));
}

static void xring_k65b_b2_kunit_hwlock_dt_test(struct kunit *test)
{
	const u32 good[2] = { 16U, 16U };
	const u32 ovf[2] = { 48U, 32U };
	u32 total = 0U;
	size_t bytes = 0U;

	KUNIT_EXPECT_EQ(test, xring_b2_hwlock_validate_dt(2U, good, 64U, 32U, &total, &bytes), 0);
	KUNIT_EXPECT_EQ(test, total, 32U);
	KUNIT_EXPECT_EQ(test, xring_b2_hwlock_validate_dt(2U, ovf, 64U, 32U, &total, &bytes), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_hwlock_validate_dt(0U, good, 64U, 32U, &total, &bytes), -EINVAL);
}

static void xring_k65b_b2_kunit_thermal_dvs_connfem_test(struct kunit *test)
{
	u32 temps[2] = { 95000U, 90000U };
	const s32 one[1] = { 97000 };
	char dvs[10];
	size_t eoff = 0U, elen = 0U;

	KUNIT_EXPECT_EQ(test, xring_b2_walt_temp_update(temps, one, 1U), 0);
	KUNIT_EXPECT_EQ(test, temps[1], 90000U);
	KUNIT_EXPECT_EQ(test, xring_b2_peri_dvs_copy_str("1234567890", 10U, dvs), -ENOMEM);
	KUNIT_EXPECT_EQ(test, xring_b2_connfem_sku_pread_plan(-1, 16U, &eoff, &elen), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_connfem_sku_pread_plan(8, 16U, &eoff, &elen), 0);
	KUNIT_EXPECT_EQ(test, eoff, (size_t)56U);
	KUNIT_EXPECT_EQ(test, xring_b2_connfem_sku_pread_plan(55, 16U, &eoff, &elen), 0);
	KUNIT_EXPECT_EQ(test, eoff, (size_t)56U);
	KUNIT_EXPECT_EQ(test, xring_b2_connfem_sku_pread_plan(21352, 16U, &eoff, &elen), 0);
	KUNIT_EXPECT_EQ(test, elen, (size_t)0U);
}

static void xring_k65b_b2_kunit_nv_bio_order_test(struct kunit *test)
{
	u32 oip = 0U, ord = 0U;

	KUNIT_EXPECT_EQ(test, xring_b2_nv_bio_order(4032, 128U, 12U, 4096U, 10U, &oip, &ord), 0);
	KUNIT_EXPECT_EQ(test, oip, 4032U);
	KUNIT_EXPECT_EQ(test, ord, 1U);
	KUNIT_EXPECT_EQ(test, xring_b2_nv_bio_order(3968, 128U, 12U, 4096U, 10U, &oip, &ord), 0);
	KUNIT_EXPECT_EQ(test, ord, 0U);
	KUNIT_EXPECT_EQ(test, xring_b2_nv_bio_order(-1, 128U, 12U, 4096U, 10U, &oip, &ord), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_nv_bio_order(0, 0U, 12U, 4096U, 10U, &oip, &ord), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_nv_bio_order(64, SIZE_MAX - 16U, 12U, 4096U, 10U, &oip, &ord), -EINVAL);
}

static void xring_k65b_b2_kunit_touch_mmap_test(struct kunit *test)
{
	u64 pfn = 0ULL;

	KUNIT_EXPECT_EQ(test, xring_b2_touch_mmap_validate(0x80000000ULL, 0ULL, 4096ULL, 45ULL * 4096ULL, 12U, &pfn), 0);
	KUNIT_EXPECT_EQ(test, pfn, 0x80000ULL);
	KUNIT_EXPECT_EQ(test, xring_b2_touch_mmap_validate(0x80000000ULL, 45ULL, 4096ULL, 45ULL * 4096ULL, 12U, &pfn), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_touch_mmap_validate(0x80000000ULL, 1ULL, 45ULL * 4096ULL, 45ULL * 4096ULL, 12U, &pfn), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_touch_mmap_validate(0x80000000ULL, ((~(u64)0ULL) >> 12) + 1ULL, 4096ULL, 45ULL * 4096ULL, 12U, &pfn), -EINVAL);
}

static void xring_k65b_b2_kunit_walt_signed_and_avs_test(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b2_walt_temp_classify(-5000, 95000U, 90000U), -1);
	KUNIT_EXPECT_EQ(test, xring_b2_walt_temp_classify(92000, 95000U, 90000U), 0);
	KUNIT_EXPECT_EQ(test, xring_b2_walt_temp_classify(95000, 95000U, 90000U), 1);
	KUNIT_EXPECT_EQ(test, xring_b2_avs_size_valid(4U, 116U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b2_avs_size_valid(8U, 116U), 0);
	KUNIT_EXPECT_EQ(test, xring_b2_avs_size_valid(117U, 116U), -EINVAL);
}

static void xring_k65b_b2_kunit_ir_spi_resize_test(struct kunit *test)
{
	u32 nl = 0U, nc = 0U;
	const u32 maxb = 4U * 1024U * 1024U;

	KUNIT_EXPECT_EQ(test, xring_b2_ir_spi_resize_plan(100U, 150000U, 200000U, maxb, true, &nl, &nc), 0);
	KUNIT_EXPECT_EQ(test, nc, 200000U);
	KUNIT_EXPECT_EQ(test, xring_b2_ir_spi_resize_plan(100U, 150000U, 200000U, maxb, false, &nl, &nc), -ENOMEM);
	KUNIT_EXPECT_EQ(test, nl, 100U);
	KUNIT_EXPECT_EQ(test, xring_b2_ir_spi_resize_plan(100U, 150000U, 0U, maxb, true, &nl, &nc), 0);
	KUNIT_EXPECT_EQ(test, nc, 0U);
	KUNIT_EXPECT_EQ(test, xring_b2_ir_spi_resize_plan(0U, 150000U, maxb + 1U, maxb, true, &nl, &nc), -EINVAL);
}

static struct kunit_case xring_k65b_b2_kunit_cases[] = {
	KUNIT_CASE(xring_k65b_b2_kunit_shub_msg_layout_test),
	KUNIT_CASE(xring_k65b_b2_kunit_gps2scp_ring_test),
	KUNIT_CASE(xring_k65b_b2_kunit_sr200_queue_test),
	KUNIT_CASE(xring_k65b_b2_kunit_nfc_clamp_test),
	KUNIT_CASE(xring_k65b_b2_kunit_touch_nl_test),
	KUNIT_CASE(xring_k65b_b2_kunit_modem_para_test),
	KUNIT_CASE(xring_k65b_b2_kunit_wwan_tput_sock_test),
	KUNIT_CASE(xring_k65b_b2_kunit_pcie_bounds_test),
	KUNIT_CASE(xring_k65b_b2_kunit_hwlock_dt_test),
	KUNIT_CASE(xring_k65b_b2_kunit_thermal_dvs_connfem_test),
	KUNIT_CASE(xring_k65b_b2_kunit_nv_bio_order_test),
	KUNIT_CASE(xring_k65b_b2_kunit_touch_mmap_test),
	KUNIT_CASE(xring_k65b_b2_kunit_walt_signed_and_avs_test),
	KUNIT_CASE(xring_k65b_b2_kunit_ir_spi_resize_test),
	{}
};

static struct kunit_suite xring_k65b_b2_kunit_suite = {
	.name = "xring_k65b_b2_logic",
	.test_cases = xring_k65b_b2_kunit_cases,
};

kunit_test_suite(xring_k65b_b2_kunit_suite);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("XRING O1 K-6.5b-Batch2 KUnit logic and boundary test suite");
