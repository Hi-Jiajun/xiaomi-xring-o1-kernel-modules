// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for FIX-61867-R8-R6-KMODS-ISP-SHUB:
 *   - P0-5: xrisp_event.c::submit_api() deterministic + concurrent UAF vs edr_read()
 *   - P1-03: xrisp_mdr.c::mdr_isp_dump() thread-safe logpath linkage + multi-modid
 *   - P2: kzalloc padding zeroing & EDR_EVENT_QUEUE_MAX (256) drop-oldest bound
 *   - P1-01: xrisp_ramlog.c::do_xrisp_ramlog() timeout, rproc_stop user_task cleanup,
 *            and concurrent xring_edr_ramlog_stop() (incl. inside lrb_get_first_seq)
 *   - P2: xrisp_camctrl_ipcm.c::xrisp_msg_send_core() trace offset/len &
 *         xrisp_rpmsg_recv_handle() unsigned delta_us underflow guard
 *   - P1-7: shub_boot.ko (shub_boot_drv.c PM state machine + dynamic sh_aoc_on +
 *           shub_time_sync.c Dekker barrier & concurrent cancel/start/schedule)
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <time.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
typedef int64_t ktime_t;
typedef unsigned int gfp_t;

#define __user
#define __iomem
#define __maybe_unused __attribute__((unused))
#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define BIT(nr) (1UL << (nr))
#define GFP_KERNEL 0x0cc0U
#define GFP_ATOMIC 0x0820U
#define MAX_ERRNO 4095
#define ERESTARTSYS 512
#define EDR_DEBUG 1

#define READ_ONCE(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define WRITE_ONCE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)
#define smp_mb() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define smp_store_release(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define xchg(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define cpu_relax() sched_yield()

static inline bool IS_ERR(const void *ptr)
{
	return (uintptr_t)ptr >= (uintptr_t)(-MAX_ERRNO);
}
static inline bool IS_ERR_OR_NULL(const void *ptr)
{
	return !ptr || IS_ERR(ptr);
}

struct unaligned_u64 { u64 v; } __attribute__((packed));
static inline u64 get_unaligned_u64(const void *p)
{
	return ((const struct unaligned_u64 *)p)->v;
}
static inline void put_unaligned_u64(u64 v, void *p)
{
	((struct unaligned_u64 *)p)->v = v;
}
#define get_unaligned(p) get_unaligned_u64((const void *)(p))
#define put_unaligned(v, p) put_unaligned_u64((v), (void *)(p))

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
		if (ent->d_name[0] != '.')
			cnt++;
	}
	closedir(d);
	return cnt;
}

static size_t strscpy(char *dst, const char *src, size_t count)
{
	size_t n;

	if (count == 0)
		return 0;
	n = strnlen(src, count - 1);
	memcpy(dst, src, n);
	dst[n] = '\0';
	return n;
}

/* ---- Kernel primitives ---- */
typedef struct { int v; } atomic_t;
#define ATOMIC_INIT(x) { (x) }
static inline int atomic_read(const atomic_t *a) { return __atomic_load_n(&a->v, __ATOMIC_SEQ_CST); }
static inline void atomic_set(atomic_t *a, int v) { __atomic_store_n(&a->v, v, __ATOMIC_SEQ_CST); }
static inline int atomic_read_acquire(const atomic_t *a) { return __atomic_load_n(&a->v, __ATOMIC_ACQUIRE); }
static inline void atomic_set_release(atomic_t *a, int v) { __atomic_store_n(&a->v, v, __ATOMIC_RELEASE); }
static inline int atomic_cmpxchg_acquire(atomic_t *a, int oldv, int newv)
{
	__atomic_compare_exchange_n(&a->v, &oldv, newv, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
	return oldv;
}

typedef struct { pthread_mutex_t m; } spinlock_t;
#define DEFINE_SPINLOCK(x) spinlock_t x = { .m = PTHREAD_MUTEX_INITIALIZER }
static inline __maybe_unused void spin_lock_init(spinlock_t *l) { pthread_mutex_init(&l->m, NULL); }
static inline void spin_lock(spinlock_t *l) { pthread_mutex_lock(&l->m); }
static inline void spin_unlock(spinlock_t *l) { pthread_mutex_unlock(&l->m); }

struct mutex { pthread_mutex_t m; };
static void (*g_on_mutex_unlock)(struct mutex *mu) = NULL;
static inline void mutex_init(struct mutex *mu) { pthread_mutex_init(&mu->m, NULL); }
static inline void mutex_lock(struct mutex *mu) { pthread_mutex_lock(&mu->m); }
static inline void mutex_unlock(struct mutex *mu)
{
	void (*cb)(struct mutex *) = __atomic_load_n(&g_on_mutex_unlock, __ATOMIC_ACQUIRE);
	pthread_mutex_unlock(&mu->m);
	if (cb)
		cb(mu);
}

typedef struct {
	pthread_mutex_t m;
	pthread_cond_t c;
	_Atomic int wake_cnt;
} wait_queue_head_t;
static inline void init_waitqueue_head(wait_queue_head_t *q)
{
	pthread_mutex_init(&q->m, NULL);
	pthread_cond_init(&q->c, NULL);
	q->wake_cnt = 0;
}
#define DECLARE_WAIT_QUEUE_HEAD(name) \
	wait_queue_head_t name = { .m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER, .wake_cnt = 0 }
static inline __maybe_unused void wake_up_all(wait_queue_head_t *q)
{
	pthread_mutex_lock(&q->m);
	q->wake_cnt++;
	pthread_cond_broadcast(&q->c);
	pthread_mutex_unlock(&q->m);
}
#define wait_event(wq, cond) do { \
	if (!(cond)) { \
		pthread_mutex_lock(&(wq).m); \
		while (!(cond)) \
			pthread_cond_wait(&(wq).c, &(wq).m); \
		pthread_mutex_unlock(&(wq).m); \
	} \
} while (0)
static inline void wake_up_interruptible(wait_queue_head_t *q)
{
	pthread_mutex_lock(&q->m);
	q->wake_cnt++;
	pthread_cond_broadcast(&q->c);
	pthread_mutex_unlock(&q->m);
}
#define wait_event_interruptible(wq, cond) ({ \
	int __ret = 0; \
	pthread_mutex_lock(&(wq).m); \
	while (!(cond)) \
		pthread_cond_wait(&(wq).c, &(wq).m); \
	pthread_mutex_unlock(&(wq).m); \
	__ret; \
})

struct list_head { struct list_head *next, *prev; };
static inline void INIT_LIST_HEAD(struct list_head *l)
{
	__atomic_store_n(&l->next, l, __ATOMIC_RELEASE);
	__atomic_store_n(&l->prev, l, __ATOMIC_RELEASE);
}
static inline int list_empty(const struct list_head *h)
{
	return __atomic_load_n(&h->next, __ATOMIC_ACQUIRE) == h;
}
static inline void list_add_tail(struct list_head *n, struct list_head *h)
{
	struct list_head *prev = h->prev;
	n->next = h;
	n->prev = prev;
	__atomic_store_n(&prev->next, n, __ATOMIC_RELEASE);
	h->prev = n;
}
static inline void list_del(struct list_head *e)
{
	struct list_head *next = e->next;
	struct list_head *prev = e->prev;
	__atomic_store_n(&prev->next, next, __ATOMIC_RELEASE);
	next->prev = prev;
	e->next = NULL;
	e->prev = NULL;
}
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - offsetof(type, member)))
#define list_first_entry(ptr, type, member) container_of((ptr)->next, type, member)
#define list_for_each_entry(pos, head, member) \
	for (pos = container_of((head)->next, typeof(*pos), member); \
	     &pos->member != (head); \
	     pos = container_of(pos->member.next, typeof(*pos), member))

/* Allocator with 0xDE poison on kmalloc and 0xA5 poison on kfree */
static _Atomic int g_kalloc_live = 0;
struct alloc_hdr { size_t sz; };
#ifdef R8R6_MUTATION_UNPATCHED
static pthread_mutex_t g_quar_mtx = PTHREAD_MUTEX_INITIALIZER;
static void *g_quarantine[4096];
static size_t g_quar_cnt = 0;
#endif
static __maybe_unused void *kmalloc(size_t sz, gfp_t f)
{
	struct alloc_hdr *h;
	(void)f;
	h = malloc(sizeof(*h) + sz);
	if (!h)
		return NULL;
	h->sz = sz;
	memset(h + 1, 0xDE, sz);
	g_kalloc_live++;
	return h + 1;
}
static void *kzalloc(size_t sz, gfp_t f)
{
	struct alloc_hdr *h;
	(void)f;
	h = calloc(1, sizeof(*h) + sz);
	if (!h)
		return NULL;
	h->sz = sz;
	g_kalloc_live++;
	return h + 1;
}
static void kfree(const void *p)
{
	struct alloc_hdr *h;
	if (!p)
		return;
	h = ((struct alloc_hdr *)p) - 1;
	memset((void *)p, 0xA5, h->sz);
	g_kalloc_live--;
#ifdef R8R6_MUTATION_UNPATCHED
	pthread_mutex_lock(&g_quar_mtx);
	if (g_quar_cnt < 4096) {
		g_quarantine[g_quar_cnt++] = h;
		pthread_mutex_unlock(&g_quar_mtx);
		return;
	}
	pthread_mutex_unlock(&g_quar_mtx);
#endif
	free(h);
}

static unsigned long copy_to_user(void *to, const void *from, unsigned long n)
{
	memcpy(to, from, n);
	return 0;
}
static unsigned long copy_from_user(void *to, const void *from, unsigned long n)
{
	memcpy(to, from, n);
	return 0;
}
static bool access_ok(const void *addr, unsigned long size) { (void)size; return addr != NULL; }
struct file { unsigned int f_flags; };

