// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host unit tests for gen4m pcie.c fw_log handlers (patch 0024):
 *   - pcie_fw_log_top_handler(): NULL prGlueInfo and GLUE_FLAG_HALT_BIT
 *     mask the dedicated MSI vector via disable_irq_nosync(irq) and return
 *     IRQ_NONE without waking the threaded handler or logging in hardirq.
 *   - pcie_fw_log_thread_handler(): NULL prGlueInfo, GLUE_FLAG_HALT_BIT
 *     (ratelimited DBGLOG_LIMITED + disable_irq_nosync, never dereferences
 *     prAdapter), NULL prAdapter (ratelimited DBGLOG_LIMITED, does not
 *     disable IRQ), and normal dispatch (increments u4SwIsrCount and calls
 *     fw_log_handler()).
 *
 * Includes real extracted function bodies from
 * xring-modules/drivers/connectivity/wlan/core/gen4m/os/linux/hif/pcie/pcie.c.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CFG_MTK_WIFI_FW_LOG_MMIO 1
#define CFG_MTK_WIFI_FW_LOG_EMI 0
#define CFG_SUPPORT_CONNAC3X 1
#define GLUE_FLAG_HALT_BIT 0

enum irqreturn {
	IRQ_NONE = 0,
	IRQ_HANDLED = 1,
	IRQ_WAKE_THREAD = 2,
};
typedef enum irqreturn irqreturn_t;

struct HIF_STATS {
	int u4SwIsrCount;
};

struct ADAPTER {
	struct HIF_STATS rHifStats;
};

struct GLUE_INFO {
	unsigned long ulFlag;
	struct ADAPTER *prAdapter;
};

static bool test_bit(int nr, const unsigned long *addr)
{
	return (((*addr) >> nr) & 1UL) != 0;
}

#define GLUE_INC_REF_CNT(x) ((x)++)

static int g_dbglog_cnt;
static int g_dbglog_limited_cnt;
static char g_last_log[256];
static int g_disable_irq_cnt;
static int g_last_disabled_irq;
static int g_fw_log_handler_cnt;

