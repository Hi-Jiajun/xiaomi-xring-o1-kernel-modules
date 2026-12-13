/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * XRING O1 K-4 Independent Pure-Logic Cores
 *
 * Dual-environment header (Linux 6.18.32-4k kernel + host C11 L1 4-mode
 * tests + native KUnit + L3 golden replay + xr_ufs_fiemap userspace CLI)
 * covering all K-4 security memory, TEE, and UFS 4.0 anti-aging contracts:
 *   1. mitee_dynamic_secmem : ALLOC/FREE table, refcount, 0x7<<60 check, LIFO drain
 *   2. mitee                : ca_current_hash 16KiB align, metadata wire layout, FF-A lend
 *   3. xr_mem_s1            : 64B OS4 UAPI layout, u64 sfd split/join, TEE exec packet
 *   4. xr_ufs               : JEDEC UFS 4.0/3.1 FBO/FBS CDB 0x3B/0x3C + DESC 0x0A + fastdiscard
 *   5. xr_ufs_fiemap        : extent filtering, inward block alignment, coalescing, 24-bit split
 *
 * All offsets, command IDs, and masks are verified directly against OS4.0.5.0
 * disassembly (no proprietary code copied).
 */
#ifndef _XRING_K4_LOGIC_H_
#define _XRING_K4_LOGIC_H_

#include "xring_o1_abi_contracts.h"
#include "xring_protocol_codecs.h"

#ifdef __KERNEL__
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/limits.h>
#include <linux/errno.h>
#else
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifndef EOVERFLOW
#define EOVERFLOW 75
#endif
#ifndef ENOSPC
#define ENOSPC 28
#endif
#ifndef EEXIST
#define EEXIST 17
#endif
#ifndef EBUSY
#define EBUSY 16
#endif
#ifndef ENOENT
#define ENOENT 2
#endif
#ifndef ERANGE
#define ERANGE 34
#endif
#ifndef ENOTTY
#define ENOTTY 25
#endif
#ifndef EACCES
#define EACCES 13
#endif
#ifndef E2BIG
#define E2BIG 7
#endif
#endif

/* =========================================================================
 * 1. mitee_dynamic_secmem pure-logic ALLOC/FREE table & validation
 * ========================================================================= */
#define XRING_K4_SECMEM_ACTION_ALLOC     6U
#define XRING_K4_SECMEM_ACTION_FREE      7U
#define XRING_K4_SECMEM_HEAP_TUI         0x1U
#define XRING_K4_SECMEM_HEAP_SYSTEM      0x100U
/* Disasm: bics xzr, #0x7000000000000000, x0; b.ne fail -> all 3 bits set */
#define XRING_K4_SECMEM_TUI_SFD_MASK     0x7000000000000000ULL
#define XRING_K4_SECMEM_MAX_ALLOC_SIZE   0x40000000U /* 1 GiB upper guard */
#define XRING_K4_SECMEM_MAX_TOTAL_BYTES  0x100000000ULL /* 4 GiB pool guard */
#define XRING_K4_SECMEM_MAX_ENTRIES      64U

struct xring_k4_secmem_entry {
	bool active;
	bool has_attach;
	u32 heap_id;
	u32 size;
	u32 refcount;
	u64 sfd;
	u64 seq;
};

struct xring_k4_secmem_table {
	struct xring_k4_secmem_entry slots[XRING_K4_SECMEM_MAX_ENTRIES];
	u32 active_count;
	u64 total_bytes;
	u64 next_seq;
};

static inline void xring_k4_secmem_decode_arg(u64 packed_arg2, u32 *heap_id, u32 *size)
{
	if (heap_id)
		*heap_id = (u32)(packed_arg2 >> 32);
	if (size)
		*size = (u32)(packed_arg2 & 0xFFFFFFFFULL);
}

static inline u64 xring_k4_secmem_encode_arg(u32 heap_id, u32 size)
{
	return (((u64)heap_id) << 32) | (u64)size;
}

static inline const char *xring_k4_secmem_heap_name(u32 heap_id)
{
	if (heap_id == XRING_K4_SECMEM_HEAP_TUI)
		return "xring_tui_display_tee";
	if (heap_id == XRING_K4_SECMEM_HEAP_SYSTEM)
		return "system";
	return NULL;
}

static inline bool xring_k4_secmem_size_valid(u32 size)
{
	return size > 0U && size <= XRING_K4_SECMEM_MAX_ALLOC_SIZE;
}

static inline bool xring_k4_secmem_sfd_valid(u32 heap_id, u64 sfd)
{
	if (heap_id == XRING_K4_SECMEM_HEAP_TUI)
		return (sfd & XRING_K4_SECMEM_TUI_SFD_MASK) == XRING_K4_SECMEM_TUI_SFD_MASK;
	if (heap_id == XRING_K4_SECMEM_HEAP_SYSTEM)
		return sfd != 0ULL;
	return false;
}

static inline void xring_k4_secmem_table_init(struct xring_k4_secmem_table *tbl)
{
	if (!tbl)
		return;
	memset(tbl, 0, sizeof(*tbl));
}

static inline int xring_k4_secmem_table_insert(struct xring_k4_secmem_table *tbl,
					       u64 sfd, u32 heap_id, u32 size,
					       bool has_attach)
{
	u32 i;
	int free_idx = -1;

	if (!tbl || !xring_k4_secmem_heap_name(heap_id))
		return -EINVAL;
	if (!xring_k4_secmem_size_valid(size))
		return -EINVAL;
	if (!xring_k4_secmem_sfd_valid(heap_id, sfd))
		return -EINVAL;
	if (tbl->total_bytes > XRING_K4_SECMEM_MAX_TOTAL_BYTES - (u64)size)
		return -EOVERFLOW;
	if (tbl->next_seq == 0xFFFFFFFFFFFFFFFFULL)
		return -EOVERFLOW;

	for (i = 0U; i < XRING_K4_SECMEM_MAX_ENTRIES; i++) {
		if (tbl->slots[i].active) {
			if (tbl->slots[i].sfd == sfd)
				return -EEXIST;
		} else if (free_idx < 0) {
			free_idx = (int)i;
		}
	}
	if (free_idx < 0)
		return -ENOSPC;

	tbl->slots[free_idx].active = true;
	tbl->slots[free_idx].has_attach = has_attach;
	tbl->slots[free_idx].heap_id = heap_id;
	tbl->slots[free_idx].size = size;
	tbl->slots[free_idx].refcount = 1U;
	tbl->slots[free_idx].sfd = sfd;
	tbl->slots[free_idx].seq = ++tbl->next_seq;
	tbl->active_count++;
	tbl->total_bytes += (u64)size;
	return 0;
}

static inline int xring_k4_secmem_table_get(struct xring_k4_secmem_table *tbl, u64 sfd)
{
	u32 i;

	if (!tbl || sfd == 0ULL)
		return -EINVAL;
	for (i = 0U; i < XRING_K4_SECMEM_MAX_ENTRIES; i++) {
		if (tbl->slots[i].active && tbl->slots[i].sfd == sfd) {
			if (tbl->slots[i].refcount == 0xFFFFFFFFU)
				return -EOVERFLOW;
			tbl->slots[i].refcount++;
			return 0;
		}
	}
	return -ENOENT;
}

