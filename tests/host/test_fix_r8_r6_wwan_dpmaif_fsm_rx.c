// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source host unit tests for R8-r6 Group B r2 WWAN fixes:
 *   - P0-1: mtk_dpmaif_doorbell_task_init (no WQ_FREEZABLE),
 *           mtk_dpmaif_doorbell_work (non-blocking pm_runtime_get_if_active,
 *           async pm_runtime_put, no ABBA in RPM_SUSPENDING, no self-deadlock),
 *           mtk_dpmaif_suspend / resume / suspend_late / sw_wait_tx_stop
 *   - P0-2: mtk_cldma_tx_done_work (!req->skb breaks without NULL deref/unmap),
 *           mtk_port_tx_complete (kref==0 returns 0 without UAF kref_put)
 *   - P1-6: mtk_wwan_data_recv / mtk_wwan_set_skb (pskb_may_pull + heap-sized
 *           skb_headlen under ASan + reallocation invalidating old skb->data)
 *   - P1-7: mtk_fsm_evt_submit (-ETIMEDOUT), mtk_fsm_pause (bounded timeout),
 *           mtk_dev_exit (never hangs on stuck FSM)
 *   - P2-7: mtk_bm_exit (non-empty pool_list -> -EBUSY, no kmem_cache_destroy),
 *           mtk_pci_irq_handler (masks & clears unhandled IRQ when registered)
 */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint64_t dma_addr_t;
typedef uint64_t __u64;
typedef enum { IRQ_NONE = 0, IRQ_HANDLED = 1 } irqreturn_t;

#define CONFIG_REG_ACCESS_OPTIMIZE 1
#define CONFIG_DATA_CPU_LOADING_OPTIMIZE 1
#define CONFIG_MTK_ENABLE_WQ_GRO 1

#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define BIT(n) (1U << (n))
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define READ_ONCE(x) atomic_load_explicit((_Atomic __typeof__(x) *)&(x), memory_order_relaxed)
#define WRITE_ONCE(x, v) atomic_store_explicit((_Atomic __typeof__(x) *)&(x), (v), memory_order_relaxed)
#define smp_mb() atomic_thread_fence(memory_order_seq_cst)
#define rmb() atomic_thread_fence(memory_order_acquire)
#define __builtin_return_address(n) ((void *)0x1000)

#define HZ 250
#define GFP_KERNEL 0
#define GFP_ATOMIC 1
#define WQ_HIGHPRI (1U << 0)
#define WQ_UNBOUND (1U << 1)
#define WQ_FREEZABLE (1U << 2)
#define WQ_MEM_RECLAIM (1U << 3)
#define CLOCK_MONOTONIC_K 1
#define HRTIMER_MODE_REL 0

typedef struct { _Atomic int counter; } atomic_t;
static inline void atomic_set(atomic_t *v, int i) { atomic_store_explicit(&v->counter, i, memory_order_release); }
static inline int atomic_read(const atomic_t *v) { return atomic_load_explicit(&v->counter, memory_order_acquire); }
static inline void atomic_sub(int i, atomic_t *v) { atomic_fetch_sub_explicit(&v->counter, i, memory_order_acq_rel); }
static inline int atomic_fetch_inc(atomic_t *v) { return atomic_fetch_add_explicit(&v->counter, 1, memory_order_acq_rel); }
static inline int atomic_xchg(atomic_t *v, int n) { return atomic_exchange_explicit(&v->counter, n, memory_order_acq_rel); }

static inline bool test_bit(int nr, const volatile unsigned long *addr)
{
	return (atomic_load_explicit((const _Atomic unsigned long *)addr, memory_order_acquire) & (1UL << nr)) != 0;
}
static inline bool test_and_set_bit(int nr, volatile unsigned long *addr)
{
	unsigned long old = atomic_fetch_or_explicit((_Atomic unsigned long *)addr, 1UL << nr, memory_order_acq_rel);
	return (old & (1UL << nr)) != 0;
}
static inline void set_bit(int nr, volatile unsigned long *addr)
{
	atomic_fetch_or_explicit((_Atomic unsigned long *)addr, 1UL << nr, memory_order_acq_rel);
}
static inline void clear_bit(int nr, volatile unsigned long *addr)
{
	atomic_fetch_and_explicit((_Atomic unsigned long *)addr, ~(1UL << nr), memory_order_acq_rel);
}

static inline int fls(unsigned int x)
{
	return x ? (32 - __builtin_clz(x)) : 0;
}

struct kref { atomic_t refcount; };
static inline void kref_init(struct kref *k) { atomic_set(&k->refcount, 1); }
static inline void kref_get(struct kref *k) { atomic_fetch_inc(&k->refcount); }
static inline unsigned int kref_read(const struct kref *k) { return (unsigned int)atomic_read(&k->refcount); }
static _Atomic int g_kref_uaf_writes;
static inline int kref_put(struct kref *k, void (*rel)(struct kref *))
{
	int prev = atomic_fetch_sub_explicit(&k->refcount.counter, 1, memory_order_acq_rel);
	if (prev <= 0) {
		atomic_fetch_add(&g_kref_uaf_writes, 1);
		return 0;
	}
	if (prev == 1) {
		rel(k);
		return 1;
	}
	return 0;
}

struct list_head { struct list_head *next, *prev; };
static inline void INIT_LIST_HEAD(struct list_head *h) { h->next = h; h->prev = h; }
static inline bool list_empty(const struct list_head *h) { return h->next == h; }
static inline void list_add(struct list_head *n, struct list_head *h)
{
	n->next = h->next; n->prev = h; h->next->prev = n; h->next = n;
}
static inline void list_add_tail(struct list_head *n, struct list_head *h)
{
	n->next = h; n->prev = h->prev; h->prev->next = n; h->prev = n;
}

typedef pthread_mutex_t spinlock_t;
#define spin_lock_irqsave(l, f) do { (f) = 0; pthread_mutex_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); pthread_mutex_unlock(l); } while (0)

struct wait_queue_head { _Atomic int wake_cnt; };
static inline void wake_up(struct wait_queue_head *wq) { atomic_fetch_add(&wq->wake_cnt, 1); }
static inline void wake_up_all(struct wait_queue_head *wq) { atomic_fetch_add(&wq->wake_cnt, 1); }

struct completion { _Atomic bool done; };
static inline void reinit_completion(struct completion *c) { atomic_store(&c->done, false); }

struct device {
	_Atomic int rpm_status; /* 0=ACTIVE, 1=SUSPENDING, 2=SUSPENDED, 3=RESUMING, -1=DISABLED */
	_Atomic int usage_cnt;
};
struct mtk_pm_cfg {
	u32 suspend_wait_timeout_ms;
	u32 suspend_wait_timeout_sap_ms;
};
struct pm_dwork_stub { int dummy; };
struct mtk_md_pm {
	unsigned long state;
	spinlock_t ds_spinlock;
	atomic_t ds_lock_refcnt;
	struct pm_dwork_stub ds_unlock_work;
	struct completion pm_ack;
	struct completion pm_ack_sap;
	u32 suspend_cnt;
	unsigned long md_pm_flag;
	struct mtk_pm_cfg cfg;
};
struct mtk_md_fsm;
struct mtk_bm_ctrl;
struct mtk_md_dev {
	struct device *dev;
	const char *dev_str;
	struct mtk_md_pm pm;
	struct mtk_md_fsm *fsm;
	struct mtk_bm_ctrl *bm_ctrl;
	void *hw_priv;
	void *dev_dentry;
	u64 irq_timestamp;
};

static _Atomic int g_warn_cnt __attribute__((unused));
static _Atomic int g_mtk_bug_cnt;
static _Atomic int g_fatal_deadlock;
#define WARN_ON_ONCE(c) ({ int _r = !!(c); if (_r) { atomic_fetch_add(&g_warn_cnt, 1); } _r; })
#define pr_err(fmt, ...) do { (void)sizeof(fmt); } while (0)
#define dev_err(d, fmt, ...) do { (void)(d); (void)sizeof(fmt); } while (0)
#define MTK_ERR(m, fmt, ...) do { (void)(m); (void)sizeof(fmt); } while (0)
#define MTK_WARN(m, fmt, ...) do { (void)(m); (void)sizeof(fmt); } while (0)
#define MTK_INFO(m, fmt, ...) do { (void)(m); (void)sizeof(fmt); } while (0)
#define MTK_DBG(m, ...) do { (void)(m); } while (0)
#define MTK_BUG(m) do { (void)(m); atomic_fetch_add(&g_mtk_bug_cnt, 1); } while (0)
#define MTK_DBG_DPMF 0
#define MTK_DBG_CLDMA 0
#define MTK_MEMLOG_RG_1 0
#define MTK_MEMLOG_RG_4 0
#define MTK_MEMLOG_RG_10 0

