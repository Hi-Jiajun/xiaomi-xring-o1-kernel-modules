/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Pure Standard C Host-Testable Logic & Binary ABI Contracts for
 * XRING O1 K-6.5b-Batch3D (13 tail modules cleanly ported/implemented).
 *
 * Zero kernel-header dependencies: compiled in L1 host 4-mode tests
 * (Normal / ASan+UBSan+LSan / TSan / Fortify3) and L2 cross aarch64
 * compile-time _Static_assert checks.
 */
#ifndef _XRING_K65B_B3D_LOGIC_H_
#define _XRING_K65B_B3D_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ---- 1. os_cpu_plat_common: 13-slot hook table ABI ---- */
#define XR_B3D_PLAT_HOOK_MAX		13U
#define XR_B3D_PLAT_HOOK_IDX_MASK	0xffU
#define XR_B3D_PLAT_DEFAULT_SLACK_NS	50000ULL

struct xr_b3d_plat_hook_entry {
	uint32_t id;
	uint32_t pad;
	void *fn;
};

struct xr_b3d_plat_table {
	struct xr_b3d_plat_hook_entry slots[XR_B3D_PLAT_HOOK_MAX];
};

static inline int xr_b3d_plat_register(struct xr_b3d_plat_table *tbl,
				       uint32_t id, void *fn)
{
	uint32_t idx = id & XR_B3D_PLAT_HOOK_IDX_MASK;

	if (!tbl || !fn || idx >= XR_B3D_PLAT_HOOK_MAX)
		return -22; /* -EINVAL */
	tbl->slots[idx].id = id;
	tbl->slots[idx].fn = fn;
	return 0;
}

static inline int xr_b3d_plat_unregister(struct xr_b3d_plat_table *tbl,
					 uint32_t id)
{
	uint32_t idx = id & XR_B3D_PLAT_HOOK_IDX_MASK;

	if (!tbl || idx >= XR_B3D_PLAT_HOOK_MAX)
		return -22;
	if (!tbl->slots[idx].fn || tbl->slots[idx].id != id)
		return -22;
	tbl->slots[idx].id = 0;
	tbl->slots[idx].fn = NULL;
	return 0;
}

static inline bool xr_b3d_plat_is_relaxed_rt(uint32_t sched_relaxed,
					     uint32_t critical_rt_prio,
					     int task_prio,
					     bool multi_threaded,
					     int task_css_id,
					     int audio_css_id)
{
	if (!sched_relaxed)
		return false;
	if (task_prio < 0 || task_prio >= 100)
		return false;
	if ((uint32_t)task_prio > critical_rt_prio)
		return false;
	if (!multi_threaded)
		return false;
	return task_css_id != -1 && task_css_id == audio_css_id;
}

/* ---- 2. xr_ip_freq_trace: 84-byte BL31 SHM payload ABI (OS4 verified) ---- */
#define XR_B3D_FREQ_SMC_FID		0xc3002303ULL
#define XR_B3D_FREQ_SHM_REQ_BYTES	100U
#define XR_B3D_FREQ_PAYLOAD_BYTES	84U
#define XR_B3D_FREQ_WORDS		21U
#define XR_B3D_FREQ_MIN_MS		1ULL
#define XR_B3D_FREQ_MAX_MS		60000ULL

#define XR_B3D_FREQ_IDX_BCL		0U
#define XR_B3D_FREQ_IDX_DDR_CUR		1U
#define XR_B3D_FREQ_IDX_GPU0_TLIMIT	2U
#define XR_B3D_FREQ_IDX_GPU0_CUR	5U
#define XR_B3D_FREQ_IDX_NPU_TLIMIT	8U
#define XR_B3D_FREQ_IDX_NPU_VDSP_CUR	9U
#define XR_B3D_FREQ_IDX_NPU_CORE_CUR	10U
#define XR_B3D_FREQ_IDX_CLUSTER0_TLIMIT	11U
#define XR_B3D_FREQ_IDX_DSU_TLIMIT	15U
#define XR_B3D_FREQ_IDX_CLUSTER0_CUR	16U
#define XR_B3D_FREQ_IDX_DSU_CUR		20U

struct xr_b3d_freq_shm_payload {
	uint32_t vals[XR_B3D_FREQ_WORDS];
};

static inline int xr_b3d_freq_validate_period(uint64_t ms)
{
	if (ms < XR_B3D_FREQ_MIN_MS || ms > XR_B3D_FREQ_MAX_MS)
		return -22;
	return 0;
}

