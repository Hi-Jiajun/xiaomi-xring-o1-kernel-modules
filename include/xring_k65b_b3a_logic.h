/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Pure-logic boundary & safety models for XRING O1 K-6.5b-Batch3A drivers
 * (shared by host C11 L1 4-mode tests and Linux 6.18.32-4k KUnit suite).
 *
 * Covers:
 *   - dump_display saturating cursor advancement (no unsigned size underflow)
 *   - dmd_core client registry slot scan, duplicate rejection, buff_size bounds,
 *     unregister ownership check, and exit fence
 *   - xm_power zero-divisor protection (delta_time / divisor / c == 0)
 *   - xring_ocm lock-balance state machine and misc_deregister-before-destroy
 *   - dw_wdt old_wdt clear-before-free & wq teardown order
 *   - gic_routing NULL/ERR_PTR errno normalization
 *   - xrsp_driver PTR_ERR(NULL) guard and mutex-before-publish ordering
 *   - synaptics_tcm2 PT85/PT86 rawdiff dispatch validation
 *   - fts_touch_spi printHex_data negative count & buffer bound guard
 *   - tcpci_timer teardown ordering (alarm_cancel + kthread_stop + put_task_struct)
 *   - hpc_{mem,cdev,rpmsg,xrp_task} remove() misc_deregister-first ordering
 */
#ifndef _XRING_K65B_B3A_LOGIC_H
#define _XRING_K65B_B3A_LOGIC_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
#endif

#define XR_B3A_DMD_MAX_CLIENTS 16U
#define XR_B3A_DMD_NAME_MAX    32U

/* 1. dump_display saturating append (mirrors scnprintf cursor fix) */
static inline size_t xring_b3a_dump_append(char *buf, size_t cap, size_t *pos,
					   const char *seg, size_t seg_len)
{
	size_t rem;
	size_t take;

	if (!buf || !pos || !seg || cap == 0U)
		return 0U;
	if (*pos >= cap - 1U) {
		buf[cap - 1U] = '\0';
		return 0U;
	}
	rem = (cap - 1U) - *pos;
	take = (seg_len < rem) ? seg_len : rem;
	if (take > 0U)
		memcpy(buf + *pos, seg, take);
	*pos += take;
	buf[*pos] = '\0';
	return take;
}

/* 2. dmd_core client registry model */
struct xring_b3a_dmd_slot {
	bool in_use;
	char name[XR_B3A_DMD_NAME_MAX];
	size_t buff_size;
	u32 notify_pending;
	u32 token;
};

struct xring_b3a_dmd_reg {
	bool exiting;
	u32 next_token;
	struct xring_b3a_dmd_slot slots[XR_B3A_DMD_MAX_CLIENTS];
};

static inline int xring_b3a_dmd_register(struct xring_b3a_dmd_reg *reg,
					 const char *name, size_t buff_size,
					 u32 *out_slot, u32 *out_token)
{
	int free_idx = -1;
	size_t nlen;
	u32 i;

	if (!reg || reg->exiting || !name || name[0] == '\0' || buff_size < 2U)
		return -EINVAL;
	nlen = strnlen(name, XR_B3A_DMD_NAME_MAX);
	if (nlen >= XR_B3A_DMD_NAME_MAX)
		return -ENAMETOOLONG;

	/* Scan ALL slots for duplicates even after finding an earlier free slot */
	for (i = 0U; i < XR_B3A_DMD_MAX_CLIENTS; i++) {
		if (!reg->slots[i].in_use) {
			if (free_idx < 0)
				free_idx = (int)i;
			continue;
		}
		if (strncmp(reg->slots[i].name, name, XR_B3A_DMD_NAME_MAX) == 0)
			return -EEXIST;
	}
	if (free_idx < 0)
		return -ENOSPC;

	reg->next_token++;
	if (reg->next_token == 0U)
		reg->next_token = 1U;
	reg->slots[free_idx].in_use = true;
	memcpy(reg->slots[free_idx].name, name, nlen + 1U);
	reg->slots[free_idx].buff_size = buff_size;
	reg->slots[free_idx].notify_pending = 0U;
	reg->slots[free_idx].token = reg->next_token;
	if (out_slot)
		*out_slot = (u32)free_idx;
	if (out_token)
		*out_token = reg->next_token;
	return 0;
}

static inline int xring_b3a_dmd_record_len(const struct xring_b3a_dmd_reg *reg,
					   u32 slot, s32 formatted_len,
					   size_t *out_avail)
{
	size_t avail;

	if (!reg || reg->exiting || slot >= XR_B3A_DMD_MAX_CLIENTS)
		return -EINVAL;
	if (!reg->slots[slot].in_use || reg->slots[slot].buff_size < 2U)
		return -ENOENT;
	avail = reg->slots[slot].buff_size - 1U;
	if (out_avail)
		*out_avail = avail;
	if (formatted_len < 0 || (size_t)formatted_len >= reg->slots[slot].buff_size)
		return -E2BIG;
	return 0;
}