static void *devm_kzalloc(struct device *d, size_t sz, int gfp) { (void)d; (void)gfp; return calloc(1, sz); }
static void devm_kfree(struct device *d, void *p) { (void)d; free(p); }
static bool in_irq(void) { return false; }
static bool in_softirq(void) { return false; }
static bool irqs_disabled(void) { return false; }
static u64 local_clock(void) { return 1234; }
static bool need_resched(void) { return false; }
static void cond_resched(void) {}
static void local_bh_disable(void) {}
static void local_bh_enable(void) {}
static u16 htons_k(u16 v) { return (u16)((v << 8) | (v >> 8)); }
#undef htons
#define htons htons_k

/* ---------------- P0-1: DPMAIF stubs + real-source extraction ---------------- */
struct work_struct {
	void (*func)(struct work_struct *);
	_Atomic bool pending;
	_Atomic bool running;
};
struct delayed_work { struct work_struct work; };
struct hrtimer {
	_Atomic bool active;
	int (*fn)(struct hrtimer *);
};
struct workqueue_struct {
	unsigned int flags;
	bool frozen;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	struct work_struct *queued;
};
static inline void INIT_WORK(struct work_struct *w, void (*fn)(struct work_struct *))
{
	w->func = fn;
	atomic_store(&w->pending, false);
	atomic_store(&w->running, false);
}
static inline void hrtimer_setup(struct hrtimer *t, int (*fn)(struct hrtimer *), int clk, int mode)
{
	(void)clk; (void)mode;
	t->fn = fn;
	atomic_store(&t->active, false);
}
static int g_hrtimer_cancel_calls;
static _Atomic int g_hrtimer_cancel_cnt;
static struct hrtimer *g_rearm_timer_in_cancel_work;
static struct hrtimer *g_rearm_timer_in_flush_wq;
static int hrtimer_cancel(struct hrtimer *t)
{
	(void)g_hrtimer_cancel_calls;
	atomic_fetch_add(&g_hrtimer_cancel_cnt, 1);
	return atomic_exchange(&t->active, false) ? 1 : 0;
}

static unsigned int g_last_wq_flags;
static _Atomic int g_queue_work_calls;
static _Atomic int g_book_db_delay_calls;
static _Atomic unsigned int g_book_db_last_delay_ms;
static _Atomic int g_flush_on_frozen_hits;
static _Atomic bool g_system_frozen;

static struct workqueue_struct *alloc_workqueue(const char *fmt, unsigned int flags, int max_active, const char *s)
{
	(void)fmt; (void)max_active; (void)s;
	struct workqueue_struct *wq = calloc(1, sizeof(*wq));
	if (!wq)
		return NULL;
	wq->flags = flags;
	g_last_wq_flags = flags;
	pthread_mutex_init(&wq->mu, NULL);
	pthread_cond_init(&wq->cv, NULL);
	return wq;
}
static void free_workqueue_sim(struct workqueue_struct *wq)
{
	if (!wq)
		return;
	pthread_mutex_destroy(&wq->mu);
	pthread_cond_destroy(&wq->cv);
	free(wq);
}
static void flush_workqueue(struct workqueue_struct *w)
{
	(void)w;
	if (g_rearm_timer_in_flush_wq) {
		atomic_store(&g_rearm_timer_in_flush_wq->active, true);
		g_rearm_timer_in_flush_wq = NULL;
	}
}
static void destroy_workqueue(struct workqueue_struct *w)
{
	free_workqueue_sim(w);
}
static bool queue_work(struct workqueue_struct *wq, struct work_struct *w)
{
	if (!wq)
		return false;
	atomic_fetch_add(&g_queue_work_calls, 1);
	pthread_mutex_lock(&wq->mu);
	if (atomic_load(&w->pending)) {
		pthread_mutex_unlock(&wq->mu);
		return false;
	}
	atomic_store(&w->pending, true);
	wq->queued = w;
	pthread_cond_broadcast(&wq->cv);
	pthread_mutex_unlock(&wq->mu);
	return true;
}
static struct workqueue_struct *g_active_wq_for_flush;
static _Thread_local struct work_struct *tls_running_work;

static bool flush_work(struct work_struct *w)
{
	struct workqueue_struct *wq = g_active_wq_for_flush;
	if (tls_running_work == w) {
		atomic_store(&g_fatal_deadlock, 1);
		return false;
	}
	if (!wq)
		return false;
	pthread_mutex_lock(&wq->mu);
	while (atomic_load(&w->pending) || atomic_load(&w->running)) {
		if (atomic_load(&w->pending) && (wq->flags & WQ_FREEZABLE) && atomic_load(&g_system_frozen)) {
			atomic_fetch_add(&g_flush_on_frozen_hits, 1);
			pthread_mutex_unlock(&wq->mu);
			return false;
		}
		if (atomic_load(&w->pending) && !atomic_load(&w->running)) {
			atomic_store(&w->pending, false);
			wq->queued = NULL;
			atomic_store(&w->running, true);
			pthread_mutex_unlock(&wq->mu);
			struct work_struct *prev = tls_running_work;
			tls_running_work = w;
			w->func(w);
			tls_running_work = prev;
			pthread_mutex_lock(&wq->mu);
			atomic_store(&w->running, false);
			pthread_cond_broadcast(&wq->cv);
			continue;
		}
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_sec += 2;
		if (pthread_cond_timedwait(&wq->cv, &wq->mu, &ts) == ETIMEDOUT) {
			atomic_store(&g_fatal_deadlock, 2);
			break;
		}
	}
	pthread_mutex_unlock(&wq->mu);
	return true;
}
static bool cancel_work_sync(struct work_struct *w)
{
	struct workqueue_struct *wq = g_active_wq_for_flush;
	if (tls_running_work == w) {
		atomic_store(&g_fatal_deadlock, 3);
		return false;
	}
	if (!wq)
		return atomic_exchange(&w->pending, false);
	pthread_mutex_lock(&wq->mu);
	bool was_pending = atomic_exchange(&w->pending, false);
	if (was_pending && wq->queued == w)
		wq->queued = NULL;
	while (atomic_load(&w->running)) {
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_sec += 2;
		if (pthread_cond_timedwait(&wq->cv, &wq->mu, &ts) == ETIMEDOUT) {
			atomic_store(&g_fatal_deadlock, 4);
			break;
		}
	}
	pthread_mutex_unlock(&wq->mu);
	if (g_rearm_timer_in_cancel_work) {
		atomic_store(&g_rearm_timer_in_cancel_work->active, true);
		g_rearm_timer_in_cancel_work = NULL;
	}
	return was_pending;
}

static _Atomic int g_pm_get_sync_calls;
static _Atomic int g_pm_put_sync_calls;
static _Atomic int g_pm_get_if_active_calls;
static _Atomic int g_pm_put_async_calls;
static _Atomic int g_pm_req_resume_calls;
static _Atomic int g_pm_get_sync_in_suspending;
static _Atomic int g_pm_put_sync_in_worker;
static _Atomic int g_pm_req_resume_ret;

static int pm_runtime_get_sync(struct device *d)
{
	atomic_fetch_add(&g_pm_get_sync_calls, 1);
	if (atomic_load(&d->rpm_status) == 1) { /* RPM_SUSPENDING */
		atomic_fetch_add(&g_pm_get_sync_in_suspending, 1);
		atomic_store(&g_fatal_deadlock, 5);
		return -EDEADLK;
	}
	atomic_fetch_add(&d->usage_cnt, 1);
	return 0;
}
static int pm_runtime_get_if_active(struct device *d)
{
	atomic_fetch_add(&g_pm_get_if_active_calls, 1);
	int st = atomic_load(&d->rpm_status);
	if (st == -1)
		return -EINVAL;
	if (st == 0) {
		atomic_fetch_add(&d->usage_cnt, 1);
		return 1;
	}
	return 0;
}
static int pm_request_resume(struct device *d)
{
	(void)d;
	atomic_fetch_add(&g_pm_req_resume_calls, 1);
	return atomic_load(&g_pm_req_resume_ret);
}
static _Atomic int g_pm_get_cnt;
static _Atomic int g_pm_put_cnt;
static int pm_runtime_get(struct device *d)
{
	atomic_fetch_add(&g_pm_get_cnt, 1);
	atomic_fetch_add(&d->usage_cnt, 1);
	return 0;
}
static int pm_runtime_put(struct device *d)
{
	atomic_fetch_add(&g_pm_put_cnt, 1);
	atomic_fetch_add(&g_pm_put_async_calls, 1);
	atomic_fetch_sub(&d->usage_cnt, 1);
	return 0;
}
static int pm_runtime_put_sync(struct device *d)
{
	atomic_fetch_add(&g_pm_put_sync_calls, 1);
	if (tls_running_work != NULL) {
		atomic_fetch_add(&g_pm_put_sync_in_worker, 1);
		atomic_store(&g_fatal_deadlock, 6);
	}
	atomic_fetch_sub(&d->usage_cnt, 1);
	return 0;
}