static inline int xring_k4_secmem_table_put(struct xring_k4_secmem_table *tbl, u64 sfd,
					    struct xring_k4_secmem_entry *released_out,
					    bool *freed_out)
{
	u32 i;

	if (freed_out)
		*freed_out = false;
	if (!tbl || sfd == 0ULL)
		return -EINVAL;
	for (i = 0U; i < XRING_K4_SECMEM_MAX_ENTRIES; i++) {
		if (tbl->slots[i].active && tbl->slots[i].sfd == sfd) {
			if (tbl->slots[i].refcount > 1U) {
				tbl->slots[i].refcount--;
				return 0;
			}
			if (released_out)
				*released_out = tbl->slots[i];
			tbl->total_bytes -= (u64)tbl->slots[i].size;
			tbl->active_count--;
			memset(&tbl->slots[i], 0, sizeof(tbl->slots[i]));
			if (freed_out)
				*freed_out = true;
			return 0;
		}
	}
	return -ENOENT;
}

static inline int xring_k4_secmem_table_remove(struct xring_k4_secmem_table *tbl, u64 sfd,
					       struct xring_k4_secmem_entry *out)
{
	u32 i;

	if (!tbl || sfd == 0ULL)
		return -EINVAL;
	for (i = 0U; i < XRING_K4_SECMEM_MAX_ENTRIES; i++) {
		if (tbl->slots[i].active && tbl->slots[i].sfd == sfd) {
			if (tbl->slots[i].refcount > 1U)
				return -EBUSY;
			if (out)
				*out = tbl->slots[i];
			tbl->total_bytes -= (u64)tbl->slots[i].size;
			tbl->active_count--;
			memset(&tbl->slots[i], 0, sizeof(tbl->slots[i]));
			return 0;
		}
	}
	return -ENOENT;
}

static inline bool xring_k4_secmem_table_pop_lifo(struct xring_k4_secmem_table *tbl,
						  struct xring_k4_secmem_entry *out)
{
	u32 i;
	int best = -1;
	u64 best_seq = 0ULL;

	if (!tbl || tbl->active_count == 0U)
		return false;
	for (i = 0U; i < XRING_K4_SECMEM_MAX_ENTRIES; i++) {
		if (tbl->slots[i].active && tbl->slots[i].seq >= best_seq) {
			best_seq = tbl->slots[i].seq;
			best = (int)i;
		}
	}
	if (best < 0)
		return false;
	if (out)
		*out = tbl->slots[best];
	tbl->total_bytes -= (u64)tbl->slots[best].size;
	tbl->active_count--;
	memset(&tbl->slots[best], 0, sizeof(tbl->slots[best]));
	return true;
}

/* =========================================================================
 * 2. mitee ca_current_hash, metadata_to_msg_param & FF-A memory_lend tracker
 * ========================================================================= */
#define XRING_K4_TEE_LOGIN_REE_KERNEL    0x80000000U
#define XRING_K4_TEE_LDM_REQ_FLAGS       0x42U /* DMA_BUF | KERNEL_MAPPED */
#define XRING_K4_MITEE_CA_HASH_ALIGN     0x4000ULL /* 16 KiB zero-pad */
#define XRING_K4_MITEE_CA_HASH_MAX_CODE  0x7FFFC000ULL /* < 2 GiB aligned */
#define XRING_K4_MITEE_CA_HASH_HEX_LEN   65U /* 64 lowercase hex + NUL */
#define XRING_K4_MITEE_CA_PATH_MAX       128U /* strlen(path) < 128 */
#define XRING_K4_MITEE_OVERLAYFS_MAGIC   0x794C7630UL
#define XRING_K4_MITEE_SUPP_AUTH_PATH    "/vendor/bin/tee-supplicant"
#define XRING_K4_MITEE_RPC_BAD_PARAM     0xFFFF0006U
#define XRING_K4_MITEE_FFA_MAX_HANDLES   64U

static inline int xring_k4_mitee_align_code_size(u64 code_size, u64 *aligned_out)
{
	u64 aligned;

	if (!aligned_out)
		return -EINVAL;
	*aligned_out = 0ULL;
	if (code_size == 0ULL || code_size > XRING_K4_MITEE_CA_HASH_MAX_CODE)
		return -EINVAL;
	aligned = (code_size + (XRING_K4_MITEE_CA_HASH_ALIGN - 1ULL)) &
		  ~(XRING_K4_MITEE_CA_HASH_ALIGN - 1ULL);
	if (aligned < code_size || aligned >= 0x80000000ULL)
		return -EOVERFLOW;
	*aligned_out = aligned;
	return 0;
}

static inline bool xring_k4_mitee_is_hex_digest65(const char *s)
{
	u32 i;

	if (!s)
		return false;
	for (i = 0U; i < 64U; i++) {
		char c = s[i];
		bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');

		if (!ok)
			return false;
	}
	return s[64] == '\0';
}

/*
 * OS4.0.5.0 metadata_to_msg_param wire format (mitee.ko params[1]):
 *   [0..7]                     : u64 hash_field_len (65 for user CA, 0 for kernel CA)
 *   [8..8+hash_field_len-1]    : char ca_hash[65] (64 lowercase SHA-256 hex + NUL)
 *   [8+hash_field_len..end]    : char ca_path[path_len] (no trailing NUL in OS4 size)
 */
static inline int xring_k4_mitee_pack_ca_metadata(u32 clnt_login,
						  const char *ca_hash_hex,
						  const char *ca_path,
						  size_t path_len,
						  u8 *out_buf, size_t out_cap,
						  size_t *out_len)
{
	u64 hash_len = 0ULL;
	size_t total;
	u32 i;

	if (out_len)
		*out_len = 0U;
	if (!ca_path || !out_buf || !out_len)
		return -EINVAL;
	if (path_len == 0U || path_len >= XRING_K4_MITEE_CA_PATH_MAX)
		return -EINVAL;

	if (clnt_login != XRING_K4_TEE_LOGIN_REE_KERNEL && ca_hash_hex != NULL) {
		if (!xring_k4_mitee_is_hex_digest65(ca_hash_hex))
			return -EINVAL;
		hash_len = XRING_K4_MITEE_CA_HASH_HEX_LEN;
	}

	total = 8U + (size_t)hash_len + path_len;
	if (total > out_cap)
		return -ENOSPC;

	memset(out_buf, 0, total);
	for (i = 0U; i < 8U; i++)
		out_buf[i] = (u8)((hash_len >> (i * 8U)) & 0xFFULL);
	if (hash_len == XRING_K4_MITEE_CA_HASH_HEX_LEN)
		memcpy(out_buf + 8U, ca_hash_hex, XRING_K4_MITEE_CA_HASH_HEX_LEN);
	memcpy(out_buf + 8U + (size_t)hash_len, ca_path, path_len);
	*out_len = total;
	return 0;
}

