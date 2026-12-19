// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host unit tests for mtk_pcie_wwan (0020 tmi/ parity) and minimal
 * wwan_gpio_pwrctl signature/export alignment.
 *
 * Includes real extracted macro/function bodies from:
 *   - xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_debug.h
 *   - xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_cldma.c
 *   - xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_ctrl_plane.c
 *   - xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_port.c
 *   - xring-modules/drivers/modem/mediatek/wwan/pwrctl/device/mtk_pwrctl_device.c
 */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define EXPORT_SYMBOL(sym)
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define READ_ONCE(x) atomic_load_explicit((_Atomic __typeof__(x) *)&(x), memory_order_relaxed)
#define WRITE_ONCE(x, v) atomic_store_explicit((_Atomic __typeof__(x) *)&(x), (v), memory_order_relaxed)
#define IRQ_NOTCONNECTED (-1)

#define HW_QUEUE_NUM 8
#define HIF_ID_BITMASK 0x1
#define VQ_NUM 16
#define HIF_CLASS_SHIFT 4
#define HIF_CLASS_WIDTH 4
#define HIF_CLASS_NUM 2
#define TRB_SRV_NUM 4
#define PF_KTHREAD 0x00200000U
#define MTK_DFLT_TRB_TIMEOUT 100

enum trb_cmd_type {
	TRB_CMD_ENABLE = 1,
	TRB_CMD_DISABLE = 2,
	TRB_CMD_TX = 3,
};

enum pwrctl_state {
	PWRCTL_STATE_PWROFF = 0,
	PWRCTL_STATE_PWRON = 1,
};

enum pwrctl_flags {
	PWRCTL_SKIP_SUSPEND_OFF = 0,
	PWRCTL_WARM_RESET = 1,
	PWRCTL_SOFT_OFF_FAIL = 2,
	PWRCTL_PMIC_FAULTB = 3,
};

enum pwrctl_ctrl_req {
	PWRCTL_CONTROLLER_REQUEST_REMOVE_PORT = 1,
	PWRCTL_CONTROLLER_REQUEST_SCAN_PORT = 2,
};

typedef struct {
	_Atomic int counter;
} atomic_t;

static inline void atomic_set(atomic_t *v, int i)
{
	atomic_store_explicit(&v->counter, i, memory_order_release);
}

static inline int atomic_read(const atomic_t *v)
{
	return atomic_load_explicit(&v->counter, memory_order_acquire);
}

static inline int atomic_cmpxchg(atomic_t *v, int old, int newv)
{
	int expected = old;
	atomic_compare_exchange_strong_explicit(&v->counter, &expected, newv,
						memory_order_acq_rel, memory_order_acquire);
	return expected;
}

static inline int atomic_fetch_inc(atomic_t *v)
{
	return atomic_fetch_add_explicit(&v->counter, 1, memory_order_acq_rel);
}

static inline void atomic_dec(atomic_t *v)
{
	atomic_fetch_sub_explicit(&v->counter, 1, memory_order_acq_rel);
}

struct mutex {
	pthread_mutex_t lock;
	bool inited;
};

static inline void mutex_init(struct mutex *m)
{
	if (m->inited)
		pthread_mutex_destroy(&m->lock);
	pthread_mutex_init(&m->lock, NULL);
	m->inited = true;
}

static inline void mutex_destroy(struct mutex *m)
{
	if (m->inited) {
		pthread_mutex_destroy(&m->lock);
		m->inited = false;
	}
}

typedef pthread_mutex_t spinlock_t;
#define DEFINE_SPINLOCK(x) spinlock_t x __attribute__((unused)) = PTHREAD_MUTEX_INITIALIZER
#define spin_lock_irqsave(l, f) do { (f) = 0; pthread_mutex_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); pthread_mutex_unlock(l); } while (0)

static inline void mutex_lock(struct mutex *m)
{
	pthread_mutex_lock(&m->lock);
}

static inline int mutex_trylock(struct mutex *m)
{
	return pthread_mutex_trylock(&m->lock) == 0 ? 1 : 0;
}

static inline void mutex_unlock(struct mutex *m)
{
	pthread_mutex_unlock(&m->lock);
}

struct kref {
	atomic_t refcount;
};

static inline void kref_init(struct kref *kref)
{
	atomic_set(&kref->refcount, 1);
}

static inline void kref_get(struct kref *kref)
{
	atomic_fetch_inc(&kref->refcount);
}

static inline int kref_put(struct kref *kref, void (*release)(struct kref *))
{
	if (atomic_fetch_sub_explicit(&kref->refcount.counter, 1, memory_order_acq_rel) == 1) {
		release(kref);
		return 1;
	}
	return 0;
}

static inline void set_bit(int nr, unsigned long *addr)
{
	*addr |= (1UL << nr);
}

static inline void clear_bit(int nr, unsigned long *addr)
{
	*addr &= ~(1UL << nr);
}

static inline bool test_bit(int nr, const unsigned long *addr)
{
	return ((*addr) & (1UL << nr)) != 0UL;
}

struct device {
	const char *name;
};

struct mtk_md_dev {
	struct device *dev;
};

static _Atomic int g_warn_on_once_cnt;
static _Atomic int g_pr_err_cnt;