enum mtk_user_id { MTK_USER_DPMAIF = 0, MTK_USER_CTRL = 1 };
enum dpmaif_ring_type { DPMAIF_DRB = 0, DPMAIF_PIT, DPMAIF_BAT, DPMAIF_FRAG };
enum dpmaif_idx_type { DPMAIF_PIT_WIDX = 0, DPMAIF_PIT_RIDX, DPMAIF_BAT_WIDX, DPMAIF_BAT_RIDX };
enum dpmaif_intr_type { DPMAIF_INTR_DL_PITCNT_LEN_ERR = 0, DPMAIF_INTR_DL_BATCNT_LEN_ERR, DPMAIF_INTR_DL_FRGCNT_LEN_ERR };

struct dpmaif_res_cfg { unsigned char txq_cnt; unsigned char rxq_cnt; };
struct dpmaif_txq { unsigned int id; atomic_t to_submit_cnt; struct delayed_work doorbell_work; };
struct dpmaif_rxq { unsigned int id; atomic_t pit_rel_cnt; bool pit_cnt_err_intr_set; };
struct dpmaif_bat_ring { unsigned int type; atomic_t bat_rel_cnt; bool bat_cnt_err_intr_set; };
struct dpmaif_bat_info {
	struct dpmaif_bat_ring normal_bat_ring;
	struct dpmaif_bat_ring frag_bat_ring;
	bool frag_bat_enabled;
};
struct mtk_data_blk { struct mtk_md_dev *mdev; struct mtk_wwan_ctlb *wcb; };
struct mtk_dpmaif_ctlb {
	struct mtk_data_blk *data_blk;
	void *drv_info;
	bool dpmaif_pm_ready;
	bool dpmaif_rpm_suspended;
	atomic_t doorbell_pending;
	const struct dpmaif_res_cfg *res_cfg;
	struct workqueue_struct *doorbell_wq;
	struct work_struct doorbell_work;
	struct hrtimer doorbell_timer;
	struct dpmaif_txq *txqs;
	struct dpmaif_rxq *rxqs;
	struct dpmaif_bat_info bat_info;
};
#define DCB_TO_MDEV(dcb) ((dcb)->data_blk->mdev)
#define DCB_TO_DEV(dcb) ((dcb)->data_blk->mdev->dev)
#define DCB_TO_DEV_STR(dcb) ((dcb)->data_blk->mdev->dev_str)

static _Atomic int g_ds_lock_cnt;
static _Atomic int g_ds_unlock_cnt;
static _Atomic int g_db_sent_cnt;
static _Atomic int g_trans_ctl_enable;
static _Atomic int g_trans_ctl_disable;
static _Atomic bool g_dev_is_reset;
static int mtk_dpmaif_doorbell_timer_func(struct hrtimer *t) { (void)t; return 0; }
static void trace_mtk_tput_data_tx(const char *s) { (void)s; }
static void mtk_pm_ds_lock(struct mtk_md_dev *m, enum mtk_user_id u) { (void)m; (void)u; atomic_fetch_add(&g_ds_lock_cnt, 1); }
static int mtk_pm_ds_wait_complete(struct mtk_md_dev *m, enum mtk_user_id u) { (void)m; (void)u; return 0; }
static void mtk_pm_ds_unlock(struct mtk_md_dev *m, enum mtk_user_id u, bool f) { (void)m; (void)u; (void)f; atomic_fetch_add(&g_ds_unlock_cnt, 1); }
static int mtk_except_linkerr_type;
static void mtk_dpmaif_common_err_handle(struct mtk_dpmaif_ctlb *d, bool f) { (void)d; (void)f; }
static int mtk_dpmaif_drv_send_doorbell(void *di, int t, int i, unsigned int cnt)
{
	(void)di; (void)t; (void)i; (void)cnt;
	atomic_fetch_add(&g_db_sent_cnt, (int)cnt);
	return 0;
}
static void mtk_dpmaif_drv_intr_complete(void *di, int t, int i, int v) { (void)di; (void)t; (void)i; (void)v; }
static int mtk_hw_mmio_check(struct mtk_md_dev *m) { (void)m; return 0; }
static int mtk_dpmaif_drv_get_ring_idx(void *di, int t, int i) { (void)di; (void)t; (void)i; return 0; }
static bool mtk_pm_check_dev_reset(struct mtk_md_dev *m) { (void)m; return atomic_load(&g_dev_is_reset); }
static int mtk_dpmaif_sw_wait_txq_stop(struct mtk_dpmaif_ctlb *d, struct dpmaif_txq *q) { (void)d; (void)q; return 0; }
static void mtk_dpmaif_book_doorbell_work(struct mtk_dpmaif_ctlb *d, unsigned int delay_ms)
{
	(void)d;
	atomic_store(&g_book_db_last_delay_ms, delay_ms);
	atomic_fetch_add(&g_book_db_delay_calls, 1);
}
static void mtk_dpmaif_sw_wait_tx_stop(struct mtk_dpmaif_ctlb *dcb);
static void mtk_dpmaif_trans_ctl(struct mtk_dpmaif_ctlb *dcb, bool en)
{
	if (en)
		atomic_fetch_add(&g_trans_ctl_enable, 1);
	else {
		atomic_fetch_add(&g_trans_ctl_disable, 1);
		mtk_dpmaif_sw_wait_tx_stop(dcb);
	}
}

static void mtk_dpmaif_doorbell_work(struct work_struct *work);
#include "extracted_mtk_dpmaif.inc"

/* ---------------- P0-2 & P1-6: SKB, CLDMA tx_done, port_tx_complete, wwan_recv ---------------- */
#define CLDMA_GPD_FLAG_HWO 0x01
#define DMA_TO_DEVICE 1
#define DIR_TX 0
#define QUEUE_XFER_DONE 1
#define LINK_ERROR_VAL 0xFFFFFFFFU
#define TRB_SRV_NUM 4
#define EXCEPT_LINK_ERR 1
#define MTK_MAX_INTF_ID 7
#define IPV4_VERSION 0x40
#define IPV6_VERSION 0x60
#define ETH_P_IP 0x0800
#define ETH_P_IPV6 0x86DD
#define IPPROTO_UDP 17

struct iphdr {
	u8 ihl_ver;
	u8 tos;
	u16 tot_len;
	u16 id;
	u16 frag_off;
	u8 ttl;
	u8 protocol;
	u16 check;
	u32 saddr;
	u32 daddr;
};
struct ipv6hdr {
	u32 vtc_flow;
	u16 payload_len;
	u8 nexthdr;
	u8 hop_limit;
	u8 saddr[16];
	u8 daddr[16];
};
_Static_assert(sizeof(struct iphdr) == 20, "iphdr size");
_Static_assert(sizeof(struct ipv6hdr) == 40, "ipv6hdr size");

struct net_device { const char *name; };
struct napi_struct { int id; };
struct sk_buff {
	unsigned char cb[64];
	u8 *data;
	unsigned int len;
	unsigned int headlen;
	u8 *full_pkt;
	unsigned int full_len;
	u16 protocol;
	struct net_device *dev;
};
struct trb {
	int vqno;
	int status;
	struct kref kref;
	void *priv;
	int (*trb_complete)(struct sk_buff *);
};
struct mtk_ccci_header { u32 packet_len; u32 status; };
struct tx_gpd { u8 gpd_flags; };
struct cldma_gpd { struct tx_gpd tx_gpd; };
struct tx_req {
	void *data_vm_addr;
	dma_addr_t data_dma_addr;
	unsigned int data_len;
	struct cldma_gpd *gpd;
	struct sk_buff *skb;
};
struct virtq { int grp; };
struct trb_srv { struct wait_queue_head trb_waitq; };
struct mtk_ctrl_trans { struct trb_srv *trb_srv[TRB_SRV_NUM]; };
struct cldma_hw;
struct cldma_hw_ops { void (*dump)(struct cldma_hw *); };
struct cldma_dev { struct cldma_hw_ops *hw_ops; struct mtk_ctrl_trans *trans; };
struct cldma_hw {
	struct mtk_md_dev *mdev;
	struct cldma_dev *cd;
	int hif_id;
	void *base_addr;
};
struct txq {
	struct cldma_hw *hw;
	struct virtq *vq;
	int txqno;
	int wr_idx;
	int free_idx;
	int req_pool_size;
	atomic_t req_budget;
	struct tx_req *req_pool;
	struct work_struct tx_done_work;
};

