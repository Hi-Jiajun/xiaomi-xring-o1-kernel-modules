// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for B2:
 *   xring-hpc.ko OS4 LPIS_ACTRL (0xe15087b8) + hw-spinlock (0x53) NPU usage
 *   arbitration, bmask write semantics (0xc0000 | (status << 2)), OS3 graceful
 *   degrade, error rollback reset to NPU_USAGE_IDLE, and TSan concurrency.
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
#include <unistd.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned long resource_size_t;

#define __iomem
#define EXPORT_SYMBOL_GPL(x)
#define IORESOURCE_MEM 0x200U
#define SIGRTMAX 64
#define POLL_IN 1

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

/* ---- Minimal kernel primitives ---- */
typedef struct {
	int counter;
} atomic_t;

static inline int atomic_read(const atomic_t *v)
{
	return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST);
}
static inline void atomic_set(atomic_t *v, int i)
{
	__atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST);
}
static inline int atomic_inc_return(atomic_t *v)
{
	return __atomic_add_fetch(&v->counter, 1, __ATOMIC_SEQ_CST);
}
static inline void atomic_dec(atomic_t *v)
{
	__atomic_sub_fetch(&v->counter, 1, __ATOMIC_SEQ_CST);
}
static inline bool atomic_dec_and_test(atomic_t *v)
{
	return __atomic_sub_fetch(&v->counter, 1, __ATOMIC_SEQ_CST) == 0;
}

struct mutex {
	pthread_mutex_t m;
};
static inline void mutex_init(struct mutex *lock) { pthread_mutex_init(&lock->m, NULL); }
static inline void mutex_lock(struct mutex *lock) { pthread_mutex_lock(&lock->m); }
static inline void mutex_unlock(struct mutex *lock) { pthread_mutex_unlock(&lock->m); }

struct completion {
	int done;
};
struct work_struct {
	int pending;
};
struct wakeup_source {
	bool active;
};
struct fasync_struct {
	int dummy;
};
struct hpc_virtio_device {
	int booted;
};
struct hpc_mdr_device {
	struct fasync_struct *fasync_q;
};
struct hwspinlock {
	unsigned int id;
	int locked;
};
struct device_node {
	bool has_hwlock;
	u32 hwlock_id;
};
struct device {
	struct device_node *of_node;
};
struct platform_device {
	struct device dev;
};
struct resource {
	resource_size_t start;
	resource_size_t end;
	unsigned long flags;
};

static inline unsigned long resource_type(const struct resource *res)
{
	return res->flags & 0x1f00UL;
}
static inline resource_size_t resource_size(const struct resource *res)
{
	return res->end - res->start + 1;
}
static inline bool IS_ERR_OR_NULL(const void *ptr)
{
	return !ptr || (unsigned long)ptr >= (unsigned long)-4095L;
}

enum hpc_npu_usage_status_e {
	NPU_USAGE_IDLE = 0x0,
	NPU_USAGE_ACPU = 0x1,
	NPU_USAGE_BUSY = 0x2,
};

#define HPC_NPU_USAGE_SHIFT      (2U)
#define HPC_NPU_USAGE_MASK       (0x3U)
#define HPC_NPU_USAGE_BMASK_WEN  (0xc0000U)
#define HPC_HWLOCK_TIMEOUT_MS    (10U)
#define HPC_NPU_IDLE_TIMEOUT_MS  (200U)

struct hpc_device {
	struct platform_device *pdev;
	struct hpc_virtio_device *hvdev;
	struct hpc_mdr_device *hmdev;
	struct work_struct rpc_rx_work;
	atomic_t power;
	struct mutex lock;
	struct completion boot;
	struct hwspinlock *hwlock;
	void __iomem *lpis_actrl_va;
	bool npu_arb_enabled;
};

#define hpcerr(fmt, ...) ((void)0)
#define hpcwarn(fmt, ...) ((void)0)
#define hpcinfo(fmt, ...) ((void)0)
#define hpcdbg(fmt, ...) ((void)0)

/* ---- Deterministic virtual jiffies + hardware bmask LPIS_ACTRL model ---- */
static unsigned long g_jiffies = 1000;
#define jiffies (__atomic_load_n(&g_jiffies, __ATOMIC_SEQ_CST))
#define msecs_to_jiffies(ms) ((unsigned long)(ms))
#define jiffies_to_msecs(j) ((int)(j))
#define time_before_eq(a, b) ((long)((b) - (a)) >= 0)
#define time_after(a, b) ((long)((b) - (a)) < 0)

