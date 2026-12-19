// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host unit tests for xring-ade xplayer (patch 0014):
 *   - XPLAYER_TEST_BUF_FD ioctl number (0x40085807) and ABI _Static_asserts
 *   - SINK | SOURCE rejection, U32_MAX / U8_MAX overflow rejection
 *   - XPLAYER_TEST_BUF_FD state gating, reserved bit 33..63 rejection,
 *     negative fd rejection, dma_buf_get error handling, balanced dma_buf_put
 *   - tlb_index bounds [0, 3] in both xplayer_sink_enqueue_buf and xplayer_sink_work
 *   - xring_xplayer_read copy_to_user precheck before dma_buf_fd
 *   - xplayer_drv_register rollback when probe does not bind
 *   - Concurrent ioctl + sink_work pthread stress for TSan
 */
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

#ifndef ERESTARTSYS
#define ERESTARTSYS 512
#endif

#define __user
#define GFP_KERNEL 0
#define O_NONBLOCK 04000
#define O_CLOEXEC 02000000
#define DMA_BIDIRECTIONAL 0
#define U32_MAX UINT32_MAX
#define U8_MAX UINT8_MAX
#define WFD_SOURCE_FIFO_SIZE 16
#define EXPORT_SYMBOL(sym)

#include "extracted_xplayer_defs.inc"

#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define READ_ONCE(x) atomic_load_explicit((_Atomic __typeof__(x) *)&(x), memory_order_relaxed)
#define WRITE_ONCE(x, v) atomic_store_explicit((_Atomic __typeof__(x) *)&(x), (v), memory_order_relaxed)

#define MAX_ERRNO 4095
#define IS_ERR_VALUE(x) ((unsigned long)(void *)(x) >= (unsigned long)-MAX_ERRNO)
static inline void *ERR_PTR(long error) { return (void *)error; }
static inline long PTR_ERR(const void *ptr) { return (long)ptr; }
static inline bool IS_ERR(const void *ptr) { return IS_ERR_VALUE((unsigned long)ptr); }
static inline bool IS_ERR_OR_NULL(const void *ptr) { return !ptr || IS_ERR(ptr); }

#define XRING_XPLAYER_DBG(fmt, ...) do { (void)sizeof(fmt); } while (0)
#define XRING_XPLAYER_INFO(fmt, ...) do { (void)sizeof(fmt); } while (0)
#define XRING_XPLAYER_WARN(fmt, ...) do { (void)sizeof(fmt); } while (0)
#define XRING_XPLAYER_ERR(fmt, ...) do { (void)sizeof(fmt); } while (0)
#define xplayer_check_and_return(cond, ret, msg, ...) \
	do {                                          \
		if (cond) {                           \
			(void)sizeof(msg);            \
			return (ret);                 \
		}                                     \
	} while (0)

#include "../../xring-uapi/display/xring_xplayer_uapi.h"

#define XPLAYER_VALID_FLAGS (XPLAYER_FLAG_SINK | XPLAYER_FLAG_SOURCE | XPLAYER_FLAG_EVENT)

_Static_assert(XPLAYER_TEST_BUF_FD == 0x40085807U,
	       "XPLAYER_TEST_BUF_FD must match OS4 0x40085807");
_Static_assert(sizeof(struct xplayer_iommu_format_info) == 16,
	       "xplayer_iommu_format_info ABI size mismatch");
_Static_assert(offsetof(struct xplayer_iommu_format_info, is_afbc) == 12,
	       "xplayer_iommu_format_info.is_afbc offset mismatch");
_Static_assert(sizeof(struct xplayer_info) == 32,
	       "xplayer_info ABI size mismatch");
_Static_assert(XPLAYER_WFD_TLB_MAX == MAX_VIDEO_TLB_COUNT,
	       "XPLAYER_WFD_TLB_MAX must equal dpu MAX_VIDEO_TLB_COUNT");
