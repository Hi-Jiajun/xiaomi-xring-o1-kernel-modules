/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * XRING O1 K-3 Independent Pure-Logic Cores
 *
 * Dual-environment header (Linux 6.18.32-4k kernel + host C11 L1 4-mode
 * tests + native KUnit + L3 golden replay) covering all 4 K-3 batch drivers:
 *   1. xring_sys_pm : 0x43651800 10-segment SHM formatter, vote bits, PL031 RTC
 *   2. xr_cpuidle   : TEO bin governor + walt arrival truncation + domain_idle
 *   3. xring_mpam   : DSU-120 TRM 102547 CPBM 8-way + 6-bit MBW_PROP + telemetry
 *   4. mt6639 gen4m : Configurable country-code policy (US 320MHz + opt-in CN 6G)
 */
#ifndef _XRING_K3_LOGIC_H_
#define _XRING_K3_LOGIC_H_

#include "xring_o1_abi_contracts.h"
#include "xring_protocol_codecs.h"

#ifdef __KERNEL__
#include <linux/kernel.h>
#include <linux/stdarg.h>
#include <linux/limits.h>
#else
#include <stdarg.h>
#include <stdio.h>
#include <limits.h>
typedef int64_t s64;
#endif

/* =========================================================================
 * Compile-time _Static_assert / static_assert locks for K-3 contracts
 * ========================================================================= */
#define XRING_SYS_PM_SHM_MIN_LEN 0xDC4U
#define XRING_SYS_PM_SCTRL_SIZE  0x1000U
#define XRING_SYS_PM_RTC_SIZE    0x1000U
#define XRING_SYS_PM_RTC_DR_OFF  0x00U
#define XRING_SYS_PM_RTC_MR_OFF  0x04U
#define XRING_SYS_PM_RTC_CR_OFF  0x0CU
#define XRING_SYS_PM_RTC_ICR_OFF 0x18U
#define XRING_SYS_PM_VOTER_BITS  7U

XRING_STATIC_ASSERT(sizeof(struct xring_pm_stage_ts) == 16U, "stage_ts 16B");
XRING_STATIC_ASSERT(sizeof(struct xring_pm_subsys_lp) == 32U, "subsys_lp 32B");
XRING_STATIC_ASSERT(sizeof(struct xring_pm_wksrc_entry) == 8U, "wksrc_entry 8B");
XRING_STATIC_ASSERT(sizeof(struct xring_pm_wksrc_stat) == 0x134U, "wksrc_stat 0x134");
XRING_STATIC_ASSERT(sizeof(struct xring_pm_last_wakeup) == 8U, "last_wakeup 8B");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, stage_ts) == 0x000U, "seg1 +0x000");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, subsys_lp) == 0x0E0U, "seg2 +0x0E0");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, crit_ts) == 0x180U, "seg3 +0x180");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, sys_st_vote_bit) == 0x1D8U, "seg4 +0x1D8");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, enter_cnt) == 0x1F4U, "seg5 +0x1F4");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, sw_wksrc_cnt) == 0x20CU, "seg6 +0x20C");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, wksrc_stat) == 0x6ECU, "seg7 +0x6EC");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, last_wakeup) == 0xBBCU, "seg8 +0xBBC");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, ipc_wakeup_cnt) == 0xBC4U, "seg9 +0xBC4");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt) == 0xC80U, "seg10 +0xC80");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt) +
		    XRING_SYS_PM_GPIO_WK_CNT * sizeof(s32) == XRING_SYS_PM_SHM_MIN_LEN,
		    "seg10 end 0xDC4");
XRING_STATIC_ASSERT(sizeof(struct xring_sys_pm_shm_layout) == 0xDC8U, "layout 0xDC8");
XRING_STATIC_ASSERT(offsetof(struct xring_pm_last_wakeup, last_ipc_subsys) == 1U, "+0xBBD");
XRING_STATIC_ASSERT(offsetof(struct xring_pm_last_wakeup, last_ipc_id) == 2U, "+0xBBE");
XRING_STATIC_ASSERT(offsetof(struct xring_pm_last_wakeup, last_gpio_subsys) == 5U, "+0xBC1");
XRING_STATIC_ASSERT(offsetof(struct xring_pm_last_wakeup, last_gpio_id) == 6U, "+0xBC2");
XRING_STATIC_ASSERT(offsetof(struct xring_pm_wksrc_stat, entries) +
		    sizeof(struct xring_pm_wksrc_entry) == 0x00CU, "entries[1] +0x00C");

/* =========================================================================
 * Helper: bounded printf append (safe in both kernel & C11 host)
 * ========================================================================= */
static inline void xring_k3_buf_append(char *dst, size_t cap, size_t *pos,
				       const char *fmt, ...)
{
	va_list ap;
	size_t rem;
	int n;

	if (!dst || !pos || cap == 0U || *pos >= cap - 1U)
		return;
	rem = cap - *pos;
	va_start(ap, fmt);
#ifdef __KERNEL__
	n = vscnprintf(dst + *pos, rem, fmt, ap);
	va_end(ap);
	if (n > 0)
		*pos += (size_t)n;
#else
	n = vsnprintf(dst + *pos, rem, fmt, ap);
	va_end(ap);
	if (n <= 0)
		return;
	if ((size_t)n >= rem)
		*pos = cap - 1U;
	else
		*pos += (size_t)n;
#endif
}

/* =========================================================================
 * 1. xring_sys_pm Pure-Logic Core
 * ========================================================================= */
typedef u64 (*xring_pm_count2ns_fn)(u64 count);

static inline const char *xring_sys_pm_subsys_name(u32 id)
{
	static const char * const names[XRING_SYS_PM_SUBSYS_LP_CNT] = {
		"xctrl_cpu", "shub", "adsp", "lpcore", "xrse",
	};

	return (id < XRING_SYS_PM_SUBSYS_LP_CNT) ? names[id] : NULL;
}

static inline const char *xring_sys_pm_wksrc_subsys_name(u32 id)
{
	static const char * const names[XRING_SYS_PM_WKSRC_SUBSYS] = {
		"acpu", "shub", "adsp", "lpcore",
	};

	return (id < XRING_SYS_PM_WKSRC_SUBSYS) ? names[id] : NULL;
}

static inline u64 xring_sys_pm_sat_add_u64(u64 a, u64 b)
{
	const u64 max_u64 = ~0ULL;

	return (b > max_u64 - a) ? max_u64 : (a + b);
}

static inline u64 xring_sys_pm_subsys_effective_dur(const struct xring_pm_subsys_lp *lp,
						    u64 now_ns)
{
	u64 dur;

	if (!lp)
		return 0ULL;
	dur = lp->total_duration;
	if (lp->last_entry > lp->last_exit && now_ns >= lp->last_entry)
		dur = xring_sys_pm_sat_add_u64(dur, now_ns - lp->last_entry);
	return dur;
}

static inline int xring_sys_pm_decode_vote_bits(u32 vote_bit,
						u8 voters_out[XRING_SYS_PM_VOTER_BITS],
						u32 *count_out)
{
	u32 bit;
	u32 n = 0U;

	if (!voters_out || !count_out)
		return -EINVAL;
	for (bit = 0U; bit < XRING_SYS_PM_VOTER_BITS; bit++) {
		if ((vote_bit & (1U << bit)) != 0U)
			voters_out[n++] = (u8)bit;
	}
	*count_out = n;
	return 0;
}

/*
 * PL031-style LMS RTC (0xE0008000) alarm calculation matching OS4.0.5.0:
 *   val = readl(base + 0x0);
 *   writel(val + delay_sec, base + 0x4);
 *   writel((readl(base + 0xC) & ~0x3U) | 0x1U, base + 0xC);
 */
static inline int xring_sys_pm_rtc_calc_alarm(u32 cur_rtc, u32 delay_sec,
					      u32 cur_ctrl,
					      u32 *next_mr_out,
					      u32 *next_ctrl_out)
{
	if (!next_mr_out || !next_ctrl_out || delay_sec == 0U)
		return -EINVAL;
	*next_mr_out = cur_rtc + delay_sec;
	*next_ctrl_out = (cur_ctrl & ~0x3U) | 0x1U;
	return 0;
}