static _Atomic int g_usleep_cnt = 0;
static _Atomic bool g_fast_sleep = true;
static void usleep_range(unsigned long lo, unsigned long hi)
{
	(void)hi;
	g_usleep_cnt++;
	if (g_fast_sleep) {
		sched_yield();
	} else {
		struct timespec ts = { .tv_sec = 0, .tv_nsec = (long)lo * 1000L };
		nanosleep(&ts, NULL);
	}
}

static _Atomic s64 g_fake_xr_ts_ns = 100000000LL;
static _Atomic int g_ipcm_long_time_warns = 0;
static _Atomic u64 g_last_trace_msg_id = 0;
static _Atomic u32 g_last_trace_len = 0;
static _Atomic int g_trace_calls __maybe_unused = 0;

static void capture_xrisp_warn(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (strstr(buf, "fw2ap rpmsg long time") != NULL)
		g_ipcm_long_time_warns++;
}
#define pr_info(...) ((void)0)
#define pr_warn(...) ((void)0)
#define pr_err(...) ((void)0)
#define dev_info(d, ...) ((void)(d))
#define dev_err(d, ...) ((void)(d))
#define edr_err(...) ((void)0)
#define edr_warn(...) ((void)0)
#define edr_info(...) ((void)0)
#define edr_debug(...) ((void)0)
#define ramlog_info(...) ((void)0)
#define ramlog_err(...) ((void)0)
#define ramlog_debug(...) ((void)0)
#define XRISP_PR_ERROR(...) ((void)0)
#define XRISP_PR_WARN(...) capture_xrisp_warn(__VA_ARGS__)

/* ---- 1. EDR / MDR stubs ---- */
struct edr_event {
	uint16_t type;
	uint16_t sub_type;
	uint32_t log_info;
	uint64_t timestamp;
	uint8_t reset;
	uint64_t frame_id;
	char logpath[24];
	struct list_head list;
};
_Static_assert(sizeof(struct edr_event) == 72, "edr_event ABI must be 72 B");

struct edr_node {
	struct list_head head;
	struct mutex lock;
	wait_queue_head_t wq;
};

#define EDR_DVFS             31
#define EDR_FAULT_INJECT_ACK 100
#define EDR_POWER_ON         101
#define EDR_EXIT             102

#define MODID_ISP_FW_PANIC                       0x81fffd01U
#define MODID_ISP_FW_WDT_HANG                    0x81fffd02U
#define MODID_ISP_FW_TIMER_HANG                  0x81fffd03U
#define MODID_ISP_MIPI_TIMEOUT_ERROR             0x81fffd04U
#define MODID_ISP_MIPI_RX_ERROR                  0x81fffd05U
#define MODID_ISP_MIPI_HSRX_TO_ERROR             0x81fffd06U
#define MODID_ISP_MIPI_DESKEW_ERROR              0x81fffd07U
#define MODID_ISP_MIPI_PHY01_ERROR               0x81fffd08U
#define MODID_ISP_MIPI_PHY02_ERROR               0x81fffd09U
#define MODID_ISP_MIPI_CSI2_ERROR                0x81fffd0aU
#define MODID_ISP_MIPI_FRAME_ERROR               0x81fffd0bU
#define MODID_ISP_MIPI_LINE_ERROR                0x81fffd0cU
#define MODID_ISP_MIPI_SDI_HD_FIFO_ERROR         0x81fffd0dU
#define MODID_ISP_MIPI_SDI_PLD_FIFO_ERROR        0x81fffd0eU
#define MODID_ISP_MIPI_SDI_WC_ERROR              0x81fffd0fU
#define MODID_ISP_MIPI_BUS_ERROR                 0x81fffd10U
#define MODID_ISP_MIPI_AXI_ERROR                 0x81fffd11U
#define MODID_ISP_MIPI_WR_ERROR                  0x81fffd12U
#define MODID_ISP_MIPI_SDI_BUF_ERROR             0x81fffd13U
#define MODID_ISP_FE_ROUTER_SDI0_VBUS_ERROR      0x81fffd14U
#define MODID_ISP_FE_ROUTER_SDI1_VBUS_ERROR      0x81fffd15U
#define MODID_ISP_FE_ROUTER_SDI2_VBUS_ERROR      0x81fffd16U
#define MODID_ISP_FE_ROUTER_SDI0_BUF_FULL        0x81fffd17U
#define MODID_ISP_FE_ROUTER_SDI1_BUF_FULL        0x81fffd18U
#define MODID_ISP_FE_ROUTER_SDI2_BUF_FULL        0x81fffd19U
#define MODID_ISP_FE_ROUTER_DATA_DMA_READ        0x81fffd1aU
#define MODID_ISP_FE_ROUTER_DATA_DMA_WRITE       0x81fffd1bU
#define MODID_ISP_FE0_CMD_DMA_ERROR              0x81fffd1cU
#define MODID_ISP_FE0_DATA_DMA_WRITE_ERROR       0x81fffd1dU
#define MODID_ISP_FE0_IP_ERROR                   0x81fffd1eU
#define MODID_ISP_FE1_CMD_DMA_ERROR              0x81fffd1fU
#define MODID_ISP_FE1_DATA_DMA_WRITE_ERROR       0x81fffd20U
#define MODID_ISP_FE1_IP_ERROR                   0x81fffd21U
#define MODID_ISP_FE2_CMD_DMA_ERROR              0x81fffd22U
#define MODID_ISP_FE2_DATA_DMA_WRITE_ERROR       0x81fffd23U
#define MODID_ISP_FE2_IP_ERROR                   0x81fffd24U
#define MODID_ISP_BE_DATA_DMA_READ_ERROR         0x81fffd25U
#define MODID_ISP_BE_DATA_DMA_WRITE_ERROR        0x81fffd26U
#define MODID_ISP_BE_CMD_DMA_ERROR               0x81fffd27U
#define MODID_ISP_PE_DATA_DMA_READ_ERROR         0x81fffd28U
#define MODID_ISP_PE_DATA_DMA_WRITE_ERROR        0x81fffd29U
#define MODID_ISP_PE_CMD_DMA_ERROR               0x81fffd2aU
#define MODID_ISP_PE_WARPEIS_SYS_ERROR           0x81fffd2bU
#define MODID_ISP_PE_WAPRTNR_SYS_ERROR           0x81fffd2cU
#define MODID_ISP_CVE_IP_ERROR                   0x81fffd2dU
#define MODID_ISP_CVE_DATA_DMA_READ_ERROR        0x81fffd2eU
#define MODID_ISP_CVE_DATA_DMA_WRITE_ERROR       0x81fffd2fU
#define MODID_ISP_CVE_ALGIN_MFNR_ERROR           0x81fffd30U
#define MODID_ISP_CVE_ALGIN1_CMD_DMA_ERROR       0x81fffd31U
#define MODID_ISP_CVE_MFNR_CMD_DMA_ERROR         0x81fffd32U
#define MODID_ISP_I2C_ERROR                      0x81fffd33U
#define MODID_ISP_I3C_ERROR                      0x81fffd34U
#define MODID_ISP_OIS_CAM_PROBE_ERROR            0x81fffd35U
#define MODID_ISP_OIS_CAM_INIT_ERROR             0x81fffd36U
#define MODID_ISP_CIS_CAM_PROBE_ERROR            0x81fffd37U
#define MODID_ISP_EEPROM_CAM_PROBE_ERROR         0x81fffd38U

typedef void (*pfn_cb_dump_done)(u32, u64);
static struct edr_node *edr_data = NULL;
static struct edr_event new_event = { 0 };
static bool mdr_submit_control = true;
static unsigned int edr_queue_len = 0;
static unsigned long edr_drop_cnt = 0;
static _Atomic u32 g_last_mdr_modid = 0;
static _Atomic int g_mdr_calls = 0;
static void mdr_system_error(u32 modid, u32 a1, u32 a2)
{
	(void)a1; (void)a2;
	g_last_mdr_modid = modid;
	g_mdr_calls++;
}

/* ---- 2. Ramlog stubs ---- */
#define RAMLOG_ACTION_CLOSE       0
#define RAMLOG_ACTION_OPEN        1
#define RAMLOG_ACTION_READ        2
#define RAMLOG_ACTION_SIZE_UNREAD 9
#define RAMLOG_FROM_PROC          1
#define DESCS_OFFSET              0x100
#define INFOS_OFFSET              0x200
#define DATA_RING_BUF_OFFSET      0x300
#define EDR_WDT_BUF_OFFSET        0x400

#define RAMLOG_BACKING_SZ         0x1000U

struct ramlog_ringbuffer {
	unsigned long head_id;
	unsigned long tail_id;
	unsigned long last_finalized_id;
	unsigned char reset_flag;
	unsigned char ack_flag;
	u32 magic;
};
struct lrb_desc { int d; };
struct lrb_info { u64 seq; u32 text_len; };
struct task_struct { _Atomic int sigusr2; int tid; };
static __thread struct task_struct g_tls_task;
#define current (&g_tls_task)
static _Atomic int g_task_refs = 0;
static inline __maybe_unused struct task_struct *get_task_struct(struct task_struct *t)
{
	g_task_refs++;
	return t;
}
static inline __maybe_unused void put_task_struct(struct task_struct *t)
{
	(void)t;
	g_task_refs--;
}

