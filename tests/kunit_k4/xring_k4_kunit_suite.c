// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux KUnit Test Suite for XRING O1 K-4 Batch Drivers.
 *
 * Emits standard KTAP v1 results (pass:5 fail:0 skip:0 total:5) inside
 * 4-core SMP QEMU Linux 6.18.32-4k with synchronous MTE KASAN + KCFI.
 */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "xring_k4_logic.h"

static void xring_k4_kunit_secmem_table_test(struct kunit *test)
{
	struct xring_k4_secmem_table *tbl;
	struct xring_k4_secmem_entry out;
	bool freed = false;
	u32 hid = 0U, sz = 0U;

	tbl = kunit_kzalloc(test, sizeof(*tbl), GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, tbl);
	xring_k4_secmem_table_init(tbl);

	xring_k4_secmem_decode_arg(xring_k4_secmem_encode_arg(0x100U, 0x40000U), &hid, &sz);
	KUNIT_EXPECT_EQ(test, hid, 0x100U);
	KUNIT_EXPECT_EQ(test, sz, 0x40000U);

	/* All 3 bits of 0x7<<60 required for TUI sfd */
	KUNIT_EXPECT_TRUE(test, xring_k4_secmem_sfd_valid(0x1U, 0x7000000000000001ULL));
	KUNIT_EXPECT_FALSE(test, xring_k4_secmem_sfd_valid(0x1U, 0x6000000000000001ULL));
	KUNIT_EXPECT_FALSE(test, xring_k4_secmem_sfd_valid(0x1U, 0x5000000000000001ULL));
	KUNIT_EXPECT_FALSE(test, xring_k4_secmem_sfd_valid(0x1U, 0x3000000000000001ULL));

	KUNIT_EXPECT_EQ(test, xring_k4_secmem_table_insert(tbl, 0x7000000000000011ULL,
							   0x1U, 0x10000U, false), 0);
	KUNIT_EXPECT_EQ(test, xring_k4_secmem_table_insert(tbl, 0x7000000000000011ULL,
							   0x1U, 0x10000U, false), -EEXIST);
	KUNIT_EXPECT_EQ(test, xring_k4_secmem_table_insert(tbl, 0x0000000200000022ULL,
							   0x100U, 0x20000U, true), 0);
	KUNIT_EXPECT_EQ(test, xring_k4_secmem_table_get(tbl, 0x0000000200000022ULL), 0);
	KUNIT_EXPECT_EQ(test, xring_k4_secmem_table_remove(tbl, 0x0000000200000022ULL, &out), -EBUSY);
	KUNIT_EXPECT_EQ(test, xring_k4_secmem_table_put(tbl, 0x0000000200000022ULL, &out, &freed), 0);
	KUNIT_EXPECT_FALSE(test, freed);

	/* Strict LIFO drain: #2 -> #1 */
	KUNIT_EXPECT_TRUE(test, xring_k4_secmem_table_pop_lifo(tbl, &out));
	KUNIT_EXPECT_EQ(test, out.sfd, 0x0000000200000022ULL);
	KUNIT_EXPECT_TRUE(test, xring_k4_secmem_table_pop_lifo(tbl, &out));
	KUNIT_EXPECT_EQ(test, out.sfd, 0x7000000000000011ULL);
	KUNIT_EXPECT_FALSE(test, xring_k4_secmem_table_pop_lifo(tbl, &out));
	KUNIT_EXPECT_EQ(test, tbl->total_bytes, 0ULL);
}

