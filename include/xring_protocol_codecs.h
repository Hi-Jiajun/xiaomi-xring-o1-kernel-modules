/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * XRING O1 Independent Pure-Logic Protocol Codecs & Hardware Guards
 *
 * Shared by host L1 tri-mode unit tests, L3 golden-vector replay, and in-kernel
 * KUnit / QEMU self-test modules. Zero dynamic allocation, fail-closed bounds.
 */
#ifndef _XRING_PROTOCOL_CODECS_H_
#define _XRING_PROTOCOL_CODECS_H_

#include "xring_o1_abi_contracts.h"

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/atomic.h>
#else
#include <errno.h>
#include <string.h>
#include <stdatomic.h>
#endif

/* =========================================================================
 * Domain 2: VPU Core Reg Write Validation & Bus-Fault hw_build_id Healer
 * ========================================================================= */
static inline int xring_vdec_validate_reg_wr(const struct xring_vcmd_core_reg_wr_cfg *cfg,
					     u32 io_size_bytes)
{
	u32 max_regs;

	if (!cfg)
		return -EINVAL;
	if (cfg->id >= XRING_VENC_MAX_CORES)
		return -EINVAL;
	if (cfg->type >= XRING_VENC_MAX_TYPES)
		return -EINVAL;
	if (((1U << cfg->type) & XRING_VENC_CORE_TYPE_BITMASK) == 0U)
		return -EINVAL;
	if (cfg->reg_num == 0U || cfg->reg_num >= XRING_VENC_MAX_REGS)
		return -EINVAL;
	max_regs = io_size_bytes >> 2;
	if (cfg->reg_id >= max_regs || cfg->reg_num > (max_regs - cfg->reg_id))
		return -ERANGE;
	return 0;
}

static inline int xring_vdec_heal_hw_build_id(u8 *status_pool, size_t pool_size,
					      u32 main_off, u32 hw_swreg_309,
					      bool *healed_out)
{
	size_t off;
	u32 cur = 0;

	if (healed_out)
		*healed_out = false;
	if (!status_pool || hw_swreg_309 != XRING_VDEC_HW_BUILD_ID_VC9000D)
		return -EINVAL;
	if ((size_t)main_off > pool_size ||
	    (pool_size - (size_t)main_off) < (XRING_VDEC_STATUS_HW_BUILD_ID_OFF + sizeof(u32)))
		return -ERANGE;
	off = (size_t)main_off + XRING_VDEC_STATUS_HW_BUILD_ID_OFF;

	memcpy(&cur, status_pool + off, sizeof(cur));
	if (cur != hw_swreg_309) {
		memcpy(status_pool + off, &hw_swreg_309, sizeof(hw_swreg_309));
		if (healed_out)
			*healed_out = true;
	}
	return 0;
}

/* =========================================================================
 * Domain 3: MITEE / xr_mem_s1 u64 sfd Split/Join & Heap Router
 * ========================================================================= */
static inline void xring_secmem_split_sfd(u64 sfd, u32 *lo, u32 *hi)
{
	if (lo)
		*lo = (u32)(sfd & 0xFFFFFFFFULL);
	if (hi)
		*hi = (u32)(sfd >> 32);
}

static inline u64 xring_secmem_join_sfd(u32 lo, u32 hi)
{
	return ((u64)hi << 32) | (u64)lo;
}

static inline int xring_secmem_route_heap(u64 arg2, u32 *heap_id_out, u32 *size_out)
{
	u32 heap_id = (u32)(arg2 >> 32);
	u32 sz = (u32)(arg2 & 0xFFFFFFFFULL);

	if (sz == 0U)
		return -EINVAL;
	if (heap_id != XRING_SECMEM_HEAP_TUI_DISPLAY &&
	    heap_id != XRING_SECMEM_HEAP_SYSTEM)
		return -ENODEV;
	if (heap_id_out)
		*heap_id_out = heap_id;
	if (size_out)
		*size_out = sz;
	return 0;
}

/* =========================================================================
 * Domain 5: xring_sys_pm 10-Segment SHM (0x43651800) Strict Parser
 * ========================================================================= */