static u64 syslog_seq = 0;
static struct ramlog_ringbuffer *lrb = NULL;
static atomic_t rproc_stop = ATOMIC_INIT(0);
static atomic_t reader_stop = ATOMIC_INIT(0);
static atomic_t ramlog_init_done = ATOMIC_INIT(0);
static struct task_struct *user_task = NULL;
static DEFINE_SPINLOCK(global_task_lock);
static unsigned int lrb_active_readers __maybe_unused = 0;
static __maybe_unused DECLARE_WAIT_QUEUE_HEAD(lrb_readers_wq);
static void *xr_ramlog_mem_map = NULL;
static size_t xr_ramlog_mem_size = 0;
static void *wdt_buf __maybe_unused = NULL;
static unsigned char *g_ramlog_backing = NULL;
static bool g_ramlog_backing_mmap = false;
static _Atomic bool g_ramlog_avail = true;
static _Atomic int g_sigusr2_sent = 0;
static _Atomic int g_lrb_first_seq_calls = 0;
static _Atomic int g_lrb_first_seq_null = 0;
static _Atomic bool g_lrb_wait_for_sig = false;
static _Atomic bool g_lrb_entered = false;
static _Atomic u64 g_lrb_ret_seq = 0x1234ULL;

static pthread_mutex_t g_lrb_gate_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_lrb_gate_cv = PTHREAD_COND_INITIALIZER;
static _Atomic bool g_lrb_hold_gate = false;
static _Atomic bool g_read_hold_gate = false;
static _Atomic bool g_sz_hold_gate = false;
static _Atomic bool g_lrb_gate_release = false;
static _Atomic bool g_lrb_exited = false;
static _Atomic bool g_lrb_saw_stop_flag = false;
static _Atomic u64 g_lrb_touch_sum = 0;

static void ramlog_free_backing(void)
{
	if (!g_ramlog_backing)
		return;
	if (g_ramlog_backing_mmap)
		munmap(g_ramlog_backing, RAMLOG_BACKING_SZ);
	else
		free(g_ramlog_backing);
	g_ramlog_backing = NULL;
	g_ramlog_backing_mmap = false;
}

static void ramlog_alloc_backing(bool use_mmap)
{
	ramlog_free_backing();
	if (use_mmap) {
		void *p = mmap(NULL, RAMLOG_BACKING_SZ, PROT_READ | PROT_WRITE,
			       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p != MAP_FAILED) {
			g_ramlog_backing = p;
			g_ramlog_backing_mmap = true;
		}
	} else {
		g_ramlog_backing = calloc(1, RAMLOG_BACKING_SZ);
		g_ramlog_backing_mmap = false;
	}
	if (g_ramlog_backing) {
		struct ramlog_ringbuffer *rb = (struct ramlog_ringbuffer *)g_ramlog_backing;
		rb->head_id = 10;
		rb->tail_id = 2;
		rb->last_finalized_id = 9;
		rb->reset_flag = 1;
		rb->ack_flag = 0;
		rb->magic = 0x52414D4CU;
	}
}

static void ramlog_gate_wait(void)
{
	pthread_mutex_lock(&g_lrb_gate_mtx);
	g_lrb_entered = true;
	pthread_cond_broadcast(&g_lrb_gate_cv);
	while (!g_lrb_gate_release)
		pthread_cond_wait(&g_lrb_gate_cv, &g_lrb_gate_mtx);
	pthread_mutex_unlock(&g_lrb_gate_mtx);
}

static bool xrisp_rproc_ramlog_avail(void) { return g_ramlog_avail; }
static void *xrisp_rproc_ramlog_addr(void) { return g_ramlog_backing; }
static size_t xrisp_rproc_ramlog_size(void) { return RAMLOG_BACKING_SZ; }
static void ramlog_time_init(void) { }
static void xrisp_ramlog_ringbuffer_init(void *a, void *b, void *c) { (void)a; (void)b; (void)c; }
static int send_sig(int sig, struct task_struct *p, int priv)
{
	(void)priv;
	if (sig == SIGUSR2 && p) {
		p->sigusr2 = 1;
		g_sigusr2_sent++;
	}
	return 0;
}
static u64 lrb_get_first_seq(struct ramlog_ringbuffer *rb)
{
	g_lrb_first_seq_calls++;
	if (!rb) {
		g_lrb_first_seq_null++;
		return 0;
	}
	if (g_lrb_hold_gate) {
		/*
		 * Wait past W5-C's 1 s polling loop while pinned inside lrb_get_first_seq(),
		 * then genuinely read and write rb so ASan/MMU catches premature free/munmap.
		 */
		ramlog_gate_wait();
		u64 sum = rb->head_id + rb->tail_id + rb->last_finalized_id + rb->magic;
		rb->ack_flag = 1;
		g_lrb_touch_sum = sum;
		bool stopped = (atomic_read(&rproc_stop) == 1);
		g_lrb_saw_stop_flag = stopped;
		g_lrb_exited = true;
		return stopped ? 0 : g_lrb_ret_seq;
	}
	if (atomic_read(&rproc_stop) == 1)
		return 0;
	g_lrb_touch_sum = rb->head_id + rb->tail_id + rb->magic;
	if (g_lrb_wait_for_sig) {
		g_lrb_entered = true;
		int guard = 1000000;
		while (!current->sigusr2 && atomic_read(&rproc_stop) == 0 && guard-- > 0)
			sched_yield();
	}
	return g_lrb_ret_seq;
}
static int ramlog_print(char *buf, int len)
{
	(void)buf;
	(void)len;
	if (g_read_hold_gate) {
		struct ramlog_ringbuffer *rb = READ_ONCE(lrb);
		if (!rb)
			return -1;
		ramlog_gate_wait();
		u64 sum = rb->head_id + rb->tail_id + rb->last_finalized_id + rb->magic;
		rb->ack_flag = 2;
		g_lrb_touch_sum = sum;
		g_lrb_saw_stop_flag = (atomic_read(&rproc_stop) == 1);
		g_lrb_exited = true;
		return g_lrb_saw_stop_flag ? -1 : 0;
	}
	return 0;
}
static bool lrb_read_valid_info(struct ramlog_ringbuffer *rb, u64 s, struct lrb_info *i, unsigned int *lc)
{
	(void)s; (void)i; (void)lc;
	if (g_sz_hold_gate) {
		if (!rb)
			return false;
		ramlog_gate_wait();
		u64 sum = rb->head_id + rb->tail_id + rb->last_finalized_id + rb->magic;
		rb->ack_flag = 3;
		g_lrb_touch_sum = sum;
		g_lrb_saw_stop_flag = (atomic_read(&rproc_stop) == 1);
		g_lrb_exited = true;
		return false;
	}
	return false;
}
static u64 lrb_next_seq(struct ramlog_ringbuffer *rb) { (void)rb; return 0; }
static size_t get_record_print_text_size(struct lrb_info *i, unsigned int lc, bool a, bool b)
{
	(void)i; (void)lc; (void)a; (void)b; return 0;
}
#define lrb_for_each_info(from, rb, s, i, lc) for (; 0; )

/* ---- 3. IPCM stubs ---- */
#define RPMSG_BUF_MAXLEN       488
#define MBOX_BUF_MAXLEN        60
#define XRISP_RPMSG_HDR_LEN    9
#define XRISP_RPMSG_TIMEOUT_US 10000
#define CTRL_MBOX_CH           0
enum xrisp_ipc_type { IPC_RPMSG, IPC_MBOX };
typedef int (*msg_cb)(void *data, unsigned int len);
struct topic_handle_t { msg_cb cb; };
static int g_ipcm_rx_cb_ret = 0;
static int dummy_topic_cb(void *d, unsigned int l) { (void)d; (void)l; return g_ipcm_rx_cb_ret; }
static struct topic_handle_t g_topic_hdl = { .cb = dummy_topic_cb };
static struct topic_handle_t *xrisp_ipcm_get_topic_handle(uint8_t t) { (void)t; return &g_topic_hdl; }
static _Atomic s64 g_ipc_cnt = 0;
static s64 ipc_trace_send_add(void) { return ++g_ipc_cnt; }
static s64 ipc_trace_recv_add(void) { return ++g_ipc_cnt; }
static ktime_t ktime_get(void) { return g_fake_xr_ts_ns; }
static s64 ktime_us_delta(ktime_t a, ktime_t b) { return (a - b) / 1000; }
static ktime_t xr_timestamp_gettime(void) { return g_fake_xr_ts_ns; }
static s64 ktime_get_boottime(void) { return 200000000LL; }
static s64 ktime_get_real(void) { return 300000000LL; }
static inline uint64_t xrisp_get_msg_id(void *msg)
{
	uint64_t v;
	memcpy(&v, msg, sizeof(v));
	return v;
}
static int xrisp_ctrl_mbox_send(unsigned int *b, unsigned int l, unsigned int t) { (void)b; (void)l; (void)t; return 0; }
static int xrisp_rpmsg_send(void *b, unsigned int l) { (void)b; (void)l; return 0; }
static void ipc_trace_print(bool is_send, uint8_t ipc_type, int ret, u64 usetime, u64 cnt, const char *fmt, ...)
{
	char buf[512];
	unsigned long long mid = 0;
	unsigned int mlen = 0;
	va_list ap;
	(void)is_send; (void)ipc_type; (void)ret; (void)usetime; (void)cnt;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (strstr(buf, "msg_id=")) {
		sscanf(strstr(buf, "msg_id="), "msg_id=%llu len=%u", &mid, &mlen);
		g_last_trace_msg_id = (u64)mid;
		g_last_trace_len = (u32)mlen;
		g_trace_calls++;
	}
}