static void xring_k4_kunit_mitee_metadata_test(struct kunit *test)
{
	static const char good_hex[] =
		"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	u8 *wire;
	struct xring_k4_ffa_lend_state *lend;
	u64 aligned = 0ULL, hlen = 0ULL;
	size_t wlen = 0U, plen = 0U;
	const char *hptr = NULL, *pptr = NULL;

	wire = kunit_kzalloc(test, 256, GFP_KERNEL);
	lend = kunit_kzalloc(test, sizeof(*lend), GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, wire);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, lend);

	KUNIT_EXPECT_EQ(test, xring_k4_mitee_align_code_size(0x4001ULL, &aligned), 0);
	KUNIT_EXPECT_EQ(test, aligned, 0x8000ULL);
	KUNIT_EXPECT_EQ(test, xring_k4_mitee_align_code_size(0ULL, &aligned), -EINVAL);

	KUNIT_EXPECT_EQ(test, xring_k4_mitee_pack_ca_metadata(0U, good_hex,
							      "/vendor/bin/tee-supplicant", 26U,
							      wire, 256U, &wlen), 0);
	KUNIT_EXPECT_EQ(test, wlen, (size_t)(8U + 65U + 26U));
	KUNIT_EXPECT_EQ(test, xring_k4_mitee_unpack_ca_metadata(wire, wlen, &hlen,
								&hptr, &pptr, &plen), 0);
	KUNIT_EXPECT_EQ(test, hlen, 65ULL);
	KUNIT_EXPECT_EQ(test, plen, (size_t)26U);
	KUNIT_EXPECT_TRUE(test, xring_k4_mitee_auth_supp_path("/vendor/bin/tee-supplicant"));
	KUNIT_EXPECT_FALSE(test, xring_k4_mitee_auth_supp_path("/vendor/bin/evil"));
	KUNIT_EXPECT_TRUE(test, xring_k4_mitee_ldm_flags_valid(0x42U));
	KUNIT_EXPECT_FALSE(test, xring_k4_mitee_ldm_flags_valid(0x40U));

	xring_k4_ffa_lend_init(lend);
	KUNIT_EXPECT_EQ(test, xring_k4_ffa_lend_add(lend, 0x1020304050607080ULL, 4096U), 0);
	KUNIT_EXPECT_EQ(test, xring_k4_ffa_lend_add(lend, 0x1020304050607080ULL, 4096U), -EEXIST);
	KUNIT_EXPECT_TRUE(test, xring_k4_ffa_lend_validate(lend, 0x1020304050607080ULL));
	KUNIT_EXPECT_EQ(test, xring_k4_ffa_lend_reclaim(lend, 0ULL), 0);
	KUNIT_EXPECT_EQ(test, xring_k4_ffa_lend_reclaim(lend, 0x1020304050607080ULL), 0);
	KUNIT_EXPECT_EQ(test, lend->count, 0U);
}

static void xring_k4_kunit_xrmem_uapi_test(struct kunit *test)
{
	struct xring_k4_tee_exec_pkt pkt;
	u32 lo = 0U, hi = 0U;
	u64 sfd = 0ULL;

	KUNIT_EXPECT_EQ(test, sizeof(struct xr_dmabuf_helper_args_os4), (size_t)64);
	KUNIT_EXPECT_EQ(test, xring_k4_dmabuf_ioctl_copy_size(0xC0405800U), 64U);
	KUNIT_EXPECT_EQ(test, xring_k4_dmabuf_ioctl_copy_size(0xC0405804U), 16U);
	KUNIT_EXPECT_EQ(test, xring_k4_dmabuf_ioctl_copy_size(0xC0405807U), 64U);
	KUNIT_EXPECT_EQ(test, xring_k4_dmabuf_ioctl_copy_size(0xC0405808U), 0U);

	xring_k4_sfd_split(0x70000001CAFEBABEULL, &lo, &hi);
	KUNIT_EXPECT_EQ(test, lo, 0xCAFEBABEU);
	KUNIT_EXPECT_EQ(test, hi, 0x70000001U);
	KUNIT_EXPECT_EQ(test, xring_k4_sfd_join(lo, hi), 0x70000001CAFEBABEULL);

	KUNIT_EXPECT_EQ(test, xring_k4_secmem_tee_pack_cmd(XRING_K4_SEC_CMD_ALLOC, 0ULL,
							   2U, 5U, 8192U, &pkt), 0);
	KUNIT_EXPECT_EQ(test, pkt.clnt_login, XRING_K4_TEE_LOGIN_REE_KERNEL);
	KUNIT_EXPECT_EQ(test, pkt.p1_b, 5ULL);
	KUNIT_EXPECT_EQ(test, pkt.p2_a, 1ULL);
	xring_k4_secmem_tee_extract_sfd(XRING_K4_SEC_CMD_ALLOC, 0x7000000311223344ULL, &sfd);
	KUNIT_EXPECT_EQ(test, sfd, 0x7000000311223344ULL);
	KUNIT_EXPECT_EQ(test, xring_k4_secmem_tee_pack_cmd(XRING_K4_SEC_CMD_FREE, sfd,
							   0U, 0U, 0U, &pkt), 0);
	KUNIT_EXPECT_EQ(test, pkt.p0_a, 0x11223344ULL);
	KUNIT_EXPECT_EQ(test, pkt.p0_b, 0x70000003ULL);
}

