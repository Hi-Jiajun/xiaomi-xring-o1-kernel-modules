/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Pure-logic boundary & safety models for XRING O1 K-6.5b-Batch3B drivers
 * (shared by host C11 L1 4-mode tests and Linux 6.18.32-4k KUnit suite).
 *
 * Covers:
 *   - syna_tcm_crc6 bounds-safe 16-entry nibble CRC6 (exact equivalence to ref)
 *   - miev write_kbuf offset/size overflow & kfifo_out_peek short-read guard
 *   - millet recv_handler netlink skb/nlmsg_len validation & cached owner check
 *   - minet_set_app nla_len header/u32-array count overflow validation
 *   - miicmpfilter strict wlan0/wlan1 match & ICMP/inner-IPv4/UDP offset check
 *   - sla config_file_write zero-len / oversize rejection & atomic-free detach
 *   - xr_rpmb ioctl req/resp zeroing & copy_to_user only on ret == 0
 *   - xring_smmu debugfs NUL-termination & SMMU_INFO_MAX param cap
 *   - mca_parse_dts col == 0 div-zero & row*col multiplication overflow guard
 *   - mca_voter 4-mode election (AND/OR/MIN/MAX) & negative votable_type guard
 *   - mca_charge_interface rd_len < 2 underflow guard & shipmode copy bound
 *   - mca_platform_loadsw_class index bounds (no off-by-one j == MAX write)
 *   - mca_log log_index strict < MCA_LOG_BUFF_COUNT guard
 *   - hwid sysfs bitfield extraction & init return-0 lifecycle state machine
 *   - xm_usb_pri_interface unlock-before-cancel_work_sync state ordering
 */
#ifndef _XRING_K65B_B3B_LOGIC_H
#define _XRING_K65B_B3B_LOGIC_H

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
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
#endif

/* 1. synaptics_tcm2 CRC-6 nibble lookup (no UBSAN brk #0x551e) */
static inline u8 xring_b3b_syna_crc6(const u8 *p, size_t len)
{
	static const u16 crc6_table[16] = {
		0x0000, 0x0103, 0x0206, 0x0305,
		0x040c, 0x050f, 0x060a, 0x0709,
		0x0818, 0x091b, 0x0a1e, 0x0b1d,
		0x0c14, 0x0d17, 0x0e12, 0x0f11,
	};
	u16 r = 0x3f;
	size_t i;

	if (!p)
		return 0;
	for (i = 0; i < len; i++) {
		r ^= p[i];
		r = ((r << 4) ^ crc6_table[(r >> 4) & 0x0f]) & 0xff;
		r = ((r << 4) ^ crc6_table[(r >> 4) & 0x0f]) & 0xff;
	}
	return (u8)(r & 0x3f);
}

static inline u8 xring_b3b_syna_crc6_bitwise(const u8 *p, size_t len)
{
	u8 r = 0x3f;
	size_t i;
	int b;

	if (!p)
		return 0;
	for (i = 0; i < len; i++) {
		r ^= p[i];
		for (b = 0; b < 8; b++) {
			if (r & 0x80)
				r = (u8)((r << 1) ^ 0x03);
			else
				r = (u8)(r << 1);
		}
	}
	return (u8)(r & 0x3f);
}

/* 2. miev write_kbuf bounds & kfifo peek short-read guard */
#define XRING_B3B_MIEV_BUF_MAX 2048

static inline int xring_b3b_miev_check_write_range(int offset, int size, int buf_max)
{
	if (buf_max <= 0 || offset < 0 || size <= 0)
		return -EINVAL;
	if (offset > buf_max || size > buf_max - offset)
		return -EINVAL;
	return 0;
}

static inline int xring_b3b_miev_check_peek_read(int peek_len, size_t user_size, int buf_max)
{
	if (user_size == 0)
		return 0;
	if (peek_len <= 0 || peek_len > buf_max)
		return -EIO;
	if ((size_t)peek_len > user_size)
		return -EINVAL;
	return peek_len;
}

/* 3. millet recv_handler netlink frame + owner validation */
#define XRING_B3B_MILLET_TYPES_NUM 7

static inline int xring_b3b_millet_validate_nl(u32 skb_len, u32 nlmsg_len,
					       u32 need_space, u32 owner)
{
	if (nlmsg_len < need_space || skb_len < need_space || skb_len < nlmsg_len)
		return -EINVAL;
	if (owner == 0 || owner >= XRING_B3B_MILLET_TYPES_NUM)
		return -ERANGE;
	return 0;
}

