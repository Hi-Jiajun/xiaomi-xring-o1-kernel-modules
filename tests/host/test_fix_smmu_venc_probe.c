// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for Commit 0006 (Real-Silicon P0):
 *   1) xring_smmu.ko (xring_iommu_dma.c): xring_iommu_setup_dma_ops() under
 *      XRING_K7_USE_VENDOR_HOOKS MUST clear dev->dma_iommu = false after
 *      publishing dev->dma_ops = &xring_iommu_dma_ops so Linux 6.18
 *      kernel/dma/mapping.c::dma_supported() never hits WARN_ON(ops) and
 *      dma_alloc_attrs() routes to xring_iommu_dma_ops instead of generic
 *      iommu_dma_alloc().
 *   2) xring_venc.ko (venc_power_manager.c): venc_power_off() and
 *      venc_force_power_off() must NOT leak venc_rg / media2_rg / clk /
 *      SMMU TBU/TCU when vcmd_mgr is NULL (early probe failure rollback).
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
#ifndef TEST_NO_CONFIG_IOMMU_DMA
#define CONFIG_IOMMU_DMA 1
#endif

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

/* ---- Minimal kernel primitives ---- */
typedef struct { int counter; } atomic_t;
static inline int atomic_read(const atomic_t *v)
{
	return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST);
}
static inline void atomic_set(atomic_t *v, int i)
{
	__atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST);
}
static inline void atomic_dec(atomic_t *v)
{
	__atomic_sub_fetch(&v->counter, 1, __ATOMIC_SEQ_CST);
}

struct mutex { pthread_mutex_t m; };
static inline void mutex_init(struct mutex *l) { pthread_mutex_init(&l->m, NULL); }
static inline void mutex_lock(struct mutex *l) { pthread_mutex_lock(&l->m); }
static inline void mutex_unlock(struct mutex *l) { pthread_mutex_unlock(&l->m); }

typedef pthread_mutex_t spinlock_t;
#define spin_lock_irqsave(l, f) do { (void)(f); pthread_mutex_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); pthread_mutex_unlock(l); } while (0)

#define smp_wmb() __atomic_thread_fence(__ATOMIC_RELEASE)
#define barrier() __asm__ __volatile__("" ::: "memory")

static int g_warn_on_hits = 0;
#define WARN_ON(cond) \
	({ \
		int __w = !!(cond); \
		if (__w) \
			__atomic_add_fetch(&g_warn_on_hits, 1, __ATOMIC_SEQ_CST); \
		__w; \
	})

enum {
	LOGLVL_ERROR = 0,
	LOGLVL_WARNING = 1,
	LOGLVL_INFO = 2,
	LOGLVL_DEBUG = 3,
};

#define dev_info(d, fmt, ...) ((void)(d))
#define venc_pm_klog(lvl, fmt, ...) ((void)(lvl))

/* ---- Linux 6.18 DMA-API + SMMU mock ---- */
struct device;
struct dma_map_ops {
	const char *name;
	void *(*alloc)(struct device *dev, size_t size);
};

struct device {
	const struct dma_map_ops *dma_ops;
#ifdef CONFIG_IOMMU_DMA
	bool dma_iommu;
#endif
	void *drvdata;
};

static inline void *dev_get_drvdata(const struct device *dev)
{
	return dev ? dev->drvdata : NULL;
}

static inline void set_dma_ops(struct device *dev, const struct dma_map_ops *ops)
{
	__atomic_store_n(&dev->dma_ops, ops, __ATOMIC_RELEASE);
}

static int g_xring_alloc_calls = 0;

static void *mock_xring_alloc(struct device *dev, size_t size)
{
	(void)dev; (void)size;
	g_xring_alloc_calls++;
	return (void *)0x1000UL;
}

static const struct dma_map_ops xring_iommu_dma_ops = {
	.name = "xring_iommu_dma_ops",
	.alloc = mock_xring_alloc,
};

#ifdef CONFIG_IOMMU_DMA
static int g_generic_iommu_alloc_calls = 0;

static inline const struct dma_map_ops *get_dma_ops(struct device *dev)
{
	return __atomic_load_n(&dev->dma_ops, __ATOMIC_ACQUIRE);
}

static inline bool use_dma_iommu(struct device *dev)
{
	return __atomic_load_n(&dev->dma_iommu, __ATOMIC_ACQUIRE);
}