static inline uint32_t xr_b3d_freq_bcl_bit(const struct xr_b3d_freq_shm_payload *p,
					   unsigned int domain_idx)
{
	if (!p || domain_idx >= 4U)
		return 0;
	return (p->vals[XR_B3D_FREQ_IDX_BCL] >> domain_idx) & 1U;
}

/* ---- 3. fault_report: 16-slot 12h dedup ring & event map ---- */
#define XR_B3D_FAULT_MAX_SLOTS		16U
#define XR_B3D_FAULT_COOLDOWN_SEC	(12ULL * 3600ULL)
#define XR_B3D_FAULT_MIEV_0		910021002U
#define XR_B3D_FAULT_MIEV_1		910021003U
#define XR_B3D_FAULT_MIEV_2		910021004U

struct xr_b3d_fault_slot {
	uint8_t used;
	uint8_t pad[3];
	int32_t line;
	uint32_t err_code;
	uint32_t pad2;
	uint64_t last_sec;
	char func[64];
};

struct xr_b3d_fault_dedup {
	struct xr_b3d_fault_slot slots[XR_B3D_FAULT_MAX_SLOTS];
	uint32_t cursor;
};

static inline uint32_t xr_b3d_fault_err_to_miev(uint32_t err_code)
{
	static const uint32_t map[3] = {
		XR_B3D_FAULT_MIEV_0,
		XR_B3D_FAULT_MIEV_1,
		XR_B3D_FAULT_MIEV_2,
	};
	return err_code < 3U ? map[err_code] : 0U;
}

static inline bool xr_b3d_fault_dedup_allow(struct xr_b3d_fault_dedup *d,
					    const char *func, int32_t line,
					    uint32_t err_code, uint64_t now_sec)
{
	unsigned int i;
	struct xr_b3d_fault_slot *s;

	if (!d || !func || err_code >= 3U)
		return false;

	for (i = 0; i < XR_B3D_FAULT_MAX_SLOTS; i++) {
		s = &d->slots[i];
		if (s->used && s->line == line && s->err_code == err_code &&
		    strncmp(s->func, func, sizeof(s->func) - 1) == 0) {
			if (now_sec >= s->last_sec &&
			    (now_sec - s->last_sec) < XR_B3D_FAULT_COOLDOWN_SEC)
				return false;
			s->last_sec = now_sec;
			return true;
		}
	}

	s = &d->slots[d->cursor % XR_B3D_FAULT_MAX_SLOTS];
	d->cursor++;
	s->used = 1;
	s->line = line;
	s->err_code = err_code;
	s->last_sec = now_sec;
	strncpy(s->func, func, sizeof(s->func) - 1);
	s->func[sizeof(s->func) - 1] = '\0';
	return true;
}

/* ---- 4. mem_fault_events: 902006702 24-param & timeout contract ---- */
#define XR_B3D_MEM_FAULT_EVENT_ID	902006702U
#define XR_B3D_MEM_FAULT_MAX_PARAMS	24U
#define XR_B3D_MEM_FAULT_DEF_TIMEOUT	30
#define XR_B3D_MEM_FAULT_MAX_TIMEOUT	3600

struct xr_b3d_mem_fault_data {
	int32_t param_count;
	int32_t pad;
	int64_t params[XR_B3D_MEM_FAULT_MAX_PARAMS];
};

static inline int xr_b3d_mem_fault_norm_timeout(int timeout_sec)
{
	if (timeout_sec < -1 || timeout_sec > XR_B3D_MEM_FAULT_MAX_TIMEOUT)
		return -22;
	return timeout_sec == -1 ? XR_B3D_MEM_FAULT_DEF_TIMEOUT : timeout_sec;
}

/* ---- 5. mtdoops: 16-byte partition header magic ---- */
#define XR_B3D_MTDOOPS_MAGIC		0x56775af41bcde0f0ULL
#define XR_B3D_MTDOOPS_SIM_SIZE		(16U * 1024U * 1024U)

struct xr_b3d_mtdoops_header {
	uint64_t magic;
	uint32_t flags;
	uint32_t record_seq;
};

static inline bool xr_b3d_mtdoops_hdr_valid(const struct xr_b3d_mtdoops_header *h)
{
	return h && h->magic == XR_B3D_MTDOOPS_MAGIC;
}

static inline uint64_t xr_b3d_mtdoops_clamp_write_len(uint64_t bdev_size,
						      uint64_t offset,
						      uint64_t req_len)
{
	uint64_t limit = bdev_size < (uint64_t)XR_B3D_MTDOOPS_SIM_SIZE ?
			 bdev_size : (uint64_t)XR_B3D_MTDOOPS_SIM_SIZE;
	uint64_t avail;

	if (limit < sizeof(struct xr_b3d_mtdoops_header) || offset >= limit)
		return 0ULL;
	avail = limit - offset;
	return req_len < avail ? req_len : avail;
}