/* ---- 4. shub_boot & shub_time_sync stubs ---- */
#define IPC_VC_AO_NS_SH_AP_DEFAULT 66
#define AP_SR_IPC_CHN_SH IPC_VC_AO_NS_SH_AP_DEFAULT
#define TAG_SH_PM_AP_SR 1
#define CMD_SH_PM_AP_SR_ON 1
#define CMD_SH_PM_AP_SR_OFF 2
#define TAG_SH_TIME_SYNC 0x20
#define CMD_SH_TIME_UPDATE 0x1
#define SWITCH_SHUB_WDT 1
#define SH_BOOT_FIRQ_CHANNEL 2
#define SH_BOOT_IPC_RETRY_MAX 10
#define SH_BOOT_LPCTRL_IPC_TAG 0x17
#define SH_BOOT_LPCTRL_IPC_CMD 5
#define SH_SCREEN_IPC_TAG 0x12
#define SH_SCREEN_CMD_ON 3
#define SH_SCREEN_CMD_OFF 4
#define SH_FIRQ_BOOT_READY_BIT BIT(0)
#define SH_FIRQ_OS_READY_BIT BIT(1)
#define SH_FIRQ_ALL_READY_BIT BIT(2)
#define ACTION_SH_RECOVERY_OS_READY 2
#define ACTION_SH_RECOVERY_ALL_READY 3
#define SH_XRISP_AP_CAM_POWER_STATUS_BASE 0xE15087c4U
#define SH_XRISP_AP_CAM_POWER_STATUS_SIZE 4U
#define SH_XRISP_SH_CAM_POWER_STATUS_IDLE 0U
#define SH_XRISP_SH_CAM_POWER_STATUS_MASK 0x3UL
#define SH_XRISP_SH_CAM_CRASH_STATUS_MASK 0xCUL
#define SH_XRISP_AP_CAM_ACTRL_BMRW_SHIFT  16
#define TIMESYNC_DELAY_TIME 360000

struct sh_dts_kernel_time_sync_info {
	uint64_t kernel_syscount_ns;
	uint64_t shub_timestamp_ns;
	uint64_t utc_time_ns;
};
struct sh_bsp_dts {
	uint32_t wdt_switch;
	struct sh_dts_kernel_time_sync_info time_sync_info;
};
struct device { const char *name; };
struct platform_device { struct device dev; };
enum xring_panel_event_tag { XRING_PANEL_EVENT_TAG_PRIMARY = 1 };
enum xring_panel_event_client { XRING_PANEL_EVENT_CLIENT_SENSORHUB_NOTIFIER = 11 };
enum xring_dsi_panel_id { DSI_PANEL_ID_PRIMARY = 0 };
enum xring_panel_event_type { DRM_PANEL_EVENT_BLANK = 1, DRM_PANEL_EVENT_UNBLANK = 2 };
struct xring_panel_event_notification { enum xring_panel_event_type type; };
typedef void (*xring_panel_event_handler)(enum xring_panel_event_tag, struct xring_panel_event_notification *, void *);
typedef int (*firq_recv_callback_t)(uint32_t, uint32_t);
struct ipc_pkt { int dummy; };
struct ipc_notifier_info {
	int (*callback)(struct ipc_pkt *, uint16_t, uint8_t, void *);
	void *arg;
};
enum {
	SHUB_BOOT_STATE_IDLE = 0,
	SHUB_BOOT_STATE_BUSY = 1,
	SHUB_BOOT_STATE_PROBED = 2,
};
enum {
	SHUB_TIMESYNC_UNINIT = 0,
	SHUB_TIMESYNC_INITING = 1,
	SHUB_TIMESYNC_READY = 2,
};

struct work_struct { void (*func)(struct work_struct *); };
struct delayed_work { struct work_struct work; };
struct workqueue_struct { int dummy; };
static struct workqueue_struct g_sys_wq;
static struct workqueue_struct *system_percpu_wq = &g_sys_wq;
static struct delayed_work sh_timesync_delay_wq;
static atomic_t g_timesync_state = ATOMIC_INIT(SHUB_TIMESYNC_UNINIT);
static atomic_t g_timesync_active = ATOMIC_INIT(0);

static pthread_mutex_t g_wq_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wq_cond = PTHREAD_COND_INITIALIZER;
static int g_wq_inited = 0;
static int g_wq_init_calls = 0;
static int g_wq_pending = 0;
static int g_wq_running = 0;
static int g_wq_canceling = 0;
static int g_wq_cancel_uninit_calls = 0;
static int g_wq_cancel_calls __maybe_unused = 0;

static inline unsigned long msecs_to_jiffies(unsigned int m) { return m; }
static void INIT_DELAYED_WORK(struct delayed_work *dw, void (*fn)(struct work_struct *))
{
	pthread_mutex_lock(&g_wq_mtx);
	dw->work.func = fn;
	g_wq_inited = 1;
	g_wq_init_calls++;
	pthread_mutex_unlock(&g_wq_mtx);
}
static bool queue_delayed_work(struct workqueue_struct *wq, struct delayed_work *dw, unsigned long delay)
{
	bool queued = false;
	(void)wq; (void)dw; (void)delay;
	pthread_mutex_lock(&g_wq_mtx);
	if (!g_wq_pending && !g_wq_canceling) {
		g_wq_pending = 1;
		queued = true;
	}
	pthread_mutex_unlock(&g_wq_mtx);
	return queued;
}
static bool cancel_delayed_work_sync(struct delayed_work *dw)
{
	bool was_pending;
	(void)dw;
	pthread_mutex_lock(&g_wq_mtx);
	g_wq_cancel_calls++;
	if (!g_wq_inited)
		g_wq_cancel_uninit_calls++;
	g_wq_canceling++;
	was_pending = (g_wq_pending != 0);
	g_wq_pending = 0;
	while (g_wq_running > 0)
		pthread_cond_wait(&g_wq_cond, &g_wq_mtx);
	g_wq_canceling--;
	pthread_mutex_unlock(&g_wq_mtx);
	return was_pending;
}
static void local_irq_save_fn(unsigned long *f) { *f = 0; }
static void local_irq_restore_fn(unsigned long f) { (void)f; }
#define local_irq_save(f) local_irq_save_fn(&(f))
#define local_irq_restore(f) local_irq_restore_fn((f))

static struct sh_bsp_dts g_bsp_dts;
static struct sh_bsp_dts * _Atomic g_bsp_dts_ptr = &g_bsp_dts;
static struct sh_bsp_dts *shub_get_bsp_dts(void) { return g_bsp_dts_ptr; }
static bool is_switch_on(int s) { (void)s; return true; }

static _Atomic u32 g_dt_aoc_addr = 0xE15087c4U;
static _Atomic int g_dt_aoc_queries = 0;
static u32 get_shub_regs_addr(const char *name)
{
	if (name && strcmp(name, "sh_aoc_on") == 0) {
		g_dt_aoc_queries++;
		return g_dt_aoc_addr;
	}
	return 0;
}
static _Atomic u32 g_last_ioremap_addr = 0;
static _Atomic int g_ioremap_calls = 0;
static _Atomic int g_ioremap_live = 0;
static u32 g_fake_mmio_reg = 0;
static void *ioremap(unsigned long addr, size_t sz)
{
	(void)sz;
	g_ioremap_calls++;
	g_last_ioremap_addr = (u32)addr;
	g_ioremap_live++;
	return &g_fake_mmio_reg;
}
static void iounmap(void *p) { if (p == &g_fake_mmio_reg) g_ioremap_live--; }
static void writel(u32 v, void *p) { *(u32 *)p = v; }

static struct ipc_notifier_info g_sh_boot_msg;
static uint32_t g_sh_boot_state = 0;
static void *g_panel_cookie = NULL;
static atomic_t g_shub_drv_state = ATOMIC_INIT(SHUB_BOOT_STATE_IDLE);

