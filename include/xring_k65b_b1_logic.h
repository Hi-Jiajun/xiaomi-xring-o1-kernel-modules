/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Pure C11 / Kernel-Compatible Safety & Logic Models for XRING O1 K-6.5b-Batch1
 * (GPU, Connectivity/BT, ISP/Camera Linux 6.18.32-4k Alignment & Hardening).
 *
 * Shared directly between:
 *   - Host 4-mode L1 tests (Normal / ASan+UBSan / TSan / FORTIFY=3)
 *   - Native Linux 6.18.32-4k KUnit suite (xring_k65b_b1_kunit_suite.ko)
 */
#ifndef _XRING_K65B_B1_LOGIC_H
#define _XRING_K65B_B1_LOGIC_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/stddef.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifndef u8
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
#endif
#endif

#define XR_K65B_GPU_MAX_PROF        32U
#define XR_K65B_GPU_PAGE_BUF_SIZE   4096U
#define XR_K65B_CONNFEM_MAX_OPS     32U
#define XR_K65B_DOZE_VOTER_MAX      8U
#define XR_K65B_DOZE_AP_VOTER_MAX   16U
#define XR_K65B_GPIO_MAX_BATCH      32U
#define XR_K65B_VIRTIO_MAX_VQS      16U

/*
 * 1. GPU freq usage sysfs guard (mirrors xr_gpu_freq.c gpufreq_usage_show):
 *    - Rejects NULL output or zero max_prof
 *    - Clamps BL31 prof_num <= max_prof (prevents OOB on stack/heap array)
 *    - Prevents unsigned underflow when opp_cnt == 0 or opp_cnt > prof_num
 *    - Computes safe bounded remaining buffer space matching scnprintf
 */
static inline int xring_k65b_gpufreq_usage_plan(
	u32 bl31_prof_num,
	u32 max_prof,
	u32 opp_cnt,
	u32 *out_eff_prof,
	u32 *out_eff_opp)
{
	u32 eff_prof;
	u32 eff_opp;

	if (!out_eff_prof || !out_eff_opp || max_prof == 0U)
		return -EINVAL;
	if (bl31_prof_num == 0U || bl31_prof_num > max_prof)
		return -ERANGE;
	eff_prof = bl31_prof_num;
	eff_opp = (opp_cnt > eff_prof) ? eff_prof : opp_cnt;
	*out_eff_prof = eff_prof;
	*out_eff_opp = eff_opp;
	return 0;
}

static inline size_t xring_k65b_scnprintf_advance(
	size_t cur_len,
	size_t buf_cap,
	size_t would_write)
{
	size_t avail;

	if (buf_cap == 0U || cur_len >= buf_cap - 1U)
		return (buf_cap == 0U) ? 0U : (buf_cap - 1U);
	avail = (buf_cap - 1U) - cur_len;
	return cur_len + ((would_write < avail) ? would_write : avail);
}

/*
 * 2. xr_doze voter & MMIO unbind safety guard (mirrors doze.c):
 *    - Tracks per-voter cur_voter[0..max-1] and aggregate ap_vote
 *    - Rejects out-of-range voter >= max with -EINVAL
 *    - Fails closed (no MMIO write) when mmio_mapped == false (post-remove unbind)
 *    - Validates ERR_PTR rejection vs NULL check on ioremap
 */
struct xring_k65b_doze_state {
	u8 cur_voter[XR_K65B_DOZE_AP_VOTER_MAX];
	u32 voter_count;
	bool mmio_mapped;
	bool ap_vote;
	u32 mmio_write_cnt;
	u32 last_mmio_val;
};

static inline void xring_k65b_doze_init(
	struct xring_k65b_doze_state *st,
	u32 voter_count,
	bool mmio_mapped)
{
	u32 i;

	if (!st)
		return;
	st->voter_count = (voter_count <= XR_K65B_DOZE_AP_VOTER_MAX)
			? voter_count : XR_K65B_DOZE_AP_VOTER_MAX;
	for (i = 0U; i < XR_K65B_DOZE_AP_VOTER_MAX; i++)
		st->cur_voter[i] = 0U;
	st->mmio_mapped = mmio_mapped;
	st->ap_vote = false;
	st->mmio_write_cnt = 0U;
	st->last_mmio_val = 0U;
}

static inline int xring_k65b_doze_check_ioremap(intptr_t ptr_val)
{
	if (ptr_val == 0)
		return -EINVAL;
	/* Linux IS_ERR range: (unsigned long)-4095 .. (unsigned long)-1 */
	if ((uintptr_t)ptr_val >= (uintptr_t)(-(intptr_t)4095))
		return (int)ptr_val;
	return 0;
}