/* Simulated LPIS_ACTRL register (0xe15087b8) with XRING upper-16b bmask write */
static uint32_t g_lpis_actrl_reg = 0x0000a503U; /* unrelated bits set to verify bmask preservation */
static uint32_t g_last_raw_write = 0;
static int g_write_count = 0;

static uint32_t readl(const void __iomem *addr)
{
	(void)addr;
	return __atomic_load_n(&g_lpis_actrl_reg, __ATOMIC_SEQ_CST);
}

static void writel(uint32_t val, void __iomem *addr)
{
	uint32_t wmask = (val >> 16) & 0xffffU;
	uint32_t oldv, newv;

	(void)addr;
	__atomic_store_n(&g_last_raw_write, val, __ATOMIC_SEQ_CST);
	__atomic_add_fetch(&g_write_count, 1, __ATOMIC_SEQ_CST);
	do {
		oldv = __atomic_load_n(&g_lpis_actrl_reg, __ATOMIC_SEQ_CST);
		newv = (oldv & ~wmask) | (val & wmask);
	} while (!__atomic_compare_exchange_n(&g_lpis_actrl_reg, &oldv, newv,
					      false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
}

/* Trace sequence */
enum hpc_ev {
	EV_HWLOCK_ACQ = 1,
	EV_HWLOCK_REL = 2,
	EV_RPROC_INIT = 3,
	EV_HREE_BOOT = 4,
	EV_HREE_SHUTDOWN = 5,
	EV_RPROC_DEINIT = 6,
};

static int g_trace[64];
static int g_trace_len = 0;
static pthread_mutex_t g_trace_mtx = PTHREAD_MUTEX_INITIALIZER;

static void trace_push(int ev)
{
	pthread_mutex_lock(&g_trace_mtx);
	if (g_trace_len < 64)
		g_trace[g_trace_len++] = ev;
	pthread_mutex_unlock(&g_trace_mtx);
}

/* Mock hwspinlock */
static struct hwspinlock g_mock_hwlock = { .id = 0, .locked = 0 };
static int g_hwlock_alloc_refcnt = 0;
static bool g_hwlock_req_fail = false;
static bool g_hwlock_force_busy = false;
static int g_hwlock_held_count = 0;

static struct hwspinlock *hwspin_lock_request_specific(unsigned int id)
{
	if (g_hwlock_req_fail)
		return NULL;
	g_mock_hwlock.id = id;
	g_mock_hwlock.locked = 0;
	g_hwlock_alloc_refcnt++;
	return &g_mock_hwlock;
}

static int hwspin_lock_free(struct hwspinlock *hwlock)
{
	if (hwlock)
		g_hwlock_alloc_refcnt--;
	return 0;
}

static int hwspin_trylock_raw(struct hwspinlock *hwlock)
{
	int expected = 0;

	if (!hwlock)
		return -EINVAL;
	if (__atomic_load_n(&g_hwlock_force_busy, __ATOMIC_SEQ_CST))
		return -EBUSY;
	if (__atomic_compare_exchange_n(&hwlock->locked, &expected, 1,
					false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
		__atomic_add_fetch(&g_hwlock_held_count, 1, __ATOMIC_SEQ_CST);
		trace_push(EV_HWLOCK_ACQ);
		return 0;
	}
	return -EBUSY;
}

static void hwspin_unlock_raw(struct hwspinlock *hwlock)
{
	if (!hwlock)
		return;
	trace_push(EV_HWLOCK_REL);
	__atomic_sub_fetch(&g_hwlock_held_count, 1, __ATOMIC_SEQ_CST);
	__atomic_store_n(&hwlock->locked, 0, __ATOMIC_SEQ_CST);
}

static int g_sleep_tick_step = 5;
static bool g_sleep_real_usleep = false;

static void usleep_range(unsigned long min_us, unsigned long max_us)
{
	(void)max_us;
	if (g_sleep_real_usleep) {
		usleep((useconds_t)min_us);
		__atomic_add_fetch(&g_jiffies, 1, __ATOMIC_SEQ_CST);
	} else {
		__atomic_add_fetch(&g_jiffies, (unsigned long)g_sleep_tick_step, __ATOMIC_SEQ_CST);
	}
}

/* Mock OF / platform / devm_ioremap */
static struct resource g_mock_mem_res = {
	.start = 0xe15087b8UL,
	.end = 0xe15087bbUL,
	.flags = IORESOURCE_MEM,
};
static bool g_mock_res_missing = false;
static bool g_mock_ioremap_fail = false;

static int of_property_read_u32(const struct device_node *np, const char *name, u32 *out)
{
	if (!np || strcmp(name, "hw-spinlock") != 0 || !np->has_hwlock)
		return -EINVAL;
	*out = np->hwlock_id;
	return 0;
}

static struct resource *platform_get_resource(struct platform_device *pdev,
					      unsigned int type, unsigned int num)
{
	(void)pdev; (void)type; (void)num;
	if (g_mock_res_missing)
		return NULL;
	return &g_mock_mem_res;
}

static void __iomem *devm_ioremap(struct device *dev, resource_size_t offset, resource_size_t size)
{
	(void)dev; (void)offset; (void)size;
	if (g_mock_ioremap_fail)
		return NULL;
	return &g_lpis_actrl_reg;
}

/* Mock wakeup / rproc / hree / vdev / completion */
static struct wakeup_source g_wksrc_inst = { .active = false };
static struct wakeup_source *g_npu_sys_pm_wksrc = &g_wksrc_inst;
static int g_rproc_init_ret = 0;
static int g_hree_boot_ret = 0;
static int g_vdev_boot_ret = 0;
static unsigned long g_wait_comp_ret = 100;
static int g_hree_boot_calls = 0;
static int g_rproc_deinit_calls = 0;

static bool is_wksrc_active(void) { return g_npu_sys_pm_wksrc->active; }
static void __pm_stay_awake(struct wakeup_source *ws) { if (ws) ws->active = true; }
static void __pm_relax(struct wakeup_source *ws) { if (ws) ws->active = false; }
static int hdev_rproc_init(struct hpc_device *h)
{
	(void)h;
	trace_push(EV_RPROC_INIT);
	return g_rproc_init_ret;
}
static int hdev_rproc_deinit(struct hpc_device *h)
{
	(void)h;
	g_rproc_deinit_calls++;
	trace_push(EV_RPROC_DEINIT);
	return 0;
}
static int hree_ca_boot(int flag)
{
	(void)flag;
	g_hree_boot_calls++;
	trace_push(EV_HREE_BOOT);
	return g_hree_boot_ret;
}
static int hree_ca_shutdown(void)
{
	trace_push(EV_HREE_SHUTDOWN);
	return 0;
}
static int hpc_vdev_boot(struct hpc_virtio_device *v)
{
	if (v) v->booted = 1;
	return g_vdev_boot_ret;
}
static void hpc_vdev_shutdown(struct hpc_virtio_device *v)
{
	if (v) v->booted = 0;
}
static unsigned long wait_for_completion_timeout(struct completion *c, unsigned long to)
{
	(void)c; (void)to;
	return g_wait_comp_ret;
}
static void reinit_completion(struct completion *c) { if (c) c->done = 0; }
static bool cancel_work_sync(struct work_struct *w) { (void)w; return false; }
static void set_npu_excp_false(void) {}
static void kill_fasync(struct fasync_struct **fp, int sig, int band)
{
	(void)fp; (void)sig; (void)band;
}

/* ---- Include verbatim extracted HPC functions ---- */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "b2_hpc_extracted.inc"
#pragma GCC diagnostic pop

static void reset_env(void)
{
	g_jiffies = 1000;
	g_lpis_actrl_reg = 0x0000a503U; /* bits [3:2] = 00 (IDLE), unrelated bits 0xa503 */
	g_last_raw_write = 0;
	g_write_count = 0;
	g_trace_len = 0;
	g_mock_hwlock.id = 0;
	g_mock_hwlock.locked = 0;
	g_hwlock_alloc_refcnt = 0;
	g_hwlock_req_fail = false;
	g_hwlock_force_busy = false;
	g_hwlock_held_count = 0;
	g_sleep_tick_step = 5;
	g_sleep_real_usleep = false;
	g_mock_res_missing = false;
	g_mock_ioremap_fail = false;
	g_wksrc_inst.active = false;
	g_rproc_init_ret = 0;
	g_hree_boot_ret = 0;
	g_vdev_boot_ret = 0;
	g_wait_comp_ret = 100;
	g_hree_boot_calls = 0;
	g_rproc_deinit_calls = 0;
}

static void init_hdev(struct hpc_device *hdev, struct platform_device *pdev,
		      struct hpc_virtio_device *hvdev)
{
	memset(hdev, 0, sizeof(*hdev));
	hdev->pdev = pdev;
	hdev->hvdev = hvdev;
	mutex_init(&hdev->lock);
	atomic_set(&hdev->power, 0);
}

static void test_dt_parse_and_degrade(void)
{
#ifdef HAS_HPC_OF_PARSE_NPU_ARB
	struct device_node np;
	struct platform_device pdev;
	struct hpc_virtio_device hvdev = { 0 };
	struct hpc_device hdev;
	int ret;

	/* 1. OS4 DTB: hw-spinlock=0x53 + reg 0xe15087b8 */
	reset_env();
	np.has_hwlock = true;
	np.hwlock_id = 0x53;
	pdev.dev.of_node = &np;
	init_hdev(&hdev, &pdev, &hvdev);

	ret = hpc_of_parse_npu_arb(&hdev, &pdev);
	EXPECT_TRUE("B2_HPC_OS4_DT_PARSE",
		    ret == 0 && g_npu_arb.enabled && g_npu_arb.hwlock == &g_mock_hwlock &&
		    g_mock_hwlock.id == 0x53 && g_npu_arb.lpis_actrl_va != NULL &&
		    g_hwlock_alloc_refcnt == 1,
		    "ret=%d en=%d id=0x%x ref=%d", ret, g_npu_arb.enabled,
		    g_mock_hwlock.id, g_hwlock_alloc_refcnt);
	hpc_of_unparse_npu_arb(&hdev);
	EXPECT_TRUE("B2_HPC_OS4_DT_UNPARSE",
		    g_hwlock_alloc_refcnt == 0 && !g_npu_arb.enabled &&
		    g_npu_arb.hwlock == NULL && g_npu_arb.lpis_actrl_va == NULL,
		    "ref=%d en=%d", g_hwlock_alloc_refcnt, g_npu_arb.enabled);

	/* 2. OS3 DTB: hw-spinlock absent -> graceful degrade */
	reset_env();
	np.has_hwlock = false;
	pdev.dev.of_node = &np;
	init_hdev(&hdev, &pdev, &hvdev);
	ret = hpc_of_parse_npu_arb(&hdev, &pdev);
	EXPECT_TRUE("B2_HPC_OS3_GRACEFUL_DEGRADE",
		    ret == 0 && !g_npu_arb.enabled && g_npu_arb.hwlock == NULL &&
		    g_hwlock_alloc_refcnt == 0,
		    "ret=%d en=%d ref=%d", ret, g_npu_arb.enabled, g_hwlock_alloc_refcnt);

	/* 3. OS4 DTB missing MEM resource -> frees hwlock cleanly */
	reset_env();
	np.has_hwlock = true;
	np.hwlock_id = 0x53;
	g_mock_res_missing = true;
	init_hdev(&hdev, &pdev, &hvdev);
	ret = hpc_of_parse_npu_arb(&hdev, &pdev);
	EXPECT_TRUE("B2_HPC_OS4_MISSING_REG_ROLLBACK",
		    ret == -EINVAL && g_hwlock_alloc_refcnt == 0 && !g_npu_arb.enabled,
		    "ret=%d ref=%d en=%d", ret, g_hwlock_alloc_refcnt, g_npu_arb.enabled);
#else
	record_failure("B2_HPC_OS4_DT_PARSE", "missing hpc_of_parse_npu_arb");
#endif
}

static void test_boot_shutdown_and_rollbacks(void)
{
	struct device_node np = { .has_hwlock = true, .hwlock_id = 0x53 };
	struct platform_device pdev = { .dev = { .of_node = &np } };
	struct hpc_virtio_device hvdev = { 0 };
	struct hpc_device hdev;
	int ret;

	/* 1. Happy path: boot sets 0xc0004 (ACPU) under hwlock before hree_ca_boot, shutdown resets 0xc0000 (IDLE) */
	reset_env();
	init_hdev(&hdev, &pdev, &hvdev);
#ifdef HAS_HPC_OF_PARSE_NPU_ARB
	ret = hpc_of_parse_npu_arb(&hdev, &pdev);
	EXPECT_TRUE("B2_SETUP_PARSE", ret == 0, "ret=%d", ret);
#endif
	ret = hdev_boot(&hdev);
	EXPECT_TRUE("B2_HPC_BOOT_CLAIMS_ACPU_BMASK",
		    ret == 0 && g_last_raw_write == 0xc0004U &&
		    ((g_lpis_actrl_reg >> 2) & 0x3U) == NPU_USAGE_ACPU &&
		    (g_lpis_actrl_reg & ~0xcU) == (0x0000a503U & ~0xcU) &&
		    g_hwlock_held_count == 0 && g_trace_len >= 4 &&
		    g_trace[0] == EV_HWLOCK_ACQ && g_trace[1] == EV_HWLOCK_REL &&
		    g_trace[2] == EV_RPROC_INIT && g_trace[3] == EV_HREE_BOOT,
		    "ret=%d raw=0x%x reg=0x%x held=%d tlen=%d",
		    ret, g_last_raw_write, g_lpis_actrl_reg, g_hwlock_held_count, g_trace_len);

	ret = hdev_shutdown(&hdev);
	EXPECT_TRUE("B2_HPC_SHUTDOWN_RESETS_IDLE",
		    ret == 0 && g_last_raw_write == 0xc0000U &&
		    ((g_lpis_actrl_reg >> 2) & 0x3U) == NPU_USAGE_IDLE &&
		    atomic_read(&hdev.power) == 0,
		    "ret=%d raw=0x%x reg=0x%x pwr=%d",
		    ret, g_last_raw_write, g_lpis_actrl_reg, atomic_read(&hdev.power));

	/* 2. hree_ca_boot failure rolls back NPU usage to IDLE */
	reset_env();
	init_hdev(&hdev, &pdev, &hvdev);
#ifdef HAS_HPC_OF_PARSE_NPU_ARB
	(void)hpc_of_parse_npu_arb(&hdev, &pdev);
#endif
	g_hree_boot_ret = -EIO;
	ret = hdev_boot(&hdev);
	EXPECT_TRUE("B2_HPC_BOOT_FAIL_ROLLBACK_IDLE",
		    ret == -EIO && g_last_raw_write == 0xc0000U &&
		    ((g_lpis_actrl_reg >> 2) & 0x3U) == NPU_USAGE_IDLE &&
		    atomic_read(&hdev.power) == 0 && g_hwlock_held_count == 0 &&
		    !g_wksrc_inst.active,
		    "ret=%d raw=0x%x reg=0x%x pwr=%d held=%d wk=%d",
		    ret, g_last_raw_write, g_lpis_actrl_reg, atomic_read(&hdev.power),
		    g_hwlock_held_count, g_wksrc_inst.active);

	/* 3. NPU busy timeout returns -EBUSY, releases hwlock, never invokes hree_ca_boot */
	reset_env();
	g_lpis_actrl_reg = 0x0000a50bU; /* bits [3:2] = 0b10 = NPU_USAGE_BUSY */
	g_sleep_tick_step = 50;
	init_hdev(&hdev, &pdev, &hvdev);
#ifdef HAS_HPC_OF_PARSE_NPU_ARB
	(void)hpc_of_parse_npu_arb(&hdev, &pdev);
#endif
	ret = hdev_boot(&hdev);
	EXPECT_TRUE("B2_HPC_NPU_BUSY_TIMEOUT",
		    ret == -EBUSY && g_hree_boot_calls == 0 && g_hwlock_held_count == 0 &&
		    atomic_read(&hdev.power) == 0,
		    "ret=%d hree=%d held=%d pwr=%d",
		    ret, g_hree_boot_calls, g_hwlock_held_count, atomic_read(&hdev.power));

	/* 4. hwspinlock stuck contended returns -EBUSY */
	reset_env();
	g_hwlock_force_busy = true;
	g_sleep_tick_step = 5;
	init_hdev(&hdev, &pdev, &hvdev);
#ifdef HAS_HPC_OF_PARSE_NPU_ARB
	(void)hpc_of_parse_npu_arb(&hdev, &pdev);
#endif
	ret = hdev_boot(&hdev);
	EXPECT_TRUE("B2_HPC_HWLOCK_TIMEOUT",
		    ret == -EBUSY && g_hree_boot_calls == 0 && atomic_read(&hdev.power) == 0,
		    "ret=%d hree=%d pwr=%d", ret, g_hree_boot_calls, atomic_read(&hdev.power));

	/* 5. hdev_resource_release resets NPU usage back to IDLE */
	reset_env();
	init_hdev(&hdev, &pdev, &hvdev);
#ifdef HAS_HPC_OF_PARSE_NPU_ARB
	(void)hpc_of_parse_npu_arb(&hdev, &pdev);
#endif
	ret = hdev_boot(&hdev);
	EXPECT_TRUE("B2_BOOT_BEFORE_RELEASE", ret == 0 && ((g_lpis_actrl_reg >> 2) & 0x3U) == NPU_USAGE_ACPU,
		    "ret=%d reg=0x%x", ret, g_lpis_actrl_reg);
	ret = hdev_resource_release(&hdev);
	EXPECT_TRUE("B2_HPC_RESOURCE_RELEASE_IDLE",
		    ret == 0 && ((g_lpis_actrl_reg >> 2) & 0x3U) == NPU_USAGE_IDLE &&
		    atomic_read(&hdev.power) == 0,
		    "ret=%d reg=0x%x pwr=%d", ret, g_lpis_actrl_reg, atomic_read(&hdev.power));
}

struct peer_release_arg {
	struct hwspinlock *hwlock;
};

static void *peer_aon_releaser(void *arg)
{
	struct peer_release_arg *a = (struct peer_release_arg *)arg;

	usleep(1500);
	/* Release NPU from AON (BUSY -> IDLE) and drop hwlock */
	writel(0xc0000U, &g_lpis_actrl_reg);
	__atomic_store_n(&a->hwlock->locked, 0, __ATOMIC_SEQ_CST);
	return NULL;
}

static void test_tsan_concurrent_arbitration(void)
{
	struct device_node np = { .has_hwlock = true, .hwlock_id = 0x53 };
	struct platform_device pdev = { .dev = { .of_node = &np } };
	struct hpc_virtio_device hvdev = { 0 };
	struct hpc_device hdev;
	pthread_t peer;
	struct peer_release_arg parg;
	int ret;

	reset_env();
	g_sleep_real_usleep = true;
	g_lpis_actrl_reg = 0x0000a50bU; /* AON holds BUSY */
	init_hdev(&hdev, &pdev, &hvdev);
#ifdef HAS_HPC_OF_PARSE_NPU_ARB
	(void)hpc_of_parse_npu_arb(&hdev, &pdev);
#endif
	__atomic_store_n(&g_mock_hwlock.locked, 1, __ATOMIC_SEQ_CST);
	parg.hwlock = &g_mock_hwlock;
	pthread_create(&peer, NULL, peer_aon_releaser, &parg);

	ret = hdev_boot(&hdev);
	pthread_join(peer, NULL);
	EXPECT_TRUE("B2_HPC_TSAN_CONCURRENT_ACQUIRE",
		    ret == 0 && ((g_lpis_actrl_reg >> 2) & 0x3U) == NPU_USAGE_ACPU &&
		    g_hwlock_held_count == 0,
		    "ret=%d reg=0x%x held=%d", ret, g_lpis_actrl_reg, g_hwlock_held_count);
	ret = hdev_shutdown(&hdev);
	EXPECT_TRUE("B2_HPC_TSAN_CONCURRENT_SHUTDOWN",
		    ret == 0 && ((g_lpis_actrl_reg >> 2) & 0x3U) == NPU_USAGE_IDLE,
		    "ret=%d reg=0x%x", ret, g_lpis_actrl_reg);
}

int main(void)
{
	int fd_before = count_open_fds();

	test_dt_parse_and_degrade();
	test_boot_shutdown_and_rollbacks();
	test_tsan_concurrent_arbitration();

	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "fd_before=%d fd_after=%d", fd_before, fd_after);

	if (g_failures > 0) {
		fprintf(stderr, "B2_HPC_SUITE_FAILED failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("B2_HPC_SUITE_PASS fd_delta=0\n");
	return 0;
}
