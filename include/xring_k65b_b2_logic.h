/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Pure C11 / Kernel-Compatible Safety & Logic Models for XRING O1 K-6.5b-Batch2
 * (Modem/PCIe, GPS/Touch/FP/SensorHub/NFC/UWB/IR, SoC/Clk/PMIC/DDR/Thermal
 * Linux 6.18.32-4k Alignment & Adversarial Hardening).
 *
 * Shared directly between:
 *   - Host 4-mode L1 tests (Normal / ASan+UBSan / TSan / FORTIFY=3)
 *   - Native Linux 6.18.32-4k KUnit suite (xring_k65b_b2_kunit_suite.ko)
 */
#ifndef _XRING_K65B_B2_LOGIC_H
#define _XRING_K65B_B2_LOGIC_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/stddef.h>
#include <linux/string.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifndef u8
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
#endif
#endif

#define XR_K65B_B2_GPS2SCP_BUF_SIZE     1024U
#define XR_K65B_B2_GPS2SCP_RING_NUM     24U
#define XR_K65B_B2_SHUB_MODULE_MAX      4U
#define XR_K65B_B2_SHUB_MSG_OS2_BYTES   8U
#define XR_K65B_B2_SHUB_MSG_OS4_BYTES   36U
#define XR_K65B_B2_SHUB_OS4_MOD_OFF     0x22U
#define XR_K65B_B2_SHUB_OS4_CMD_OFF     0x23U

#define XR_K65B_B2_SR200_RXBUF_SIZE     4096U
#define XR_K65B_B2_SR200_UCI_HDR_LEN    4U
#define XR_K65B_B2_SR200_DIR_BYTE_LEN   1U

#define XR_K65B_B2_NFC_MAX_NCI_BUF      288U
#define XR_K65B_B2_NFC_MAX_DL_BUF       554U

#define XR_K65B_B2_TOUCH_NL_HDR_LEN     16U
#define XR_K65B_B2_TOUCH_NL_STR_CAP     100U

#define XR_K65B_B2_MODEM_PARA_MAX       100U
#define XR_K65B_B2_MODEM_PANIC_CMD      17U

#define XR_K65B_B2_PCIE_MAX_PORT        2
#define XR_K65B_B2_HWLOCK_MAX_NUM       64U
#define XR_K65B_B2_CONNFEM_OPS_BYTES    56U
#define XR_K65B_B2_CONNFEM_SKU_FLAGS_OFF 21352U

/* OS4 closed struct shub_conn_to_ap_msg (36B) verified via OS4 gps_scp.ko disasm */
struct xring_os4_shub_conn_to_ap_msg {
	u8 payload[32];
	u16 len;
	u8 module;
	u8 request_cmd;
};

/*
 * 1. gps2scp ring save/read/write/module-bounds model (mirrors gps_mi/gps2scp.c)
 */
struct xring_b2_gps_slot {
	u32 msg_id;
	s32 size;
	u8 data[64];
};

struct xring_b2_gps_ring {
	s32 msg_read;
	s32 msg_write;
	struct xring_b2_gps_slot slots[4];
};

static inline int xring_b2_gps_validate_module(u32 module, u32 expected_gnss)
{
	if (module >= XR_K65B_B2_SHUB_MODULE_MAX)
		return -ERANGE;
	return (module == expected_gnss) ? 0 : -ENOENT;
}

static inline u32 xring_b2_gps_clamp_save_len(u32 req_size, u32 buf_size)
{
	if (buf_size <= 1U)
		return 0U;
	return (req_size < buf_size) ? req_size : (buf_size - 1U);
}

static inline int xring_b2_gps_ring_push(
	struct xring_b2_gps_ring *ring,
	u32 msg_id,
	const u8 *src,
	u32 req_size)
{
	u32 copy_len;
	u32 slot_cap = (u32)sizeof(ring->slots[0].data);

	if (!ring || !src)
		return -EINVAL;
	copy_len = xring_b2_gps_clamp_save_len(req_size, slot_cap);
	memset(&ring->slots[ring->msg_write], 0, sizeof(ring->slots[0]));
	if (copy_len > 0U)
		memcpy(ring->slots[ring->msg_write].data, src, copy_len);
	ring->slots[ring->msg_write].msg_id = msg_id;
	ring->slots[ring->msg_write].size = (s32)copy_len;
	ring->msg_write = (ring->msg_write + 1) % 4;
	if (ring->msg_write == ring->msg_read)
		ring->msg_read = (ring->msg_read + 1) % 4;
	return (int)copy_len;
}