/* 4. minet_set_app nla_len and u32 array count validation */
#define XRING_B3B_MINET_SET_APP_HDR 8U
#define XRING_B3B_MINET_NL_SET_APP  1U

static inline int xring_b3b_minet_validate_set_app(size_t nla_len, u16 type,
						   u16 opt, u32 cnt)
{
	size_t max_uids;

	if (nla_len < XRING_B3B_MINET_SET_APP_HDR)
		return -EINVAL;
	if (type != XRING_B3B_MINET_NL_SET_APP)
		return -EINVAL;
	max_uids = (nla_len - XRING_B3B_MINET_SET_APP_HDR) / sizeof(u32);
	if (opt == 1 || opt == 2) {
		if ((size_t)cnt > max_uids)
			return -EINVAL;
		return 0;
	}
	if (opt == 3)
		return 0;
	return -EINVAL;
}

/* 5. miicmpfilter strict iface match + ICMP/inner IPv4/UDP header bounds */
static inline bool xring_b3b_miicmp_iface_match(const char *ifname)
{
	if (!ifname)
		return false;
	return strcmp(ifname, "wlan0") == 0 || strcmp(ifname, "wlan1") == 0;
}

static inline int xring_b3b_miicmp_udp_offset(u32 skb_len, u32 net_off,
					      u8 outer_ihl_words,
					      u8 inner_ihl_words,
					      u8 inner_proto,
					      u32 *out_udp_off)
{
	u64 icmp_off, inner_off, udp_off;

	if (!out_udp_off || outer_ihl_words < 5 || inner_ihl_words < 5)
		return -EINVAL;
	if (inner_proto != 17) /* IPPROTO_UDP */
		return -EPROTONOSUPPORT;
	icmp_off = (u64)net_off + (u64)outer_ihl_words * 4ULL;
	inner_off = icmp_off + 8ULL; /* sizeof(struct icmphdr) */
	if (inner_off + 20ULL > skb_len)
		return -EMSGSIZE;
	udp_off = inner_off + (u64)inner_ihl_words * 4ULL;
	if (udp_off + 8ULL > skb_len) /* sizeof(struct udphdr) */
		return -EMSGSIZE;
	*out_udp_off = (u32)udp_off;
	return 0;
}

/* 6. sla config_file_write count validation & spinlock-free proc_remove order */
static inline int xring_b3b_sla_validate_cmd_len(size_t count, size_t cmd_max)
{
	if (count == 0 || cmd_max < 2 || count >= cmd_max)
		return -EINVAL;
	return 0;
}

static inline int xring_b3b_sla_check_teardown_order(bool lock_held_during_proc_remove,
						     bool proc_removed_before_nf_unreg)
{
	if (lock_held_during_proc_remove)
		return -EDEADLK;
	if (!proc_removed_before_nf_unreg)
		return -EPERM;
	return 0;
}

/* 7. xr_rpmb ioctl bounds & response copy policy */
#define XRING_B3B_RPMB_CMD_MAX_LEN 32768U

static inline int xring_b3b_rpmb_validate_reqresp(u32 len, u32 rlen,
						  u64 req_ptr, u64 resp_ptr)
{
	if (!len || !rlen || !req_ptr || !resp_ptr)
		return -EINVAL;
	if (len > XRING_B3B_RPMB_CMD_MAX_LEN || rlen > XRING_B3B_RPMB_CMD_MAX_LEN)
		return -EINVAL;
	return 0;
}

static inline bool xring_b3b_rpmb_should_copy_resp(long op_ret)
{
	return op_ret == 0;
}

/* 8. xring_smmu debugfs write & param bounds */
static inline int xring_b3b_smmu_validate_debug_write(size_t len, size_t cmd_buf_sz,
						      u32 info_num, u32 info_max,
						      u32 parsed_params)
{
	if (!len || cmd_buf_sz < 2 || len >= cmd_buf_sz)
		return -EINVAL;
	if (info_num == 0 || info_num > info_max)
		return -ENAVAIL;
	if (parsed_params > info_max)
		return -EINVAL;
	return 0;
}