static inline int xring_b3a_dmd_unregister(struct xring_b3a_dmd_reg *reg,
					   u32 slot, u32 token)
{
	if (!reg || slot >= XR_B3A_DMD_MAX_CLIENTS)
		return -EINVAL;
	if (!reg->slots[slot].in_use || reg->slots[slot].token != token)
		return -ENOENT;
	reg->slots[slot].in_use = false;
	reg->slots[slot].notify_pending = 0U;
	reg->slots[slot].token = 0U;
	reg->slots[slot].name[0] = '\0';
	reg->slots[slot].buff_size = 0U;
	return 0;
}

/* 3. xm_power safe division model (prevents delta_time / divisor / c == 0 trap) */
static inline u64 xring_b3a_xm_power_safe_rate(u64 num, u64 delta_time, u64 scale)
{
	if (delta_time == 0U || scale == 0U)
		return 0U;
	if (num > (u64)-1 / scale)
		return (num / delta_time) * scale;
	return (num * scale) / delta_time;
}

/* 4. xring_ocm lock-balance model for npu_ocm_free() error paths */
static inline int xring_b3a_ocm_free_locked(bool pool_ready, bool id_found,
					    int *lock_depth)
{
	int ret = 0;

	if (!lock_depth)
		return -EINVAL;
	(*lock_depth)++;
	if (!pool_ready) {
		ret = -ENODEV;
		goto out_unlock;
	}
	if (!id_found) {
		ret = -ENOENT;
		goto out_unlock;
	}
out_unlock:
	(*lock_depth)--;
	return ret;
}

/* 5. NULL / ERR_PTR errno normalization (gic_routing & xrsp_driver) */
static inline int xring_b3a_ptr_or_errno(bool is_null, bool is_err,
					 int err_val, int null_errno)
{
	if (is_err)
		return (err_val < 0) ? err_val : -EINVAL;
	if (is_null)
		return (null_errno < 0) ? null_errno : -ENOMEM;
	return 0;
}

/* 6. synaptics_tcm2 PT85/PT86 rawdiff dispatch check */
#define XR_B3A_SYNA_TEST_PT85 85U
#define XR_B3A_SYNA_TEST_PT86 86U

static inline int xring_b3a_syna_select_rawdiff(u32 test_item, bool has_pt85,
						bool has_pt86, u32 *out_sel)
{
	if (!out_sel)
		return -EINVAL;
	if (test_item == XR_B3A_SYNA_TEST_PT85 && has_pt85) {
		*out_sel = XR_B3A_SYNA_TEST_PT85;
		return 0;
	}
	if (test_item == XR_B3A_SYNA_TEST_PT86 && has_pt86) {
		*out_sel = XR_B3A_SYNA_TEST_PT86;
		return 0;
	}
	*out_sel = 0U;
	return -EINVAL;
}

/* 7. fts_touch_spi printHex_data count & buffer capacity validation */
static inline int xring_b3a_fts_hex_format_len(s32 count, size_t dst_cap,
					       size_t *out_bytes)
{
	size_t needed;

	if (!out_bytes || count < 0 || dst_cap == 0U)
		return -EINVAL;
	if ((size_t)count > (dst_cap - 1U) / 3U)
		return -EOVERFLOW;
	needed = (size_t)count * 3U;
	*out_bytes = needed;
	return 0;
}

/* 8. Teardown ordering validation (misc_deregister BEFORE timer/kthread/pool free) */
enum xring_b3a_teardown_step {
	XR_B3A_TD_DEREGISTER_DEV = 1,
	XR_B3A_TD_STOP_TIMER_OR_WORK = 2,
	XR_B3A_TD_STOP_KTHREAD = 3,
	XR_B3A_TD_PUT_TASK = 4,
	XR_B3A_TD_DESTROY_RESOURCES = 5,
};

static inline bool xring_b3a_teardown_order_valid(const u8 *steps, size_t n)
{
	size_t i;

	if (!steps || n == 0U)
		return false;
	for (i = 1U; i < n; i++) {
		if (steps[i] < steps[i - 1U])
			return false;
	}
	return steps[0] == (u8)XR_B3A_TD_DEREGISTER_DEV &&
	       steps[n - 1U] == (u8)XR_B3A_TD_DESTROY_RESOURCES;
}

/* 9. xring_usb_rndis IDA range bound (0..999) */
static inline int xring_b3a_rndis_ida_valid(int id)
{
	return (id >= 0 && id <= 999) ? 0 : -ENOSPC;
}

