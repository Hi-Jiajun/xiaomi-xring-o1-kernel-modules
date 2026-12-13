/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Real-source Host 4-Mode UBSAN/ASan/TSan/FORTIFY=3 Regression Suite for
 * MT6639 gen4m dynamic TX power control parser & applier (rlm_domain.c).
 *
 * Unlike a hand-written logic model, this harness directly compiles verbatim
 * slices generated from xring-modules/.../gen4m/include/mgmt/rlm_domain.h and
 * mgmt/rlm_domain.c (real_rlm_hdr.inc + real_rlm_funcs.inc) under
 * -fstrict-flex-arrays=3 so any [1] fake-flexible-array or bounds regression
 * immediately traps under Clang UBSAN array-bounds / local-bounds.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u_int8_t;
#define TRUE 1
#define FALSE 0
#define ASSERT(x) do { if (!(x)) abort(); } while (0)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define OFFSET_OF(type, member) offsetof(type, member)
#define BUILD_BUG_ON(cond) _Static_assert(!(cond), "BUILD_BUG_ON: " #cond)
#define WLAN_STATUS_SUCCESS 0U
#define VIR_MEM_TYPE 0
#define MAX_TX_POWER 63
#define MIN_TX_POWER (-64)

#define UNII5A_LOWER_BOUND 1
#define UNII5B_UPPER_BOUND 93
#define UNII6_LOWER_BOUND 97
#define UNII6_UPPER_BOUND 113
#define UNII7A_LOWER_BOUND 117
#define UNII7B_UPPER_BOUND 181
#define UNII8_LOWER_BOUND 185
#define UNII8_UPPER_BOUND 233

#define CFG_SUPPORT_PWR_LIMIT_COUNTRY 1
#define CFG_SUPPORT_DYNAMIC_PWR_LIMIT 1
#define CFG_SUPPORT_DYNA_TX_PWR_CTRL_11AC_V2_SETTING 1
#define CFG_SUPPORT_PWR_LIMIT_EHT 1
#define CFG_SUPPORT_WIFI_6G 1
#define CFG_SUPPORT_PWR_LMT_EMI 0
#define CFG_SUPPORT_DYNAMIC_PWR_LIMIT_ANT_TAG 1

/* Exact enum counts matching rlm_txpwr_limit.h (11AC_V2=1, EHT=1, 6G=1, EMI=0) */
#define PWR_LIMIT_CCK_L 0
#define PWR_LIMIT_RU26_L 0
#define PWR_LIMIT_EHT26_L 0
#define PWR_LIMIT_EHT_6G_26_L 0

#define PWR_LIMIT_NUM 12
#define PWR_LIMIT_LEGACY_6G_NUM 12
#define PWR_LIMIT_HE_NUM 18
#define PWR_LIMIT_HE_BW160_NUM 21
#define PWR_LIMIT_6E_NUM 21
#define PWR_LIMIT_EHT_NUM 36
#define PWR_LIMIT_EHT_6G_NUM 48

#define PWR_LIMIT_PARSER_LEGACY_NUM PWR_LIMIT_NUM
#define PWR_LIMIT_PARSER_HE_NUM PWR_LIMIT_HE_NUM
#define PWR_LIMIT_PARSER_HE160_NUM PWR_LIMIT_6E_NUM
#define PWR_LIMIT_PARSER_EHT_NUM PWR_LIMIT_EHT_NUM
#define PWR_LIMIT_PARSER_EHT6G_NUM PWR_LIMIT_EHT_6G_NUM

#define PWR_LIMIT_DYN_LEGACY_NUM PWR_LIMIT_NUM
#define PWR_LIMIT_DYN_LEGACY_6G_NUM PWR_LIMIT_LEGACY_6G_NUM
#define PWR_LIMIT_DYN_HE_NUM PWR_LIMIT_HE_BW160_NUM
#define PWR_LIMIT_DYN_HE_6G_NUM PWR_LIMIT_6E_NUM
#define PWR_LIMIT_DYN_EHT_NUM PWR_LIMIT_EHT_NUM
#define PWR_LIMIT_DYN_EHT_6G_NUM PWR_LIMIT_EHT_6G_NUM

struct LINK_ENTRY {
	struct LINK_ENTRY *prNext;
	struct LINK_ENTRY *prPrev;
};

struct LINK {
	struct LINK_ENTRY *prNext;
	struct LINK_ENTRY *prPrev;
	uint32_t u4NumElem;
};

#define LINK_INITIALIZE(l) do { \
	(l)->prNext = (struct LINK_ENTRY *)(l); \
	(l)->prPrev = (struct LINK_ENTRY *)(l); \
	(l)->u4NumElem = 0U; \
} while (0)

static inline void linkAdd(struct LINK_ENTRY *e, struct LINK *l)
{
	struct LINK_ENTRY *h = (struct LINK_ENTRY *)l;

	e->prNext = h->prNext;
	e->prPrev = h;
	h->prNext->prPrev = e;
	h->prNext = e;
	l->u4NumElem++;
}

static inline void linkAddTail(struct LINK_ENTRY *e, struct LINK *l)
{
	struct LINK_ENTRY *h = (struct LINK_ENTRY *)l;

	e->prPrev = h->prPrev;
	e->prNext = h;
	h->prPrev->prNext = e;
	h->prPrev = e;
	l->u4NumElem++;
}

static inline void linkDel(struct LINK_ENTRY *e)
{
	e->prPrev->prNext = e->prNext;
	e->prNext->prPrev = e->prPrev;
	e->prNext = NULL;
	e->prPrev = NULL;
}

