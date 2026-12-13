// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux 6.18.32-4k KUnit suite for XRING O1 K-6.5b-Batch3B pure logic.
 */
#include <kunit/test.h>
#include <linux/module.h>
#include "xring_k65b_b3b_logic.h"

static void kunit_b3b_syna_crc6(struct kunit *test)
{
	u8 buf[256];
	int i;

	for (i = 0; i < 256; i++) {
		u8 b = (u8)i;

		buf[i] = b;
		KUNIT_EXPECT_EQ(test, xring_b3b_syna_crc6(&b, 1),
				xring_b3b_syna_crc6_bitwise(&b, 1));
	}
	KUNIT_EXPECT_EQ(test, xring_b3b_syna_crc6(buf, sizeof(buf)),
			xring_b3b_syna_crc6_bitwise(buf, sizeof(buf)));
	KUNIT_EXPECT_EQ(test, (int)xring_b3b_syna_crc6(buf, 0), 0x3f);
	KUNIT_EXPECT_EQ(test, (int)xring_b3b_syna_crc6(NULL, 8), 0);
}

static void kunit_b3b_miev_bounds(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3b_miev_check_write_range(0, 128, 2048), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_miev_check_write_range(2000, 48, 2048), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_miev_check_write_range(-1, 8, 2048), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_miev_check_write_range(2040, 16, 2048), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_miev_check_peek_read(32, 16, 2048), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_miev_check_peek_read(32, 32, 2048), 32);
	KUNIT_EXPECT_EQ(test, xring_b3b_miev_check_peek_read(-2, 64, 2048), -EIO);
}

static void kunit_b3b_millet_nl(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3b_millet_validate_nl(128, 128, 96, 1), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_millet_validate_nl(90, 128, 96, 1), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_millet_validate_nl(128, 128, 96, 0), -ERANGE);
	KUNIT_EXPECT_EQ(test, xring_b3b_millet_validate_nl(128, 128, 96, 7), -ERANGE);
}

static void kunit_b3b_minet_set_app(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3b_minet_validate_set_app(16, 1, 1, 2), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_minet_validate_set_app(8, 1, 3, 0), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_minet_validate_set_app(4, 1, 1, 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_minet_validate_set_app(16, 1, 1, 3), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_minet_validate_set_app(16, 1, 2, 0x40000001U), -EINVAL);
}

static void kunit_b3b_miicmp_parse(struct kunit *test)
{
	u32 uoff = 0;

	KUNIT_EXPECT_TRUE(test, xring_b3b_miicmp_iface_match("wlan0"));
	KUNIT_EXPECT_TRUE(test, xring_b3b_miicmp_iface_match("wlan1"));
	KUNIT_EXPECT_FALSE(test, xring_b3b_miicmp_iface_match(""));
	KUNIT_EXPECT_FALSE(test, xring_b3b_miicmp_iface_match("w"));
	KUNIT_EXPECT_FALSE(test, xring_b3b_miicmp_iface_match("wlan00"));
	KUNIT_EXPECT_EQ(test, xring_b3b_miicmp_udp_offset(56, 0, 5, 5, 17, &uoff), 0);
	KUNIT_EXPECT_EQ(test, uoff, 48U);
	KUNIT_EXPECT_EQ(test, xring_b3b_miicmp_udp_offset(55, 0, 5, 5, 17, &uoff), -EMSGSIZE);
	KUNIT_EXPECT_EQ(test, xring_b3b_miicmp_udp_offset(64, 0, 5, 5, 6, &uoff), -EPROTONOSUPPORT);
}

static void kunit_b3b_sla_guards(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_validate_cmd_len(1, 256), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_validate_cmd_len(0, 256), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_validate_cmd_len(256, 256), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_check_teardown_order(false, true), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_check_teardown_order(true, true), -EDEADLK);
}

static void kunit_b3b_rpmb_ioctl(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3b_rpmb_validate_reqresp(512, 512, 1, 2), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_rpmb_validate_reqresp(0, 512, 1, 2), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_rpmb_validate_reqresp(32769, 512, 1, 2), -EINVAL);
	KUNIT_EXPECT_TRUE(test, xring_b3b_rpmb_should_copy_resp(0));
	KUNIT_EXPECT_FALSE(test, xring_b3b_rpmb_should_copy_resp(-EFAULT));
}