static inline int xring_k65b_doze_unvote(struct xring_k65b_doze_state *st, u32 voter)
{
	u32 i;
	bool all_voted = true;

	if (!st || voter >= st->voter_count)
		return -EINVAL;
	st->cur_voter[voter] = 1U;
	for (i = 0U; i < st->voter_count; i++) {
		if (st->cur_voter[i] == 0U) {
			all_voted = false;
			break;
		}
	}
	if (all_voted && !st->ap_vote && st->mmio_mapped) {
		st->last_mmio_val = (1U << 16) | 1U;
		st->mmio_write_cnt++;
		st->ap_vote = true;
	}
	return 0;
}

static inline int xring_k65b_doze_vote(struct xring_k65b_doze_state *st, u32 voter)
{
	if (!st || voter >= st->voter_count)
		return -EINVAL;
	st->cur_voter[voter] = 0U;
	if (st->ap_vote && st->mmio_mapped) {
		st->last_mmio_val = (1U << 16);
		st->mmio_write_cnt++;
		st->ap_vote = false;
	}
	return 0;
}

static inline void xring_k65b_doze_unbind(struct xring_k65b_doze_state *st)
{
	if (!st)
		return;
	st->mmio_mapped = false;
}

/*
 * 3. connfem SKU op[] bounded append with atomic rollback
 *    (mirrors connfem_sku.c cfm_sku_fem_states_populate):
 */
struct xring_k65b_connfem_cat {
	u32 op_count;
	u32 op[XR_K65B_CONNFEM_MAX_OPS];
};

static inline int xring_k65b_connfem_append_ops(
	struct xring_k65b_connfem_cat *cat,
	const u32 *vals,
	size_t n_vals,
	u32 max_ops)
{
	u32 bk_cnt;
	size_t i;

	if (!cat || (!vals && n_vals > 0U))
		return -EINVAL;
	if (max_ops > XR_K65B_CONNFEM_MAX_OPS)
		return -EINVAL;
	if (cat->op_count > max_ops)
		return -ERANGE;

	bk_cnt = cat->op_count;
	for (i = 0U; i < n_vals; i++) {
		if (cat->op_count >= max_ops) {
			cat->op_count = bk_cnt;
			return -EINVAL;
		}
		cat->op[cat->op_count] = vals[i];
		cat->op_count++;
	}
	return 0;
}

/*
 * 4. VI5301 sysfs bin_attribute offset/count clamping
 *    (mirrors cam_tof/vi5301/xrisp_tof.c tof_{xtalk,offset}_data_read):
 *    Prevents infinite read loop when userspace passes off >= max_len,
 *    and avoids signed negative off / integer underflow.
 */
static inline int xring_k65b_bin_read_window(
	s64 off,
	size_t req_count,
	size_t max_len,
	size_t *out_off,
	size_t *out_len)
{
	size_t uoff;
	size_t rem;

	if (!out_off || !out_len)
		return -EINVAL;
	if (off < 0) {
		*out_off = 0U;
		*out_len = 0U;
		return 0;
	}
	if ((u64)off >= (u64)max_len) {
		*out_off = max_len;
		*out_len = 0U;
		return 0;
	}
	uoff = (size_t)off;
	rem = max_len - uoff;
	*out_off = uoff;
	*out_len = (req_count > rem) ? rem : req_count;
	return 0;
}

/*
 * 5. Camera sensor GPIO batch request/free with LIFO rollback
 *    (mirrors xrisp_sensor_ctrl.c xrisp_gpio_request_array / free_array):
 */
struct xring_k65b_gpio_mock_bus {
	u32 fail_at_idx;      /* >= XR_K65B_GPIO_MAX_BATCH means never fail */
	u32 requested_mask;   /* bitmask of currently held GPIOs (0..31) */
	u32 free_order[XR_K65B_GPIO_MAX_BATCH];
	u32 free_count;
};

static inline int xring_k65b_gpio_request_batch(
	struct xring_k65b_gpio_mock_bus *bus,
	const u32 *gpios,
	size_t num)
{
	size_t i;

	if (!bus || (!gpios && num > 0U) || num > XR_K65B_GPIO_MAX_BATCH)
		return -EINVAL;
	bus->free_count = 0U;
	for (i = 0U; i < num; i++) {
		if (gpios[i] >= 32U) {
			while (i--) {
				bus->requested_mask &= ~(1U << gpios[i]);
				bus->free_order[bus->free_count++] = gpios[i];
			}
			return -EINVAL;
		}
		if ((u32)i == bus->fail_at_idx || (bus->requested_mask & (1U << gpios[i]))) {
			while (i--) {
				bus->requested_mask &= ~(1U << gpios[i]);
				bus->free_order[bus->free_count++] = gpios[i];
			}
			return -EBUSY;
		}
		bus->requested_mask |= (1U << gpios[i]);
	}
	return 0;
}

static inline void xring_k65b_gpio_free_batch(
	struct xring_k65b_gpio_mock_bus *bus,
	const u32 *gpios,
	size_t num)
{
	if (!bus || !gpios || num > XR_K65B_GPIO_MAX_BATCH)
		return;
	while (num--) {
		if (gpios[num] < 32U) {
			bus->requested_mask &= ~(1U << gpios[num]);
			if (bus->free_count < XR_K65B_GPIO_MAX_BATCH)
				bus->free_order[bus->free_count++] = gpios[num];
		}
	}
}