static inline int xring_k4_mitee_unpack_ca_metadata(const u8 *buf, size_t len,
						    u64 *hash_len_out,
						    const char **hash_out,
						    const char **path_out,
						    size_t *path_len_out)
{
	u64 hlen = 0ULL;
	size_t plen;
	u32 i;

	if (!buf || !hash_len_out || !hash_out || !path_out || !path_len_out)
		return -EINVAL;
	*hash_len_out = 0ULL;
	*hash_out = NULL;
	*path_out = NULL;
	*path_len_out = 0U;
	if (len < 9U)
		return -EINVAL;
	for (i = 0U; i < 8U; i++)
		hlen |= ((u64)buf[i]) << (i * 8U);
	if (hlen != 0ULL && hlen != XRING_K4_MITEE_CA_HASH_HEX_LEN)
		return -EINVAL;
	if (len <= 8U + (size_t)hlen)
		return -EINVAL;
	plen = len - 8U - (size_t)hlen;
	if (plen >= XRING_K4_MITEE_CA_PATH_MAX)
		return -EINVAL;
	if (hlen == XRING_K4_MITEE_CA_HASH_HEX_LEN) {
		const char *hp = (const char *)(buf + 8U);

		if (!xring_k4_mitee_is_hex_digest65(hp))
			return -EINVAL;
		*hash_out = hp;
	}
	*hash_len_out = hlen;
	*path_out = (const char *)(buf + 8U + (size_t)hlen);
	*path_len_out = plen;
	return 0;
}

static inline bool xring_k4_mitee_auth_supp_path(const char *path)
{
	if (!path)
		return false;
	return strcmp(path, XRING_K4_MITEE_SUPP_AUTH_PATH) == 0;
}

static inline bool xring_k4_mitee_rpc_is_secmem(u32 sub_cmd, u32 module_id)
{
	return module_id == 0U &&
	       (sub_cmd == XRING_K4_SECMEM_ACTION_ALLOC ||
		sub_cmd == XRING_K4_SECMEM_ACTION_FREE);
}

static inline bool xring_k4_mitee_ldm_flags_valid(u32 flags)
{
	return flags == XRING_K4_TEE_LDM_REQ_FLAGS;
}

struct xring_k4_ffa_lend_entry {
	bool active;
	u64 g_handle;
	u32 size;
};

struct xring_k4_ffa_lend_state {
	struct xring_k4_ffa_lend_entry entries[XRING_K4_MITEE_FFA_MAX_HANDLES];
	u32 count;
};

static inline void xring_k4_ffa_lend_init(struct xring_k4_ffa_lend_state *st)
{
	if (st)
		memset(st, 0, sizeof(*st));
}

static inline int xring_k4_ffa_lend_add(struct xring_k4_ffa_lend_state *st,
					u64 g_handle, u32 size)
{
	u32 i;
	int free_idx = -1;

	if (!st || g_handle == 0ULL || size == 0U)
		return -EINVAL;
	for (i = 0U; i < XRING_K4_MITEE_FFA_MAX_HANDLES; i++) {
		if (st->entries[i].active) {
			if (st->entries[i].g_handle == g_handle)
				return -EEXIST;
		} else if (free_idx < 0) {
			free_idx = (int)i;
		}
	}
	if (free_idx < 0)
		return -ENOSPC;
	st->entries[free_idx].active = true;
	st->entries[free_idx].g_handle = g_handle;
	st->entries[free_idx].size = size;
	st->count++;
	return 0;
}

static inline bool xring_k4_ffa_lend_validate(const struct xring_k4_ffa_lend_state *st,
					      u64 g_handle)
{
	u32 i;

	if (!st || g_handle == 0ULL)
		return false;
	for (i = 0U; i < XRING_K4_MITEE_FFA_MAX_HANDLES; i++) {
		if (st->entries[i].active && st->entries[i].g_handle == g_handle)
			return true;
	}
	return false;
}

static inline int xring_k4_ffa_lend_reclaim(struct xring_k4_ffa_lend_state *st,
					    u64 g_handle)
{
	u32 i;

	if (!st)
		return -EINVAL;
	/* Matches OS4 ffa_lend_memory_free: handle==0 is a safe no-op returning 0 */
	if (g_handle == 0ULL)
		return 0;
	for (i = 0U; i < XRING_K4_MITEE_FFA_MAX_HANDLES; i++) {
		if (st->entries[i].active && st->entries[i].g_handle == g_handle) {
			st->entries[i].active = false;
			st->entries[i].g_handle = 0ULL;
			st->entries[i].size = 0U;
			st->count--;
			return 0;
		}
	}
	return -EINVAL;
}

/* =========================================================================
 * 3. xr_mem_s1 64B OS4 UAPI layout & 5-point u64 sfd contract
 * ========================================================================= */
struct xr_dmabuf_helper_args_os4 {
	int dmabuf_fd;       /* +0x00 */
	u32 pad;             /* +0x04 */
	u64 sfd;             /* +0x08 (upgraded from u32 to u64) */
	long long header_size; /* +0x10 (struct xr_heap_buffer_header) */
	u32 scene;           /* +0x18 */
	u32 action;          /* +0x1c */
	u32 size;            /* +0x20 */
	int file_fd;         /* +0x24 */
	long long offset;    /* +0x28 */
	long long ppos;      /* +0x30 */
	u64 reserved;        /* +0x38 */
};

struct xr_dmabuf_helper_cpu_access_os4 {
	int dmabuf_fd;       /* +0x00 */
	u32 direction;       /* +0x04 */
	u32 offset;          /* +0x08 */
	u32 len;             /* +0x0c */
};

XRING_STATIC_ASSERT(sizeof(struct xr_dmabuf_helper_args_os4) == 64U,
		    "xr_dmabuf_helper_args_os4 must be exactly 64B (0x40)");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, dmabuf_fd) == 0x00U, "dmabuf_fd +0x00");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, pad) == 0x04U, "pad +0x04");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, sfd) == 0x08U, "sfd +0x08");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, header_size) == 0x10U, "header_size +0x10");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, scene) == 0x18U, "scene +0x18");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, action) == 0x1cU, "action +0x1c");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, size) == 0x20U, "size +0x20");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, file_fd) == 0x24U, "file_fd +0x24");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, offset) == 0x28U, "offset +0x28");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, ppos) == 0x30U, "ppos +0x30");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, reserved) == 0x38U, "reserved +0x38");
XRING_STATIC_ASSERT(sizeof(struct xr_dmabuf_helper_cpu_access_os4) == 16U,
		    "xr_dmabuf_helper_cpu_access_os4 must be 16B");

#define XRING_K4_DMABUF_IOCTL_HEADERSIZE  0xC0405800U
#define XRING_K4_DMABUF_IOCTL_GETSFD      0xC0405801U
#define XRING_K4_DMABUF_IOCTL_MEMPROT     0xC0405802U
#define XRING_K4_DMABUF_IOCTL_PREALLOC    0xC0405803U
#define XRING_K4_DMABUF_IOCTL_BEGIN_CPU   0xC0405804U
#define XRING_K4_DMABUF_IOCTL_END_CPU     0xC0405805U
#define XRING_K4_DMABUF_IOCTL_DIO_READ    0xC0405806U
#define XRING_K4_DMABUF_IOCTL_DIO_WRITE   0xC0405807U

XRING_STATIC_ASSERT(_IOWR('X', 0, struct xr_dmabuf_helper_args_os4) == XRING_K4_DMABUF_IOCTL_HEADERSIZE,
		    "ioctl 0 must be 0xc0405800");
XRING_STATIC_ASSERT(_IOWR('X', 1, struct xr_dmabuf_helper_args_os4) == XRING_K4_DMABUF_IOCTL_GETSFD,
		    "ioctl 1 must be 0xc0405801");
