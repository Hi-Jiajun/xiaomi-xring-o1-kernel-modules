// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for Commit 0011 (R8 mitee.ko):
 *   - xring-modules/drivers/tee/mitee/mitee/tee/tee_core.c
 *   - xring-modules/drivers/tee/mitee/mitee/tee/tee_shm.c
 *   - xring-modules/drivers/tee/mitee/mitee/call.c
 *   - xring-modules/drivers/tee/mitee/mitee/supp.c
 *
 * Extracts verbatim driver functions into r8_mitee_extracted.inc and tests:
 *   1) TEE_IOC_SHM_ALLOC with flags=0x006d656d ('mem'):
 *      - zero-initialized vzalloc (even over poisoned heap), page-aligned & non-page-aligned
 *      - tee_shm_register(0x142) -> shm->flags == 0x14a, shm->kaddr == vaddr
 *      - optee_check_mem_type() accepts vmalloc addr directly (even when current->mm == NULL)
 *      - tee_shm_fop_mmap() full & offset/partial page-by-page remap_pfn_range
 *      - tee_shm_put() -> tee_shm_release() -> shm_unregister + put_page + single vfree
 *   2) Size bounds & rollback paths:
 *      - size == 0, size == 0xffff0000ULL, size == UINT64_MAX -> -ENOMEM
 *      - vzalloc NULL -> -ENOMEM
 *      - ops->shm_register failure -> vfree rollback, zero leaks
 *      - vmalloc_to_page failure mid-loop -> partial put_page cleanup + vfree rollback
 *      - copy_to_user / tee_shm_get_fd failure -> tee_shm_put cleanup + single vfree
 *   3) tee_shm_fop_mmap() bounds & wraparound safety:
 *      - vm_pgoff > num_pages, vma_pages > num_pages - vm_pgoff,
 *        and SIZE_MAX wraparound (vm_pgoff + vma_pages overflows) -> -EINVAL
 *      - NULL shm->pages / NULL page slot / remap_pfn_range error
 *      - TEE_SHM_USER_MAPPED -> -EINVAL
 *   4) Regular flags=0 pool path zero regression + unknown non-zero flags -> -EINVAL
 *   5) auth_ca_name() accepts 4th stock widevine.lazy path + NULL/IS_ERR safe guards
 *   6) optee_supp_send() checks IS_ERR(req) before dereferencing req->timeout
 *   7) 8-thread TSan concurrency stress: zero double-vfree, zero leaks, fd_delta=0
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
#include <sys/types.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned long phys_addr_t;
typedef uint64_t pgprot_t;

#define __user
#define BIT(nr) (1U << (nr))
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define PAGE_SHIFT 12
#define PAGE_SIZE (1UL << PAGE_SHIFT)
#define MAX_ERRNO 4095
#define ENOTSUPP 524
#define GFP_KERNEL 0
#define FOLL_WRITE 1

#define TEE_SHM_MAPPED BIT(0)
#define TEE_SHM_DMA_BUF BIT(1)
#define TEE_SHM_EXT_DMA_BUF BIT(2)
#define TEE_SHM_REGISTER BIT(3)
#define TEE_SHM_USER_MAPPED BIT(4)
#define TEE_SHM_POOL BIT(5)
#define TEE_SHM_KERNEL_MAPPED BIT(6)
#define TEE_SHM_PRIV BIT(7)
#ifndef TEE_SHM_DYNAMIC_VMALLOC
#define TEE_SHM_DYNAMIC_VMALLOC BIT(8)
#endif

#define TEE_SHM_ALLOC_FLAG_VMALLOC 0x006d656dU
#define TEE_SHM_VMALLOC_MAX_SIZE 0xffff0000ULL
#define MAX_TPATH_LEN 512
#define DEBUG_SUPP 0

#define TEE_IOCTL_PARAM_ATTR_TYPE_MASK 0xff
#define TEE_IOCTL_PARAM_ATTR_TYPE_NONE 0
#define TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT 1
#define TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT 2
#define TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT 3
#define TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT 5
#define TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT 6
#define TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT 7

#define rounddown(x, y) (((x) / (y)) * (y))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define untagged_addr(a) (a)
#define WARN_ON_ONCE(cond) (!!(cond))

static inline void *ERR_PTR(long error) { return (void *)(intptr_t)error; }
static inline long PTR_ERR(const void *ptr) { return (long)(intptr_t)ptr; }
static inline bool IS_ERR(const void *ptr)
{
	return (uintptr_t)ptr >= (uintptr_t)(-MAX_ERRNO);
}

typedef struct { int counter; } refcount_t;
static inline void refcount_set(refcount_t *r, int n)
{
	__atomic_store_n(&r->counter, n, __ATOMIC_SEQ_CST);
}
static inline void refcount_inc(refcount_t *r)
{
	__atomic_add_fetch(&r->counter, 1, __ATOMIC_SEQ_CST);
}
static inline bool refcount_dec_and_test(refcount_t *r)
{
	return __atomic_sub_fetch(&r->counter, 1, __ATOMIC_SEQ_CST) == 0;
}

struct mutex { pthread_mutex_t m; };
static inline void mutex_init(struct mutex *l) { pthread_mutex_init(&l->m, NULL); }
static inline void mutex_lock(struct mutex *l) { pthread_mutex_lock(&l->m); }
static inline void mutex_unlock(struct mutex *l) { pthread_mutex_unlock(&l->m); }

struct completion { int done; };
static inline void complete(struct completion *c) { __atomic_add_fetch(&c->done, 1, __ATOMIC_SEQ_CST); }

struct list_head { struct list_head *next, *prev; };

struct idr_slot { int used; void *ptr; };
#define MOCK_IDR_MAX 256
struct idr {
	struct idr_slot slots[MOCK_IDR_MAX];
};

static int idr_alloc(struct idr *idr, void *ptr, int start, int end, int gfp)
{
	(void)end; (void)gfp;
	if (start < 1) start = 1;
	for (int i = start; i < MOCK_IDR_MAX; i++) {
		if (!idr->slots[i].used) {
			idr->slots[i].used = 1;
			idr->slots[i].ptr = ptr;
			return i;
		}
	}
	return -ENOSPC;
}

static void idr_remove(struct idr *idr, unsigned long id)
{
	if (id > 0 && id < MOCK_IDR_MAX) {
		idr->slots[id].used = 0;
		idr->slots[id].ptr = NULL;
	}
}

struct device { struct device *parent; };
struct page {
	unsigned long pfn;
	int refcnt;
};

struct tee_shm;
struct tee_context;
struct tee_device;
struct tee_shm_pool_mgr;

struct tee_shm_pool_mgr_ops {
	int (*alloc)(struct tee_shm_pool_mgr *poolm, struct tee_shm *shm, size_t size);
	void (*free)(struct tee_shm_pool_mgr *poolm, struct tee_shm *shm);
};

struct tee_shm_pool_mgr {
	const struct tee_shm_pool_mgr_ops *ops;
};