static _Atomic int g_sh_sync_calls = 0;
static _Atomic u8 g_sh_last_sync_cmd = 0;
static _Atomic int g_sh_panel_unreg = 0;
static _Atomic int g_sh_firq_unreg = 0;
static _Atomic int g_sh_ipc_unreg = 0;
static int shub_boot_atomic_ipc_cb(struct ipc_pkt *p, uint16_t t, uint8_t c, void *a) { (void)p;(void)t;(void)c;(void)a;return 0; }
static int sh_register_recv_notifier(u8 vc, u16 tag, struct ipc_notifier_info *i) { (void)vc;(void)tag;(void)i;return 0; }
static int sh_unregister_recv_notifier(u8 vc, u16 tag, struct ipc_notifier_info *i) { (void)vc;(void)tag;(void)i;g_sh_ipc_unreg++;return 0; }
static int firq_sh_recv_cb_register(int ch, firq_recv_callback_t cb) { (void)ch;(void)cb;return 0; }
static int firq_sh_recv_cb_unregister(int ch) { (void)ch;g_sh_firq_unreg++;return 0; }
static void sh_log_ddr_rd_ptr_init(void) { }
static int shub_boot_atomic_notifier_call_chain(unsigned long v) { (void)v;return 0; }
static int recovery_msg_handler(unsigned long a) { (void)a;return 0; }
static int sh_ipc_send_msg_sync(u8 vc, u16 tag, u8 cmd, void *m, u16 sz)
{
	(void)vc;(void)tag;(void)m;(void)sz;
	g_sh_sync_calls++;
	g_sh_last_sync_cmd = cmd;
	return 0;
}
static int sh_ipc_send_msg_async(u8 vc, u16 tag, u8 cmd, void *m, u16 sz, void (*cb)(int, void *), void *arg)
{
	(void)vc;(void)tag;(void)cmd;(void)m;(void)sz;(void)cb;(void)arg;
	return 0;
}
static void *xring_dsi_panel_event_notifier_register_with_id(
	enum xring_panel_event_tag t, enum xring_panel_event_client c,
	enum xring_dsi_panel_id p, xring_panel_event_handler h, void *priv)
{
	(void)t;(void)c;(void)p;(void)h;(void)priv;
	return (void *)0x12345UL;
}
static void xring_panel_event_notifier_unregister(void *cookie)
{
	if (cookie == (void *)0x12345UL)
		g_sh_panel_unreg++;
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wtype-limits"
#include "r8_r6_isp_shub_extracted.inc"
#pragma GCC diagnostic pop

/* ---- P0-5, P1-03, P2 EDR tests ---- */
static void edr_reset(void)
{
	if (edr_data) {
		struct file f = { .f_flags = O_NONBLOCK };
		struct edr_event tmp;
		while (edr_read(&f, (char *)&tmp, sizeof(tmp), NULL) == sizeof(tmp))
			;
		free(edr_data);
		edr_data = NULL;
	}
	edr_data = calloc(1, sizeof(*edr_data));
	INIT_LIST_HEAD(&edr_data->head);
	mutex_init(&edr_data->lock);
	init_waitqueue_head(&edr_data->wq);
	memset(&new_event, 0, sizeof(new_event));
	mdr_submit_control = true;
	edr_queue_len = 0;
	edr_drop_cnt = 0;
	g_last_mdr_modid = 0;
	g_mdr_calls = 0;
	__atomic_store_n(&g_on_mutex_unlock, NULL, __ATOMIC_RELEASE);
}

static void uaf_drain_on_unlock(struct mutex *mu)
{
	if (edr_data && mu == &edr_data->lock) {
		struct file f = { .f_flags = O_NONBLOCK };
		struct edr_event drained;
		/* Disable before recursing into edr_read */
		__atomic_store_n(&g_on_mutex_unlock, NULL, __ATOMIC_RELEASE);
		(void)edr_read(&f, (char *)&drained, sizeof(drained), NULL);
	}
}

static _Atomic bool g_edr_stop = false;
static void *edr_writer_fn(void *arg)
{
	int id = *(int *)arg;
	for (int i = 0; i < 400; i++) {
		struct edr_event ev = { 0 };
		ev.type = (i & 1) ? 2 : EDR_DVFS;
		ev.sub_type = 0;
		ev.reset = (i & 1) ? 1 : 0;
		ev.frame_id = (uint64_t)(id * 10000 + i);
		submit_api(&ev);
		if (i & 1)
			mdr_isp_dump(MODID_ISP_FW_TIMER_HANG, 0, 0, "/data/mdr/dir_run/", NULL, NULL);
	}
	return NULL;
}
static void *edr_reader_fn(void *arg)
{
	struct file f = { .f_flags = O_NONBLOCK };
	struct edr_event out;
	(void)arg;
	while (!g_edr_stop) {
		if (edr_read(&f, (char *)&out, sizeof(out), NULL) < 0)
			sched_yield();
	}
	while (edr_read(&f, (char *)&out, sizeof(out), NULL) == sizeof(out))
		;
	return NULL;
}

static void test_edr_mdr(void)
{
	int live0 = g_kalloc_live;
	edr_reset();

	/* P0-5: deterministic UAF probe (reader drains & poisons/frees node right after unlock) */
	struct edr_event ev = { .type = 2, .sub_type = 0, .reset = 1, .frame_id = 77 };
	__atomic_store_n(&g_on_mutex_unlock, uaf_drain_on_unlock, __ATOMIC_RELEASE);
	submit_api(&ev);
	/* If submit_api read freed poisoned node (0xA5A5), xrisp_exception_to_mdr returns > max and mdr_calls==0 (or ASan aborts) */
	EXPECT_TRUE("R8R6_P0_5_SUBMIT_NO_UAF",
		    g_mdr_calls == 1 && g_last_mdr_modid == MODID_ISP_FW_TIMER_HANG,
		    "mdr_calls=%d modid=0x%x", (int)g_mdr_calls, (unsigned)g_last_mdr_modid);

	/* Also verify reset=0 wakes wq even if drained immediately on unlock (poison 0xA5 would flip !reset to false) */
	edr_reset();
	struct edr_event ev_nr = { .type = 2, .sub_type = 0, .reset = 0, .frame_id = 88 };
	__atomic_store_n(&g_on_mutex_unlock, uaf_drain_on_unlock, __ATOMIC_RELEASE);
	submit_api(&ev_nr);
	EXPECT_TRUE("R8R6_P0_5_SUBMIT_NO_UAF_NORESET",
		    g_mdr_calls == 0 && edr_data->wq.wake_cnt == 1,
		    "mdr_calls=%d wake=%d", (int)g_mdr_calls, (int)edr_data->wq.wake_cnt);

	/* P1-03: mdr_isp_dump attaches logpath to matching queued node (not orphaned global) */
	edr_reset();
	struct edr_event e_dvfs = { .type = EDR_DVFS, .reset = 0, .frame_id = 1 };
	struct edr_event e_tmo1 = { .type = 2, .reset = 1, .frame_id = 2 };
	struct edr_event e_pan  = { .type = 0, .reset = 1, .frame_id = 3 };
	struct edr_event e_tmo2 = { .type = 2, .reset = 1, .frame_id = 4 };
	submit_api(&e_dvfs);
	submit_api(&e_tmo1);
	submit_api(&e_pan);
	submit_api(&e_tmo2);
	mdr_isp_dump(MODID_ISP_FW_PANIC, 0, 0, "/data/mdr/panic_dir///", NULL, NULL);
	mdr_isp_dump(MODID_ISP_FW_TIMER_HANG, 0, 0, "/data/mdr/tmo_dir_1/", NULL, NULL);
	mdr_isp_dump(MODID_ISP_FW_TIMER_HANG, 0, 0, "tmo_dir_2_very_long_name_exceeding_24", NULL, NULL);
	mdr_isp_dump(MODID_ISP_FW_TIMER_HANG, 0, 0, NULL, NULL, NULL);

	struct file f = { .f_flags = O_NONBLOCK };
	struct edr_event o1, o2, o3, o4;
	EXPECT_TRUE("R8R6_P1_03_READ4",
		    edr_read(&f, (char *)&o1, sizeof(o1), NULL) == 72 &&
		    edr_read(&f, (char *)&o2, sizeof(o2), NULL) == 72 &&
		    edr_read(&f, (char *)&o3, sizeof(o3), NULL) == 72 &&
		    edr_read(&f, (char *)&o4, sizeof(o4), NULL) == 72,
		    "short read");
	EXPECT_TRUE("R8R6_P1_03_MDR_LOGPATH_LINKED",
		    o1.logpath[0] == '\0' &&
		    strcmp(o2.logpath, "tmo_dir_1") == 0 &&
		    strcmp(o3.logpath, "panic_dir") == 0 &&
		    strncmp(o4.logpath, "tmo_dir_2_very_long_nam", 23) == 0 &&
		    o4.logpath[23] == '\0',
		    "o1='%s' o2='%s' o3='%s' o4='%s'", o1.logpath, o2.logpath, o3.logpath, o4.logpath);

	/* P2: kzalloc padding bytes (offset 17..23) must be zero, not 0xDE */
	unsigned char raw[72];
	memcpy(raw, &o2, sizeof(raw));
	bool pad_zero = true;
	for (size_t i = offsetof(struct edr_event, reset) + 1; i < offsetof(struct edr_event, frame_id); i++) {
		if (raw[i] != 0)
			pad_zero = false;
	}
	EXPECT_TRUE("R8R6_P2_EDR_PADDING_ZEROED", pad_zero, "non-zero padding leaked (0x%02x)", raw[17]);

	/* P2: submit_api_sync also zeroes padding and copies logpath */
	struct edr_event es = { .type = 1, .reset = 0, .frame_id = 55 };
	strscpy(es.logpath, "sync_dir_12345678901234", sizeof(es.logpath));
	submit_api_sync(&es);
	struct edr_event os;
	EXPECT_TRUE("R8R6_P2_SYNC_OK",
		    edr_read(&f, (char *)&os, sizeof(os), NULL) == 72 &&
		    strcmp(os.logpath, "sync_dir_12345678901234") == 0,
		    "sync logpath='%s'", os.logpath);

	/* P2: bounded queue depth (256, drop-oldest) */
	edr_reset();
	for (int i = 0; i < 300; i++) {
		struct edr_event qev = { .type = EDR_DVFS, .reset = 0, .frame_id = (uint64_t)i };
		submit_api(&qev);
	}
	int cnt = 0;
	uint64_t first_fid = 0, last_fid = 0;
	while (edr_read(&f, (char *)&o1, sizeof(o1), NULL) == 72) {
		if (cnt == 0)
			first_fid = o1.frame_id;
		last_fid = o1.frame_id;
		cnt++;
	}
	EXPECT_TRUE("R8R6_P2_EDR_QUEUE_BOUNDED",
		    cnt == (int)EDR_EVENT_QUEUE_MAX && first_fid == 44 && last_fid == 299,
		    "cnt=%d first=%llu last=%llu", cnt, (unsigned long long)first_fid, (unsigned long long)last_fid);

#ifndef R8R6_MUTATION_UNPATCHED
	/* Concurrent TSan + ASan stress: 2 writers + 2 readers */
	edr_reset();
	g_edr_stop = false;
	pthread_t tw[2], tr[2];
	int ids[2] = { 1, 2 };
	for (int i = 0; i < 2; i++) {
		pthread_create(&tw[i], NULL, edr_writer_fn, &ids[i]);
		pthread_create(&tr[i], NULL, edr_reader_fn, NULL);
	}
	for (int i = 0; i < 2; i++)
		pthread_join(tw[i], NULL);
	g_edr_stop = true;
	for (int i = 0; i < 2; i++)
		pthread_join(tr[i], NULL);
#endif
	free(edr_data);
	edr_data = NULL;
	EXPECT_TRUE("R8R6_EDR_NO_LEAK", g_kalloc_live == live0, "live=%d != %d", (int)g_kalloc_live, live0);
}

/* ---- P1-01 ramlog tests ---- */
static void ramlog_reset(void)
{
	spin_lock(&global_task_lock);
	user_task = NULL;
	WRITE_ONCE(lrb, NULL);
	syslog_seq = 0;
	lrb_active_readers = 0;
	spin_unlock(&global_task_lock);
	atomic_set(&rproc_stop, 0);
	atomic_set(&reader_stop, 0);
	atomic_set(&ramlog_init_done, 0);
	g_ramlog_avail = true;
	g_sigusr2_sent = 0;
	g_lrb_first_seq_calls = 0;
	g_lrb_first_seq_null = 0;
	g_lrb_wait_for_sig = false;
	g_lrb_entered = false;
	g_lrb_hold_gate = false;
	g_read_hold_gate = false;
	g_sz_hold_gate = false;
	g_lrb_gate_release = false;
	g_lrb_exited = false;
	g_lrb_saw_stop_flag = false;
	g_lrb_touch_sum = 0;
	g_lrb_ret_seq = 0x1234ULL;
	current->sigusr2 = 0;
	ramlog_alloc_backing(false);
}

#if !defined(R8R6_MUTATION_UNPATCHED) || defined(R8R6_MUTATION_P0A)
static _Atomic bool g_p0a_stop_started = false;
static _Atomic bool g_p0a_stop_done = false;
static _Atomic int g_p0a_stop_early = 0;
static _Atomic int g_p0a_t1_rc = 0;

struct p0a_reader_cfg {
	int action;
};

static void *p0a_reader_thread(void *arg)
{
	struct p0a_reader_cfg *cfg = arg;
	char kbuf[32];

	current->sigusr2 = 0;
	if (cfg->action == RAMLOG_ACTION_OPEN)
		g_p0a_t1_rc = do_xrisp_ramlog(RAMLOG_ACTION_OPEN, NULL, 0, RAMLOG_FROM_PROC);
	else if (cfg->action == RAMLOG_ACTION_READ)
		g_p0a_t1_rc = do_xrisp_ramlog(RAMLOG_ACTION_READ, kbuf, sizeof(kbuf), RAMLOG_FROM_PROC);
	else
		g_p0a_t1_rc = do_xrisp_ramlog(RAMLOG_ACTION_SIZE_UNREAD, NULL, 0, RAMLOG_FROM_PROC);
	return NULL;
}

static void *p0a_stopper_thread(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&g_lrb_gate_mtx);
	while (!g_lrb_entered)
		pthread_cond_wait(&g_lrb_gate_cv, &g_lrb_gate_mtx);
	pthread_mutex_unlock(&g_lrb_gate_mtx);

	g_p0a_stop_started = true;
	xring_edr_ramlog_stop(NULL, false);
	if (!g_lrb_exited)
		g_p0a_stop_early++;
	g_p0a_stop_done = true;
#ifndef R8R6_MUTATION_P0A_DEFER_FREE
	ramlog_free_backing();
#endif
	return NULL;
}