static inline int xring_b2_gps_ring_pop(
	struct xring_b2_gps_ring *ring,
	u8 *dst,
	size_t count,
	bool simulate_fault)
{
	s32 stored;
	size_t out_len;
	size_t max_len;

	if (!ring)
		return -EINVAL;
	if (count == 0U)
		return 0; /* non-destructive */
	if (ring->msg_read == ring->msg_write)
		return 0;
	stored = ring->slots[ring->msg_read].size;
	if (stored < 0)
		stored = 0;
	max_len = sizeof(ring->slots[0].data) - 1U;
	out_len = (size_t)stored;
	if (out_len > max_len)
		out_len = max_len;
	if (out_len > count)
		out_len = count;
	if (simulate_fault || !dst)
		return -EFAULT; /* non-destructive on fault */
	if (out_len > 0U)
		memcpy(dst, ring->slots[ring->msg_read].data, out_len);
	ring->msg_read = (ring->msg_read + 1) % 4;
	return (int)out_len;
}

static inline int xring_b2_gps_write_validate(size_t count, u32 *out_copy_size)
{
	if (!out_copy_size)
		return -EINVAL;
	if (count < 5U)
		return -EINVAL;
	*out_copy_size = (count < XR_K65B_B2_GPS2SCP_BUF_SIZE)
		? (u32)count : XR_K65B_B2_GPS2SCP_BUF_SIZE;
	return 0;
}

/*
 * 2. uwb_sr200 copy_from_queue safety model (mirrors uwb_sr200/sr200.c)
 *    - Bounds output strictly to min(user_count, rxbuf_size - 1)
 *    - Returns -EMSGSIZE when first packet exceeds user_count (no overflow!)
 *    - Preserves original rx_count untouched on copy_to_user -EFAULT!
 */
static inline int xring_b2_sr200_plan_dequeue(
	s32 node_rx_count,
	s32 hdr_len,
	s32 dir_len,
	size_t cur_index,
	size_t user_count,
	size_t rxbuf_cap,
	bool fault_on_payload,
	size_t *out_payload_len,
	size_t *out_total_len,
	bool *out_drop_corrupt,
	bool *out_consumed)
{
	size_t limit;
	size_t plen = 0U;
	size_t olen;

	if (!out_payload_len || !out_total_len || !out_drop_corrupt || !out_consumed ||
	    hdr_len <= 0 || dir_len < 0 || rxbuf_cap <= 1U)
		return -EINVAL;
	*out_payload_len = 0U;
	*out_total_len = 0U;
	*out_drop_corrupt = false;
	*out_consumed = false;

	if (user_count == 0U)
		return 0;
	limit = (user_count < (rxbuf_cap - 1U)) ? user_count : (rxbuf_cap - 1U);
	if (node_rx_count < hdr_len) {
		*out_drop_corrupt = true;
		return 0;
	}
	if (node_rx_count > hdr_len + dir_len)
		plen = (size_t)(node_rx_count - hdr_len - dir_len);
	olen = (size_t)hdr_len + plen;
	if (olen > limit || cur_index > limit - olen)
		return (cur_index == 0U) ? -EMSGSIZE : 0;
	if (fault_on_payload)
		return -EFAULT;
	*out_payload_len = plen;
	*out_total_len = olen;
	*out_consumed = true;
	return (int)olen;
}

/*
 * 3. nfc-mi read/print clamp model (mirrors nfc-mi/{i2c_drv.c,common.c})
 */
static inline size_t xring_b2_nfc_clamp_read(size_t req_count)
{
	return (req_count > XR_K65B_B2_NFC_MAX_NCI_BUF)
		? XR_K65B_B2_NFC_MAX_NCI_BUF : req_count;
}

static inline size_t xring_b2_nfc_clamp_log_len(size_t req_len)
{
	return (req_len > XR_K65B_B2_NFC_MAX_DL_BUF)
		? XR_K65B_B2_NFC_MAX_DL_BUF : req_len;
}

/*
 * 4. xiaomi_touch_dijun netlink nl_data_ready clamp model
 */
static inline int xring_b2_touch_nl_copy(
	const u8 *skb_data,
	size_t skb_len,
	u32 nlmsg_len,
	char *out_str,
	size_t out_cap,
	size_t *out_copied)
{
	size_t payload_len;
	size_t clen;

	if (!out_str || out_cap == 0U || !out_copied)
		return -EINVAL;
	memset(out_str, 0, out_cap);
	*out_copied = 0U;
	if (!skb_data || skb_len < XR_K65B_B2_TOUCH_NL_HDR_LEN)
		return -EINVAL;
	if (nlmsg_len < XR_K65B_B2_TOUCH_NL_HDR_LEN || skb_len < (size_t)nlmsg_len)
		return -EINVAL;
	payload_len = (size_t)nlmsg_len - XR_K65B_B2_TOUCH_NL_HDR_LEN;
	clen = (payload_len < (out_cap - 1U)) ? payload_len : (out_cap - 1U);
	if (clen > 0U)
		memcpy(out_str, skb_data + XR_K65B_B2_TOUCH_NL_HDR_LEN, clen);
	out_str[clen] = '\0';
	*out_copied = clen;
	return 0;
}

