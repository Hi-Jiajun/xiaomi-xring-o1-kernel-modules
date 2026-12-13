// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux 6.18.32-4k KUnit suite for XRING O1 K-6.5b-Batch3C pure logic
 * (14 test cases covering MCA mievent 63-entry table, sysfs bounds, battmngr
 * voter election, smart_charge mmap/basp/step_size, path_control bitmask,
 * nanosic reg_len clamp, charger_partition validation, adapter_power_cap=0xd0,
 * and xr_kdump/xr_minidump checksum32 + kprobe percpu range).
 */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/slab.h>
#include "xring_k65b_b3c_logic.h"

static void kunit_b3c_mievent_index_and_dims(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_validate_index(0), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_validate_index(62), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_validate_index(-1), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_validate_index(63), -EINVAL);
	KUNIT_EXPECT_EQ(test, XRING_B3C_MIEVENT_TABLE_COUNT * XRING_B3C_MIEVENT_ENTRY_SIZE, 35280U);
	KUNIT_EXPECT_EQ(test, XRING_B3C_MIEVENT_PLUG_COUNT + XRING_B3C_MIEVENT_TIME_COUNT, 63);
}

static void kunit_b3c_mievent_str_and_inc(struct kunit *test)
{
	char unterminated[16];

	memset(unterminated, 'X', sizeof(unterminated));
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_check_string("ok", 16), 2);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_check_string("", 16), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_check_string(NULL, 16), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_check_string("ok", 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_check_string(unterminated, sizeof(unterminated)), -E2BIG);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_safe_inc(-1), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_safe_inc(0), 1);
	KUNIT_EXPECT_EQ(test, xring_b3c_mievent_safe_inc(INT_MAX), INT_MAX);
}

static void kunit_b3c_mievent_time_window(struct kunit *test)
{
	KUNIT_EXPECT_TRUE(test, xring_b3c_mievent_should_upload_time(100, 0, 60));
	KUNIT_EXPECT_FALSE(test, xring_b3c_mievent_should_upload_time(120, 100, 60));
	KUNIT_EXPECT_TRUE(test, xring_b3c_mievent_should_upload_time(160, 100, 60));
	KUNIT_EXPECT_FALSE(test, xring_b3c_mievent_should_upload_time(50, 100, 60));
	KUNIT_EXPECT_FALSE(test, xring_b3c_mievent_should_upload_time(200, 100, 0));
}

static void kunit_b3c_sysfs_match_bounds(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_sysfs_match_index(0, 3), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_sysfs_match_index(2, 3), 2);
	KUNIT_EXPECT_EQ(test, xring_b3c_sysfs_match_index(3, 3), -ENODEV);
	KUNIT_EXPECT_EQ(test, xring_b3c_sysfs_match_index(-1, 3), -ENODEV);
	KUNIT_EXPECT_EQ(test, xring_b3c_sysfs_match_index(0, 0), -EINVAL);
}

static void kunit_b3c_battmngr_voter_types(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_voter_type_valid(XRING_B3C_VOTE_MIN), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_voter_type_valid(XRING_B3C_VOTE_MAX), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_voter_type_valid(XRING_B3C_VOTE_SET_ANY), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_voter_type_valid(-1), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_voter_type_valid(3), -EINVAL);
}

static void kunit_b3c_battmngr_vote_election(struct kunit *test)
{
	const u8 en[3] = {1, 0, 1};
	const u8 off[3] = {0, 0, 0};
	const int vals[3] = {4500, 100, 2200};
	int res = 0, id = -1;

	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_vote_eval(XRING_B3C_VOTE_MIN, en, vals, 3, 2, &res, &id), 0);
	KUNIT_EXPECT_EQ(test, res, 2200);
	KUNIT_EXPECT_EQ(test, id, 2);
	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_vote_eval(XRING_B3C_VOTE_MAX, en, vals, 3, 2, &res, &id), 0);
	KUNIT_EXPECT_EQ(test, res, 4500);
	KUNIT_EXPECT_EQ(test, id, 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_vote_eval(XRING_B3C_VOTE_MIN, off, vals, 3, 0, &res, &id), 0);
	KUNIT_EXPECT_EQ(test, res, -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_vote_eval(XRING_B3C_VOTE_SET_ANY, en, vals, 3, 1, &res, &id), 0);
	KUNIT_EXPECT_EQ(test, res, 1);
	KUNIT_EXPECT_EQ(test, xring_b3c_battmngr_vote_eval(99, en, vals, 3, 0, &res, &id), -EINVAL);
}