_Static_assert(XPLAYER_WFD_TLB_MAX == 20,
	       "XPLAYER_WFD_TLB_MAX must match R8-r5 xring-drm MAX_VIDEO_TLB_COUNT (20)");

typedef struct {
	_Atomic int counter;
} atomic_t;

static inline void atomic_set(atomic_t *v, int i) { atomic_store(&v->counter, i); }
static inline int atomic_read(const atomic_t *v) { return atomic_load(&v->counter); }

struct mutex { pthread_mutex_t lock; };
static inline void mutex_init(struct mutex *m) { pthread_mutex_init(&m->lock, NULL); }
static inline void mutex_destroy(struct mutex *m) { pthread_mutex_destroy(&m->lock); }
static inline void mutex_lock(struct mutex *m) { pthread_mutex_lock(&m->lock); }
static inline void mutex_unlock(struct mutex *m) { pthread_mutex_unlock(&m->lock); }

typedef struct { pthread_mutex_t lock; } spinlock_t;
static inline void spin_lock_init(spinlock_t *s) { pthread_mutex_init(&s->lock, NULL); }
static inline void spin_lock_destroy(spinlock_t *s) { pthread_mutex_destroy(&s->lock); }
#define spin_lock_irqsave(s, flags) do { (flags) = 0; pthread_mutex_lock(&(s)->lock); } while (0)
#define spin_unlock_irqrestore(s, flags) do { (void)(flags); pthread_mutex_unlock(&(s)->lock); } while (0)

struct device { int id; };
struct platform_device { struct device dev; int id; };
struct platform_driver { const char *name; };
struct workqueue_struct { int id; };
struct work_struct { int id; };
struct wait_queue_head { int id; };
struct file { void *private_data; unsigned int f_flags; };
struct dma_buf { _Atomic int refcnt; int id; };
struct dma_buf_attachment { int id; };
struct sg_table { int id; };

struct xplayer_source_data {
	struct dma_buf *buf;
	struct xplayer_info info;
};

struct fake_kfifo {
	bool has_item;
	struct xplayer_source_data item;
};

struct xplayer_sink_data {
	struct dma_buf *buf;
	int tlb_index;
	struct xplayer_iommu_format_info iommu_info;
};

struct xplayer_sink_work {
	struct work_struct work;
	struct xplayer_sink_data data;
};

struct xplayer_info_work {
	spinlock_t lock;
	struct fake_kfifo data;
	struct wait_queue_head wq;
};

struct xplayer_data {
	struct platform_device *pdev;
	struct workqueue_struct *wq;
	struct mutex state_lock;
	spinlock_t sink_lock;
	struct xplayer_sink_work sink_work;
	struct xplayer_info_work info_work;
	bool removing;
	bool kfifo_inited;
	uint32_t flags;
	atomic_t released;
};

static struct platform_device *g_xplayer_device;
static struct platform_driver xring_xplayer_driver = { .name = "xplayer" };
static struct workqueue_struct g_fake_wq = { .id = 1 };
static struct dma_buf_attachment g_fake_attach = { .id = 1 };
static struct sg_table g_fake_sgt = { .id = 1 };

static _Atomic int g_queue_work_cnt;
static _Atomic int g_set_sgt_cnt;
static _Atomic int g_last_sgt_tlb;
static _Atomic bool g_last_sgt_afbc;
static _Atomic int g_cur_tlb_index;
static _Atomic bool g_cmdlist_ready = true;
static _Atomic int g_present_index;
static _Atomic int g_present_calls;
static _Atomic int g_dma_buf_fd_calls;
static int g_dma_buf_fd_ret = 99;
static int g_copy_to_user_fail_on_call;
static int g_copy_to_user_calls;
static struct dma_buf *g_dma_buf_get_ret;
static struct xplayer_data *g_probed_priv;
static int g_drv_unreg_cnt;
static int g_dev_unreg_cnt;
static int g_dev_put_cnt;