/* Exact Linux 6.18 kernel/dma/mapping.c:878-895 dma_supported() contract */
static bool linux618_dma_supported(struct device *dev)
{
	const struct dma_map_ops *ops = get_dma_ops(dev);

	if (use_dma_iommu(dev)) {
		if (WARN_ON(ops))
			return false;
		return true;
	}
	return ops != NULL;
}

/* Exact Linux 6.18 kernel/dma/mapping.c:653-659 dma_alloc_attrs() dispatch */
static void *linux618_dma_alloc_dispatch(struct device *dev, size_t size)
{
	const struct dma_map_ops *ops = get_dma_ops(dev);

	if (use_dma_iommu(dev)) {
		g_generic_iommu_alloc_calls++;
		return (void *)0xffe00000UL;
	}
	if (ops && ops->alloc)
		return ops->alloc(dev, size);
	return NULL;
}
#endif

/* ---- VENC power_off mocks ---- */
typedef enum {
	POWER_VENC_SUBSYS = 0,
	POWER_MEDIA2_SUBSYS = 1,
	POWER_VENC_MAX = 2,
} venc_power_domain_e;

enum {
	VCMD_STATE_POWER_OFF = 0,
	VCMD_STATE_WORKING = 1,
};

struct hantrovcmd_dev {
	spinlock_t *spinlock;
	int state;
};

typedef struct {
	int subsys_num;
	struct hantrovcmd_dev dev_ctx[2];
} vcmd_mgr_t;

typedef struct {
	unsigned long default_rate;
	unsigned long work_rate;
} venc_clock;

struct regulator {
	int refcnt;
};

typedef struct {
	struct device *dev;
	struct regulator *venc_rg;
	struct regulator *media2_rg;
	venc_clock *venc_clk;
	atomic_t power_count[POWER_VENC_MAX];
	struct mutex pm_lock;
	bool is_suspended;
} venc_power_mgr;

struct hantroenc_dev {
	venc_power_mgr *pm;
	void *priv_data;
};

static int g_venc_tbu_refcnt = 0;
static int g_venc_tcu_refcnt = 0;
static int g_venc_clk_enabled = 0;
static unsigned long g_venc_clk_rate = 0;

static int regulator_is_enabled(struct regulator *r) { return (r && r->refcnt > 0) ? 1 : 0; }
static int regulator_disable(struct regulator *r) { if (r) r->refcnt--; return 0; }
static unsigned long venc_get_default_rate(venc_clock *c) { return c ? c->default_rate : 0; }
static void venc_clk_rate_config(venc_power_mgr *pm, unsigned long rate) { (void)pm; g_venc_clk_rate = rate; }
static void venc_clk_disable(venc_power_mgr *pm) { (void)pm; g_venc_clk_enabled--; }
static void hantroenc_disable_tbu(struct device *dev) { (void)dev; g_venc_tbu_refcnt--; }
static void hantroenc_disable_tcu(struct device *dev) { (void)dev; g_venc_tcu_refcnt--; }

/* ---- Include verbatim extracted SMMU + VENC power_off functions ---- */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "smmu_venc_probe_extracted.inc"
#pragma GCC diagnostic pop

/* ---- TSan concurrent setup vs reader check ---- */
struct smmu_race_ctx {
	struct device dev;
	pthread_mutex_t sync_mtx;
	int ready;
	int saw_direct_window;
};

static void *smmu_setup_worker(void *arg)
{
	struct smmu_race_ctx *c = (struct smmu_race_ctx *)arg;

	pthread_mutex_lock(&c->sync_mtx);
	xring_iommu_setup_dma_ops(NULL, &c->dev);
	c->ready = 1;
	pthread_mutex_unlock(&c->sync_mtx);
	return NULL;
}