/*
 * Format all 10 segments of the 0x43651800 PM DFX shared-memory snapshot.
 * Validates the snapshot strictly first (fail-closed: zeroes @out on error).
 */
static inline int xring_sys_pm_format_shm(const u8 *buf, size_t len,
					  u64 now_ns,
					  xring_pm_count2ns_fn count2ns,
					  char *out, size_t out_cap,
					  size_t *written_out)
{
	struct xring_pm_shm_summary sum;
	struct xring_pm_last_wakeup lw;
	size_t pos = 0U;
	u32 i, j;
	int rc;

	if (written_out)
		*written_out = 0U;
	if (!out || out_cap == 0U)
		return -EINVAL;
	out[0] = '\0';
	if (!buf || len < XRING_SYS_PM_SHM_MIN_LEN)
		return -EINVAL;

	rc = xring_sys_pm_parse_shm(buf, len, now_ns, &sum);
	if (rc != 0) {
		memset(out, 0, out_cap);
		return rc;
	}

	xring_k3_buf_append(out, out_cap, &pos, "===============sys pm info===============\n");

	/* Segment 1 (+0x000..+0x0DF): stage_ts[14] */
	for (i = 0U; i < XRING_SYS_PM_STAGE_CNT; i++) {
		struct xring_pm_stage_ts st;

		memcpy(&st,
		       buf + offsetof(struct xring_sys_pm_shm_layout, stage_ts) + i * sizeof(st),
		       sizeof(st));
		if (st.end_cnt > st.start_cnt) {
			u64 delta = st.end_cnt - st.start_cnt;
			u64 ns = count2ns ? count2ns(delta) : (delta * 1000ULL);

			xring_k3_buf_append(out, out_cap, &pos, "%u took %llu us\n",
					    i, (unsigned long long)(ns / 1000ULL));
		}
	}

	/* Segment 2 (+0x0E0..+0x17F): 5 coprocessor low-power stats */
	for (i = 0U; i < XRING_SYS_PM_SUBSYS_LP_CNT; i++) {
		struct xring_pm_subsys_lp lp;
		u64 dur;

		memcpy(&lp,
		       buf + offsetof(struct xring_sys_pm_shm_layout, subsys_lp) + i * sizeof(lp),
		       sizeof(lp));
		dur = xring_sys_pm_subsys_effective_dur(&lp, now_ns);
		xring_k3_buf_append(out, out_cap, &pos,
				    "[subsys %u:%s] count=%llu entry=%llu exit=%llu total=%llu\n",
				    i, xring_sys_pm_subsys_name(i),
				    (unsigned long long)lp.count,
				    (unsigned long long)lp.last_entry,
				    (unsigned long long)lp.last_exit,
				    (unsigned long long)dur);
	}

	/* Segment 3 (+0x180..+0x1D7): crit_ts[11] */
	for (i = 0U; i < XRING_SYS_PM_CRIT_TS_CNT; i++) {
		u64 ts = 0ULL;

		memcpy(&ts,
		       buf + offsetof(struct xring_sys_pm_shm_layout, crit_ts) + i * sizeof(ts),
		       sizeof(ts));
		if (ts != 0ULL)
			xring_k3_buf_append(out, out_cap, &pos, "%u at %llu\n",
					    i, (unsigned long long)ts);
	}

	/* Segment 4 (+0x1D8..+0x1EF): sys_st_vote_bit[6] + bit 0..6 voters */
	for (i = 0U; i < XRING_SYS_PM_VOTE_ST_CNT; i++) {
		u32 vb = 0U;

		memcpy(&vb,
		       buf + offsetof(struct xring_sys_pm_shm_layout, sys_st_vote_bit) + i * sizeof(vb),
		       sizeof(vb));
		if (vb != 0U) {
			u8 voters[XRING_SYS_PM_VOTER_BITS];
			u32 vcnt = 0U;

			xring_k3_buf_append(out, out_cap, &pos,
					    "sys_st: %u, vote bit: %#x\n", i, vb);
			(void)xring_sys_pm_decode_vote_bits(vb, voters, &vcnt);
			for (j = 0U; j < vcnt; j++)
				xring_k3_buf_append(out, out_cap, &pos,
						    " -(bit%u) voter:%u\n",
						    (u32)voters[j], (u32)voters[j]);
		}
	}

	/* Segment 5 (+0x1F4..+0x20B): enter_cnt[6] */
	for (i = 0U; i < XRING_SYS_PM_VOTE_ST_CNT; i++) {
		u32 ec = 0U;

		memcpy(&ec,
		       buf + offsetof(struct xring_sys_pm_shm_layout, enter_cnt) + i * sizeof(ec),
		       sizeof(ec));
		xring_k3_buf_append(out, out_cap, &pos, "%u enter cnt: %u\n", i, ec);
	}

	/* Segment 6 (+0x20C..+0x217): sw_wksrc_cnt[3] */
	for (i = 0U; i < 3U; i++) {
		s32 swc = 0;

		memcpy(&swc,
		       buf + offsetof(struct xring_sys_pm_shm_layout, sw_wksrc_cnt) + i * sizeof(swc),
		       sizeof(swc));
		if (swc > 0)
			xring_k3_buf_append(out, out_cap, &pos,
					    "sw_wksrc:%u wakeup normal %d times\n", i, swc);
	}

	/* Segment 7 (+0x6EC..+0xBBB): wksrc_stat[4] (entries 1..37) */
	for (i = 0U; i < XRING_SYS_PM_WKSRC_SUBSYS; i++) {
		size_t base_off = offsetof(struct xring_sys_pm_shm_layout, wksrc_stat) +
				  i * sizeof(struct xring_pm_wksrc_stat);
		u32 cur_wk = 0U;

		memcpy(&cur_wk, buf + base_off, sizeof(cur_wk));
		xring_k3_buf_append(out, out_cap, &pos, "wksrc_subsys:%s\n",
				    xring_sys_pm_wksrc_subsys_name(i));
		for (j = 1U; j < XRING_SYS_PM_WKSRC_ENTRIES; j++) {
			struct xring_pm_wksrc_entry ent;

			memcpy(&ent,
			       buf + base_off + offsetof(struct xring_pm_wksrc_stat, entries) +
			       j * sizeof(ent),
			       sizeof(ent));
			if (j == cur_wk && ent.cnt > 0)
				xring_k3_buf_append(out, out_cap, &pos,
						    "cur wksrc:[%u](%d)\n", j, ent.cnt);
			else if (ent.cnt > 0)
				xring_k3_buf_append(out, out_cap, &pos,
						    "wksrc:%u(%d)\n", j, ent.cnt);
		}
	}

	/* Segment 8 (+0xBBC..+0xBC3): last_wakeup */
	memcpy(&lw, buf + offsetof(struct xring_sys_pm_shm_layout, last_wakeup), sizeof(lw));
	if (lw.last_ipc_id != 0U && lw.last_ipc_id != 0xFFFFU)
		xring_k3_buf_append(out, out_cap, &pos, "[ipc%u] wakeup %s\n",
				    (u32)lw.last_ipc_id,
				    xring_sys_pm_wksrc_subsys_name(lw.last_ipc_subsys));
	if (lw.last_gpio_id != 0U && lw.last_gpio_id != 0xFFFFU)
		xring_k3_buf_append(out, out_cap, &pos, "[gpio%u] wakeup %s\n",
				    (u32)lw.last_gpio_id,
				    xring_sys_pm_wksrc_subsys_name(lw.last_gpio_subsys));

	/* Segment 9 (+0xBC4..+0xC7F): ipc_wakeup_cnt[47] */
	xring_k3_buf_append(out, out_cap, &pos, "ipc wakeup cnt:\n");
	for (i = 0U; i < XRING_SYS_PM_IPC_WK_CNT; i++) {
		s32 cnt = 0;

		memcpy(&cnt,
		       buf + offsetof(struct xring_sys_pm_shm_layout, ipc_wakeup_cnt) + i * sizeof(cnt),
		       sizeof(cnt));
		if (cnt > 0)
			xring_k3_buf_append(out, out_cap, &pos, "ipc%u(%d)\n", i, cnt);
	}

	/* Segment 10 (+0xC80..+0xDC3): gpio_wakeup_cnt[81] */
	xring_k3_buf_append(out, out_cap, &pos, "gpio wakeup cnt:\n");
	for (i = 0U; i < XRING_SYS_PM_GPIO_WK_CNT; i++) {
		s32 cnt = 0;

		memcpy(&cnt,
		       buf + offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt) + i * sizeof(cnt),
		       sizeof(cnt));
		if (cnt > 0)
			xring_k3_buf_append(out, out_cap, &pos, "gpio%u(%d)\n", i, cnt);
	}

	if (written_out)
		*written_out = pos;
	return 0;
}