struct xring_pm_shm_summary {
	u32 active_stages;
	u64 subsys_total_dur[XRING_SYS_PM_SUBSYS_LP_CNT];
	u64 subsys_cnt[XRING_SYS_PM_SUBSYS_LP_CNT];
	u32 active_crit_ts;
	u32 pending_vote_states;
	u32 total_enter_cnt;
	u32 total_sw_wksrc;
	u32 wksrc_cur[XRING_SYS_PM_WKSRC_SUBSYS];
	u32 wksrc_active_entries[XRING_SYS_PM_WKSRC_SUBSYS];
	u32 wksrc_total_cnt[XRING_SYS_PM_WKSRC_SUBSYS];
	u32 total_ipc_wakeups;
	u32 total_gpio_wakeups;
	u8  last_ipc_subsys;
	u16 last_ipc_id;
	u8  last_gpio_subsys;
	u16 last_gpio_id;
	bool has_last_ipc;
	bool has_last_gpio;
};

static inline int xring_sys_pm_parse_shm(const u8 *buf, size_t len,
					 u64 now_cnt,
					 struct xring_pm_shm_summary *out)
{
	struct xring_pm_last_wakeup lw;
	u32 i;

	if (out)
		memset(out, 0, sizeof(*out));
	if (!buf || !out || len < (offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt) +
				   XRING_SYS_PM_GPIO_WK_CNT * sizeof(s32)))
		return -EINVAL;

	for (i = 0; i < XRING_SYS_PM_STAGE_CNT; i++) {
		struct xring_pm_stage_ts st;
		memcpy(&st, buf + offsetof(struct xring_sys_pm_shm_layout, stage_ts) + i * sizeof(st), sizeof(st));
		if (st.end_cnt > st.start_cnt)
			out->active_stages++;
	}

	for (i = 0; i < XRING_SYS_PM_SUBSYS_LP_CNT; i++) {
		struct xring_pm_subsys_lp lp;
		u64 dur;
		memcpy(&lp, buf + offsetof(struct xring_sys_pm_shm_layout, subsys_lp) + i * sizeof(lp), sizeof(lp));
		dur = lp.total_duration;
		if (lp.last_entry > lp.last_exit && now_cnt >= lp.last_entry)
			dur += (now_cnt - lp.last_entry);
		out->subsys_total_dur[i] = dur;
		out->subsys_cnt[i] = lp.count;
	}

	for (i = 0; i < XRING_SYS_PM_CRIT_TS_CNT; i++) {
		u64 ts = 0;
		memcpy(&ts, buf + offsetof(struct xring_sys_pm_shm_layout, crit_ts) + i * sizeof(ts), sizeof(ts));
		if (ts != 0ULL)
			out->active_crit_ts++;
	}

	for (i = 0; i < XRING_SYS_PM_VOTE_ST_CNT; i++) {
		u32 vb = 0, ec = 0;
		memcpy(&vb, buf + offsetof(struct xring_sys_pm_shm_layout, sys_st_vote_bit) + i * sizeof(vb), sizeof(vb));
		memcpy(&ec, buf + offsetof(struct xring_sys_pm_shm_layout, enter_cnt) + i * sizeof(ec), sizeof(ec));
		if (vb != 0U)
			out->pending_vote_states++;
		out->total_enter_cnt += ec;
	}

	/* Segment 6 (+0x20C..+0x217): 3-channel software wakeup normal counters */
	for (i = 0; i < 3U; i++) {
		s32 swc = 0;
		memcpy(&swc, buf + offsetof(struct xring_sys_pm_shm_layout, sw_wksrc_cnt) + i * sizeof(swc), sizeof(swc));
		if (swc > 0)
			out->total_sw_wksrc += (u32)swc;
	}

	/* Segment 7 (+0x6EC..+0xBBB): 4-subsystem wakeup source tables (entries 1..37) */
	for (i = 0; i < XRING_SYS_PM_WKSRC_SUBSYS; i++) {
		size_t base_off = offsetof(struct xring_sys_pm_shm_layout, wksrc_stat) +
				  i * sizeof(struct xring_pm_wksrc_stat);
		u32 cur_wk = 0;
		u32 j;

		memcpy(&cur_wk, buf + base_off, sizeof(cur_wk));
		if (cur_wk >= XRING_SYS_PM_WKSRC_ENTRIES) {
			memset(out, 0, sizeof(*out));
			return -EPROTO;
		}
		out->wksrc_cur[i] = cur_wk;
		for (j = 1U; j < XRING_SYS_PM_WKSRC_ENTRIES; j++) {
			struct xring_pm_wksrc_entry ent;
			memcpy(&ent,
			       buf + base_off + offsetof(struct xring_pm_wksrc_stat, entries) + j * sizeof(ent),
			       sizeof(ent));
			if (ent.cnt > 0) {
				out->wksrc_active_entries[i]++;
				out->wksrc_total_cnt[i] += (u32)ent.cnt;
			}
		}
	}

	/* Fail-closed guard against invalid subsys index >= 4 (OS4 brk #0x5512) */
	memcpy(&lw, buf + offsetof(struct xring_sys_pm_shm_layout, last_wakeup), sizeof(lw));
	if (lw.last_ipc_id != 0U && lw.last_ipc_id != 0xFFFFU) {
		if (lw.last_ipc_subsys >= XRING_SYS_PM_WKSRC_SUBSYS) {
			memset(out, 0, sizeof(*out));
			return -EPROTO;
		}
		out->has_last_ipc = true;
		out->last_ipc_subsys = lw.last_ipc_subsys;
		out->last_ipc_id = lw.last_ipc_id;
	}
	if (lw.last_gpio_id != 0U && lw.last_gpio_id != 0xFFFFU) {
		if (lw.last_gpio_subsys >= XRING_SYS_PM_WKSRC_SUBSYS) {
			memset(out, 0, sizeof(*out));
			return -EPROTO;
		}
		out->has_last_gpio = true;
		out->last_gpio_subsys = lw.last_gpio_subsys;
		out->last_gpio_id = lw.last_gpio_id;
	}

	for (i = 0; i < XRING_SYS_PM_IPC_WK_CNT; i++) {
		s32 cnt = 0;
		memcpy(&cnt, buf + offsetof(struct xring_sys_pm_shm_layout, ipc_wakeup_cnt) + i * sizeof(cnt), sizeof(cnt));
		if (cnt > 0)
			out->total_ipc_wakeups += (u32)cnt;
	}
	for (i = 0; i < XRING_SYS_PM_GPIO_WK_CNT; i++) {
		s32 cnt = 0;
		memcpy(&cnt, buf + offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt) + i * sizeof(cnt), sizeof(cnt));
		if (cnt > 0)
			out->total_gpio_wakeups += (u32)cnt;
	}

	return 0;
}