static _Atomic int g_dma_unmap_cnt;
static _Atomic int g_cldma_dump_cnt;
static _Atomic int g_cldma_unmask_cnt;
static _Atomic int g_cldma_trb_done_cnt;
static unsigned int g_cldma_intr_state;
static _Atomic int g_cldma_check_calls;
void t800_recovery_start(int a, int b) { (void)a; (void)b; }
static void dma_unmap_single(struct device *d, dma_addr_t a, unsigned int l, int dir)
{
	(void)d; (void)a; (void)l; (void)dir;
	atomic_fetch_add(&g_dma_unmap_cnt, 1);
}
static unsigned int mtk_cldma_check_intr_status(struct mtk_md_dev *m, void *b, int d, int q, int s)
{
	(void)m; (void)b; (void)d; (void)q; (void)s;
	int c = atomic_fetch_add(&g_cldma_check_calls, 1);
	if (c > 8) {
		atomic_store(&g_fatal_deadlock, 7);
		return 0;
	}
	return g_cldma_intr_state;
}
static void mtk_cldma_clr_intr_status(struct mtk_md_dev *m, void *b, int d, int q, int s)
{ (void)m; (void)b; (void)d; (void)q; (void)s; }
static void mtk_cldma_unmask_intr(struct mtk_md_dev *m, void *b, int d, int q, int s)
{ (void)m; (void)b; (void)d; (void)q; (void)s; atomic_fetch_add(&g_cldma_unmask_cnt, 1); }
static void mtk_except_report_evt(struct mtk_md_dev *m, int evt) { (void)m; (void)evt; }

#include "extracted_mtk_cldma_tx_done.inc"

struct mtk_ctrl_blk { struct mtk_md_dev *mdev; };
struct mtk_port_mngr { struct mtk_ctrl_blk *ctrl_blk; };
struct mtk_port_info { const char *name; };
struct mtk_port {
	struct mtk_port_mngr *port_mngr;
	struct mtk_port_info info;
	struct wait_queue_head trb_wq;
	int tx_err_cnt;
};
static _Atomic int g_ctrl_dump_cnt;
static _Atomic int g_port_trb_free_cnt;
static void mtk_ctrl_dump(struct mtk_md_dev *m) { (void)m; atomic_fetch_add(&g_ctrl_dump_cnt, 1); }
static void mtk_port_trb_free(struct kref *k) { (void)k; atomic_fetch_add(&g_port_trb_free_cnt, 1); }

#include "extracted_mtk_port_tx_complete.inc"

struct wwan_stats { u64 rx_packets; u64 rx_bytes; };
struct mtk_wwan_instance {
	struct net_device *netdev;
	struct wwan_stats stats;
	struct napi_struct wq_napis[4];
};
struct mtk_wwan_ctlb { struct mtk_wwan_instance *wwan_inst[MTK_MAX_INTF_ID + 1]; };
__u64 g_dl_total;
static _Atomic int g_netif_rx_cnt;
static _Atomic int g_napi_gro_cnt;
static _Atomic int g_kfree_skb_cnt;
static bool g_force_pull_fail;

static bool pskb_may_pull(struct sk_buff *skb, unsigned int len)
{
	if (len <= skb->headlen)
		return true;
	if (g_force_pull_fail || len > skb->len || len > skb->full_len)
		return false;
	/* Always reallocate and free old buffer so stale skb->data hits ASan UAF. */
	u8 *nb = malloc(len);
	if (!nb)
		return false;
	memcpy(nb, skb->full_pkt, len);
	free(skb->data);
	skb->data = nb;
	skb->headlen = len;
	return true;
}
static void skb_reset_mac_header(struct sk_buff *skb) { (void)skb; }
static void trace_mtk_tput_data_rx(unsigned char q, const char *s) { (void)q; (void)s; }
static void netif_receive_skb(struct sk_buff *skb) { (void)skb; atomic_fetch_add(&g_netif_rx_cnt, 1); }
static void napi_gro_receive(struct napi_struct *n, struct sk_buff *skb) { (void)n; (void)skb; atomic_fetch_add(&g_napi_gro_cnt, 1); }
static void dev_kfree_skb_any(struct sk_buff *skb) { (void)skb; atomic_fetch_add(&g_kfree_skb_cnt, 1); }

#include "extracted_mtk_wwan_recv.inc"

/* ---------------- P1-7: FSM + mtk_dev_exit ---------------- */
#define EVT_HANDLER_TIMEOUT (15 * HZ)
#define EVT_MODE_BLOCKING 0x01
#define EVT_MODE_TOHEAD 0x02
#define FSM_EVT_RET_FAIL (-1)
#define FSM_EVT_RET_ONGOING 0
#define FSM_EVT_RET_DONE 1
enum mtk_fsm_evt_id { FSM_EVT_DEV_RM = 1, FSM_EVT_XIAOMI_MODEM = 2, FSM_EVT_MAX = 16 };
enum mtk_fsm_flag { FSM_F_DFLT = 0 };
enum { EVT_TF_PAUSE = 0, EVT_TF_GATECLOSED = 1 };

struct task_struct { int id; };
struct mtk_fsm_evt {
	struct list_head entry;
	struct kref kref;
	struct mtk_md_dev *mdev;
	enum mtk_fsm_evt_id id;
	enum mtk_fsm_flag fsm_flag;
	int status;
	void *data;
	unsigned int len;
	unsigned char mode;
};
struct mtk_md_fsm {
	struct mtk_md_dev *mdev;
	struct task_struct *fsm_handler;
	unsigned long t_flag;
	struct completion paused;
	spinlock_t evtq_lock;
	struct list_head evtq;
	struct wait_queue_head evt_waitq;
};

static _Atomic int g_unbounded_wait_hits;
static _Atomic bool g_fsm_pause_complete;
static _Atomic int g_fsm_wait_ret;
static _Atomic bool g_fsm_wait_set_status;
static _Atomic int g_fsm_wait_new_status;
static _Atomic int g_fsm_start_calls;
static _Atomic int g_fsm_exit_calls;
static _Atomic int g_fsm_evt_freed;

static void mtk_fsm_evt_rel(struct kref *k)
{
	struct mtk_fsm_evt *e = container_of(k, struct mtk_fsm_evt, kref);
	atomic_fetch_add(&g_fsm_evt_freed, 1);
	free(e);
}
static void mtk_fsm_evt_put(struct mtk_fsm_evt *e) { kref_put(&e->kref, mtk_fsm_evt_rel); }
static _Atomic int g_wake_up_process_calls;
static void wake_up_process(struct task_struct *t)
{
	(void)t;
	atomic_fetch_add(&g_wake_up_process_calls, 1);
}
static void wait_for_completion(struct completion *c)
{
	(void)c;
	atomic_fetch_add(&g_unbounded_wait_hits, 1);
}
static _Atomic bool g_pm_ack_complete;
static struct completion *g_pm_ack_ptr;
static unsigned long wait_for_completion_timeout(struct completion *c, unsigned long to)
{
	if (g_pm_ack_ptr && c == g_pm_ack_ptr)
		return atomic_load(&g_pm_ack_complete) ? to : 0;
	return atomic_load(&g_fsm_pause_complete) ? to : 0;
}
static void mtk_fsm_evt_finish(struct mtk_md_fsm *fsm, struct mtk_fsm_evt *event, int retval);
static int sim_fsm_wait(struct mtk_md_fsm *fsm, struct mtk_fsm_evt *ev, int cond, unsigned long to)
{
	(void)fsm;
	if (cond)
		return (int)to;
	if (atomic_load(&g_fsm_wait_set_status))
		mtk_fsm_evt_finish(fsm, ev, atomic_load(&g_fsm_wait_new_status));
	return atomic_load(&g_fsm_wait_ret);
}
#define wait_event_timeout(wq, cond, to) ((void)(wq), sim_fsm_wait(fsm, event, !!(cond), (to)))

#include "extracted_mtk_fsm.inc"
#undef wait_event_timeout

static int mtk_fsm_start(struct mtk_md_dev *m) { (void)m; atomic_fetch_add(&g_fsm_start_calls, 1); return 0; }
static void mtk_devlink_exit(struct mtk_md_dev *m) { (void)m; }
static void mtk_pm_exit_early(struct mtk_md_dev *m) { (void)m; }
static void mtk_data_exit(struct mtk_md_dev *m) { (void)m; }
static void mtk_ctrl_exit(struct mtk_md_dev *m) { (void)m; }
static int mtk_bm_exit(struct mtk_md_dev *m);
static void mtk_pm_exit(struct mtk_md_dev *m) { (void)m; }
static void mtk_except_exit(struct mtk_md_dev *m) { (void)m; }
static void mtk_fsm_exit(struct mtk_md_dev *m) { (void)m; atomic_fetch_add(&g_fsm_exit_calls, 1); }
static void mtk_memlog_exit(struct mtk_md_dev *m) { (void)m; }
static void mtk_dbgfs_remove(void *d) { (void)d; }

/* ---------------- P2-7: mtk_bm_exit + mtk_pci_irq_handler ---------------- */
struct mtk_bm_ctrl {
	struct workqueue_struct *pool_reload_workqueue_h;
	struct workqueue_struct *pool_reload_workqueue_l;
	struct list_head pool_list;
	void *dentry;
	void *list_cache_pool;
};
static _Atomic int g_kmem_cache_destroy_cnt;
static _Atomic int g_bm_dbgfs_rm_cnt;
static void mtk_bm_debugfs_remove(void *d) { (void)d; atomic_fetch_add(&g_bm_dbgfs_rm_cnt, 1); }
static void kmem_cache_destroy(void *c) { (void)c; atomic_fetch_add(&g_kmem_cache_destroy_cnt, 1); }

