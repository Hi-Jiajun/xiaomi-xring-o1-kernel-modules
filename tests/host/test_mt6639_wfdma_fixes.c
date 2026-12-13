/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Standalone Tri-Mode Host Regression Suite (Normal / ASan+UBSan+LSan / TSan)
 * for MT6639 gen4m 7-fix WFDMA & OS4.0.5.0 parity batch.
 *
 * Optionally accepts `--txpwr-cfg <path>` to replay a real txpowerctrl.cfg file
 * through the exact 11AC_V2=1 segment-counting, tag-matching, number-parsing,
 * and bounds-checked write logic.
 */
#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xring_k3_logic.h"

typedef int8_t s8;

static int g_pass = 0;
static int g_fail = 0;

#define EXPECT(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg)); \
		g_fail++; \
	} \
} while (0)

static int count_open_fds(void)
{
	DIR *d = opendir("/proc/self/fd");
	struct dirent *ent;
	int cnt = 0;

	if (!d)
		return -1;
	while ((ent = readdir(d)) != NULL) {
		if (ent->d_name[0] == '.')
			continue;
		cnt++;
	}
	closedir(d);
	return cnt;
}

/* Faithful host model of txPwrParseNumber + txPwrCtrlStringToStruct checks */
struct mock_txpwr_setting {
	u8 op_legacy[12];
	s8 pwr_legacy[12];
	u8 op_he[21];
	s8 pwr_he[21];
	u8 op_eht[48];
	s8 pwr_eht[48];
	u8 op_legacy6g[12];
	s8 pwr_legacy6g[12];
	u8 op_he6g[21];
	s8 pwr_he6g[21];
	u8 op_eht6g[48];
	s8 pwr_eht6g[48];
};

static int parse_u8_token(const char *s, size_t len, u8 *out_op, s8 *out_val)
{
	bool neg = false;
	unsigned long v = 0;
	size_t i = 0;

	if (!s || !out_op || !out_val)
		return -1;
	if (len == 0) {
		*out_op = 0;
		*out_val = 0;
		return 0;
	}
	if (s[0] == '-') {
		neg = true;
		i = 1;
		if (i >= len)
			return -1;
	}
	for (; i < len; i++) {
		if (s[i] < '0' || s[i] > '9')
			return -1;
		v = v * 10UL + (unsigned long)(s[i] - '0');
		if (v > 255UL)
			return -1;
	}
	*out_op = neg ? 2U : 1U;
	*out_val = neg ? (s8)(0 - (int)v) : (s8)v;
	return 0;
}

