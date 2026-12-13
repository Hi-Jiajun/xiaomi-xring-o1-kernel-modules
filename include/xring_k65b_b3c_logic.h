/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Pure, self-contained host & KUnit logic models for XRING O1 K-6.5b-Batch3C
 * (43 MCA modules + xr_kdump + xr_minidump).
 * Compiled in both C11 userspace (Normal / ASan+UBSan / TSan / FORTIFY=3)
 * and Linux 6.18.32-4k KUnit (aarch64 synchronous MTE KASAN + KCFI).
 */
#ifndef XRING_K65B_B3C_LOGIC_H
#define XRING_K65B_B3C_LOGIC_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/string.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#endif

#define XRING_B3C_MIEVENT_TABLE_COUNT		63
#define XRING_B3C_MIEVENT_ENTRY_SIZE		560U
#define XRING_B3C_MIEVENT_PLUG_COUNT		55
#define XRING_B3C_MIEVENT_TIME_COUNT		8
#define XRING_B3C_MIEVENT_STR_MAX_LEN		128U

#define XRING_B3C_CHARGER_PART_MAGIC		0x20240725U
#define XRING_B3C_CHARGER_PART_HOST_KERNEL	4U
#define XRING_B3C_CHARGER_PART_HOST_LAST	8U
#define XRING_B3C_CHARGER_PART_INFO_LAST	11U

#define XRING_B3C_ADAPTER_CAP_MAX_NR		7
#define XRING_B3C_ADAPTER_POWER_CAP_SIZE	0xd0U

#define XRING_B3C_VOTE_MIN			0
#define XRING_B3C_VOTE_MAX			1
#define XRING_B3C_VOTE_SET_ANY			2
#define XRING_B3C_NUM_VOTABLE_TYPES		3

#define XRING_B3C_PATH_CTRL_USB			(1U << 0)
#define XRING_B3C_PATH_CTRL_WLS			(1U << 1)
#define XRING_B3C_PATH_CTRL_WLS_REV		(1U << 2)
#define XRING_B3C_PATH_CTRL_OTG			(1U << 3)
#define XRING_B3C_PATH_CTRL_VDD			(1U << 4)

#define XRING_B3C_SMARTCHG_MAX_VOLT_STEPS	8

static inline int xring_b3c_mievent_validate_index(int type_index)
{
	if (type_index < 0 || type_index >= XRING_B3C_MIEVENT_TABLE_COUNT)
		return -EINVAL;
	return 0;
}

static inline int xring_b3c_mievent_check_string(const char *s, size_t max_len)
{
	size_t n;

	if (!s || max_len == 0)
		return -EINVAL;
	n = strnlen(s, max_len);
	if (n >= max_len)
		return -E2BIG;
	return (int)n;
}

static inline int xring_b3c_mievent_safe_inc(int count)
{
	if (count < 0)
		return 0;
	if (count >= INT_MAX)
		return INT_MAX;
	return count + 1;
}

static inline bool xring_b3c_mievent_should_upload_time(int64_t now_s,
							int64_t last_s,
							int64_t interval_s)
{
	if (interval_s <= 0)
		return false;
	if (last_s == 0)
		return true;
	if (now_s < last_s)
		return false;
	return (now_s - last_s) >= interval_s;
}

static inline int xring_b3c_sysfs_match_index(int matched_idx, int max_devs)
{
	if (max_devs <= 0)
		return -EINVAL;
	if (matched_idx < 0 || matched_idx >= max_devs)
		return -ENODEV;
	return matched_idx;
}

static inline int xring_b3c_battmngr_voter_type_valid(int type)
{
	if (type < 0 || type >= XRING_B3C_NUM_VOTABLE_TYPES)
		return -EINVAL;
	return 0;
}