#define LINK_ENTRY(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))
#define LINK_FOR_EACH_SAFE(pos, n, head) \
	for ((pos) = (head)->prNext, (n) = (pos)->prNext; \
	     (pos) != (struct LINK_ENTRY *)(head); \
	     (pos) = (n), (n) = (pos)->prNext)

struct ADAPTER {
	struct LINK rTxPwr_DefaultList;
	struct LINK rTxPwr_DynamicList;
	void *prGlueInfo;
};

struct SUBBAND_RANGE {
	uint8_t ucStartCh;
	uint8_t ucEndCh;
};

static const struct SUBBAND_RANGE g_rRlmSubBand[6] = {
	{ 1, 14 },
	{ 36, 48 },
	{ 52, 64 },
	{ 100, 144 },
	{ 149, 177 },
	{ 1, 233 },
};

enum ENUM_PWR_LIMIT_TYPE {
	PWR_LIMIT_TYPE_COMP_11AC = 0,
	PWR_LIMIT_TYPE_COMP_11AC_V2 = 1,
	PWR_LIMIT_TYPE_COMP_11AX = 2,
	PWR_LIMIT_TYPE_COMP_11AX_BW160 = 3,
	PWR_LIMIT_TYPE_COMP_11BE_1 = 4,
	PWR_LIMIT_TYPE_COMP_11BE_2 = 5,
	PWR_LIMIT_TYPE_COMP_6E_1 = 6,
	PWR_LIMIT_TYPE_COMP_6E_2 = 7,
	PWR_LIMIT_TYPE_COMP_6E_3 = 8,
	PWR_LIMIT_TYPE_COMP_LEGACY_6G_1 = 9,
	PWR_LIMIT_TYPE_COMP_LEGACY_V2_6G_3 = 14,
	PWR_LIMIT_TYPE_COMP_11BE_6G_1 = 15,
	PWR_LIMIT_TYPE_COMP_11BE_6G_6 = 20,
	PWR_LIMIT_TYPE_COMP_ANT_V2 = 21,
};

struct CMD_CHANNEL_POWER_LIMIT {
	uint8_t ucCentralCh;
	int8_t cPwrLimitCCK_L;
	int8_t rest[PWR_LIMIT_NUM - 1];
};

struct CMD_CHANNEL_POWER_LIMIT_HE {
	uint8_t ucCentralCh;
	int8_t cPwrLimitRU26L;
	int8_t rest[PWR_LIMIT_HE_NUM - 1];
};

struct CMD_CHANNEL_POWER_LIMIT_HE_BW160 {
	uint8_t ucCentralCh;
	int8_t cPwrLimitRU26L;
	int8_t rest[PWR_LIMIT_HE_BW160_NUM - 1];
};

struct CMD_CHANNEL_POWER_LIMIT_EHT {
	uint8_t ucCentralCh;
	int8_t cPwrLimitEHT26L;
	int8_t rest[PWR_LIMIT_EHT_NUM - 1];
};

struct CMD_CHANNEL_POWER_LIMIT_6E {
	uint8_t ucCentralCh;
	int8_t cPwrLimitRU26L;
	int8_t rest[PWR_LIMIT_6E_NUM - 1];
};

struct CMD_CHANNEL_POWER_LIMIT_LEGACY_6G {
	uint8_t ucCentralCh;
	int8_t cPwrLimitCCK_L;
	int8_t rest[PWR_LIMIT_LEGACY_6G_NUM - 1];
};

struct CMD_CHANNEL_POWER_LIMIT_EHT_6G {
	uint8_t ucCentralCh;
	int8_t cPwrLimitEHT26L;
	int8_t rest[PWR_LIMIT_EHT_6G_NUM - 1];
};

struct CMD_SET_COUNTRY_CHANNEL_POWER_LIMIT {
	uint8_t ucLimitType;
	uint8_t ucNum;
	union {
		struct CMD_CHANNEL_POWER_LIMIT rChannelPowerLimit[8];
		struct CMD_CHANNEL_POWER_LIMIT_HE rChPwrLimtHE[8];
		struct CMD_CHANNEL_POWER_LIMIT_HE_BW160 rChPwrLimtHEBW160[8];
		struct CMD_CHANNEL_POWER_LIMIT_EHT rChPwrLimtEHT[8];
		struct CMD_CHANNEL_POWER_LIMIT_6E rChPwrLimt6E[8];
		struct CMD_CHANNEL_POWER_LIMIT_LEGACY_6G rChPwrLimtLegacy_6G[8];
		struct CMD_CHANNEL_POWER_LIMIT_EHT_6G rChPwrLimtEHT_6G[8];
	} u;
};

static _Atomic uint32_t g_rlm_err_cnt = 0U;
static _Atomic int64_t g_alloc_bytes = 0;