#define DBGLOG(mod, cls, fmt, ...)                                  \
	do {                                                        \
		(void)#mod;                                         \
		(void)#cls;                                         \
		g_dbglog_cnt++;                                     \
		snprintf(g_last_log, sizeof(g_last_log), fmt, ##__VA_ARGS__); \
	} while (0)

#define DBGLOG_LIMITED(mod, cls, fmt, ...)                          \
	do {                                                        \
		(void)#mod;                                         \
		(void)#cls;                                         \
		g_dbglog_limited_cnt++;                             \
		snprintf(g_last_log, sizeof(g_last_log), fmt, ##__VA_ARGS__); \
	} while (0)

static void disable_irq_nosync(unsigned int irq)
{
	g_disable_irq_cnt++;
	g_last_disabled_irq = (int)irq;
}

static void fw_log_handler(void)
{
	g_fw_log_handler_cnt++;
}

irqreturn_t pcie_fw_log_top_handler(int irq, void *dev_instance);
irqreturn_t pcie_fw_log_thread_handler(int irq, void *dev_instance);

#include "extracted_mt6639_fwlog_funcs.inc"

static void reset_counters(void)
{
	g_dbglog_cnt = 0;
	g_dbglog_limited_cnt = 0;
	memset(g_last_log, 0, sizeof(g_last_log));
	g_disable_irq_cnt = 0;
	g_last_disabled_irq = -1;
	g_fw_log_handler_cnt = 0;
}

static int g_pass;
#define CHECK(cond, msg)                                              \
	do {                                                          \
		if (!(cond)) {                                        \
			fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
			return 42;                                    \
		}                                                     \
		g_pass++;                                             \
	} while (0)

int main(void)
{
	struct ADAPTER ad;
	struct GLUE_INFO glue;
	irqreturn_t ret;

	/* 1. Normal path */
	(void)disable_irq_nosync;
	reset_counters();
	memset(&ad, 0, sizeof(ad));
	memset(&glue, 0, sizeof(glue));
	glue.prAdapter = &ad;
	ret = pcie_fw_log_top_handler(129, &glue);
	CHECK(ret == IRQ_WAKE_THREAD, "normal top returns IRQ_WAKE_THREAD");
	CHECK(g_disable_irq_cnt == 0 && g_dbglog_cnt == 0 && g_dbglog_limited_cnt == 0,
	      "normal top no disable/log");
	ret = pcie_fw_log_thread_handler(129, &glue);
	CHECK(ret == IRQ_HANDLED, "normal thread returns IRQ_HANDLED");
	CHECK(ad.rHifStats.u4SwIsrCount == 1, "normal thread increments u4SwIsrCount");
	CHECK(g_fw_log_handler_cnt == 1, "normal thread invokes fw_log_handler");
	CHECK(g_disable_irq_cnt == 0 && g_dbglog_cnt == 0 && g_dbglog_limited_cnt == 0,
	      "normal thread no disable/log");

	/* 2. GLUE_FLAG_HALT_BIT set in top handler (even with NULL prAdapter) */
	reset_counters();
	memset(&glue, 0, sizeof(glue));
	glue.ulFlag = (1UL << GLUE_FLAG_HALT_BIT);
	glue.prAdapter = NULL;
	ret = pcie_fw_log_top_handler(129, &glue);
	CHECK(ret == IRQ_NONE, "halt top returns IRQ_NONE");
	CHECK(g_disable_irq_cnt == 1 && g_last_disabled_irq == 129, "halt top disables irq 129");
	CHECK(g_dbglog_cnt == 0 && g_dbglog_limited_cnt == 0, "halt top does not log in hardirq");

	/* 3. GLUE_FLAG_HALT_BIT set in thread handler (poison prAdapter must NOT be dereferenced) */
	reset_counters();
	memset(&glue, 0, sizeof(glue));
	glue.ulFlag = (1UL << GLUE_FLAG_HALT_BIT);
	glue.prAdapter = (struct ADAPTER *)(uintptr_t)0xdeadbeef00ULL;
	ret = pcie_fw_log_thread_handler(130, &glue);
	CHECK(ret == IRQ_NONE, "halt thread returns IRQ_NONE");
	CHECK(g_dbglog_cnt == 0 && g_dbglog_limited_cnt == 1, "halt thread uses DBGLOG_LIMITED only");
	CHECK(strstr(g_last_log, "GLUE_FLAG_HALT") != NULL, "halt thread message preserved");
	CHECK(g_disable_irq_cnt == 1 && g_last_disabled_irq == 130, "halt thread disables irq 130");
	CHECK(g_fw_log_handler_cnt == 0, "halt thread skips fw_log_handler");

	/* 4. NULL prGlueInfo in top and thread (guarded, no null deref) */
#ifndef TEST_SKIP_NULL_GLUE
	reset_counters();
	ret = pcie_fw_log_top_handler(131, NULL);
	CHECK(ret == IRQ_NONE, "null glue top returns IRQ_NONE");
	CHECK(g_disable_irq_cnt == 1 && g_last_disabled_irq == 131, "null glue top disables irq 131");
	CHECK(g_dbglog_cnt == 0 && g_dbglog_limited_cnt == 0, "null glue top does not log in hardirq");

	reset_counters();
	ret = pcie_fw_log_thread_handler(132, NULL);
	CHECK(ret == IRQ_NONE, "null glue thread returns IRQ_NONE");
	CHECK(g_disable_irq_cnt == 1 && g_last_disabled_irq == 132, "null glue thread disables irq 132");
	CHECK(g_dbglog_cnt == 0 && g_dbglog_limited_cnt == 1, "null glue thread uses DBGLOG_LIMITED");
#endif

	/* 5. NULL prAdapter without HALT: DBGLOG_LIMITED, IRQ_NONE, do NOT disable irq */
	reset_counters();
	memset(&glue, 0, sizeof(glue));
	glue.prAdapter = NULL;
	ret = pcie_fw_log_top_handler(133, &glue);
	CHECK(ret == IRQ_WAKE_THREAD && g_disable_irq_cnt == 0, "null adapter top wakes thread without disabling");
	ret = pcie_fw_log_thread_handler(133, &glue);
	CHECK(ret == IRQ_NONE, "null adapter thread returns IRQ_NONE");
	CHECK(g_dbglog_cnt == 0 && g_dbglog_limited_cnt == 1, "null adapter thread uses DBGLOG_LIMITED only");
	CHECK(strstr(g_last_log, "NULL prAdapter") != NULL, "null adapter message preserved");
	CHECK(g_disable_irq_cnt == 0, "null adapter thread must not disable irq");
	CHECK(g_fw_log_handler_cnt == 0, "null adapter thread skips fw_log_handler");

	printf("MT6639_FWLOG_HOST_TEST_PASS checks=%d\n", g_pass);
	return 0;
}