static inline int xring_b3c_battmngr_vote_eval(int type, const uint8_t *enabled,
					       const int *values, int num_clients,
					       int latest_id,
					       int *out_result, int *out_id)
{
	int i;
	int eff_res;
	int eff_id = -EINVAL;

	if (!enabled || !values || !out_result || !out_id || num_clients <= 0)
		return -EINVAL;

	switch (type) {
	case XRING_B3C_VOTE_MIN:
		eff_res = INT_MAX;
		for (i = 0; i < num_clients; i++) {
			if (enabled[i] && eff_res > values[i]) {
				eff_res = values[i];
				eff_id = i;
			}
		}
		if (eff_id == -EINVAL)
			eff_res = -EINVAL;
		break;
	case XRING_B3C_VOTE_MAX:
		eff_res = INT_MIN;
		for (i = 0; i < num_clients; i++) {
			if (enabled[i] && eff_res < values[i]) {
				eff_res = values[i];
				eff_id = i;
			}
		}
		if (eff_id == -EINVAL)
			eff_res = -EINVAL;
		break;
	case XRING_B3C_VOTE_SET_ANY:
		eff_res = 0;
		for (i = 0; i < num_clients; i++)
			eff_res |= (enabled[i] ? 1 : 0);
		eff_id = latest_id;
		break;
	default:
		return -EINVAL;
	}

	*out_result = eff_res;
	*out_id = eff_id;
	return 0;
}

static inline int xring_b3c_smartchg_validate_mmap(uint64_t vm_pgoff,
						   uint64_t vm_len,
						   uint64_t page_size)
{
	if (page_size == 0)
		return -EINVAL;
	if (vm_pgoff != 0 || vm_len == 0 || vm_len > page_size)
		return -EINVAL;
	return 0;
}

static inline int xring_b3c_smartchg_validate_basp_header(uint64_t total_len,
							  uint64_t buffer_size,
							  uint64_t hdr_size,
							  bool map_flag)
{
	if (buffer_size < hdr_size)
		return -EINVAL;
	if (total_len < hdr_size)
		return -EINVAL;
	if (map_flag && total_len > buffer_size)
		return -EINVAL;
	return 0;
}

static inline int xring_b3c_smartchg_validate_step_size(int step_size, int max_steps)
{
	if (max_steps <= 0)
		return -EINVAL;
	if (step_size < 0 || step_size > max_steps)
		return -EINVAL;
	return 0;
}

static inline int xring_b3c_smartchg_advance_spec_offset(size_t offset,
							 size_t mmap_size,
							 size_t steps_off,
							 size_t spec_size,
							 int step_size,
							 size_t curve_size,
							 size_t *next_out)
{
	size_t rem;
	size_t payload;

	if (!next_out || curve_size == 0 || steps_off > spec_size)
		return -EINVAL;
	if (offset > mmap_size || spec_size > mmap_size - offset)
		return -EINVAL;
	if (step_size < 0)
		return -EINVAL;
	rem = mmap_size - offset - steps_off;
	if ((size_t)step_size > rem / curve_size)
		return -EINVAL;
	payload = (size_t)step_size * curve_size;
	*next_out = offset + steps_off + payload;
	return 0;
}

static inline int xring_b3c_path_control_update_mask(uint32_t cur_mask,
						     uint32_t src,
						     bool enable,
						     uint32_t *out_mask)
{
	if (!out_mask)
		return -EINVAL;
	switch (src) {
	case XRING_B3C_PATH_CTRL_USB:
	case XRING_B3C_PATH_CTRL_WLS:
	case XRING_B3C_PATH_CTRL_WLS_REV:
	case XRING_B3C_PATH_CTRL_OTG:
	case XRING_B3C_PATH_CTRL_VDD:
		*out_mask = enable ? (cur_mask | src) : (cur_mask & ~src);
		return 0;
	default:
		return -EINVAL;
	}
}

static inline size_t xring_b3c_nanosic_clamp_reg_len(uint8_t reg_len, size_t buf_cap)
{
	return ((size_t)reg_len > buf_cap) ? buf_cap : (size_t)reg_len;
}

static inline int xring_b3c_charger_partition_validate(uint32_t magic,
						       uint32_t host,
						       uint32_t info_type)
{
	if (magic != XRING_B3C_CHARGER_PART_MAGIC)
		return -EINVAL;
	if (host >= XRING_B3C_CHARGER_PART_HOST_LAST)
		return -ERANGE;
	if (info_type >= XRING_B3C_CHARGER_PART_INFO_LAST)
		return -ERANGE;
	return 0;
}