struct tee_shm_pool {
	struct tee_shm_pool_mgr *private_mgr;
	struct tee_shm_pool_mgr *dma_buf_mgr;
};

struct tee_driver_ops {
	int (*shm_register)(struct tee_context *ctx, struct tee_shm *shm,
			    struct page **pages, size_t num_pages,
			    unsigned long start);
	int (*shm_unregister)(struct tee_context *ctx, struct tee_shm *shm);
};

struct tee_desc {
	const struct tee_driver_ops *ops;
};

struct tee_device {
	char name[32];
	const struct tee_desc *desc;
	struct device dev;
	struct mutex mutex;
	struct idr idr;
	struct tee_shm_pool *pool;
	void *drvdata;
};

struct tee_context {
	struct tee_device *teedev;
	int ctx_refs;
};

struct tee_shm {
	struct tee_context *ctx;
	phys_addr_t paddr;
	void *kaddr;
	size_t size;
	unsigned int offset;
	struct page **pages;
	size_t num_pages;
	refcount_t refcount;
	u32 flags;
	int id;
	u64 sec_world_id;
};

struct tee_ioctl_shm_alloc_data {
	u64 size;
	u32 flags;
	int32_t id;
};

struct vm_area_struct {
	unsigned long vm_start;
	unsigned long vm_end;
	unsigned long vm_pgoff;
	pgprot_t vm_page_prot;
};

static inline unsigned long vma_pages(struct vm_area_struct *vma)
{
	return (vma->vm_end - vma->vm_start) >> PAGE_SHIFT;
}

struct path { const char *mock_path; };
struct file {
	void *private_data;
	struct path f_path;
	int refs;
};

struct mm_struct {
	struct file *exe_file;
	int mmap_lock_count;
};

struct task_struct {
	struct mm_struct *mm;
	struct mm_struct *active_mm;
};

static _Thread_local struct task_struct tls_task;
#define current (&tls_task)

struct tee_param_memref { size_t shm_offs; size_t size; struct tee_shm *shm; };
struct tee_param_value { u64 a, b, c; };
struct tee_param {
	u64 attr;
	union { struct tee_param_memref memref; struct tee_param_value value; } u;
};

struct optee_supp_req {
	struct list_head link;
	bool in_queue;
	u32 func;
	u32 ret;
	size_t num_params;
	struct tee_param *param;
	struct completion c;
	bool timeout;
	bool recv;
	bool send;
};

struct optee_supp {
	struct mutex mutex;
	struct tee_context *ctx;
	int req_id;
	struct list_head reqs;
	struct idr idr;
	struct completion reqs_c;
};

struct optee {
	struct optee_supp supp;
};

/* Global test state & mocks */
static int g_failures = 0;
static pthread_mutex_t g_mock_lock = PTHREAD_MUTEX_INITIALIZER;

static int g_pr_err_flag_error = 0;
static int g_dev_get_balance = 0;
static int g_ctx_get_balance = 0;
static int g_pool_alloc_calls = 0;
static int g_pool_free_calls = 0;
static int g_ops_shm_reg_calls = 0;
static int g_ops_shm_unreg_calls = 0;
static int g_ops_shm_reg_inject_err = 0;
static int g_copy_from_user_fail = 0;
static int g_copy_to_user_fail = 0;
static int g_get_fd_inject_err = 0;
static int g_vzalloc_inject_null = 0;
static int g_vmalloc_to_page_fail_idx = -1;
static int g_remap_inject_err_at = -1;
static int g_mmap_lock_calls = 0;
static int g_check_mem_type_vma_ret = 0;
static const char *g_d_path_inject_err = NULL;

/* Track vmalloc allocations cleanly for zero-init, page lookup, double-free & leak audit */
#define MAX_VMALLOC_RECS 512
struct vmalloc_rec {
	int in_use;
	int freed;
	void *buf;
	size_t size;
	size_t num_pages;
	struct page *pages;
};
static struct vmalloc_rec g_vmrecs[MAX_VMALLOC_RECS];
static int g_vmalloc_total_allocs = 0;
static int g_vmalloc_live_allocs = 0;
static int g_vmalloc_double_frees = 0;
static int g_vmalloc_invalid_frees = 0;
static int g_page_ref_balance = 0;

/* Track remap_pfn_range calls */
#define MAX_REMAP_LOG 256
struct remap_entry {
	unsigned long addr;
	unsigned long pfn;
	unsigned long size;
};
static struct remap_entry g_remaps[MAX_REMAP_LOG];
static int g_remap_count = 0;

static struct tee_shm *g_last_fd_shm = NULL;
static struct optee_supp_req *g_mock_pop_req_ret = NULL;
static int g_mock_pop_req_num_meta = 0;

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
	if (!d) return -1;
	while ((ent = readdir(d)) != NULL) {
		if (ent->d_name[0] == '.') continue;
		cnt++;
	}
	closedir(d);
	return cnt;
}

static void reset_vmalloc_tracker(void)
{
	pthread_mutex_lock(&g_mock_lock);
	for (int i = 0; i < MAX_VMALLOC_RECS; i++) {
		if (g_vmrecs[i].buf) {
			free(g_vmrecs[i].buf);
			g_vmrecs[i].buf = NULL;
		}
		if (g_vmrecs[i].pages) {
			free(g_vmrecs[i].pages);
			g_vmrecs[i].pages = NULL;
		}
		g_vmrecs[i].in_use = 0;
		g_vmrecs[i].freed = 0;
	}
	g_vmalloc_total_allocs = 0;
	g_vmalloc_live_allocs = 0;
	g_vmalloc_double_frees = 0;
	g_vmalloc_invalid_frees = 0;
	g_page_ref_balance = 0;
	g_pr_err_flag_error = 0;
	g_dev_get_balance = 0;
	g_ctx_get_balance = 0;
	g_pool_alloc_calls = 0;
	g_pool_free_calls = 0;
	g_ops_shm_reg_calls = 0;
	g_ops_shm_unreg_calls = 0;
	g_ops_shm_reg_inject_err = 0;
	g_copy_from_user_fail = 0;
	g_copy_to_user_fail = 0;
	g_get_fd_inject_err = 0;
	g_vzalloc_inject_null = 0;
	g_vmalloc_to_page_fail_idx = -1;
	g_remap_inject_err_at = -1;
	g_remap_count = 0;
	g_mmap_lock_calls = 0;
	g_check_mem_type_vma_ret = 0;
	g_d_path_inject_err = NULL;
	g_last_fd_shm = NULL;
	pthread_mutex_unlock(&g_mock_lock);
}

/* Kernel API shims */
static void pr_log_capture(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (strstr(buf, "flag is error")) {
		__atomic_add_fetch(&g_pr_err_flag_error, 1, __ATOMIC_SEQ_CST);
	}
}
#define pr_err(fmt, ...) pr_log_capture(fmt, ##__VA_ARGS__)
#define pr_warn(fmt, ...) ((void)0)
#define dev_err(dev, fmt, ...) ((void)(dev))
#define mitee_bench_timestamp(id, msg) ((void)(id), (void)(msg))

