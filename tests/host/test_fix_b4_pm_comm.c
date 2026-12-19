// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for B4:
 *   xr_pm_comm.ko OS4 LPIS_ACTRL whole-page (0xe1508000/0x1000) +0x7a0 sign
 *   register offset resolution, OS3 4-byte (0xe15087a0/0x4) +0x0 compat,
 *   bounds rejection, shared devm_ioremap(), and NULL g_sign safety.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint32_t u32;
typedef unsigned long resource_size_t;

#define __iomem
#define EXPORT_SYMBOL(x)
#define BIT(nr) (1UL << (nr))
#define IORESOURCE_MEM 0x200U
#define IORESOURCE_IO  0x100U
#define PM_SR   1
#define PM_DOZE 0
#define VOTEMNG_SIGN_BIT 4
#define VOTE_MNG_ON       1U
#define VOTE_MNG_OFF      0U
#define VOTE_MNG_OFF_SYNC 2U
#define BM_SHIFT 16
#define PM_COMM_LPIS_ACTRL_SIGN_OFF 0x7a0U
#define PM_COMM_LPIS_ACTRL_PAGE_SIZE 0x1000U

#define pr_err(fmt, ...) ((void)0)
#define pr_debug(fmt, ...) ((void)0)
#define dev_err(dev, fmt, ...) ((void)(dev))
#define xr_pm_comm_print(s, fmt, ...) ((void)(s))

static inline bool IS_ERR_OR_NULL(const void *ptr)
{
	return !ptr || (unsigned long)ptr >= (unsigned long)-4095L;
}

/* ---- Failure collector ---- */
static int g_failures = 0;

static void record_failure(const char *tag, const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "[FAIL] %s: ", tag);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	g_failures++;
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

/* ---- Minimal kernel/platform/vote_mng mocks ---- */
struct device { int id; };
struct platform_device { struct device dev; };
struct resource {
	resource_size_t start;
	resource_size_t end;
	unsigned long flags;
	const char *name;
};
struct vote_mng { int id; };
struct vote_mng_ptr {
	struct vote_mng *xctrl_shmem;
	struct vote_mng *lpctrl_shmem;
};

static inline unsigned long resource_type(const struct resource *res)
{
	return res->flags & 0x1f00UL;
}
static inline resource_size_t resource_size(const struct resource *res)
{
	return res->end - res->start + 1;
}

void __iomem *g_sign;
static unsigned int g_xctrl_vote = VOTE_MNG_ON;
static unsigned int g_lpctrl_vote = VOTE_MNG_ON;
struct vote_mng_ptr g_vote_mng_ptr;

static u8 g_lpis_page[0x1000] __attribute__((aligned(4096)));
static struct resource g_mock_res;
static bool g_mock_has_res = true;
static bool g_mock_has_named_res = true;
static int g_devm_ioremap_calls = 0;
static int g_exclusive_ioremap_calls = 0;
static struct vote_mng g_vm_xctrl = { .id = 1 };
static struct vote_mng g_vm_lpctrl = { .id = 2 };
static bool g_fail_lpctrl_vm = false;
static int g_vm_refcnt = 0;
static int g_vote_onoff_calls = 0;

static struct resource *platform_get_resource_byname(struct platform_device *pdev,
						     unsigned int type, const char *name)
{
	(void)pdev; (void)type;
	if (!g_mock_has_res || !g_mock_has_named_res || !name)
		return NULL;
	if (g_mock_res.name && strcmp(g_mock_res.name, name) == 0)
		return &g_mock_res;
	return NULL;
}

static struct resource *platform_get_resource(struct platform_device *pdev,
					      unsigned int type, unsigned int num)
{
	(void)pdev; (void)type; (void)num;
	if (!g_mock_has_res)
		return NULL;
	return &g_mock_res;
}

static void __iomem *devm_ioremap(struct device *dev, resource_size_t off, resource_size_t sz)
{
	(void)dev; (void)off; (void)sz;
	g_devm_ioremap_calls++;
	return g_lpis_page;
}

static void __iomem *devm_platform_get_and_ioremap_resource(struct platform_device *pdev,
							    unsigned int idx,
							    struct resource **res)
{
	(void)pdev; (void)idx;
	g_exclusive_ioremap_calls++;
	if (!g_mock_has_res)
		return NULL;
	if (res)
		*res = &g_mock_res;
	return g_lpis_page;
}