XRING_STATIC_ASSERT(_IOWR('X', 5, struct xr_dmabuf_helper_args_os4) == XRING_K4_DMABUF_IOCTL_END_CPU,
		    "ioctl 5 must be 0xc0405805");
XRING_STATIC_ASSERT(_IOWR('X', 7, struct xr_dmabuf_helper_args_os4) == XRING_K4_DMABUF_IOCTL_DIO_WRITE,
		    "ioctl 7 must be 0xc0405807");

#define XRING_K4_SEC_CMD_ALLOC         0x1U
#define XRING_K4_SEC_CMD_FREE          0x10U
#define XRING_K4_SEC_CMD_ALLOC_TEE     0x100U
#define XRING_K4_SEC_CMD_FREE_TEE      0x1000U
#define XRING_K4_SEC_CMD_TABLE_SET     0x10000U
#define XRING_K4_SEC_CMD_TABLE_CLEAN   0x100000U
#define XRING_K4_SEC_CMD_SEND_HEAPINFO 0x1000000U
#define XRING_K4_SEC_ALLOC_MASK        (XRING_K4_SEC_CMD_ALLOC | \
					XRING_K4_SEC_CMD_ALLOC_TEE | \
					XRING_K4_SEC_CMD_TABLE_SET)

static inline u32 xring_k4_dmabuf_ioctl_copy_size(u32 cmd)
{
	u32 nr;

	if ((cmd & ~0xFFU) != XRING_K4_DMABUF_IOCTL_HEADERSIZE)
		return 0U;
	nr = cmd & 0xFFU;
	if (nr > 7U)
		return 0U;
	/* OS4 bitmask 0xcf: nr 0,1,2,3,6,7 copy 64B args; nr 4,5 copy 16B cpu_access */
	if ((0xCFU >> nr) & 1U)
		return (u32)sizeof(struct xr_dmabuf_helper_args_os4);
	return (u32)sizeof(struct xr_dmabuf_helper_cpu_access_os4);
}

static inline void xring_k4_sfd_split(u64 sfd, u32 *lo, u32 *hi)
{
	if (lo)
		*lo = (u32)(sfd & 0xFFFFFFFFULL);
	if (hi)
		*hi = (u32)(sfd >> 32);
}

static inline u64 xring_k4_sfd_join(u32 lo, u32 hi)
{
	return (((u64)hi) << 32) | (u64)lo;
}

struct xring_k4_tee_exec_pkt {
	u32 clnt_login;
	u32 func;
	u64 p0_attr;
	u64 p0_a;
	u64 p0_b;
	u64 p1_attr;
	u64 p1_a;
	u64 p1_b;
	u64 p2_attr;
	u64 p2_a;
	u64 p3_attr;
};

/* TEE_IOCTL_PARAM_ATTR_TYPE_* numerical values */
#define XRING_K4_TEE_ATTR_VALUE_INPUT   1U
#define XRING_K4_TEE_ATTR_VALUE_OUTPUT  2U
#define XRING_K4_TEE_ATTR_MEMREF_INPUT  5U

static inline int xring_k4_secmem_tee_pack_cmd(u32 cmd, u64 buff_id,
					       u32 nents, u32 heap_type,
					       u32 mem_size,
					       struct xring_k4_tee_exec_pkt *pkt)
{
	if (!pkt)
		return -EINVAL;
	memset(pkt, 0, sizeof(*pkt));
	pkt->clnt_login = XRING_K4_TEE_LOGIN_REE_KERNEL;
	pkt->func = cmd;

	switch (cmd) {
	case XRING_K4_SEC_CMD_ALLOC:
	case XRING_K4_SEC_CMD_ALLOC_TEE:
	case XRING_K4_SEC_CMD_TABLE_SET:
	case XRING_K4_SEC_CMD_SEND_HEAPINFO:
		if (mem_size == 0U)
			return -EINVAL;
		pkt->p0_attr = XRING_K4_TEE_ATTR_MEMREF_INPUT;
		pkt->p0_a = mem_size;
		pkt->p1_attr = XRING_K4_TEE_ATTR_VALUE_INPUT;
		pkt->p1_a = nents;
		pkt->p1_b = heap_type; /* Direct passthrough (OS4 fix #5) */
		pkt->p2_attr = XRING_K4_TEE_ATTR_VALUE_INPUT;
		pkt->p2_a = 1ULL;      /* OS4 fix #3: version/64-bit tag */
		pkt->p3_attr = XRING_K4_TEE_ATTR_VALUE_OUTPUT;
		return 0;
	case XRING_K4_SEC_CMD_FREE:
	case XRING_K4_SEC_CMD_FREE_TEE:
	case XRING_K4_SEC_CMD_TABLE_CLEAN: {
		u32 lo = 0U, hi = 0U;

		xring_k4_sfd_split(buff_id, &lo, &hi);
		pkt->p0_attr = XRING_K4_TEE_ATTR_VALUE_INPUT;
		pkt->p0_a = lo;        /* OS4 fix #4: lower_32_bits(sfd) */
		pkt->p0_b = hi;        /* OS4 fix #4: upper_32_bits(sfd) */
		pkt->p2_attr = XRING_K4_TEE_ATTR_VALUE_INPUT;
		pkt->p2_a = 1ULL;      /* OS4 fix #3: version/64-bit tag */
		pkt->p3_attr = XRING_K4_TEE_ATTR_VALUE_OUTPUT;
		return 0;
	}
	default:
		return -EINVAL;
	}
}

static inline void xring_k4_secmem_tee_extract_sfd(u32 cmd, u64 param3_b, u64 *buff_id_io)
{
	if (buff_id_io && (cmd & XRING_K4_SEC_ALLOC_MASK) != 0U)
		*buff_id_io = param3_b;
}

/* =========================================================================
 * 4. UFS 4.0 / 3.1 FBO / FBS (0x3B / 0x3C) + DESC 0x0A + fastdiscard
 * ========================================================================= */
#define XRING_K4_UFS_DESC_IDN_DEVICE       0x00U
#define XRING_K4_UFS_DESC_IDN_FBO          0x0AU
#define XRING_K4_UFS_DESC_DEV_EXT_FEAT_OFF 0x4FU
#define XRING_K4_UFS_DESC_FBO_MIN_LEN      0x12U /* 18 bytes */
#define XRING_K4_UFS_SPEC_310              0x0310U
#define XRING_K4_UFS_DEV_FBO_SUP_40        (1U << 17) /* 0x20000 */
#define XRING_K4_UFS_DEV_FBO_SUP_31_V0     (1U << 10) /* 0x400 */
#define XRING_K4_UFS_DEV_FBO_SUP_31_V1     (1U << 30) /* 0x40000000 */

#define XRING_K4_UFS_ATTR_FBO_OP_CTRL      0x31U
#define XRING_K4_UFS_ATTR_FBO_EXE_40       0x32U
#define XRING_K4_UFS_ATTR_FBO_PROG_STATE   0x33U
#define XRING_K4_UFS_ATTR_FBO_EXE_31       0x38U
#define XRING_K4_UFS_ATTR_FBS_FLC_OPS      0x39U
#define XRING_K4_UFS_ATTR_FBS_DEFRAG_OPS   0x3AU