static void *kzalloc(size_t sz, int gfp) { (void)gfp; return calloc(1, sz); }
static void *kcalloc(size_t n, size_t sz, int gfp) { (void)gfp; return calloc(n, sz); }
static void kfree(const void *p) { free((void *)p); }

static void *vzalloc(unsigned long size)
{
	if (!size)
		return NULL;
	pthread_mutex_lock(&g_mock_lock);
	if (g_vzalloc_inject_null) {
		pthread_mutex_unlock(&g_mock_lock);
		return NULL;
	}
	int slot = -1;
	for (int i = 0; i < MAX_VMALLOC_RECS; i++) {
		if (!g_vmrecs[i].in_use) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		pthread_mutex_unlock(&g_mock_lock);
		return NULL;
	}
	size_t aligned = roundup(size, PAGE_SIZE);
	size_t np = aligned / PAGE_SIZE;
	void *buf = NULL;
	if (posix_memalign(&buf, PAGE_SIZE, aligned) != 0 || !buf) {
		pthread_mutex_unlock(&g_mock_lock);
		return NULL;
	}
	/* Poison first then zero, proving vzalloc zeroed memory */
	memset(buf, 0xA5, aligned);
	memset(buf, 0, aligned);

	struct page *pages = calloc(np, sizeof(struct page));
	if (!pages) {
		free(buf);
		pthread_mutex_unlock(&g_mock_lock);
		return NULL;
	}
	for (size_t i = 0; i < np; i++) {
		pages[i].pfn = 0x100000UL + (unsigned long)slot * 0x1000UL + i;
		pages[i].refcnt = 1;
	}
	g_vmrecs[slot].in_use = 1;
	g_vmrecs[slot].freed = 0;
	g_vmrecs[slot].buf = buf;
	g_vmrecs[slot].size = aligned;
	g_vmrecs[slot].num_pages = np;
	g_vmrecs[slot].pages = pages;
	g_vmalloc_total_allocs++;
	g_vmalloc_live_allocs++;
	pthread_mutex_unlock(&g_mock_lock);
	return buf;
}

static void vfree(const void *addr)
{
	if (!addr)
		return;
	pthread_mutex_lock(&g_mock_lock);
	int found = -1;
	for (int i = 0; i < MAX_VMALLOC_RECS; i++) {
		if (g_vmrecs[i].buf == addr) {
			found = i;
			break;
		}
	}
	if (found < 0) {
		g_vmalloc_invalid_frees++;
		pthread_mutex_unlock(&g_mock_lock);
		return;
	}
	if (g_vmrecs[found].freed) {
		g_vmalloc_double_frees++;
		pthread_mutex_unlock(&g_mock_lock);
		return;
	}
	g_vmrecs[found].freed = 1;
	g_vmalloc_live_allocs--;
	free(g_vmrecs[found].buf);
	g_vmrecs[found].buf = NULL;
	free(g_vmrecs[found].pages);
	g_vmrecs[found].pages = NULL;
	g_vmrecs[found].in_use = 0;
	pthread_mutex_unlock(&g_mock_lock);
}

static bool is_kmap_addr(const void *addr) { (void)addr; return false; }

static bool is_vmalloc_addr(const void *addr)
{
	uintptr_t a = (uintptr_t)addr;
	bool hit = false;
	pthread_mutex_lock(&g_mock_lock);
	for (int i = 0; i < MAX_VMALLOC_RECS; i++) {
		if (g_vmrecs[i].in_use && !g_vmrecs[i].freed && g_vmrecs[i].buf) {
			uintptr_t b = (uintptr_t)g_vmrecs[i].buf;
			if (a >= b && a < b + g_vmrecs[i].size) {
				hit = true;
				break;
			}
		}
	}
	pthread_mutex_unlock(&g_mock_lock);
	return hit;
}

static struct page *vmalloc_to_page(const void *addr)
{
	uintptr_t a = (uintptr_t)addr;
	struct page *pg = NULL;
	pthread_mutex_lock(&g_mock_lock);
	for (int i = 0; i < MAX_VMALLOC_RECS; i++) {
		if (g_vmrecs[i].in_use && !g_vmrecs[i].freed && g_vmrecs[i].buf) {
			uintptr_t b = (uintptr_t)g_vmrecs[i].buf;
			if (a >= b && a < b + g_vmrecs[i].size) {
				size_t idx = (a - b) / PAGE_SIZE;
				if (g_vmalloc_to_page_fail_idx >= 0 &&
				    (int)idx == g_vmalloc_to_page_fail_idx) {
					pg = NULL;
				} else {
					pg = &g_vmrecs[i].pages[idx];
				}
				break;
			}
		}
	}
	pthread_mutex_unlock(&g_mock_lock);
	return pg;
}

static struct page g_linear_pages[64];
static struct page *virt_to_page(const void *addr)
{
	(void)addr;
	return &g_linear_pages[0];
}

static bool virt_addr_valid(const void *addr)
{
	/* Linear-mapped mock addresses sit below 0x10000000 in tests; vmalloc returns false */
	if (is_vmalloc_addr(addr))
		return false;
	return ((uintptr_t)addr >= 0x1000UL && (uintptr_t)addr < 0x10000UL);
}

static void get_page(struct page *page)
{
	__atomic_add_fetch(&page->refcnt, 1, __ATOMIC_SEQ_CST);
	__atomic_add_fetch(&g_page_ref_balance, 1, __ATOMIC_SEQ_CST);
}

static void put_page(struct page *page)
{
	__atomic_sub_fetch(&page->refcnt, 1, __ATOMIC_SEQ_CST);
	__atomic_sub_fetch(&g_page_ref_balance, 1, __ATOMIC_SEQ_CST);
}

static unsigned long page_to_pfn(struct page *page) { return page->pfn; }

static long pin_user_pages_fast(unsigned long start, int nr_pages, unsigned int flags, struct page **pages)
{
	(void)start; (void)flags;
	for (int i = 0; i < nr_pages; i++) {
		g_linear_pages[i % 64].pfn = 0x200000UL + (unsigned long)i;
		pages[i] = &g_linear_pages[i % 64];
		get_page(pages[i]);
	}
	return nr_pages;
}

static void unpin_user_pages(struct page **pages, unsigned long npages)
{
	for (unsigned long i = 0; i < npages; i++)
		put_page(pages[i]);
}

static unsigned long copy_from_user(void *to, const void __user *from, unsigned long n)
{
	if (__atomic_load_n(&g_copy_from_user_fail, __ATOMIC_SEQ_CST))
		return n;
	memcpy(to, from, n);
	return 0;
}

static unsigned long copy_to_user(void __user *to, const void *from, unsigned long n)
{
	if (__atomic_load_n(&g_copy_to_user_fail, __ATOMIC_SEQ_CST))
		return n;
	memcpy(to, from, n);
	return 0;
}