static int parse_txpwr_line(const char *line, u32 *out_segs, u32 *out_parsed_tags,
			    u32 *out_skipped_eht6g_alias)
{
	const char *p = line;
	const char *first_br = strchr(p, '[');
	u32 seg_count = 0, i;
	u32 parsed_tags = 0, skipped_alias = 0;
	const char *q;

	if (!line || !first_br)
		return -1;
	for (q = first_br; *q != '\0'; q++) {
		if (*q == '[')
			seg_count++;
	}
	if (seg_count == 0 || seg_count > 255)
		return -1;

	p = first_br + 1;
	for (i = 0; i < seg_count; i++) {
		const char *end = strchr(p, ']');
		const char *c1, *c2;
		u32 commas = 0;
		char tag[32];
		enum xring_mt6639_txpwr_tag rtag = XRING_TXPWR_TAG_MISS;
		struct mock_txpwr_setting st;

		if (!end)
			return -2;
		for (q = p; q < end; q++) {
			if (*q == ',')
				commas++;
		}
		if (commas > 255 || !xring_mt6639_txpwr_v2_count_valid((u8)commas))
			return -3;

		memset(&st, 0, sizeof(st));
		c1 = memchr(p, ',', (size_t)(end - p));
		if (!c1)
			return -4;

		if (commas == 1U) {
			u8 op = 0;
			s8 val = 0;
			if (parse_u8_token(c1 + 1, (size_t)(end - (c1 + 1)), &op, &val) != 0)
				return -5;
			parsed_tags++;
		} else {
			size_t tlen;
			const char *val_p;
			u32 expected = 0, j;

			c2 = memchr(c1 + 1, ',', (size_t)(end - (c1 + 1)));
			if (!c2)
				return -6;
			tlen = (size_t)(c2 - (c1 + 1));
			if (tlen >= sizeof(tag))
				tlen = sizeof(tag) - 1;
			memcpy(tag, c1 + 1, tlen);
			tag[tlen] = '\0';
			rtag = xring_mt6639_txpwr_v2_match_tag(tag, (u8)commas);
			if (rtag != XRING_TXPWR_TAG_MISS) {
				val_p = c2 + 1;
				switch (rtag) {
				case XRING_TXPWR_TAG_LEGACY:
				case XRING_TXPWR_TAG_LEGACY6G:
					expected = 12U;
					break;
				case XRING_TXPWR_TAG_HE:
				case XRING_TXPWR_TAG_HE6G:
					expected = 21U;
					break;
				case XRING_TXPWR_TAG_EHT:
					expected = 36U;
					break;
				case XRING_TXPWR_TAG_EHT6G:
					expected = 48U;
					break;
				default:
					expected = 0U;
					break;
				}
				for (j = 0; j < expected; j++) {
					const char *sep = (j + 1 == expected)
						? end
						: memchr(val_p, ',', (size_t)(end - val_p));
					u8 op = 0;
					s8 val = 0;

					if (!sep)
						return -7;
					if (parse_u8_token(val_p, (size_t)(sep - val_p),
							   &op, &val) != 0)
						return -8;
					if (!xring_mt6639_txpwr_v2_slot_ok(rtag, (u8)j))
						return -9;
					if (rtag == XRING_TXPWR_TAG_LEGACY) {
						st.op_legacy[j] = op;
						st.pwr_legacy[j] = val;
					} else if (rtag == XRING_TXPWR_TAG_LEGACY6G) {
						st.op_legacy6g[j] = op;
						st.pwr_legacy6g[j] = val;
					} else if (rtag == XRING_TXPWR_TAG_HE) {
						st.op_he[j] = op;
						st.pwr_he[j] = val;
					} else if (rtag == XRING_TXPWR_TAG_HE6G) {
						st.op_he6g[j] = op;
						st.pwr_he6g[j] = val;
					} else if (rtag == XRING_TXPWR_TAG_EHT) {
						u32 dst = (j > 20U) ? (j + 3U) : j;
						st.op_eht[dst] = op;
						st.pwr_eht[dst] = val;
					} else if (rtag == XRING_TXPWR_TAG_EHT6G) {
						st.op_eht6g[j] = op;
						st.pwr_eht6g[j] = val;
					}
					val_p = sep + 1;
				}
				parsed_tags++;
			} else if (commas == 12U || commas == 18U || commas == 21U) {
				val_p = c1 + 1;
				for (j = 0; j < commas; j++) {
					const char *sep = (j + 1 == commas)
						? end
						: memchr(val_p, ',', (size_t)(end - val_p));
					u8 op = 0;
					s8 val = 0;
					if (!sep)
						return -10;
					if (parse_u8_token(val_p, (size_t)(sep - val_p),
							   &op, &val) != 0)
						return -11;
					val_p = sep + 1;
				}
				parsed_tags++;
			} else if (commas == 49U && strcmp(tag, "EHT") == 0) {
				/* Matches stock OS4.0.5.0 behavior: accepted in mask, MISS skipped */
				skipped_alias++;
			}
		}

		if (i + 1 < seg_count) {
			/* Matches our truncated-segment past-NUL guard */
			if (end[1] == '\0')
				return -12;
			p = end + 2;
		} else {
			p = end + 1;
		}
	}

	if (out_segs)
		*out_segs = seg_count;
	if (out_parsed_tags)
		*out_parsed_tags = parsed_tags;
	if (out_skipped_eht6g_alias)
		*out_skipped_eht6g_alias = skipped_alias;
	return 0;
}