#define PM_F_INIT 0
#define PM_F_SLEEP 1
#define PM_NEED_SUSPEND_SAP 1
#define EXT_EVT_H2D_PCIE_PM_SUSPEND_REQ 1
#define EXT_EVT_H2D_PCIE_PM_SUSPEND_REQ_AP 2
#define L1SS_PM 0
#define L1SS_BIT_L1(x) (1U << (x))
static bool d3l2_force_dsw;
static _Atomic int g_pm_try_lock_l1ss_calls;
static _Atomic int g_pm_entity_suspend_calls;
static _Atomic int g_pm_try_lock_l1ss_ret;
static _Atomic int g_pm_entity_suspend_ret;
static unsigned long msecs_to_jiffies(u32 ms) { return (unsigned long)ms; }
static bool cancel_delayed_work_sync(struct pm_dwork_stub *d) { (void)d; return false; }
static int mtk_pm_try_lock_l1ss(struct mtk_md_dev *m, bool lock)
{ (void)m; (void)lock; atomic_fetch_add(&g_pm_try_lock_l1ss_calls, 1); return atomic_load(&g_pm_try_lock_l1ss_ret); }
static void mtk_except_stop(struct mtk_md_dev *m) { (void)m; }
static void mtk_except_start(struct mtk_md_dev *m) { (void)m; }
static int mtk_pm_entity_suspend(struct mtk_md_dev *m, bool rt)
{ (void)m; (void)rt; atomic_fetch_add(&g_pm_entity_suspend_calls, 1); return atomic_load(&g_pm_entity_suspend_ret); }
static int mtk_pm_entity_suspend_late(struct mtk_md_dev *m, bool rt) { (void)m; (void)rt; return 0; }
static int mtk_pm_entity_resume_early(struct mtk_md_dev *m, bool rt, bool lr) { (void)m; (void)rt; (void)lr; return 0; }
static int mtk_pm_entity_resume(struct mtk_md_dev *m, bool rt, bool lr) { (void)m; (void)rt; (void)lr; return 0; }
static void mtk_hw_write_pm_cnt(struct mtk_md_dev *m, u32 cnt, bool s) { (void)m; (void)cnt; (void)s; }
static void mtk_hw_send_ext_evt(struct mtk_md_dev *m, u32 evt) { (void)m; (void)evt; }
static void mtk_pm_except_handle(struct mtk_md_dev *m, bool s) { (void)m; (void)s; }
static void mtk_pm_timeout_resume(struct mtk_md_dev *m, bool sap) { (void)m; (void)sap; }
static void mtk_hw_ds_unlock(struct mtk_md_dev *m) { (void)m; }
static int mtk_pm_enable_wake(struct mtk_md_dev *m, int st, int d, bool en) { (void)m; (void)st; (void)d; (void)en; return 0; }
static void mtk_hw_set_l1ss(struct mtk_md_dev *m, u32 b, bool en, int u) { (void)m; (void)b; (void)en; (void)u; }
static void mtk_pci_flush_work(struct mtk_md_dev *m) { (void)m; }

#include "extracted_mtk_pm_suspend.inc"

#include "extracted_mtk_bm_exit.inc"
#include "extracted_mtk_dev_exit.inc"

struct mtk_pci_priv {
	void (*irq_cb_list[32])(int, void *);
	void *irq_cb_data[32];
};
static bool mtk_cldma_irq_registed;
static _Atomic int g_pci_mask_irq_cnt;
static _Atomic int g_pci_clear_irq_cnt;
static void mtk_pci_mask_irq(struct mtk_md_dev *m, int id) { (void)m; (void)id; atomic_fetch_add(&g_pci_mask_irq_cnt, 1); }
static void mtk_pci_clear_irq(struct mtk_md_dev *m, int id) { (void)m; (void)id; atomic_fetch_add(&g_pci_clear_irq_cnt, 1); }

#include "extracted_mtk_pci_irq.inc"

static void dummy_cldma_dump(struct cldma_hw *hw) { (void)hw; atomic_fetch_add(&g_cldma_dump_cnt, 1); }
static int dummy_cldma_complete(struct sk_buff *s) { (void)s; atomic_fetch_add(&g_cldma_trb_done_cnt, 1); return 0; }