static struct vote_mng *vote_mng_get(struct device *dev, const char *name)
{
	(void)dev;
	if (strcmp(name, "xctrl_cpu_doze_shmem") == 0) {
		g_vm_refcnt++;
		return &g_vm_xctrl;
	}
	if (strcmp(name, "lpctrl_doze_shmem") == 0) {
		if (g_fail_lpctrl_vm)
			return NULL;
		g_vm_refcnt++;
		return &g_vm_lpctrl;
	}
	return NULL;
}

static void vote_mng_put(struct device *dev, struct vote_mng *vm)
{
	(void)dev;
	if (vm)
		g_vm_refcnt--;
}

static int vote_mng_vote_onoff(struct vote_mng *vm, u32 ch, u32 val)
{
	(void)vm; (void)ch; (void)val;
	__atomic_add_fetch(&g_vote_onoff_calls, 1, __ATOMIC_SEQ_CST);
	return 0;
}

static void writel(u32 val, void __iomem *addr)
{
	__atomic_store_n((u32 *)addr, val, __ATOMIC_SEQ_CST);
}

static u32 read_page_u32(size_t off)
{
	return __atomic_load_n((u32 *)(g_lpis_page + off), __ATOMIC_SEQ_CST);
}

/* ---- Include verbatim extracted pm_comm functions ---- */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "b4_pm_comm_extracted.inc"
#pragma GCC diagnostic pop

static void reset_state(void)
{
	g_sign = NULL;
	g_xctrl_vote = VOTE_MNG_ON;
	g_lpctrl_vote = VOTE_MNG_ON;
	memset(&g_vote_mng_ptr, 0, sizeof(g_vote_mng_ptr));
	memset(g_lpis_page, 0, sizeof(g_lpis_page));
	/* Canary at LPIS_ACTRL + 0x000 must NEVER be clobbered on OS4 */
	*(u32 *)(g_lpis_page + 0x000) = 0xdeadbeefU;
	g_mock_has_res = true;
	g_mock_has_named_res = true;
	g_devm_ioremap_calls = 0;
	g_exclusive_ioremap_calls = 0;
	g_fail_lpctrl_vm = false;
	g_vm_refcnt = 0;
	g_vote_onoff_calls = 0;
}

struct shmem_worker_arg {
	int which;
};

static void *shmem_worker(void *arg)
{
	struct shmem_worker_arg *a = (struct shmem_worker_arg *)arg;

	for (int i = 0; i < 16; i++) {
		if (a->which == 0)
			sys_state_votemng_xctrl_shmem((i & 1) ? PM_SR : PM_DOZE);
		else
			sys_state_votemng_lpctrl_shmem((i & 1) ? PM_SR : PM_DOZE);
	}
	return NULL;
}