/* =========================================================================
 * 2. xr_cpuidle Pure-Logic Core (TEO + walt truncation + domain_idle_gov)
 *    Zero mape_hrtimer wakeup interrupts!
 * ========================================================================= */
#define XRING_TEO_MAX_STATES     10U
#define XRING_TEO_DECAY_SHIFT    3U
#define XRING_TEO_PULSE          1024U
#define XRING_DOMAIN_HIST_LEN    8U
#define XRING_DOMAIN_MIN_SAMPLES 4U

enum xring_idle_reason {
	XRING_IDLE_ORIGIN = 0,
	XRING_IDLE_PREDICT,
	XRING_IDLE_LATENCY,
	XRING_IDLE_HALTED,
	XRING_IDLE_LIMITED,
	XRING_IDLE_IPI,
};

struct xring_teo_state_desc {
	u32 target_residency_us;
	u32 exit_latency_us;
	bool disabled;
};

struct xring_teo_bin {
	u64 hits;
	u64 intercepts;
};

struct xring_teo_cpu {
	u64 total;
	u64 tick_intercepts;
	u64 last_sleep_us;
	struct xring_teo_bin bins[XRING_TEO_MAX_STATES];
	int last_state_idx;
};

static inline void xring_teo_cpu_reset(struct xring_teo_cpu *cpu_data)
{
	if (cpu_data)
		memset(cpu_data, 0, sizeof(*cpu_data));
}

/*
 * Truncate expected timer sleep length using sched-walt next predicted arrival.
 * Returns sleep length in microseconds (>= 0).
 */
static inline u64 xring_teo_truncate_sleep_us(s64 sleep_length_ns,
					      s64 now_ns,
					      s64 walt_next_arrival_ns,
					      bool *truncated_out)
{
	s64 eff_ns = sleep_length_ns;

	if (truncated_out)
		*truncated_out = false;
	if (eff_ns <= 0)
		return 0ULL;
	if (walt_next_arrival_ns > now_ns) {
		u64 arrival_delta_ns = (u64)walt_next_arrival_ns - (u64)now_ns;

		if (arrival_delta_ns < (u64)eff_ns) {
			eff_ns = (s64)arrival_delta_ns;
			if (truncated_out)
				*truncated_out = true;
		}
	}
	return (u64)eff_ns / 1000ULL;
}

static inline void xring_teo_update(struct xring_teo_cpu *cpu_data,
				    const struct xring_teo_state_desc *states,
				    u32 state_count,
				    u64 measured_us,
				    u64 tick_period_us)
{
	u32 i;
	u32 idx_timer = 0U;
	u32 idx_hit = 0U;
	u64 sleep_us;
	u64 decay;

	if (!cpu_data || !states || state_count == 0U || state_count > XRING_TEO_MAX_STATES)
		return;

	sleep_us = cpu_data->last_sleep_us;
	cpu_data->total -= cpu_data->total >> XRING_TEO_DECAY_SHIFT;
	cpu_data->tick_intercepts -= cpu_data->tick_intercepts >> XRING_TEO_DECAY_SHIFT;
	for (i = 0U; i < state_count; i++) {
		decay = cpu_data->bins[i].hits >> XRING_TEO_DECAY_SHIFT;
		cpu_data->bins[i].hits -= decay;
		decay = cpu_data->bins[i].intercepts >> XRING_TEO_DECAY_SHIFT;
		cpu_data->bins[i].intercepts -= decay;
		if (states[i].target_residency_us <= sleep_us)
			idx_timer = i;
		if (states[i].target_residency_us <= measured_us)
			idx_hit = i;
	}

	cpu_data->total += XRING_TEO_PULSE;
	if (idx_hit < idx_timer) {
		cpu_data->bins[idx_hit].intercepts += XRING_TEO_PULSE;
		if (tick_period_us > 0U && measured_us < tick_period_us)
			cpu_data->tick_intercepts += XRING_TEO_PULSE;
	} else {
		cpu_data->bins[idx_timer].hits += XRING_TEO_PULSE;
	}
}

static inline int xring_teo_select(struct xring_teo_cpu *cpu_data,
				   const struct xring_teo_state_desc *states,
				   u32 state_count,
				   s64 sleep_length_ns,
				   s64 now_ns,
				   s64 walt_next_arrival_ns,
				   u32 latency_req_us,
				   u32 allowed_depth,
				   u64 tick_period_us,
				   bool ipi_pending,
				   bool cpu_halted,
				   bool *stop_tick_out,
				   enum xring_idle_reason *reason_out)
{
	u64 sleep_us;
	bool walt_trunc = false;
	u32 max_idx;
	u32 i;
	int idx = -1;
	int constraint_idx = -1;
	u64 intercept_sum = 0ULL;
	u64 hits_sum = 0ULL;
	enum xring_idle_reason reason = XRING_IDLE_ORIGIN;

	if (stop_tick_out)
		*stop_tick_out = true;
	if (reason_out)
		*reason_out = XRING_IDLE_ORIGIN;
	if (!cpu_data || !states || state_count == 0U || state_count > XRING_TEO_MAX_STATES)
		return 0;

	if (ipi_pending) {
		int shallow = 0;

		for (i = 0U; i < state_count; i++) {
			if (!states[i].disabled) {
				shallow = (int)i;
				break;
			}
		}
		cpu_data->last_sleep_us = 0ULL;
		cpu_data->last_state_idx = shallow;
		if (stop_tick_out)
			*stop_tick_out = false;
		if (reason_out)
			*reason_out = XRING_IDLE_IPI;
		return shallow;
	}

	max_idx = (allowed_depth == 0U) ? 0U :
		  ((allowed_depth >= state_count) ? (state_count - 1U) : (allowed_depth - 1U));

	if (cpu_halted) {
		int deepest = 0;

		for (i = 0U; i <= max_idx; i++) {
			if (!states[i].disabled)
				deepest = (int)i;
		}
		cpu_data->last_sleep_us = (sleep_length_ns > 0) ? ((u64)sleep_length_ns / 1000ULL) : 0ULL;
		cpu_data->last_state_idx = deepest;
		if (stop_tick_out)
			*stop_tick_out = true;
		if (reason_out)
			*reason_out = XRING_IDLE_HALTED;
		return deepest;
	}

	sleep_us = xring_teo_truncate_sleep_us(sleep_length_ns, now_ns,
					       walt_next_arrival_ns, &walt_trunc);
	cpu_data->last_sleep_us = sleep_us;

	/* Select deepest enabled state fitting residency, latency, and depth */
	for (i = 0U; i < state_count; i++) {
		if (states[i].disabled)
			continue;
		if (i > max_idx) {
			if (idx >= 0 && states[i].target_residency_us <= sleep_us)
				reason = XRING_IDLE_LIMITED;
			break;
		}
		if (states[i].exit_latency_us > latency_req_us) {
			if (idx >= 0 && states[i].target_residency_us <= sleep_us)
				reason = XRING_IDLE_LATENCY;
			break;
		}
		constraint_idx = (int)i;
		if (states[i].target_residency_us > sleep_us)
			break;
		idx = (int)i;
	}

	if (idx < 0)
		idx = (constraint_idx >= 0) ? constraint_idx : 0;