#define WARN_ON_ONCE(cond)                                    \
	({                                                    \
		int __ret = !!(cond);                         \
		if (__ret)                                    \
			atomic_fetch_add(&g_warn_on_once_cnt, 1); \
		__ret;                                        \
	})

#define pr_err(fmt, ...) do { (void)sizeof(fmt); atomic_fetch_add(&g_pr_err_cnt, 1); } while (0)
#define pr_err_ratelimited(fmt, ...) do { (void)sizeof(fmt); atomic_fetch_add(&g_pr_err_cnt, 1); } while (0)
#define dev_err(dev, fmt, ...) do { (void)(dev); (void)sizeof(fmt); } while (0)
#define dev_warn(dev, fmt, ...) do { (void)(dev); (void)sizeof(fmt); } while (0)
#define dev_info(dev, fmt, ...) do { (void)(dev); (void)sizeof(fmt); } while (0)
#define MTK_ERR(mdev, fmt, ...) do { (void)(mdev); (void)sizeof(fmt); } while (0)

#include "extracted_mtk_debug_macros.inc"

struct wait_queue_head {
	_Atomic int wake_cnt;
};

static inline void wake_up(struct wait_queue_head *wq)
{
	atomic_fetch_add_explicit(&wq->wake_cnt, 1, memory_order_release);
}

struct sk_buff {
	unsigned char cb[64];
	void *data;
};

struct sk_buff_head {
	struct sk_buff *head;
};

static inline bool skb_queue_empty(const struct sk_buff_head *q)
{
	return q->head == NULL;
}

static inline struct sk_buff *skb_peek(struct sk_buff_head *q)
{
	return q->head;
}

static inline void skb_unlink(struct sk_buff *skb, struct sk_buff_head *q)
{
	if (q->head == skb)
		q->head = NULL;
}

static inline void *skb_put(struct sk_buff *skb, unsigned int len)
{
	(void)len;
	return skb->data;
}

struct trb {
	int cmd;
	int vqno;
	int status;
	struct kref kref;
};

struct virtq {
	int hif_id;
	int txqno;
	int grp;
	int tx_burst_cnt;
};

struct trb_srv;
struct mtk_ctrl_trans;

struct hif_ops {
	int (*submit_tx)(void *dev, struct sk_buff *skb);
	int (*get_tx_budget)(void *dev, struct virtq *vq);
};

struct mtk_ctrl_trans {
	struct mtk_md_dev *mdev;
	struct sk_buff_head skb_list[VQ_NUM];
	struct virtq *vq_tbl;
	struct hif_ops *ops[HIF_CLASS_NUM];
	void *dev[HIF_CLASS_NUM];
	struct trb_srv *trb_srv[TRB_SRV_NUM];
};

struct task_struct;

struct trb_srv {
	struct mtk_ctrl_trans *trans;
	struct task_struct *trb_thread;
	int vq_start;
	int vq_cnt;
	struct wait_queue_head trb_waitq;
};

struct cldma_dev;
struct cldma_hw;

struct txq {
	struct cldma_hw *hw;
	int txqno;
	struct virtq *vq;
	int req_pool_size;
	atomic_t req_budget;
};

struct cldma_hw {
	struct cldma_dev *cd;
	struct txq *txq[HW_QUEUE_NUM];
};

struct cldma_dev {
	struct mtk_ctrl_trans *trans;
	struct cldma_hw *cldma_hw[2];
};

static unsigned int g_flushed_vq_mask;
static int g_kthread_stop_cnt;
static int g_devm_kfree_cnt;
static bool g_slot_null_before_kfree = true;
static struct mtk_ctrl_trans *g_exit_check_trans;
static int g_exit_check_idx;

static void mtk_ctrl_vq_flush(struct trb_srv *srv, int vqno)
{
	(void)srv;
	if (vqno >= 0 && vqno < 32)
		g_flushed_vq_mask |= (1U << vqno);
}

static int kthread_stop(struct task_struct *k)
{
	(void)k;
	g_kthread_stop_cnt++;
	return 0;
}

static void devm_kfree(struct device *d, void *p)
{
	(void)d;
	if (g_exit_check_trans &&
	    g_exit_check_trans->trb_srv[g_exit_check_idx] != NULL)
		g_slot_null_before_kfree = false;
	g_devm_kfree_cnt++;
	free(p);
}

#include "extracted_mtk_cldma_get_tx_budget.inc"
#include "extracted_mtk_ctrl_vqs_is_empty.inc"

/* Minimal task/port stubs for mtk_port_kthread_stopping / vq_enable / vq_disable */
struct task_struct {
	unsigned int flags;
};

static struct task_struct g_cur_task;
#define current (&g_cur_task)
static bool g_kthread_stop;

static inline bool kthread_should_stop(void)
{
	return g_kthread_stop;
}

struct trb_open_priv {
	int dummy;
};

struct mtk_ctrl_blk {
	void *bm_pool;
	struct mtk_md_dev *mdev;
};

struct mtk_port_mngr {
	struct mtk_ctrl_blk *ctrl_blk;
};

struct mtk_port_info {
	const char *name;
};