/* 10. xr_spi_mmio Linux 6.18 DMA mapped helper equivalence */
static inline bool xring_b3a_spi_xfer_dma_mapped(bool tx_sg_mapped, bool rx_sg_mapped)
{
	return tx_sg_mapped || rx_sg_mapped;
}

/* --- baseline Adversarial Security Review Models --- */

/* 11. mitee-tui TUI_IO_ACK .bss overflow bound & font copy range validation */
#define XR_B3A_TUI_RSP_SIZE 36U

static inline int xring_b3a_tui_ack_len_valid(u64 buf_len, size_t rsp_size)
{
	if (buf_len > (u64)rsp_size)
		return -EINVAL;
	return 0;
}

static inline int xring_b3a_tui_font_slice(s32 shm_size, size_t alloc_size,
					   size_t offset, size_t req_size,
					   size_t *out_copy, bool *out_done)
{
	size_t font_sz;
	size_t avail;
	size_t take;

	if (!out_copy || !out_done)
		return -EINVAL;
	if (shm_size <= 0 || (size_t)shm_size > alloc_size)
		return -EINVAL;
	font_sz = (size_t)shm_size;
	if (offset >= font_sz) {
		*out_copy = 0U;
		*out_done = false;
		return -EINVAL;
	}
	avail = font_sz - offset;
	take = (req_size > avail) ? avail : req_size;
	*out_copy = take;
	*out_done = (take >= avail);
	return 0;
}

/* 12. Overflow-safe mmap page bounds (tui_shm & xrp_mdr) */
static inline int xring_b3a_mmap_pages_valid(u64 base_addr, bool require_nonzero_base,
					     u64 obj_bytes, u64 pgoff, u64 vma_pgs,
					     u32 page_shift)
{
	u64 max_pages;

	if (page_shift >= 63U || vma_pgs == 0U)
		return -EINVAL;
	if (require_nonzero_base && base_addr == 0U)
		return -EINVAL;
	max_pages = obj_bytes >> page_shift;
	if (max_pages == 0U)
		return -EINVAL;
	if (pgoff > max_pages || vma_pgs > max_pages - pgoff)
		return -EINVAL;
	return 0;
}

/* 13. xrp_task & tui_shm refcount lifecycle state machine (prevents UAF/double-free) */
struct xring_b3a_ref_node {
	bool in_container;
	u32 refcnt;
	bool freed;
};

static inline void xring_b3a_ref_init(struct xring_b3a_ref_node *n, bool inserted)
{
	n->in_container = inserted;
	n->refcnt = 1U;
	n->freed = false;
}

static inline bool xring_b3a_ref_get(struct xring_b3a_ref_node *n)
{
	if (!n || n->freed || n->refcnt == 0U)
		return false;
	n->refcnt++;
	return true;
}

static inline bool xring_b3a_ref_put(struct xring_b3a_ref_node *n)
{
	if (!n || n->freed || n->refcnt == 0U)
		return false;
	n->refcnt--;
	if (n->refcnt == 0U) {
		n->freed = true;
		return true;
	}
	return false;
}

static inline bool xring_b3a_ref_unlink_once(struct xring_b3a_ref_node *n)
{
	if (!n || !n->in_container)
		return false;
	n->in_container = false;
	return xring_b3a_ref_put(n);
}

/* 14. fts_proc driver_test_read bounds (no 13B slab OOB, no neg pos, count clamped) */
static inline int xring_b3a_fts_proc_slice(s64 pos, s32 limit, size_t user_count,
					   size_t chunk_max, bool has_buf,
					   size_t *out_copy)
{
	size_t avail;
	size_t take;

	if (!out_copy || pos < 0)
		return -EINVAL;
	if (user_count == 0U) {
		*out_copy = 0U;
		return 0;
	}
	if (!has_buf || limit <= 0 || pos >= (s64)limit) {
		*out_copy = 0U;
		return 0;
	}
	avail = (size_t)((s64)limit - pos);
	take = (avail < chunk_max) ? avail : chunk_max;
	if (user_count < take)
		take = user_count;
	*out_copy = take;
	return 0;
}

/* 15. ab_slot_bootable_write strict slot/bootable & NUL-cap validation */
static inline int xring_b3a_ab_slot_validate_write(size_t count, size_t max_args_len,
						   u32 slot, u32 bootable)
{
	if (count == 0U || count >= max_args_len)
		return -EINVAL;
	if (slot > 1U || bootable > 1U)
		return -EINVAL;
	return 0;
}

/* 16. hardwareinfo sysfs append capacity (reserves '\n' + NUL inside 4096B PAGE_SIZE) */
static inline int xring_b3a_hwinfo_can_append(size_t cur_len, size_t add_len, size_t max_buf)
{
	if (add_len == 0U || max_buf < 2U)
		return -EINVAL;
	if (cur_len >= max_buf - 1U || add_len >= (max_buf - 1U - cur_len))
		return -ENOSPC;
	return 0;
}