/* Faithful host model of mldDump + cnmShowBssInfo + cnmShowStaRec */
static int mock_cnm_show_bss(char *buf, int total_len, int bss_idx)
{
	int w = 0;

	if (!buf || total_len <= 0)
		return 0;
	buf[0] = '\0';
	if (total_len == 1)
		return 0;
	xring_mt6639_scnprintf_append(
		buf, total_len, &w,
		"\tBSS[%d][RF_BAND=2][OMAC=02:00:00:00:00:0%d][LINK_ID=0]:\n",
		bss_idx, bss_idx);
	xring_mt6639_scnprintf_append(
		buf, total_len, &w,
		"\tACTIVE/HW_BAND/OMAC_IDX: 1/0/0\n");
	xring_mt6639_scnprintf_append(
		buf, total_len, &w,
		"\tBMC/OP_MODE/WMM/CONN_STATE/BSSID: 1/0/0/1/02:00:00:00:01:0%d\n",
		bss_idx);
	xring_mt6639_scnprintf_append(
		buf, total_len, &w,
		"\tSSID/QBSS/PHY/PWR_STATE: 12 TEST_WIFI_7G/1/0xff/0\n");
	xring_mt6639_scnprintf_append(
		buf, total_len, &w,
		"\tCHANNEL/WIDTH/S1/S2: 177/3/163/0\n");
	xring_mt6639_scnprintf_append(
		buf, total_len, &w,
		"\tGRP_MLD_ID/OWN_MLD_ID: 0/0\n");
	return w;
}

static int mock_mld_dump(char *buf, int total_len, int num_bss)
{
	int w = 0, i;

	if (!buf || total_len <= 0)
		return 0;
	buf[0] = '\0';
	if (total_len == 1)
		return 0;
	xring_mt6639_scnprintf_append(
		buf, total_len, &w,
		"\nMldLinkMax:2\nStaMldLinkMax:2\nApMldLinkMax:2\nP2pMldLinkMax:1\n"
		"EnableMlo:1\nStaMldEMLCap:0x0\nApMldEMLCap:0x0\nEmlsrLinkWeight:0\n"
		"StaEHT:1\nApEHT:1\nP2pGoEHT:1\nP2pGcEHT:1\nBSS:1,0,0,0\n\n");
	for (i = 0; i < num_bss; i++) {
		xring_mt6639_scnprintf_append(
			buf, total_len, &w,
			"MldBssInfo[%d]:\n"
			"OMAC_ID/GRP_MLD_ID/MAX_SIMU/OWN_EML_CAP/OM_REMAP_ID:0/0/2/0x0/0\n"
			"BSS_BITMAP/OWN_MLD_ADDR:0x01/02:00:00:00:00:00\n{\n",
			i);
		if (w >= 0 && w < total_len - 1) {
			int rem = total_len - w;
			int added = mock_cnm_show_bss(buf + w, rem, i);
			xring_mt6639_clamp_sub_added(total_len, &w, added);
		}
		xring_mt6639_scnprintf_append(buf, total_len, &w, "}\n\n");
	}
	xring_mt6639_scnprintf_append(buf, total_len, &w,
				      "Skip showing MldStaRec ...\n");
	return w;
}

/* 8-thread TSan concurrency stress on ratelimit + atomic suppression counter */
struct tsan_rl_ctx {
	pthread_mutex_t lock;
	struct xring_mt6639_rl_state rs;
	_Atomic uint64_t shared_tick;
	_Atomic uint32_t atomic_sup;
	_Atomic uint64_t total_emitted;
	_Atomic uint64_t total_reported_sup;
};