static void kunit_b3c_smartchg_mmap_bounds(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_mmap(0, 4096, 4096), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_mmap(1, 4096, 4096), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_mmap(0, 0, 4096), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_mmap(0, 4097, 4096), -EINVAL);
}

static void kunit_b3c_smartchg_basp_header(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_header(64, 4096, 36, true), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_header(36, 35, 36, true), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_header(12, 4096, 36, true), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_header(8192, 4096, 36, true), -EINVAL);
}

static void kunit_b3c_smartchg_spec_offset(struct kunit *test)
{
	size_t next = 0;

	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_step_size(0, 8), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_step_size(8, 8), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_step_size(-1, 8), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_step_size(9, 8), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_advance_spec_offset(36, 4096, 24, 32, 4, 12, &next), 0);
	KUNIT_EXPECT_EQ(test, (int)next, 108);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_advance_spec_offset(4080, 4096, 24, 32, 0, 12, &next), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_advance_spec_offset(36, 4096, 24, 32, INT_MAX, 12, &next), -EINVAL);
}

static void kunit_b3c_path_control_mask(struct kunit *test)
{
	u32 mask = 0;

	KUNIT_EXPECT_EQ(test, xring_b3c_path_control_update_mask(0, XRING_B3C_PATH_CTRL_USB, true, &mask), 0);
	KUNIT_EXPECT_EQ(test, mask, 0x1U);
	KUNIT_EXPECT_EQ(test, xring_b3c_path_control_update_mask(mask, XRING_B3C_PATH_CTRL_OTG, true, &mask), 0);
	KUNIT_EXPECT_EQ(test, mask, 0x9U);
	KUNIT_EXPECT_EQ(test, xring_b3c_path_control_update_mask(mask, XRING_B3C_PATH_CTRL_USB, false, &mask), 0);
	KUNIT_EXPECT_EQ(test, mask, 0x8U);
	KUNIT_EXPECT_EQ(test, xring_b3c_path_control_update_mask(mask, 0x3U, true, &mask), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_path_control_update_mask(mask, 0x20U, true, &mask), -EINVAL);
}

static void kunit_b3c_nanosic_reg_len(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, (int)xring_b3c_nanosic_clamp_reg_len(0, 8), 0);
	KUNIT_EXPECT_EQ(test, (int)xring_b3c_nanosic_clamp_reg_len(8, 8), 8);
	KUNIT_EXPECT_EQ(test, (int)xring_b3c_nanosic_clamp_reg_len(255, 8), 8);
}

static void kunit_b3c_charger_partition_and_cap(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_charger_partition_validate(0x20240725U, 4U, 10U), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_charger_partition_validate(0x12345678U, 4U, 0U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_charger_partition_validate(0x20240725U, 8U, 0U), -ERANGE);
	KUNIT_EXPECT_EQ(test, xring_b3c_charger_partition_validate(0x20240725U, 4U, 11U), -ERANGE);
	KUNIT_EXPECT_EQ(test, xring_b3c_adapter_cap_idx_valid(0), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_adapter_cap_idx_valid(6), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_adapter_cap_idx_valid(7), -ERANGE);
}

static void kunit_b3c_checksum32_mte_kasan(struct kunit *test)
{
	static const u32 lens[] = {1, 2, 3, 4, 5, 6, 7, 11};
	size_t i;

	for (i = 0; i < ARRAY_SIZE(lens); i++) {
		u32 n = lens[i];
		u8 *p = kunit_kzalloc(test, n, GFP_KERNEL);
		u32 j;

		KUNIT_ASSERT_NOT_NULL(test, p);
		for (j = 0; j < n; j++)
			p[j] = (u8)(0x21U + j);
		KUNIT_EXPECT_EQ(test, xring_b3c_checksum32(p, n), xring_b3c_checksum32(p, n));
	}
	KUNIT_EXPECT_EQ(test, xring_b3c_checksum32(NULL, 0), 0xffffffffU);
	KUNIT_EXPECT_EQ(test, xring_b3c_checksum32(NULL, 4), 0U);
}