/*
 * 5. wwan_gpio_pwrctl xiaomi_modem_drv_para_set guard (blocks cmd 17 NULL deref!)
 */
static inline int xring_b2_modem_para_validate(const u8 *buf, size_t count)
{
	if (!buf || count < 2U || count > XR_K65B_B2_MODEM_PARA_MAX)
		return -EINVAL;
	if (buf[0] == XR_K65B_B2_MODEM_PANIC_CMD)
		return -EPERM;
	return 0;
}

/*
 * 6. mtk_pcie_wwan throughput div-by-zero & socket refcount helper
 */
static inline u64 xring_b2_dltput_mbps(u64 bytes, s64 elapsed_ms)
{
	if (elapsed_ms <= 0)
		return 0ULL;
	return (bytes * 8ULL) / ((u64)elapsed_ms * 1000ULL);
}

static inline int xring_b2_sock_release_plan(bool is_fullsock, s32 *refs)
{
	if (!refs || *refs <= 0)
		return -EINVAL;
	if (is_fullsock) {
		*refs -= 1;
		return (*refs == 0) ? 1 : 0; /* 1 => caller invokes sk_free */
	}
	if (*refs > 1) {
		*refs -= 1;
		return 0;
	}
	/* Last ref of non-full TW/REQ sock retained safely when GKI lacks sock_gen_put */
	return -EAGAIN;
}

/*
 * 7. pcie_xring signed port bounds & of_property_read_string polarity guard
 */
static inline bool xring_b2_pcie_port_valid(s32 port)
{
	return port >= 0 && port < XR_K65B_B2_PCIE_MAX_PORT;
}

static inline bool xring_b2_pcie_ep_name_match(
	int of_read_rc,
	const char *ep_dev_type,
	const char *target_name)
{
	if (of_read_rc != 0 || !ep_dev_type || !target_name)
		return false;
	return strcmp(ep_dev_type, target_name) == 0;
}

/*
 * 8. xr_hwspinlock DT bank allocation overflow validator
 */
static inline int xring_b2_hwlock_validate_dt(
	u32 ip_num,
	const u32 *per_ip_locks,
	size_t bank_hdr_size,
	size_t lock_elem_size,
	u32 *out_total_locks,
	size_t *out_alloc_bytes)
{
	u32 total = 0U;
	u32 i;
	size_t mul;

	if (!per_ip_locks || !out_total_locks || !out_alloc_bytes)
		return -EINVAL;
	if (ip_num == 0U || ip_num > XR_K65B_B2_HWLOCK_MAX_NUM)
		return -EINVAL;
	for (i = 0U; i < ip_num; i++) {
		if (per_ip_locks[i] > XR_K65B_B2_HWLOCK_MAX_NUM - total)
			return -EINVAL;
		total += per_ip_locks[i];
	}
	if (total == 0U || lock_elem_size == 0U)
		return -EINVAL;
	if ((size_t)total > (SIZE_MAX - bank_hdr_size) / lock_elem_size)
		return -EOVERFLOW;
	mul = (size_t)total * lock_elem_size;
	*out_total_locks = total;
	*out_alloc_bytes = bank_hdr_size + mul;
	return 0;
}

/*
 * 9. xr_regulator snapshot-before-unregister & peri_dvs NUL-termination & walt_thermal sysctl
 */
static inline int xring_b2_walt_temp_update(
	u32 data[2],
	const s32 *user_vals,
	size_t user_count)
{
	s32 tmp[2];
	size_t i;

	if (!data || (!user_vals && user_count > 0U) || user_count > 2U)
		return -EINVAL;
	/* Pre-init from existing data so 1-element writes never read uninitialized stack */
	tmp[0] = (s32)data[0];
	tmp[1] = (s32)data[1];
	for (i = 0U; i < user_count; i++)
		tmp[i] = user_vals[i];
	for (i = 0U; i < 2U; i++) {
		if (tmp[i] < 1000)
			return -EINVAL;
	}
	data[0] = (u32)tmp[0];
	data[1] = (u32)tmp[1];
	return 0;
}

static inline int xring_b2_peri_dvs_copy_str(
	const char *ubuf,
	size_t cnt,
	char out[10])
{
	if (!ubuf || !out)
		return -EINVAL;
	memset(out, 0, 10U);
	if (cnt > 9U)
		return -ENOMEM;
	if (cnt > 0U)
		memcpy(out, ubuf, cnt);
	out[9] = '\0';
	return (int)cnt;
}