	if (walt_trunc && reason == XRING_IDLE_ORIGIN)
		reason = XRING_IDLE_PREDICT;

	/* TEO non-timer wakeup intercept refinement */
	if (idx > 0 && cpu_data->total > 0ULL) {
		for (i = 0U; i < (u32)idx; i++)
			intercept_sum += cpu_data->bins[i].intercepts;
		for (i = (u32)idx; i < state_count; i++)
			hits_sum += cpu_data->bins[i].hits;

		if (intercept_sum > hits_sum && intercept_sum * 2ULL > cpu_data->total) {
			u64 acc = 0ULL;
			int chosen = idx;

			for (i = 0U; i < (u32)idx; i++) {
				acc += cpu_data->bins[i].intercepts;
				if (!states[i].disabled && acc * 2ULL >= intercept_sum) {
					chosen = (int)i;
					break;
				}
			}
			if (chosen < idx) {
				idx = chosen;
				reason = XRING_IDLE_PREDICT;
			}
		}
	}

	if (stop_tick_out) {
		bool keep_tick = false;

		if (tick_period_us > 0U &&
		    states[idx].target_residency_us < tick_period_us &&
		    (sleep_us < tick_period_us ||
		     (cpu_data->total > 0ULL && cpu_data->tick_intercepts * 2ULL > cpu_data->total)))
			keep_tick = true;
		*stop_tick_out = !keep_tick;
	}

	cpu_data->last_state_idx = idx;
	if (reason_out)
		*reason_out = reason;
	return idx;
}

#define XRING_DOMAIN_MAX_CONSEC_DENIES 8U

struct xring_domain_idle_hist {
	u32 samples_us[XRING_DOMAIN_HIST_LEN];
	u32 head;
	u32 count;
	u32 mispredict_thres_pct; /* default 50 (deny if >50% recent samples < min_res) */
	u32 consec_denies;        /* consecutive history-predictor vetoes */
	u32 max_consec_denies;    /* allow 1 probe entry after N vetoes to avoid starvation */
	bool enabled;
	bool predict_enabled;
	u64 total_checks;
	u64 denied_cnt;
	u64 probe_escapes;
};

static inline void xring_domain_idle_init(struct xring_domain_idle_hist *h,
					  bool enabled, bool predict_enabled)
{
	if (!h)
		return;
	memset(h, 0, sizeof(*h));
	h->enabled = enabled;
	h->predict_enabled = predict_enabled;
	h->mispredict_thres_pct = 50U;
	h->max_consec_denies = XRING_DOMAIN_MAX_CONSEC_DENIES;
}

static inline void xring_domain_idle_record(struct xring_domain_idle_hist *h,
					    u32 duration_us)
{
	if (!h)
		return;
	h->samples_us[h->head] = duration_us;
	h->head = (h->head + 1U) % XRING_DOMAIN_HIST_LEN;
	if (h->count < XRING_DOMAIN_HIST_LEN)
		h->count++;
	h->consec_denies = 0U;
}

static inline bool xring_domain_idle_power_down_ok(struct xring_domain_idle_hist *h,
						   u64 next_timer_us,
						   u32 min_residency_us)
{
	u32 i;
	u32 short_cnt = 0U;
	u32 n;
	u32 thres;

	if (!h)
		return true;
	h->total_checks++;
	if (!h->enabled) {
		h->consec_denies = 0U;
		return true;
	}
	if (next_timer_us < (u64)min_residency_us) {
		h->denied_cnt++;
		return false;
	}
	if (!h->predict_enabled || h->count < XRING_DOMAIN_MIN_SAMPLES) {
		h->consec_denies = 0U;
		return true;
	}

	n = h->count;
	for (i = 0U; i < n; i++) {
		if (h->samples_us[i] < min_residency_us)
			short_cnt++;
	}
	thres = (h->mispredict_thres_pct > 100U) ? 100U : h->mispredict_thres_pct;
	if (short_cnt * 100U > n * thres) {
		/*
		 * Periodically allow one probe entry so GENPD_NOTIFY_ON can
		 * refresh the ring buffer once a short-wakeup burst ends;
		 * without this escape the cluster would stay locked out forever.
		 */
		if (h->max_consec_denies > 0U && h->consec_denies >= h->max_consec_denies) {
			h->consec_denies = 0U;
			h->probe_escapes++;
			return true;
		}
		h->consec_denies++;
		h->denied_cnt++;
		return false;
	}
	h->consec_denies = 0U;
	return true;
}

/* =========================================================================
 * 3. xring_mpam DSU-120 TRM 102547 Pure-Logic Core
 * ========================================================================= */
#define XRING_MPAMF_ECR_OFF         0x00F0U
#define XRING_MPAMF_ESR_OFF         0x00F8U
#define XRING_MPAMF_ESR_HI_OFF      0x00FCU
#define XRING_MPAMCFG_MBW_PROP_EN   (1U << 31)
#define XRING_DSU120_MAX_CPBM_WD    8U
#define XRING_DSU120_MAX_BWA_WD     6U
#define XRING_MPAM_TASK_PARTID_OFF  0x1C2U /* OS4.0.5.0 android_task_vendor_data(p) */

enum xring_mpam_tier {
	XRING_MPAM_TIER_DEFAULT = 0,
	XRING_MPAM_TIER_FOREGROUND,
	XRING_MPAM_TIER_INTERACTIVE,
	XRING_MPAM_TIER_BACKGROUND,
	XRING_MPAM_TIER_MAX,
};

struct xring_mpam_tier_cfg {
	u16 partid;
	u32 cpbm;     /* 8-way non-zero bitmask 0x01..0xff */
	u32 mbw_prop; /* 6-bit STRIDEM1 (stride - 1): 0=max BW (1/1), 63=min BW (1/64) */
	const char *name;
};

static inline bool xring_mpam_dsu120_reg_write_allowed(u32 reg_off)
{
	switch (reg_off) {
	case XRING_MPAMF_ECR_OFF:
	case XRING_MPAMF_ESR_OFF:
	case XRING_MPAMF_ESR_HI_OFF:
	case XRING_MPAMCFG_PART_SEL:
	case XRING_MPAMCFG_MBW_PROP:
	case XRING_MPAMCFG_CPBM:
		return true;
	default:
		/* Hard-blocks MBW_MIN/MBW_MAX/MBW_WINWD/MBW_PBM/PRI/CMAX/INTPARTID/MSMON */
		return false;
	}
}

static inline int xring_mpam_encode_cpbm(u32 mask, u16 cpbm_wd, u32 *out)
{
	u32 valid_mask;

	if (!out || cpbm_wd == 0U || cpbm_wd > XRING_DSU120_MAX_CPBM_WD)
		return -EINVAL;
	valid_mask = (1U << cpbm_wd) - 1U;
	if (mask == 0U || (mask & ~valid_mask) != 0U)
		return -EINVAL;
	*out = mask;
	return 0;
}

static inline int xring_mpam_encode_mbw_prop(u32 stride, bool enable,
					     u8 bwa_wd, u32 *out)
{
	u32 max_stride;

	if (!out || bwa_wd == 0U || bwa_wd > XRING_DSU120_MAX_BWA_WD)
		return -EINVAL;
	max_stride = (1U << bwa_wd) - 1U;
	if (stride > max_stride)
		return -EINVAL;
	*out = stride | (enable ? XRING_MPAMCFG_MBW_PROP_EN : 0U);
	return 0;
}

/*
 * ARM MPAM (DDI 0598 / IHI 0099 / DSU-120 TRM 102547) MPAMCFG_MBW_PROP:
 *   STRIDEM1 = Stride - 1 (bits [5:0], 0..63).
 *   Relative memory bandwidth share is proportional to 1 / (STRIDEM1 + 1):
 *     STRIDEM1 = 0  -> stride 1  -> maximum share (1.00x, foreground)
 *     STRIDEM1 = 1  -> stride 2  -> 1/2 share vs foreground (interactive)
 *     STRIDEM1 = 3  -> stride 4  -> 1/4 share vs foreground (default)
 *     STRIDEM1 = 63 -> stride 64 -> 1/64 share vs foreground (background)
 */