struct mtk_port {
	struct mtk_port_mngr *port_mngr;
	struct mtk_port_info info;
	struct wait_queue_head trb_wq;
	struct mutex write_lock;
};

static struct sk_buff *g_alloc_skb;
static int g_submit_ret;
static int g_wait_ret;
static int g_wait_new_status;
static bool g_wait_sets_status;
static int g_trb_free_cnt;

static struct sk_buff *mtk_bm_alloc(void *pool)
{
	(void)pool;
	return g_alloc_skb;
}

static void mtk_port_trb_free(struct kref *kref)
{
	(void)kref;
	g_trb_free_cnt++;
}

static int mtk_port_open_trb_complete(struct sk_buff *skb)
{
	(void)skb;
	return 0;
}

static int mtk_port_close_trb_complete(struct sk_buff *skb)
{
	(void)skb;
	return 0;
}

static void mtk_port_trb_init(struct mtk_port *port, struct trb *trb, int cmd,
			      int (*cb)(struct sk_buff *))
{
	(void)port;
	(void)cb;
	memset(trb, 0, sizeof(*trb));
	trb->cmd = cmd;
	trb->status = 1; /* pending */
	kref_init(&trb->kref);
}

static int mtk_ctrl_trb_submit(struct mtk_ctrl_blk *blk, struct sk_buff *skb, bool blocking)
{
	(void)blk;
	(void)skb;
	(void)blocking;
	return g_submit_ret;
}

static int sim_wait_event_timeout(struct trb *trb, int cond_now, int timeout)
{
	(void)timeout;
	if (cond_now)
		return timeout;
	if (g_wait_sets_status)
		trb->status = g_wait_new_status;
	return g_wait_ret;
}

#define wait_event_timeout(wq, cond, timeout) \
	((void)(wq), sim_wait_event_timeout(trb, !!(cond), (timeout)))

#include "extracted_mtk_port_vq.inc"

/* Minimal pwrctl stubs for mtk_pwrctl_fldr_remove_rescan / trigger_MDEE */
struct gpio_desc {
	int id;
	_Atomic int val;
	_Atomic int set_cnt;
};

struct platform_device {
	struct device dev;
};

struct work_struct {
	void (*func)(struct work_struct *);
	bool pending;
	bool running;
};

static pthread_mutex_t g_wq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wq_cv = PTHREAD_COND_INITIALIZER;
static struct work_struct *g_wq_item;
static bool g_wq_stop;
static bool g_wq_hold;

static inline void INIT_WORK(struct work_struct *w, void (*fn)(struct work_struct *))
{
	w->func = fn;
	w->pending = false;
	w->running = false;
}

static bool schedule_work(struct work_struct *w)
{
	pthread_mutex_lock(&g_wq_mu);
	if (w->pending) {
		pthread_mutex_unlock(&g_wq_mu);
		return false;
	}
	w->pending = true;
	g_wq_item = w;
	pthread_cond_broadcast(&g_wq_cv);
	pthread_mutex_unlock(&g_wq_mu);
	return true;
}

static bool cancel_work_sync(struct work_struct *w)
{
	pthread_mutex_lock(&g_wq_mu);
	bool was_pending = w->pending;
	if (was_pending) {
		w->pending = false;
		if (g_wq_item == w)
			g_wq_item = NULL;
	}
	while (w->running)
		pthread_cond_wait(&g_wq_cv, &g_wq_mu);
	pthread_mutex_unlock(&g_wq_mu);
	return was_pending;
}

static void wq_drain_idle(struct work_struct *w)
{
	pthread_mutex_lock(&g_wq_mu);
	while (w->pending || w->running)
		pthread_cond_wait(&g_wq_cv, &g_wq_mu);
	pthread_mutex_unlock(&g_wq_mu);
}

static void *sys_wq_worker(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&g_wq_mu);
	while (true) {
		while ((!g_wq_item || g_wq_hold) && !g_wq_stop)
			pthread_cond_wait(&g_wq_cv, &g_wq_mu);
		if (g_wq_stop && !g_wq_item)
			break;
		struct work_struct *w = g_wq_item;
		g_wq_item = NULL;
		if (!w || !w->pending)
			continue;
		w->pending = false;
		w->running = true;
		pthread_mutex_unlock(&g_wq_mu);
		w->func(w);
		pthread_mutex_lock(&g_wq_mu);
		w->running = false;
		pthread_cond_broadcast(&g_wq_cv);
	}
	pthread_mutex_unlock(&g_wq_mu);
	return NULL;
}

struct pwrctl_pm {
	unsigned long flags;
	int state;
};

struct pwrctl_irq {
	int reboot;
	int faultb;
	int pcie_wake;
};

struct pwrctl_gpio {
	struct gpio_desc *mode_ctrl;
	struct gpio_desc *modem_dump;
};

struct pwrctl_mdev;

struct pwrctl_dev_mngr {
	struct device *dev;
	struct pwrctl_mdev *mdev;
	struct pwrctl_irq irq;
	struct pwrctl_gpio gpio;
	struct work_struct mdee_work;
	atomic_t mdee_pending;
	struct mutex op_lock;
	struct mutex notify_lock;
};

struct pwrctl_mdev {
	struct platform_device *pdev;
	struct pwrctl_pm pm;
	struct pwrctl_dev_mngr dev_mngr;
};