static void kunit_b3c_kprobe_percpu_bounds(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_kprobe_percpu_range_valid(0xffff800080000000ULL, 0xffff800080040000ULL), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_kprobe_percpu_range_valid(0, 0x1000ULL), -ENOENT);
	KUNIT_EXPECT_EQ(test, xring_b3c_kprobe_percpu_range_valid(0x2000ULL, 0x2000ULL), -ENOENT);
	KUNIT_EXPECT_EQ(test, xring_b3c_kprobe_percpu_range_valid(0x3000ULL, 0x2000ULL), -ENOENT);
}

static void kunit_b3c_r2_nanosic_temp_hold(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_nanosic_temp_hold_check(2, 1, 4), 1);
	KUNIT_EXPECT_EQ(test, xring_b3c_nanosic_temp_hold_check(0, 255, 4), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_nanosic_temp_hold_check(3, 4, 4), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_nanosic_temp_hold_check(1, 1, 4), 0);
}

static void kunit_b3c_r2_pd_auth_and_wls_bounds(struct kunit *test)
{
	size_t out_n = 0;

	KUNIT_EXPECT_EQ(test, xring_b3c_pd_auth_hex_needed(80, 40, &out_n), 0);
	KUNIT_EXPECT_EQ(test, (int)out_n, 40);
	KUNIT_EXPECT_EQ(test, xring_b3c_pd_auth_hex_needed(81, 40, &out_n), -EOVERFLOW);
	KUNIT_EXPECT_EQ(test, xring_b3c_pd_auth_hex_needed(2, 0, &out_n), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_wls_debug_args_check(2, 50, true), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_wls_debug_args_check(0, 50, false), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_wls_debug_args_check(1, 50, true), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_wls_debug_args_check(51, 50, false), -EINVAL);
}

static void kunit_b3c_r2_reserved_mem_overflow(struct kunit *test)
{
	KUNIT_EXPECT_TRUE(test, xring_b3c_reserved_mem_contains(0x40000000ULL, 0x400fffffULL, 0x40000000ULL, 0x100000ULL));
	KUNIT_EXPECT_FALSE(test, xring_b3c_reserved_mem_contains(0x40000000ULL, 0x400fffffULL, 0x40000000ULL, 0x100001ULL));
	KUNIT_EXPECT_FALSE(test, xring_b3c_reserved_mem_contains(0x40000000ULL, 0xffffffffffffffffULL, 0xfffffffffffffff0ULL, 0x20ULL));
	KUNIT_EXPECT_FALSE(test, xring_b3c_reserved_mem_contains(0x40000000ULL, 0x400fffffULL, 0x40000000ULL, 0ULL));
}

static void kunit_b3c_r2_smartchg_v2_guards(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_mmap_v2(0, 4096, 4096, false), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_mmap_v2(0, 4096, 4096, true), -EPERM);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_mmap_v2(1, 4096, 4096, false), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_strict(64, 4096, 36, 4096), 0);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_strict(8192, 4096, 36, 4096), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_strict(4097, 8192, 36, 4096), -EINVAL);
}

static void kunit_b3c_r3_basp_full_snapshot_bounds(struct kunit *test)
{
	u8 buf[160];
	struct xring_b3c_basp_hdr_model hdr;
	size_t woff = 0, wlsoff = 0;
	s32 step;

	memset(buf, 0, sizeof(buf));
	memset(&hdr, 0, sizeof(hdr));
	hdr.total_len = (s32)(sizeof(hdr) + 20U + 24U + 12U + 24U);
	hdr.jeita_ffc_term_size = 1;
	hdr.wired_ffc_size = 1;
	hdr.wls_normal_size = 1;
	memcpy(buf, &hdr, sizeof(hdr));
	step = 1;
	memcpy(buf + sizeof(hdr) + 20U + 20U, &step, sizeof(step));
	step = 0;
	memcpy(buf + sizeof(hdr) + 20U + 24U + 12U + 20U, &step, sizeof(step));

	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_full(buf, (size_t)hdr.total_len, 4096U, &woff, &wlsoff), 0);
	KUNIT_EXPECT_EQ(test, woff, sizeof(hdr) + 20U);
	KUNIT_EXPECT_EQ(test, wlsoff, sizeof(hdr) + 20U + 36U);
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_full(buf, (size_t)hdr.total_len - 1U, 4096U, &woff, &wlsoff), -EINVAL);

	hdr.jeita_ffc_term_size = 0x100000;
	memcpy(buf, &hdr, sizeof(hdr));
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_full(buf, sizeof(hdr), 4096U, &woff, &wlsoff), -EINVAL);

	hdr.jeita_ffc_term_size = -1;
	memcpy(buf, &hdr, sizeof(hdr));
	KUNIT_EXPECT_EQ(test, xring_b3c_smartchg_validate_basp_full(buf, 128U, 4096U, &woff, &wlsoff), -EINVAL);
}