static void get_dma_buf(struct dma_buf *buf) { atomic_fetch_add(&buf->refcnt, 1); }
static void dma_buf_put(struct dma_buf *buf) { atomic_fetch_sub(&buf->refcnt, 1); }
static struct dma_buf *dma_buf_get(int fd)
{
	(void)fd;
	struct dma_buf *b = g_dma_buf_get_ret;
	if (!IS_ERR_OR_NULL(b))
		get_dma_buf(b);
	return b;
}
static int dma_buf_fd(struct dma_buf *buf, int flags)
{
	(void)buf;
	(void)flags;
	atomic_fetch_add(&g_dma_buf_fd_calls, 1);
	return g_dma_buf_fd_ret;
}
static struct dma_buf_attachment *dma_buf_attach(struct dma_buf *b, struct device *d)
{
	(void)b; (void)d;
	return &g_fake_attach;
}
static void dma_buf_detach(struct dma_buf *b, struct dma_buf_attachment *a) { (void)b; (void)a; }
static struct sg_table *dma_buf_map_attachment(struct dma_buf_attachment *a, int dir)
{
	(void)a; (void)dir;
	return &g_fake_sgt;
}
static void dma_buf_unmap_attachment(struct dma_buf_attachment *a, struct sg_table *s, int dir)
{
	(void)a; (void)s; (void)dir;
}
static bool queue_work(struct workqueue_struct *wq, struct work_struct *w)
{
	(void)wq; (void)w;
	atomic_fetch_add(&g_queue_work_cnt, 1);
	return true;
}
static struct workqueue_struct *create_workqueue(const char *name) { (void)name; return &g_fake_wq; }
static void dpu_wfd_sink_init(void) {}
static void dpu_wfd_sink_get_tlb_index(int *idx)
{
	/* Mirror R8-r5 xring-drm.ko: leave *idx untouched when not ready. */
	if (atomic_load(&g_cmdlist_ready))
		*idx = atomic_load(&g_cur_tlb_index);
}
static void dpu_wfd_sink_get_cmdlist_config(uint32_t phy_addr[], int *idx)
{
	(void)phy_addr;
	if (atomic_load(&g_cmdlist_ready))
		*idx = atomic_load(&g_cur_tlb_index);
}
static void dpu_wfd_sink_set_present_index(u8 idx)
{
	atomic_store(&g_present_index, idx);
	atomic_fetch_add(&g_present_calls, 1);
}
static void dpu_wfd_sink_set_sg_table(struct dma_buf *b, struct sg_table *s, int tlb,
				      struct xplayer_iommu_format_info *info)
{
	(void)b; (void)s;
	atomic_store(&g_last_sgt_tlb, tlb);
	atomic_store(&g_last_sgt_afbc, info->is_afbc);
	atomic_fetch_add(&g_set_sgt_cnt, 1);
}
static void xplayer_notify_event(int ev) { (void)ev; }
static void dpu_wfd_event_register(void (*cb)(int), bool src) { (void)cb; (void)src; }
static void xplayer_slice_deinit(struct xplayer_data *priv, bool mark) { (void)priv; (void)mark; }

static int kfifo_alloc(struct fake_kfifo *f, size_t sz, int gfp)
{
	(void)sz; (void)gfp;
	f->has_item = false;
	return 0;
}
static void kfifo_free(struct fake_kfifo *f) { f->has_item = false; }
static bool kfifo_is_empty(const struct fake_kfifo *f) { return !f->has_item; }
static size_t kfifo_out(struct fake_kfifo *f, struct xplayer_source_data *out, size_t sz)
{
	if (!f->has_item || sz != sizeof(*out))
		return 0;
	*out = f->item;
	f->has_item = false;
	return sizeof(*out);
}
static bool access_ok(const void *p, size_t sz) { (void)sz; return p != NULL; }
static unsigned long copy_to_user(void *to, const void *from, unsigned long n)
{
	g_copy_to_user_calls++;
	if (g_copy_to_user_fail_on_call > 0 && g_copy_to_user_calls == g_copy_to_user_fail_on_call)
		return n;
	memcpy(to, from, n);
	return 0;
}
#define wait_event_interruptible(wq, cond) ((void)(wq), (cond) ? 0 : -ERESTARTSYS)