static inline int xring_mpam_get_tier_cfg(enum xring_mpam_tier tier,
					  struct xring_mpam_tier_cfg *out)
{
	static const struct xring_mpam_tier_cfg table[XRING_MPAM_TIER_MAX] = {
		[XRING_MPAM_TIER_DEFAULT]     = { 0U, 0xFFU,  3U, "default" },
		[XRING_MPAM_TIER_FOREGROUND]  = { 1U, 0xFFU,  0U, "foreground" },
		[XRING_MPAM_TIER_INTERACTIVE] = { 2U, 0x3FU,  1U, "interactive" },
		[XRING_MPAM_TIER_BACKGROUND]  = { 3U, 0x03U, 63U, "background" },
	};

	if (!out || tier >= XRING_MPAM_TIER_MAX)
		return -EINVAL;
	*out = table[tier];
	return 0;
}

/*
 * Closed-loop background-tier tuning using dsu_pmu (L3 refill/access) and
 * xring_amu (core retired instructions / cycles), avoiding unimplemented MSMON.
 * Outputs STRIDEM1 (larger stride = tighter background bandwidth throttling).
 */
static inline int xring_mpam_dsu_telemetry_adjust(u64 dsu_l3_access,
						  u64 dsu_l3_refill,
						  u64 amu_cycles,
						  u64 amu_inst_retired,
						  u32 *bg_cpbm_out,
						  u32 *bg_mbw_prop_out)
{
	u64 miss_permille;
	u64 ipc_milli;

	if (!bg_cpbm_out || !bg_mbw_prop_out)
		return -EINVAL;
	if (dsu_l3_access == 0ULL || amu_cycles == 0ULL || dsu_l3_refill > dsu_l3_access)
		return -EINVAL;

	miss_permille = (dsu_l3_refill <= (~0ULL / 1000ULL)) ?
			((dsu_l3_refill * 1000ULL) / dsu_l3_access) :
			(dsu_l3_refill / (dsu_l3_access / 1000ULL + 1ULL));
	ipc_milli = (amu_inst_retired <= (~0ULL / 1000ULL)) ?
		    ((amu_inst_retired * 1000ULL) / amu_cycles) :
		    (amu_inst_retired / (amu_cycles / 1000ULL + 1ULL));

	if (miss_permille >= 150ULL && ipc_milli < 800ULL) {
		/* Heavy L3 thrashing + memory-stalled foreground: tighten background */
		*bg_cpbm_out = 0x03U;     /* 2/8 ways (25%) */
		*bg_mbw_prop_out = 63U;   /* STRIDEM1=63 -> stride 64 (1:64 vs foreground 0) */
	} else if (miss_permille >= 80ULL) {
		/* Moderate contention: 3/8 ways + stride 32 (1:32 share) */
		*bg_cpbm_out = 0x07U;
		*bg_mbw_prop_out = 31U;
	} else {
		/* Low contention: relax background to 4/8 ways + stride 8 (1:8 share) */
		*bg_cpbm_out = 0x0FU;
		*bg_mbw_prop_out = 7U;
	}
	return 0;
}

/* =========================================================================
 * 4. MT6639 gen4m Regulatory Country-Code Policy Pure-Logic Core
 * ========================================================================= */
#define XRING_CHAN_FLAG_DISABLED    (1U << 0)
#define XRING_CHAN_FLAG_NO_IR       (1U << 1)
#define XRING_CHAN_FLAG_INDOOR_ONLY (1U << 2)
#define XRING_CHAN_FLAG_NO_HT40     (1U << 3)
#define XRING_CHAN_FLAG_NO_80MHZ    (1U << 4)
#define XRING_CHAN_FLAG_NO_160MHZ   (1U << 5)
#define XRING_CHAN_FLAG_NO_320MHZ   (1U << 6)
#define XRING_CHAN_FLAG_NO_HE       (1U << 7)
#define XRING_CHAN_FLAG_NO_EHT      (1U << 8)
#define XRING_CHAN_FLAG_ALL_6G_LIM  (XRING_CHAN_FLAG_DISABLED | XRING_CHAN_FLAG_NO_IR | \
				     XRING_CHAN_FLAG_INDOOR_ONLY | XRING_CHAN_FLAG_NO_HT40 | \
				     XRING_CHAN_FLAG_NO_80MHZ | XRING_CHAN_FLAG_NO_160MHZ | \
				     XRING_CHAN_FLAG_NO_320MHZ | XRING_CHAN_FLAG_NO_HE | \
				     XRING_CHAN_FLAG_NO_EHT)