static void *tsan_rl_worker(void *arg)
{
	struct tsan_rl_ctx *ctx = (struct tsan_rl_ctx *)arg;
	uint32_t i;

	for (i = 0; i < 4000U; i++) {
		bool allowed;
		uint64_t seq;
		u64 now_ms;

		pthread_mutex_lock(&ctx->lock);
		seq = atomic_fetch_add_explicit(&ctx->shared_tick, 1ULL,
						memory_order_relaxed);
		now_ms = (seq * 3000ULL) / 32000ULL;
		allowed = xring_mt6639_rl_allow(&ctx->rs, now_ms, NULL);
		pthread_mutex_unlock(&ctx->lock);
		if (allowed) {
			uint32_t s = atomic_exchange_explicit(&ctx->atomic_sup, 0U,
							      memory_order_acq_rel);
			atomic_fetch_add_explicit(&ctx->total_emitted, 1ULL,
						  memory_order_relaxed);
			atomic_fetch_add_explicit(&ctx->total_reported_sup, (uint64_t)s,
						  memory_order_relaxed);
		} else {
			atomic_fetch_add_explicit(&ctx->atomic_sup, 1ULL,
						  memory_order_relaxed);
		}
	}
	return NULL;
}

static void test_txpwr_builtin_and_file(const char *cfg_path)
{
	u32 segs = 0, parsed = 0, skipped = 0;

	/* Default _SAR_PwrLevel with 12 commas (CFG_SUPPORT_DYNA_TX_PWR_CTRL_11AC_V2_SETTING=1) */
	EXPECT(parse_txpwr_line("_SAR_PwrLevel;1;2;1;[2G4,,,,,,,,,,,,][5G,,,,,,,,,,,,]",
				&segs, &parsed, &skipped) == 0 &&
	       segs == 2U && parsed == 2U,
	       "default 12-comma _SAR_PwrLevel parses cleanly");
	/* Real OS4 2G4,LEGACY segment with 4 trailing empty fields (13 commas total) */
	EXPECT(parse_txpwr_line("DSI-0;1;2;1;[2G4,LEGACY,24,24,24,24,24,24,22,22,,,,]",
				&segs, &parsed, &skipped) == 0 &&
	       segs == 1U && parsed == 1U,
	       "OS4 2G4,LEGACY 13-comma segment parses cleanly");
	/* Negative values and stray '-' rejection */
	EXPECT(parse_txpwr_line("T;1;2;1;[2G4,-6]", &segs, &parsed, &skipped) == 0,
	       "all-rate negative value accepted");
	EXPECT(parse_txpwr_line("T;1;2;1;[2G4,-]", &segs, &parsed, &skipped) != 0,
	       "stray minus rejected");
	/* Old 9-comma legacy format rejected under 11AC_V2=1 */
	EXPECT(parse_txpwr_line("OLD;1;2;1;[2G4,LEGACY,24,24,24,24,24,24,22,22,]",
				&segs, &parsed, &skipped) == -3,
	       "old 9-value LEGACY rejected under 11AC_V2=1");
	/* Malformed embedded '[' in channel name causing end[1] == NUL must fail without OOB read */
	EXPECT(parse_txpwr_line("BAD;1;2;1;[[2G4,1]", &segs, &parsed, &skipped) == -12,
	       "truncated segment past-NUL guard rejects embedded '['");
	EXPECT(parse_txpwr_line("BAD;1;2;1;[2G4,1", &segs, &parsed, &skipped) == -2,
	       "missing ']' rejected");

	if (cfg_path && cfg_path[0] != '\0') {
		FILE *fp = fopen(cfg_path, "r");
		char buf[16384];
		u32 lines_ok = 0, total_segs = 0, total_tags = 0, total_alias = 0;

		EXPECT(fp != NULL, "open real txpowerctrl.cfg");
		if (fp) {
			while (fgets(buf, (int)sizeof(buf), fp) != NULL) {
				size_t len = strlen(buf);
				int rc;

				while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
					buf[--len] = '\0';
				if (len == 0 || buf[0] == '#')
					continue;
				segs = parsed = skipped = 0;
				rc = parse_txpwr_line(buf, &segs, &parsed, &skipped);
				EXPECT(rc == 0, "real txpowerctrl.cfg DSI line parses with rc==0");
				if (rc == 0) {
					lines_ok++;
					total_segs += segs;
					total_tags += parsed;
					total_alias += skipped;
				}
			}
			fclose(fp);
		}
		EXPECT(lines_ok == 9U && total_segs == 243U &&
		       total_tags == 207U && total_alias == 36U,
		       "real OS4 txpowerctrl.cfg 9 DSI lines x 27 segs = 243 segs (0 errors)");
	}
}