/* OS4 xr_ufs.ko::ufsfbo_init (0x37e84..0x37f70) vendor_id encoding */
#define XRING_K4_UFS_JEDEC_MICRON          0x012CU
#define XRING_K4_UFS_JEDEC_WDC             0x0145U
#define XRING_K4_UFS_JEDEC_TOSHIBA         0x0198U
#define XRING_K4_UFS_JEDEC_SKHYNIX         0x01ADU
#define XRING_K4_UFS_JEDEC_SAMSUNG         0x01CEU

#define XRING_K4_UFS_VENDOR_SKHYNIX        0U
#define XRING_K4_UFS_VENDOR_MICRON         1U
#define XRING_K4_UFS_VENDOR_WDC            2U
#define XRING_K4_UFS_VENDOR_KIOXIA         3U
#define XRING_K4_UFS_VENDOR_SAMSUNG        4U
#define XRING_K4_UFS_VENDOR_UNKNOWN        5U

#define XRING_K4_UFS_FLAG_FBS_FLC_DEF      0x13U
#define XRING_K4_UFS_FLAG_FBS_FLC_V1       0x14U
#define XRING_K4_UFS_FLAG_FBS_DEFRAG_DEF   0x14U
#define XRING_K4_UFS_FLAG_FBS_DEFRAG_V1    0x15U

#define XRING_K4_UFS_SCSI_WRITE_BUFFER     0x3BU
#define XRING_K4_UFS_SCSI_READ_BUFFER      0x3CU
#define XRING_K4_UFS_FBO_MODE_31           0x1DU
#define XRING_K4_UFS_FBO_MODE_40           0x02U
#define XRING_K4_UFS_FBO_BUFID_WRITE_40    0x01U
#define XRING_K4_UFS_FBO_BUFID_READ_40     0x02U
#define XRING_K4_UFS_FBO_HDR_LEN_31        8U
#define XRING_K4_UFS_FBO_HDR_LEN_40        12U
#define XRING_K4_UFS_FBO_ENTRY_LEN         8U
#define XRING_K4_UFS_FBO_BUF_MAX           4096U
#define XRING_K4_UFS_FBO_MAX_COUNT_BYTE    255U
#define XRING_K4_UFS_FBO_MAX_ENTRY_LEN     0xFFFFFFU
#define XRING_K4_UFS_FBO_PRELOAD_MAX_BLKS  0x10000ULL
#define XRING_K4_UFS_FBO_OP_CTRL_MAX       0x0FU
#define XRING_K4_UFS_FBO_OP_PRELOAD        0x05U
#define XRING_K4_UFS_FBO_PROG_MAX_VALID    0x10U
#define XRING_K4_UFS_FBO_PROG_DONE_ALT     0xFFU

struct xring_k4_ufs_fbo_desc {
	u16 fbo_version; /* +0x01 be16 (OS4 xr_ufs.ko:0x379fc) */
	u32 rec_lrs;     /* +0x03 be32 */
	u32 max_lrs;     /* +0x07 be32 */
	u32 min_lrs;     /* +0x0b be32 */
	u8  max_lrc;     /* +0x0f u8   */
	u16 lra;         /* +0x10 be16 */
};

struct xring_k4_ufs_lba_range {
	u32 start_lba;
	u32 length_blocks; /* 1 .. 0xFFFFFF */
};

struct xring_k4_ufs_fd_stats {
	u64 unmap_count;
	u64 unmap_time;
	u64 multi_unmap_count;
	u64 multi_unmap_time;
	u64 multi_unmap_lba;
};

static inline u16 xring_k4_get_be16(const u8 *p)
{
	return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

static inline u32 xring_k4_get_be32(const u8 *p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static inline void xring_k4_put_be24(u8 *p, u32 v)
{
	p[0] = (u8)((v >> 16) & 0xFFU);
	p[1] = (u8)((v >> 8) & 0xFFU);
	p[2] = (u8)(v & 0xFFU);
}

static inline void xring_k4_put_be32(u8 *p, u32 v)
{
	p[0] = (u8)((v >> 24) & 0xFFU);
	p[1] = (u8)((v >> 16) & 0xFFU);
	p[2] = (u8)((v >> 8) & 0xFFU);
	p[3] = (u8)(v & 0xFFU);
}

static inline u8 xring_k4_ufs_classify_vendor(u16 wmanufacturerid)
{
	switch (wmanufacturerid) {
	case XRING_K4_UFS_JEDEC_SKHYNIX:
		return XRING_K4_UFS_VENDOR_SKHYNIX;
	case XRING_K4_UFS_JEDEC_MICRON:
		return XRING_K4_UFS_VENDOR_MICRON;
	case XRING_K4_UFS_JEDEC_WDC:
		return XRING_K4_UFS_VENDOR_WDC;
	case XRING_K4_UFS_JEDEC_TOSHIBA:
		return XRING_K4_UFS_VENDOR_KIOXIA;
	case XRING_K4_UFS_JEDEC_SAMSUNG:
		return XRING_K4_UFS_VENDOR_SAMSUNG;
	default:
		return XRING_K4_UFS_VENDOR_UNKNOWN;
	}
}

/*
 * Format OS4 fbo_get_lr_frag_level sysfs output (xr_ufs.ko:0x34078..0x34230):
 * prints (8 + count * 8) raw bytes as lowercase "%02x " with "\n" every 8 bytes,
 * starting at buf[0] for UFS 3.1 or buf[4] (skipping 4B prefix) for UFS 4.0.
 */
static inline int xring_k4_ufs_fbo_format_frag_level(const u8 *raw_buf,
						     size_t raw_len,
						     u32 lr_count,
						     bool is_ufs31,
						     char *out,
						     size_t out_cap,
						     size_t *written_out)
{
	size_t base_off = is_ufs31 ? 0U : 4U;
	size_t nbytes;
	size_t pos = 0U;
	size_t i;

	if (written_out)
		*written_out = 0U;
	if (!raw_buf || !out || out_cap == 0U ||
	    lr_count == 0U || lr_count > XRING_K4_UFS_FBO_MAX_COUNT_BYTE)
		return -EINVAL;
	out[0] = '\0';

	nbytes = 8U + (size_t)lr_count * 8U;
	if (base_off + nbytes > raw_len || base_off + nbytes > XRING_K4_UFS_FBO_BUF_MAX)
		return -EINVAL;

	for (i = 0U; i < nbytes; i++) {
		int n;

		if (out_cap - pos <= 4U)
			break;
		n = snprintf(out + pos, out_cap - pos, "%02x ",
			     (unsigned int)raw_buf[base_off + i]);
		if (n < 0 || (size_t)n >= out_cap - pos)
			break;
		pos += (size_t)n;
		if (((i + 1U) & 7U) == 0U && out_cap - pos > 1U) {
			n = snprintf(out + pos, out_cap - pos, "\n");
			if (n < 0 || (size_t)n >= out_cap - pos)
				break;
			pos += (size_t)n;
		}
	}
	if (written_out)
		*written_out = pos;
	return 0;
}

static inline bool xring_k4_ufs_check_fbo_support(u16 wspecversion, u8 vendor_id,
						  u32 ext_features, bool *is_ufs31_out)
{
	if (wspecversion == XRING_K4_UFS_SPEC_310) {
		if (is_ufs31_out)
			*is_ufs31_out = true;
		if (vendor_id == 0U)
			return (ext_features & XRING_K4_UFS_DEV_FBO_SUP_31_V0) != 0U;
		if (vendor_id == 1U)
			return (ext_features & XRING_K4_UFS_DEV_FBO_SUP_31_V1) != 0U;
		if (vendor_id == 2U)
			return ext_features != 0U;
		return false;
	}
	if (wspecversion > XRING_K4_UFS_SPEC_310) {
		if (is_ufs31_out)
			*is_ufs31_out = false;
		return (ext_features & XRING_K4_UFS_DEV_FBO_SUP_40) != 0U;
	}
	if (is_ufs31_out)
		*is_ufs31_out = false;
	return false;
}

static inline int xring_k4_ufs_parse_fbo_desc_os4(const u8 *buf, size_t len,
						  struct xring_k4_ufs_fbo_desc *out)
{
	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));
	if (!buf || len < XRING_K4_UFS_DESC_FBO_MIN_LEN)
		return -EINVAL;
	out->fbo_version = xring_k4_get_be16(buf + 0x01U);
	out->rec_lrs     = xring_k4_get_be32(buf + 0x03U);
	out->max_lrs     = xring_k4_get_be32(buf + 0x07U);
	out->min_lrs     = xring_k4_get_be32(buf + 0x0BU);
	out->max_lrc     = buf[0x0FU];
	out->lra         = xring_k4_get_be16(buf + 0x10U);
	return 0;
}