/*
 * 10. connfem live SKU pread offset clamp (exact 6.18.32 BTF offsets: 56 / 21352)
 */
static inline int xring_b2_connfem_sku_pread_plan(
	s64 offset,
	size_t req_len,
	size_t *out_eff_off,
	size_t *out_eff_len)
{
	size_t eff;
	size_t avail;

	if (!out_eff_off || !out_eff_len)
		return -EINVAL;
	if (offset < 0)
		return -EINVAL;
	eff = (offset < (s64)XR_K65B_B2_CONNFEM_OPS_BYTES)
		? XR_K65B_B2_CONNFEM_OPS_BYTES
		: (size_t)offset;
	if (eff >= XR_K65B_B2_CONNFEM_SKU_FLAGS_OFF) {
		*out_eff_off = eff;
		*out_eff_len = 0U;
		return 0;
	}
	avail = XR_K65B_B2_CONNFEM_SKU_FLAGS_OFF - eff;
	*out_eff_off = eff;
	*out_eff_len = (req_len < avail) ? req_len : avail;
	return 0;
}

/*
 * 11. xr_nv bio_read/bio_write cross-page order & overflow guard
 */
static inline int xring_b2_nv_bio_order(
	s64 offset,
	size_t len,
	u32 blkbits,
	u32 page_size,
	u32 max_order,
	u32 *out_off_in_page,
	u32 *out_order)
{
	u32 off_in_page;
	size_t total;
	u32 order = 0U;
	size_t span;

	if (!out_off_in_page || !out_order || page_size == 0U)
		return -EINVAL;
	if (offset < 0 || len == 0U || blkbits < 9U || blkbits >= 31U)
		return -EINVAL;
	off_in_page = (u32)((u64)offset & ((1ULL << blkbits) - 1ULL));
	if (len > SIZE_MAX - (size_t)off_in_page)
		return -EINVAL;
	total = (size_t)off_in_page + len;
	span = (size_t)page_size;
	while (span < total) {
		if (order >= max_order || span > SIZE_MAX / 2U)
			return -EINVAL;
		span <<= 1;
		order++;
	}
	*out_off_in_page = off_in_page;
	*out_order = order;
	return 0;
}

/*
 * 12. xiaomi_touch_dijun mmap physical range bounds & overflow guard
 */
static inline int xring_b2_touch_mmap_validate(
	u64 phy_base,
	u64 pgoff,
	u64 size,
	u64 map_size,
	u32 page_shift,
	u64 *out_pfn)
{
	u64 off;
	u64 pos;

	if (!out_pfn || phy_base == 0U || size == 0U || map_size == 0U || page_shift >= 32U)
		return -EINVAL;
	if (pgoff > ((~(u64)0ULL) >> page_shift))
		return -EINVAL;
	off = pgoff << page_shift;
	if (off >= map_size || size > map_size - off)
		return -EINVAL;
	if (phy_base > (~(u64)0ULL) - off)
		return -EINVAL;
	pos = phy_base + off;
	*out_pfn = pos >> page_shift;
	return 0;
}

/*
 * 13. walt_thermal signed temperature comparison & xring_avs SMC size bounds
 */
static inline int xring_b2_walt_temp_classify(s32 temp_mc, u32 trip_mc, u32 hyst_mc)
{
	if (trip_mc > 0x7fffffffU || hyst_mc > 0x7fffffffU)
		return -EINVAL;
	if (temp_mc >= (s32)trip_mc)
		return 1;
	if (temp_mc <= (s32)hyst_mc)
		return -1;
	return 0;
}

static inline int xring_b2_avs_size_valid(u32 smc_size, u32 nv_data_bytes)
{
	if (smc_size < 8U || smc_size > nv_data_bytes)
		return -EINVAL;
	return 0;
}

/*
 * 14. ir_spi LIRC_SET_SEND_MODE buffer resize state machine (no UAF on OOM or p==0)
 */
static inline int xring_b2_ir_spi_resize_plan(
	u32 cur_len,
	u32 cur_cap,
	u32 new_len,
	u32 max_buf,
	bool alloc_ok,
	u32 *out_len,
	u32 *out_cap)
{
	if (!out_len || !out_cap || new_len > max_buf)
		return -EINVAL;
	*out_len = cur_len;
	*out_cap = cur_cap;
	if (cur_len == new_len)
		return 0;
	if (new_len == 0U) {
		*out_len = 0U;
		*out_cap = 0U;
		return 0;
	}
	if (cur_len != 0U || new_len > cur_cap || cur_cap == 0U) {
		if (!alloc_ok)
			return -ENOMEM;
		*out_cap = new_len;
	}
	*out_len = new_len;
	return 0;
}

#endif /* _XRING_K65B_B2_LOGIC_H */