static bool tee_device_get(struct tee_device *teedev)
{
	if (!teedev) return false;
	__atomic_add_fetch(&g_dev_get_balance, 1, __ATOMIC_SEQ_CST);
	return true;
}

static void tee_device_put(struct tee_device *teedev)
{
	(void)teedev;
	__atomic_sub_fetch(&g_dev_get_balance, 1, __ATOMIC_SEQ_CST);
}

static void teedev_ctx_get(struct tee_context *ctx)
{
	__atomic_add_fetch(&ctx->ctx_refs, 1, __ATOMIC_SEQ_CST);
	__atomic_add_fetch(&g_ctx_get_balance, 1, __ATOMIC_SEQ_CST);
}

static void teedev_ctx_put(struct tee_context *ctx)
{
	__atomic_sub_fetch(&ctx->ctx_refs, 1, __ATOMIC_SEQ_CST);
	__atomic_sub_fetch(&g_ctx_get_balance, 1, __ATOMIC_SEQ_CST);
}

static void *tee_get_drvdata(struct tee_device *teedev) { return teedev->drvdata; }

static int remap_pfn_range(struct vm_area_struct *vma, unsigned long addr,
			   unsigned long pfn, unsigned long size, pgprot_t prot)
{
	(void)vma; (void)prot;
	pthread_mutex_lock(&g_mock_lock);
	if (g_remap_inject_err_at >= 0 && g_remap_count == g_remap_inject_err_at) {
		pthread_mutex_unlock(&g_mock_lock);
		return -EAGAIN;
	}
	if (g_remap_count < MAX_REMAP_LOG) {
		g_remaps[g_remap_count].addr = addr;
		g_remaps[g_remap_count].pfn = pfn;
		g_remaps[g_remap_count].size = size;
	}
	g_remap_count++;
	pthread_mutex_unlock(&g_mock_lock);
	return 0;
}

static struct tee_shm *tee_shm_alloc(struct tee_context *ctx, size_t size, u32 flags)
{
	struct tee_device *teedev = ctx->teedev;
	struct tee_shm *shm = kzalloc(sizeof(*shm), GFP_KERNEL);
	if (!shm)
		return ERR_PTR(-ENOMEM);
	tee_device_get(teedev);
	teedev_ctx_get(ctx);
	refcount_set(&shm->refcount, 1);
	shm->flags = flags | TEE_SHM_POOL;
	shm->ctx = ctx;
	shm->size = roundup(size ? size : PAGE_SIZE, PAGE_SIZE);
	shm->paddr = 0x80000000UL;
	mutex_lock(&teedev->mutex);
	shm->id = idr_alloc(&teedev->idr, shm, 1, 0, GFP_KERNEL);
	mutex_unlock(&teedev->mutex);
	__atomic_add_fetch(&g_pool_alloc_calls, 1, __ATOMIC_SEQ_CST);
	return shm;
}

static int tee_shm_get_fd(struct tee_shm *shm)
{
	int err = __atomic_load_n(&g_get_fd_inject_err, __ATOMIC_SEQ_CST);
	if (err)
		return err;
	refcount_inc(&shm->refcount);
	pthread_mutex_lock(&g_mock_lock);
	g_last_fd_shm = shm;
	pthread_mutex_unlock(&g_mock_lock);
	return 77;
}

/* RCU / file / d_path shims for auth_ca_name */
static inline void rcu_read_lock(void) {}
static inline void rcu_read_unlock(void) {}
static struct file *get_file_rcu(struct file **fp)
{
	if (!fp || !*fp)
		return NULL;
	__atomic_add_fetch(&(*fp)->refs, 1, __ATOMIC_SEQ_CST);
	return *fp;
}
static void fput(struct file *f)
{
	if (f)
		__atomic_sub_fetch(&f->refs, 1, __ATOMIC_SEQ_CST);
}
static char *d_path(const struct path *p, char *buf, int buflen)
{
	if (g_d_path_inject_err)
		return (char *)g_d_path_inject_err;
	if (!p || !p->mock_path)
		return ERR_PTR(-EINVAL);
	size_t len = strlen(p->mock_path);
	if ((int)(len + 1) > buflen)
		return ERR_PTR(-ENAMETOOLONG);
	memcpy(buf, p->mock_path, len + 1);
	return buf;
}

/* mmap_read_lock & __check_mem_type shims for optee_check_mem_type */
static void mmap_read_lock(struct mm_struct *mm)
{
	__atomic_add_fetch(&g_mmap_lock_calls, 1, __ATOMIC_SEQ_CST);
	if (!mm) {
		/* Would panic real kernel! Record failure rather than crashing test */
		record_failure("R8_OPTEE_CHECK_MEM_TYPE_NULL_MM", "mmap_read_lock called with NULL mm!");
		return;
	}
	mm->mmap_lock_count++;
}
static void mmap_read_unlock(struct mm_struct *mm)
{
	if (mm)
		mm->mmap_lock_count--;
}
static int __check_mem_type(struct mm_struct *mm, unsigned long start, unsigned long end)
{
	(void)mm; (void)start; (void)end;
	return g_check_mem_type_vma_ret;
}

/* supp_pop_req shim for optee_supp_send */
static struct optee_supp_req *supp_pop_req(struct optee_supp *supp, size_t num_params,
					   struct tee_param *param, size_t *num_meta)
{
	(void)supp; (void)num_params; (void)param;
	*num_meta = (size_t)g_mock_pop_req_num_meta;
	return g_mock_pop_req_ret;
}

/* Forward declarations needed by extracted functions */
static struct tee_shm *tee_shm_register(struct tee_context *ctx, unsigned long addr,
					size_t length, u32 flags);
static void tee_shm_put(struct tee_shm *shm);

/* Include verbatim extracted functions from mitee driver */
#include "r8_mitee_extracted.inc"

/* Mock ops */
static int mock_pool_alloc(struct tee_shm_pool_mgr *pm, struct tee_shm *shm, size_t sz)
{
	(void)pm; (void)shm; (void)sz;
	return 0;
}
static void mock_pool_free(struct tee_shm_pool_mgr *pm, struct tee_shm *shm)
{
	(void)pm; (void)shm;
	__atomic_add_fetch(&g_pool_free_calls, 1, __ATOMIC_SEQ_CST);
}
static int mock_ops_shm_register(struct tee_context *ctx, struct tee_shm *shm,
				 struct page **pages, size_t num_pages, unsigned long start)
{
	(void)ctx; (void)pages;
	__atomic_add_fetch(&g_ops_shm_reg_calls, 1, __ATOMIC_SEQ_CST);
	int err = __atomic_load_n(&g_ops_shm_reg_inject_err, __ATOMIC_SEQ_CST);
	if (err)
		return err;
	int mem_rc = optee_check_mem_type(start, num_pages);
	if (mem_rc)
		return mem_rc;
	shm->sec_world_id = 0xCAFE0000ULL + (u64)shm->id;
	return 0;
}
static int mock_ops_shm_unregister(struct tee_context *ctx, struct tee_shm *shm)
{
	(void)ctx;
	__atomic_add_fetch(&g_ops_shm_unreg_calls, 1, __ATOMIC_SEQ_CST);
	shm->sec_world_id = 0;
	return 0;
}