static __attribute__((noinline)) void dbglog_eval(int cls, const char *fmt, ...)
{
	va_list ap;
	size_t sink = 0U;

	if (cls == 1)
		atomic_fetch_add(&g_rlm_err_cnt, 1U);
	va_start(ap, fmt);
	for (const char *p = fmt; p && *p; p++) {
		if (*p != '%')
			continue;
		p++;
		if (*p == '\0' || *p == '%')
			continue;
		while (*p == '-' || *p == '+' || *p == ' ' || *p == '#' || *p == '0')
			p++;
		while (*p >= '0' && *p <= '9')
			p++;
		int len_mod = 0;
		if (*p == 'l') {
			len_mod = 1;
			p++;
			if (*p == 'l') {
				len_mod = 2;
				p++;
			}
		} else if (*p == 'z') {
			len_mod = 3;
			p++;
		}
		switch (*p) {
		case 's': {
			const char *s = va_arg(ap, const char *);
			if (s)
				sink += strlen(s);
			break;
		}
		case 'p':
			sink += (size_t)(uintptr_t)va_arg(ap, const void *);
			break;
		case 'd':
		case 'i':
		case 'u':
		case 'x':
		case 'X':
		case 'c':
			if (len_mod == 2)
				sink += (size_t)va_arg(ap, unsigned long long);
			else if (len_mod == 1)
				sink += (size_t)va_arg(ap, unsigned long);
			else if (len_mod == 3)
				sink += va_arg(ap, size_t);
			else
				sink += (size_t)va_arg(ap, unsigned int);
			break;
		default:
			break;
		}
	}
	va_end(ap);
	(void)sink;
}

#define RLM 0
#define ERROR 1
#define INFO 2
#define TRACE 3
/* Evaluate all DBGLOG args (and strlen non-NULL %s) under ASan/UBSan/TSan */
#define DBGLOG(mod, cls, fmt, ...) do { \
	(void)(mod); \
	dbglog_eval((cls), (fmt), ##__VA_ARGS__); \
} while (0)

#define kalStrLen(s) strlen(s)
#define kalStrChr(s, c) strchr(s, c)
#define kalStrCmp(a, b) strcmp((const char *)(a), (const char *)(b))
#define kalStrSep(sp, d) strsep(sp, d)
#define kalMemZero(p, sz) memset((p), 0, (sz))
#define kalMemSet(p, v, sz) memset((p), (v), (sz))
#define kalMemCopy(d, s, sz) memcpy((d), (s), (sz))

static void *kalMemAlloc(uint32_t sz, int type)
{
	void *p;

	(void)type;
	p = malloc((size_t)sz);
	if (p)
		atomic_fetch_add(&g_alloc_bytes, (int64_t)sz);
	return p;
}

static void kalMemFree(void *p, int type, uint32_t sz)
{
	(void)type;
	if (p)
		atomic_fetch_sub(&g_alloc_bytes, (int64_t)sz);
	free(p);
}

static int kalkStrtou8(const char *s, unsigned int base, void *out)
{
	char *end = NULL;
	unsigned long v;

	if (!s || !*s || *s == '-' || *s == '+')
		return -EINVAL;
	errno = 0;
	v = strtoul(s, &end, (int)base);
	if (errno || end == s || *end != '\0' || v > 255UL)
		return -EINVAL;
	*(uint8_t *)out = (uint8_t)v;
	return 0;
}

static const char *g_fw_path = NULL;
static void *kalGetGlueDevHdl(void *g) { return g; }

static int32_t kalRequestFirmware(const char *name, uint8_t **pp,
				  uint32_t *psz, uint8_t zpad, void *dev)
{
	FILE *fp;
	long sz;
	uint32_t alloc_sz;
	uint8_t *buf;

	(void)name;
	(void)dev;
	if (!g_fw_path)
		return -1;
	fp = fopen(g_fw_path, "rb");
	if (!fp)
		return -1;
	if (fseek(fp, 0, SEEK_END) != 0) {
		fclose(fp);
		return -1;
	}
	sz = ftell(fp);
	if (sz < 0 || fseek(fp, 0, SEEK_SET) != 0) {
		fclose(fp);
		return -1;
	}
	alloc_sz = (uint32_t)sz + (zpad ? 1U : 0U);
	buf = (uint8_t *)kalMemAlloc(alloc_sz, VIR_MEM_TYPE);
	if (!buf) {
		fclose(fp);
		return -1;
	}
	if (sz > 0 && fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
		kalMemFree(buf, VIR_MEM_TYPE, alloc_sz);
		fclose(fp);
		return -1;
	}
	fclose(fp);
	if (zpad)
		buf[sz] = 0;
	*pp = buf;
	*psz = alloc_sz;
	return 0;
}

static const char *g_au1TxPwrAppliedWayLabel[] = { "WifiOn", "Ioctl" };
static const char *g_au1TxPwrOperationLabel[] = { "PowerLevel", "PowerOffset" };

#include "real_rlm_hdr.inc"

static uint32_t txPwrGetAntTagInitVal(uint8_t tag, int8_t *out)
{
	(void)tag;
	*out = 0;
	return WLAN_STATUS_SUCCESS;
}

static int32_t txPwrParseTag(char *s, char *e,
			     struct TX_PWR_CTRL_ELEMENT *r)
{
	(void)s;
	(void)e;
	(void)r;
	return 0;
}

static void txPwrApplyOneSettingPwrAnt(
	struct CMD_SET_COUNTRY_CHANNEL_POWER_LIMIT *c,
	struct TX_PWR_CTRL_ELEMENT *e)
{
	(void)c;
	(void)e;
}

#include "real_rlm_funcs.inc"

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
		if (ent->d_name[0] != '.')
			cnt++;
	}
	closedir(d);
	return cnt;
}

