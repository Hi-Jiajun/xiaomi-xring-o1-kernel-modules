// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for B3:
 *   fbe.ko (fbe_ca.c + model_protection.c) and xr_isp.ko (xrisp_tee_ca.c)
 *   page-level __get_free_pages() + symmetric free_pages() allocation for
 *   tee_shm_register(), eliminating Linux 6.18 SLUB folio_test_slab WARN and
 *   verifying zero kfree/free_pages mixing, order parity, boundary guards,
 *   and error rollback leak freedom.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint64_t phys_addr_t;
typedef unsigned int gfp_t;
typedef int errno_t;

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096UL
#endif
#ifndef PAGE_SHIFT
#define PAGE_SHIFT 12
#endif
#ifndef U32_MAX
#define U32_MAX ((u32)~0U)
#endif
#define EOK 0
#define GFP_KERNEL 0x0cc0U
#define __GFP_ZERO 0x0100U
#define __GFP_COMP 0x4000U
#define XRISP_CA_SHM_ORDER 7U
#define XRISP_CA_SHM_MAX_SIZE 0x64000UL
#define O_RDWR 2
#define TEE_SHM_DMA_BUF 0x02U
#define TEE_SHM_KERNEL_MAPPED 0x40U
#define TEE_IOCTL_PARAM_ATTR_TYPE_NONE 0
#define TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT 5
#define TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT 7
#define TA_CMD_LOAD_FW 1
#define TA_CMD_SMMU_UNSAFE_MMAP 2
#define TA_CMD_SMMU_UNSAFE_MUNMAP 3
#define TA_SMMU_MMAP_TYPE_FIX_IOVA 1
#define TA_SMMU_MMAP_TYPE_FREE_IOVA 2
#define FIRMWARE_LOAD_SIZE 0x10000U
#define FIRMWARE_BOOT_ADDR 0x80000000UL
#define XR_DMABUF_KERNEL_ISP_CA 1
#define CA_KMALLOC_RETRY_TIMES 3
#define CA_KMALLOC_RETRY_DELAY_MS 3

#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define PAGE_ALIGN(x) (((unsigned long)(x) + PAGE_SIZE - 1UL) & ~(PAGE_SIZE - 1UL))

static inline unsigned int get_order(unsigned long size)
{
	unsigned int order = 0;
	unsigned long pages;

	if (size == 0)
		return 0;
	pages = (size - 1) >> PAGE_SHIFT;
	while (pages) {
		pages >>= 1;
		order++;
	}
	return order;
}

static inline bool IS_ERR(const void *ptr)
{
	return (unsigned long)ptr >= (unsigned long)-4095L;
}
static inline bool IS_ERR_OR_NULL(const void *ptr)
{
	return !ptr || IS_ERR(ptr);
}
static inline void *ERR_PTR(long err)
{
	return (void *)err;
}

/* ---- Failure collector ---- */
static int g_failures = 0;
static pthread_mutex_t g_fail_mtx = PTHREAD_MUTEX_INITIALIZER;