static void test_mld_dump_boundaries(void)
{
	static const int lens[] = { -16, -1, 0, 1, 2, 3, 64, 255, 511, 512, 524, 1024, 4096 };
	size_t k;

	for (k = 0; k < sizeof(lens) / sizeof(lens[0]); k++) {
		int cap = lens[k];
		size_t alloc_sz = (cap > 0) ? ((size_t)cap + 16U) : 16U;
		char *mem = (char *)malloc(alloc_sz);
		int ret;

		EXPECT(mem != NULL, "alloc mld buffer");
		if (!mem)
			continue;
		memset(mem, 0xCC, alloc_sz);
		ret = mock_mld_dump(mem, cap, 2);
		if (cap <= 0) {
			EXPECT(ret == 0 && (unsigned char)mem[0] == 0xCCU,
			       "mldDump <=0 cap returns 0 without writing");
		} else {
			size_t t;
			bool canary_ok = true;

			for (t = (size_t)cap; t < alloc_sz; t++) {
				if ((unsigned char)mem[t] != 0xCCU)
					canary_ok = false;
			}
			EXPECT(ret >= 0 && ret < cap && mem[ret] == '\0' && canary_ok,
			       "mldDump strictly returns [0, cap-1], NUL-terminated, zero overflow");
			if (cap == 512)
				EXPECT(ret == 511, "512B show-mld 255 fills 511 bytes cleanly without WARN");
		}
		free(mem);
	}
}

static void test_tsan_ratelimit(void)
{
	struct tsan_rl_ctx ctx;
	pthread_t tids[8];
	int i;
	uint64_t accounted, rem;

	memset(&ctx, 0, sizeof(ctx));
	pthread_mutex_init(&ctx.lock, NULL);
	ctx.rs.interval_ms = 1000U;
	ctx.rs.burst = 2U;
	atomic_init(&ctx.atomic_sup, 0U);
	atomic_init(&ctx.total_emitted, 0ULL);
	atomic_init(&ctx.total_reported_sup, 0ULL);

	for (i = 0; i < 8; i++)
		EXPECT(pthread_create(&tids[i], NULL, tsan_rl_worker, &ctx) == 0,
		       "spawn tsan ratelimit worker");
	for (i = 0; i < 8; i++)
		pthread_join(tids[i], NULL);
	pthread_mutex_destroy(&ctx.lock);

	rem = (uint64_t)atomic_load(&ctx.atomic_sup);
	accounted = atomic_load(&ctx.total_emitted) +
		    atomic_load(&ctx.total_reported_sup) + rem;
	EXPECT(accounted == 32000ULL && atomic_load(&ctx.total_emitted) <= 64ULL,
	       "8-thread TSan ratelimit exact conservation (32000 events) & bounded log lines");

	/* Backward/stale timestamp must not spuriously reset the active burst window */
	{
		struct xring_mt6639_rl_state st = { 0U, 1000U, 2U, 0U, 0U, false };
		u32 sup = 0U;

		EXPECT(xring_mt6639_rl_allow(&st, 2000ULL, &sup) &&
		       xring_mt6639_rl_allow(&st, 2100ULL, &sup) &&
		       !xring_mt6639_rl_allow(&st, 1500ULL, &sup) &&
		       st.suppressed == 1U,
		       "stale timestamp earlier than window_start does not reset burst");
	}

	/* Linux 6.18.32 ___ratelimit BIT(1) RATELIMIT_INITIALIZED 614,008-event storm test */
	{
		struct xring_mt6639_rl618_state good_rs, broken_rs;
		uint32_t k, emitted = 0U, broken_emitted = 0U;
		uint64_t reported_sup = 0ULL, tail_sup = 0ULL;

		xring_mt6639_rl618_init_flags(&good_rs, 1000U, 2U,
					      XRING_MT6639_RL_MSG_ON_RELEASE);
		xring_mt6639_rl618_init_flags(&broken_rs, 1000U, 2U, 0U);
		for (k = 0U; k < 614008U; k++) {
			u64 now_ms = ((u64)k * 3480ULL) / 614008ULL;

			if (xring_mt6639_rl618_allow(&good_rs, now_ms)) {
				emitted++;
				reported_sup += xring_mt6639_rl618_reset_miss(&good_rs);
			}
			/* Negative control: per-call ratelimit_set_flags wipes BIT(1) */
			broken_rs.flags = XRING_MT6639_RL_MSG_ON_RELEASE;
			if (xring_mt6639_rl618_allow(&broken_rs, now_ms))
				broken_emitted++;
		}
		tail_sup = xring_mt6639_rl618_reset_miss(&good_rs);
		EXPECT(emitted == 8U &&
		       (uint64_t)emitted + reported_sup + tail_sup == 614008ULL &&
		       good_rs.missed == 0U &&
		       (good_rs.flags & XRING_MT6639_RL_INITIALIZED) != 0U,
		       "6.18.32 static init flags throttles 614008 storm to 8 lines with exact conservation");
		EXPECT(broken_emitted == 614008U && broken_rs.missed == 0U,
		       "negative control reproduces 614008/614008 unthrottled bug when flags overwritten");
	}
}