static void run_p0a_blocking_case(const char *tag, int action, bool use_mmap, int exp_rc)
{
	const u64 exp_sum = 10ULL + 2ULL + 9ULL + 0x52414D4CULL;
	struct p0a_reader_cfg cfg = { .action = action };
	struct timespec wait_ts = { .tv_sec = 0, .tv_nsec = 30000000L }; /* 30 ms >> 1000 yields */
	pthread_t t1, t2;
	bool stop_blocked;
	int guard = 1000000;

	ramlog_reset();
	ramlog_alloc_backing(use_mmap);
	xring_edr_ramlog_start(NULL);
	if (action == RAMLOG_ACTION_OPEN)
		g_lrb_hold_gate = true;
	else if (action == RAMLOG_ACTION_READ)
		g_read_hold_gate = true;
	else
		g_sz_hold_gate = true;
	g_p0a_stop_started = false;
	g_p0a_stop_done = false;
	g_p0a_stop_early = 0;
	g_p0a_t1_rc = -999;

	pthread_create(&t1, NULL, p0a_reader_thread, &cfg);
	pthread_create(&t2, NULL, p0a_stopper_thread, NULL);

	while ((!g_p0a_stop_started || atomic_read(&ramlog_init_done) != 0) && guard-- > 0)
		sched_yield();
	nanosleep(&wait_ts, NULL);
	stop_blocked = !g_p0a_stop_done;

	pthread_mutex_lock(&g_lrb_gate_mtx);
	g_lrb_gate_release = true;
	pthread_cond_broadcast(&g_lrb_gate_cv);
	pthread_mutex_unlock(&g_lrb_gate_mtx);

	pthread_join(t1, NULL);
	pthread_join(t2, NULL);
#ifdef R8R6_MUTATION_P0A_DEFER_FREE
	ramlog_free_backing();
#endif

	EXPECT_TRUE(tag,
		    stop_blocked && g_p0a_stop_early == 0 && (int)g_p0a_t1_rc == exp_rc &&
		    g_lrb_saw_stop_flag && (u64)g_lrb_touch_sum == exp_sum &&
		    (action != RAMLOG_ACTION_OPEN || g_sigusr2_sent >= 1) &&
		    READ_ONCE(lrb) == NULL && user_task == NULL && lrb_active_readers == 0,
		    "blocked=%d early=%d rc=%d(exp=%d) saw_stop=%d sum=0x%llx sig=%d readers=%u",
		    stop_blocked ? 1 : 0, (int)g_p0a_stop_early, (int)g_p0a_t1_rc, exp_rc,
		    g_lrb_saw_stop_flag ? 1 : 0, (unsigned long long)g_lrb_touch_sum,
		    (int)g_sigusr2_sent, lrb_active_readers);
}
#endif

static void *ramlog_stop_thread(void *arg)
{
	int guard = 1000000;
	(void)arg;
	while (!g_lrb_entered && guard-- > 0)
		sched_yield();
	xring_edr_ramlog_stop(NULL, false);
	return NULL;
}

static _Atomic bool g_ram_stress_stop = false;
static void *ramlog_opener_thread(void *arg)
{
	(void)arg;
	while (!g_ram_stress_stop) {
		current->sigusr2 = 0;
		int rc = do_xrisp_ramlog(RAMLOG_ACTION_OPEN, NULL, 0, RAMLOG_FROM_PROC);
		if (rc == 0)
			(void)do_xrisp_ramlog(RAMLOG_ACTION_CLOSE, NULL, 0, RAMLOG_FROM_PROC);
	}
	return NULL;
}