static inline bool xring_k4_ufs_fbo_op_ctrl_valid(u8 vendor_id, u32 val)
{
	if (val > XRING_K4_UFS_FBO_OP_CTRL_MAX)
		return false;
	if (vendor_id == 4U && val >= 5U && val <= 11U)
		return false;
	return true;
}

static inline bool xring_k4_ufs_fbo_prog_state_valid(u32 state)
{
	return state <= XRING_K4_UFS_FBO_PROG_MAX_VALID ||
	       state == XRING_K4_UFS_FBO_PROG_DONE_ALT;
}

static inline u8 xring_k4_ufs_fbo_exe_level_attr(bool is_ufs31)
{
	return is_ufs31 ? XRING_K4_UFS_ATTR_FBO_EXE_31 : XRING_K4_UFS_ATTR_FBO_EXE_40;
}

static inline u8 xring_k4_ufs_fbs_flc_flag(u8 vendor_id)
{
	return (vendor_id == 1U) ? XRING_K4_UFS_FLAG_FBS_FLC_V1 : XRING_K4_UFS_FLAG_FBS_FLC_DEF;
}

static inline u8 xring_k4_ufs_fbs_defrag_flag(u8 vendor_id)
{
	return (vendor_id == 1U) ? XRING_K4_UFS_FLAG_FBS_DEFRAG_V1 : XRING_K4_UFS_FLAG_FBS_DEFRAG_DEF;
}

static inline int xring_k4_ufs_fbo_build_cdb(bool is_write, bool is_ufs31,
					     u32 transfer_len, u8 cdb[10])
{
	if (!cdb)
		return -EINVAL;
	memset(cdb, 0, 10U);
	if (transfer_len == 0U || transfer_len > XRING_K4_UFS_FBO_BUF_MAX)
		return -EINVAL;
	cdb[0] = is_write ? XRING_K4_UFS_SCSI_WRITE_BUFFER : XRING_K4_UFS_SCSI_READ_BUFFER;
	if (is_ufs31) {
		cdb[1] = XRING_K4_UFS_FBO_MODE_31;
		cdb[2] = 0x00U;
	} else {
		cdb[1] = XRING_K4_UFS_FBO_MODE_40;
		cdb[2] = is_write ? XRING_K4_UFS_FBO_BUFID_WRITE_40 : XRING_K4_UFS_FBO_BUFID_READ_40;
	}
	xring_k4_put_be24(&cdb[6], transfer_len);
	return 0;
}

static inline int xring_k4_ufs_fbo_encode_lba_buf(const struct xring_k4_ufs_lba_range *ranges,
						  u32 count, bool is_ufs31,
						  u8 wholefile_en, bool is_preload,
						  u8 *buf, size_t cap, u32 *out_len)
{
	u32 hdr_len;
	u32 total_len;
	u64 total_blks = 0ULL;
	u32 i;

	if (out_len)
		*out_len = 0U;
	if (!ranges || !buf || !out_len || count == 0U)
		return -EINVAL;
	if (count > XRING_K4_UFS_FBO_MAX_COUNT_BYTE)
		return -E2BIG;
	if (is_preload && is_ufs31)
		return -EINVAL;

	hdr_len = is_ufs31 ? XRING_K4_UFS_FBO_HDR_LEN_31 : XRING_K4_UFS_FBO_HDR_LEN_40;
	total_len = hdr_len + count * XRING_K4_UFS_FBO_ENTRY_LEN;
	if (total_len > XRING_K4_UFS_FBO_BUF_MAX || (size_t)total_len > cap)
		return -ENOSPC;

	for (i = 0U; i < count; i++) {
		u32 s = ranges[i].start_lba;
		u32 l = ranges[i].length_blocks;

		if (l == 0U || l > XRING_K4_UFS_FBO_MAX_ENTRY_LEN)
			return -EINVAL;
		if ((u64)s + (u64)(l - 1U) > 0xFFFFFFFFULL)
			return -EOVERFLOW;
		total_blks += (u64)l;
		if (is_preload && total_blks > XRING_K4_UFS_FBO_PRELOAD_MAX_BLKS)
			return -E2BIG;
	}

	memset(buf, 0, total_len);
	if (is_ufs31) {
		buf[1] = (u8)count;
	} else {
		buf[5] = (u8)count;
		buf[6] = wholefile_en ? 1U : 0U;
	}

	for (i = 0U; i < count; i++) {
		u8 *e = buf + hdr_len + i * XRING_K4_UFS_FBO_ENTRY_LEN;

		xring_k4_put_be32(e, ranges[i].start_lba);
		xring_k4_put_be24(e + 4U, ranges[i].length_blocks);
		e[7] = 0x00U;
	}
	*out_len = total_len;
	return 0;
}

static inline int xring_k4_parse_hex_u32_token(const char *s, size_t n, u32 *out)
{
	u64 acc = 0ULL;
	size_t i = 0U;

	if (!s || !out || n == 0U)
		return -EINVAL;
	if (n >= 2U && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		i = 2U;
		if (n == 2U)
			return -EINVAL;
	}
	for (; i < n; i++) {
		char c = s[i];
		u32 d;

		if (c >= '0' && c <= '9')
			d = (u32)(c - '0');
		else if (c >= 'a' && c <= 'f')
			d = 10U + (u32)(c - 'a');
		else if (c >= 'A' && c <= 'F')
			d = 10U + (u32)(c - 'A');
		else
			return -EINVAL;
		acc = (acc << 4) | (u64)d;
		if (acc > 0xFFFFFFFFULL)
			return -ERANGE;
	}
	*out = (u32)acc;
	return 0;
}

/*
 * Parses comma-separated hexadecimal closed-interval pairs: "start,end,start,end"
 * Strips a single trailing '\n' / '\r' from sysfs writes.
 */