static void test_review_edge_regressions(void)
{
	/* 1. W-P1-2 EHT u8 wrap-around guard (252..255 must all be rejected) */
	EXPECT(!xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 252U) &&
	       !xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 253U) &&
	       !xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 254U) &&
	       !xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 255U) &&
	       xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 35U),
	       "EHT slot check rejects u8 wrap 253..255 while accepting max valid 35->38");

	/* 2. W-P1-7 non-NUL-terminated 32-byte aucSSID precision clamp */
	{
		struct {
			char ssid[32];
			char bssid_canary[8];
		} bss;
		char out[128];
		int w = 0;

		memset(bss.ssid, 'A', sizeof(bss.ssid));
		memcpy(bss.bssid_canary, "SECRET!\0", 8);
		memset(out, 0, sizeof(out));
		xring_mt6639_scnprintf_append(
			out, (int)sizeof(out), &w, "\tSSID: %d %.*s/1\n",
			32, xring_mt6639_ssid_print_len(32U), bss.ssid);
		EXPECT(strstr(out, "SECRET") == NULL &&
		       w == (int)strlen(out) &&
		       strstr(out, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA/1") != NULL,
		       "32B non-NUL SSID does not over-read adjacent BSSID bytes");
		EXPECT(xring_mt6639_ssid_print_len(200U) == 32,
		       "corrupt ucSSIDLen>32 clamped to ELEM_MAX_LEN_SSID (32)");
	}

	/* 3. W-P1-7 priv_driver_dump_eml small-buffer clamping */
	{
		static const int caps[] = { -4, 0, 1, 2, 16, 64, 512 };
		size_t k;

		for (k = 0; k < sizeof(caps) / sizeof(caps[0]); k++) {
			int cap = caps[k];
			size_t sz = (cap > 0) ? ((size_t)cap + 8U) : 8U;
			char *buf = (char *)malloc(sz);
			int w = 0, link;

			EXPECT(buf != NULL, "alloc eml buf");
			if (!buf)
				continue;
			memset(buf, 0x5A, sz);
			if (cap > 0) {
				buf[0] = '\0';
				if (cap > 1) {
					xring_mt6639_scnprintf_append(buf, cap, &w, "%s", "\n\nEML Info:\n");
					xring_mt6639_scnprintf_append(buf, cap, &w, "Transition Timeout(ms)\t= %d\n", 100);
					xring_mt6639_scnprintf_append(buf, cap, &w, "MLD STAREC Index\t= %d\n", 1);
					xring_mt6639_scnprintf_append(buf, cap, &w, "EMLSR bitmap\t\t= 0x%x\n", 3);
					for (link = 0; link < 3; link++)
						xring_mt6639_scnprintf_append(buf, cap, &w, "LinkId to Band[%d/%d]\n", link, link);
				}
				EXPECT(w >= 0 && w < cap && buf[w] == '\0' &&
				       (unsigned char)buf[cap] == 0x5AU,
				       "priv_driver_dump_eml clamped & canary intact");
			} else {
				EXPECT((unsigned char)buf[0] == 0x5AU,
				       "priv_driver_dump_eml <=0 cap untouched");
			}
			free(buf);
		}
	}

	/* 4. W-P1-4 NAPI reset early-exit contract (work_done < budget) */
	{
		int p0 = -1, p1 = -1, p64 = -1;
		bool d0 = true, d1 = false, d64 = false;

		xring_mt6639_napi_reset_result(0, &p0, &d0);
		xring_mt6639_napi_reset_result(1, &p1, &d1);
		xring_mt6639_napi_reset_result(64, &p64, &d64);
		EXPECT(p0 == 0 && !d0 && p1 == 0 && d1 && p64 == 0 && d64,
		       "halHifNapiPoll reset returns processed=0 and done=(budget>0)");
	}

	/* 5. W-P1-1 5G ch50 (5250 MHz, 160 MHz center) opclass */
	EXPECT(xring_mt6639_5g_ch50_opclass(5250U, 160U) == 129U &&
	       xring_mt6639_5g_ch50_opclass(5250U, 80U) == 0U &&
	       xring_mt6639_5g_ch50_opclass(5250U, 20U) == 0U,
	       "5G ch50 5250MHz returns opclass 129 only for 160MHz");
}