static void xring_k4_kunit_ufs_fbo_fastdiscard_test(struct kunit *test)
{
	static const u8 desc[18] = {
		0x12, 0x01, 0x02,
		0x00, 0x00, 0x04, 0x00,
		0x00, 0x00, 0x20, 0x00,
		0x00, 0x00, 0x00, 0x10,
		0x40, 0x00, 0x08,
	};
	struct xring_k4_ufs_fbo_desc d;
	struct xring_k4_ufs_lba_range lr[4];
	struct xring_k4_ufs_fd_stats st;
	u8 cdb[10];
	u8 *buf;
	u32 cnt = 0U, out_len = 0U;
	bool is31 = false;

	buf = kunit_kzalloc(test, 4096, GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, buf);

	KUNIT_EXPECT_TRUE(test, xring_k4_ufs_check_fbo_support(0x0400U, 0U, 1U << 17, &is31));
	KUNIT_EXPECT_FALSE(test, is31);
	KUNIT_EXPECT_EQ(test, xring_k4_ufs_parse_fbo_desc_os4(desc, sizeof(desc), &d), 0);
	KUNIT_EXPECT_EQ(test, d.fbo_version, (u16)0x0102);
	KUNIT_EXPECT_EQ(test, d.max_lrs, 8192U);
	KUNIT_EXPECT_EQ(test, d.lra, (u16)8);

	KUNIT_EXPECT_EQ(test, xring_k4_ufs_fbo_build_cdb(true, true, 4096U, cdb), 0);
	KUNIT_EXPECT_EQ(test, cdb[0], (u8)0x3B);
	KUNIT_EXPECT_EQ(test, cdb[1], (u8)0x1D);
	KUNIT_EXPECT_EQ(test, xring_k4_ufs_fbo_build_cdb(false, false, 512U, cdb), 0);
	KUNIT_EXPECT_EQ(test, cdb[0], (u8)0x3C);
	KUNIT_EXPECT_EQ(test, cdb[1], (u8)0x02);

	KUNIT_EXPECT_EQ(test, xring_k4_ufs_fbo_parse_hex_ranges("10,1f,40,40\n", lr, 4U, &cnt), 0);
	KUNIT_EXPECT_EQ(test, cnt, 2U);
	KUNIT_EXPECT_EQ(test, xring_k4_ufs_fbo_encode_lba_buf(lr, cnt, false, 1U, false,
							      buf, 4096U, &out_len), 0);
	KUNIT_EXPECT_EQ(test, out_len, 28U);
	KUNIT_EXPECT_TRUE(test, xring_k4_ufs_fastdiscard_match("SAMSUNG ", "KLUFG4NHHB-F0G1"));
	KUNIT_EXPECT_FALSE(test, xring_k4_ufs_fastdiscard_match("OTHER", "UNKNOWN"));

	memset(&st, 0, sizeof(st));
	xring_k4_ufs_fastdiscard_record(&st, true, 120ULL, 64ULL);
	KUNIT_EXPECT_EQ(test, st.multi_unmap_count, 1ULL);
	KUNIT_EXPECT_EQ(test, st.multi_unmap_lba, 64ULL);

	/* Vendor ID mapping (OS4 ufsfbo_init) & frag_level formatter */
	KUNIT_EXPECT_EQ(test, xring_k4_ufs_classify_vendor(0x01ADU), (u8)0U);
	KUNIT_EXPECT_EQ(test, xring_k4_ufs_classify_vendor(0x012CU), (u8)1U);
	KUNIT_EXPECT_EQ(test, xring_k4_ufs_classify_vendor(0x0145U), (u8)2U);
	KUNIT_EXPECT_EQ(test, xring_k4_ufs_classify_vendor(0x0198U), (u8)3U);
	KUNIT_EXPECT_EQ(test, xring_k4_ufs_classify_vendor(0x01CEU), (u8)4U);
	KUNIT_EXPECT_EQ(test, xring_k4_ufs_classify_vendor(0xFFFFU), (u8)5U);
	KUNIT_EXPECT_FALSE(test, xring_k4_ufs_fbo_op_ctrl_valid(
		xring_k4_ufs_classify_vendor(0x01CEU), 5U));
	{
		static const u8 raw40[20] = {
			0, 0, 0, 0,
			1, 2, 3, 4, 5, 6, 7, 8,
			9, 10, 11, 12, 13, 14, 15, 16,
		};
		char fstr[80];
		size_t fw = 0U;

		KUNIT_EXPECT_EQ(test, xring_k4_ufs_fbo_format_frag_level(
			raw40, sizeof(raw40), 1U, false, fstr, sizeof(fstr), &fw), 0);
		KUNIT_EXPECT_STREQ(test, fstr,
			"01 02 03 04 05 06 07 08 \n09 0a 0b 0c 0d 0e 0f 10 \n");
	}
}