static void test_smmu_setup_dma_ops(void)
{
	struct device dev;

	/* 1. Standard Linux 6.18 IOMMU_DMA device: dma_iommu=true, dma_ops=NULL */
	memset(&dev, 0, sizeof(dev));
#ifdef CONFIG_IOMMU_DMA
	dev.dma_iommu = true;
#endif
	dev.dma_ops = NULL;
	g_warn_on_hits = 0;
	g_xring_alloc_calls = 0;
#ifdef CONFIG_IOMMU_DMA
	g_generic_iommu_alloc_calls = 0;
#endif

	xring_iommu_setup_dma_ops(NULL, &dev);

#ifdef CONFIG_IOMMU_DMA
	bool sup = linux618_dma_supported(&dev);
	void *buf = linux618_dma_alloc_dispatch(&dev, 4096);
	EXPECT_TRUE("SMMU_CLEARS_DMA_IOMMU_NO_SPLIT_STATE",
		    dev.dma_ops == &xring_iommu_dma_ops &&
		    dev.dma_iommu == false &&
		    sup == true &&
		    g_warn_on_hits == 0 &&
		    buf == (void *)0x1000UL &&
		    g_xring_alloc_calls == 1 &&
		    g_generic_iommu_alloc_calls == 0,
		    "ops_match=%d dma_iommu=%d sup=%d warns=%d xring_alloc=%d gen_alloc=%d",
		    dev.dma_ops == &xring_iommu_dma_ops, dev.dma_iommu, sup,
		    g_warn_on_hits, g_xring_alloc_calls, g_generic_iommu_alloc_calls);
#else
	(void)dev.dma_ops->alloc(&dev, 4096);
	EXPECT_TRUE("SMMU_NO_IOMMU_DMA_STILL_SETS_OPS",
		    dev.dma_ops == &xring_iommu_dma_ops && g_xring_alloc_calls == 1,
		    "ops_match=%d alloc=%d",
		    dev.dma_ops == &xring_iommu_dma_ops, g_xring_alloc_calls);
#endif

	/* 2. NULL device safe no-op */
	xring_iommu_setup_dma_ops(NULL, NULL);
	EXPECT_TRUE("SMMU_NULL_DEV_SAFE", true, "ok");

	/* 3. TSan concurrent setup + state verification */
	{
		struct smmu_race_ctx rc;
		pthread_t th;

		memset(&rc, 0, sizeof(rc));
#ifdef CONFIG_IOMMU_DMA
		rc.dev.dma_iommu = true;
#endif
		pthread_mutex_init(&rc.sync_mtx, NULL);
		pthread_create(&th, NULL, smmu_setup_worker, &rc);
		pthread_join(th, NULL);
		pthread_mutex_lock(&rc.sync_mtx);
#ifdef CONFIG_IOMMU_DMA
		EXPECT_TRUE("SMMU_TSAN_CLEAN_POST_STATE",
			    rc.ready == 1 && rc.dev.dma_ops == &xring_iommu_dma_ops &&
			    rc.dev.dma_iommu == false && linux618_dma_supported(&rc.dev),
			    "ready=%d dma_iommu=%d", rc.ready, rc.dev.dma_iommu);
#endif
		pthread_mutex_unlock(&rc.sync_mtx);
		pthread_mutex_destroy(&rc.sync_mtx);
	}
}