static struct pwrctl_dev_mngr *dev_mngr;
static struct pwrctl_dev_mngr *mdee_dev_mngr __attribute__((unused));
static DEFINE_SPINLOCK(dev_mngr_lock);
static _Thread_local bool g_in_irq;
static _Atomic int g_mdelay_in_irq_hits;
static _Atomic int g_usleep_in_irq_hits;
static _Atomic int g_usleep_calls;
static _Atomic unsigned long g_last_usleep_min;
static _Atomic unsigned long g_last_usleep_max;
static _Atomic int g_pulse_active;
static _Atomic int g_pulse_overlap;
static _Atomic int g_mdelay_total;
static _Atomic bool g_fast_usleep;
static int g_remove_port_ret;
static int g_scan_port_ret;
static int g_remove_port_calls;
static int g_scan_port_calls;
static int g_mode_off_calls;
static int g_mode_preboot_calls;

static inline void udelay(unsigned int us) { (void)us; }
static inline void mdelay(unsigned int ms)
{
	if (g_in_irq)
		atomic_fetch_add(&g_mdelay_in_irq_hits, 1);
	atomic_fetch_add(&g_mdelay_total, (int)ms);
}
static inline void usleep_range(unsigned long lo, unsigned long hi)
{
	if (g_in_irq)
		atomic_fetch_add(&g_usleep_in_irq_hits, 1);
	atomic_fetch_add(&g_usleep_calls, 1);
	atomic_store(&g_last_usleep_min, lo);
	atomic_store(&g_last_usleep_max, hi);
	if (atomic_load(&g_fast_usleep))
		sched_yield();
	else
		usleep(200);
}
static inline void msleep(unsigned int ms) { (void)ms; }
static inline void GPIO_SET_MODE_OFF(void) { g_mode_off_calls++; }
static inline void GPIO_SET_MODE_PREBOOT(void) { g_mode_preboot_calls++; }

static void mtk_pwrctl_gpio_set_value(struct gpio_desc *desc, int value)
{
	if (!desc)
		return;
	if (desc->id == 2) {
		if (value == 1) {
			if (atomic_fetch_add(&g_pulse_active, 1) != 0)
				atomic_fetch_add(&g_pulse_overlap, 1);
		} else {
			atomic_fetch_sub(&g_pulse_active, 1);
		}
	}
	atomic_store(&desc->val, value);
	atomic_fetch_add(&desc->set_cnt, 1);
}

static int mtk_pwrctl_get_power_state(struct pwrctl_mdev *mdev)
{
	return mdev->pm.state;
}

static void mtk_pwrctl_set_power_state(struct pwrctl_mdev *mdev, int state)
{
	mdev->pm.state = state;
}

static bool mtk_pwrctl_is_ready_state(struct pwrctl_mdev *mdev)
{
	return mdev->pm.state == PWRCTL_STATE_PWRON &&
	       !test_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags) &&
	       !test_bit(PWRCTL_PMIC_FAULTB, &mdev->pm.flags);
}

static int mtk_pwrctl_request_to_controller(struct pwrctl_mdev *mdev, int req)
{
	(void)mdev;
	if (req == PWRCTL_CONTROLLER_REQUEST_REMOVE_PORT) {
		g_remove_port_calls++;
		return g_remove_port_ret;
	}
	if (req == PWRCTL_CONTROLLER_REQUEST_SCAN_PORT) {
		g_scan_port_calls++;
		return g_scan_port_ret;
	}
	return -EINVAL;
}

static int mtk_pwrctl_dev_gpio_init(struct pwrctl_dev_mngr *dm) { (void)dm; return 0; }
static void mtk_pwrctl_dev_gpio_uninit(struct pwrctl_dev_mngr *dm) { (void)dm; }
static void mdm_mdr_exception_register(void) {}
static void mdm_mdr_exception_unregister(void) {}

#include "extracted_mtk_pwrctl.inc"

struct budget_race_ctx {
	struct txq *txq;
	struct trb_srv *srv;
	int iters;
};

static void *tx_done_thread(void *arg)
{
	struct budget_race_ctx *ctx = arg;
	struct txq *txq = ctx->txq;

	for (int i = 0; i < ctx->iters; i++) {
		if (atomic_fetch_inc(&txq->req_budget) == 0 &&
		    txq->vq && txq->vq->grp >= 0 && txq->vq->grp < TRB_SRV_NUM &&
		    txq->hw->cd && txq->hw->cd->trans &&
		    txq->hw->cd->trans->trb_srv[txq->vq->grp])
			wake_up(&txq->hw->cd->trans->trb_srv[txq->vq->grp]->trb_waitq);
	}
	return NULL;
}