static inline int xring_k4_ufs_fbo_parse_hex_ranges(const char *str,
						    struct xring_k4_ufs_lba_range *out,
						    u32 max_ranges,
						    u32 *out_count)
{
	size_t len;
	size_t pos = 0U;
	u32 cnt = 0U;
	bool expect_end = false;
	u32 cur_start = 0U;

	if (out_count)
		*out_count = 0U;
	if (!str || !out || !out_count || max_ranges == 0U)
		return -EINVAL;

	len = strlen(str);
	while (len > 0U && (str[len - 1U] == '\n' || str[len - 1U] == '\r'))
		len--;
	if (len == 0U || str[0] == ',' || str[len - 1U] == ',')
		return -EINVAL;

	while (pos < len) {
		size_t tok_start = pos;
		u32 val = 0U;
		int rc;

		while (pos < len && str[pos] != ',')
			pos++;
		rc = xring_k4_parse_hex_u32_token(str + tok_start, pos - tok_start, &val);
		if (rc != 0)
			return rc;
		if (!expect_end) {
			cur_start = val;
			expect_end = true;
		} else {
			u64 span;

			if (val < cur_start)
				return -EINVAL;
			span = (u64)(val - cur_start) + 1ULL;
			if (span > XRING_K4_UFS_FBO_MAX_ENTRY_LEN)
				return -ERANGE;
			if (cnt >= max_ranges || cnt >= XRING_K4_UFS_FBO_MAX_COUNT_BYTE)
				return -E2BIG;
			out[cnt].start_lba = cur_start;
			out[cnt].length_blocks = (u32)span;
			cnt++;
			expect_end = false;
		}
		if (pos < len && str[pos] == ',') {
			pos++;
			if (pos >= len)
				return -EINVAL;
		}
	}
	if (expect_end || cnt == 0U)
		return -EINVAL;
	*out_count = cnt;
	return 0;
}

static inline bool xring_k4_ufs_str_match_trimmed(const char *actual, const char *expected)
{
	size_t elen;
	size_t alen;

	if (!actual || !expected)
		return false;
	elen = strlen(expected);
	alen = strlen(actual);
	while (alen > 0U && (actual[alen - 1U] == ' ' || actual[alen - 1U] == '\t' ||
			     actual[alen - 1U] == '\n' || actual[alen - 1U] == '\r'))
		alen--;
	return alen == elen && memcmp(actual, expected, elen) == 0;
}

/* OS4.0.5.0 xr_ufs.ko .data+0x5d80 5-entry fastdiscard whitelist */
static inline bool xring_k4_ufs_fastdiscard_match(const char *vendor, const char *model)
{
	static const char * const wl[5][2] = {
		{ "SAMSUNG", "KLUFG4NHHB-F0G1" },
		{ "MICRON",  "MT512GAYAX4U4001" },
		{ "SKhynix", "HN8T171EJKX151" },
		{ "SKhynix", "HN8T281EJKX158" },
		{ "SKhynix", "HN8T381ZJKX159" },
	};
	u32 i;

	if (!vendor || !model)
		return false;
	for (i = 0U; i < 5U; i++) {
		if (xring_k4_ufs_str_match_trimmed(vendor, wl[i][0]) &&
		    xring_k4_ufs_str_match_trimmed(model, wl[i][1]))
			return true;
	}
	return false;
}

static inline void xring_k4_sat_add_u64(u64 *dst, u64 add)
{
	if (*dst > 0xFFFFFFFFFFFFFFFFULL - add)
		*dst = 0xFFFFFFFFFFFFFFFFULL;
	else
		*dst += add;
}

static inline void xring_k4_ufs_fastdiscard_record(struct xring_k4_ufs_fd_stats *st,
						   bool is_multi, u64 delta_us,
						   u64 lba_cnt)
{
	if (!st)
		return;
	if (is_multi) {
		xring_k4_sat_add_u64(&st->multi_unmap_count, 1ULL);
		xring_k4_sat_add_u64(&st->multi_unmap_time, delta_us);
		xring_k4_sat_add_u64(&st->multi_unmap_lba, lba_cnt);
	} else {
		xring_k4_sat_add_u64(&st->unmap_count, 1ULL);
		xring_k4_sat_add_u64(&st->unmap_time, delta_us);
	}
}

/* =========================================================================
 * 5. Cross-OS FIEMAP extent filtering, inward block alignment & coalescing
 * ========================================================================= */
#define XRING_K4_FIEMAP_EXTENT_UNKNOWN     0x00000002U
#define XRING_K4_FIEMAP_EXTENT_DELALLOC    0x00000004U
#define XRING_K4_FIEMAP_EXTENT_ENCODED     0x00000008U
#define XRING_K4_FIEMAP_EXTENT_NOT_ALIGNED 0x00000100U
#define XRING_K4_FIEMAP_EXTENT_DATA_INLINE 0x00000200U
#define XRING_K4_FIEMAP_EXTENT_DATA_TAIL   0x00000400U
#define XRING_K4_FIEMAP_EXTENT_UNWRITTEN   0x00000800U
#define XRING_K4_FIEMAP_SKIP_FLAGS         (XRING_K4_FIEMAP_EXTENT_UNKNOWN | \
					    XRING_K4_FIEMAP_EXTENT_DELALLOC | \
					    XRING_K4_FIEMAP_EXTENT_ENCODED | \
					    XRING_K4_FIEMAP_EXTENT_DATA_INLINE | \
					    XRING_K4_FIEMAP_EXTENT_DATA_TAIL | \
					    XRING_K4_FIEMAP_EXTENT_UNWRITTEN)

struct xring_k4_fiemap_raw_ext {
	u64 logical;
	u64 physical;
	u64 length;
	u32 flags;
};

static inline bool xring_k4_is_valid_block_size(u32 bs)
{
	return bs >= 512U && bs <= 65536U && (bs & (bs - 1U)) == 0U;
}

static inline int xring_k4_fiemap_emit_split(u64 start_lba, u64 total_len,
					     u32 max_chunk,
					     struct xring_k4_ufs_lba_range *out,
					     u32 max_out, u32 *out_cnt,
					     bool *truncated)
{
	u64 cur = start_lba;
	u64 rem = total_len;

	if (max_chunk == 0U || max_chunk > XRING_K4_UFS_FBO_MAX_ENTRY_LEN)
		max_chunk = XRING_K4_UFS_FBO_MAX_ENTRY_LEN;

	while (rem > 0ULL) {
		u64 chunk = (rem > (u64)max_chunk) ? (u64)max_chunk : rem;

		if (cur > 0xFFFFFFFFULL || cur + (chunk - 1ULL) > 0xFFFFFFFFULL)
			return -ERANGE;
		if (*out_cnt >= max_out) {
			if (truncated)
				*truncated = true;
			return 0;
		}
		out[*out_cnt].start_lba = (u32)cur;
		out[*out_cnt].length_blocks = (u32)chunk;
		(*out_cnt)++;
		cur += chunk;
		rem -= chunk;
	}
	return 0;
}

/*
 * Filters non-physical extents, aligns each extent inward to [bs]-byte blocks
 * (never touching adjacent files' partial blocks), adds partition_lba_offset,
 * merges contiguous/overlapping LBA intervals (when sorted or adjacent in stream),
 * and splits any run exceeding max_chunk (capped at 0xFFFFFF for 24-bit SCSI).
 */