int main(void)
{
	int fd_before = count_open_fds();
	struct platform_device pdev = { .dev = { .id = 1 } };
	int ret;

	/* 1. OS4 DTB: reg = <0xe1508000 0x1000>, reg-names = "lpis_actrl" */
	reset_state();
	g_mock_res.start = 0xe1508000UL;
	g_mock_res.end = 0xe1508fffUL;
	g_mock_res.flags = IORESOURCE_MEM;
	g_mock_res.name = "lpis_actrl";

	ret = pm_comm_probe(&pdev);
	EXPECT_TRUE("B4_OS4_PROBE_OFFSET_0X7A0",
		    ret == 0 && g_sign == (void *)(g_lpis_page + 0x7a0U) &&
		    g_devm_ioremap_calls == 1 && g_exclusive_ioremap_calls == 0,
		    "ret=%d off=0x%tx devm=%d excl=%d",
		    ret, (ptrdiff_t)((u8 *)g_sign - g_lpis_page),
		    g_devm_ioremap_calls, g_exclusive_ioremap_calls);

	sys_state_votemng_xctrl_shmem(PM_SR);
	EXPECT_TRUE("B4_OS4_XCTRL_WRITES_0X7A0_PRESERVES_0X000",
		    read_page_u32(0x7a0U) == 0x00100010U &&
		    read_page_u32(0x000U) == 0xdeadbeefU,
		    "off7a0=0x%x off000=0x%x", read_page_u32(0x7a0U), read_page_u32(0x000U));

	sys_state_votemng_lpctrl_shmem(PM_DOZE);
	EXPECT_TRUE("B4_OS4_LPCTRL_WRITES_0X7A0_PRESERVES_0X000",
		    read_page_u32(0x7a0U) == 0x00100000U &&
		    read_page_u32(0x000U) == 0xdeadbeefU,
		    "off7a0=0x%x off000=0x%x", read_page_u32(0x7a0U), read_page_u32(0x000U));

	/* Concurrent xctrl + lpctrl calls (TSan check on shared g_sign) */
	{
		pthread_t t0, t1;
		struct shmem_worker_arg a0 = { .which = 0 };
		struct shmem_worker_arg a1 = { .which = 1 };

		pthread_create(&t0, NULL, shmem_worker, &a0);
		pthread_create(&t1, NULL, shmem_worker, &a1);
		pthread_join(t0, NULL);
		pthread_join(t1, NULL);
		EXPECT_TRUE("B4_TSAN_CONCURRENT_CANARY_INTACT",
			    read_page_u32(0x000U) == 0xdeadbeefU,
			    "off000=0x%x", read_page_u32(0x000U));
	}

	pm_comm_remove(&pdev);
	EXPECT_TRUE("B4_REMOVE_CLEARS_G_SIGN",
		    g_sign == NULL && g_vm_refcnt == 0,
		    "g_sign=%p vm_ref=%d", (void *)g_sign, g_vm_refcnt);

	/* Post-remove calls must be safe no-ops */
	sys_state_votemng_xctrl_shmem(PM_SR);
	sys_state_votemng_lpctrl_shmem(PM_SR);
	EXPECT_TRUE("B4_POST_REMOVE_NOOP", read_page_u32(0x000U) == 0xdeadbeefU,
		    "off000=0x%x", read_page_u32(0x000U));

	/* 2. OS3 DTB: reg = <0xe15087a0 0x4>, no reg-names -> +0x0 */
	reset_state();
	g_mock_has_named_res = false;
	g_mock_res.start = 0xe15087a0UL;
	g_mock_res.end = 0xe15087a3UL;
	g_mock_res.flags = IORESOURCE_MEM;
	g_mock_res.name = NULL;

	ret = pm_comm_probe(&pdev);
	EXPECT_TRUE("B4_OS3_4BYTE_COMPAT",
		    ret == 0 && g_sign == (void *)g_lpis_page,
		    "ret=%d off=0x%tx", ret, (ptrdiff_t)((u8 *)g_sign - g_lpis_page));
	sys_state_votemng_xctrl_shmem(PM_SR);
	EXPECT_TRUE("B4_OS3_WRITES_OFFSET_0",
		    read_page_u32(0x000U) == 0x00100010U,
		    "off000=0x%x", read_page_u32(0x000U));
	pm_comm_remove(&pdev);

	/* 3. Bounds check: undersized 2-byte resource & non-MEM resource rejected */
	reset_state();
	g_mock_res.start = 0xe15087a0UL;
	g_mock_res.end = 0xe15087a1UL;
	g_mock_res.flags = IORESOURCE_MEM;
	g_mock_res.name = "lpis_actrl";
	ret = pm_comm_probe(&pdev);
	EXPECT_TRUE("B4_UNDERSIZED_RES_REJECTED",
		    ret == -EINVAL && g_sign == NULL,
		    "ret=%d g_sign=%p", ret, (void *)g_sign);

	reset_state();
	g_mock_res.start = 0xe1508000UL;
	g_mock_res.end = 0xe1508fffUL;
	g_mock_res.flags = IORESOURCE_IO;
	g_mock_res.name = "lpis_actrl";
	ret = pm_comm_probe(&pdev);
	EXPECT_TRUE("B4_NON_MEM_RES_REJECTED",
		    ret == -EINVAL && g_sign == NULL,
		    "ret=%d g_sign=%p", ret, (void *)g_sign);

	/* 4. vote_mng_get failure cleans up g_sign and put(xctrl) */
	reset_state();
	g_mock_res.start = 0xe1508000UL;
	g_mock_res.end = 0xe1508fffUL;
	g_mock_res.flags = IORESOURCE_MEM;
	g_mock_res.name = "lpis_actrl";
	g_fail_lpctrl_vm = true;
	ret = pm_comm_probe(&pdev);
	EXPECT_TRUE("B4_VOTEMNG_FAIL_CLEANUP",
		    ret == -ENOMEM && g_sign == NULL && g_vm_refcnt == 0,
		    "ret=%d g_sign=%p vm_ref=%d", ret, (void *)g_sign, g_vm_refcnt);

	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "fd_before=%d fd_after=%d", fd_before, fd_after);

	if (g_failures > 0) {
		fprintf(stderr, "B4_PM_COMM_SUITE_FAILED failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("B4_PM_COMM_SUITE_PASS fd_delta=0\n");
	return 0;
}