static void xring_k4_kunit_fiemap_coalesce_test(struct kunit *test)
{
	static const struct xring_k4_fiemap_raw_ext exts[3] = {
		{ 0ULL, 0x1200ULL, 0x2E00ULL, 0U },
		{ 0ULL, 0x4000ULL, 0x2000ULL, 0U },
		{ 0ULL, 0x10000ULL, 0x6000ULL, 0U },
	};
	struct xring_k4_ufs_lba_range out[8];
	char hex[128];
	u32 ocnt = 0U;
	size_t hw = 0U;
	bool trunc = false;

	KUNIT_EXPECT_EQ(test, xring_k4_fiemap_coalesce_to_lba(exts, 3U, 4096U, 0x100ULL, 4U,
							      out, 8U, &ocnt, &trunc), 0);
	KUNIT_EXPECT_FALSE(test, trunc);
	KUNIT_EXPECT_EQ(test, ocnt, 3U);
	KUNIT_EXPECT_EQ(test, xring_k4_fiemap_format_hex_list(out, ocnt, hex, sizeof(hex), &hw), 0);
	KUNIT_EXPECT_STREQ(test, hex, "102,105,110,113,114,115");
	KUNIT_EXPECT_EQ(test, xring_k4_fiemap_coalesce_to_lba(exts, 3U, 4096U, 0x100ULL, 4U,
							      out, 1U, &ocnt, NULL), 0);
	KUNIT_EXPECT_EQ(test, ocnt, 1U);
	{
		u32 emitted = 0U;
		bool ftrunc = false;
		char small[16];

		KUNIT_EXPECT_EQ(test, xring_k4_fiemap_format_hex_list_fit(
			out, 1U, small, sizeof(small), &emitted, &hw, &ftrunc), 0);
		KUNIT_EXPECT_EQ(test, emitted, 1U);
		KUNIT_EXPECT_FALSE(test, ftrunc);
	}
}

static struct kunit_case xring_k4_kunit_cases[] = {
	KUNIT_CASE(xring_k4_kunit_secmem_table_test),
	KUNIT_CASE(xring_k4_kunit_mitee_metadata_test),
	KUNIT_CASE(xring_k4_kunit_xrmem_uapi_test),
	KUNIT_CASE(xring_k4_kunit_ufs_fbo_fastdiscard_test),
	KUNIT_CASE(xring_k4_kunit_fiemap_coalesce_test),
	{}
};

static struct kunit_suite xring_k4_kunit_suite = {
	.name = "xring_k4_batch",
	.test_cases = xring_k4_kunit_cases,
};

kunit_test_suite(xring_k4_kunit_suite);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Native Linux KUnit Suite for XRING O1 K-4 batch drivers");