/* =========================================================================
 * Domain 7: DSU-120 MPAM Hardware-Safe Register Write Guard
 * ========================================================================= */
static inline int xring_mpam_validate_write(u32 reg_off, u32 val, bool cpuidle_locked)
{
	if (!cpuidle_locked)
		return -EPERM;

	switch (reg_off) {
	case XRING_MPAMCFG_PART_SEL:
		return (val <= 0xFFFFU) ? 0 : -EINVAL;
	case XRING_MPAMCFG_CPBM:
		if (val == 0U || (val & ~XRING_DSU120_CPBM_WAYS_MASK) != 0U)
			return -EINVAL;
		return 0;
	case XRING_MPAMCFG_MBW_PROP:
		if (val > XRING_DSU120_MBW_PROP_MAX)
			return -EINVAL;
		return 0;
	case XRING_MPAMCFG_MBW_MIN_FORBIDDEN:
	case XRING_MPAMCFG_MBW_MAX_FORBIDDEN:
	case XRING_MPAMCFG_PRI_FORBIDDEN:
	case XRING_MSMON_CFG_MON_SEL_FORBIDDEN:
	default:
		return -EOPNOTSUPP;
	}
}

/* =========================================================================
 * Domain 8: SensorHub 32 KiB Ring Buffer (0x45478000) State Machine
 * ========================================================================= */
struct xring_shub_ring {
	u8 *shm_base;
	size_t shm_size;
#ifdef __KERNEL__
	atomic_t busy;
#else
	_Atomic int busy;
#endif
};

static inline int xring_shub_ring_init(struct xring_shub_ring *ring,
				       u8 *shm_base, size_t shm_size,
				       bool init_header)
{
	struct xring_shub_shm_manager mgr;

	if (!ring || !shm_base ||
	    shm_size < XRING_SHUB_SHM_HDR_SIZE + sizeof(struct xring_shub_shm_pkt_hdr) + 8U ||
	    (shm_size - XRING_SHUB_SHM_HDR_SIZE) > 0xFFFFFFFFULL)
		return -EINVAL;

	ring->shm_base = shm_base;
	ring->shm_size = shm_size;
#ifdef __KERNEL__
	atomic_set(&ring->busy, 0);
#else
	atomic_init(&ring->busy, 0);
#endif
	if (init_header) {
		memset(&mgr, 0, sizeof(mgr));
		mgr.ver_or_total = 1U;
		mgr.buffer_size = (u32)(shm_size - XRING_SHUB_SHM_HDR_SIZE);
		mgr.shub_init_ready = 1U;
		memcpy(shm_base, &mgr, sizeof(mgr));
	}
	return 0;
}