static void test_ramlog(void)
{
	ramlog_reset();
	g_fast_sleep = true;

	/* 1. lrb == NULL */
	EXPECT_TRUE("R8R6_P1_01_NULL_LRB",
		    do_xrisp_ramlog(RAMLOG_ACTION_OPEN, NULL, 0, RAMLOG_FROM_PROC) == -EFAULT &&
		    user_task == NULL,
		    "null lrb opened");

	/* 2. 3s polling timeout with ramlog_init_done==0 */
	WRITE_ONCE(lrb, (struct ramlog_ringbuffer *)g_ramlog_backing);
	atomic_set(&ramlog_init_done, 0);
	g_usleep_cnt = 0;
	int rc = do_xrisp_ramlog(RAMLOG_ACTION_OPEN, NULL, 0, RAMLOG_FROM_PROC);
	EXPECT_TRUE("R8R6_P1_01_RAMLOG_TIMEOUT_FAIL",
		    rc == -EFAULT && g_lrb_first_seq_calls == 0 && user_task == NULL,
		    "rc=%d seq_calls=%d user_task=%p sleeps=%d",
		    rc, (int)g_lrb_first_seq_calls, (void *)user_task, (int)g_usleep_cnt);

	/* 3. rproc_stop==1 returns -EFAULT and does NOT leak user_task */
	ramlog_reset();
	EXPECT_TRUE("R8R6_P1_01_START_OK", xring_edr_ramlog_start(NULL) == 0, "start fail");
	atomic_set(&rproc_stop, 1);
	rc = do_xrisp_ramlog(RAMLOG_ACTION_OPEN, NULL, 0, RAMLOG_FROM_PROC);
	atomic_set(&rproc_stop, 0);
	int rc_retry = do_xrisp_ramlog(RAMLOG_ACTION_OPEN, NULL, 0, RAMLOG_FROM_PROC);
	EXPECT_TRUE("R8R6_P1_01_RAMLOG_RPROC_STOP_NO_LEAK_TASK",
		    rc == -EFAULT && rc_retry == 0 && syslog_seq == 0x1234ULL,
		    "rc=%d retry=%d seq=0x%llx", rc, rc_retry, (unsigned long long)syslog_seq);

	/* 4. Second open while open returns -EFAULT */
	EXPECT_TRUE("R8R6_P1_01_DOUBLE_OPEN_REJECT",
		    do_xrisp_ramlog(RAMLOG_ACTION_OPEN, NULL, 0, RAMLOG_FROM_PROC) == -EFAULT,
		    "double open allowed");

	/* 5. Close then reopen resets reader_stop to 0 */
	(void)do_xrisp_ramlog(RAMLOG_ACTION_CLOSE, NULL, 0, RAMLOG_FROM_PROC);
	EXPECT_TRUE("R8R6_P1_01_CLOSE_SET_READER_STOP",
		    user_task == NULL && atomic_read(&reader_stop) == 1,
		    "close failed");
	EXPECT_TRUE("R8R6_P1_01_REOPEN_OK",
		    do_xrisp_ramlog(RAMLOG_ACTION_OPEN, NULL, 0, RAMLOG_FROM_PROC) == 0,
		    "reopen failed");
	(void)do_xrisp_ramlog(RAMLOG_ACTION_CLOSE, NULL, 0, RAMLOG_FROM_PROC);

#ifndef R8R6_MUTATION_UNPATCHED
	/* 6. Concurrent stop while OPEN is inside lrb_get_first_seq (no deadlock on global_task_lock, SIGUSR2 delivered, no leaked task) */
	ramlog_reset();
	xring_edr_ramlog_start(NULL);
	g_lrb_wait_for_sig = true;
	pthread_t ts;
	pthread_create(&ts, NULL, ramlog_stop_thread, NULL);
	rc = do_xrisp_ramlog(RAMLOG_ACTION_OPEN, NULL, 0, RAMLOG_FROM_PROC);
	pthread_join(ts, NULL);
	EXPECT_TRUE("R8R6_P1_01_CONCURRENT_STOP_IN_FIRST_SEQ",
		    rc == -EFAULT && g_sigusr2_sent >= 1 && g_lrb_first_seq_null == 0 &&
		    user_task == NULL && READ_ONCE(lrb) == NULL,
		    "rc=%d sig=%d null=%d task=%p", rc, (int)g_sigusr2_sent, (int)g_lrb_first_seq_null, (void *)user_task);

	/* 7. Multi-thread start/stop + dynamic malloc/free vs open/close TSan/ASan stress */
	ramlog_reset();
	g_ram_stress_stop = false;
	pthread_t to[3];
	for (int i = 0; i < 3; i++)
		pthread_create(&to[i], NULL, ramlog_opener_thread, NULL);
	for (int i = 0; i < 200; i++) {
		ramlog_alloc_backing(false);
		xring_edr_ramlog_start(NULL);
		sched_yield();
		xring_edr_ramlog_stop(NULL, false);
		ramlog_free_backing();
	}
	g_ram_stress_stop = true;
	for (int i = 0; i < 3; i++)
		pthread_join(to[i], NULL);
	EXPECT_TRUE("R8R6_P1_01_STRESS_NO_NULL_DEREF",
		    g_lrb_first_seq_null == 0 && lrb_active_readers == 0,
		    "null=%d readers=%u", (int)g_lrb_first_seq_null, lrb_active_readers);

	/* 8. P0-A: stop() MUST block until pinned reader finishes (malloc/free & mmap/munmap) */
	run_p0a_blocking_case("R8R6_P0A_RAMLOG_OPEN_PIN_NO_UAF", RAMLOG_ACTION_OPEN, false, -EFAULT);
	run_p0a_blocking_case("R8R6_P0A_RAMLOG_OPEN_MMAP_MUNMAP_NO_UAF", RAMLOG_ACTION_OPEN, true, -EFAULT);
	run_p0a_blocking_case("R8R6_P0A_RAMLOG_READ_PIN_NO_UAF", RAMLOG_ACTION_READ, false, -1);
	run_p0a_blocking_case("R8R6_P0A_RAMLOG_SIZE_UNREAD_PIN_NO_UAF", RAMLOG_ACTION_SIZE_UNREAD, false, 0);

	/* 9. start() refuses with -EBUSY while lrb_active_readers > 0 and keeps rproc_stop=1 */
	ramlog_reset();
	spin_lock(&global_task_lock);
	lrb_active_readers = 1;
	atomic_set(&rproc_stop, 1);
	spin_unlock(&global_task_lock);
	EXPECT_TRUE("R8R6_P0A_RAMLOG_START_BUSY_WITH_READER",
		    xring_edr_ramlog_start(NULL) == -EBUSY &&
		    atomic_read(&rproc_stop) == 1 && READ_ONCE(lrb) == NULL,
		    "start succeeded with active reader");
	spin_lock(&global_task_lock);
	lrb_active_readers = 0;
	spin_unlock(&global_task_lock);

	/* 10. get_task_struct / put_task_struct refcounts strictly balanced */
	EXPECT_TRUE("R8R6_P0A_RAMLOG_TASK_REFS_BALANCED",
		    g_task_refs == 0 && lrb_active_readers == 0,
		    "task_refs=%d readers=%u", (int)g_task_refs, lrb_active_readers);
#elif defined(R8R6_MUTATION_P0A)
	run_p0a_blocking_case("R8R6_P0A_RAMLOG_OPEN_PIN_NO_UAF", RAMLOG_ACTION_OPEN, false, -EFAULT);
#ifdef R8R6_MUTATION_P0A_DEFER_FREE
	run_p0a_blocking_case("R8R6_P0A_RAMLOG_READ_PIN_NO_UAF", RAMLOG_ACTION_READ, false, -1);
	run_p0a_blocking_case("R8R6_P0A_RAMLOG_SIZE_UNREAD_PIN_NO_UAF", RAMLOG_ACTION_SIZE_UNREAD, false, 0);
#endif
#endif
	ramlog_free_backing();
}

/* ---- P2 IPCM tests ---- */
static void test_ipcm(void)
{
	/* RPMSG path (len=64 >= 60 => hdr_len=9) */
	u8 payload[64];
	memset(payload, 0, sizeof(payload));
	u64 expected_id = 0x1122334455667788ULL;
	memcpy(payload, &expected_id, sizeof(expected_id));
	g_fake_xr_ts_ns = 999999000LL; /* ts_us = 999999, distinct from expected_id */
	g_trace_calls = 0;
	int rc = xrisp_msg_send_core(payload, sizeof(payload), 0x05, false);
	EXPECT_TRUE("R8R6_P2_IPCM_RPMSG_TRACE_OFFSET",
		    rc == 0 && g_last_trace_msg_id == expected_id && g_last_trace_len == 64 + 9,
		    "rc=%d id=0x%llx len=%u", rc, (unsigned long long)g_last_trace_msg_id, (unsigned)g_last_trace_len);

	/* MBOX path (len=16 < 60 => hdr_len=1) */
	rc = xrisp_msg_send_core(payload, 16, 0x64, false);
	EXPECT_TRUE("R8R6_P2_IPCM_MBOX_TRACE_OK",
		    rc == 0 && g_last_trace_msg_id == expected_id && g_last_trace_len == 17,
		    "rc=%d id=0x%llx len=%u", rc, (unsigned long long)g_last_trace_msg_id, (unsigned)g_last_trace_len);

	/* Short MBOX (len=2 < 8) must print msg_id=0 */
	u8 short2[2] = { 0xAB, 0xCD };
	rc = xrisp_msg_send_core(short2, 2, 0x01, false);
	EXPECT_TRUE("R8R6_P2_IPCM_SHORT2_OK", rc == 0 && g_last_trace_len == 3, "len=%u", (unsigned)g_last_trace_len);

	/* Recv underflow: fw_ts_us > now_us must NOT trigger timeout warning */
	u8 rx[32];
	memset(rx, 0, sizeof(rx));
	rx[0] = 0x05;
	u64 future_ts_us = 200000ULL;
	memcpy(rx + 1, &future_ts_us, sizeof(future_ts_us));
	g_fake_xr_ts_ns = 100000LL * 1000LL; /* now_us = 100000 < 200000 */
	g_ipcm_long_time_warns = 0;
	rc = xrisp_rpmsg_recv_handle(rx, sizeof(rx), IPC_RPMSG);
	EXPECT_TRUE("R8R6_P2_IPCM_RECV_NO_UNDERFLOW",
		    rc == 0 && g_ipcm_long_time_warns == 0,
		    "rc=%d warns=%d", rc, (int)g_ipcm_long_time_warns);

	/* Recv real timeout: now_us - fw_ts_us = 20000 > 10000 must warn */
	u64 past_ts_us = 80000ULL;
	memcpy(rx + 1, &past_ts_us, sizeof(past_ts_us));
	g_ipcm_long_time_warns = 0;
	rc = xrisp_rpmsg_recv_handle(rx, sizeof(rx), IPC_RPMSG);
	EXPECT_TRUE("R8R6_P2_IPCM_RECV_REAL_TIMEOUT_WARNS",
		    rc == 0 && g_ipcm_long_time_warns == 1,
		    "rc=%d warns=%d", rc, (int)g_ipcm_long_time_warns);
}

/* ---- P1-7 shub_boot & shub_time_sync tests ---- */
static void shub_reset(void)
{
	pthread_mutex_lock(&g_wq_mtx);
	g_wq_inited = 0;
	g_wq_init_calls = 0;
	g_wq_pending = 0;
	g_wq_running = 0;
	g_wq_canceling = 0;
	g_wq_cancel_uninit_calls = 0;
	g_wq_cancel_calls = 0;
	pthread_mutex_unlock(&g_wq_mtx);
	atomic_set(&g_timesync_state, SHUB_TIMESYNC_UNINIT);
	atomic_set(&g_timesync_active, 0);
	atomic_set(&g_shub_drv_state, SHUB_BOOT_STATE_IDLE);
	g_bsp_dts_ptr = &g_bsp_dts;
	memset(&g_bsp_dts, 0, sizeof(g_bsp_dts));
	g_dt_aoc_addr = 0xE15087c4U;
	g_dt_aoc_queries = 0;
	g_last_ioremap_addr = 0;
	g_ioremap_calls = 0;
	g_ioremap_live = 0;
	g_sh_sync_calls = 0;
	g_sh_last_sync_cmd = 0;
	g_sh_panel_unreg = 0;
	g_sh_firq_unreg = 0;
	g_sh_ipc_unreg = 0;
	g_panel_cookie = NULL;
	g_sh_boot_state = 0;
}

static void *ts_init_worker(void *arg)
{
	(void)arg;
	shub_timesync_init();
	return NULL;
}

