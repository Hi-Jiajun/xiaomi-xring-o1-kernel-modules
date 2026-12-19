// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for Commit 0008 (R7 mali_kbase):
 *   xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/platform/xring/mali_kbase_xr_mdr.c
 *
 * Verifies verbatim kbase_xr_mdr_gpu_dump():
 *   1) Default build (CONFIG_MALI_XR_EDR_SYNC unset): zero calls to
 *      edr_drv_submit_api_sync(), emits structured dev_warn containing
 *      XRING_S_GPU/EDR_LOGCAT/modid/etype/edr_subtype/log_path plus final
 *      dev_err dump summary without crashing on NULL log_path or invalid args.
 *   2) With -DTEST_STRICT_NO_EDR_DEF=1 (no edr_drv_submit_api_sync symbol
 *      defined anywhere in TU): links and runs cleanly, proving zero external
 *      symbol reference to edr_drv_submit_api_sync.
 *   3) With -DCONFIG_MALI_XR_GPU_DEBUG=1: preserves
 *      kbase_csf_dump_kctx_debug_info(), kbase_csf_firmware_log_dump_buffer(),
 *      and KBASE_KTRACE_DUMP() untouched.
 *   4) With -DCONFIG_MALI_XR_EDR_SYNC=1: opt-in path still compiles cleanly
 *      and invokes edr_drv_submit_api_sync(XRING_S_GPU, edr_subtype, EDR_LOGCAT, log_path).
 *   5) Concurrent TSan stress + fd_delta=0 check.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_FAIL_EXIT_CODE 42

/* Linux kconfig IS_ENABLED() emulation matching include/linux/kconfig.h */
#define __ARG_PLACEHOLDER_1 0,
#define __take_second_arg(__ignored, val, ...) val
#define __is_defined(x) ___is_defined(x)
#define ___is_defined(val) ____is_defined(__ARG_PLACEHOLDER_##val)
#define ____is_defined(arg1_or_junk) __take_second_arg(arg1_or_junk 1, 0)
#define IS_ENABLED(option) __is_defined(option)

typedef uint32_t u32;
typedef unsigned long long u64;
typedef void (*pfn_cb_dump_done)(u32 modid, u32 coreid);

static int g_failures = 0;

static void record_failure(const char *tag, const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "[FAIL] %s: ", tag);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	__atomic_add_fetch(&g_failures, 1, __ATOMIC_SEQ_CST);
}