static void kunit_b3b_smmu_debugfs(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3b_smmu_validate_debug_write(16, 64, 1, 16, 4), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_smmu_validate_debug_write(0, 64, 1, 16, 1), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_smmu_validate_debug_write(64, 64, 1, 16, 1), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_smmu_validate_debug_write(16, 64, 0, 16, 1), -ENAVAIL);
	KUNIT_EXPECT_EQ(test, xring_b3b_smmu_validate_debug_write(16, 64, 1, 16, 17), -EINVAL);
}

static void kunit_b3b_mca_dts(struct kunit *test)
{
	u32 rows = 0;

	KUNIT_EXPECT_EQ(test, xring_b3b_mca_dts_array_shape(12, 4, 8, &rows), 0);
	KUNIT_EXPECT_EQ(test, rows, 3U);
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_dts_array_shape(12, 0, 8, &rows), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_dts_array_shape(10, 4, 8, &rows), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_dts_array_shape(40, 4, 8, &rows), -EOVERFLOW);
}

static void kunit_b3b_mca_voter_modes(struct kunit *test)
{
	struct xring_b3b_vote_slot s[3] = { { true, 3000 }, { false, 100 }, { true, 1200 } };
	struct xring_b3b_vote_slot b[2] = { { true, 1 }, { true, 0 } };
	int out = 0;

	KUNIT_EXPECT_EQ(test, xring_b3b_mca_elect(XRING_B3B_VOTE_MIN, s, 3, 5000, &out), 0);
	KUNIT_EXPECT_EQ(test, out, 1200);
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_elect(XRING_B3B_VOTE_MAX, s, 3, 0, &out), 0);
	KUNIT_EXPECT_EQ(test, out, 3000);
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_elect(XRING_B3B_VOTE_OR, b, 2, 0, &out), 0);
	KUNIT_EXPECT_EQ(test, out, 1);
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_elect(XRING_B3B_VOTE_AND, b, 2, 1, &out), 0);
	KUNIT_EXPECT_EQ(test, out, 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_elect(-1, s, 3, 0, &out), -EINVAL);
}

static void kunit_b3b_mca_cif_log_loadsw(struct kunit *test)
{
	int lnum = 0;

	KUNIT_EXPECT_EQ(test, xring_b3b_mca_cif_last_state_char("buck 1\n"), '1');
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_cif_last_state_char("\n"), '0');
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_cif_last_state_char(""), '0');
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_cif_validate_store_len(254, 256), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_log_validate_index(64, 64), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_mca_log_validate_index(63, 64), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_loadsw_validate_count(1, 5, 2, &lnum), 0);
	KUNIT_EXPECT_EQ(test, lnum, 1);
	KUNIT_EXPECT_EQ(test, xring_b3b_loadsw_validate_count(3, 1, 2, &lnum), -EINVAL);
}

static void kunit_b3b_hwid_and_xmusb(struct kunit *test)
{
	u64 pages = 0;

	KUNIT_EXPECT_EQ(test, xring_b3b_hwid_country(0x12345678U), 0x123U);
	KUNIT_EXPECT_EQ(test, xring_b3b_hwid_major(0x12345678U), 0x1234U);
	KUNIT_EXPECT_EQ(test, xring_b3b_hwid_minor(0x12345678U), 0x5678U);
	KUNIT_EXPECT_EQ(test, xring_b3b_hwid_build(0x12345678U), 0x4U);
	KUNIT_EXPECT_EQ(test, xring_b3b_mempool_mb_to_pages(4096U, &pages), 0);
	KUNIT_EXPECT_EQ(test, pages, 1048576ULL);
	KUNIT_EXPECT_EQ(test, xring_b3b_mempool_mb_to_pages(65537U, &pages), -EINVAL);
	KUNIT_EXPECT_TRUE(test, xring_b3b_xm_usb_can_cancel_sync(false, true, false, false));
	KUNIT_EXPECT_FALSE(test, xring_b3b_xm_usb_can_cancel_sync(true, true, false, false));
	KUNIT_EXPECT_FALSE(test, xring_b3b_xm_usb_can_cancel_sync(false, true, true, false));
}