/*
 * 6. Linux 6.11+ rproc virtio_config_ops.find_vqs queue index packing
 *    (mirrors xrisp_rproc_virtio.c rproc_virtio_find_vqs):
 */
struct xring_k65b_vq_info {
	const char *name;
	bool ctx;
};

static inline int xring_k65b_map_virtqueues(
	const struct xring_k65b_vq_info *info,
	u32 nvqs,
	s32 fail_at_qidx,
	s32 *out_qidx,
	u32 *out_created)
{
	u32 i;
	s32 qidx = 0;

	if (!out_qidx || !out_created || nvqs > XR_K65B_VIRTIO_MAX_VQS)
		return -EINVAL;
	if (nvqs > 0U && !info)
		return -EINVAL;
	for (i = 0U; i < nvqs; i++) {
		if (!info[i].name) {
			out_qidx[i] = -1;
			continue;
		}
		if (qidx == fail_at_qidx) {
			/* Simulate __rproc_virtio_del_vqs cleanup */
			while (i--)
				out_qidx[i] = -1;
			*out_created = 0U;
			return -ENOMEM;
		}
		out_qidx[i] = qidx++;
	}
	*out_created = (u32)qidx;
	return 0;
}

/*
 * 7. Camera DT gpio-req-tab-idx bounds validator
 *    (mirrors xrisp_sensor_utils.c fix where invalid idx previously returned 0):
 */
static inline int xring_k65b_validate_gpio_req_indices(
	const u32 *val_array,
	size_t count,
	u32 gpio_array_size)
{
	size_t i;

	if (!val_array && count > 0U)
		return -EINVAL;
	for (i = 0U; i < count; i++) {
		if (val_array[i] >= gpio_array_size)
			return -EINVAL;
	}
	return 0;
}

/*
 * 8. OS4 o2s distinct_hwid string-list CCI pinctrl selector
 *    (mirrors xrisp_sensor_utils.c xrisp_sensor_util_get_pinctrl_resource):
 */
static inline bool xring_k65b_str_eq(const char *a, const char *b)
{
	size_t i = 0U;

	if (!a || !b)
		return false;
	while (a[i] != '\0' && b[i] != '\0') {
		if (a[i] != b[i])
			return false;
		i++;
	}
	return a[i] == b[i];
}

static inline bool xring_k65b_distinct_hwid_match(
	const char *pcb_ver,
	const char *const *hwid_list,
	size_t count)
{
	size_t i;

	if (!pcb_ver || !hwid_list || count == 0U)
		return false;
	for (i = 0U; i < count; i++) {
		if (xring_k65b_str_eq(pcb_ver, hwid_list[i]))
			return true;
	}
	return false;
}

/*
 * 9. rproc_get_shm_region 64-bit overflow & underflow guard
 *    (mirrors xrisp_rproc_virtio.c rproc_get_shm_region):
 */
static inline bool xring_k65b_rproc_shm_bounds(
	s32 vring_len,
	u64 buf_size,
	u64 mem_len,
	u64 rsc_size,
	u64 *out_len)
{
	u64 stride;
	u64 req;

	if (!out_len)
		return false;
	*out_len = 0U;
	if (vring_len <= 0 || buf_size == 0U || buf_size > ((~(u64)0ULL) / 2ULL))
		return false;
	stride = buf_size * 2ULL;
	if ((u64)vring_len > ((~(u64)0ULL) / stride))
		return false;
	req = (u64)vring_len * stride;
	if (mem_len < rsc_size || (mem_len - rsc_size) < req)
		return false;
	*out_len = req;
	return true;
}

/*
 * 10. connfem /dev/connfem pread offset floor (prevents leaking ops fn ptrs)
 *     and thermal cdev signed count validator:
 */
static inline int xring_k65b_connfem_read_offset(
	s64 req_off,
	size_t default_off,
	size_t total_size,
	size_t req_len,
	size_t *out_off,
	size_t *out_len)
{
	size_t eff;

	if (!out_off || !out_len || default_off > total_size)
		return -EINVAL;
	if (req_off < 0)
		return -EINVAL;
	eff = ((u64)req_off < (u64)default_off) ? default_off :
	      (((u64)req_off > (u64)total_size) ? total_size : (size_t)req_off);
	if (eff >= total_size) {
		*out_off = eff;
		*out_len = 0U;
		return 0;
	}
	*out_off = eff;
	*out_len = (req_len > (total_size - eff)) ? (total_size - eff) : req_len;
	return 0;
}

static inline int xring_k65b_positive_count_to_u32(s32 raw_count, u32 *out_count)
{
	if (!out_count || raw_count <= 0)
		return -EINVAL;
	*out_count = (u32)raw_count;
	return 0;
}

#endif /* _XRING_K65B_B1_LOGIC_H */