/* Build a synthetic 9-line x 27-segment CRLF payload matching c9a8a118 shape */
static char *build_c9a8a118_shaped_cfg(size_t *out_len)
{
	size_t cap = 32768;
	char *buf = (char *)malloc(cap);
	size_t pos = 0;
	const char *b5[4] = { "5GBAND1", "5GBAND2", "5GBAND3", "5GBAND4" };
	const char *b6[4] = { "6GBAND1", "6GBAND2", "6GBAND3", "6GBAND4" };

	if (!buf)
		return NULL;
	for (int dsi = 0; dsi < 9; dsi++) {
		int pwr_base = 24 - (dsi % 3);

		pos += (size_t)snprintf(buf + pos, cap - pos,
			"DSI-%d;1;2;1;[2G4,LEGACY,%d,%d,24,24,24,24,22,22,,,,]",
			dsi, pwr_base, pwr_base);
		for (int k = 0; k < 4; k++) {
			int v = (k == 0) ? 27 : 23;

			pos += (size_t)snprintf(buf + pos, cap - pos,
				"[%s,LEGACY,23,23,%d,%d,23,23,21,21,21,21,15,15]",
				b5[k], v, v);
		}
		pos += (size_t)snprintf(buf + pos, cap - pos,
			"[2G4,HE,22,22,22,24,24,24,24,24,24,24,24,24,22,22,22,,,,,,]");
		for (int k = 0; k < 4; k++) {
			pos += (size_t)snprintf(buf + pos, cap - pos,
				"[%s,HE,21,21,21,23,23,23,23,23,23,23,23,23,21,21,21,19,19,19,15,15,15]",
				b5[k]);
		}
		pos += (size_t)snprintf(buf + pos, cap - pos, "[2G4,EHT");
		for (int r = 0; r < 36; r++)
			pos += (size_t)snprintf(buf + pos, cap - pos, ",%d", 20 - (r % 4));
		buf[pos++] = ']';
		for (int k = 0; k < 4; k++) {
			pos += (size_t)snprintf(buf + pos, cap - pos, "[%s,EHT", b5[k]);
			for (int r = 0; r < 36; r++)
				pos += (size_t)snprintf(buf + pos, cap - pos, ",18");
			buf[pos++] = ']';
		}
		for (int k = 0; k < 4; k++) {
			pos += (size_t)snprintf(buf + pos, cap - pos,
				"[%s,LEGACY6G,20,20,20,20,20,20,18,18,18,18,14,14]",
				b6[k]);
		}
		for (int k = 0; k < 4; k++) {
			pos += (size_t)snprintf(buf + pos, cap - pos, "[%s,HE6G", b6[k]);
			for (int r = 0; r < 21; r++)
				pos += (size_t)snprintf(buf + pos, cap - pos, ",17");
			buf[pos++] = ']';
		}
		for (int k = 0; k < 4; k++) {
			/* Stock cfg uses EHT with 48 values (49 commas) -> skipped cleanly.
			 * Mirror real c9a8a118: 6GBAND3 (k==2) has 12 non-zero '21' entries
			 * at indices 21..23 and 39..47; 6GBAND1/2/4 are all-zero. */
			pos += (size_t)snprintf(buf + pos, cap - pos, "[%s,EHT", b6[k]);
			for (int r = 0; r < 48; r++) {
				int v = (k == 2 && ((r >= 21 && r <= 23) || r >= 39)) ? 21 : 0;
				pos += (size_t)snprintf(buf + pos, cap - pos, ",%d", v);
			}
			buf[pos++] = ']';
		}
		if (dsi < 8) {
			buf[pos++] = '\r';
			buf[pos++] = '\n';
		}
	}
	buf[pos] = '\0';
	if (out_len)
		*out_len = pos;
	return buf;
}