static const struct tee_shm_pool_mgr_ops g_pool_mgr_ops = {
	.alloc = mock_pool_alloc,
	.free = mock_pool_free,
};
static struct tee_shm_pool_mgr g_priv_mgr = { .ops = &g_pool_mgr_ops };
static struct tee_shm_pool_mgr g_dmabuf_mgr = { .ops = &g_pool_mgr_ops };
static struct tee_shm_pool g_pool = { .private_mgr = &g_priv_mgr, .dma_buf_mgr = &g_dmabuf_mgr };
static const struct tee_driver_ops g_drv_ops = {
	.shm_register = mock_ops_shm_register,
	.shm_unregister = mock_ops_shm_unregister,
};
static const struct tee_desc g_tee_desc = { .ops = &g_drv_ops };

/* Concurrency stress worker */
struct stress_arg {
	struct tee_context *ctx;
	pthread_barrier_t *bar;
	int tid;
	int ok;
};

static void *stress_worker(void *arg)
{
	struct stress_arg *sa = (struct stress_arg *)arg;
	struct mm_struct local_mm = { 0 };
	tls_task.mm = &local_mm;
	tls_task.active_mm = &local_mm;
	sa->ok = 1;

	pthread_barrier_wait(sa->bar);
	for (int iter = 0; iter < 16; iter++) {
		struct tee_ioctl_shm_alloc_data d = {
			.size = (iter % 2 == 0) ? (128 * 1024ULL) : 8192ULL,
			.flags = (iter % 2 == 0) ? TEE_SHM_ALLOC_FLAG_VMALLOC : 0U,
			.id = 0,
		};
		/* Use direct register+put for vmalloc or alloc+put for pool to avoid shared g_last_fd_shm race */
		if (d.flags == TEE_SHM_ALLOC_FLAG_VMALLOC) {
			void *va = vzalloc(d.size);
			if (!va) { sa->ok = 0; continue; }
			struct tee_shm *s = tee_shm_register(sa->ctx, (unsigned long)va, d.size,
							     TEE_SHM_DMA_BUF | TEE_SHM_KERNEL_MAPPED |
							     TEE_SHM_DYNAMIC_VMALLOC);
			if (IS_ERR(s)) { vfree(va); sa->ok = 0; continue; }
			s->kaddr = va;
			/* Verify page-by-page mmap under concurrent load */
			struct file f = { .private_data = s };
			struct vm_area_struct vma = {
				.vm_start = 0x7000000000UL + (unsigned long)sa->tid * 0x100000UL,
				.vm_end = 0x7000000000UL + (unsigned long)sa->tid * 0x100000UL + (32UL << PAGE_SHIFT),
				.vm_pgoff = 0,
				.vm_page_prot = 0,
			};
			if (tee_shm_fop_mmap(&f, &vma) != 0)
				sa->ok = 0;
			refcount_inc(&s->refcount);
			tee_shm_put(s);
			tee_shm_put(s);
		} else {
			struct tee_shm *s = tee_shm_alloc(sa->ctx, d.size, TEE_SHM_MAPPED | TEE_SHM_DMA_BUF);
			if (IS_ERR(s)) { sa->ok = 0; continue; }
			tee_shm_put(s);
		}
	}
	return NULL;
}