struct abba_ctx {
	struct mtk_dpmaif_ctlb *dcb;
	pthread_barrier_t bar;
};
static void *doorbell_worker_fn(void *arg)
{
	struct abba_ctx *ctx = arg;
	struct mtk_dpmaif_ctlb *dcb = ctx->dcb;
	pthread_mutex_lock(&dcb->doorbell_wq->mu);
	atomic_store(&dcb->doorbell_work.running, true);
	pthread_mutex_unlock(&dcb->doorbell_wq->mu);
	pthread_barrier_wait(&ctx->bar);
	tls_running_work = &dcb->doorbell_work;
	mtk_dpmaif_doorbell_work(&dcb->doorbell_work);
	tls_running_work = NULL;
	pthread_mutex_lock(&dcb->doorbell_wq->mu);
	atomic_store(&dcb->doorbell_work.running, false);
	pthread_cond_broadcast(&dcb->doorbell_wq->cv);
	pthread_mutex_unlock(&dcb->doorbell_wq->mu);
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
	struct device dev = { 0 };
	atomic_store(&dev.rpm_status, 0); /* RPM_ACTIVE */
	atomic_store(&dev.usage_cnt, 1);
	struct mtk_md_dev mdev = { .dev = &dev, .dev_str = "t800" };
	struct mtk_data_blk dblk = { .mdev = &mdev };
	struct dpmaif_res_cfg rcfg = { .txq_cnt = 1, .rxq_cnt = 1 };
	struct dpmaif_txq dtxq = { .id = 0 };
	struct dpmaif_rxq drxq = { .id = 0 };
	struct mtk_dpmaif_ctlb dcb;
	memset(&dcb, 0, sizeof(dcb));
	dcb.data_blk = &dblk;
	dcb.res_cfg = &rcfg;
	dcb.txqs = &dtxq;
	dcb.rxqs = &drxq;
	WRITE_ONCE(dcb.dpmaif_pm_ready, true);
	atomic_set(&dcb.doorbell_pending, 0);

	/* 1. P0-1: doorbell_wq MUST NOT carry WQ_FREEZABLE */
	CHECK(mtk_dpmaif_doorbell_task_init(&dcb) == 0, "doorbell_task_init ok");
	CHECK((dcb.doorbell_wq->flags & WQ_FREEZABLE) == 0, "P0-1: doorbell_wq omits WQ_FREEZABLE");
	g_active_wq_for_flush = dcb.doorbell_wq;

	/* 2. P0-1: frozen system suspend + suspend_late must NOT deadlock */
	atomic_store(&g_system_frozen, true);
	atomic_store(&g_flush_on_frozen_hits, 0);
	atomic_store(&g_fatal_deadlock, 0);
	atomic_set(&dtxq.to_submit_cnt, 3);
	queue_work(dcb.doorbell_wq, &dcb.doorbell_work);
	CHECK(mtk_dpmaif_suspend(&mdev, &dcb, false) == 0, "P0-1: suspend returns while frozen");
	CHECK(atomic_load(&g_flush_on_frozen_hits) == 0, "P0-1: no flush on frozen WQ_FREEZABLE");
	CHECK(atomic_read(&dcb.doorbell_pending) == 1, "P0-1: cancelled doorbell recorded pending");
	queue_work(dcb.doorbell_wq, &dcb.doorbell_work);
	CHECK(mtk_dpmaif_suspend_late(&mdev, &dcb, false) == 0, "P0-1: suspend_late returns while frozen");
	CHECK(atomic_load(&g_flush_on_frozen_hits) == 0, "P0-1: suspend_late no frozen deadlock");
	atomic_store(&g_system_frozen, false);

	/* Resume replays pending doorbell */
	atomic_store(&g_queue_work_calls, 0);
	atomic_store(&g_dev_is_reset, false);
	CHECK(mtk_dpmaif_resume(&mdev, &dcb, false, true) == 0, "resume ok");
	CHECK(atomic_load(&g_queue_work_calls) >= 1, "P0-1: resume re-queues pending doorbell");

	/* 3. P0-1: normal worker run uses async pm_runtime_put (no self-deadlock) */
	atomic_store(&g_pm_put_sync_calls, 0);
	atomic_store(&g_pm_put_async_calls, 0);
	atomic_store(&g_db_sent_cnt, 0);
	flush_work(&dcb.doorbell_work);
	CHECK(atomic_load(&g_db_sent_cnt) == 3, "normal doorbell delivered 3");
	CHECK(atomic_load(&g_pm_put_sync_calls) == 0 && atomic_load(&g_pm_put_async_calls) == 1,
	      "P0-1: worker uses async pm_runtime_put (not put_sync)");
	CHECK(atomic_load(&dev.usage_cnt) == 1, "usage_cnt balanced after worker");
	CHECK(atomic_load(&g_fatal_deadlock) == 0, "no self-deadlock");

	/* 4. P0-1: RPM_SUSPENDING ABBA race (worker vs suspend) */
	atomic_store(&dev.rpm_status, 1); /* RPM_SUSPENDING */
	atomic_store(&g_pm_get_sync_in_suspending, 0);
	atomic_store(&g_pm_req_resume_calls, 0);
	atomic_store(&g_pm_req_resume_ret, 0);
	atomic_set(&dcb.doorbell_pending, 0);
	WRITE_ONCE(dcb.dpmaif_pm_ready, true);
	struct abba_ctx actx = { .dcb = &dcb };
	pthread_barrier_init(&actx.bar, NULL, 2);
	pthread_t wt;
	CHECK(pthread_create(&wt, NULL, doorbell_worker_fn, &actx) == 0, "spawn doorbell worker");
	pthread_barrier_wait(&actx.bar);
	CHECK(mtk_dpmaif_suspend(&mdev, &dcb, true) == 0, "P0-1: runtime suspend finishes without ABBA");
	pthread_join(wt, NULL);
	pthread_barrier_destroy(&actx.bar);
	CHECK(atomic_load(&g_pm_get_sync_in_suspending) == 0, "P0-1: never calls pm_runtime_get_sync in RPM_SUSPENDING");
	CHECK(atomic_load(&g_fatal_deadlock) == 0, "P0-1: zero ABBA deadlock");
	CHECK(atomic_read(&dcb.doorbell_pending) == 1, "P0-1: deferred doorbell marked pending");

	/* 5. P0-1: RPM_RESUMING (-EINPROGRESS) re-arms delayed doorbell instead of dropping */
	WRITE_ONCE(dcb.dpmaif_pm_ready, true);
	atomic_store(&dev.rpm_status, 3); /* RPM_RESUMING */
	atomic_store(&g_pm_req_resume_ret, -EINPROGRESS);
	atomic_store(&g_book_db_delay_calls, 0);
	mtk_dpmaif_doorbell_work(&dcb.doorbell_work);
	CHECK(atomic_load(&g_book_db_delay_calls) == 1 &&
	      atomic_load(&g_book_db_last_delay_ms) == 1,
	      "P0-1: RPM_RESUMING re-arms doorbell timer at 1 ms");

	/* 5b. NEW-P1-1: rpm_suspend early abort (req_ret == 0, pm_ready == true) retries at 10 ms */
	WRITE_ONCE(dcb.dpmaif_pm_ready, true);
	WRITE_ONCE(dcb.dpmaif_rpm_suspended, false);
	atomic_set(&dcb.doorbell_pending, 0);
	atomic_set(&dtxq.to_submit_cnt, 4);
	atomic_store(&dev.rpm_status, 1); /* RPM_SUSPENDING */
	atomic_store(&g_pm_req_resume_ret, 0); /* deferred_resume=true, returns 0 */
	atomic_store(&g_book_db_delay_calls, 0);
	atomic_store(&g_book_db_last_delay_ms, 0);
	mtk_dpmaif_doorbell_work(&dcb.doorbell_work);
	CHECK(atomic_read(&dcb.doorbell_pending) == 1, "NEW-P1-1: req_ret==0 records doorbell_pending");
	CHECK(atomic_load(&g_book_db_delay_calls) == 1, "NEW-P1-1: req_ret==0 schedules delayed doorbell retry");
	CHECK(atomic_load(&g_book_db_last_delay_ms) == 10, "NEW-P1-1: req_ret==0 uses 10 ms backoff");
	/* Simulate rpm_suspend early abort returning to RPM_ACTIVE (deferred_resume cleared) */
	atomic_store(&dev.rpm_status, 0);
	atomic_store(&g_db_sent_cnt, 0);
	mtk_dpmaif_doorbell_work(&dcb.doorbell_work);
	CHECK(atomic_load(&g_db_sent_cnt) == 4 && atomic_read(&dtxq.to_submit_cnt) == 0 &&
	      atomic_read(&dcb.doorbell_pending) == 0,
	      "NEW-P1-1: delayed retry drains doorbell after rpm_suspend early abort");

	/* req_ret == 1 still uses 1 ms; error does not book; pm_ready == false does not book */
	WRITE_ONCE(dcb.dpmaif_pm_ready, true);
	atomic_store(&dev.rpm_status, 1);
	atomic_store(&g_pm_req_resume_ret, 1);
	atomic_store(&g_book_db_delay_calls, 0);
	atomic_store(&g_book_db_last_delay_ms, 0);
	mtk_dpmaif_doorbell_work(&dcb.doorbell_work);
	CHECK(atomic_load(&g_book_db_delay_calls) == 1 &&
	      atomic_load(&g_book_db_last_delay_ms) == 1,
	      "NEW-P1-1: req_ret==1 retains 1 ms retry");
	atomic_store(&g_pm_req_resume_ret, -EACCES);
	atomic_store(&g_book_db_delay_calls, 0);
	mtk_dpmaif_doorbell_work(&dcb.doorbell_work);
	CHECK(atomic_load(&g_book_db_delay_calls) == 0, "NEW-P1-1: unexpected error does not spin");

	/* After mtk_dpmaif_suspend (pm_ready == false), req_ret == 0 does NOT book timer */
	atomic_store(&dcb.doorbell_timer.active, false);
	g_rearm_timer_in_cancel_work = &dcb.doorbell_timer; /* P2-A race window */
	atomic_set(&dcb.doorbell_pending, 0);
	atomic_store(&g_hrtimer_cancel_cnt, 0);
	CHECK(mtk_dpmaif_suspend(&mdev, &dcb, true) == 0, "P2-A: suspend succeeds");
	CHECK(atomic_load(&dcb.doorbell_timer.active) == false &&
	      atomic_load(&g_hrtimer_cancel_cnt) == 2 &&
	      atomic_read(&dcb.doorbell_pending) == 1,
	      "P2-A: suspend cancels hrtimer re-armed during cancel_work_sync");
	atomic_store(&g_pm_req_resume_ret, 0);
	atomic_store(&g_book_db_delay_calls, 0);
	mtk_dpmaif_doorbell_work(&dcb.doorbell_work);
	CHECK(atomic_load(&g_book_db_delay_calls) == 0,
	      "NEW-P1-1: suspended dpmaif (pm_ready==false) does not book delayed doorbell");
	WRITE_ONCE(dcb.dpmaif_pm_ready, true);

	/* 6. P0-1: runtime PM disabled (-EINVAL) runs without calling pm_runtime_put */
	atomic_store(&dev.rpm_status, -1);
	atomic_store(&g_pm_put_async_calls, 0);
	atomic_set(&dtxq.to_submit_cnt, 2);
	mtk_dpmaif_doorbell_work(&dcb.doorbell_work);
	CHECK(atomic_load(&g_pm_put_async_calls) == 0, "P0-1: RPM disabled skips pm_runtime_put");
	CHECK(atomic_read(&dtxq.to_submit_cnt) == 0, "P0-1: RPM disabled still drains doorbell");
	/* P2-A: mtk_dpmaif_doorbell_task_exit cancels timer re-armed during flush_workqueue */
	WRITE_ONCE(dcb.dpmaif_pm_ready, true);
	WRITE_ONCE(dcb.dpmaif_rpm_suspended, true);
	atomic_store(&dcb.doorbell_timer.active, false);
	g_rearm_timer_in_flush_wq = &dcb.doorbell_timer;
	atomic_store(&g_hrtimer_cancel_cnt, 0);
	mtk_dpmaif_doorbell_task_exit(&dcb);
	CHECK(dcb.doorbell_wq == NULL &&
	      atomic_load(&dcb.doorbell_timer.active) == false &&
	      atomic_load(&g_hrtimer_cancel_cnt) == 2 &&
	      READ_ONCE(dcb.dpmaif_pm_ready) == false &&
	      READ_ONCE(dcb.dpmaif_rpm_suspended) == false,
	      "P2-A: doorbell_task_exit clears PM flags and cancels timer after flush_workqueue");
	g_active_wq_for_flush = NULL;

	/* 7. P0-2a: mtk_cldma_tx_done_work with req->skb == NULL */
	struct cldma_hw_ops hw_ops = { .dump = dummy_cldma_dump };
	struct mtk_ctrl_trans trans = { 0 };
	struct trb_srv srv = { 0 };
	trans.trb_srv[0] = &srv;
	struct cldma_dev cd = { .hw_ops = &hw_ops, .trans = &trans };
	struct cldma_hw chw = { .mdev = &mdev, .cd = &cd, .hif_id = 0 };
	struct virtq vq = { .grp = 0 };
	struct cldma_gpd gpd = { .tx_gpd = { .gpd_flags = 0 } };
	u8 vm_buf[16] = { 0 };
	struct tx_req reqs[2] = { 0 };
	reqs[0].data_vm_addr = vm_buf;
	reqs[0].data_dma_addr = 0x1000;
	reqs[0].data_len = 16;
	reqs[0].gpd = &gpd;
	reqs[0].skb = NULL;
	struct txq txq = {
		.hw = &chw, .vq = &vq, .txqno = 0, .wr_idx = 1, .free_idx = 0,
		.req_pool_size = 2, .req_pool = reqs,
	};
	atomic_set(&txq.req_budget, 0);
	atomic_store(&g_dma_unmap_cnt, 0);
	atomic_store(&g_cldma_dump_cnt, 0);
	atomic_store(&g_mtk_bug_cnt, 0);
	atomic_store(&g_pm_get_cnt, 0);
	atomic_store(&g_pm_put_cnt, 0);
	atomic_store(&g_ds_unlock_cnt, 0);
	atomic_store(&g_cldma_check_calls, 0);
	g_cldma_intr_state = 1; /* must NOT infinite-loop on goto again */
	mtk_cldma_tx_done_work(&txq.tx_done_work);
	CHECK(atomic_load(&g_mtk_bug_cnt) == 1 && atomic_load(&g_cldma_dump_cnt) == 1, "P0-2a: null skb triggers MTK_BUG + dump");
	CHECK(atomic_load(&g_dma_unmap_cnt) == 0, "P0-2a: null skb skips dma_unmap_single");
	CHECK(txq.free_idx == 0 && atomic_read(&txq.req_budget) == 0, "P0-2a: free_idx and req_budget untouched");
	CHECK(atomic_load(&g_pm_get_cnt) == 1 && atomic_load(&g_pm_put_cnt) == 1 && atomic_load(&g_ds_unlock_cnt) == 1,
	      "P0-2a: pm_runtime_put and ds_unlock balanced");
	CHECK(atomic_load(&g_fatal_deadlock) == 0, "P0-2a: no infinite goto again loop");

	/* Normal CLDMA tx_done wakes trb_waitq on 0->1 budget edge */
	struct sk_buff cskb = { 0 };
	struct trb *ctrb = (struct trb *)cskb.cb;
	ctrb->status = 1;
	ctrb->trb_complete = dummy_cldma_complete;
	reqs[0].skb = &cskb;
	g_cldma_intr_state = 0;
	atomic_store(&srv.trb_waitq.wake_cnt, 0);
	mtk_cldma_tx_done_work(&txq.tx_done_work);
	CHECK(atomic_load(&g_dma_unmap_cnt) == 1 && ctrb->status == 0 &&
	      txq.free_idx == 1 && atomic_read(&txq.req_budget) == 1 &&
	      atomic_load(&srv.trb_waitq.wake_cnt) == 1,
	      "CLDMA tx_done normal path completes and wakes 0->1");

	/* 8. P0-2b: mtk_port_tx_complete with kref == 0 does NOT UAF kref_put */
	struct mtk_ctrl_blk cblk = { .mdev = &mdev };
	struct mtk_port_mngr pmngr = { .ctrl_blk = &cblk };
	struct mtk_port port = { .port_mngr = &pmngr, .info = { .name = "at" } };
	struct mtk_ccci_header ccci = { .packet_len = 12, .status = 0 };
	struct sk_buff pskb = { .data = (u8 *)&ccci };
	struct trb *ptrb = (struct trb *)pskb.cb;
	ptrb->priv = &port;
	ptrb->status = 0;
	atomic_set(&ptrb->kref.refcount, 0);
	atomic_store(&g_kref_uaf_writes, 0);
	atomic_store(&g_mtk_bug_cnt, 0);
	CHECK(mtk_port_tx_complete(&pskb) == 0, "P0-2b: kref==0 returns 0");
	CHECK(atomic_load(&g_mtk_bug_cnt) == 1, "P0-2b: kref==0 logs MTK_BUG");
	CHECK(atomic_load(&g_kref_uaf_writes) == 0 && kref_read(&ptrb->kref) == 0,
	      "P0-2b: zero-ref trb->kref NOT decremented (no UAF write)");
	kref_init(&ptrb->kref);
	atomic_store(&g_port_trb_free_cnt, 0);
	CHECK(mtk_port_tx_complete(&pskb) == 0 && atomic_load(&g_port_trb_free_cnt) == 1,
	      "port_tx_complete normal kref==1 frees trb");

	/* 9. P1-6: mtk_wwan_data_recv with non-linear short-headlen skb (ASan OOB/UAF guarded) */
	struct net_device ndev = { .name = "wwan0" };
	struct mtk_wwan_instance winst = { .netdev = &ndev };
	struct mtk_wwan_ctlb wcb = { .wwan_inst = { &winst } };
	dblk.wcb = &wcb;

	u8 ipv4_udp[28] = { 0 };
	ipv4_udp[0] = 0x45; ipv4_udp[9] = IPPROTO_UDP;
	u8 ipv6_udp[48] = { 0 };
	ipv6_udp[0] = 0x60; ipv6_udp[6] = IPPROTO_UDP;
	u8 ipv4_tcp[28] = { 0 };
	ipv4_tcp[0] = 0x45; ipv4_tcp[9] = 6;

	/* IPv4 UDP with headlen=0 (all in frag) */
	struct sk_buff rskb = { .data = NULL, .len = sizeof(ipv4_udp), .headlen = 0,
				.full_pkt = ipv4_udp, .full_len = sizeof(ipv4_udp) };
	g_force_pull_fail = false;
	atomic_store(&g_netif_rx_cnt, 0);
	atomic_store(&g_napi_gro_cnt, 0);
	CHECK(mtk_wwan_data_recv(&dblk, &rskb, 0, 0) == 0, "P1-6: headlen=0 IPv4 UDP ok");
	CHECK(atomic_load(&g_netif_rx_cnt) == 1 && atomic_load(&g_napi_gro_cnt) == 0, "P1-6: IPv4 UDP -> netif_receive_skb");
	free(rskb.data);

	/* IPv4 UDP with headlen=4 (< 20) */
	rskb = (struct sk_buff){ .data = malloc(4), .len = sizeof(ipv4_udp), .headlen = 4,
				 .full_pkt = ipv4_udp, .full_len = sizeof(ipv4_udp) };
	memcpy(rskb.data, ipv4_udp, 4);
	atomic_store(&g_netif_rx_cnt, 0);
	CHECK(mtk_wwan_data_recv(&dblk, &rskb, 0, 0) == 0 && atomic_load(&g_netif_rx_cnt) == 1,
	      "P1-6: headlen=4 IPv4 UDP pulled without OOB/UAF");
	free(rskb.data);

	/* IPv6 UDP with headlen=20 (< 40) */
	rskb = (struct sk_buff){ .data = malloc(20), .len = sizeof(ipv6_udp), .headlen = 20,
				 .full_pkt = ipv6_udp, .full_len = sizeof(ipv6_udp) };
	memcpy(rskb.data, ipv6_udp, 20);
	atomic_store(&g_netif_rx_cnt, 0);
	CHECK(mtk_wwan_data_recv(&dblk, &rskb, 0, 0) == 0 && atomic_load(&g_netif_rx_cnt) == 1,
	      "P1-6: headlen=20 IPv6 UDP pulled without OOB/UAF");
	free(rskb.data);

	/* IPv4 TCP -> napi_gro_receive */
	rskb = (struct sk_buff){ .data = malloc(4), .len = sizeof(ipv4_tcp), .headlen = 4,
				 .full_pkt = ipv4_tcp, .full_len = sizeof(ipv4_tcp) };
	memcpy(rskb.data, ipv4_tcp, 4);
	atomic_store(&g_netif_rx_cnt, 0);
	atomic_store(&g_napi_gro_cnt, 0);
	CHECK(mtk_wwan_data_recv(&dblk, &rskb, 0, 0) == 0 &&
	      atomic_load(&g_netif_rx_cnt) == 0 && atomic_load(&g_napi_gro_cnt) == 1,
	      "P1-6: IPv4 TCP -> napi_gro_receive");
	free(rskb.data);

	/* Pull failure on short headlen must NOT OOB read */
	rskb = (struct sk_buff){ .data = malloc(4), .len = sizeof(ipv4_udp), .headlen = 4,
				 .full_pkt = ipv4_udp, .full_len = sizeof(ipv4_udp) };
	memcpy(rskb.data, ipv4_udp, 4);
	g_force_pull_fail = true;
	atomic_store(&g_napi_gro_cnt, 0);
	CHECK(mtk_wwan_data_recv(&dblk, &rskb, 0, 0) == 0 && atomic_load(&g_napi_gro_cnt) == 1,
	      "P1-6: pull failure safely routes to GRO without OOB read");
	free(rskb.data);
	g_force_pull_fail = false;

	/* Empty 0-byte skb dropped safely before mtk_wwan_set_skb */
	rskb = (struct sk_buff){ .data = NULL, .len = 0, .headlen = 0, .full_pkt = NULL, .full_len = 0 };
	atomic_store(&g_kfree_skb_cnt, 0);
	CHECK(mtk_wwan_data_recv(&dblk, &rskb, 0, 0) == -EINVAL && atomic_load(&g_kfree_skb_cnt) == 1,
	      "P1-6: 0-byte skb rejected before mtk_wwan_set_skb");

	/* 10. P1-7: FSM blocking timeout returns -ETIMEDOUT; mtk_fsm_pause bounded; mtk_dev_exit exits */
	struct task_struct ftask = { .id = 1 };
	struct mtk_md_fsm fsm;
	memset(&fsm, 0, sizeof(fsm));
	fsm.mdev = &mdev;
	fsm.fsm_handler = &ftask;
	pthread_mutex_init(&fsm.evtq_lock, NULL);
	INIT_LIST_HEAD(&fsm.evtq);
	mdev.fsm = &fsm;

	atomic_store(&g_fsm_wait_ret, 0);
	atomic_store(&g_fsm_wait_set_status, false);
	atomic_store(&g_fsm_pause_complete, false);
	atomic_store(&g_unbounded_wait_hits, 0);
	atomic_store(&g_fsm_start_calls, 0);
	atomic_store(&g_fsm_exit_calls, 0);
	int sret = mtk_fsm_evt_submit(&mdev, FSM_EVT_DEV_RM, 0, NULL, 0, EVT_MODE_BLOCKING | EVT_MODE_TOHEAD);
	CHECK(sret == -ETIMEDOUT, "P1-7: blocking fsm submit timeout returns -ETIMEDOUT (not 0)");
	/* Drain queued event ref from fsm.evtq so LSan reports 0 leaks */
	while (!list_empty(&fsm.evtq)) {
		struct mtk_fsm_evt *e = container_of(fsm.evtq.next, struct mtk_fsm_evt, entry);
		fsm.evtq.next = e->entry.next;
		fsm.evtq.next->prev = &fsm.evtq;
		mtk_fsm_evt_put(e);
	}

	atomic_store(&g_wake_up_process_calls, 0);
	CHECK(mtk_fsm_pause(&mdev) == -ETIMEDOUT, "P1-7: mtk_fsm_pause times out cleanly");
	CHECK(atomic_load(&g_unbounded_wait_hits) == 0, "P1-7: no unbounded wait_for_completion");
	CHECK(!test_bit(EVT_TF_PAUSE, &fsm.t_flag), "P1-7: EVT_TF_PAUSE cleared on timeout");
	CHECK(atomic_load(&g_wake_up_process_calls) == 2,
	      "NEW-P1-3: mtk_fsm_pause calls wake_up_process on timeout after clearing EVT_TF_PAUSE");

	/* 10b. NEW-P1-3: mtk_pm_suspend_device aborts with -EBUSY when mtk_fsm_pause times out */
	pthread_mutex_init(&mdev.pm.ds_spinlock, NULL);
	mdev.pm.cfg.suspend_wait_timeout_ms = 1000;
	mdev.pm.state = 0;
	mdev.pm.md_pm_flag = 0;
	atomic_set(&mdev.pm.ds_lock_refcnt, 0);
	g_pm_ack_ptr = &mdev.pm.pm_ack;
	atomic_store(&g_pm_ack_complete, true);
	atomic_store(&g_pm_try_lock_l1ss_calls, 0);
	atomic_store(&g_pm_try_lock_l1ss_ret, 0);
	atomic_store(&g_pm_entity_suspend_calls, 0);
	atomic_store(&g_pm_entity_suspend_ret, 0);
	atomic_store(&g_fsm_start_calls, 0);
	atomic_store(&g_fsm_pause_complete, false);
	atomic_store(&g_wake_up_process_calls, 0);
	CHECK(mtk_pm_suspend_device(&mdev, true) == -EBUSY,
	      "NEW-P1-3: mtk_pm_suspend_device returns -EBUSY on mtk_fsm_pause -ETIMEDOUT");
	CHECK(atomic_load(&g_pm_entity_suspend_calls) == 0 &&
	      atomic_load(&g_pm_try_lock_l1ss_calls) == 0 &&
	      atomic_load(&g_fsm_start_calls) == 0 &&
	      !test_bit(PM_F_SLEEP, &mdev.pm.state),
	      "NEW-P1-3: mtk_pm_suspend_device does not call entity_suspend/l1ss on pause timeout");
	CHECK(atomic_load(&g_wake_up_process_calls) == 2,
	      "NEW-P1-3: wake_up_process invoked during suspend-triggered pause timeout");
	mdev.fsm = NULL;
	CHECK(mtk_pm_suspend_device(&mdev, true) == -EINVAL &&
	      atomic_load(&g_pm_entity_suspend_calls) == 0,
	      "NEW-P1-3: mtk_pm_suspend_device propagates non-timeout -EINVAL");
	mdev.fsm = &fsm;
	atomic_store(&g_fsm_pause_complete, true);
	CHECK(mtk_pm_suspend_device(&mdev, true) == 0 &&
	      atomic_load(&g_pm_entity_suspend_calls) == 1,
	      "NEW-P1-3: mtk_pm_suspend_device succeeds when mtk_fsm_pause completes");
	clear_bit(EVT_TF_PAUSE, &fsm.t_flag);
	mdev.pm.state = 0;
	atomic_store(&g_fsm_pause_complete, false);
	g_pm_ack_ptr = NULL;
	pthread_mutex_destroy(&mdev.pm.ds_spinlock);

	struct mtk_bm_ctrl *bm_exit = calloc(1, sizeof(*bm_exit));
	INIT_LIST_HEAD(&bm_exit->pool_list);
	mdev.bm_ctrl = bm_exit;
	mtk_dev_exit(&mdev);
	mdev.bm_ctrl = NULL;
	CHECK(atomic_load(&g_fsm_start_calls) == 0 && atomic_load(&g_fsm_exit_calls) == 1,
	      "P1-7: mtk_dev_exit skips pause/start on timeout and completes teardown");
	while (!list_empty(&fsm.evtq)) {
		struct mtk_fsm_evt *e = container_of(fsm.evtq.next, struct mtk_fsm_evt, entry);
		fsm.evtq.next = e->entry.next;
		fsm.evtq.next->prev = &fsm.evtq;
		mtk_fsm_evt_put(e);
	}

	/* Done & Fail returns preserved */
	atomic_store(&g_fsm_wait_ret, 5);
	atomic_store(&g_fsm_wait_set_status, true);
	atomic_store(&g_fsm_wait_new_status, FSM_EVT_RET_DONE);
	CHECK(mtk_fsm_evt_submit(&mdev, FSM_EVT_DEV_RM, 0, NULL, 0, EVT_MODE_BLOCKING) == FSM_EVT_RET_DONE,
	      "P1-7: blocking submit done returns FSM_EVT_RET_DONE");
	INIT_LIST_HEAD(&fsm.evtq);
	pthread_mutex_destroy(&fsm.evtq_lock);

	/* 11. P2-7: mtk_bm_exit non-empty pool_list -> -EBUSY, no kmem_cache_destroy */
	struct mtk_bm_ctrl *bm = calloc(1, sizeof(*bm));
	struct list_head dummy_node;
	INIT_LIST_HEAD(&bm->pool_list);
	list_add(&dummy_node, &bm->pool_list);
	mdev.bm_ctrl = bm;
	atomic_store(&g_kmem_cache_destroy_cnt, 0);
	atomic_store(&g_bm_dbgfs_rm_cnt, 0);
	CHECK(mtk_bm_exit(&mdev) == -EBUSY, "P2-7: mtk_bm_exit returns -EBUSY when pool_list non-empty");
	CHECK(atomic_load(&g_kmem_cache_destroy_cnt) == 0 && atomic_load(&g_bm_dbgfs_rm_cnt) == 1,
	      "P2-7: mtk_bm_exit skips kmem_cache_destroy on non-empty pool");
	free(bm);

	/* 12. P2-7: mtk_pci_irq_handler masks & clears unhandled IRQ when registered */
	struct mtk_pci_priv ppriv = { 0 };
	mdev.hw_priv = &ppriv;
	mtk_cldma_irq_registed = true;
	atomic_store(&g_pci_mask_irq_cnt, 0);
	atomic_store(&g_pci_clear_irq_cnt, 0);
	atomic_store(&g_mtk_bug_cnt, 0);
	CHECK(mtk_pci_irq_handler(&mdev, BIT(30)) == IRQ_HANDLED, "P2-7: irq handler returns IRQ_HANDLED");
	CHECK(atomic_load(&g_mtk_bug_cnt) == 1 && atomic_load(&g_pci_mask_irq_cnt) == 1 &&
	      atomic_load(&g_pci_clear_irq_cnt) == 1,
	      "P2-7: unhandled registered IRQ is masked and cleared");

	printf("WWAN_DPMAIF_FSM_RX_HOST_TEST_PASS checks=%d\n", g_pass);
	return 0;
}