static inline int xring_shub_ring_try_lock(struct xring_shub_ring *ring)
{
#ifdef __KERNEL__
	return (atomic_cmpxchg(&ring->busy, 0, 1) == 0) ? 0 : -EBUSY;
#else
	int expected = 0;
	return atomic_compare_exchange_strong(&ring->busy, &expected, 1) ? 0 : -EBUSY;
#endif
}

static inline void xring_shub_ring_unlock(struct xring_shub_ring *ring)
{
#ifdef __KERNEL__
	atomic_set_release(&ring->busy, 0);
#else
	atomic_store_explicit(&ring->busy, 0, memory_order_release);
#endif
}

static inline void xring_shub_ring_drain_corrupt(struct xring_shub_ring *ring,
						 struct xring_shub_shm_manager *mgr,
						 u32 data_cap)
{
	if (mgr->write_pos >= data_cap)
		mgr->write_pos = 0U;
	mgr->read_pos = mgr->write_pos;
	mgr->read_cnt = mgr->write_cnt;
	memcpy(ring->shm_base, mgr, sizeof(*mgr));
}

static inline int xring_shub_ring_push(struct xring_shub_ring *ring,
				       const u8 *payload, u32 payload_len,
				       u32 seq_or_type)
{
	struct xring_shub_shm_manager mgr;
	struct xring_shub_shm_pkt_hdr hdr;
	u32 total_pkt;
	u32 data_cap;
	u32 pos;
	u32 next_pos;

	if (!ring || !ring->shm_base ||
	    ring->shm_size < XRING_SHUB_SHM_HDR_SIZE + sizeof(hdr) ||
	    (!payload && payload_len > 0U))
		return -EINVAL;
	if (payload_len == 0U)
		return -EINVAL;
	if (xring_shub_ring_try_lock(ring) != 0)
		return -EBUSY;

	memcpy(&mgr, ring->shm_base, sizeof(mgr));
	data_cap = mgr.buffer_size;
	if (data_cap < (u32)sizeof(hdr) ||
	    (size_t)data_cap > (ring->shm_size - XRING_SHUB_SHM_HDR_SIZE)) {
		xring_shub_ring_unlock(ring);
		return -EINVAL;
	}
	if (payload_len > data_cap - (u32)sizeof(hdr)) {
		xring_shub_ring_unlock(ring);
		return -ENOMEM;
	}
	total_pkt = (u32)sizeof(hdr) + payload_len;
	pos = mgr.write_pos;
	if (pos >= data_cap) {
		xring_shub_ring_unlock(ring);
		return -EFAULT;
	}

	/*
	 * Verify free space strictly BEFORE writing any wrap marker or payload:
	 *  - write_cnt < read_cnt: corrupted header -> -EFAULT
	 *  - write_cnt > read_cnt && pos == rpos: ring is 100% full -> -ENOSPC
	 *  - write_cnt > read_cnt && pos < rpos: free space is [pos, rpos);
	 *    wrapping to 0 is forbidden because [rpos, data_cap) holds unread data
	 *  - write_cnt > read_cnt && pos > rpos: fits at tail if
	 *    total_pkt <= data_cap - pos, otherwise wraps to 0 iff total_pkt <= rpos
	 *  - write_cnt == read_cnt (empty): wrap to 0 if tail cannot fit packet
	 */
	if (mgr.write_cnt < mgr.read_cnt) {
		xring_shub_ring_unlock(ring);
		return -EFAULT;
	}
	if (mgr.write_cnt == 0xFFFFFFFFU) {
		xring_shub_ring_unlock(ring);
		return -EOVERFLOW;
	}

	if (mgr.write_cnt > mgr.read_cnt) {
		u32 rpos = mgr.read_pos;

		if (rpos >= data_cap) {
			xring_shub_ring_unlock(ring);
			return -EFAULT;
		}
		if (pos == rpos) {
			xring_shub_ring_unlock(ring);
			return -ENOSPC;
		}
		if (pos < rpos) {
			if (total_pkt > (rpos - pos)) {
				xring_shub_ring_unlock(ring);
				return -ENOSPC;
			}
		} else {
			/* pos > rpos: unread data occupies [rpos, pos) */
			if (total_pkt > data_cap - pos) {
				if (total_pkt > rpos) {
					xring_shub_ring_unlock(ring);
					return -ENOSPC;
				}
				if (data_cap - pos >= (u32)sizeof(hdr)) {
					memset(&hdr, 0, sizeof(hdr));
					hdr.magic = XRING_SHUB_PKT_MAGIC;
					hdr.data_len = 0U;
					hdr.wrap_marker = XRING_SHUB_PKT_WRAP_MARKER;
					memcpy(ring->shm_base + XRING_SHUB_SHM_HDR_SIZE + pos,
					       &hdr, sizeof(hdr));
				}
				pos = 0U;
			}
		}
	} else if (total_pkt > data_cap - pos) {
		if (data_cap - pos >= (u32)sizeof(hdr)) {
			memset(&hdr, 0, sizeof(hdr));
			hdr.magic = XRING_SHUB_PKT_MAGIC;
			hdr.data_len = 0U;
			hdr.wrap_marker = XRING_SHUB_PKT_WRAP_MARKER;
			memcpy(ring->shm_base + XRING_SHUB_SHM_HDR_SIZE + pos, &hdr, sizeof(hdr));
		}
		pos = 0U;
	}

	memset(&hdr, 0, sizeof(hdr));
	hdr.magic = XRING_SHUB_PKT_MAGIC;
	hdr.data_len = payload_len;
	hdr.seq_or_type = seq_or_type;
	hdr.wrap_marker = 0U;

	memcpy(ring->shm_base + XRING_SHUB_SHM_HDR_SIZE + pos, &hdr, sizeof(hdr));
	memcpy(ring->shm_base + XRING_SHUB_SHM_HDR_SIZE + pos + sizeof(hdr), payload, payload_len);

	next_pos = pos + total_pkt;
	mgr.write_pos = (next_pos < data_cap) ? next_pos : 0U;
	mgr.write_cnt += 1U;
	memcpy(ring->shm_base, &mgr, sizeof(mgr));

	xring_shub_ring_unlock(ring);
	return 0;
}