static _Atomic bool g_ts_stress_stop = false;
static void *ts_runner_thread(void *arg)
{
	(void)arg;
	while (!g_ts_stress_stop) {
		void (*fn)(struct work_struct *) = NULL;
		pthread_mutex_lock(&g_wq_mtx);
		if (g_wq_pending && !g_wq_canceling) {
			g_wq_pending = 0;
			g_wq_running++;
			fn = sh_timesync_delay_wq.work.func;
		}
		pthread_mutex_unlock(&g_wq_mtx);
		if (fn) {
			fn(&sh_timesync_delay_wq.work);
			pthread_mutex_lock(&g_wq_mtx);
			g_wq_running--;
			pthread_cond_broadcast(&g_wq_cond);
			pthread_mutex_unlock(&g_wq_mtx);
		} else {
			sched_yield();
		}
	}
	return NULL;
}
static void *ts_toggle_thread(void *arg)
{
	int id = *(int *)arg;
	for (int i = 0; i < 300; i++) {
		if ((i + id) & 1)
			shub_timesync_start();
		else
			sh_timesync_cancel();
	}
	return NULL;
}

struct pm_race_ctx {
	struct platform_device *pdev;
	pthread_barrier_t bar;
};
static void *pm_resume_racer(void *arg)
{
	struct pm_race_ctx *ctx = arg;
	pthread_barrier_wait(&ctx->bar);
	(void)shub_boot_resume(&ctx->pdev->dev);
	return NULL;
}
static void *pm_remove_racer(void *arg)
{
	struct pm_race_ctx *ctx = arg;
	pthread_barrier_wait(&ctx->bar);
	shub_boot_remove(ctx->pdev);
	return NULL;
}

static void test_shub_boot(void)
{
	struct platform_device pdev = { .dev = { .name = "shub_boot" } };
	shub_reset();

	/* 1. Cancel timesync before init must NOT touch uninitialized delayed_work */
	sh_timesync_cancel();
	EXPECT_TRUE("R8R6_P1_7_SHUB_TIMESYNC_CANCEL_UNINIT_SAFE",
		    g_wq_cancel_uninit_calls == 0,
		    "cancel_uninit=%d", g_wq_cancel_uninit_calls);

	/* 2. PM suspend/resume when unprobed must be no-op (0 IPC) */
	shub_reset();
	EXPECT_TRUE("R8R6_P1_7_SHUB_PM_UNPROBED_NOOP",
		    shub_boot_suspend(&pdev.dev) == 0 &&
		    shub_boot_resume(&pdev.dev) == 0 &&
		    g_sh_sync_calls == 0,
		    "sync_calls=%d", (int)g_sh_sync_calls);

	/* 3. Dynamic sh_aoc_on lookup */
	shub_reset();
	g_dt_aoc_addr = 0xE15087c4U;
	int rc = aoc_power_sync_reg_reset();
	EXPECT_TRUE("R8R6_P1_7_SHUB_AOC_DYNAMIC_DT",
		    rc == 0 && g_dt_aoc_queries == 1 &&
		    g_last_ioremap_addr == 0xE15087c4U && g_ioremap_live == 0,
		    "rc=%d q=%d addr=0x%x live=%d", rc, (int)g_dt_aoc_queries,
		    (unsigned)g_last_ioremap_addr, (int)g_ioremap_live);

	shub_reset();
	g_dt_aoc_addr = 0;
	rc = aoc_power_sync_reg_reset();
	EXPECT_TRUE("R8R6_P1_7_SHUB_AOC_MISSING_ENOENT",
		    rc == -ENOENT && g_ioremap_calls == 0,
		    "rc=%d ioremap=%d", rc, (int)g_ioremap_calls);

#ifndef R8R6_MUTATION_UNPATCHED
	/* 4. NULL args and NULL bsp_dts guards */
	shub_reset();
	EXPECT_TRUE("R8R6_P1_7_NULL_ARGS",
		    shub_boot_probe(NULL) == -EINVAL &&
		    shub_boot_suspend(NULL) == -EINVAL &&
		    shub_boot_resume(NULL) == -EINVAL,
		    "null args accepted");
	g_bsp_dts_ptr = NULL;
	shub_wdt_sw_init();
	sh_timesync_from_kernel();
	g_bsp_dts_ptr = &g_bsp_dts;

	/* 5. Probe / double-probe / suspend / resume / remove / double-remove */
	shub_reset();
	EXPECT_TRUE("R8R6_P1_7_PROBE_OK", shub_boot_probe(&pdev) == 0, "probe fail");
	EXPECT_TRUE("R8R6_P1_7_DOUBLE_PROBE_EBUSY", shub_boot_probe(&pdev) == -EBUSY, "dup probe");
	g_sh_sync_calls = 0;
	EXPECT_TRUE("R8R6_P1_7_SUSPEND_OK",
		    shub_boot_suspend(&pdev.dev) == 0 &&
		    g_sh_sync_calls == 1 && g_sh_last_sync_cmd == CMD_SH_PM_AP_SR_OFF,
		    "suspend sync=%d cmd=%u", (int)g_sh_sync_calls, (unsigned)g_sh_last_sync_cmd);
	EXPECT_TRUE("R8R6_P1_7_RESUME_OK",
		    shub_boot_resume(&pdev.dev) == 0 &&
		    g_sh_sync_calls == 2 && g_sh_last_sync_cmd == CMD_SH_PM_AP_SR_ON,
		    "resume sync=%d cmd=%u", (int)g_sh_sync_calls, (unsigned)g_sh_last_sync_cmd);
	shub_boot_remove(&pdev);
	shub_boot_remove(&pdev);
	EXPECT_TRUE("R8R6_P1_7_REMOVE_IDEMPOTENT",
		    g_sh_panel_unreg == 1 && g_sh_firq_unreg == 1 && g_sh_ipc_unreg == 1 &&
		    atomic_read(&g_shub_drv_state) == SHUB_BOOT_STATE_IDLE,
		    "unreg p=%d f=%d i=%d", (int)g_sh_panel_unreg, (int)g_sh_firq_unreg, (int)g_sh_ipc_unreg);
	/* Post-remove PM must be no-op */
	g_sh_sync_calls = 0;
	EXPECT_TRUE("R8R6_P1_7_POST_REMOVE_PM_NOOP",
		    shub_boot_suspend(&pdev.dev) == 0 &&
		    shub_boot_resume(&pdev.dev) == 0 &&
		    g_sh_sync_calls == 0,
		    "post-remove sync=%d", (int)g_sh_sync_calls);

	/* 6. Concurrent shub_timesync_init initializes exactly once */
	shub_reset();
	pthread_t ti[4];
	for (int i = 0; i < 4; i++)
		pthread_create(&ti[i], NULL, ts_init_worker, NULL);
	for (int i = 0; i < 4; i++)
		pthread_join(ti[i], NULL);
	EXPECT_TRUE("R8R6_P1_7_TIMESYNC_INIT_ONCE", g_wq_init_calls == 1, "init_calls=%d", g_wq_init_calls);

	/* 7. Concurrent timesync start/cancel vs worker thread (Dekker barrier) */
	g_ts_stress_stop = false;
	pthread_t trun, tt[2];
	int tids[2] = { 0, 1 };
	pthread_create(&trun, NULL, ts_runner_thread, NULL);
	for (int i = 0; i < 2; i++)
		pthread_create(&tt[i], NULL, ts_toggle_thread, &tids[i]);
	for (int i = 0; i < 2; i++)
		pthread_join(tt[i], NULL);
	sh_timesync_cancel();
	g_ts_stress_stop = true;
	pthread_join(trun, NULL);
	pthread_mutex_lock(&g_wq_mtx);
	int rem_pend = g_wq_pending;
	int rem_run = g_wq_running;
	pthread_mutex_unlock(&g_wq_mtx);
	EXPECT_TRUE("R8R6_P1_7_TIMESYNC_DRAINED",
		    rem_pend == 0 && rem_run == 0 && atomic_read(&g_timesync_active) == 0,
		    "pend=%d run=%d active=%d", rem_pend, rem_run, atomic_read(&g_timesync_active));

	/* 8. Concurrent shub_boot_resume vs shub_boot_remove Dekker barrier (real 2-thread race) */
	shub_reset();
	pthread_t trun2;
	g_ts_stress_stop = false;
	pthread_create(&trun2, NULL, ts_runner_thread, NULL);
	for (int round = 0; round < 100; round++) {
		struct pm_race_ctx ctx = { .pdev = &pdev };
		pthread_t t_res, t_rem;
		EXPECT_TRUE("R8R6_P1_7_PROBE_FOR_RACE", shub_boot_probe(&pdev) == 0, "round=%d probe fail", round);
		pthread_barrier_init(&ctx.bar, NULL, 2);
		pthread_create(&t_res, NULL, pm_resume_racer, &ctx);
		pthread_create(&t_rem, NULL, pm_remove_racer, &ctx);
		pthread_join(t_res, NULL);
		pthread_join(t_rem, NULL);
		pthread_barrier_destroy(&ctx.bar);
		pthread_mutex_lock(&g_wq_mtx);
		int p2 = g_wq_pending;
		pthread_mutex_unlock(&g_wq_mtx);
		EXPECT_TRUE("R8R6_P1_7_REMOVE_RESUME_DEKKER",
			    p2 == 0 && atomic_read(&g_shub_drv_state) == SHUB_BOOT_STATE_IDLE,
			    "round=%d pend=%d state=%d", round, p2, atomic_read(&g_shub_drv_state));
	}
	g_ts_stress_stop = true;
	pthread_join(trun2, NULL);
	EXPECT_TRUE("R8R6_P1_7_CANCEL_CALLED", g_wq_cancel_calls > 0, "cancel=%d", g_wq_cancel_calls);
#endif
}

int main(void)
{
	int fd_before = count_open_fds();

	test_edr_mdr();
	test_ramlog();
	test_ipcm();
	test_shub_boot();

	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "fd_before=%d fd_after=%d", fd_before, fd_after);

	if (g_failures > 0) {
		fprintf(stderr, "R8_R6_ISP_SHUB_SUITE_FAILED failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("R8_R6_ISP_SHUB_SUITE_PASS fd_delta=0\n");
	return 0;
}