/* 9. mca_parse_dts division-by-zero & row*col overflow guard */
static inline int xring_b3b_mca_dts_array_shape(u32 total_elems, u32 col,
						u32 max_rows, u32 *out_rows)
{
	u32 rows;

	if (!out_rows || col == 0)
		return -EINVAL;
	if (total_elems == 0 || (total_elems % col) != 0)
		return -EINVAL;
	rows = total_elems / col;
	if (rows > max_rows)
		return -EOVERFLOW;
	if (col > 0 && rows > 0xffffffffU / col)
		return -EOVERFLOW;
	*out_rows = rows;
	return 0;
}

/* 10. mca_voter 4-mode election (0=MIN, 1=MAX, 2=OR, 3=AND) */
enum xring_b3b_vote_mode {
	XRING_B3B_VOTE_MIN = 0,
	XRING_B3B_VOTE_MAX = 1,
	XRING_B3B_VOTE_OR  = 2,
	XRING_B3B_VOTE_AND = 3,
	XRING_B3B_VOTE_NUM = 4,
};

struct xring_b3b_vote_slot {
	bool enabled;
	int value;
};

static inline int xring_b3b_mca_elect(int mode, const struct xring_b3b_vote_slot *slots,
				      size_t n, int default_val, int *out_val)
{
	size_t i;
	bool any = false;
	int best = default_val;

	if (!out_val || mode < 0 || mode >= XRING_B3B_VOTE_NUM)
		return -EINVAL;
	if (n > 0 && !slots)
		return -EINVAL;

	if (mode == XRING_B3B_VOTE_MIN)
		best = INT_MAX;
	else if (mode == XRING_B3B_VOTE_MAX)
		best = INT_MIN;
	else
		best = 0;

	for (i = 0; i < n; i++) {
		if (!slots[i].enabled)
			continue;
		any = true;
		switch (mode) {
		case XRING_B3B_VOTE_MIN:
			if (slots[i].value < best)
				best = slots[i].value;
			break;
		case XRING_B3B_VOTE_MAX:
			if (slots[i].value > best)
				best = slots[i].value;
			break;
		case XRING_B3B_VOTE_OR:
			if (slots[i].value) {
				*out_val = slots[i].value;
				return 0;
			}
			best = slots[i].value;
			break;
		case XRING_B3B_VOTE_AND:
			if (!slots[i].value) {
				*out_val = 0;
				return 0;
			}
			best = slots[i].value;
			break;
		}
	}
	*out_val = any ? best : default_val;
	return 0;
}

/* 11. mca_charge_interface suspend char extract (no size_t underflow) & store cap */
static inline char xring_b3b_mca_cif_last_state_char(const char *rd_buf)
{
	size_t len;

	if (!rd_buf)
		return '0';
	len = strlen(rd_buf);
	if (len < 2)
		return '0';
	return rd_buf[len - 2];
}

static inline int xring_b3b_mca_cif_validate_store_len(size_t count, size_t max_rw_buf)
{
	if (max_rw_buf < 3 || count >= max_rw_buf - 2)
		return -EINVAL;
	return 0;
}

/* 12. mca_log index strict upper bound (no off-by-one == max) */
static inline int xring_b3b_mca_log_validate_index(int value, int buff_count)
{
	if (buff_count <= 0 || value < 0 || value >= buff_count)
		return -EINVAL;
	return 0;
}

/* 13. mca_platform_loadsw_class role & count clamp */
static inline int xring_b3b_loadsw_validate_count(int dt_count, int req_num,
						  int max_num, int *out_num)
{
	if (!out_num || max_num <= 0 || dt_count < 0 || dt_count > max_num)
		return -EINVAL;
	if (req_num < 0 || req_num > dt_count)
		*out_num = dt_count;
	else
		*out_num = req_num;
	return 0;
}

/* 14. hwid bitfield extraction (exact match to sibling-recovered/vili-r-oss/include/linux/hwid.h) */
static inline u32 xring_b3b_hwid_country(u32 raw) { return (raw & 0xfff00000U) >> 20; }
static inline u32 xring_b3b_hwid_major(u32 raw)   { return (raw & 0xffff0000U) >> 16; }
static inline u32 xring_b3b_hwid_minor(u32 raw)   { return (raw & 0x0000ffffU); }
static inline u32 xring_b3b_hwid_build(u32 raw)   { return (raw & 0x000f0000U) >> 16; }

/* 15. mi_mempool threshold MB -> 4KiB pages conversion without s32 overflow */
static inline int xring_b3b_mempool_mb_to_pages(u32 mb, u64 *out_pages)
{
	if (!out_pages || mb > 65536U)
		return -EINVAL;
	*out_pages = ((u64)mb * 1048576ULL) / 4096ULL;
	return 0;
}