static inline int xring_shub_ring_pop(struct xring_shub_ring *ring,
				      u8 *out_buf, u32 out_cap,
				      u32 *out_len, u32 *out_seq)
{
	struct xring_shub_shm_manager mgr;
	struct xring_shub_shm_pkt_hdr hdr;
	u32 data_cap;
	u32 rpos;
	u32 next_pos;
	int wrapped = 0;

	if (!ring || !ring->shm_base ||
	    ring->shm_size < XRING_SHUB_SHM_HDR_SIZE + sizeof(hdr) ||
	    !out_buf || !out_len)
		return -EINVAL;
	if (xring_shub_ring_try_lock(ring) != 0)
		return -EBUSY;

	memcpy(&mgr, ring->shm_base, sizeof(mgr));
	if (mgr.shub_init_ready != 1U) {
		xring_shub_ring_unlock(ring);
		return -EAGAIN;
	}
	if (mgr.write_cnt < mgr.read_cnt) {
		xring_shub_ring_unlock(ring);
		return -EFAULT;
	}
	if (mgr.write_cnt == mgr.read_cnt) {
		xring_shub_ring_unlock(ring);
		return -ENODATA;
	}
	data_cap = mgr.buffer_size;
	if (data_cap < (u32)sizeof(hdr) ||
	    (size_t)data_cap > (ring->shm_size - XRING_SHUB_SHM_HDR_SIZE)) {
		xring_shub_ring_unlock(ring);
		return -EINVAL;
	}

	rpos = mgr.read_pos;
	if (rpos >= data_cap) {
		xring_shub_ring_drain_corrupt(ring, &mgr, data_cap);
		xring_shub_ring_unlock(ring);
		return -EFAULT;
	}
	for (;;) {
		if ((data_cap - rpos) < (u32)sizeof(hdr)) {
			if (wrapped) {
				xring_shub_ring_drain_corrupt(ring, &mgr, data_cap);
				xring_shub_ring_unlock(ring);
				return -EFAULT;
			}
			rpos = 0U;
			wrapped = 1;
			continue;
		}
		memcpy(&hdr, ring->shm_base + XRING_SHUB_SHM_HDR_SIZE + rpos, sizeof(hdr));
		if (hdr.magic != XRING_SHUB_PKT_MAGIC) {
			xring_shub_ring_drain_corrupt(ring, &mgr, data_cap);
			xring_shub_ring_unlock(ring);
			return wrapped ? -EFAULT : -EIO;
		}
		if (hdr.wrap_marker == XRING_SHUB_PKT_WRAP_MARKER || hdr.data_len == 0U) {
			if (wrapped) {
				xring_shub_ring_drain_corrupt(ring, &mgr, data_cap);
				xring_shub_ring_unlock(ring);
				return -EFAULT;
			}
			rpos = 0U;
			wrapped = 1;
			continue;
		}
		break;
	}

	if (rpos >= data_cap || (data_cap - rpos) < (u32)sizeof(hdr) ||
	    hdr.data_len > (data_cap - rpos - (u32)sizeof(hdr))) {
		xring_shub_ring_drain_corrupt(ring, &mgr, data_cap);
		xring_shub_ring_unlock(ring);
		return -EFAULT;
	}
	if (hdr.data_len > out_cap) {
		xring_shub_ring_unlock(ring);
		return -ENOMEM;
	}

	memcpy(out_buf, ring->shm_base + XRING_SHUB_SHM_HDR_SIZE + rpos + sizeof(hdr), hdr.data_len);
	*out_len = hdr.data_len;
	if (out_seq)
		*out_seq = hdr.seq_or_type;

	next_pos = rpos + (u32)sizeof(hdr) + hdr.data_len;
	mgr.read_pos = (next_pos < data_cap) ? next_pos : 0U;
	mgr.read_cnt += 1U;
	memcpy(ring->shm_base, &mgr, sizeof(mgr));

	xring_shub_ring_unlock(ring);
	return 0;
}