int main(int argc, char **argv)
{
	const char *cfg_path = NULL;
	int fd_before, fd_after, i;

	for (i = 1; i + 1 < argc; i++) {
		if (strcmp(argv[i], "--txpwr-cfg") == 0)
			cfg_path = argv[i + 1];
	}

	fd_before = count_open_fds();

	/* Core W-P0-1 / W-P0-2 / W-P1-1 / W-P1-3 quick sanity */
	EXPECT(xring_mt6639_wfdma_wakeup_tx_cidx(0x9eU, true) == 0x9eU,
	       "W-P0-1 TxCpuIdx preserved");
	EXPECT(!xring_mt6639_wfdma_allow_fw_own(2U, true),
	       "W-P0-1 halIsWfdmaTxRingEmpty gate blocks FW own");
	EXPECT(xring_mt6639_pwrdn_notify_action(0U, 2U, 0U, 0U) == XRING_PWRDN_SKIP,
	       "W-P0-2 notify==0 skips wait");
	EXPECT(xring_mt6639_freq_khz_to_ch(5885000U) == 177U,
	       "W-P1-1 5885000 kHz -> ch 177");
	EXPECT(xring_mt6639_emi_offsets_match(0U, 120U, 156U, 1268U),
	       "W-P1-3 EMI offset 1268 matches FW");

	test_txpwr_builtin_and_file(cfg_path);
	test_mld_dump_boundaries();
	test_tsan_ratelimit();
	test_review_edge_regressions();

	fd_after = count_open_fds();
	EXPECT(fd_before >= 0 && fd_after == fd_before, "fd_delta == 0");

	printf("MT6639_WFDMA_FIX_TEST passed=%d failed=%d fd_delta=%d\n",
	       g_pass, g_fail, (fd_before >= 0) ? (fd_after - fd_before) : -1);
	return (g_fail == 0) ? 0 : 1;
}