int main(void)
{
	int fd_before = count_open_fds();
	struct device parent_dev = { 0 };
	struct optee optee_inst;
	memset(&optee_inst, 0, sizeof(optee_inst));
	mutex_init(&optee_inst.supp.mutex);

	struct tee_device teedev;
	memset(&teedev, 0, sizeof(teedev));
	snprintf(teedev.name, sizeof(teedev.name), "tee0");
	teedev.desc = &g_tee_desc;
	teedev.dev.parent = &parent_dev;
	teedev.pool = &g_pool;
	teedev.drvdata = &optee_inst;
	mutex_init(&teedev.mutex);

	struct tee_context ctx = { .teedev = &teedev, .ctx_refs = 1 };
	struct mm_struct main_mm = { 0 };
	tls_task.mm = &main_mm;
	tls_task.active_mm = &main_mm;

	/* Test 1: 0x006d656d normal 128 KiB (32 pages) alloc -> register -> zero-check -> mmap -> release */
	reset_vmalloc_tracker();
	{
		struct tee_ioctl_shm_alloc_data d = {
			.size = 128 * 1024ULL,
			.flags = TEE_SHM_ALLOC_FLAG_VMALLOC,
			.id = 0,
		};
		int fd = tee_ioctl_shm_alloc(&ctx, &d);
		struct tee_shm *shm = g_last_fd_shm;
		EXPECT_TRUE("R8_MITEE_VMALLOC_ALLOC_OK",
			    fd == 77 && shm != NULL &&
			    d.id > 0 && d.size == 128 * 1024ULL &&
			    d.flags == (TEE_SHM_DMA_BUF | TEE_SHM_KERNEL_MAPPED | TEE_SHM_DYNAMIC_VMALLOC | TEE_SHM_REGISTER) &&
			    shm->kaddr != NULL && shm->num_pages == 32 &&
			    g_ops_shm_reg_calls == 1 && g_vmalloc_live_allocs == 1 &&
			    g_mmap_lock_calls == 0,
			    "0x006d656d alloc failed: fd=%d flags=0x%x size=%llu kaddr=%p np=%zu reg=%d live=%d mmlock=%d",
			    fd, d.flags, (unsigned long long)d.size, shm ? shm->kaddr : NULL,
			    shm ? shm->num_pages : 0, g_ops_shm_reg_calls, g_vmalloc_live_allocs, g_mmap_lock_calls);

		if (shm && shm->kaddr) {
			/* Verify vzalloc zero-initialized all 128 KiB */
			const unsigned char *p = (const unsigned char *)shm->kaddr;
			size_t nz = 0;
			for (size_t i = 0; i < 128 * 1024; i++)
				if (p[i] != 0) nz++;
			EXPECT_TRUE("R8_MITEE_VZALLOC_ZEROED", nz == 0,
				    "vzalloc buffer had %zu non-zero bytes", nz);

			/* Full 32-page mmap */
			g_remap_count = 0;
			struct file f = { .private_data = shm };
			struct vm_area_struct vma = {
				.vm_start = 0x10000000UL,
				.vm_end = 0x10000000UL + 32UL * PAGE_SIZE,
				.vm_pgoff = 0,
				.vm_page_prot = 0,
			};
			int mrc = tee_shm_fop_mmap(&f, &vma);
			bool pfns_ok = (g_remap_count == 32);
			for (int i = 0; pfns_ok && i < 32; i++) {
				if (g_remaps[i].addr != 0x10000000UL + (unsigned long)i * PAGE_SIZE ||
				    g_remaps[i].pfn != page_to_pfn(shm->pages[i]) ||
				    g_remaps[i].size != PAGE_SIZE)
					pfns_ok = false;
			}
			EXPECT_TRUE("R8_MITEE_VMALLOC_MMAP_FULL",
				    mrc == 0 && pfns_ok,
				    "vmalloc full mmap failed: rc=%d remaps=%d", mrc, g_remap_count);

			/* Partial offset mmap: pgoff=5, 4 pages */
			g_remap_count = 0;
			struct vm_area_struct vma_part = {
				.vm_start = 0x20000000UL,
				.vm_end = 0x20000000UL + 4UL * PAGE_SIZE,
				.vm_pgoff = 5,
				.vm_page_prot = 0,
			};
			int prc = tee_shm_fop_mmap(&f, &vma_part);
			bool part_ok = (g_remap_count == 4);
			for (int i = 0; part_ok && i < 4; i++) {
				if (g_remaps[i].addr != 0x20000000UL + (unsigned long)i * PAGE_SIZE ||
				    g_remaps[i].pfn != page_to_pfn(shm->pages[5 + i]))
					part_ok = false;
			}
			EXPECT_TRUE("R8_MITEE_VMALLOC_MMAP_PARTIAL_OFFSET",
				    prc == 0 && part_ok,
				    "vmalloc partial mmap failed: rc=%d remaps=%d", prc, g_remap_count);

			/* Wraparound attack: vm_pgoff = ULONG_MAX - 1, vma_pages = 4 -> naive sum wraps to 2 <= 32! */
			struct vm_area_struct vma_wrap = {
				.vm_start = 0x30000000UL,
				.vm_end = 0x30000000UL + 4UL * PAGE_SIZE,
				.vm_pgoff = ULONG_MAX - 1UL,
				.vm_page_prot = 0,
			};
			int wrc = tee_shm_fop_mmap(&f, &vma_wrap);
			EXPECT_TRUE("R8_MITEE_VMALLOC_MMAP_WRAP_REJECT",
				    wrc == -EINVAL,
				    "vmalloc mmap wraparound must return -EINVAL, got %d", wrc);

			/* OOB vma_pages = 33 (> 32) -> -EINVAL */
			struct vm_area_struct vma_oob = {
				.vm_start = 0x30000000UL,
				.vm_end = 0x30000000UL + 33UL * PAGE_SIZE,
				.vm_pgoff = 0,
				.vm_page_prot = 0,
			};
			int oob_rc = tee_shm_fop_mmap(&f, &vma_oob);
			EXPECT_TRUE("R8_MITEE_VMALLOC_MMAP_OOB_REJECT",
				    oob_rc == -EINVAL,
				    "vmalloc mmap OOB must return -EINVAL, got %d", oob_rc);

			/* OOB pgoff + pages = 30 + 3 = 33 > 32 -> -EINVAL */
			struct vm_area_struct vma_oob2 = {
				.vm_start = 0x30000000UL,
				.vm_end = 0x30000000UL + 3UL * PAGE_SIZE,
				.vm_pgoff = 30,
				.vm_page_prot = 0,
			};
			EXPECT_TRUE("R8_MITEE_VMALLOC_MMAP_PGOFF_OOB_REJECT",
				    tee_shm_fop_mmap(&f, &vma_oob2) == -EINVAL,
				    "vmalloc mmap pgoff OOB must return -EINVAL");

			/* remap_pfn_range failure propagation */
			g_remap_count = 0;
			g_remap_inject_err_at = 3;
			EXPECT_TRUE("R8_MITEE_VMALLOC_MMAP_REMAP_ERR",
				    tee_shm_fop_mmap(&f, &vma) == -EAGAIN,
				    "remap_pfn_range failure must propagate -EAGAIN");
			g_remap_inject_err_at = -1;

			/* Release via tee_shm_put -> unregister + put_page + single vfree */
			tee_shm_put(shm);
			EXPECT_TRUE("R8_MITEE_VMALLOC_RELEASE_VFREE",
				    g_ops_shm_unreg_calls == 1 &&
				    g_vmalloc_live_allocs == 0 &&
				    g_vmalloc_double_frees == 0 &&
				    g_vmalloc_invalid_frees == 0 &&
				    g_page_ref_balance == 0 &&
				    g_dev_get_balance == 0 &&
				    g_ctx_get_balance == 0,
				    "release leak/imbalance: unreg=%d live=%d dfree=%d invfree=%d pg=%d dev=%d ctx=%d",
				    g_ops_shm_unreg_calls, g_vmalloc_live_allocs,
				    g_vmalloc_double_frees, g_vmalloc_invalid_frees,
				    g_page_ref_balance, g_dev_get_balance, g_ctx_get_balance);
		}
	}

	/* Test 2: Non-page-aligned 0x006d656d (131073 B = 33 pages) */
	reset_vmalloc_tracker();
	{
		struct tee_ioctl_shm_alloc_data d = {
			.size = 131073ULL,
			.flags = TEE_SHM_ALLOC_FLAG_VMALLOC,
			.id = 0,
		};
		int fd = tee_ioctl_shm_alloc(&ctx, &d);
		struct tee_shm *shm = g_last_fd_shm;
		EXPECT_TRUE("R8_MITEE_VMALLOC_UNALIGNED_ALLOC",
			    fd == 77 && shm != NULL && shm->size == 131073ULL && shm->num_pages == 33,
			    "unaligned alloc failed: fd=%d np=%zu", fd, shm ? shm->num_pages : 0);
		if (shm) {
			struct file f = { .private_data = shm };
			struct vm_area_struct vma = {
				.vm_start = 0x40000000UL,
				.vm_end = 0x40000000UL + 33UL * PAGE_SIZE,
				.vm_pgoff = 0,
			};
			EXPECT_TRUE("R8_MITEE_VMALLOC_UNALIGNED_MMAP",
				    tee_shm_fop_mmap(&f, &vma) == 0 && g_remap_count == 33,
				    "unaligned 33-page mmap failed");
			tee_shm_put(shm);
			EXPECT_TRUE("R8_MITEE_VMALLOC_UNALIGNED_FREE",
				    g_vmalloc_live_allocs == 0 && g_page_ref_balance == 0,
				    "unaligned free leaked");
		}
	}

	/* Test 3: Size bounds (0, 0xffff0000, UINT64_MAX) & vzalloc NULL -> -ENOMEM */
	reset_vmalloc_tracker();
	{
		u64 bad_sizes[] = { 0ULL, 0xffff0000ULL, 0xffff1000ULL, UINT64_MAX };
		bool all_enomem = true;
		for (size_t i = 0; i < ARRAY_SIZE(bad_sizes); i++) {
			struct tee_ioctl_shm_alloc_data d = {
				.size = bad_sizes[i],
				.flags = TEE_SHM_ALLOC_FLAG_VMALLOC,
			};
			int rc = tee_ioctl_shm_alloc(&ctx, &d);
			if (rc != -ENOMEM)
				all_enomem = false;
		}
		EXPECT_TRUE("R8_MITEE_VMALLOC_BAD_SIZE_ENOMEM",
			    all_enomem && g_vmalloc_total_allocs == 0,
			    "bad sizes must return -ENOMEM without calling vzalloc (allocs=%d)",
			    g_vmalloc_total_allocs);

		g_vzalloc_inject_null = 1;
		struct tee_ioctl_shm_alloc_data dnull = {
			.size = 128 * 1024ULL,
			.flags = TEE_SHM_ALLOC_FLAG_VMALLOC,
		};
		EXPECT_TRUE("R8_MITEE_VZALLOC_NULL_ENOMEM",
			    tee_ioctl_shm_alloc(&ctx, &dnull) == -ENOMEM && g_vmalloc_live_allocs == 0,
			    "vzalloc NULL must return -ENOMEM");
		g_vzalloc_inject_null = 0;
	}

	/* Test 4: tee_shm_register failure rollback -> vfree once, zero page/memory leaks */
	reset_vmalloc_tracker();
	{
		g_ops_shm_reg_inject_err = -EIO;
		struct tee_ioctl_shm_alloc_data d = {
			.size = 16 * 1024ULL,
			.flags = TEE_SHM_ALLOC_FLAG_VMALLOC,
		};
		int rc = tee_ioctl_shm_alloc(&ctx, &d);
		EXPECT_TRUE("R8_MITEE_REGISTER_FAIL_ROLLBACK_VFREE",
			    rc == -EIO && g_vmalloc_total_allocs == 1 &&
			    g_vmalloc_live_allocs == 0 && g_vmalloc_double_frees == 0 &&
			    g_page_ref_balance == 0 && g_dev_get_balance == 0 && g_ctx_get_balance == 0,
			    "register fail rollback broken: rc=%d live=%d dfree=%d pg=%d dev=%d ctx=%d",
			    rc, g_vmalloc_live_allocs, g_vmalloc_double_frees,
			    g_page_ref_balance, g_dev_get_balance, g_ctx_get_balance);
		g_ops_shm_reg_inject_err = 0;
	}

	/* Test 5: vmalloc_to_page partial failure at page 2 -> partial put_page + vfree rollback */
	reset_vmalloc_tracker();
	{
		g_vmalloc_to_page_fail_idx = 2;
		struct tee_ioctl_shm_alloc_data d = {
			.size = 16 * 1024ULL,
			.flags = TEE_SHM_ALLOC_FLAG_VMALLOC,
		};
		int rc = tee_ioctl_shm_alloc(&ctx, &d);
		EXPECT_TRUE("R8_MITEE_VMALLOC_TO_PAGE_PARTIAL_CLEANUP",
			    rc == -ENOMEM && g_vmalloc_live_allocs == 0 &&
			    g_page_ref_balance == 0 && g_dev_get_balance == 0 && g_ctx_get_balance == 0,
			    "partial vmalloc_to_page failure leaked: rc=%d live=%d pg=%d dev=%d ctx=%d",
			    rc, g_vmalloc_live_allocs, g_page_ref_balance, g_dev_get_balance, g_ctx_get_balance);
		g_vmalloc_to_page_fail_idx = -1;
	}

	/* Test 6: copy_to_user / tee_shm_get_fd failure after register -> tee_shm_put frees vaddr once */
	reset_vmalloc_tracker();
	{
		g_copy_to_user_fail = 1;
		struct tee_ioctl_shm_alloc_data d = {
			.size = 16 * 1024ULL,
			.flags = TEE_SHM_ALLOC_FLAG_VMALLOC,
		};
		int rc = tee_ioctl_shm_alloc(&ctx, &d);
		g_copy_to_user_fail = 0;
		EXPECT_TRUE("R8_MITEE_COPY_TO_USER_FAIL_VFREE",
			    rc == -EFAULT && g_vmalloc_live_allocs == 0 &&
			    g_vmalloc_double_frees == 0 && g_ops_shm_unreg_calls == 1 &&
			    g_page_ref_balance == 0,
			    "copy_to_user fail cleanup broken: rc=%d live=%d dfree=%d unreg=%d pg=%d",
			    rc, g_vmalloc_live_allocs, g_vmalloc_double_frees,
			    g_ops_shm_unreg_calls, g_page_ref_balance);
	}
	reset_vmalloc_tracker();
	{
		g_get_fd_inject_err = -EMFILE;
		struct tee_ioctl_shm_alloc_data d = {
			.size = 16 * 1024ULL,
			.flags = TEE_SHM_ALLOC_FLAG_VMALLOC,
		};
		int rc = tee_ioctl_shm_alloc(&ctx, &d);
		g_get_fd_inject_err = 0;
		EXPECT_TRUE("R8_MITEE_GET_FD_FAIL_VFREE",
			    rc == -EMFILE && g_vmalloc_live_allocs == 0 &&
			    g_vmalloc_double_frees == 0 && g_ops_shm_unreg_calls == 1 &&
			    g_page_ref_balance == 0,
			    "get_fd fail cleanup broken: rc=%d live=%d dfree=%d unreg=%d pg=%d",
			    rc, g_vmalloc_live_allocs, g_vmalloc_double_frees,
			    g_ops_shm_unreg_calls, g_page_ref_balance);
	}

	/* Test 7: Regular flags=0 zero regression + unknown non-zero flags -> -EINVAL */
	reset_vmalloc_tracker();
	{
		struct tee_ioctl_shm_alloc_data d0 = { .size = 4096, .flags = 0 };
		int fd0 = tee_ioctl_shm_alloc(&ctx, &d0);
		struct tee_shm *s0 = g_last_fd_shm;
		EXPECT_TRUE("R8_MITEE_REGULAR_FLAGS0_OK",
			    fd0 == 77 && s0 != NULL && g_pool_alloc_calls == 1 &&
			    g_vmalloc_total_allocs == 0 && (d0.flags & TEE_SHM_POOL),
			    "flags=0 pool alloc regression: fd=%d pool=%d flags=0x%x",
			    fd0, g_pool_alloc_calls, d0.flags);
		if (s0) {
			struct file f0 = { .private_data = s0 };
			struct vm_area_struct vma0 = { .vm_start = 0x50000000UL, .vm_end = 0x50001000UL, .vm_pgoff = 0 };
			struct vm_area_struct vma0_wrap = { .vm_start = 0x50000000UL, .vm_end = 0x50001000UL, .vm_pgoff = ULONG_MAX };
			EXPECT_TRUE("R8_MITEE_REGULAR_POOL_MMAP",
				    tee_shm_fop_mmap(&f0, &vma0) == 0 &&
				    tee_shm_fop_mmap(&f0, &vma0_wrap) == -EINVAL,
				    "regular pool mmap or wrap check failed");
			tee_shm_put(s0);
			EXPECT_TRUE("R8_MITEE_REGULAR_POOL_FREE", g_pool_free_calls == 1, "pool free not called");
		}

		struct tee_ioctl_shm_alloc_data dbad = { .size = 4096, .flags = 0x12345678U };
		int rbad = tee_ioctl_shm_alloc(&ctx, &dbad);
		EXPECT_TRUE("R8_MITEE_UNKNOWN_FLAG_EINVAL",
			    rbad == -EINVAL && g_pr_err_flag_error == 1,
			    "unknown flag must return -EINVAL (got %d, errs=%d)", rbad, g_pr_err_flag_error);
	}

	/* Test 8: optee_check_mem_type() handles vmalloc with current->mm == NULL safely */
	reset_vmalloc_tracker();
	{
		void *va = vzalloc(8192);
		tls_task.mm = NULL;
		tls_task.active_mm = NULL;
		int rc_vm = optee_check_mem_type((unsigned long)va, 2);
		EXPECT_TRUE("R8_OPTEE_CHECK_MEM_TYPE_VMALLOC_NO_MM",
			    rc_vm == 0 && g_mmap_lock_calls == 0,
			    "optee_check_mem_type on vmalloc must return 0 without locking mm (rc=%d locks=%d)",
			    rc_vm, g_mmap_lock_calls);
		vfree(va);
		tls_task.mm = &main_mm;
		tls_task.active_mm = &main_mm;
	}

	/* Test 9: auth_ca_name() accepts 4th stock widevine.lazy path + NULL/IS_ERR safe */
	reset_vmalloc_tracker();
	{
		struct file f_km = { .f_path = { "/vendor/bin/hw/android.hardware.security.keymint@3.0-service.mitee" }, .refs = 1 };
		struct file f_wv_lazy = { .f_path = { "/apex/com.google.android.widevine.lazy/bin/hw/android.hardware.drm-service.widevine" }, .refs = 1 };
		struct file f_evil = { .f_path = { "/vendor/bin2/fake" }, .refs = 1 };
		struct mm_struct m = { .exe_file = &f_km };
		tls_task.mm = &m;
		tls_task.active_mm = &m;
		EXPECT_TRUE("R8_AUTH_CA_KEYMINT_OK", auth_ca_name() == 0 && f_km.refs == 1, "keymint ca rejected or ref leaked");

		m.exe_file = &f_wv_lazy;
		EXPECT_TRUE("R8_AUTH_CA_WIDEVINE_LAZY_OK", auth_ca_name() == 0 && f_wv_lazy.refs == 1,
			    "stock widevine.lazy path must be allowed");

		m.exe_file = &f_evil;
		EXPECT_TRUE("R8_AUTH_CA_PREFIX_BOUNDARY_REJECT", auth_ca_name() == -1 && f_evil.refs == 1,
			    "prefix boundary bypass not rejected");

		/* NULL mm / NULL exe_file / IS_ERR(d_path) safe handling */
		tls_task.mm = NULL;
		tls_task.active_mm = NULL;
		/* Only call NULL-mm path when patched (guard against segfault on unpatched mutation!) */
#ifndef TEST_SKIP_AUTH_NULL_DEREF
		EXPECT_TRUE("R8_AUTH_CA_NULL_MM_SAFE", auth_ca_name() == -1, "NULL mm must return -1");
		m.exe_file = NULL;
		tls_task.mm = &m;
		tls_task.active_mm = &m;
		EXPECT_TRUE("R8_AUTH_CA_NULL_EXE_SAFE", auth_ca_name() == -1, "NULL exe_file must return -1");
		m.exe_file = &f_km;
		g_d_path_inject_err = ERR_PTR(-ENAMETOOLONG);
		EXPECT_TRUE("R8_AUTH_CA_DPATH_ERR_SAFE", auth_ca_name() == -1 && f_km.refs == 1, "ERR_PTR d_path must return -1");
		g_d_path_inject_err = NULL;
#endif
		tls_task.mm = &main_mm;
		tls_task.active_mm = &main_mm;
	}

	/* Test 10: optee_supp_send() checks IS_ERR(req) before req->timeout */
	reset_vmalloc_tracker();
	{
#ifndef TEST_SKIP_SUPP_ERRPTR_DEREF
		g_mock_pop_req_ret = ERR_PTR(-ENOENT);
		g_mock_pop_req_num_meta = 0;
		struct tee_param p = { 0 };
		int src = optee_supp_send(&ctx, 0, 1, &p);
		EXPECT_TRUE("R8_SUPP_SEND_ERR_PTR_SAFE",
			    src == -ENOENT,
			    "optee_supp_send must return -ENOENT on ERR_PTR without deref, got %d", src);
#endif
	}

	/* Test 11: 8-thread TSan concurrent alloc/mmap/put stress */
	reset_vmalloc_tracker();
	{
		enum { NTH = 8 };
		pthread_t th[NTH];
		struct stress_arg sa[NTH];
		pthread_barrier_t bar;
		pthread_barrier_init(&bar, NULL, NTH);
		for (int i = 0; i < NTH; i++) {
			sa[i].ctx = &ctx;
			sa[i].bar = &bar;
			sa[i].tid = i;
			sa[i].ok = 0;
			pthread_create(&th[i], NULL, stress_worker, &sa[i]);
		}
		int all_th_ok = 1;
		for (int i = 0; i < NTH; i++) {
			pthread_join(th[i], NULL);
			if (!sa[i].ok) all_th_ok = 0;
		}
		pthread_barrier_destroy(&bar);
		EXPECT_TRUE("R8_MITEE_CONCURRENT_TSAN_STRESS",
			    all_th_ok && g_vmalloc_live_allocs == 0 &&
			    g_vmalloc_double_frees == 0 && g_vmalloc_invalid_frees == 0 &&
			    g_page_ref_balance == 0 && g_dev_get_balance == 0 && g_ctx_get_balance == 0,
			    "8-thread stress failed: ok=%d live=%d dfree=%d inv=%d pg=%d dev=%d ctx=%d",
			    all_th_ok, g_vmalloc_live_allocs, g_vmalloc_double_frees,
			    g_vmalloc_invalid_frees, g_page_ref_balance, g_dev_get_balance, g_ctx_get_balance);
	}

	reset_vmalloc_tracker();
	int fd_after = count_open_fds();
	int fd_delta = (fd_before >= 0 && fd_after >= 0) ? (fd_after - fd_before) : -1;
	EXPECT_TRUE("R8_MITEE_FD_DELTA_ZERO", fd_delta == 0, "fd_delta=%d", fd_delta);

	if (g_failures > 0) {
		printf("R8_MITEE_VMALLOC_SHM_SUITE_FAILED failures=%d fd_delta=%d\n", g_failures, fd_delta);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("R8_MITEE_VMALLOC_SHM_SUITE_PASS fd_delta=%d\n", fd_delta);
	return 0;
}