static void verify_apply_all_types(struct TX_PWR_CTRL_ELEMENT *el, bool check_vals)
{
	uint8_t be[4] = { 1, 13, 36, 177 };
	struct CMD_SET_COUNTRY_CHANNEL_POWER_LIMIT cmd;

	/* 11AC_V2 (2G4 + 5GBAND1..4) */
	memset(&cmd, 0, sizeof(cmd));
	cmd.ucLimitType = PWR_LIMIT_TYPE_COMP_11AC_V2;
	cmd.ucNum = 5;
	uint8_t chs5[5] = { 1, 36, 52, 100, 149 };
	for (int i = 0; i < 5; i++) {
		cmd.u.rChannelPowerLimit[i].ucCentralCh = chs5[i];
		memset(&cmd.u.rChannelPowerLimit[i].cPwrLimitCCK_L, 63, PWR_LIMIT_NUM);
	}
	txPwrApplyOneSetting(&cmd, el, be);
	if (check_vals) {
		EXPECT(cmd.u.rChannelPowerLimit[0].cPwrLimitCCK_L == 24,
		       "DSI-0 2G4 LEGACY CCKL clamped to 24");
		EXPECT(cmd.u.rChannelPowerLimit[1].cPwrLimitCCK_L == 23,
		       "DSI-0 5GBAND1 LEGACY CCKL clamped to 23");
		EXPECT(cmd.u.rChannelPowerLimit[2].cPwrLimitCCK_L == 23,
		       "DSI-0 5GBAND2 (seg[2], old i=2 trap!) LEGACY CCKL clamped to 23");
		EXPECT(cmd.u.rChannelPowerLimit[3].cPwrLimitCCK_L == 23,
		       "DSI-0 5GBAND3 LEGACY CCKL clamped to 23");
		EXPECT(cmd.u.rChannelPowerLimit[4].cPwrLimitCCK_L == 23,
		       "DSI-0 5GBAND4 LEGACY CCKL clamped to 23");
	}

	/* 11AX_BW160 */
	memset(&cmd, 0, sizeof(cmd));
	cmd.ucLimitType = PWR_LIMIT_TYPE_COMP_11AX_BW160;
	cmd.ucNum = 2;
	cmd.u.rChPwrLimtHEBW160[0].ucCentralCh = 6;
	cmd.u.rChPwrLimtHEBW160[1].ucCentralCh = 50;
	memset(&cmd.u.rChPwrLimtHEBW160[0].cPwrLimitRU26L, 63, PWR_LIMIT_HE_BW160_NUM);
	memset(&cmd.u.rChPwrLimtHEBW160[1].cPwrLimitRU26L, 63, PWR_LIMIT_HE_BW160_NUM);
	txPwrApplyOneSetting(&cmd, el, be);

	/* 11BE (EHT) */
	memset(&cmd, 0, sizeof(cmd));
	cmd.ucLimitType = PWR_LIMIT_TYPE_COMP_11BE_1;
	cmd.ucNum = 2;
	cmd.u.rChPwrLimtEHT[0].ucCentralCh = 1;
	cmd.u.rChPwrLimtEHT[1].ucCentralCh = 177;
	memset(&cmd.u.rChPwrLimtEHT[0].cPwrLimitEHT26L, 63, PWR_LIMIT_EHT_NUM);
	memset(&cmd.u.rChPwrLimtEHT[1].cPwrLimitEHT26L, 63, PWR_LIMIT_EHT_NUM);
	txPwrApplyOneSetting(&cmd, el, be);

	/* 6G LEGACY / HE / EHT */
	memset(&cmd, 0, sizeof(cmd));
	cmd.ucLimitType = PWR_LIMIT_TYPE_COMP_LEGACY_6G_1;
	cmd.ucNum = 4;
	uint8_t chs6[4] = { 5, 101, 133, 229 };
	for (int i = 0; i < 4; i++) {
		cmd.u.rChPwrLimtLegacy_6G[i].ucCentralCh = chs6[i];
		memset(&cmd.u.rChPwrLimtLegacy_6G[i].cPwrLimitCCK_L, 63, PWR_LIMIT_LEGACY_6G_NUM);
	}
	txPwrApplyOneSetting(&cmd, el, be);

	memset(&cmd, 0, sizeof(cmd));
	cmd.ucLimitType = PWR_LIMIT_TYPE_COMP_6E_1;
	cmd.ucNum = 4;
	for (int i = 0; i < 4; i++) {
		cmd.u.rChPwrLimt6E[i].ucCentralCh = chs6[i];
		memset(&cmd.u.rChPwrLimt6E[i].cPwrLimitRU26L, 63, PWR_LIMIT_6E_NUM);
	}
	txPwrApplyOneSetting(&cmd, el, be);

	memset(&cmd, 0, sizeof(cmd));
	cmd.ucLimitType = PWR_LIMIT_TYPE_COMP_11BE_6G_1;
	cmd.ucNum = 4;
	for (int i = 0; i < 4; i++) {
		cmd.u.rChPwrLimtEHT_6G[i].ucCentralCh = chs6[i];
		memset(&cmd.u.rChPwrLimtEHT_6G[i].cPwrLimitEHT26L, 63, PWR_LIMIT_EHT_6G_NUM);
	}
	txPwrApplyOneSetting(&cmd, el, be);
	if (check_vals) {
		/* Stock cfg uses EHT (not EHT6G) on 6G 49-comma segs -> untouched (63),
		 * including 6GBAND3 indices 21 and 47 which carry '21' in c9a8a118. */
		EXPECT(cmd.u.rChPwrLimtEHT_6G[0].cPwrLimitEHT26L == 63 &&
		       cmd.u.rChPwrLimtEHT_6G[2].rest[20] == 63 &&
		       cmd.u.rChPwrLimtEHT_6G[2].rest[46] == 63,
		       "6G EHT 49-comma tag (incl. 6GBAND3 non-zero 21) kept skipped matching stock");
	}
}

struct worker_arg {
	const char *payload;
	size_t len;
	int iters;
	int ok_cnt;
};

static void *tsan_parse_worker(void *arg)
{
	struct worker_arg *wa = (struct worker_arg *)arg;

	for (int k = 0; k < wa->iters; k++) {
		struct ADAPTER ad;
		uint8_t *copy = (uint8_t *)malloc(wa->len + 1U);

		if (!copy)
			break;
		memcpy(copy, wa->payload, wa->len + 1U);
		memset(&ad, 0, sizeof(ad));
		LINK_INITIALIZE(&ad.rTxPwr_DefaultList);
		LINK_INITIALIZE(&ad.rTxPwr_DynamicList);
		txPwrCtrlGlobalVariableToList(&ad);
		txPwrCtrlFileBufToList(&ad, copy);
		if (txPwrCtrlListSize(&ad, 0) == 15) {
			struct LINK_ENTRY *cur, *nxt;

			LINK_FOR_EACH_SAFE(cur, nxt, &ad.rTxPwr_DynamicList) {
				struct TX_PWR_CTRL_ELEMENT *el =
					LINK_ENTRY(cur, struct TX_PWR_CTRL_ELEMENT, node);

				if (el->settingCount == 27)
					verify_apply_all_types(el, false);
			}
			wa->ok_cnt++;
		}
		txPwrCtrlUninit(&ad);
		free(copy);
	}
	return NULL;
}

static char *make_n_all_segs(const char *name, int n)
{
	size_t cap = 64 + (size_t)n * 10U;
	char *s = (char *)malloc(cap);
	size_t pos = (size_t)snprintf(s, cap, "%s;1;2;1;", name);

	for (int i = 0; i < n; i++)
		pos += (size_t)snprintf(s + pos, cap - pos, "[ALL,12]");
	return s;
}