static void kunit_b3b_syna_crc6_real_table(struct kunit *test)
{
	static const u8 vec[6] = { 0x00, 0xff, 0xa5, 0x5a, 0x12, 0x34 };
	unsigned int bits;

	for (bits = 0; bits <= 48; bits++)
		KUNIT_EXPECT_EQ(test,
				xring_b3b_syna_crc6_real(vec, bits),
				xring_b3b_syna_crc6_real_bitwise(vec, bits));
	KUNIT_EXPECT_EQ(test, xring_b3b_syna_crc6_real(NULL, 8), 0);
}

static void kunit_b3b_sla_mmap_and_iface(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_validate_mmap(0, 20480, 20480, false, false, false), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_validate_mmap(0, 65536, 20480, false, false, false), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_validate_mmap(1, 4096, 20480, false, false, false), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_validate_mmap(0, 4096, 20480, true, false, false), -EPERM);
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_validate_mmap(0, 4096, 20480, false, true, true), -EPERM);
	KUNIT_EXPECT_TRUE(test, xring_b3b_sla_valid_iface("wlan0", 16));
	KUNIT_EXPECT_FALSE(test, xring_b3b_sla_valid_iface("../bad", 16));
	KUNIT_EXPECT_FALSE(test, xring_b3b_sla_valid_iface("", 16));
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_check_deinit_order(true, true, true), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_sla_check_deinit_order(true, true, false), -EINVAL);
}

static void kunit_b3b_ftun_negative_optlen(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3b_ftun_validate_getsockopt_len(32, 32), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_ftun_validate_getsockopt_len(31, 32), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_ftun_validate_getsockopt_len(-1, 32), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_ftun_validate_getsockopt_len(INT_MIN, 32), -EINVAL);
}

static void kunit_b3b_xmusb_ep0_bounds(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3b_xm_usb_validate_ep0_len(4096, XRING_B3B_XM_USB_EP0_BUFSIZ), 0);
	KUNIT_EXPECT_EQ(test, xring_b3b_xm_usb_validate_ep0_len(4097, XRING_B3B_XM_USB_EP0_BUFSIZ), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3b_xm_usb_validate_ep0_len(0xffffU, XRING_B3B_XM_USB_EP0_BUFSIZ), -EINVAL);
}

static struct kunit_case k65b_b3b_cases[] = {
	KUNIT_CASE(kunit_b3b_syna_crc6),
	KUNIT_CASE(kunit_b3b_miev_bounds),
	KUNIT_CASE(kunit_b3b_millet_nl),
	KUNIT_CASE(kunit_b3b_minet_set_app),
	KUNIT_CASE(kunit_b3b_miicmp_parse),
	KUNIT_CASE(kunit_b3b_sla_guards),
	KUNIT_CASE(kunit_b3b_rpmb_ioctl),
	KUNIT_CASE(kunit_b3b_smmu_debugfs),
	KUNIT_CASE(kunit_b3b_mca_dts),
	KUNIT_CASE(kunit_b3b_mca_voter_modes),
	KUNIT_CASE(kunit_b3b_mca_cif_log_loadsw),
	KUNIT_CASE(kunit_b3b_hwid_and_xmusb),
	KUNIT_CASE(kunit_b3b_syna_crc6_real_table),
	KUNIT_CASE(kunit_b3b_sla_mmap_and_iface),
	KUNIT_CASE(kunit_b3b_ftun_negative_optlen),
	KUNIT_CASE(kunit_b3b_xmusb_ep0_bounds),
	{}
};

static struct kunit_suite k65b_b3b_suite = {
	.name = "xring_k65b_b3b_logic",
	.test_cases = k65b_b3b_cases,
};
kunit_test_suite(k65b_b3b_suite);

MODULE_DESCRIPTION("Native Linux KUnit suite for XRING O1 K-6.5b-Batch3B");
MODULE_LICENSE("GPL");