/* 16. xm_usb_pri_interface unlock-before-sync-cancel state machine */
static inline bool xring_b3b_xm_usb_can_cancel_sync(bool spinlock_held,
						    bool in_task_ctx,
						    bool irqs_off,
						    bool in_atomic_ctx)
{
	return !spinlock_held && in_task_ctx && !irqs_off && !in_atomic_ctx;
}

/* 17. Exact synaptics_touchcom_core_dev.h syna_tcm_crc6 table & bitwise ref */
static inline u8 xring_b3b_syna_crc6_real(const u8 *p, unsigned int bits)
{
	u16 r = (u16)(0x003FU << 2);
	u16 x;
	static const u16 crc6_table[16] = {
		0, 268, 536, 788, 1072, 1340, 1576, 1828,
		2144, 2412, 2680, 2932, 3152, 3420, 3656, 3908,
	};

	if (!p)
		return 0;
	for (; bits > 8; bits -= 8) {
		r ^= *p++;
		r = (u16)(((r << 4) ^ crc6_table[(r >> 4) & 0x0FU]) & 0xFFU);
		r = (u16)(((r << 4) ^ crc6_table[(r >> 4) & 0x0FU]) & 0xFFU);
	}
	if (bits > 0) {
		x = *p;
		while (bits--) {
			if (x & 0x80U)
				r ^= 0x80U;
			x <<= 1;
			r <<= 1;
			if (r & 0x100U)
				r ^= (0x03U << 2);
		}
	}
	return (u8)((r >> 2) & 0x3FU);
}

static inline u8 xring_b3b_syna_crc6_real_bitwise(const u8 *p, unsigned int bits)
{
	u16 r = (u16)(0x003FU << 2);
	unsigned int i = 0;

	if (!p)
		return 0;
	while (bits > 0) {
		unsigned int chunk = bits > 8 ? 8 : bits;
		u16 x = p[i++];

		bits -= chunk;
		while (chunk--) {
			if (x & 0x80U)
				r ^= 0x80U;
			x <<= 1;
			r <<= 1;
			if (r & 0x100U)
				r ^= (0x03U << 2);
		}
	}
	return (u8)((r >> 2) & 0x3FU);
}

/* 18. sla mmap bounds/permissions, iface name filter, and deinit ordering */
static inline int xring_b3b_sla_validate_mmap(u64 pgoff, u64 size,
					      u64 aligned_buf_sz,
					      bool want_write,
					      bool want_exec,
					      bool fmode_write)
{
	if (pgoff != 0 || size == 0 || size > aligned_buf_sz)
		return -EINVAL;
	if (want_exec || (want_write && !fmode_write))
		return -EPERM;
	return 0;
}

static inline bool xring_b3b_sla_valid_iface(const char *name, size_t max_len)
{
	size_t i, n;

	if (!name || max_len < 2 || name[0] == '\0')
		return false;
	n = strnlen(name, max_len);
	if (n == 0 || n >= max_len)
		return false;
	if ((n == 1 && name[0] == '.') ||
	    (n == 2 && name[0] == '.' && name[1] == '.'))
		return false;
	for (i = 0; i < n; i++) {
		unsigned char c = (unsigned char)name[i];

		if (c == '/' || c <= 0x20 || c >= 0x7f)
			return false;
	}
	return true;
}

static inline int xring_b3b_sla_check_deinit_order(bool cfg_before_nf,
						   bool nf_before_drain,
						   bool drain_before_dir)
{
	if (!cfg_before_nf || !nf_before_drain || !drain_before_dir)
		return -EINVAL;
	return 0;
}

/* 19. ftun getsockopt signed int len check (blocks negative -> size_t wrap) */
static inline int xring_b3b_ftun_validate_getsockopt_len(int len, size_t need)
{
	if (len < 0 || (size_t)len < need)
		return -EINVAL;
	return 0;
}

/* 20. xm_usb_pri_interface EP0 setup wLength DMA bound */
#define XRING_B3B_XM_USB_EP0_BUFSIZ 4096U

static inline int xring_b3b_xm_usb_validate_ep0_len(u16 wlen, u16 max_buf)
{
	if (wlen > max_buf)
		return -EINVAL;
	return 0;
}

#endif /* _XRING_K65B_B3B_LOGIC_H */