int main(int argc, char **argv)
{
	const char *real_cfg_path = NULL;
	int fd0 = count_open_fds();

	for (int i = 1; i + 1 < argc; i++) {
		if (strcmp(argv[i], "--txpwr-cfg") == 0)
			real_cfg_path = argv[++i];
	}

	/* 1. Exact ABI parity against stock OS4.0.5.0 1f962c07 */
	EXPECT(sizeof(struct TX_PWR_CTRL_CHANNEL_SETTING) == 0x2fcU,
	       "TX_PWR_CTRL_CHANNEL_SETTING == 0x2fc (764 B)");
	EXPECT(offsetof(struct TX_PWR_CTRL_ELEMENT, rChlSettingList) == 0xccU,
	       "offsetof(TX_PWR_CTRL_ELEMENT, rChlSettingList) == 0xcc (204 B)");
	EXPECT(sizeof(struct TX_PWR_CTRL_ELEMENT) == 0xd0U,
	       "sizeof(TX_PWR_CTRL_ELEMENT) == 0xd0 (208 B, flex array matching stock)");

	/* 2. Synthetic c9a8a118-shaped 9 lines x 27 segments CRLF=8 */
	size_t syn_len = 0;
	char *syn = build_c9a8a118_shaped_cfg(&syn_len);
	EXPECT(syn != NULL && syn_len > 15000U, "synthetic c9a8a118-shaped cfg built");
	{
		struct ADAPTER ad;
		char *dup = strdup(syn);

		atomic_store(&g_rlm_err_cnt, 0U);
		memset(&ad, 0, sizeof(ad));
		LINK_INITIALIZE(&ad.rTxPwr_DefaultList);
		LINK_INITIALIZE(&ad.rTxPwr_DynamicList);
		txPwrCtrlGlobalVariableToList(&ad);
		EXPECT(txPwrCtrlListSize(&ad, 0) == 6, "6 default entries loaded");
		txPwrCtrlFileBufToList(&ad, (uint8_t *)dup);
		EXPECT(txPwrCtrlListSize(&ad, 0) == 15, "6 default + 9 DSI-0..8 = 15");
		EXPECT(atomic_load(&g_rlm_err_cnt) == 0U, "0 RLM parse errors on CRLF 9x27");

		struct TX_PWR_CTRL_ELEMENT *dsi0 = txPwrCtrlFindElement(
			&ad, (uint8_t *)"DSI-0", 1, FALSE, PWR_CTRL_TYPE_DYNAMIC_LIST);
		EXPECT(dsi0 != NULL && dsi0->settingCount == 27, "DSI-0 has 27 segments");
		if (dsi0)
			verify_apply_all_types(dsi0, true);

		/* Duplicate reload exercises _txPwrCtrlDeleteElement exact free size */
		char *dup2 = strdup(syn);
		txPwrCtrlFileBufToList(&ad, (uint8_t *)dup2);
		EXPECT(txPwrCtrlListSize(&ad, 0) == 15, "reload deduplicates to 15");
		free(dup2);
		free(dup);
		txPwrCtrlUninit(&ad);
	}
	EXPECT(atomic_load(&g_alloc_bytes) == 0, "alloc/free byte balance == 0 after synthetic");

	/* 3. Real device /vendor/firmware/txpowerctrl.cfg when provided */
	if (real_cfg_path) {
		struct ADAPTER ad;

		g_fw_path = real_cfg_path;
		atomic_store(&g_rlm_err_cnt, 0U);
		memset(&ad, 0, sizeof(ad));
		LINK_INITIALIZE(&ad.rTxPwr_DefaultList);
		LINK_INITIALIZE(&ad.rTxPwr_DynamicList);
		txPwrCtrlGlobalVariableToList(&ad);
		txPwrCtrlCfgFileToList(&ad);
		EXPECT(txPwrCtrlListSize(&ad, 0) == 15, "real txpowerctrl.cfg loads 6+9=15 entries");
		EXPECT(atomic_load(&g_rlm_err_cnt) == 0U, "real txpowerctrl.cfg 0 parse errors");

		int dsi_ok = 0;
		struct LINK_ENTRY *cur, *nxt;
		LINK_FOR_EACH_SAFE(cur, nxt, &ad.rTxPwr_DynamicList) {
			struct TX_PWR_CTRL_ELEMENT *el =
				LINK_ENTRY(cur, struct TX_PWR_CTRL_ELEMENT, node);
			if (strncmp(el->name, "DSI-", 4) == 0 && el->settingCount == 27) {
				dsi_ok++;
				verify_apply_all_types(el, strcmp(el->name, "DSI-0") == 0);
			}
		}
		EXPECT(dsi_ok == 9, "all 9 real DSI-0..8 have 27 segs and apply cleanly");
		/* Reload real cfg once more to exercise delete + re-add accounting */
		txPwrCtrlCfgFileToList(&ad);
		EXPECT(txPwrCtrlListSize(&ad, 0) == 15, "real cfg duplicate reload stays 15");
		txPwrCtrlUninit(&ad);
		EXPECT(atomic_load(&g_alloc_bytes) == 0, "alloc/free balance == 0 after real cfg");
	}

	/* 4. Boundary & negative inputs (1, 2, 3, 255, 256 overflow, EHT6G, malformed) */
	{
		int counts[4] = { 1, 2, 3, 255 };
		for (int ci = 0; ci < 4; ci++) {
			char *s = make_n_all_segs("BOUND", counts[ci]);
			struct TX_PWR_CTRL_ELEMENT *el = txPwrCtrlStringToStruct(s, FALSE);
			EXPECT(el != NULL && el->settingCount == (uint8_t)counts[ci],
			       "settingCount 1/2/3/255 parses cleanly");
			if (el) {
				verify_apply_all_types(el, false);
				kalMemFree(el, VIR_MEM_TYPE,
					(uint32_t)(sizeof(struct TX_PWR_CTRL_ELEMENT) +
					(uint32_t)el->settingCount *
					sizeof(struct TX_PWR_CTRL_CHANNEL_SETTING)));
			}
			free(s);
		}
		/* 256 segments MUST be rejected instead of wrapping uint8_t to 0/1 */
		char *s256 = make_n_all_segs("OVF256", 256);
		EXPECT(txPwrCtrlStringToStruct(s256, FALSE) == NULL,
		       "256 segments rejected cleanly (no uint8_t wraparound)");
		free(s256);

		char *s257 = make_n_all_segs("OVF257", 257);
		EXPECT(txPwrCtrlStringToStruct(s257, FALSE) == NULL,
		       "257 segments rejected cleanly");
		free(s257);

		/* NULL / empty / truncated headers (missing ';') / comments / CRLF only */
		EXPECT(txPwrCtrlStringToStruct(NULL, FALSE) == NULL, "NULL content returns NULL");
		char empty[] = "";
		EXPECT(txPwrCtrlStringToStruct(empty, FALSE) == NULL, "empty content returns NULL");
		char hdr1[] = "A";
		char hdr2[] = "A;1";
		char hdr3[] = "A;1;2";
		char hdr4[] = "A;1;2;1";
		EXPECT(txPwrCtrlStringToStruct(hdr1, FALSE) == NULL &&
		       txPwrCtrlStringToStruct(hdr2, FALSE) == NULL &&
		       txPwrCtrlStringToStruct(hdr3, FALSE) == NULL &&
		       txPwrCtrlStringToStruct(hdr4, FALSE) == NULL,
		       "missing delimiter header ('A;1;2;1' regression) returns NULL without deref");

		/* Overlong scenario name clamped to 15 chars + NUL */
		char long_name[] = "VERYLONGSCENARIONAME1234567890;1;2;1;[ALL,12]";
		struct TX_PWR_CTRL_ELEMENT *el_ln = txPwrCtrlStringToStruct(long_name, FALSE);
		EXPECT(el_ln != NULL && strlen(el_ln->name) == MAX_TX_PWR_CTRL_ELEMENT_NAME_SIZE - 1 &&
		       strcmp(el_ln->name, "VERYLONGSCENARI") == 0,
		       "overlong scenario name clamped and NUL-terminated at 15 chars");
		if (el_ln) {
			kalMemFree(el_ln, VIR_MEM_TYPE,
				(uint32_t)(sizeof(struct TX_PWR_CTRL_ELEMENT) +
				sizeof(struct TX_PWR_CTRL_CHANNEL_SETTING)));
		}

		/* fgSkipHeader == TRUE (wlanoidSetTxPwrCtrl path) */
		char skip_ok[] = "[2G4,10][5G,10][5GBAND2,10]";
		struct TX_PWR_CTRL_ELEMENT *el_sk = txPwrCtrlStringToStruct(skip_ok, TRUE);
		EXPECT(el_sk != NULL && el_sk->settingCount == 3 &&
		       el_sk->rChlSettingList[2].eChnlType == PWR_CTRL_CHNL_TYPE_5G_BAND2,
		       "fgSkipHeader=TRUE parses 3-seg dynamic update cleanly");
		if (el_sk) {
			kalMemFree(el_sk, VIR_MEM_TYPE,
				(uint32_t)(sizeof(struct TX_PWR_CTRL_ELEMENT) +
				3U * sizeof(struct TX_PWR_CTRL_CHANNEL_SETTING)));
		}
		char skip_empty[] = "";
		char skip_bad[] = "garbage[ALL,10]";
		EXPECT(txPwrCtrlStringToStruct(skip_empty, TRUE) == NULL &&
		       txPwrCtrlStringToStruct(skip_bad, TRUE) == NULL,
		       "fgSkipHeader=TRUE rejects empty and garbage prefix");

		/* Cross-segment stale u1RateTag regression (6G seg followed by count==1 5G ch/range) */
		char stale_ch[] = "ST;1;2;1;[6GBAND1,HE6G,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21][36,10][36-48,10]";
		struct TX_PWR_CTRL_ELEMENT *el_st = txPwrCtrlStringToStruct(stale_ch, FALSE);
		EXPECT(el_st != NULL && el_st->settingCount == 3 &&
		       el_st->rChlSettingList[1].eChnlType == PWR_CTRL_CHNL_TYPE_NORMAL &&
		       el_st->rChlSettingList[2].eChnlType == PWR_CTRL_CHNL_TYPE_RANGE,
		       "u1RateTag resets per segment (5G ch36 & 36-48 not misclassified as 6G)");
		if (el_st) {
			kalMemFree(el_st, VIR_MEM_TYPE,
				(uint32_t)(sizeof(struct TX_PWR_CTRL_ELEMENT) +
				3U * sizeof(struct TX_PWR_CTRL_CHANNEL_SETTING)));
		}
		struct ADAPTER ad_empty;
		memset(&ad_empty, 0, sizeof(ad_empty));
		LINK_INITIALIZE(&ad_empty.rTxPwr_DefaultList);
		LINK_INITIALIZE(&ad_empty.rTxPwr_DynamicList);
		char comments[] = "# comment\r\n\r\n# end";
		txPwrCtrlFileBufToList(&ad_empty, (uint8_t *)comments);
		EXPECT(txPwrCtrlListSize(&ad_empty, 0) == 0, "comments/CRLF-only yields 0 entries");
		txPwrCtrlFileBufToList(&ad_empty, NULL);

		/* Truncated segment (pcContNext[1] == '\0') */
		char trunc[] = "BAD;1;2;1;[ALL,10][ALL,12";
		EXPECT(txPwrCtrlStringToStruct(trunc, FALSE) == NULL, "missing closing bracket rejected");
		char trunc2[] = "BAD2;1;2;1;[ALL,[10]";
		EXPECT(txPwrCtrlStringToStruct(trunc2, FALSE) == NULL, "pcContNext[1]=='\\0' rejected");

		/* Negative power offset allowed; positive (and unsigned 0) rejected */
		char neg_off[] = "OFFN;1;2;2;[2G4,LEGACY,-4,-2,-1,,,,,,,,,][5G,LEGACY,-6,,,,,,,,,,,][5GBAND2,LEGACY,-8,,,,,,,,,,,]";
		struct TX_PWR_CTRL_ELEMENT *el_neg = txPwrCtrlStringToStruct(neg_off, FALSE);
		EXPECT(el_neg != NULL && el_neg->settingCount == 3 &&
		       el_neg->rChlSettingList[2].i8PwrLimit[0] == -8,
		       "3-seg negative POWER_OFFSET parses i=2 cleanly");
		if (el_neg) {
			kalMemFree(el_neg, VIR_MEM_TYPE,
				(uint32_t)(sizeof(struct TX_PWR_CTRL_ELEMENT) +
				3U * sizeof(struct TX_PWR_CTRL_CHANNEL_SETTING)));
		}
		char zero_off[] = "OFFZ;1;2;2;[2G4,LEGACY,0,,,,,,,,,,,]";
		EXPECT(txPwrCtrlStringToStruct(zero_off, FALSE) == NULL,
		       "unsigned 0 POWER_OFFSET rejected (op=POSITIVE)");
		char pos_off[] = "OFFP;1;2;2;[2G4,LEGACY,4,,,,,,,,,,,]";
		EXPECT(txPwrCtrlStringToStruct(pos_off, FALSE) == NULL,
		       "positive POWER_OFFSET rejected");

		/* Out-of-range u8 value (256) and lone '-' rejected */
		char bad_num[] = "BNUM;1;2;1;[ALL,256]";
		EXPECT(txPwrCtrlStringToStruct(bad_num, FALSE) == NULL, "value 256 rejected");
		char bad_dash[] = "BDASH;1;2;1;[ALL,-]";
		EXPECT(txPwrCtrlStringToStruct(bad_dash, FALSE) == NULL, "lone dash rejected");

		/* Explicit EHT6G (48 values) succeeds */
		char eht6g[512];
		size_t p = (size_t)snprintf(eht6g, sizeof(eht6g), "E6;1;2;1;[6GBAND1,EHT6G");
		for (int r = 0; r < 48; r++)
			p += (size_t)snprintf(eht6g + p, sizeof(eht6g) - p, ",%d", 16 + (r % 2));
		eht6g[p++] = ']';
		eht6g[p] = '\0';
		struct TX_PWR_CTRL_ELEMENT *el_e6 = txPwrCtrlStringToStruct(eht6g, FALSE);
		EXPECT(el_e6 != NULL && el_e6->rChlSettingList[0].i8PwrLimitEHT_6G[47] == 17,
		       "explicit EHT6G 48-rate segment parses element [47]");
		if (el_e6) {
			kalMemFree(el_e6, VIR_MEM_TYPE,
				(uint32_t)(sizeof(struct TX_PWR_CTRL_ELEMENT) +
				sizeof(struct TX_PWR_CTRL_CHANNEL_SETTING)));
		}
	}
	EXPECT(atomic_load(&g_alloc_bytes) == 0, "alloc/free balance == 0 after edge tests");

	/* 5. Multi-threaded TSan concurrency check (4 threads x 8 iterations) */
	{
		pthread_t th[4];
		struct worker_arg wa[4];
		int total_ok = 0;

		for (int t = 0; t < 4; t++) {
			wa[t].payload = syn;
			wa[t].len = syn_len;
			wa[t].iters = 8;
			wa[t].ok_cnt = 0;
			EXPECT(pthread_create(&th[t], NULL, tsan_parse_worker, &wa[t]) == 0,
			       "pthread_create ok");
		}
		for (int t = 0; t < 4; t++) {
			pthread_join(th[t], NULL);
			total_ok += wa[t].ok_cnt;
		}
		EXPECT(total_ok == 32, "4 threads x 8 iters parsed & applied 32/32 cleanly");
	}
	free(syn);
	EXPECT(atomic_load(&g_alloc_bytes) == 0, "final alloc/free byte balance == 0");

	int fd1 = count_open_fds();
	int fd_delta = (fd0 >= 0 && fd1 >= 0) ? (fd1 - fd0) : 0;
	EXPECT(fd_delta == 0, "zero leaked file descriptors");

	printf("MT6639_REAL_TXPWR_UBSAN_TEST passed=%d failed=%d fd_delta=%d\n",
	       g_pass, g_fail, fd_delta);
	return (g_fail == 0) ? 0 : 1;
}