static struct platform_device g_alloc_pdev = { .id = 7 };
static struct platform_device *platform_device_alloc(const char *name, int id)
{
	(void)name; (void)id;
	return &g_alloc_pdev;
}
static int platform_device_add(struct platform_device *p) { (void)p; return 0; }
static void platform_device_put(struct platform_device *p) { (void)p; g_dev_put_cnt++; }
static void platform_device_unregister(struct platform_device *p) { (void)p; g_dev_unreg_cnt++; }
static int platform_driver_register(struct platform_driver *d) { (void)d; return 0; }
static void platform_driver_unregister(struct platform_driver *d) { (void)d; g_drv_unreg_cnt++; }
static struct xplayer_data *xplayer_get_priv(void) { return g_probed_priv; }
static void xplayer_put_priv(struct xplayer_data *p) { (void)p; }

int xplayer_sink_enqueue_buf(struct xplayer_data *priv, struct dma_buf *buf,
			     int tlb_index, const struct xplayer_iommu_format_info *iommu_info);

#include "extracted_xplayer_utils.inc"
#include "extracted_xplayer_drv.inc"

struct ade_race_ctx {
	struct file *filp;
	struct xplayer_data *priv;
	int iters;
};

static void *ioctl_thread(void *arg)
{
	struct ade_race_ctx *ctx = arg;
	for (int i = 0; i < ctx->iters; i++) {
		atomic_store(&g_cur_tlb_index, i % MAX_VIDEO_TLB_COUNT);
		(void)xring_xplayer_ioctl(ctx->filp, XPLAYER_TEST_BUF_FD,
					  ((uint64_t)(i & 1) << 32) | 5ULL);
	}
	return NULL;
}

static void *worker_thread(void *arg)
{
	struct ade_race_ctx *ctx = arg;
	for (int i = 0; i < ctx->iters; i++)
		xplayer_sink_work(&ctx->priv->sink_work.work);
	return NULL;
}

static int g_pass;
#define CHECK(cond, msg)                                                      \
	do {                                                                  \
		if (!(cond)) {                                                \
			fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
			return 42;                                            \
		}                                                             \
		g_pass++;                                                     \
	} while (0)