/* =========================================================================
 * Domain 10: UFS 4.0 FBO/FBS Descriptor Parser & SCSI 0x3B/0x3C CDB Builder
 * ========================================================================= */
static inline u16 xring_be16_load(const u8 *p)
{
	return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

static inline u32 xring_be32_load(const u8 *p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static inline int xring_ufs_fbo_parse_desc(const u8 *raw, size_t len,
					   struct xring_ufs_fbo_desc *out)
{
	if (!raw || !out || len < 24U)
		return -EINVAL;
	if (raw[1] != XRING_UFS_QUERY_DESC_FBO)
		return -EPROTO;
	if (raw[0] < 24U || raw[0] > len)
		return -EINVAL;

	out->length   = raw[0];
	out->desc_idn = raw[1];
	out->version  = xring_be16_load(raw + 2);
	out->lra      = xring_be32_load(raw + 4);
	out->min_lrs  = xring_be32_load(raw + 8);
	out->max_lrs  = xring_be32_load(raw + 12);
	out->rec_lrs  = xring_be32_load(raw + 16);
	out->max_lrc  = xring_be32_load(raw + 20);
	if (out->min_lrs > out->max_lrs || out->max_lrc == 0U)
		return -ERANGE;
	return 0;
}

static inline int xring_ufs_fbo_build_cdb(u8 opcode, u8 buf_id, u32 xfer_len,
					  u8 cdb[10])
{
	if (!cdb)
		return -EINVAL;
	if (opcode != XRING_UFS_SCSI_WRITE_BUFFER &&
	    opcode != XRING_UFS_SCSI_READ_BUFFER)
		return -EINVAL;
	if (buf_id != 1U && buf_id != 2U)
		return -EINVAL;
	if (xfer_len == 0U || xfer_len > XRING_UFS_FBO_BUF_SIZE)
		return -EINVAL;

	memset(cdb, 0, 10);
	cdb[0] = opcode;
	cdb[1] = XRING_UFS_FBO_SCSI_MODE;
	cdb[2] = buf_id;
	cdb[6] = (u8)((xfer_len >> 16) & 0xFFU);
	cdb[7] = (u8)((xfer_len >> 8) & 0xFFU);
	cdb[8] = (u8)(xfer_len & 0xFFU);
	return 0;
}

#endif /* _XRING_PROTOCOL_CODECS_H_ */