#define EXPECT_TRUE(tag, cond, fmt, ...) \
	do { \
		if (!(cond)) \
			record_failure((tag), fmt, ##__VA_ARGS__); \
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

/* ---- Minimal kernel/mali/xrisp constants matching real headers ---- */
enum {
	MODID_GPU_START = 0x88000000u,
	MODID_GPU_IRQ_FAULT,
	MODID_GPU_BUS_FAULT,
	MODID_GPU_FAULT,
	MODID_GPU_CS_FAULT,
	MODID_GPU_UNHANDLE_PAGE_FAULT,
	MODID_MCU_UNHANDLE_PAGE_FAULT,
	MODID_GPU_SOFT_RESET_TIME_OUT,
	MODID_GPU_HARD_RESET_TIME_OUT,
	MODID_GPU_BIT_STUCK,
	MODID_GPU_REGULATOR_ON_FAIL,
	MODID_GPU_REGULATOR_OFF_FAIL,
	MODID_GPU_FENCE_TIMEOUT,
	MODID_GPU_INTERRUPT_TIMEOUT,
	MODID_GPU_CS_FATAL,
	MODID_GPU_END,
};

enum {
	XRING_S_DPU = 0x100,
	XRING_S_GPU,
};

enum {
	GPU_START = 0x300,
};

#define EDR_LOGCAT (1u << 10)
#define GPU_CONTROL_ENUM(x) (0x0040u)

struct device {
	void *drvdata;
};

struct kbase_context {
	int dummy;
};

struct kbase_gpu_dev_data {
	struct kbase_context *kctx;
};

struct kbase_device {
	struct device *dev;
	struct kbase_gpu_dev_data gpu_dev_data;
};

struct mdr_exception_info_s {
	const char *e_desc;
};

static struct mdr_exception_info_s g_gpu_exception[16] __attribute__((unused)) = {
	[0] = { .e_desc = "GPU IRQ FAULT" },
	[1] = { .e_desc = "GPU BUS FAULT" },
	[2] = { .e_desc = "GPU FAULT" },
	[3] = { .e_desc = "GPU CS FAULT" },
};

static inline void *dev_get_drvdata(const struct device *dev)
{
	return dev ? dev->drvdata : NULL;
}

/* ---- Instrumented log and hook counters (TSan-safe) ---- */
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_pr_err_calls = 0;
static int g_dev_warn_calls = 0;
static int g_dev_err_calls = 0;
static int g_kctx_dump_calls = 0;
static int g_fw_log_dump_calls = 0;
static int g_ktrace_dump_calls = 0;
static char g_last_warn[512];
static char g_last_err[512];

static void reset_counters(void)
{
	pthread_mutex_lock(&g_log_lock);
	g_pr_err_calls = 0;
	g_dev_warn_calls = 0;
	g_dev_err_calls = 0;
	g_kctx_dump_calls = 0;
	g_fw_log_dump_calls = 0;
	g_ktrace_dump_calls = 0;
	g_last_warn[0] = '\0';
	g_last_err[0] = '\0';
	pthread_mutex_unlock(&g_log_lock);
}

static void pr_err(const char *fmt, ...)
{
	va_list ap;
	char buf[256];

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	pthread_mutex_lock(&g_log_lock);
	g_pr_err_calls++;
	pthread_mutex_unlock(&g_log_lock);
}

static void __attribute__((unused)) dev_warn(const struct device *dev, const char *fmt, ...)
{
	va_list ap;

	(void)dev;
	pthread_mutex_lock(&g_log_lock);
	va_start(ap, fmt);
	vsnprintf(g_last_warn, sizeof(g_last_warn), fmt, ap);
	va_end(ap);
	g_dev_warn_calls++;
	pthread_mutex_unlock(&g_log_lock);
}

static void dev_err(const struct device *dev, const char *fmt, ...)
{
	va_list ap;

	(void)dev;
	pthread_mutex_lock(&g_log_lock);
	va_start(ap, fmt);
	vsnprintf(g_last_err, sizeof(g_last_err), fmt, ap);
	va_end(ap);
	g_dev_err_calls++;
	pthread_mutex_unlock(&g_log_lock);
}

static u64 __attribute__((unused)) kbase_reg_read64_coherent(struct kbase_device *kbdev, u32 reg)
{
	(void)kbdev;
	(void)reg;
	return 0x12345678ULL;
}

static void __attribute__((unused)) kbase_csf_dump_kctx_debug_info(struct kbase_context *kctx)
{
	(void)kctx;
	__atomic_add_fetch(&g_kctx_dump_calls, 1, __ATOMIC_SEQ_CST);
}

static void __attribute__((unused)) kbase_csf_firmware_log_dump_buffer(struct kbase_device *kbdev)
{
	(void)kbdev;
	__atomic_add_fetch(&g_fw_log_dump_calls, 1, __ATOMIC_SEQ_CST);
}

#define KBASE_KTRACE_DUMP(kbdev) \
	do { \
		(void)(kbdev); \
		__atomic_add_fetch(&g_ktrace_dump_calls, 1, __ATOMIC_SEQ_CST); \
	} while (0)

/*
 * Prototype always visible (matches #include "xrisp_common.h").
 * When TEST_STRICT_NO_EDR_DEF is set, we deliberately omit any definition so
 * any residual call to edr_drv_submit_api_sync fails to link immediately.
 */
int edr_drv_submit_api_sync(uint16_t type, uint16_t subtype, uint32_t loginfo, char *path);

#ifndef TEST_STRICT_NO_EDR_DEF
static int g_edr_sync_calls = 0;
#if IS_ENABLED(CONFIG_MALI_XR_EDR_SYNC)
static uint16_t g_edr_last_type = 0;
static uint16_t g_edr_last_subtype = 0;
static uint32_t g_edr_last_loginfo = 0;
#endif
static int g_edr_return_val = 0;

int edr_drv_submit_api_sync(uint16_t type, uint16_t subtype, uint32_t loginfo, char *path)
{
	(void)path;
	pthread_mutex_lock(&g_log_lock);
	g_edr_sync_calls++;
#if IS_ENABLED(CONFIG_MALI_XR_EDR_SYNC)
	g_edr_last_type = type;
	g_edr_last_subtype = subtype;
	g_edr_last_loginfo = loginfo;
#else
	(void)type;
	(void)subtype;
	(void)loginfo;
#endif
	pthread_mutex_unlock(&g_log_lock);
	return g_edr_return_val;
}
#endif

/* Include verbatim kbase_xr_mdr_gpu_dump() extracted from mali_kbase_xr_mdr.c */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#include "r7_mali_mdr_extracted.inc"
#pragma clang diagnostic pop

struct worker_arg {
	struct device *dev;
	int iters;
};

static void *concurrent_dump_worker(void *arg)
{
	struct worker_arg *wa = (struct worker_arg *)arg;
	char path[] = "/data/log/mdr_gpu_test";

	for (int i = 0; i < wa->iters; i++) {
		kbase_xr_mdr_gpu_dump(MODID_GPU_FAULT, 0x11u, 0xdeadbeefULL, path, NULL, wa->dev);
	}
	return NULL;
}

int main(void)
{
	int fd_before = count_open_fds();
	struct device dev = { 0 };
	struct kbase_context kctx = { .dummy = 1 };
	struct kbase_device kbdev = {
		.dev = &dev,
		.gpu_dev_data = { .kctx = &kctx },
	};
	dev.drvdata = &kbdev;

	/* Test 1: NULL data and NULL drvdata early exits */
	reset_counters();
	kbase_xr_mdr_gpu_dump(MODID_GPU_FAULT, 0x1u, 0x2ULL, "/log", NULL, NULL);
	EXPECT_TRUE("R7_MALI_NULL_DATA_GUARD",
		    g_pr_err_calls == 1 && g_dev_warn_calls == 0 && g_dev_err_calls == 0,
		    "NULL data must log pr_err and return early (pr_err=%d warn=%d err=%d)",
		    g_pr_err_calls, g_dev_warn_calls, g_dev_err_calls);

	struct device empty_dev = { .drvdata = NULL };
	reset_counters();
	kbase_xr_mdr_gpu_dump(MODID_GPU_FAULT, 0x1u, 0x2ULL, "/log", NULL, &empty_dev);
	EXPECT_TRUE("R7_MALI_NULL_KBDEV_GUARD",
		    g_dev_warn_calls == 0 && g_dev_err_calls == 0,
		    "NULL kbdev must return early silently");

	/* Test 2: Out-of-range modid rejected */
	reset_counters();
	kbase_xr_mdr_gpu_dump(MODID_GPU_START, 0x1u, 0x2ULL, "/log", NULL, &dev);
	kbase_xr_mdr_gpu_dump(MODID_GPU_END, 0x1u, 0x2ULL, "/log", NULL, &dev);
	EXPECT_TRUE("R7_MALI_INVALID_MODID_GUARD",
		    g_dev_err_calls == 2 && g_dev_warn_calls == 0,
		    "invalid modids must log dev_err and exit (err=%d warn=%d)",
		    g_dev_err_calls, g_dev_warn_calls);

	/* Test 3: Valid GPU fault dump path */
	reset_counters();
#ifndef TEST_STRICT_NO_EDR_DEF
	g_edr_sync_calls = 0;
#if IS_ENABLED(CONFIG_MALI_XR_EDR_SYNC)
	g_edr_last_type = 0;
	g_edr_last_subtype = 0;
	g_edr_last_loginfo = 0;
#endif
	g_edr_return_val = 0;
#endif
	char path_buf[] = "/data/log/gpu_fault_0";
	kbase_xr_mdr_gpu_dump(MODID_GPU_CS_FAULT, 0x22u, 0x100ULL, path_buf, NULL, &dev);

#if IS_ENABLED(CONFIG_MALI_XR_EDR_SYNC)
	EXPECT_TRUE("R7_MALI_OPTIN_EDR_SYNC_CALLED",
		    g_edr_sync_calls == 1 &&
		    g_edr_last_type == XRING_S_GPU &&
		    g_edr_last_subtype == (u32)((MODID_GPU_CS_FAULT - MODID_GPU_START - 1) + GPU_START) &&
		    g_edr_last_loginfo == EDR_LOGCAT,
		    "opt-in EDR sync must call edr_drv_submit_api_sync with exact args (calls=%d type=0x%x sub=0x%x log=0x%x)",
		    g_edr_sync_calls, g_edr_last_type, g_edr_last_subtype, g_edr_last_loginfo);
#else
#ifndef TEST_STRICT_NO_EDR_DEF
	EXPECT_TRUE("R7_MALI_NO_EDR_SYNC_CALL",
		    g_edr_sync_calls == 0,
		    "default build MUST NOT call edr_drv_submit_api_sync (calls=%d)",
		    g_edr_sync_calls);
#endif
	EXPECT_TRUE("R7_MALI_FALLBACK_DEV_WARN_STRUCTURED",
		    g_dev_warn_calls >= 1 &&
		    strstr(g_last_warn, "edr_subtype[303]") != NULL &&
		    strstr(g_last_warn, "modid[88000004]") != NULL &&
		    strstr(g_last_warn, "etype[22]") != NULL &&
		    strstr(g_last_warn, "log_path[/data/log/gpu_fault_0]") != NULL,
		    "fallback dev_warn must carry structured modid/etype/edr_subtype/log_path (calls=%d warn='%s')",
		    g_dev_warn_calls, g_last_warn);
#endif

	EXPECT_TRUE("R7_MALI_FINAL_DEV_ERR_SUMMARY",
		    g_dev_err_calls == 1 &&
		    strstr(g_last_err, "modid[88000004]") != NULL &&
		    strstr(g_last_err, "log_path[/data/log/gpu_fault_0]") != NULL,
		    "final dev_err dump summary missing (calls=%d err='%s')",
		    g_dev_err_calls, g_last_err);

#if IS_ENABLED(CONFIG_MALI_XR_GPU_DEBUG)
	EXPECT_TRUE("R7_MALI_GPU_DEBUG_DUMPS_PRESERVED",
		    g_kctx_dump_calls == 1 && g_fw_log_dump_calls == 1 && g_ktrace_dump_calls == 1,
		    "CONFIG_MALI_XR_GPU_DEBUG dumps must be preserved (kctx=%d fw=%d ktrace=%d)",
		    g_kctx_dump_calls, g_fw_log_dump_calls, g_ktrace_dump_calls);
#else
	EXPECT_TRUE("R7_MALI_GPU_DEBUG_DISABLED_IDLE",
		    g_kctx_dump_calls == 0 && g_fw_log_dump_calls == 0 && g_ktrace_dump_calls == 0,
		    "debug dump hooks must stay idle when CONFIG_MALI_XR_GPU_DEBUG=n");
#endif

	/* Test 4: NULL log_path safe handling */
	reset_counters();
	kbase_xr_mdr_gpu_dump(MODID_GPU_IRQ_FAULT, 0x33u, 0x200ULL, NULL, NULL, &dev);
	EXPECT_TRUE("R7_MALI_NULL_LOG_PATH_SAFE",
		    g_dev_err_calls == 1 && strstr(g_last_err, "log_path[(null)]") != NULL,
		    "NULL log_path must format safely (err='%s')", g_last_err);

	/* Test 5: Concurrent TSan stress */
	reset_counters();
	pthread_t th[4];
	struct worker_arg wa = { .dev = &dev, .iters = 64 };
	for (int i = 0; i < 4; i++)
		pthread_create(&th[i], NULL, concurrent_dump_worker, &wa);
	for (int i = 0; i < 4; i++)
		pthread_join(th[i], NULL);

	EXPECT_TRUE("R7_MALI_TSAN_CONCURRENT_DUMPS",
		    g_dev_err_calls == 256,
		    "expected 256 concurrent dev_err logs, got %d", g_dev_err_calls);

	int fd_after = count_open_fds();
	int fd_delta = (fd_before >= 0 && fd_after >= 0) ? (fd_after - fd_before) : -1;
	EXPECT_TRUE("R7_MALI_FD_DELTA_ZERO", fd_delta == 0, "fd_delta=%d", fd_delta);

	if (g_failures > 0) {
		printf("R7_MALI_MDR_SUITE_FAILED failures=%d fd_delta=%d\n", g_failures, fd_delta);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("R7_MALI_MDR_SUITE_PASS fd_delta=%d\n", fd_delta);
	return 0;
}