int main(void)
{
	struct platform_device pdev = { .id = 1 };
	struct xplayer_data priv;
	memset(&priv, 0, sizeof(priv));
	priv.pdev = &pdev;
	mutex_init(&priv.state_lock);
	spin_lock_init(&priv.sink_lock);
	spin_lock_init(&priv.info_work.lock);
	struct file filp = { .private_data = &priv, .f_flags = O_NONBLOCK };
	struct dma_buf buf = { .id = 10 };
	atomic_store(&buf.refcnt, 1);

	/* 1. UAPI ioctl value */
	CHECK(XPLAYER_TEST_BUF_FD == 0x40085807U, "XPLAYER_TEST_BUF_FD == 0x40085807");

	/* 2. SINK | SOURCE and overflow rejections */
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_SLICE_INIT,
				  XPLAYER_FLAG_SINK | XPLAYER_FLAG_SOURCE) == -EINVAL,
	      "SINK | SOURCE rejected");
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_SLICE_INIT, (unsigned long)U32_MAX + 1UL) == -EINVAL,
	      "SLICE_INIT > U32_MAX rejected");
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_SLICE_PRESENT_INDEX, (unsigned long)U8_MAX + 1UL) == -EINVAL,
	      "PRESENT_INDEX > U8_MAX rejected");

	/* 3. XPLAYER_TEST_BUF_FD gating & arg validation */
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, 5) == -EINVAL, "uninit rejected");
	priv.flags = XPLAYER_FLAG_SOURCE;
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, 5) == -EINVAL, "source rejected");
	priv.removing = true;
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, 5) == -ENODEV, "removing -> -ENODEV");
	priv.removing = false;
	priv.flags = 0;

	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_SLICE_INIT, XPLAYER_FLAG_SINK) == 0, "init sink ok");
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, (1ULL << 33) | 5ULL) == -EINVAL,
	      "reserved bit 33 rejected");
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, 0xffffffffULL) == -EBADF,
	      "negative fd rejected with -EBADF");
	g_dma_buf_get_ret = ERR_PTR(-ENOENT);
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, 5) == -ENOENT,
	      "dma_buf_get error propagated");

	/* 4. P1-1: tlb_index bounds [0, 19] matching MAX_VIDEO_TLB_COUNT=20 */
	g_dma_buf_get_ret = &buf;
	atomic_store(&g_cmdlist_ready, true);
	atomic_store(&g_cur_tlb_index, -1);
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, 5) == -EINVAL, "tlb_index=-1 rejected");
	atomic_store(&g_cur_tlb_index, 20);
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, 5) == -EINVAL, "tlb_index=20 rejected");
	atomic_store(&g_cur_tlb_index, 21);
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, 5) == -EINVAL, "tlb_index=21 rejected");
	CHECK(atomic_load(&buf.refcnt) == 1, "refcnt balanced after tlb_index rejection");

	/* P2-9: !g_cmdlist_ready leaves tlb_index=-1 and must fail -EINVAL (never enqueue slot 0) */
	atomic_store(&g_cmdlist_ready, false);
	atomic_store(&g_cur_tlb_index, 7);
	atomic_store(&g_queue_work_cnt, 0);
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, 5) == -EINVAL,
	      "P2-9: unready cmdlist leaves tlb_index=-1 -> -EINVAL");
	CHECK(atomic_load(&g_queue_work_cnt) == 0 && atomic_load(&buf.refcnt) == 1,
	      "P2-9: unready cmdlist does not enqueue or leak ref");
	g_probed_priv = &priv;
	struct xplayer_iommu_format_info fmt_info = { .is_afbc = false };
	xplayer_set_display_dma_buf(&buf, NULL, &fmt_info);
	CHECK(atomic_load(&g_queue_work_cnt) == 0 && atomic_load(&buf.refcnt) == 1,
	      "P2-9: xplayer_set_display_dma_buf skips enqueue when unready");
	atomic_store(&g_cmdlist_ready, true);

	/* All 20 slots [0..19] accepted by TEST_BUF_FD and forwarded by xplayer_sink_work */
	for (int slot = 0; slot < MAX_VIDEO_TLB_COUNT; slot++) {
		atomic_store(&g_cur_tlb_index, slot);
		atomic_store(&g_set_sgt_cnt, 0);
		uint64_t afbc = (uint64_t)(slot & 1);
		CHECK(xring_xplayer_ioctl(&filp, XPLAYER_TEST_BUF_FD, (afbc << 32) | 5ULL) == 0,
		      "P1-1: TEST_BUF_FD accepts every slot 0..19");
		CHECK(atomic_load(&buf.refcnt) == 2, "sink_work holds 1 ref");
		xplayer_sink_work(&priv.sink_work.work);
		CHECK(atomic_load(&g_set_sgt_cnt) == 1 && atomic_load(&g_last_sgt_tlb) == slot &&
		      atomic_load(&g_last_sgt_afbc) == (afbc != 0),
		      "P1-1: sink_work forwards exact slot 0..19 and afbc");
		CHECK(atomic_load(&buf.refcnt) == 1, "refcnt returns to 1 after sink_work");
	}
	/* Also verify xplayer_set_display_dma_buf accepts slot 19 */
	atomic_store(&g_cur_tlb_index, 19);
	atomic_store(&g_set_sgt_cnt, 0);
	xplayer_set_display_dma_buf(&buf, NULL, &fmt_info);
	xplayer_sink_work(&priv.sink_work.work);
	CHECK(atomic_load(&g_set_sgt_cnt) == 1 && atomic_load(&g_last_sgt_tlb) == 19 &&
	      atomic_load(&buf.refcnt) == 1, "P1-1: xplayer_set_display_dma_buf accepts slot 19");

	/* Direct out-of-range tlb_index guard inside xplayer_sink_work */
	get_dma_buf(&buf);
	priv.sink_work.data.buf = &buf;
	priv.sink_work.data.tlb_index = 20;
	xplayer_sink_work(&priv.sink_work.work);
	CHECK(atomic_load(&g_set_sgt_cnt) == 1 && atomic_load(&buf.refcnt) == 1,
	      "sink_work drops invalid tlb_index=20 without set_sg_table");

	/* PRESENT_INDEX 255 accepted */
	atomic_store(&g_present_calls, 0);
	CHECK(xring_xplayer_ioctl(&filp, XPLAYER_SLICE_PRESENT_INDEX, 255) == 0, "PRESENT_INDEX=255 ok");
	CHECK(atomic_load(&g_present_calls) == 1 && atomic_load(&g_present_index) == 255, "index forwarded");

	/* 5. xring_xplayer_read precheck before dma_buf_fd */
	priv.kfifo_inited = true;
	atomic_set(&priv.released, 0);
	priv.info_work.data.has_item = true;
	get_dma_buf(&buf);
	priv.info_work.data.item.buf = &buf;
	memset(&priv.info_work.data.item.info, 0, sizeof(struct xplayer_info));
	priv.info_work.data.item.info.type = XPLAYER_INFO_ENC_SLICE;
	struct xplayer_info out_info;
	loff_t off = 0;
	g_copy_to_user_calls = 0;
	g_copy_to_user_fail_on_call = 1;
	atomic_store(&g_dma_buf_fd_calls, 0);
	CHECK(xring_xplayer_read(&filp, (char *)&out_info, sizeof(out_info), &off) == -EFAULT,
	      "read precheck fault returns -EFAULT");
	CHECK(atomic_load(&g_dma_buf_fd_calls) == 0, "dma_buf_fd NOT called on precheck fault");
	CHECK(atomic_load(&buf.refcnt) == 1, "dma_buf_put called on precheck fault");

	/* 6. xplayer_drv_register rollback when probe does not bind */
	g_probed_priv = NULL;
	g_drv_unreg_cnt = g_dev_unreg_cnt = g_dev_put_cnt = 0;
	g_xplayer_device = NULL;
	CHECK(xplayer_drv_register() == -ENODEV, "register fails when probe does not bind");
	CHECK(g_drv_unreg_cnt == 1 && g_dev_unreg_cnt == 1 && g_xplayer_device == NULL,
	      "register rolls back driver, device, and global ptr");

	g_probed_priv = &priv;
	CHECK(xplayer_drv_register() == 0 && xplayer_get_device() == &g_alloc_pdev, "register binds ok");
	xplayer_drv_unregister();
	CHECK(xplayer_get_device() == NULL, "unregister clears global ptr");

	/* 7. Concurrent ioctl + sink_work (TSan) */
	struct ade_race_ctx rctx = { .filp = &filp, .priv = &priv, .iters = 10000 };
	pthread_t t1, t2;
	CHECK(pthread_create(&t1, NULL, ioctl_thread, &rctx) == 0, "spawn ioctl thread");
	CHECK(pthread_create(&t2, NULL, worker_thread, &rctx) == 0, "spawn worker thread");
	pthread_join(t1, NULL);
	pthread_join(t2, NULL);
	xplayer_sink_work(&priv.sink_work.work); /* drain final pending item */
	CHECK(atomic_load(&buf.refcnt) == 1, "concurrent refcnt balanced to 1");

	mutex_destroy(&priv.state_lock);
	spin_lock_destroy(&priv.sink_lock);
	spin_lock_destroy(&priv.info_work.lock);
	printf("XRING_ADE_HOST_TEST_PASS checks=%d\n", g_pass);
	return 0;
}