static void kunit_b3c_r3_kdump_mem_insert_capacity(struct kunit *test)
{
	int next_max = 0;

	KUNIT_EXPECT_EQ(test, xring_b3c_kdump_next_cap(16, 16U, &next_max), 0);
	KUNIT_EXPECT_EQ(test, next_max, 32);
	KUNIT_EXPECT_EQ(test, xring_b3c_kdump_next_cap(0, 16U, &next_max), -EOVERFLOW);
	KUNIT_EXPECT_EQ(test, xring_b3c_kdump_next_cap(-1, 16U, &next_max), -EOVERFLOW);
	KUNIT_EXPECT_EQ(test, xring_b3c_kdump_next_cap(INT_MAX, 16U, &next_max), -EOVERFLOW);
}

static void kunit_b3c_r3_cp_debugfs_and_odd_hex(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xring_b3c_cp_debugfs_clamp_count(-10, 0x42), 1);
	KUNIT_EXPECT_EQ(test, xring_b3c_cp_debugfs_clamp_count(0, 0x42), 1);
	KUNIT_EXPECT_EQ(test, xring_b3c_cp_debugfs_clamp_count(0x80, 0x42), 0x42);
	KUNIT_EXPECT_EQ(test, (int)xring_b3c_pd_auth_odd_nibble('a'), 0x0a);
	KUNIT_EXPECT_EQ(test, (int)xring_b3c_pd_auth_odd_nibble('f'), 0x0f);
	KUNIT_EXPECT_EQ(test, (int)xring_b3c_pd_auth_odd_nibble('F'), 0x0f);
	KUNIT_EXPECT_EQ(test, (int)xring_b3c_pd_auth_odd_nibble('0'), 0x00);
}

static struct kunit_case xring_k65b_b3c_cases[] = {
	KUNIT_CASE(kunit_b3c_mievent_index_and_dims),
	KUNIT_CASE(kunit_b3c_mievent_str_and_inc),
	KUNIT_CASE(kunit_b3c_mievent_time_window),
	KUNIT_CASE(kunit_b3c_sysfs_match_bounds),
	KUNIT_CASE(kunit_b3c_battmngr_voter_types),
	KUNIT_CASE(kunit_b3c_battmngr_vote_election),
	KUNIT_CASE(kunit_b3c_smartchg_mmap_bounds),
	KUNIT_CASE(kunit_b3c_smartchg_basp_header),
	KUNIT_CASE(kunit_b3c_smartchg_spec_offset),
	KUNIT_CASE(kunit_b3c_path_control_mask),
	KUNIT_CASE(kunit_b3c_nanosic_reg_len),
	KUNIT_CASE(kunit_b3c_charger_partition_and_cap),
	KUNIT_CASE(kunit_b3c_checksum32_mte_kasan),
	KUNIT_CASE(kunit_b3c_kprobe_percpu_bounds),
	KUNIT_CASE(kunit_b3c_r2_nanosic_temp_hold),
	KUNIT_CASE(kunit_b3c_r2_pd_auth_and_wls_bounds),
	KUNIT_CASE(kunit_b3c_r2_reserved_mem_overflow),
	KUNIT_CASE(kunit_b3c_r2_smartchg_v2_guards),
	KUNIT_CASE(kunit_b3c_r3_basp_full_snapshot_bounds),
	KUNIT_CASE(kunit_b3c_r3_kdump_mem_insert_capacity),
	KUNIT_CASE(kunit_b3c_r3_cp_debugfs_and_odd_hex),
	{}
};

static struct kunit_suite xring_k65b_b3c_suite = {
	.name = "xring_k65b_b3c_logic",
	.test_cases = xring_k65b_b3c_cases,
};

kunit_test_suite(xring_k65b_b3c_suite);

MODULE_DESCRIPTION("KUnit suite for XRING O1 K-6.5b-Batch3C pure logic");
MODULE_LICENSE("GPL");