/* Exact fixed checksum32 from xr_kdump.c & xr_minidump.c (i < count, no 1-byte OOB) */
static inline uint32_t xring_b3c_checksum32(const uint8_t *buf, uint32_t count)
{
	uint64_t sum = 0;
	uint32_t left = 0;
	uint32_t pos = 0;
	uint32_t i;

	if (!buf && count > 0)
		return 0U;

	while (count >= sizeof(uint32_t)) {
		uint32_t word = 0;

		memcpy(&word, buf + pos, sizeof(word));
		sum += word;
		pos += sizeof(uint32_t);
		count -= sizeof(uint32_t);
	}

	if (count > 0) {
		for (i = 0; i < count; i++)
			((uint8_t *)&left)[i] = buf[pos + i];
		sum += left;
	}

	while (sum >> 32)
		sum = (sum & 0xffffffffULL) + (sum >> 32);

	return (uint32_t)(~sum);
}

static inline int xring_b3c_adapter_cap_idx_valid(int idx)
{
	if (idx < 0 || idx >= XRING_B3C_ADAPTER_CAP_MAX_NR)
		return -ERANGE;
	return 0;
}

static inline int xring_b3c_kprobe_percpu_range_valid(uint64_t start, uint64_t end)
{
	if (start == 0 || end <= start)
		return -ENOENT;
	return 0;
}

/* R2 adversarial regression helpers (pure C11, host + kernel) */
static inline int xring_b3c_nanosic_temp_hold_check(uint8_t temp_idx,
						    uint8_t prev_idx,
						    size_t map_len)
{
	if (prev_idx >= map_len)
		return 0;
	if ((int)temp_idx - (int)prev_idx == 1)
		return 1;
	return 0;
}

static inline int xring_b3c_pd_auth_hex_needed(size_t hex_len, size_t out_cap,
					       size_t *out_bytes)
{
	size_t needed;

	if (out_cap == 0)
		return -EINVAL;
	needed = (hex_len / 2U) + (hex_len % 2U);
	if (needed > out_cap)
		return -EOVERFLOW;
	if (out_bytes)
		*out_bytes = needed;
	return 0;
}

static inline int xring_b3c_wls_debug_args_check(size_t count, size_t cap,
						 bool needs_arg1)
{
	if (count == 0 || count > cap)
		return -EINVAL;
	if (needs_arg1 && count < 2)
		return -EINVAL;
	return 0;
}

static inline bool xring_b3c_reserved_mem_contains(uint64_t res_start,
						   uint64_t res_end,
						   uint64_t addr,
						   uint64_t size)
{
	if (size == 0)
		return false;
	return res_start <= addr && addr <= res_end && (size - 1ULL) <= (res_end - addr);
}

static inline int xring_b3c_smartchg_validate_mmap_v2(unsigned long pgoff,
						      unsigned long size,
						      unsigned long page_size,
						      bool is_exec)
{
	if (is_exec)
		return -EPERM;
	if (pgoff != 0 || size == 0 || size > page_size)
		return -EINVAL;
	return 0;
}

static inline int xring_b3c_smartchg_validate_basp_strict(size_t total_len,
							  size_t buffer_size,
							  size_t hdr_size,
							  size_t page_size)
{
	if (buffer_size < hdr_size || total_len < hdr_size)
		return -EINVAL;
	if (total_len > buffer_size || total_len > page_size)
		return -EINVAL;
	return 0;
}

/* R3 adversarial regression helpers (pure C11, host + kernel) */
struct xring_b3c_basp_hdr_model {
	uint32_t checksum;
	int32_t type;
	int32_t total_len;
	int32_t jeita_ffc_term_size;
	int32_t jeita_normal_term_size;
	int32_t wired_ffc_size;
	int32_t wired_normal_size;
	int32_t wls_ffc_size;
	int32_t wls_normal_size;
};