static inline int xring_k4_fiemap_coalesce_to_lba(const struct xring_k4_fiemap_raw_ext *exts,
						  u32 ext_count,
						  u32 block_size,
						  u64 part_lba_offset,
						  u32 max_chunk_blocks,
						  struct xring_k4_ufs_lba_range *out,
						  u32 max_out,
						  u32 *out_count,
						  bool *truncated_out)
{
	u64 mask;
	bool have_cur = false;
	bool trunc = false;
	u64 cur_start = 0ULL;
	u64 cur_end = 0ULL; /* exclusive LBA */
	u32 i;
	int rc;

	if (out_count)
		*out_count = 0U;
	if (truncated_out)
		*truncated_out = false;
	if (!out || !out_count || max_out == 0U || !xring_k4_is_valid_block_size(block_size))
		return -EINVAL;
	if (ext_count > 0U && !exts)
		return -EINVAL;
	if (max_chunk_blocks == 0U || max_chunk_blocks > XRING_K4_UFS_FBO_MAX_ENTRY_LEN)
		max_chunk_blocks = XRING_K4_UFS_FBO_MAX_ENTRY_LEN;

	mask = (u64)block_size - 1ULL;
	for (i = 0U; i < ext_count; i++) {
		u64 phys = exts[i].physical;
		u64 len = exts[i].length;
		u64 end_byte;
		u64 a_start;
		u64 a_end;
		u64 lba_s;
		u64 lba_e;

		if (len == 0U || (exts[i].flags & XRING_K4_FIEMAP_SKIP_FLAGS) != 0U)
			continue;
		if (phys > 0xFFFFFFFFFFFFFFFFULL - len)
			return -EOVERFLOW;
		end_byte = phys + len;

		/* Inward alignment: skip partial leading/trailing sub-blocks */
		if (phys > 0xFFFFFFFFFFFFFFFFULL - mask)
			continue;
		a_start = (phys + mask) & ~mask;
		a_end = end_byte & ~mask;
		if (a_end <= a_start)
			continue;

		lba_s = a_start / (u64)block_size;
		lba_e = a_end / (u64)block_size;
		if (lba_s > 0xFFFFFFFFFFFFFFFFULL - part_lba_offset ||
		    lba_e > 0xFFFFFFFFFFFFFFFFULL - part_lba_offset)
			return -EOVERFLOW;
		lba_s += part_lba_offset;
		lba_e += part_lba_offset;

		if (lba_s > 0xFFFFFFFFULL || (lba_e - 1ULL) > 0xFFFFFFFFULL)
			return -ERANGE;

		if (!have_cur) {
			cur_start = lba_s;
			cur_end = lba_e;
			have_cur = true;
		} else if (lba_s >= cur_start && lba_s <= cur_end) {
			if (lba_e > cur_end)
				cur_end = lba_e;
		} else if (cur_start >= lba_s && cur_start <= lba_e) {
			cur_start = lba_s;
			if (lba_e > cur_end)
				cur_end = lba_e;
		} else {
			rc = xring_k4_fiemap_emit_split(cur_start, cur_end - cur_start,
							max_chunk_blocks, out, max_out,
							out_count, &trunc);
			if (rc != 0)
				return rc;
			if (trunc) {
				if (truncated_out)
					*truncated_out = true;
				return 0;
			}
			cur_start = lba_s;
			cur_end = lba_e;
		}
	}

	if (have_cur) {
		rc = xring_k4_fiemap_emit_split(cur_start, cur_end - cur_start,
						max_chunk_blocks, out, max_out,
						out_count, &trunc);
		if (rc != 0)
			return rc;
	}
	if (truncated_out)
		*truncated_out = trunc;
	return 0;
}

static inline int xring_k4_fiemap_format_hex_list(const struct xring_k4_ufs_lba_range *ranges,
						  u32 count,
						  char *buf, size_t cap,
						  size_t *written_out)
{
	size_t pos = 0U;
	u32 i;

	if (written_out)
		*written_out = 0U;
	if (!buf || cap == 0U)
		return -EINVAL;
	buf[0] = '\0';
	if (!ranges || count == 0U)
		return -EINVAL;

	for (i = 0U; i < count; i++) {
		u32 s = ranges[i].start_lba;
		u32 l = ranges[i].length_blocks;
		u32 e;
		int n;

		if (l == 0U || l > XRING_K4_UFS_FBO_MAX_ENTRY_LEN) {
			buf[0] = '\0';
			return -EINVAL;
		}
		if ((u64)s + (u64)(l - 1U) > 0xFFFFFFFFULL) {
			buf[0] = '\0';
			return -EOVERFLOW;
		}
		e = s + (l - 1U);
		n = snprintf(buf + pos, cap - pos, "%s%x,%x",
			     (i == 0U) ? "" : ",", s, e);
		if (n < 0 || (size_t)n >= cap - pos) {
			buf[0] = '\0';
			return -ENOSPC;
		}
		pos += (size_t)n;
	}
	if (written_out)
		*written_out = pos;
	return 0;
}

/*
 * Bounded variant for sysfs PAGE_SIZE writes: emits as many complete "start,end"
 * hex pairs as fit inside [cap] bytes (including NUL terminator) without failing
 * with -ENOSPC when e.g. 255 32-bit LBA pairs exceed 4095 bytes.
 */
static inline int xring_k4_fiemap_format_hex_list_fit(const struct xring_k4_ufs_lba_range *ranges,
						      u32 count,
						      char *buf, size_t cap,
						      u32 *emitted_out,
						      size_t *written_out,
						      bool *truncated_out)
{
	size_t pos = 0U;
	u32 emitted = 0U;
	bool trunc = false;
	u32 i;

	if (emitted_out)
		*emitted_out = 0U;
	if (written_out)
		*written_out = 0U;
	if (truncated_out)
		*truncated_out = false;
	if (!buf || cap == 0U)
		return -EINVAL;
	buf[0] = '\0';
	if (!ranges || count == 0U)
		return -EINVAL;

	for (i = 0U; i < count; i++) {
		u32 s = ranges[i].start_lba;
		u32 l = ranges[i].length_blocks;
		u32 e;
		char tmp[24];
		int n;

		if (l == 0U || l > XRING_K4_UFS_FBO_MAX_ENTRY_LEN) {
			buf[0] = '\0';
			return -EINVAL;
		}
		if ((u64)s + (u64)(l - 1U) > 0xFFFFFFFFULL) {
			buf[0] = '\0';
			return -EOVERFLOW;
		}
		e = s + (l - 1U);
		n = snprintf(tmp, sizeof(tmp), "%s%x,%x",
			     (i == 0U) ? "" : ",", s, e);
		if (n < 0 || (size_t)n >= sizeof(tmp)) {
			buf[0] = '\0';
			return -EINVAL;
		}
		if ((size_t)n >= cap - pos) {
			if (emitted == 0U) {
				buf[0] = '\0';
				return -ENOSPC;
			}
			trunc = true;
			break;
		}
		memcpy(buf + pos, tmp, (size_t)n);
		pos += (size_t)n;
		buf[pos] = '\0';
		emitted++;
	}
	if (emitted_out)
		*emitted_out = emitted;
	if (written_out)
		*written_out = pos;
	if (truncated_out)
		*truncated_out = trunc;
	return 0;
}

#endif /* _XRING_K4_LOGIC_H_ */