static inline char xring_ascii_upper(char c)
{
	return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static inline bool xring_mt6639_is_alpha2(char c0, char c1, char t0, char t1)
{
	return xring_ascii_upper(c0) == t0 && xring_ascii_upper(c1) == t1;
}

static inline bool xring_mt6639_is_cn_6g_ext_active(char c0, char c1, bool cn_6ghz_ext)
{
	return cn_6ghz_ext && xring_mt6639_is_alpha2(c0, c1, 'C', 'N');
}

static inline int xring_mt6639_regdom_policy(char c0, char c1, bool cn_6ghz_ext,
					     bool *allow_6ghz_out,
					     u16 *max_bw_6g_mhz_out,
					     u8 *ch_6g_count_out,
					     u8 *reg_rules_out)
{
	char u0 = xring_ascii_upper(c0);
	char u1 = xring_ascii_upper(c1);

	if (!allow_6ghz_out || !max_bw_6g_mhz_out || !ch_6g_count_out || !reg_rules_out)
		return -EINVAL;
	if (u0 < 'A' || u0 > 'Z' || u1 < 'A' || u1 > 'Z')
		return -EINVAL;

	if (u0 == 'U' && u1 == 'S') {
		/* Standard US (Plan C mainline): always preserves 6GHz 320MHz */
		*allow_6ghz_out = true;
		*max_bw_6g_mhz_out = 320U;
		*ch_6g_count_out = 60U;
		*reg_rules_out = 5U;
		return 0;
	}
	if (u0 == 'C' && u1 == 'N') {
		if (cn_6ghz_ext) {
			/* Explicit opt-in module param cn_6ghz_ext=1 (Plan B) */
			*allow_6ghz_out = true;
			*max_bw_6g_mhz_out = 320U;
			*ch_6g_count_out = 60U;
			*reg_rules_out = 5U;
		} else {
			/* Safe compliant default (cn_6ghz_ext=0): 4 stock rules, no 6GHz */
			*allow_6ghz_out = false;
			*max_bw_6g_mhz_out = 0U;
			*ch_6g_count_out = 0U;
			*reg_rules_out = 4U;
		}
		return 0;
	}
	/* Other Group 5 members (BH/MV/UY) and unknown country codes: never force-enabled */
	*allow_6ghz_out = false;
	*max_bw_6g_mhz_out = 0U;
	*ch_6g_count_out = 0U;
	*reg_rules_out = 4U;
	return 0;
}

static inline void xring_mt6639_apply_cn_6g_restore(char c0, char c1, bool cn_6ghz_ext,
						    u32 *flags_io, s32 *max_reg_pwr_io,
						    s32 *max_pwr_io, s32 orig_mpwr)
{
	if (!flags_io || !max_reg_pwr_io || !max_pwr_io)
		return;
	if (!xring_mt6639_is_cn_6g_ext_active(c0, c1, cn_6ghz_ext))
		return;
	*flags_io &= ~XRING_CHAN_FLAG_ALL_6G_LIM;
	if (*max_reg_pwr_io <= 0)
		*max_reg_pwr_io = 30;
	if (*max_pwr_io <= 0)
		*max_pwr_io = (orig_mpwr > 0) ? orig_mpwr : *max_reg_pwr_io;
}

/* =========================================================================
 * Part 5: MT6639 v4.1 Full-Spectrum CN Regdom, FW Domain Map & f1_kalBoostCpu
 * ========================================================================= */
#define XRING_MT6639_V41_CN_TXPWR_HALF_DBM  63U   /* 31.5 dBm software ceiling */
#define XRING_MT6639_COUNTRY_CN_U2          0x434EU
#define XRING_MT6639_COUNTRY_US_U2          0x5553U
#define XRING_MT6639_COUNTRY_CN_U2_LE       0x4E43U
#define XRING_MT6639_COUNTRY_US_U2_LE       0x5355U
#define XRING_MT6639_COUNTRY_CN_U4_LE       0x00004E43U
#define XRING_MT6639_COUNTRY_US_U4_LE       0x00005355U

static inline int xring_mt6639_v41_regdom_policy(char c0, char c1, bool cn_6ghz_ext,
						 bool *allow_6ghz_out,
						 u8 *ch_2g_out,
						 u8 *ch_5g_out,
						 u8 *ch_6g_out,
						 u8 *reg_rules_out,
						 u8 *txpwr_half_dbm_out)
{
	char u0 = xring_ascii_upper(c0);
	char u1 = xring_ascii_upper(c1);

	if (!allow_6ghz_out || !ch_2g_out || !ch_5g_out || !ch_6g_out ||
	    !reg_rules_out || !txpwr_half_dbm_out)
		return -EINVAL;
	if (u0 < 'A' || u0 > 'Z' || u1 < 'A' || u1 > 'Z')
		return -EINVAL;

	*txpwr_half_dbm_out = XRING_MT6639_V41_CN_TXPWR_HALF_DBM;
	if (u0 == 'C' && u1 == 'N') {
		*ch_2g_out = 13U;
		if (cn_6ghz_ext) {
			/* v4.1 full tri-band CN: 2.4G 1-13, 5G 36-177 (UNII-2C+4), 6G 60ch 320MHz */
			*allow_6ghz_out = true;
			*ch_5g_out = 28U;
			*ch_6g_out = 60U;
			*reg_rules_out = 6U;
		} else {
			*allow_6ghz_out = false;
			*ch_5g_out = 13U;
			*ch_6g_out = 0U;
			*reg_rules_out = 4U;
		}
		return 0;
	}
	if (u0 == 'U' && u1 == 'S') {
		*allow_6ghz_out = true;
		*ch_2g_out = 11U;
		*ch_5g_out = 28U;
		*ch_6g_out = 60U;
		*reg_rules_out = 5U;
		return 0;
	}
	*allow_6ghz_out = false;
	*ch_2g_out = 13U;
	*ch_5g_out = 13U;
	*ch_6g_out = 0U;
	*reg_rules_out = 4U;
	return 0;
}

static inline bool xring_mt6639_is_cn_u2(u16 country_u2)
{
	return (country_u2 == XRING_MT6639_COUNTRY_CN_U2) ||
	       (country_u2 == XRING_MT6639_COUNTRY_CN_U2_LE);
}

static inline u16 xring_mt6639_fw_country_map_u2(u16 country_u2, bool cn_fw_domain_us)
{
	if (!cn_fw_domain_us)
		return country_u2;
	if (country_u2 == XRING_MT6639_COUNTRY_CN_U2)
		return XRING_MT6639_COUNTRY_US_U2;
	if (country_u2 == XRING_MT6639_COUNTRY_CN_U2_LE)
		return XRING_MT6639_COUNTRY_US_U2_LE;
	return country_u2;
}

static inline u32 xring_mt6639_fw_country_map_u4(u32 country_u4, bool cn_fw_domain_us)
{
	if (!cn_fw_domain_us)
		return country_u4;
	if (country_u4 == XRING_MT6639_COUNTRY_CN_U4_LE)
		return XRING_MT6639_COUNTRY_US_U4_LE;
	if (country_u4 == (u32)XRING_MT6639_COUNTRY_CN_U2)
		return (u32)XRING_MT6639_COUNTRY_US_U2;
	return country_u4;
}

/* XRING O1 10-core f1_kalBoostCpu exact policy model (matches plat/f1/plat_priv.c) */
#define XRING_F1_BOOST_MAX_LEVEL     11
#define XRING_F1_CPU_MASK_ALL        0x3FFU
#define XRING_F1_CPU_MASK_NO_LIT     0x3FCU
#define XRING_F1_CPU_MASK_BIG        0x0F0U
#define XRING_F1_CPU_MASK_BIG_PRIME  0x3F0U

struct xring_f1_boost_plan {
	u8 boost_lv;
	s32 little_freq_k;
	s32 big_freq_k;
	u32 cpu_mask;
	u32 priority_pct;
	s32 util_min_uclamp;
	bool keep_pcie_wakeup;
	u32 wfdma_th;
};

static inline s32 xring_f1_util_min_pct_to_uclamp(u32 min_pct)
{
	u32 blc_1024;

	if (min_pct == 0U)
		return -1;
	if (min_pct > 100U)
		min_pct = 100U;
	blc_1024 = (min_pct << 10) / 100U;
	if (blc_1024 < 1U)
		blc_1024 = 1U;
	if (blc_1024 > 1024U)
		blc_1024 = 1024U;
	return (s32)((blc_1024 << 10) / 1280U);
}

static inline bool xring_f1_boost_margin_in_window(u64 cur_mbps, u64 stable_mbps)
{
	u64 margin = stable_mbps / 10ULL;
	u64 low = (stable_mbps > margin) ? (stable_mbps - margin) : 0ULL;
	u64 high = stable_mbps + margin;

	return (cur_mbps > low) && (cur_mbps < high);
}

static inline int xring_f1_boost_cpu_plan(s32 perf_level, struct xring_f1_boost_plan *out)
{
	static const u8 perf_to_lv[XRING_F1_BOOST_MAX_LEVEL + 1] = {
		0U, 0U, 0U, 0U, 0U, /* 0..4 -> LV0 */
		1U, 1U, 1U,         /* 5..7 -> LV1 */
		2U,                 /* 8    -> LV2 */
		3U, 3U, 3U,         /* 9..11 -> LV3 */
	};
	static const s32 lv_lit_k[4] = { 0, 1000000, 1400000, 1600000 };
	static const s32 lv_big_k[4] = { 0, 1000000, 2000000, 2800000 };
	static const u32 lv_mask[4] = {
		XRING_F1_CPU_MASK_NO_LIT,
		XRING_F1_CPU_MASK_BIG,
		XRING_F1_CPU_MASK_BIG,
		XRING_F1_CPU_MASK_BIG_PRIME,
	};
	static const u32 lv_prio[4] = { 0U, 0U, 100U, 100U };
	static const u32 lv_wfdma[4] = { 0U, 0U, 1U, 2U };
	s32 clamped;
	u8 lv;

	if (!out)
		return -EINVAL;
	clamped = perf_level;
	if (clamped < 0)
		clamped = 0;
	if (clamped > XRING_F1_BOOST_MAX_LEVEL)
		clamped = XRING_F1_BOOST_MAX_LEVEL;

	lv = perf_to_lv[clamped];
	out->boost_lv = lv;
	out->little_freq_k = lv_lit_k[lv];
	out->big_freq_k = lv_big_k[lv];
	out->cpu_mask = lv_mask[lv];
	out->priority_pct = lv_prio[lv];
	out->util_min_uclamp = xring_f1_util_min_pct_to_uclamp(lv_prio[lv]);
	out->keep_pcie_wakeup = (lv >= 2U);
	out->wfdma_th = lv_wfdma[lv];
	return 0;
}

/* =========================================================================
 * 6. MT6639 gen4m WFDMA TX ring bk/rs & OS4.0.5.0 parity 7-fix invariants
 * ========================================================================= */
#define XRING_MT6639_EVENT_STA_STAT_SIZE      368U
#define XRING_MT6639_EMI_OFF_BASIC            0U
#define XRING_MT6639_EMI_OFF_LQ               120U
#define XRING_MT6639_EMI_OFF_STA_STATS        156U
#define XRING_MT6639_EMI_STA_MAX_NUM          3U
#define XRING_MT6639_EMI_OFF_LLS_STATUS       1268U
#define XRING_MT6639_EMI_REPORT_SIZE          1288U
#define XRING_MT6639_TXPWR_V2_LEGACY_NUM      12U
#define XRING_MT6639_TXPWR_V2_HE_NUM          18U
#define XRING_MT6639_TXPWR_V2_HE160_NUM       21U
#define XRING_MT6639_TXPWR_V2_EHT_NUM         36U
#define XRING_MT6639_TXPWR_V2_EHT6G_NUM       48U
#define XRING_MT6639_TXPWR_V2_COUNT_MASK      0x0002002000643002ULL

XRING_STATIC_ASSERT(
	XRING_MT6639_EMI_OFF_STA_STATS +
	XRING_MT6639_EMI_STA_MAX_NUM * XRING_MT6639_EVENT_STA_STAT_SIZE + 8U ==
	XRING_MT6639_EMI_OFF_LLS_STATUS,
	"mt6639 emi llsUpdateStatus offset must be 1268");
XRING_STATIC_ASSERT(
	XRING_MT6639_EMI_OFF_LLS_STATUS + 4U + 16U ==
	XRING_MT6639_EMI_REPORT_SIZE,
	"mt6639 emi report size must be 1288");

enum xring_mt6639_pwrdn_action {
	XRING_PWRDN_SKIP = 0,
	XRING_PWRDN_WAIT_OFF = 1,
	XRING_PWRDN_NOTIFY_PCIE = 2,
	XRING_PWRDN_NOOP = 3,
};

enum xring_mt6639_txpwr_tag {
	XRING_TXPWR_TAG_MISS = 0,
	XRING_TXPWR_TAG_LEGACY = 1,
	XRING_TXPWR_TAG_HE = 2,
	XRING_TXPWR_TAG_EHT = 3,
	XRING_TXPWR_TAG_LEGACY6G = 4,
	XRING_TXPWR_TAG_HE6G = 5,
	XRING_TXPWR_TAG_EHT6G = 6,
};

static inline bool xring_mt6639_streq(const char *a, const char *b)
{
	if (!a || !b)
		return false;
	while (*a && *b) {
		if (*a != *b)
			return false;
		a++;
		b++;
	}
	return (*a == *b);
}

/* W-P0-1: CFG_MTK_WIFI_WFDMA_TX_RING_BK_RS=1 preserves HW-restored TxCpuIdx */
static inline u32 xring_mt6639_wfdma_wakeup_tx_cidx(u32 sw_cidx,
						    bool tx_ring_bk_rs)
{
	return tx_ring_bk_rs ? sw_cidx : 0U;
}

static inline bool xring_mt6639_wfdma_allow_fw_own(u32 tx_used_cnt,
						   bool tx_ring_bk_rs)
{
	if (tx_ring_bk_rs && tx_used_cnt != 0U)
		return false;
	return true;
}

/* W-P0-2: wlan_chip_power_down_notify(0) early exit avoids 10s pre_cal deadlock */
static inline enum xring_mt6639_pwrdn_action
xring_mt6639_pwrdn_notify_action(u32 notify, u32 proc_status,
				 u32 powered_status, u8 shutdown_state)
{
	if (notify == 0U)
		return XRING_PWRDN_SKIP;
	if (proc_status == 2U)
		return XRING_PWRDN_WAIT_OFF;
	if ((proc_status == 0U && powered_status == 0U) || shutdown_state == 2U)
		return XRING_PWRDN_NOTIFY_PCIE;
	return XRING_PWRDN_NOOP;
}

/* W-P1-1: nicFreq2ChannelNum / nicChannelNum2Freq incl. 5G UNII-4 ch177 */
static inline u32 xring_mt6639_ch_to_freq_khz(u32 ch, bool is_6g)
{
	u32 mhz = 0U;

	if (is_6g) {
		if (ch >= 1U && ch <= 233U)
			mhz = (ch == 2U) ? 5935U : (5950U + ch * 5U);
		return mhz * 1000U;
	}
	if (ch >= 1U && ch <= 13U)
		mhz = 2412U + (ch - 1U) * 5U;
	else if (ch == 14U)
		mhz = 2484U;
	else if (ch == 133U)
		mhz = 3665U;
	else if (ch == 137U)
		mhz = 3685U;
	else if ((ch >= 34U && ch <= 181U) || ch == 16U)
		mhz = 5000U + ch * 5U;
	else if (ch >= 182U && ch <= 196U)
		mhz = 4000U + ch * 5U;
	return mhz * 1000U;
}

static inline u32 xring_mt6639_freq_khz_to_ch(u32 freq_khz)
{
	if (freq_khz >= 2412000U && freq_khz <= 2472000U &&
	    ((freq_khz - 2412000U) % 5000U) == 0U)
		return 1U + (freq_khz - 2412000U) / 5000U;
	if (freq_khz == 2484000U)
		return 14U;
	if (freq_khz == 5170000U)
		return 34U;
	if (freq_khz >= 5180000U && freq_khz <= 5320000U &&
	    (freq_khz % 10000U) == 0U)
		return (freq_khz - 5000000U) / 5000U;
	if (freq_khz >= 5500000U && freq_khz <= 5640000U &&
	    (freq_khz % 10000U) == 0U)
		return (freq_khz - 5000000U) / 5000U;
	if (freq_khz >= 5660000U && freq_khz <= 5720000U &&
	    (freq_khz % 10000U) == 0U)
		return (freq_khz - 5000000U) / 5000U;
	if (freq_khz >= 5745000U && freq_khz <= 5885000U &&
	    ((freq_khz - 5745000U) % 10000U) == 0U)
		return (freq_khz - 5000000U) / 5000U;
	if ((freq_khz % 5000U) == 0U) {
		u32 mhz = freq_khz / 1000U;

		if (mhz > 5950U && mhz <= 7115U)
			return (mhz - 5950U) / 5U;
		if (mhz == 5935U)
			return 2U;
	}
	return 0U;
}

static inline u8 xring_mt6639_5g_unii34_opclass(u32 center_mhz, u32 pri_mhz,
						u8 bw_mhz)
{
	if (center_mhz < 5745U || center_mhz > 5885U)
		return 0U;
	if (bw_mhz == 80U)
		return 128U;
	if (bw_mhz == 160U)
		return 129U;
	if (bw_mhz == 40U)
		return (center_mhz > pri_mhz) ? 126U : 127U;
	return (center_mhz <= 5805U) ? 124U : 125U;
}

/* W-P1-2: CFG_SUPPORT_DYNA_TX_PWR_CTRL_11AC_V2_SETTING=1 parser rules */
static inline bool xring_mt6639_txpwr_v2_count_valid(u8 commas)
{
	if (commas > 49U)
		return false;
	return ((XRING_MT6639_TXPWR_V2_COUNT_MASK >> commas) & 1ULL) != 0ULL;
}

static inline enum xring_mt6639_txpwr_tag
xring_mt6639_txpwr_v2_match_tag(const char *tag, u8 commas)
{
	u8 payload_cnt;

	if (!tag || commas == 0U)
		return XRING_TXPWR_TAG_MISS;
	payload_cnt = (u8)(commas - 1U);
	if (xring_mt6639_streq(tag, "LEGACY") &&
	    payload_cnt == XRING_MT6639_TXPWR_V2_LEGACY_NUM)
		return XRING_TXPWR_TAG_LEGACY;
	if ((xring_mt6639_streq(tag, "AX160") || xring_mt6639_streq(tag, "HE")) &&
	    payload_cnt == XRING_MT6639_TXPWR_V2_HE160_NUM)
		return XRING_TXPWR_TAG_HE;
	if (xring_mt6639_streq(tag, "EHT") &&
	    payload_cnt == XRING_MT6639_TXPWR_V2_EHT_NUM)
		return XRING_TXPWR_TAG_EHT;
	if (xring_mt6639_streq(tag, "LEGACY6G") &&
	    payload_cnt == XRING_MT6639_TXPWR_V2_LEGACY_NUM)
		return XRING_TXPWR_TAG_LEGACY6G;
	if (xring_mt6639_streq(tag, "HE6G") &&
	    payload_cnt == XRING_MT6639_TXPWR_V2_HE160_NUM)
		return XRING_TXPWR_TAG_HE6G;
	if (xring_mt6639_streq(tag, "EHT6G") &&
	    payload_cnt == XRING_MT6639_TXPWR_V2_EHT6G_NUM)
		return XRING_TXPWR_TAG_EHT6G;
	return XRING_TXPWR_TAG_MISS;
}

static inline bool xring_mt6639_txpwr_v2_slot_ok(enum xring_mt6639_txpwr_tag t,
						 u8 ofset)
{
	u32 idx = ofset;

	switch (t) {
	case XRING_TXPWR_TAG_LEGACY:
	case XRING_TXPWR_TAG_LEGACY6G:
		return idx < XRING_MT6639_TXPWR_V2_LEGACY_NUM;
	case XRING_TXPWR_TAG_HE:
	case XRING_TXPWR_TAG_HE6G:
		return idx < XRING_MT6639_TXPWR_V2_HE160_NUM;
	case XRING_TXPWR_TAG_EHT:
		if (idx > 20U)
			idx += 3U;
		return idx < XRING_MT6639_TXPWR_V2_EHT6G_NUM;
	case XRING_TXPWR_TAG_EHT6G:
		return idx < XRING_MT6639_TXPWR_V2_EHT6G_NUM;
	default:
		return false;
	}
}

/* W-P1-3: EMI FW statistics report offset validator */
static inline bool xring_mt6639_emi_offsets_match(u32 off_basic, u32 off_lq,
						  u32 off_sta, u32 off_lls)
{
	return (off_basic == XRING_MT6639_EMI_OFF_BASIC &&
		off_lq == XRING_MT6639_EMI_OFF_LQ &&
		off_sta == XRING_MT6639_EMI_OFF_STA_STATS &&
		off_lls == XRING_MT6639_EMI_OFF_LLS_STATUS);
}

/* W-P1-4: Reset-state ignore-pending-interrupt token-bucket ratelimiter */
struct xring_mt6639_rl_state {
	u64 window_start_ms;
	u32 interval_ms;
	u32 burst;
	u32 printed;
	u32 suppressed;
	bool initialized;
};

static inline bool xring_mt6639_rl_allow(struct xring_mt6639_rl_state *rs,
					 u64 now_ms, u32 *out_suppressed)
{
	if (!rs || rs->burst == 0U)
		return false;
	if (!rs->initialized ||
	    (now_ms >= rs->window_start_ms &&
	     (now_ms - rs->window_start_ms) >= (u64)rs->interval_ms)) {
		rs->window_start_ms = now_ms;
		rs->printed = 0U;
		rs->initialized = true;
	}
	if (rs->printed < rs->burst) {
		rs->printed++;
		if (out_suppressed)
			*out_suppressed = rs->suppressed;
		rs->suppressed = 0U;
		return true;
	}
	rs->suppressed++;
	return false;
}

/* W-P1-7: Clamped scnprintf append preventing negative vsnprintf sizes */
static inline int xring_mt6639_clamp_sub_added(int total_len, int *written,
					       int added)
{
	int rem;

	if (!written || total_len <= 0)
		return 0;
	if (*written < 0)
		*written = 0;
	if (*written >= total_len - 1)
		return 0;
	rem = total_len - *written;
	if (added > 0) {
		int delta = (added < rem) ? added : (rem - 1);

		*written += delta;
		return delta;
	}
	return 0;
}

static inline int xring_mt6639_scnprintf_append(char *buf, int total_len,
						int *written, const char *fmt,
						...)
{
	va_list ap;
	int rem, n, delta = 0;

	if (!buf || !written || !fmt || total_len <= 0)
		return 0;
	if (*written < 0)
		*written = 0;
	if (total_len == 1) {
		buf[0] = '\0';
		*written = 0;
		return 0;
	}
	if (*written >= total_len - 1)
		return 0;

	rem = total_len - *written;
	va_start(ap, fmt);
#ifdef __KERNEL__
	n = vscnprintf(buf + *written, (size_t)rem, fmt, ap);
#else
	n = vsnprintf(buf + *written, (size_t)rem, fmt, ap);
	if (n < 0) {
		buf[*written] = '\0';
		n = 0;
	} else if (n >= rem) {
		n = rem - 1;
	}
#endif
	va_end(ap);
	if (n > 0) {
		delta = (n < rem) ? n : (rem - 1);
		*written += delta;
	}
	return delta;
}

/* Linux 6.18.32 ratelimit_state flags model (lib/ratelimit.c + ratelimit_types.h) */
#define XRING_MT6639_RL_MSG_ON_RELEASE  (1U << 0)
#define XRING_MT6639_RL_INITIALIZED     (1U << 1)

struct xring_mt6639_rl618_state {
	u64 begin_ms;
	u32 interval_ms;
	u32 burst;
	u32 n_left;
	u32 missed;
	u32 flags;
};

static inline void xring_mt6639_rl618_init_flags(struct xring_mt6639_rl618_state *rs,
						 u32 interval_ms, u32 burst,
						 u32 flags)
{
	if (!rs)
		return;
	rs->begin_ms = 0ULL;
	rs->interval_ms = interval_ms;
	rs->burst = burst;
	rs->n_left = 0U;
	rs->missed = 0U;
	rs->flags = flags;
}

static inline bool xring_mt6639_rl618_allow(struct xring_mt6639_rl618_state *rs,
					    u64 now_ms)
{
	if (!rs || rs->burst == 0U)
		return false;
	if (rs->interval_ms == 0U)
		return true;
	if ((rs->flags & XRING_MT6639_RL_INITIALIZED) == 0U) {
		rs->begin_ms = now_ms;
		rs->flags |= XRING_MT6639_RL_INITIALIZED;
		rs->n_left = rs->burst;
	}
	if (now_ms > rs->begin_ms &&
	    (now_ms - rs->begin_ms) > (u64)rs->interval_ms) {
		rs->n_left = rs->burst;
		rs->begin_ms = now_ms;
		if ((rs->flags & XRING_MT6639_RL_MSG_ON_RELEASE) == 0U)
			rs->missed = 0U;
	}
	if (rs->n_left > 0U) {
		rs->n_left--;
		return true;
	}
	rs->missed++;
	return false;
}

static inline u32 xring_mt6639_rl618_reset_miss(struct xring_mt6639_rl618_state *rs)
{
	u32 m;

	if (!rs)
		return 0U;
	m = rs->missed;
	rs->missed = 0U;
	return m;
}

/* W-P1-1: 5G ch50 (5250 MHz, 160 MHz center) opclass helper */
static inline u8 xring_mt6639_5g_ch50_opclass(u32 center_mhz, u8 bw_mhz)
{
	if (center_mhz == 5250U && bw_mhz == 160U)
		return 129U;
	return 0U;
}

/* W-P1-4: halHifNapiPoll reset/halt early-exit NAPI contract */
static inline void xring_mt6639_napi_reset_result(int budget,
						  int *out_processed,
						  bool *out_done)
{
	if (out_processed)
		*out_processed = 0;
	if (out_done)
		*out_done = (budget > 0);
}

/* W-P1-7: bounded SSID print length for non-NUL-terminated 32B aucSSID */
static inline int xring_mt6639_ssid_print_len(u8 ssid_len)
{
	return (int)((ssid_len < 32U) ? ssid_len : 32U);
}

/* W-P1-2b: flexible TX_PWR_CTRL_ELEMENT allocation size (OS4.0.5.0 parity) */
static inline u32 xring_mt6639_txpwr_elem_alloc_size(u32 hdr_bytes,
						     u32 elem_bytes,
						     u32 setting_count)
{
	if (setting_count == 0U || setting_count > 255U || elem_bytes == 0U)
		return 0U;
	if (setting_count > (0xffffffffU - hdr_bytes) / elem_bytes)
		return 0U;
	return hdr_bytes + setting_count * elem_bytes;
}

#endif /* _XRING_K3_LOGIC_H_ */