/* 17. hpc_rpmsg write length guard & OCM/DMA rollback selector */
static inline int xring_b3a_rpmsg_write_len_valid(size_t len)
{
	return (len > 0U && len <= 65536U) ? 0 : -EINVAL;
}

/* 18. Review2: tcpc_sc660x/sc2150 safe byte log peek (no *(u16 *) 1B stack OOB/UB) */
static inline u16 xring_b3a_tcpc_peek_log_val(const u8 *buf, int len)
{
	if (!buf || len <= 0)
		return 0U;
	if (len == 1)
		return (u16)buf[0];
	return (u16)buf[0] | ((u16)buf[1] << 8);
}

/* 19. Review2: fastbootlog_print offset validation (no u32 header-size underflow) */
static inline int xring_b3a_fastbootlog_range_valid(u32 start, u32 end,
						    u32 total_size, u32 hdr_size,
						    u32 *out_seg1, u32 *out_seg2)
{
	u32 max_data;

	if (!out_seg1 || !out_seg2 || total_size <= hdr_size)
		return -EINVAL;
	max_data = total_size - hdr_size;
	if (start > max_data || end > max_data)
		return -EINVAL;
	if (start < end) {
		*out_seg1 = end - start;
		*out_seg2 = 0U;
	} else if (start > end) {
		*out_seg1 = max_data - start;
		*out_seg2 = end;
	} else {
		*out_seg1 = 0U;
		*out_seg2 = 0U;
	}
	return 0;
}

/* 20. Review2: mdr_read two-slice bounded copy (no 10 MiB user buffer overflow) */
static inline int xring_b3a_mdr_dump_slice(s64 pos, size_t req,
					   size_t part1_size, size_t part2_size,
					   size_t *out_n1, size_t *out_n2)
{
	size_t total, upos, rem, n1 = 0U, n2 = 0U;

	if (!out_n1 || !out_n2 || pos < 0)
		return -EINVAL;
	if (part1_size > (size_t)-1 - part2_size)
		return -EOVERFLOW;
	total = part1_size + part2_size;
	if (req == 0U || (u64)pos >= (u64)total) {
		*out_n1 = 0U;
		*out_n2 = 0U;
		return 0;
	}
	upos = (size_t)pos;
	rem = total - upos;
	if (req < rem)
		rem = req;
	if (upos < part1_size) {
		n1 = part1_size - upos;
		if (rem < n1)
			n1 = rem;
		rem -= n1;
	}
	n2 = rem;
	*out_n1 = n1;
	*out_n2 = n2;
	return 0;
}

/* 21. Review2: mitee_tui font slice bounded by destination size_in */
static inline int xring_b3a_tui_font_slice_bounded(s32 shm_size, size_t alloc_size,
						   size_t offset, size_t req_size,
						   size_t dst_size_in,
						   size_t *out_copy, bool *out_done)
{
	size_t rem, take;

	if (!out_copy || !out_done)
		return -EINVAL;
	if (shm_size <= 0 || (size_t)shm_size > alloc_size)
		return -EINVAL;
	if (offset >= (size_t)shm_size)
		return -EINVAL;
	rem = (size_t)shm_size - offset;
	take = (req_size < rem) ? req_size : rem;
	if (dst_size_in < take)
		take = dst_size_in;
	*out_copy = take;
	*out_done = (take >= rem);
	return 0;
}

/* 22. Review2: mitee_tui display buffer width * height * 4 overflow check */
static inline int xring_b3a_tui_display_buf_size(u64 width, u64 height, u64 *out_bytes)
{
	u64 pixels;

	if (!out_bytes || width == 0U || height == 0U)
		return -EINVAL;
	if (width > ((u64)-1) / height)
		return -EOVERFLOW;
	pixels = width * height;
	if (pixels > ((u64)-1) / 4ULL)
		return -EOVERFLOW;
	*out_bytes = pixels * 4ULL;
	return 0;
}

/* 23. Review2: xring_trng fail-closed when CONFIG_XRING_RSP disabled or output all-zero */
static inline int xring_b3a_trng_validate_msg(bool rsp_enabled, int ffa_rc,
					      u64 msg_ret,
					      u64 d0, u64 d1, u64 d2, u64 d3)
{
	if (!rsp_enabled)
		return -ENODEV;
	if (ffa_rc != 0)
		return ffa_rc;
	if (msg_ret != 0ULL)
		return -EIO;
	if ((d0 | d1 | d2 | d3) == 0ULL)
		return -EIO;
	return 0;
}

#endif /* _XRING_K65B_B3A_LOGIC_H */