static inline int xring_b3c_walk_specs_model(const uint8_t *buf, size_t total_len,
					     size_t *off_io, int32_t count,
					     size_t spec_hdr_sz, size_t step_off,
					     size_t curve_sz)
{
	size_t off = *off_io;
	int32_t i;

	if (count < 0 || curve_sz == 0 || step_off + sizeof(int32_t) > spec_hdr_sz)
		return -EINVAL;
	for (i = 0; i < count; i++) {
		int32_t step_size = 0;
		size_t rem;

		if (off > total_len || spec_hdr_sz > total_len - off)
			return -EINVAL;
		memcpy(&step_size, buf + off + step_off, sizeof(step_size));
		if (step_size < 0)
			return -EINVAL;
		rem = total_len - off - spec_hdr_sz;
		if ((size_t)step_size > rem / curve_sz)
			return -EINVAL;
		off += spec_hdr_sz + (size_t)step_size * curve_sz;
	}
	*off_io = off;
	return 0;
}

static inline int xring_b3c_smartchg_validate_basp_full(const uint8_t *snap,
							size_t total_len,
							size_t page_size,
							size_t *wired_off_out,
							size_t *wls_off_out)
{
	struct xring_b3c_basp_hdr_model hdr;
	const size_t jeita_sz = 20U; /* sizeof(struct smart_batt_jeita_term_para) */
	const size_t spec_hdr_sz = 24U; /* offsetof(struct smart_batt_spec, steps) */
	const size_t step_off = 20U; /* offsetof(struct smart_batt_spec, step_size) */
	const size_t curve_sz = 12U; /* sizeof(struct smart_batt_spec_curve) */
	size_t offset = sizeof(hdr);
	size_t jeita_cnt;

	if (!snap || total_len < sizeof(hdr) || total_len > page_size)
		return -EINVAL;
	memcpy(&hdr, snap, sizeof(hdr));
	if (hdr.jeita_ffc_term_size < 0 || hdr.jeita_normal_term_size < 0 ||
	    hdr.wired_ffc_size < 0 || hdr.wired_normal_size < 0 ||
	    hdr.wls_ffc_size < 0 || hdr.wls_normal_size < 0)
		return -EINVAL;
	jeita_cnt = (size_t)hdr.jeita_ffc_term_size + (size_t)hdr.jeita_normal_term_size;
	if (jeita_cnt > (total_len - offset) / jeita_sz)
		return -EINVAL;
	offset += jeita_cnt * jeita_sz;
	if (wired_off_out)
		*wired_off_out = offset;
	if (xring_b3c_walk_specs_model(snap, total_len, &offset, hdr.wired_ffc_size,
				       spec_hdr_sz, step_off, curve_sz) ||
	    xring_b3c_walk_specs_model(snap, total_len, &offset, hdr.wired_normal_size,
				       spec_hdr_sz, step_off, curve_sz))
		return -EINVAL;
	if (wls_off_out)
		*wls_off_out = offset;
	if (xring_b3c_walk_specs_model(snap, total_len, &offset, hdr.wls_ffc_size,
				       spec_hdr_sz, step_off, curve_sz) ||
	    xring_b3c_walk_specs_model(snap, total_len, &offset, hdr.wls_normal_size,
				       spec_hdr_sz, step_off, curve_sz))
		return -EINVAL;
	return 0;
}

static inline int xring_b3c_kdump_next_cap(int cur_max, size_t elem_sz, int *out_max)
{
	size_t old_sz;

	if (!out_max || cur_max <= 0 || cur_max > (INT_MAX >> 1) || elem_sz == 0)
		return -EOVERFLOW;
	if ((size_t)cur_max > (SIZE_MAX >> 1) / elem_sz)
		return -EOVERFLOW;
	old_sz = (size_t)cur_max * elem_sz;
	if (old_sz > (SIZE_MAX >> 1))
		return -EOVERFLOW;
	*out_max = cur_max << 1;
	return 0;
}

static inline int xring_b3c_cp_debugfs_clamp_count(int val, int max_count)
{
	if (val > max_count)
		return max_count;
	if (val < 1)
		return 1;
	return val;
}

static inline uint8_t xring_b3c_pd_auth_odd_nibble(char c)
{
	int v = ((c > '9') && ((c <= 'F') || (c <= 'f'))) ? (c - 48 - 7) : (c - 48);

	return (uint8_t)(v & 0x0f);
}

#endif /* XRING_K65B_B3C_LOGIC_H */