/* ---- 6. mi_rss_monitor: Netlink attrs, comm filter & rate limit ---- */
#define XR_B3D_RSS_EVENT_ID		50004U
#define XR_B3D_RSS_HT_BUCKETS		1024U
#define XR_B3D_RSS_NR_MEMBERS		4U
#define XR_B3D_RSS_DEF_THRESH_KB	3072UL
#define XR_B3D_RSS_DEF_TIME_MS		2500UL
#define XR_B3D_RSS_DEF_EVENT_LIMIT	10UL
#define XR_B3D_RSS_DEF_MAX_PENDING	256UL

struct xr_b3d_rss_rate_limiter {
	uint64_t window_sec;
	uint32_t count;
	uint32_t limit;
};

static inline bool xr_b3d_rss_comm_filtered(const char *comm)
{
	if (!comm)
		return true;
	return strcmp(comm, "dumpsys") == 0 || strcmp(comm, "sh") == 0;
}

static inline bool xr_b3d_rss_rate_allow(struct xr_b3d_rss_rate_limiter *rl,
					 uint64_t now_sec)
{
	if (!rl || rl->limit == 0)
		return false;
	if (now_sec != rl->window_sec) {
		rl->window_sec = now_sec;
		rl->count = 0;
	}
	if (rl->count < rl->limit) {
		rl->count++;
		return true;
	}
	return false;
}

static inline uint64_t xr_b3d_rss_pages_to_bytes(int32_t pages)
{
	if (pages <= 0)
		return 0ULL;
	return ((uint64_t)(uint32_t)pages) << 12;
}

/* ---- 7. sched-penalty: yield sleep window clamping ---- */
#define XR_B3D_PENALTY_MIN_SLEEP_NS	200000ULL
#define XR_B3D_PENALTY_MAX_SLEEP_NS	2000000ULL

static inline uint64_t xr_b3d_penalty_clamp_sleep(uint64_t candidate_ns,
						  uint64_t headroom_ns,
						  uint64_t clock_ns,
						  uint64_t est_end_ns)
{
	uint64_t s = candidate_ns;

	if (s < XR_B3D_PENALTY_MIN_SLEEP_NS)
		s = XR_B3D_PENALTY_MIN_SLEEP_NS;
	if (s > XR_B3D_PENALTY_MAX_SLEEP_NS)
		s = XR_B3D_PENALTY_MAX_SLEEP_NS;
	if (headroom_ns > s)
		s = headroom_ns;
	if (clock_ns >= est_end_ns)
		return 0ULL;
	if (s > est_end_ns - clock_ns)
		s = est_end_ns - clock_ns;
	return s;
}

static inline uint64_t xr_b3d_penalty_gap_to_sleep(uint64_t gap_ns)
{
	uint64_t clamped = gap_ns > XR_B3D_PENALTY_MAX_SLEEP_NS ?
			   XR_B3D_PENALTY_MAX_SLEEP_NS : gap_ns;
	uint64_t half = clamped >> 1;

	if (half < XR_B3D_PENALTY_MIN_SLEEP_NS)
		half = XR_B3D_PENALTY_MIN_SLEEP_NS;
	return half;
}

/* ---- 8. mi_wq_dynamic_priority: VIP flag bit 14 & nice sentinel ---- */
#define XR_B3D_WQ_VIP_BIT		14U
#define XR_B3D_WQ_VIP_FLAG		(1U << XR_B3D_WQ_VIP_BIT)
#define XR_B3D_WQ_KVERITYD_FLAGS	0x401aU
#define XR_B3D_WQ_LOOP_FLAGS		0x4006U
#define XR_B3D_WQ_QOS_VIP_THRESH	5
#define XR_B3D_WQ_NICE_SENTINEL		(-1000)

static inline bool xr_b3d_wq_name_matches_vip(const char *fmt)
{
	if (!fmt)
		return false;
	return strncmp(fmt, "kverityd", 8) == 0 || strncmp(fmt, "loop", 4) == 0;
}

static inline uint32_t xr_b3d_wq_vip_flags_for_name(const char *fmt)
{
	if (!fmt)
		return 0U;
	if (strncmp(fmt, "kverityd", 8) == 0)
		return XR_B3D_WQ_KVERITYD_FLAGS;
	if (strncmp(fmt, "loop", 4) == 0)
		return XR_B3D_WQ_LOOP_FLAGS;
	return 0U;
}

#endif /* _XRING_K65B_B3D_LOGIC_H_ */