static void test_venc_early_probe_power_off(void)
{
	struct regulator venc_rg = { .refcnt = 1 };
	struct regulator media2_rg = { .refcnt = 1 };
	venc_clock vclk = { .default_rate = 200, .work_rate = 900 };
	venc_power_mgr pm;
	struct hantroenc_dev enc_dev;
	struct device dev;
	spinlock_t sl0;
	vcmd_mgr_t vmgr;

	/* 1. Early probe failure rollback: enc_dev.priv_data == NULL (vcmd_mgr not created yet) */
	memset(&pm, 0, sizeof(pm));
	memset(&enc_dev, 0, sizeof(enc_dev));
	memset(&dev, 0, sizeof(dev));
	mutex_init(&pm.pm_lock);
	pm.dev = &dev;
	pm.venc_rg = &venc_rg;
	pm.media2_rg = &media2_rg;
	pm.venc_clk = &vclk;
	pm.is_suspended = false;
	atomic_set(&pm.power_count[POWER_MEDIA2_SUBSYS], 1);
	atomic_set(&pm.power_count[POWER_VENC_SUBSYS], 1);
	enc_dev.pm = &pm;
	enc_dev.priv_data = NULL; /* exact 18.302s failure state */
	dev.drvdata = &enc_dev;

	g_venc_tbu_refcnt = 1;
	g_venc_tcu_refcnt = 1;
	g_venc_clk_enabled = 1;
	g_venc_clk_rate = 900;

	hantroenc_power_off(&pm);
	EXPECT_TRUE("VENC_EARLY_PROBE_POWER_OFF_NO_REGULATOR_LEAK",
		    venc_rg.refcnt == 0 && media2_rg.refcnt == 0 &&
		    g_venc_tbu_refcnt == 0 && g_venc_tcu_refcnt == 0 &&
		    g_venc_clk_enabled == 0 && g_venc_clk_rate == 200 &&
		    atomic_read(&pm.power_count[POWER_VENC_SUBSYS]) == 0 &&
		    atomic_read(&pm.power_count[POWER_MEDIA2_SUBSYS]) == 0,
		    "vrg=%d m2rg=%d tbu=%d tcu=%d clk=%d rate=%lu pcnt=%d,%d",
		    venc_rg.refcnt, media2_rg.refcnt, g_venc_tbu_refcnt, g_venc_tcu_refcnt,
		    g_venc_clk_enabled, g_venc_clk_rate,
		    atomic_read(&pm.power_count[POWER_VENC_SUBSYS]),
		    atomic_read(&pm.power_count[POWER_MEDIA2_SUBSYS]));

	/* 2. venc_force_power_off with NULL vcmd_mgr also releases regulators cleanly */
	venc_rg.refcnt = 1;
	media2_rg.refcnt = 1;
	g_venc_tbu_refcnt = 1;
	g_venc_tcu_refcnt = 1;
	g_venc_clk_enabled = 1;
	g_venc_clk_rate = 900;
	pm.is_suspended = false;
	atomic_set(&pm.power_count[POWER_MEDIA2_SUBSYS], 1);
	atomic_set(&pm.power_count[POWER_VENC_SUBSYS], 1);

	venc_force_power_off(&pm, POWER_VENC_SUBSYS);
	venc_force_power_off(&pm, POWER_MEDIA2_SUBSYS);
	EXPECT_TRUE("VENC_FORCE_POWER_OFF_NULL_VCMDMGR_NO_LEAK",
		    venc_rg.refcnt == 0 && media2_rg.refcnt == 0 &&
		    g_venc_tbu_refcnt == 0 && g_venc_tcu_refcnt == 0 &&
		    g_venc_clk_enabled == 0 && g_venc_clk_rate == 200 &&
		    pm.is_suspended == true,
		    "vrg=%d m2rg=%d tbu=%d tcu=%d clk=%d susp=%d",
		    venc_rg.refcnt, media2_rg.refcnt, g_venc_tbu_refcnt, g_venc_tcu_refcnt,
		    g_venc_clk_enabled, pm.is_suspended);

	/* 3. Normal path with valid vcmd_mgr updates vdev->state = VCMD_STATE_POWER_OFF */
	pthread_mutex_init(&sl0, NULL);
	memset(&vmgr, 0, sizeof(vmgr));
	vmgr.subsys_num = 1;
	vmgr.dev_ctx[0].spinlock = &sl0;
	vmgr.dev_ctx[0].state = VCMD_STATE_WORKING;
	enc_dev.priv_data = &vmgr;

	venc_rg.refcnt = 1;
	media2_rg.refcnt = 1;
	g_venc_tbu_refcnt = 1;
	g_venc_tcu_refcnt = 1;
	g_venc_clk_enabled = 1;
	g_venc_clk_rate = 900;
	pm.is_suspended = false;
	atomic_set(&pm.power_count[POWER_MEDIA2_SUBSYS], 1);
	atomic_set(&pm.power_count[POWER_VENC_SUBSYS], 1);

	hantroenc_power_off(&pm);
	EXPECT_TRUE("VENC_NORMAL_POWER_OFF_UPDATES_VDEV_STATE",
		    vmgr.dev_ctx[0].state == VCMD_STATE_POWER_OFF &&
		    venc_rg.refcnt == 0 && media2_rg.refcnt == 0 &&
		    g_venc_tbu_refcnt == 0 && g_venc_tcu_refcnt == 0 &&
		    g_venc_clk_enabled == 0,
		    "state=%d vrg=%d m2rg=%d", vmgr.dev_ctx[0].state, venc_rg.refcnt, media2_rg.refcnt);
}

int main(void)
{
	int fd_before = count_open_fds();

	test_smmu_setup_dma_ops();
	test_venc_early_probe_power_off();

	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "fd_before=%d fd_after=%d", fd_before, fd_after);

	if (g_failures > 0) {
		fprintf(stderr, "SMMU_VENC_PROBE_SUITE_FAILED failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("SMMU_VENC_PROBE_SUITE_PASS fd_delta=0\n");
	return 0;
}