static void record_failure(const char *tag, const char *fmt, ...)
{
	va_list ap;

	pthread_mutex_lock(&g_fail_mtx);
	fprintf(stderr, "[FAIL] %s: ", tag);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	g_failures++;
	pthread_mutex_unlock(&g_fail_mtx);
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

/* ---- Strict allocator tracker: distinguishes SLAB vs PAGE + exact order ---- */
enum alloc_kind {
	ALLOC_FREE = 0,
	ALLOC_SLAB = 1,
	ALLOC_PAGES = 2,
};

struct alloc_rec {
	void *ptr;
	size_t bytes;
	unsigned int order;
	gfp_t gfp;
	enum alloc_kind kind;
};

#define MAX_ALLOC_RECS 256
static struct alloc_rec g_recs[MAX_ALLOC_RECS];
static pthread_mutex_t g_alloc_mtx = PTHREAD_MUTEX_INITIALIZER;
static int g_live_slabs = 0;
static int g_live_pages = 0;
static int g_slab_tee_shm_warns = 0;
static int g_mix_free_errors = 0;
static int g_order_mismatch_errors = 0;
static int g_unzeroed_page_errors = 0;
static int g_fail_page_alloc_countdown = 0;
static int g_fail_tee_shm_reg = 0;
static int g_fail_memcpy_s = 0;
static int g_live_tee_shms = 0;
static int g_msleep_calls = 0;
static int g_unaligned_tee_shm_len = 0;
static unsigned int g_last_page_order = 0;
static gfp_t g_last_page_gfp = 0;

static void reset_tracker(void)
{
	pthread_mutex_lock(&g_alloc_mtx);
	memset(g_recs, 0, sizeof(g_recs));
	g_live_slabs = 0;
	g_live_pages = 0;
	g_slab_tee_shm_warns = 0;
	g_mix_free_errors = 0;
	g_order_mismatch_errors = 0;
	g_unzeroed_page_errors = 0;
	g_fail_page_alloc_countdown = 0;
	g_fail_tee_shm_reg = 0;
	g_fail_memcpy_s = 0;
	g_live_tee_shms = 0;
	g_msleep_calls = 0;
	g_unaligned_tee_shm_len = 0;
	g_last_page_order = 0;
	g_last_page_gfp = 0;
	pthread_mutex_unlock(&g_alloc_mtx);
}

static void record_alloc(void *ptr, size_t bytes, unsigned int order, gfp_t gfp, enum alloc_kind kind)
{
	pthread_mutex_lock(&g_alloc_mtx);
	for (int i = 0; i < MAX_ALLOC_RECS; i++) {
		if (g_recs[i].kind == ALLOC_FREE) {
			g_recs[i].ptr = ptr;
			g_recs[i].bytes = bytes;
			g_recs[i].order = order;
			g_recs[i].gfp = gfp;
			g_recs[i].kind = kind;
			if (kind == ALLOC_SLAB)
				g_live_slabs++;
			else
				g_live_pages++;
			pthread_mutex_unlock(&g_alloc_mtx);
			return;
		}
	}
	pthread_mutex_unlock(&g_alloc_mtx);
	record_failure("B3_TRACKER_FULL", "too many live allocations");
}

static void *kzalloc(size_t size, gfp_t flags)
{
	void *p;

	if (size == 0)
		return NULL;
	p = calloc(1, size);
	if (p)
		record_alloc(p, size, 0, flags, ALLOC_SLAB);
	return p;
}

static void kfree(const void *ptr)
{
	if (!ptr)
		return;
	pthread_mutex_lock(&g_alloc_mtx);
	for (int i = 0; i < MAX_ALLOC_RECS; i++) {
		if (g_recs[i].kind != ALLOC_FREE && g_recs[i].ptr == ptr) {
			if (g_recs[i].kind != ALLOC_SLAB) {
				g_mix_free_errors++;
			} else {
				g_live_slabs--;
			}
			g_recs[i].kind = ALLOC_FREE;
			g_recs[i].ptr = NULL;
			pthread_mutex_unlock(&g_alloc_mtx);
			free((void *)ptr);
			return;
		}
	}
	g_mix_free_errors++;
	pthread_mutex_unlock(&g_alloc_mtx);
}

static unsigned long __get_free_pages(gfp_t gfp_mask, unsigned int order)
{
	size_t bytes = PAGE_SIZE << order;
	void *p = NULL;

	pthread_mutex_lock(&g_alloc_mtx);
	if (g_fail_page_alloc_countdown > 0) {
		g_fail_page_alloc_countdown--;
		pthread_mutex_unlock(&g_alloc_mtx);
		return 0;
	}
	if (!(gfp_mask & __GFP_ZERO))
		g_unzeroed_page_errors++;
	g_last_page_order = order;
	g_last_page_gfp = gfp_mask;
	pthread_mutex_unlock(&g_alloc_mtx);

	if (posix_memalign(&p, PAGE_SIZE, bytes) != 0 || !p)
		return 0;
	if (gfp_mask & __GFP_ZERO)
		memset(p, 0, bytes);
	else
		memset(p, 0xaa, bytes);
	record_alloc(p, bytes, order, gfp_mask, ALLOC_PAGES);
	return (unsigned long)p;
}

static void free_pages(unsigned long addr, unsigned int order)
{
	void *ptr = (void *)addr;

	if (!ptr)
		return;
	pthread_mutex_lock(&g_alloc_mtx);
	for (int i = 0; i < MAX_ALLOC_RECS; i++) {
		if (g_recs[i].kind != ALLOC_FREE && g_recs[i].ptr == ptr) {
			if (g_recs[i].kind != ALLOC_PAGES)
				g_mix_free_errors++;
			else {
				if (g_recs[i].order != order)
					g_order_mismatch_errors++;
				g_live_pages--;
			}
			g_recs[i].kind = ALLOC_FREE;
			g_recs[i].ptr = NULL;
			pthread_mutex_unlock(&g_alloc_mtx);
			free(ptr);
			return;
		}
	}
	g_mix_free_errors++;
	pthread_mutex_unlock(&g_alloc_mtx);
}

static inline unsigned long get_zeroed_page(gfp_t gfp_mask)
{
	return __get_free_pages(gfp_mask | __GFP_ZERO, 0);
}

static inline void free_page(unsigned long addr)
{
	free_pages(addr, 0);
}

/* ---- TEE & ISP mocks ---- */
struct tee_context { int id; };
struct tee_shm { unsigned long va; size_t size; };
struct tee_ioctl_invoke_arg {
	u32 func;
	u32 session;
	u32 num_params;
	u32 ret;
	u32 ret_origin;
};
struct tee_param_memref {
	struct tee_shm *shm;
	size_t size;
	size_t shm_offs;
};
struct tee_param {
	u64 attr;
	union {
		struct tee_param_memref memref;
	} u;
};

static struct tee_shm *tee_shm_register(struct tee_context *ctx,
					unsigned long addr, size_t length, u32 flags)
{
	struct tee_shm *shm;

	(void)ctx; (void)flags;
	pthread_mutex_lock(&g_alloc_mtx);
	if (g_fail_tee_shm_reg) {
		pthread_mutex_unlock(&g_alloc_mtx);
		return ERR_PTR(-ENOMEM);
	}
	bool found = false;
	for (int i = 0; i < MAX_ALLOC_RECS; i++) {
		if (g_recs[i].kind != ALLOC_FREE && g_recs[i].ptr == (void *)addr) {
			found = true;
			if (g_recs[i].kind == ALLOC_SLAB)
				g_slab_tee_shm_warns++;
			break;
		}
	}
	if (!found)
		g_slab_tee_shm_warns++;
	if ((length & (PAGE_SIZE - 1)) != 0)
		g_unaligned_tee_shm_len++;
	g_live_tee_shms++;
	pthread_mutex_unlock(&g_alloc_mtx);

	shm = calloc(1, sizeof(*shm));
	shm->va = addr;
	shm->size = length;
	return shm;
}

static void tee_shm_free(struct tee_shm *shm)
{
	if (!shm || IS_ERR(shm))
		return;
	pthread_mutex_lock(&g_alloc_mtx);
	g_live_tee_shms--;
	pthread_mutex_unlock(&g_alloc_mtx);
	free(shm);
}

static int tee_client_invoke_func(struct tee_context *ctx,
				  struct tee_ioctl_invoke_arg *arg,
				  struct tee_param *params)
{
	(void)ctx; (void)params;
	arg->ret = 0;
	return 0;
}

static errno_t memcpy_s(void *dest, size_t destMax, const void *src, size_t count)
{
	if (g_fail_memcpy_s || !dest || !src || count > destMax)
		return -EINVAL;
	memcpy(dest, src, count);
	return EOK;
}

static void msleep(unsigned int ms)
{
	(void)ms;
	__atomic_add_fetch(&g_msleep_calls, 1, __ATOMIC_SEQ_CST);
}

#define pr_err(fmt, ...) ((void)0)
#define XRISP_PR_ERROR(fmt, ...) ((void)0)
#define XRISP_PR_WARN(fmt, ...) ((void)0)
#define XRISP_PR_INFO(fmt, ...) ((void)0)
#define XRISP_PR_DEBUG(fmt, ...) ((void)0)

struct mutex { pthread_mutex_t m; };
static inline void mutex_lock(struct mutex *l) { pthread_mutex_lock(&l->m); }
static inline void mutex_unlock(struct mutex *l) { pthread_mutex_unlock(&l->m); }

struct dma_buf { int id; };
struct dma_heap { int id; };
struct scatterlist {
	phys_addr_t pa;
	unsigned int length;
};
struct sg_table {
	struct scatterlist *sgl;
	unsigned int nents;
};
struct sg_table_pa {
	phys_addr_t paddr;
	uint32_t len;
};
struct ta_xrisp_load_info {
	uint32_t sfd;
	uint32_t size;
	uint64_t iova;
	uint32_t fs_load;
};
struct ta_dma_buf_nonsec_info {
	uint32_t mmap_type;
	uint64_t iova;
};
struct xrisp_ca_private {
	struct tee_context *ctx;
	uint32_t session;
	int mode;
	uint32_t sfd;
	uint32_t load_size;
	struct dma_buf *load_buf;
	struct dma_heap *sec_heap;
	struct mutex nsbuf_map_mtx;
	struct sg_table_pa *ca_shm;
};

#define for_each_sg(sgl, sg, nents, i) \
	for ((i) = 0, (sg) = (sgl); (i) < (int)(nents); (i)++, (sg)++)
static inline phys_addr_t sg_phys(struct scatterlist *sg) { return sg->pa; }

static struct tee_context g_isp_ctx = { .id = 1 };
static struct dma_heap g_isp_heap = { .id = 1 };
static struct dma_buf g_isp_dmabuf = { .id = 7 };
static struct xrisp_ca_private g_isp_pvt_inst = {
	.ctx = &g_isp_ctx,
	.session = 1,
	.mode = 1,
	.sec_heap = &g_isp_heap,
	.nsbuf_map_mtx = { .m = PTHREAD_MUTEX_INITIALIZER },
};

static struct xrisp_ca_private *xrisp_ca_get_prvdata(void) { return &g_isp_pvt_inst; }
static bool isp_in_secmode(void) { return true; }
static struct dma_buf *dma_heap_buffer_alloc(struct dma_heap *h, size_t len, unsigned int f, unsigned int hf)
{
	(void)h; (void)len; (void)f; (void)hf;
	return &g_isp_dmabuf;
}
static void dma_heap_buffer_free(struct dma_buf *b) { (void)b; }
static void xr_dmabuf_kernel_account(struct dma_buf *b, int k) { (void)b; (void)k; }
static void xr_dmabuf_kernel_unaccount(struct dma_buf *b, int k) { (void)b; (void)k; }
static u32 xr_dmabuf_helper_get_sfd(struct dma_buf *b) { (void)b; return 99; }

/* ---- Include verbatim extracted B3 functions ---- */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "b3_page_alloc_extracted.inc"
#pragma GCC diagnostic pop

static void test_fbe_and_model_protection(void)
{
	struct tee_context ctx = { .id = 1 };
	u8 sample[76];
	u8 *buf = NULL;
	struct tee_shm *shm = NULL;
	int ret;

	memset(sample, 0x5a, sizeof(sample));

	/* 1. FBE alloc_shared_mem + free_shared_mem: zero SLAB WARN, exact order, zero leak */
	reset_tracker();
	ret = fbe_alloc_shared_mem(&ctx, sample, sizeof(sample), &buf, &shm);
	EXPECT_TRUE("B3_FBE_PAGE_ALLOC_NO_SLAB_WARN",
		    ret == 0 && buf != NULL && (((unsigned long)buf) & (PAGE_SIZE - 1)) == 0 &&
		    g_slab_tee_shm_warns == 0 && g_live_pages == 1 && g_live_slabs == 0 &&
		    memcmp(buf, sample, sizeof(sample)) == 0 && buf[sizeof(sample)] == 0,
		    "ret=%d slab_warns=%d pages=%d slabs=%d",
		    ret, g_slab_tee_shm_warns, g_live_pages, g_live_slabs);
	fbe_free_shared_mem_wrap(buf, sizeof(sample), shm);
	EXPECT_TRUE("B3_FBE_FREE_PARITY",
		    g_live_pages == 0 && g_live_slabs == 0 && g_live_tee_shms == 0 &&
		    g_mix_free_errors == 0 && g_order_mismatch_errors == 0 && g_unzeroed_page_errors == 0,
		    "pages=%d slabs=%d shms=%d mix=%d ord=%d unzero=%d",
		    g_live_pages, g_live_slabs, g_live_tee_shms,
		    g_mix_free_errors, g_order_mismatch_errors, g_unzeroed_page_errors);

	/* 2. Multi-page order=1 allocation (4097 bytes -> 8192 bytes) */
	reset_tracker();
	buf = NULL; shm = NULL;
	ret = fbe_alloc_shared_mem(&ctx, NULL, 4097, &buf, &shm);
	EXPECT_TRUE("B3_FBE_ORDER1_ALLOC", ret == 0 && g_slab_tee_shm_warns == 0 && g_live_pages == 1,
		    "ret=%d warns=%d pages=%d", ret, g_slab_tee_shm_warns, g_live_pages);
	fbe_free_shared_mem_wrap(buf, 4097, shm);
	EXPECT_TRUE("B3_FBE_ORDER1_FREE",
		    g_live_pages == 0 && g_mix_free_errors == 0 && g_order_mismatch_errors == 0,
		    "pages=%d mix=%d ord=%d", g_live_pages, g_mix_free_errors, g_order_mismatch_errors);

	/* 3. Size=0 & U32_MAX overflow boundary rejection */
	reset_tracker();
	buf = NULL; shm = NULL;
	ret = fbe_alloc_shared_mem(&ctx, NULL, 0, &buf, &shm);
	int ret_ovf = fbe_alloc_shared_mem(&ctx, NULL, U32_MAX, &buf, &shm);
	EXPECT_TRUE("B3_FBE_BOUNDARY_GUARD",
		    ret == -EINVAL && ret_ovf == -EINVAL && g_live_pages == 0 && g_live_slabs == 0,
		    "ret0=%d ret_ovf=%d pages=%d slabs=%d", ret, ret_ovf, g_live_pages, g_live_slabs);

	/* 4. tee_shm_register error rollback frees pages cleanly */
	reset_tracker();
	g_fail_tee_shm_reg = 1;
	buf = NULL; shm = NULL;
	ret = fbe_alloc_shared_mem(&ctx, sample, sizeof(sample), &buf, &shm);
	EXPECT_TRUE("B3_FBE_SHM_REG_ERR_ROLLBACK",
		    ret == -EINVAL && g_live_pages == 0 && g_mix_free_errors == 0 &&
		    g_order_mismatch_errors == 0,
		    "ret=%d pages=%d mix=%d ord=%d", ret, g_live_pages, g_mix_free_errors, g_order_mismatch_errors);

	/* 5. model_protection alloc/free + memcpy_s error rollback */
	reset_tracker();
	buf = NULL; shm = NULL;
	ret = mp_alloc_shared_mem(&ctx, sample, sizeof(sample), &buf, &shm);
	EXPECT_TRUE("B3_MP_PAGE_ALLOC_NO_SLAB_WARN",
		    ret == 0 && g_slab_tee_shm_warns == 0 && g_live_pages == 1 && g_live_slabs == 0,
		    "ret=%d warns=%d pages=%d slabs=%d", ret, g_slab_tee_shm_warns, g_live_pages, g_live_slabs);
	mp_free_shared_mem_wrap(buf, sizeof(sample), shm);
	EXPECT_TRUE("B3_MP_FREE_PARITY",
		    g_live_pages == 0 && g_live_tee_shms == 0 && g_mix_free_errors == 0 &&
		    g_order_mismatch_errors == 0,
		    "pages=%d shms=%d mix=%d ord=%d", g_live_pages, g_live_tee_shms, g_mix_free_errors, g_order_mismatch_errors);

	reset_tracker();
	g_fail_memcpy_s = 1;
	buf = NULL; shm = NULL;
	ret = mp_alloc_shared_mem(&ctx, sample, sizeof(sample), &buf, &shm);
	EXPECT_TRUE("B3_MP_MEMCPY_ERR_ROLLBACK",
		    ret != 0 && g_live_pages == 0 && g_live_tee_shms == 0 && g_mix_free_errors == 0,
		    "ret=%d pages=%d shms=%d mix=%d", ret, g_live_pages, g_live_tee_shms, g_mix_free_errors);
}

static void test_xrisp_tee_ca(void)
{
	struct scatterlist sgl[3] = {
		{ .pa = 0x10000000, .length = 4096 },
		{ .pa = 0x10002000, .length = 8192 },
		{ .pa = 0x10008000, .length = 4096 },
	};
	struct sg_table sgt = { .sgl = sgl, .nents = 3 };
	uint64_t iova = 0x20000000ULL;
	int ret;

	/* 1. xrisp_sec_fw_load */
	reset_tracker();
	g_isp_pvt_inst.ca_shm = NULL;
	ret = xrisp_sec_fw_load();
	EXPECT_TRUE("B3_ISP_FW_LOAD_PAGE_ALLOC",
		    ret == 0 && g_slab_tee_shm_warns == 0 && g_live_pages == 0 &&
		    g_live_slabs == 0 && g_live_tee_shms == 0 &&
		    g_mix_free_errors == 0 && g_order_mismatch_errors == 0 &&
		    g_unaligned_tee_shm_len == 0,
		    "ret=%d warns=%d pages=%d slabs=%d mix=%d ord=%d unalign=%d",
		    ret, g_slab_tee_shm_warns, g_live_pages, g_live_slabs,
		    g_mix_free_errors, g_order_mismatch_errors, g_unaligned_tee_shm_len);

	/* 2. xrisp_ns_cmabuf_ssmmu_map_core (exercises both sg_pa + nsmap_info!) */
	reset_tracker();
	ret = xrisp_ns_cmabuf_ssmmu_map_core(0x40000000, 4096, &iova, true);
	EXPECT_TRUE("B3_ISP_CMABUF_PAGE_ALLOC",
		    ret == 0 && g_slab_tee_shm_warns == 0 && g_live_pages == 0 &&
		    g_live_slabs == 0 && g_live_tee_shms == 0 &&
		    g_mix_free_errors == 0 && g_order_mismatch_errors == 0 &&
		    g_unaligned_tee_shm_len == 0,
		    "ret=%d warns=%d pages=%d mix=%d ord=%d unalign=%d",
		    ret, g_slab_tee_shm_warns, g_live_pages, g_mix_free_errors,
		    g_order_mismatch_errors, g_unaligned_tee_shm_len);

#ifdef HAS_XRISP_CA_SHM_RESERVE
	/* 2b. NULL fixiova rejected safely */
	reset_tracker();
	ret = xrisp_ns_cmabuf_ssmmu_map_core(0x40000000, 4096, NULL, true);
	EXPECT_TRUE("B3_ISP_CMABUF_NULL_IOVA",
		    ret == -EINVAL && g_live_pages == 0 && g_live_slabs == 0,
		    "ret=%d pages=%d slabs=%d", ret, g_live_pages, g_live_slabs);

	/* 2c. dmabuf map without reserved ca_shm rejected cleanly */
	reset_tracker();
	g_isp_pvt_inst.ca_shm = NULL;
	ret = xrisp_ns_dmabuf_ssmmu_map_core(&sgt, &iova, TA_SMMU_MMAP_TYPE_FIX_IOVA, true);
	EXPECT_TRUE("B3_ISP_DMABUF_NULL_CA_SHM",
		    ret == -ENOMEM && g_live_pages == 0 && g_live_slabs == 0,
		    "ret=%d pages=%d slabs=%d", ret, g_live_pages, g_live_slabs);

	/* 3. xrisp_ca_shm_reserve (order=7, __GFP_COMP|__GFP_ZERO) + dmabuf map + zero wipe */
	reset_tracker();
	g_fail_page_alloc_countdown = 1;
	ret = xrisp_ca_shm_reserve(&g_isp_pvt_inst);
	EXPECT_TRUE("B3_ISP_CA_SHM_RESERVE",
		    ret == 0 && g_isp_pvt_inst.ca_shm != NULL && g_live_pages == 1 &&
		    g_last_page_order == XRISP_CA_SHM_ORDER &&
		    (g_last_page_gfp & (__GFP_ZERO | __GFP_COMP)) == (__GFP_ZERO | __GFP_COMP) &&
		    g_msleep_calls == 1,
		    "ret=%d shm=%p pages=%d ord=%u gfp=0x%x msleep=%d",
		    ret, (void *)g_isp_pvt_inst.ca_shm, g_live_pages,
		    g_last_page_order, g_last_page_gfp, g_msleep_calls);

	ret = xrisp_ns_dmabuf_ssmmu_map_core(&sgt, &iova, TA_SMMU_MMAP_TYPE_FIX_IOVA, true);
	EXPECT_TRUE("B3_ISP_DMABUF_PAGE_ALLOC",
		    ret == 0 && g_slab_tee_shm_warns == 0 && g_live_pages == 1 &&
		    g_live_slabs == 0 && g_live_tee_shms == 0 &&
		    g_mix_free_errors == 0 && g_order_mismatch_errors == 0 &&
		    g_unaligned_tee_shm_len == 0 &&
		    g_isp_pvt_inst.ca_shm[0].paddr == 0 && g_isp_pvt_inst.ca_shm[2].len == 0,
		    "ret=%d warns=%d pages=%d mix=%d ord=%d unalign=%d",
		    ret, g_slab_tee_shm_warns, g_live_pages, g_mix_free_errors,
		    g_order_mismatch_errors, g_unaligned_tee_shm_len);

	/* 4. Retry on transient page OOM (fails once, succeeds on retry 2) */
	g_msleep_calls = 0;
	g_fail_page_alloc_countdown = 1;
	ret = xrisp_sec_fw_load();
	EXPECT_TRUE("B3_ISP_RETRY_ON_TRANSIENT_OOM",
		    ret == 0 && g_msleep_calls == 1 && g_slab_tee_shm_warns == 0 &&
		    g_live_pages == 1 && g_mix_free_errors == 0,
		    "ret=%d msleep=%d warns=%d pages=%d", ret, g_msleep_calls, g_slab_tee_shm_warns, g_live_pages);

	/* 5. Zero nents & overflow nents rejected safely */
	sgt.nents = 0;
	ret = xrisp_ns_dmabuf_ssmmu_map_core(&sgt, &iova, TA_SMMU_MMAP_TYPE_FIX_IOVA, true);
	EXPECT_TRUE("B3_ISP_ZERO_NENTS_GUARD",
		    ret == -EINVAL && g_live_pages == 1 && g_live_slabs == 0,
		    "ret=%d pages=%d slabs=%d", ret, g_live_pages, g_live_slabs);

	sgt.nents = (unsigned int)(XRISP_CA_SHM_MAX_SIZE / sizeof(struct sg_table_pa)) + 1U;
	int ret_over = xrisp_ns_dmabuf_ssmmu_map_core(&sgt, &iova, TA_SMMU_MMAP_TYPE_FIX_IOVA, true);
	sgt.nents = U32_MAX;
	int ret_u32 = xrisp_ns_dmabuf_ssmmu_map_core(&sgt, &iova, TA_SMMU_MMAP_TYPE_FIX_IOVA, true);
	EXPECT_TRUE("B3_ISP_OVERFLOW_NENTS_GUARD",
		    ret_over == -ENOMEM && ret_u32 == -ENOMEM && g_live_pages == 1 && g_live_slabs == 0,
		    "ret_over=%d ret_u32=%d pages=%d", ret_over, ret_u32, g_live_pages);

	/* 6. xrisp_ca_shm_free symmetric order=7 release */
	xrisp_ca_shm_free(&g_isp_pvt_inst);
	EXPECT_TRUE("B3_ISP_CA_SHM_FREE",
		    g_isp_pvt_inst.ca_shm == NULL && g_live_pages == 0 &&
		    g_order_mismatch_errors == 0 && g_mix_free_errors == 0,
		    "shm=%p pages=%d ord=%d mix=%d",
		    (void *)g_isp_pvt_inst.ca_shm, g_live_pages, g_order_mismatch_errors, g_mix_free_errors);
#else
	/* 3. xrisp_ns_dmabuf_ssmmu_map_core (exercises sgt_pa + nsmap_info!) */
	reset_tracker();
	ret = xrisp_ns_dmabuf_ssmmu_map_core(&sgt, &iova, TA_SMMU_MMAP_TYPE_FIX_IOVA, true);
	EXPECT_TRUE("B3_ISP_DMABUF_PAGE_ALLOC",
		    ret == 0 && g_slab_tee_shm_warns == 0 && g_live_pages == 0 &&
		    g_live_slabs == 0 && g_live_tee_shms == 0 &&
		    g_mix_free_errors == 0 && g_order_mismatch_errors == 0,
		    "ret=%d warns=%d pages=%d mix=%d ord=%d",
		    ret, g_slab_tee_shm_warns, g_live_pages, g_mix_free_errors, g_order_mismatch_errors);

	/* 4. Retry on transient page OOM (fails once, succeeds on retry 2) */
	reset_tracker();
	g_fail_page_alloc_countdown = 1;
	ret = xrisp_sec_fw_load();
	EXPECT_TRUE("B3_ISP_RETRY_ON_TRANSIENT_OOM",
		    ret == 0 && g_msleep_calls == 1 && g_slab_tee_shm_warns == 0 &&
		    g_live_pages == 0 && g_mix_free_errors == 0,
		    "ret=%d msleep=%d warns=%d pages=%d", ret, g_msleep_calls, g_slab_tee_shm_warns, g_live_pages);

	/* 5. Zero nents rejected safely */
	reset_tracker();
	sgt.nents = 0;
	ret = xrisp_ns_dmabuf_ssmmu_map_core(&sgt, &iova, TA_SMMU_MMAP_TYPE_FIX_IOVA, true);
	EXPECT_TRUE("B3_ISP_ZERO_NENTS_GUARD",
		    ret == -ENOMEM && g_live_pages == 0 && g_live_slabs == 0,
		    "ret=%d pages=%d slabs=%d", ret, g_live_pages, g_live_slabs);
#endif
}

static void *tsan_worker(void *arg)
{
	int id = *(int *)arg;
	struct tee_context ctx = { .id = id + 1 };
	u8 data[64];

	memset(data, (int)(0x10 + id), sizeof(data));
	for (int iter = 0; iter < 8; iter++) {
		u8 *buf = NULL;
		struct tee_shm *shm = NULL;
		int r = fbe_alloc_shared_mem(&ctx, data, sizeof(data), &buf, &shm);
		if (r == 0)
			fbe_free_shared_mem_wrap(buf, sizeof(data), shm);
		uint64_t iova = 0x30000000ULL + (uint64_t)id * 0x10000ULL;
		(void)xrisp_ns_cmabuf_ssmmu_map_core(0x50000000, 4096, &iova, true);
#ifdef HAS_XRISP_CA_SHM_RESERVE
		struct scatterlist sgl[2] = {
			{ .pa = 0x60000000ULL + (uint64_t)id * 0x2000ULL, .length = 4096 },
			{ .pa = 0x60001000ULL + (uint64_t)id * 0x2000ULL, .length = 4096 },
		};
		struct sg_table sgt = { .sgl = sgl, .nents = 2 };
		(void)xrisp_ns_dmabuf_ssmmu_map_core(&sgt, &iova, TA_SMMU_MMAP_TYPE_FIX_IOVA, true);
#endif
	}
	return NULL;
}

static void test_tsan_parallel(void)
{
	pthread_t th[4];
	int ids[4] = { 0, 1, 2, 3 };

	reset_tracker();
#ifdef HAS_XRISP_CA_SHM_RESERVE
	int rsv = xrisp_ca_shm_reserve(&g_isp_pvt_inst);
	EXPECT_TRUE("B3_TSAN_CA_SHM_RESERVE", rsv == 0, "rsv=%d", rsv);
#endif
	for (int i = 0; i < 4; i++)
		pthread_create(&th[i], NULL, tsan_worker, &ids[i]);
	for (int i = 0; i < 4; i++)
		pthread_join(th[i], NULL);
#ifdef HAS_XRISP_CA_SHM_RESERVE
	xrisp_ca_shm_free(&g_isp_pvt_inst);
#endif

	EXPECT_TRUE("B3_TSAN_PARALLEL_ZERO_WARN_ZERO_LEAK",
		    g_slab_tee_shm_warns == 0 && g_live_pages == 0 && g_live_slabs == 0 &&
		    g_live_tee_shms == 0 && g_mix_free_errors == 0 && g_order_mismatch_errors == 0,
		    "warns=%d pages=%d slabs=%d shms=%d mix=%d ord=%d",
		    g_slab_tee_shm_warns, g_live_pages, g_live_slabs,
		    g_live_tee_shms, g_mix_free_errors, g_order_mismatch_errors);
}

int main(void)
{
	int fd_before = count_open_fds();

	test_fbe_and_model_protection();
	test_xrisp_tee_ca();
	test_tsan_parallel();

	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "fd_before=%d fd_after=%d", fd_before, fd_after);

	if (g_failures > 0) {
		fprintf(stderr, "B3_PAGE_ALLOC_SUITE_FAILED failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("B3_PAGE_ALLOC_SUITE_PASS fd_delta=0\n");
	return 0;
}