static void *tx_submit_thread(void *arg)
{
	struct budget_race_ctx *ctx = arg;
	struct txq *txq = ctx->txq;

	for (int i = 0; i < ctx->iters; i++) {
		int cur = atomic_read(&txq->req_budget);
		while (cur > 0) {
			if (atomic_compare_exchange_weak_explicit(
				    &txq->req_budget.counter, &cur, cur - 1,
				    memory_order_acq_rel, memory_order_acquire))
				break;
		}
	}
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
	/* 1. MTK_DBG_ASSERT disabled; MTK_BUG_ON / MTK_BUG use WARN_ON_ONCE without NULL deref */
#ifdef MTK_DBG_ASSERT
	CHECK(false, "MTK_DBG_ASSERT must be disabled");
#else
	CHECK(true, "MTK_DBG_ASSERT is disabled");
#endif
	struct device dev = { .name = "t800" };
	struct mtk_md_dev mdev = { .dev = &dev };
	struct mtk_md_dev mdev_null_dev = { .dev = NULL };
	atomic_store(&g_warn_on_once_cnt, 0);
	atomic_store(&g_pr_err_cnt, 0);
	MTK_BUG_ON();
	MTK_BUG(&mdev);
	MTK_BUG((struct mtk_md_dev *)NULL);
	MTK_BUG(&mdev_null_dev);
	CHECK(atomic_load(&g_warn_on_once_cnt) == 4, "MTK_BUG_ON and MTK_BUG (incl. NULL mdev/dev) emit WARN_ON_ONCE");

	/* 2. mtk_cldma_get_tx_budget bounds & normal reads */
	struct cldma_dev cd = { 0 };
	struct cldma_hw hw = { .cd = &cd };
	struct txq txq = { .hw = &hw, .txqno = 3 };
	struct virtq vq = { .hif_id = 0, .txqno = 3, .grp = 1 };
	CHECK(mtk_cldma_get_tx_budget(NULL, &vq) == -EFAULT, "null cd rejected");
	CHECK(mtk_cldma_get_tx_budget(&cd, NULL) == -EFAULT, "null vq rejected");
	vq.txqno = -1;
	CHECK(mtk_cldma_get_tx_budget(&cd, &vq) == -EFAULT, "negative txqno rejected");
	vq.txqno = HW_QUEUE_NUM;
	CHECK(mtk_cldma_get_tx_budget(&cd, &vq) == -EFAULT, "oob txqno rejected");
	vq.txqno = 3;
	CHECK(mtk_cldma_get_tx_budget(&cd, &vq) == -EFAULT, "null hw rejected");
	cd.cldma_hw[0] = &hw;
	CHECK(mtk_cldma_get_tx_budget(&cd, &vq) == -EFAULT, "null txq rejected");
	hw.txq[3] = &txq;
	txq.vq = &vq;
	atomic_set(&txq.req_budget, 0);
	CHECK(mtk_cldma_get_tx_budget(&cd, &vq) == 0, "budget 0 returned");
	atomic_set(&txq.req_budget, 7);
	CHECK(mtk_cldma_get_tx_budget(&cd, &vq) == 7, "budget 7 returned");

	/* 3. mtk_ctrl_vqs_is_empty: vq_start+vq_cnt, cap at VQ_NUM, budget==0 skip */
	struct mtk_ctrl_trans trans = { 0 };
	struct virtq vq_tbl[VQ_NUM] = { 0 };
	struct hif_ops ops = { .get_tx_budget = mtk_cldma_get_tx_budget };
	struct trb_srv srv = { .trans = NULL, .vq_start = 4, .vq_cnt = 4 };
	CHECK(mtk_ctrl_vqs_is_empty(&srv) == true, "null trans treated as empty");

	trans.vq_tbl = vq_tbl;
	trans.ops[0] = &ops;
	trans.dev[0] = &cd;
	trans.trb_srv[1] = &srv;
	cd.trans = &trans;
	srv.trans = &trans;
	vq_tbl[5].hif_id = 0;
	vq_tbl[5].txqno = 3;
	struct sk_buff skb = { 0 };
	struct trb *trb = (struct trb *)skb.cb;
	trb->cmd = TRB_CMD_TX;
	trb->vqno = 5;
	trans.skb_list[5].head = &skb;
	atomic_set(&txq.req_budget, 0);
	CHECK(mtk_ctrl_vqs_is_empty(&srv) == true, "TX skb at idx 5 with 0 budget skipped");
	/* P2-7: -EFAULT from get_tx_budget must be skipped (<= 0), not livelock */
	vq_tbl[5].txqno = 99;
	CHECK(mtk_ctrl_vqs_is_empty(&srv) == true, "P2-7: TX skb with -EFAULT budget skipped");
	vq_tbl[5].txqno = 3;
	atomic_set(&txq.req_budget, 1);
	CHECK(mtk_ctrl_vqs_is_empty(&srv) == false, "TX skb at idx 5 with budget>0 is not empty");
	trb->cmd = TRB_CMD_ENABLE;
	atomic_set(&txq.req_budget, 0);
	CHECK(mtk_ctrl_vqs_is_empty(&srv) == false, "ENABLE skb not skipped on 0 budget");
	/* OOB hif_class index does not deref ops */
	trb->cmd = TRB_CMD_TX;
	vq_tbl[5].hif_id = (HIF_CLASS_NUM << HIF_CLASS_SHIFT);
	CHECK(mtk_ctrl_vqs_is_empty(&srv) == false, "oob hif class index safe");
	/* vq_start + vq_cnt > VQ_NUM capped cleanly */
	srv.vq_start = VQ_NUM - 2;
	srv.vq_cnt = 20;
	CHECK(mtk_ctrl_vqs_is_empty(&srv) == true, "vq_start+vq_cnt clamped to VQ_NUM");

	/* P2-7: mtk_ctrl_vqs_flush uses vq_start + vq_cnt */
	g_flushed_vq_mask = 0;
	srv.vq_start = 4;
	srv.vq_cnt = 4;
	mtk_ctrl_vqs_flush(&srv);
	CHECK(g_flushed_vq_mask == 0xF0U, "P2-7: mtk_ctrl_vqs_flush flushes vqs 4..7");

	/* P2-7: mtk_ctrl_trb_srv_exit clears trans->trb_srv[i] before devm_kfree */
	struct trb_srv *heap_srv = calloc(1, sizeof(*heap_srv));
	struct task_struct dummy_thr = { .flags = PF_KTHREAD };
	heap_srv->trb_thread = &dummy_thr;
	struct mtk_ctrl_trans exit_trans = { .mdev = &mdev };
	exit_trans.trb_srv[2] = heap_srv;
	g_exit_check_trans = &exit_trans;
	g_exit_check_idx = 2;
	g_slot_null_before_kfree = true;
	g_kthread_stop_cnt = g_devm_kfree_cnt = 0;
	mtk_ctrl_trb_srv_exit(&exit_trans);
	CHECK(g_kthread_stop_cnt == 1 && g_devm_kfree_cnt == 1 &&
	      g_slot_null_before_kfree && exit_trans.trb_srv[2] == NULL,
	      "P2-7: mtk_ctrl_trb_srv_exit clears slot before devm_kfree");
	g_exit_check_trans = NULL;

	/* 4. CLDMA budget 0->1 wakeup edge + pthread TSan test */
	atomic_set(&txq.req_budget, 0);
	atomic_store(&srv.trb_waitq.wake_cnt, 0);
	CHECK(atomic_fetch_inc(&txq.req_budget) == 0, "0->1 edge returns 0");
	wake_up(&srv.trb_waitq);
	CHECK(atomic_fetch_inc(&txq.req_budget) == 1, "1->2 edge returns 1");
	CHECK(atomic_load(&srv.trb_waitq.wake_cnt) == 1, "wakeup fires only on 0->1");

	atomic_set(&txq.req_budget, 0);
	struct budget_race_ctx rctx = { .txq = &txq, .srv = &srv, .iters = 20000 };
	pthread_t t1, t2;
	CHECK(pthread_create(&t1, NULL, tx_done_thread, &rctx) == 0, "spawn tx_done thread");
	CHECK(pthread_create(&t2, NULL, tx_submit_thread, &rctx) == 0, "spawn tx_submit thread");
	pthread_join(t1, NULL);
	pthread_join(t2, NULL);
	CHECK(atomic_read(&txq.req_budget) >= 0, "concurrent budget stays non-negative");
	CHECK(atomic_load(&srv.trb_waitq.wake_cnt) >= 1, "concurrent wakeups observed");

	/* 5. mtk_port_vq_enable / mtk_port_vq_disable bounded wait */
	struct mtk_ctrl_blk cblk = { .mdev = &mdev };
	struct mtk_port_mngr pmngr = { .ctrl_blk = &cblk };
	struct mtk_port port = { .port_mngr = &pmngr, .info = { .name = "at" } };
	mutex_init(&port.write_lock);
	g_alloc_skb = &skb;
	g_submit_ret = 0;

	g_cur_task.flags = 0;
	g_kthread_stop = false;
	g_wait_ret = 10;
	g_wait_sets_status = true;
	g_wait_new_status = 0;
	g_trb_free_cnt = 0;
	CHECK(mtk_port_vq_enable(&port) == 0, "vq_enable completes with status 0");

	g_wait_ret = 0;
	g_wait_sets_status = false;
	CHECK(mtk_port_vq_enable(&port) == -ETIMEDOUT, "vq_enable timeout returns -ETIMEDOUT");
	CHECK(mtk_port_vq_disable(&port) == -ETIMEDOUT, "vq_disable timeout returns -ETIMEDOUT");

	/* Non-kthread with kthread_should_stop==true must NOT bypass timeout */
	g_cur_task.flags = 0;
	g_kthread_stop = true;
	CHECK(mtk_port_vq_disable(&port) == -ETIMEDOUT, "non-kthread cannot bypass timeout");

	/* P1-4: Real stopping kthread exits with -ESHUTDOWN (NEVER positive +1) */
	g_cur_task.flags = PF_KTHREAD;
	g_kthread_stop = true;
	g_wait_ret = 0;
	g_wait_sets_status = false;
	CHECK(mtk_port_vq_enable(&port) == -ESHUTDOWN, "P1-4: stopping kthread vq_enable -> -ESHUTDOWN");
	CHECK(mtk_port_vq_disable(&port) == -ESHUTDOWN, "P1-4: stopping kthread vq_disable -> -ESHUTDOWN");
	/* Completed with -EIO propagates -EIO */
	g_wait_ret = 5;
	g_wait_sets_status = true;
	g_wait_new_status = -EIO;
	g_kthread_stop = false;
	CHECK(mtk_port_vq_disable(&port) == -EIO, "P1-4: vq_disable propagates -EIO status");
	mutex_destroy(&port.write_lock);

	/* 6. mtk_pwrctl_fldr_remove_rescan & P1-5 async mtk_pwrctl_trigger_MDEE */
	pthread_t wq_thr;
	g_wq_stop = false;
	g_wq_hold = false;
	CHECK(pthread_create(&wq_thr, NULL, sys_wq_worker, NULL) == 0, "spawn system_wq worker");

	dev_mngr = NULL;
	CHECK(mtk_pwrctl_fldr_remove_rescan() == -EPERM, "fldr null dev_mngr -> -EPERM");
	g_in_irq = true;
	CHECK(mtk_pwrctl_trigger_MDEE() == -EINVAL, "trigger_MDEE null dev_mngr -> -EINVAL");
	g_in_irq = false;

	struct platform_device pdev = { .dev = { .name = "pwrctl" } };
	struct gpio_desc mode_ctrl = { .id = 1 };
	struct gpio_desc modem_dump = { .id = 2 };
	struct pwrctl_mdev pmdev;
	memset(&pmdev, 0, sizeof(pmdev));
	pmdev.pdev = &pdev;
	pmdev.pm.state = PWRCTL_STATE_PWRON;
	pmdev.dev_mngr.gpio.mode_ctrl = &mode_ctrl;
	pmdev.dev_mngr.gpio.modem_dump = &modem_dump;
	mtk_pwrctl_dev_init(&pmdev);
	struct pwrctl_dev_mngr *mngr = &pmdev.dev_mngr;

	mutex_lock(&mngr->notify_lock);
	CHECK(mtk_pwrctl_fldr_remove_rescan() == -EBUSY, "fldr notify_lock busy -> -EBUSY");
	mutex_unlock(&mngr->notify_lock);

	mutex_lock(&mngr->op_lock);
	CHECK(mtk_pwrctl_fldr_remove_rescan() == -EBUSY, "fldr op_lock busy -> -EBUSY");
	CHECK(mutex_trylock(&mngr->notify_lock) == 1, "notify_lock released on op_lock contention");
	mutex_unlock(&mngr->notify_lock);
	mutex_unlock(&mngr->op_lock);

	pmdev.pm.state = PWRCTL_STATE_PWROFF;
	CHECK(mtk_pwrctl_fldr_remove_rescan() == -ENODEV, "fldr off state -> -ENODEV");

	pmdev.pm.state = PWRCTL_STATE_PWRON;
	pmdev.pm.flags = 0;
	g_remove_port_ret = -EIO;
	g_mode_off_calls = 0;
	CHECK(mtk_pwrctl_fldr_remove_rescan() == -EIO, "fldr remove_port failure propagates");
	CHECK(test_bit(PWRCTL_SOFT_OFF_FAIL, &pmdev.pm.flags), "soft_off_fail bit set");
	CHECK(pmdev.pm.state == PWRCTL_STATE_PWROFF && g_mode_off_calls == 1, "fldr fail-closed");

	pmdev.pm.state = PWRCTL_STATE_PWRON;
	pmdev.pm.flags = 0;
	g_remove_port_ret = 0;
	g_scan_port_ret = -ETIMEDOUT;
	g_remove_port_calls = 0;
	g_mode_off_calls = 0;
	CHECK(mtk_pwrctl_fldr_remove_rescan() == -ETIMEDOUT, "fldr scan_port failure propagates");
	CHECK(g_remove_port_calls == 2 && g_mode_off_calls == 1, "fldr scan failure runs cleanup remove");

	pmdev.pm.state = PWRCTL_STATE_PWRON;
	pmdev.pm.flags = 0;
	g_remove_port_ret = 0;
	g_scan_port_ret = 0;
	CHECK(mtk_pwrctl_fldr_remove_rescan() == 0, "fldr success returns 0");
	CHECK(pmdev.pm.state == PWRCTL_STATE_PWRON, "fldr restores PWRON");
	CHECK(mutex_trylock(&mngr->notify_lock) == 1 && mutex_trylock(&mngr->op_lock) == 1,
	      "fldr unlocks both mutexes");
	mutex_unlock(&mngr->op_lock);
	mutex_unlock(&mngr->notify_lock);

	/* P1-5: trigger_MDEE in hard IRQ must NOT call mdelay; duplicate while pending -> -EBUSY */
	atomic_store(&g_mdelay_total, 0);
	atomic_store(&g_mdelay_in_irq_hits, 0);
	atomic_store(&g_usleep_in_irq_hits, 0);
	atomic_store(&g_usleep_calls, 0);
	atomic_store(&g_pulse_active, 0);
	atomic_store(&g_pulse_overlap, 0);
	atomic_store(&modem_dump.set_cnt, 0);
	atomic_store(&modem_dump.val, 0);
	atomic_store(&g_fast_usleep, false);

	pthread_mutex_lock(&g_wq_mu);
	g_wq_hold = true;
	pthread_mutex_unlock(&g_wq_mu);

	g_in_irq = true;
	CHECK(mtk_pwrctl_trigger_MDEE() == 0, "P1-5: trigger_MDEE schedules work from IRQ");
	CHECK(atomic_load(&g_mdelay_total) == 0 && atomic_load(&g_mdelay_in_irq_hits) == 0 &&
	      atomic_load(&g_usleep_in_irq_hits) == 0,
	      "P1-5: zero mdelay/usleep_range inside hard IRQ");
	CHECK(atomic_load(&modem_dump.set_cnt) == 0, "P1-5: GPIO pulse deferred to worker");
	CHECK(mtk_pwrctl_trigger_MDEE() == -EBUSY, "P1-5: overlapping trigger_MDEE returns -EBUSY");
	g_in_irq = false;

	pthread_mutex_lock(&g_wq_mu);
	g_wq_hold = false;
	pthread_cond_broadcast(&g_wq_cv);
	pthread_mutex_unlock(&g_wq_mu);
	wq_drain_idle(&mngr->mdee_work);
	CHECK(atomic_load(&modem_dump.set_cnt) == 2 && atomic_load(&modem_dump.val) == 0 &&
	      atomic_load(&g_usleep_calls) == 1 &&
	      atomic_load(&g_last_usleep_min) == 15000UL && atomic_load(&g_last_usleep_max) == 16000UL &&
	      atomic_load(&g_pulse_overlap) == 0,
	      "P1-5: worker executes 1 -> usleep_range(15000,16000) -> 0 without overlap");

	/* Synchronous process-context trigger_exception still works */
	atomic_store(&modem_dump.set_cnt, 0);
	CHECK(mtk_pwrctl_trigger_exception(&pmdev) == 0, "trigger_exception succeeds");
	CHECK(atomic_load(&modem_dump.set_cnt) == 2 && atomic_load(&modem_dump.val) == 0,
	      "trigger_exception pulses modem_dump cleanly");

	/* P1-5: Verify cancel_work_sync cancels pending queued work and resets mdee_pending */
	atomic_store(&g_fast_usleep, true);
	atomic_store(&g_mdelay_in_irq_hits, 0);
	atomic_store(&g_pulse_overlap, 0);
	atomic_store(&g_pulse_active, 0);
	mtk_pwrctl_dev_uninit(&pmdev);
	mtk_pwrctl_dev_init(&pmdev);
	pthread_mutex_lock(&g_wq_mu);
	g_wq_hold = true;
	pthread_mutex_unlock(&g_wq_mu);
	g_in_irq = true;
	CHECK(mtk_pwrctl_trigger_MDEE() == 0, "P1-5: enqueue pending work before uninit");
	g_in_irq = false;
	mtk_pwrctl_dev_uninit(&pmdev);
	CHECK(atomic_read(&mngr->mdee_pending) == 0 && mdee_dev_mngr == NULL && dev_mngr == NULL,
	      "P1-5: uninit cancels pending work, clears mdee_dev_mngr/dev_mngr and mdee_pending");
	pthread_mutex_lock(&g_wq_mu);
	g_wq_hold = false;
	pthread_cond_broadcast(&g_wq_cv);
	pthread_mutex_unlock(&g_wq_mu);

	/* Multi-threaded IRQ trigger vs uninit/init stress (TSan) */
	mtk_pwrctl_dev_init(&pmdev);
	extern void *mdee_irq_stress_thread(void *arg);
	_Atomic bool stress_done = false;
	pthread_t t_irq;
	CHECK(pthread_create(&t_irq, NULL, mdee_irq_stress_thread, &stress_done) == 0,
	      "spawn mdee IRQ stress thread");
	for (int i = 0; i < 80; i++) {
		mtk_pwrctl_dev_uninit(&pmdev);
		sched_yield();
		mtk_pwrctl_dev_init(&pmdev);
		sched_yield();
	}
	atomic_store(&stress_done, true);
	pthread_join(t_irq, NULL);
	mtk_pwrctl_dev_uninit(&pmdev);
	CHECK(atomic_load(&g_mdelay_in_irq_hits) == 0 &&
	      atomic_load(&g_usleep_in_irq_hits) == 0 &&
	      atomic_load(&g_pulse_overlap) == 0 &&
	      atomic_load(&g_pulse_active) == 0,
	      "P1-5: concurrent IRQ/worker/uninit stress: 0 irq-delay, 0 overlap, 0 leak");

	pthread_mutex_lock(&g_wq_mu);
	g_wq_stop = true;
	pthread_cond_broadcast(&g_wq_cv);
	pthread_mutex_unlock(&g_wq_mu);
	pthread_join(wq_thr, NULL);

	mutex_destroy(&mngr->op_lock);
	mutex_destroy(&mngr->notify_lock);
	(void)atomic_dec;
	(void)skb_queue_empty;
	(void)skb_unlink;
	(void)g_scan_port_calls;
	(void)g_mode_preboot_calls;
	(void)g_trb_free_cnt;

	printf("WWAN_TMI_PWRCTL_HOST_TEST_PASS checks=%d\n", g_pass);
	return 0;
}

void *mdee_irq_stress_thread(void *arg)
{
	_Atomic bool *done = arg;
	while (!atomic_load(done)) {
		g_in_irq = true;
		int r = mtk_pwrctl_trigger_MDEE();
		g_in_irq = false;
		assert(r == 0 || r == -EBUSY || r == -EINVAL);
		sched_yield();
	}
	return NULL;
}
