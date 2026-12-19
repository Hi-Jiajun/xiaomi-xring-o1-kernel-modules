// SPDX-License-Identifier: GPL-2.0
/*
 * Host regression suite for third_party/O1_Xhee2KVM/dijun minimal safe port.
 *
 * Designed to run under BOTH:
 *   - ASan + UBSan (-fsanitize=address,undefined)
 *   - TSan         (-fsanitize=thread)
 *
 * Covers:
 *   1. Exact 128-by-64 overflow-safe math (xk_math_core.h)
 *   2. Exhaustive P0-06 destroy/quarantine/dirty-unpin state machine
 *   3. Multi-threaded P0-08 concurrent async resample_work, eventfd wqh.lock,
 *      separate ioevent_lock, explicit DAG lock-order checker (zero AB-BA),
 *      4-way operational racers + multi-worker workqueue (zero UAF, single
 *      free == 1, zero in-flight tasks after VM destroy drain)
 *   4. P0-10 truthful KVM capability matrix, devname mutual exclusion & bounds
 *   5. Real FDT build/collect/edit & malformed-blob hardening (fdt.c)
 */
#include <assert.h>
#include <linux/kvm.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fdt-host.h"
#include "../../third_party/O1_Xhee2KVM/dijun/xk_math_core.h"
#include "../../third_party/O1_Xhee2KVM/dijun/xk_lifecycle_core.h"
#include "../../third_party/O1_Xhee2KVM/dijun/fdt.h"

/* ----------------------------------------------------- 1. 128/64 math */

static uint64_t ref_mul_div(uint64_t a, uint64_t b, uint64_t c)
{
	unsigned __int128 prod;
	unsigned __int128 q;

	if (!c)
		return 0;
	prod = (unsigned __int128)a * (unsigned __int128)b;
	q = prod / (unsigned __int128)c;
	if (q > (unsigned __int128)UINT64_MAX)
		return UINT64_MAX;
	return (uint64_t)q;
}

static void test_math_128_div_64(void)
{
	static const uint64_t edges[] = {
		0ULL, 1ULL, 2ULL, 3ULL, 1000ULL, 1000000ULL, 19200000ULL,
		24000000ULL, 1000000000ULL, (1ULL << 32) - 1, (1ULL << 32),
		(1ULL << 63) - 1, (1ULL << 63), UINT64_MAX - 1, UINT64_MAX,
	};
	size_t i, j, k;
	uint64_t state = 0x123456789abcdef0ULL;

	for (i = 0; i < ARRAY_SIZE(edges); i++) {
		for (j = 0; j < ARRAY_SIZE(edges); j++) {
			for (k = 0; k < ARRAY_SIZE(edges); k++) {
				uint64_t a = edges[i], b = edges[j], c = edges[k];
				uint64_t got = xk_mul_u64_u64_div_u64(a, b, c);
				uint64_t exp = ref_mul_div(a, b, c);

				assert(got == exp);
			}
		}
	}

	/* Deterministic xorshift64* randomized 100k cross-check. */
	for (i = 0; i < 100000; i++) {
		uint64_t a, b, c;

		state ^= state >> 12;
		state ^= state << 25;
		state ^= state >> 27;
		a = state * 2685821657736338717ULL;
		state ^= state >> 12;
		state ^= state << 25;
		state ^= state >> 27;
		b = state * 2685821657736338717ULL;
		state ^= state >> 12;
		state ^= state << 25;
		state ^= state >> 27;
		c = state * 2685821657736338717ULL;
		if ((i & 7) == 0)
			c = (c % 1000000000ULL) + 1ULL;
		if ((i & 15) == 1)
			a &= 0xffffffffULL;
		assert(xk_mul_u64_u64_div_u64(a, b, c) == ref_mul_div(a, b, c));
	}

	/* Realistic XRING O1 cntfrq=19.2MHz conversions. */
	assert(xk_mul_u64_u64_div_u64(500ULL, 19200000ULL, 1000000ULL) == 9600ULL);
	assert(xk_mul_u64_u64_div_u64(9600ULL, 1000000000ULL, 19200000ULL) == 500000ULL);
	printf("[PASS] test_math_128_div_64 (103,375 cases)\n");
}

/* ------------------------------------------- 2. P0-06 destroy/quarantine */

static void test_p0_06_destroy_quarantine_matrix(void)
{
	unsigned int mask;
	unsigned int checked = 0;

	/* Exhaustively verify all 2^8 combinations of destroy/ownership inputs. */
	for (mask = 0; mask < 256; mask++) {
		struct xk_destroy_input in = {
			.xhee_created        = !!(mask & (1U << 0)),
			.destroy_status      = (mask & (1U << 1)) ? -5L : 0L,
			.has_pinned_mem      = !!(mask & (1U << 2)),
			.mem_handed_to_xhee  = !!(mask & (1U << 3)),
			.has_stub            = !!(mask & (1U << 4)),
			.stub_handed_to_xhee = !!(mask & (1U << 5)),
			.has_xrun            = !!(mask & (1U << 6)),
			.xrun_handed_to_xhee = !!(mask & (1U << 7)),
		};
		u32 act = xk_decide_destroy_actions(&in);

		/* Mutual exclusion invariants. */
		assert(!((act & XK_ACT_UNPIN_CLEAN) && (act & XK_ACT_UNPIN_DIRTY)));
		assert(!((act & XK_ACT_QUARANTINE_MEM) && (act & (XK_ACT_UNPIN_CLEAN | XK_ACT_UNPIN_DIRTY))));
		assert(!((act & XK_ACT_QUARANTINE_STUB) && (act & XK_ACT_FREE_STUB)));
		assert(!((act & XK_ACT_QUARANTINE_XRUN) && (act & XK_ACT_FREE_XRUN)));

		if (in.xhee_created && in.destroy_status != 0) {
			/* Uncertain EL2 teardown MUST poison module. */
			assert(act & XK_ACT_POISON_MODULE);
			if (in.has_pinned_mem && in.mem_handed_to_xhee) {
				assert(act & XK_ACT_QUARANTINE_MEM);
				assert(act & XK_ACT_HOLD_MODULE_REF);
			}
			if (in.has_pinned_mem && !in.mem_handed_to_xhee) {
				assert(act & XK_ACT_UNPIN_CLEAN);
			}
			if (in.has_stub && in.stub_handed_to_xhee) {
				assert(act & XK_ACT_QUARANTINE_STUB);
				assert(act & XK_ACT_HOLD_MODULE_REF);
			}
			if (in.has_xrun && in.xrun_handed_to_xhee) {
				assert(act & XK_ACT_QUARANTINE_XRUN);
				assert(act & XK_ACT_HOLD_MODULE_REF);
			}
		} else {
			/* Confirmed destroy or never created: never quarantine or poison. */
			assert(!(act & (XK_ACT_POISON_MODULE | XK_ACT_HOLD_MODULE_REF |
					XK_ACT_QUARANTINE_MEM | XK_ACT_QUARANTINE_STUB |
					XK_ACT_QUARANTINE_XRUN)));
			if (in.has_pinned_mem) {
				if (in.mem_handed_to_xhee)
					assert(act & XK_ACT_UNPIN_DIRTY);
				else
					assert(act & XK_ACT_UNPIN_CLEAN);
			}
			if (in.has_stub)
				assert(act & XK_ACT_FREE_STUB);
			if (in.has_xrun)
				assert(act & XK_ACT_FREE_XRUN);
		}
		checked++;
	}
	assert(checked == 256);
	printf("[PASS] test_p0_06_destroy_quarantine_matrix (256/256 states)\n");
}

/* ------------------------------------------- 3. P0-08 TSan irqfd stress */

/*
 * Explicit lock-order checker mirroring third_party/O1_Xhee2KVM/dijun/irq.c:
 *   Rank 0: vm->irqfd_lock   (outermost mutex serializing assign/deassign)
 *   Rank 1: vm->ioevent_lock (independent spinlock, separate from irq_lock)
 *   Rank 2: eventfd wqh.lock (trigger / resample eventfd waitqueue lock)
 *   Rank 3: vm->irq_lock     (innermost spinlock for irqfds & irq_closing)
 *
 * Valid nested chains observed concurrently:
 *   - irqfd_lock -> wqh.lock   (vfs_poll in xk_irqfd_assign)
 *   - irqfd_lock -> irq_lock   (list check/publish/deassign)
 *   - ioevent_lock -> wqh.lock -> irq_lock (ioeventfd signal -> eventfd wakeup)
 *   - wqh.lock -> irq_lock     (direct eventfd EPOLLIN/EPOLLHUP wakeup)
 *
 * Any reverse edge (e.g. wqh.lock -> ioevent_lock, irq_lock -> wqh.lock,
 * irq_lock -> ioevent_lock) immediately fails the lock-order assertion.
 */
enum sim_lock_class {
	SIM_LOCK_IRQFD   = 0,
	SIM_LOCK_IOEVENT = 1,
	SIM_LOCK_WQH     = 2,
	SIM_LOCK_IRQ     = 3,
	SIM_LOCK_MAX     = 4
};

struct sim_lock {
	pthread_mutex_t mu;
	enum sim_lock_class cls;
};

static atomic_uint g_lock_edges[SIM_LOCK_MAX][SIM_LOCK_MAX];
static _Thread_local enum sim_lock_class tls_held_stack[SIM_LOCK_MAX];
static _Thread_local int tls_held_depth = 0;

static void sim_lock_reset_edges(void)
{
	int i, j;

	for (i = 0; i < SIM_LOCK_MAX; i++)
		for (j = 0; j < SIM_LOCK_MAX; j++)
			atomic_store_explicit(&g_lock_edges[i][j], 0,
					      memory_order_relaxed);
}

static void sim_lock_init(struct sim_lock *lk, enum sim_lock_class cls)
{
	pthread_mutex_init(&lk->mu, NULL);
	lk->cls = cls;
}

static void sim_lock_destroy(struct sim_lock *lk)
{
	pthread_mutex_destroy(&lk->mu);
}

static void sim_lock_acquire(struct sim_lock *lk)
{
	int i;

	for (i = 0; i < tls_held_depth; i++) {
		enum sim_lock_class prev = tls_held_stack[i];

		/* Strict acyclic lock hierarchy: no same-class nesting or AB-BA. */
		assert(prev < lk->cls);
		atomic_fetch_add_explicit(&g_lock_edges[prev][lk->cls], 1,
					  memory_order_relaxed);
		assert(atomic_load_explicit(&g_lock_edges[lk->cls][prev],
					    memory_order_relaxed) == 0);
	}
	assert(tls_held_depth < SIM_LOCK_MAX);
	pthread_mutex_lock(&lk->mu);
	tls_held_stack[tls_held_depth++] = lk->cls;
}

static void sim_lock_release(struct sim_lock *lk)
{
	assert(tls_held_depth > 0);
	assert(tls_held_stack[tls_held_depth - 1] == lk->cls);
	tls_held_depth--;
	pthread_mutex_unlock(&lk->mu);
}

/*
 * Multi-worker workqueue faithfully modeling Linux alloc_workqueue +
 * queue_work / mod_delayed_work (non-reentrant per work item) +
 * cancel_delayed_work_sync (unlink pending/requeue + wait on active worker) +
 * flush_workqueue, without ever dereferencing self-freeing shutdown works
 * after fn(w) returns.
 */
#define SIM_WQ_WORKERS 3

struct sim_work {
	void (*fn)(struct sim_work *w);
	void *owner;
	bool queued;
	bool requeue;
	bool self_free;
	struct sim_work *next;
};

struct sim_wq {
	pthread_mutex_t mu;
	pthread_cond_t cv;
	pthread_cond_t state_cv;
	struct sim_work *head;
	struct sim_work *tail;
	struct sim_work *current[SIM_WQ_WORKERS];
	int pending_count;
	int running_count;
	bool stop;
	pthread_t workers[SIM_WQ_WORKERS];
	int worker_ids[SIM_WQ_WORKERS];
	atomic_uint cancelled_pending;
	atomic_uint cancelled_requeue;
	atomic_uint cancel_waited_running;
};

struct sim_wq_worker_arg {
	struct sim_wq *wq;
	int wid;
};

static struct sim_wq_worker_arg g_wq_worker_args[SIM_WQ_WORKERS];

static bool sim_wq_is_running_locked(const struct sim_wq *wq,
				     const struct sim_work *w)
{
	int i;

	for (i = 0; i < SIM_WQ_WORKERS; i++) {
		if (wq->current[i] == w)
			return true;
	}
	return false;
}

static void sim_wq_enqueue_tail_locked(struct sim_wq *wq, struct sim_work *w)
{
	w->next = NULL;
	w->queued = true;
	if (wq->tail)
		wq->tail->next = w;
	else
		wq->head = w;
	wq->tail = w;
	wq->pending_count++;
	pthread_cond_signal(&wq->cv);
}

static bool sim_wq_unlink_locked(struct sim_wq *wq, struct sim_work *target)
{
	struct sim_work *prev = NULL;
	struct sim_work *cur = wq->head;

	while (cur) {
		if (cur == target) {
			if (prev)
				prev->next = cur->next;
			else
				wq->head = cur->next;
			if (wq->tail == cur)
				wq->tail = prev;
			cur->next = NULL;
			cur->queued = false;
			wq->pending_count--;
			return true;
		}
		prev = cur;
		cur = cur->next;
	}
	return false;
}

static void *sim_wq_loop(void *arg)
{
	struct sim_wq_worker_arg *wa = (struct sim_wq_worker_arg *)arg;
	struct sim_wq *wq = wa->wq;
	int wid = wa->wid;

	pthread_mutex_lock(&wq->mu);
	for (;;) {
		struct sim_work *w;
		void (*fn)(struct sim_work *);
		bool self_free;

		while (!wq->head && !wq->stop)
			pthread_cond_wait(&wq->cv, &wq->mu);
		if (!wq->head && wq->stop)
			break;

		w = wq->head;
		wq->head = w->next;
		if (!wq->head)
			wq->tail = NULL;
		w->next = NULL;
		w->queued = false;
		wq->pending_count--;

		fn = w->fn;
		self_free = w->self_free;
		wq->current[wid] = w;
		wq->running_count++;
		pthread_mutex_unlock(&wq->mu);

		fn(w);

		pthread_mutex_lock(&wq->mu);
		wq->current[wid] = NULL;
		wq->running_count--;
		if (!self_free && w->requeue) {
			w->requeue = false;
			if (!w->queued)
				sim_wq_enqueue_tail_locked(wq, w);
		}
		pthread_cond_broadcast(&wq->state_cv);
	}
	pthread_mutex_unlock(&wq->mu);
	return NULL;
}

static void sim_wq_init(struct sim_wq *wq)
{
	int i;

	memset(wq, 0, sizeof(*wq));
	pthread_mutex_init(&wq->mu, NULL);
	pthread_cond_init(&wq->cv, NULL);
	pthread_cond_init(&wq->state_cv, NULL);
	for (i = 0; i < SIM_WQ_WORKERS; i++) {
		g_wq_worker_args[i].wq = wq;
		g_wq_worker_args[i].wid = i;
		assert(pthread_create(&wq->workers[i], NULL, sim_wq_loop,
				      &g_wq_worker_args[i]) == 0);
	}
}

static void sim_work_init(struct sim_work *w, void (*fn)(struct sim_work *),
			  void *owner, bool self_free)
{
	memset(w, 0, sizeof(*w));
	w->fn = fn;
	w->owner = owner;
	w->self_free = self_free;
}

static void sim_wq_queue_work(struct sim_wq *wq, struct sim_work *w)
{
	pthread_mutex_lock(&wq->mu);
	if (sim_wq_is_running_locked(wq, w)) {
		/* Non-reentrant delayed_work semantics: coalesce into requeue. */
		if (!w->self_free)
			w->requeue = true;
	} else if (!w->queued) {
		sim_wq_enqueue_tail_locked(wq, w);
	}
	pthread_mutex_unlock(&wq->mu);
}

static void sim_wq_cancel_work_sync(struct sim_wq *wq, struct sim_work *w)
{
	assert(tls_held_depth == 0);
	pthread_mutex_lock(&wq->mu);
	for (;;) {
		if (w->requeue) {
			w->requeue = false;
			atomic_fetch_add_explicit(&wq->cancelled_requeue, 1,
						  memory_order_relaxed);
		}
		if (w->queued) {
			bool removed = sim_wq_unlink_locked(wq, w);

			assert(removed);
			atomic_fetch_add_explicit(&wq->cancelled_pending, 1,
						  memory_order_relaxed);
		}
		if (!sim_wq_is_running_locked(wq, w))
			break;
		atomic_fetch_add_explicit(&wq->cancel_waited_running, 1,
					  memory_order_relaxed);
		pthread_cond_wait(&wq->state_cv, &wq->mu);
	}
	pthread_mutex_unlock(&wq->mu);
}

static void sim_wq_flush(struct sim_wq *wq)
{
	assert(tls_held_depth == 0);
	pthread_mutex_lock(&wq->mu);
	while (wq->pending_count > 0 || wq->running_count > 0)
		pthread_cond_wait(&wq->state_cv, &wq->mu);
	pthread_mutex_unlock(&wq->mu);
}

static void sim_wq_assert_idle(struct sim_wq *wq)
{
	pthread_mutex_lock(&wq->mu);
	assert(wq->pending_count == 0);
	assert(wq->running_count == 0);
	assert(wq->head == NULL && wq->tail == NULL);
	pthread_mutex_unlock(&wq->mu);
}

static void sim_wq_destroy(struct sim_wq *wq)
{
	int i;

	sim_wq_flush(wq);
	pthread_mutex_lock(&wq->mu);
	wq->stop = true;
	pthread_cond_broadcast(&wq->cv);
	pthread_mutex_unlock(&wq->mu);
	for (i = 0; i < SIM_WQ_WORKERS; i++)
		pthread_join(wq->workers[i], NULL);
	pthread_mutex_destroy(&wq->mu);
	pthread_cond_destroy(&wq->cv);
	pthread_cond_destroy(&wq->state_cv);
}

#define SIM_EPOLLIN   0x01U
#define SIM_EPOLLHUP  0x10U
#define SIM_NUM_SLOTS 3
#define SIM_P0_08_ROUNDS 600

struct sim_vm;
struct sim_irqfd;

struct sim_slot_tracker {
	atomic_int free_count;
};

struct sim_eventfd {
	struct sim_lock wqh_lock;
	struct sim_irqfd *waiter;
	atomic_int refcnt;
	atomic_uint signals;
};

static void sim_eventfd_init(struct sim_eventfd *e)
{
	memset(e, 0, sizeof(*e));
	sim_lock_init(&e->wqh_lock, SIM_LOCK_WQH);
	atomic_store_explicit(&e->refcnt, 1, memory_order_relaxed);
}

static void sim_eventfd_get(struct sim_eventfd *e)
{
	int prev = atomic_fetch_add_explicit(&e->refcnt, 1, memory_order_relaxed);

	assert(prev >= 1);
}

static void sim_eventfd_put(struct sim_eventfd *e)
{
	int prev = atomic_fetch_sub_explicit(&e->refcnt, 1, memory_order_acq_rel);

	assert(prev >= 2); /* harness owns the final base ref == 1 */
}

static void sim_eventfd_destroy(struct sim_eventfd *e)
{
	assert(atomic_load_explicit(&e->refcnt, memory_order_acquire) == 1);
	assert(e->waiter == NULL);
	sim_lock_destroy(&e->wqh_lock);
}

struct sim_ioeventfd {
	uint64_t addr;
	struct sim_eventfd *evt;
	struct sim_ioeventfd *next;
};

struct sim_irqfd {
	struct sim_vm *vm;
	struct sim_slot_tracker *tracker;
	int slot_id;
	struct sim_eventfd *trigger;
	struct sim_eventfd *resample;
	enum xk_irqfd_state state;
	atomic_int state_atomic;
	struct sim_work shutdown_work;
	struct sim_work resample_work;
	atomic_uint backoff_ms;
	uint64_t seen_activity;
};

struct sim_p0_08_stats {
	atomic_uint wins_hup;
	atomic_uint wins_deassign;
	atomic_uint wins_vm_close;
	atomic_uint assign_closing_rollbacks;
	atomic_uint resample_queued;
	atomic_uint resample_executed;
	atomic_uint resample_aborted_on_close;
	atomic_uint ioevent_signals;
	atomic_uint injected_irqs;
};

struct sim_vm {
	struct sim_lock irqfd_lock;
	struct sim_lock ioevent_lock;
	struct sim_lock irq_lock;
	bool irq_closing;
	atomic_bool irq_closing_atomic;
	bool ioevent_closing;
	atomic_bool vm_freed;
	struct sim_wq *wq;
	struct sim_p0_08_stats *stats;
	struct sim_irqfd *irqfds[SIM_NUM_SLOTS];
	struct sim_ioeventfd *ioeventfds;
	atomic_uint_fast64_t activity;
	atomic_int created_total;
	atomic_int freed_total;
};

static void sim_eventfd_signal(struct sim_eventfd *evt, unsigned int poll_flags);

static void sim_irqfd_resample_cb(struct sim_work *w)
{
	struct sim_irqfd *ifd = (struct sim_irqfd *)w->owner;
	struct sim_vm *vm = ifd->vm;
	int st;
	bool closing;
	uint64_t act;

	/* Never observe a freed irqfd or freed VM. */
	assert(atomic_load_explicit(&ifd->tracker->free_count, memory_order_acquire) == 0);
	assert(!atomic_load_explicit(&vm->vm_freed, memory_order_acquire));

	st = atomic_load_explicit(&ifd->state_atomic, memory_order_acquire);
	closing = atomic_load_explicit(&vm->irq_closing_atomic, memory_order_acquire);
	if (st != XK_IRQFD_ACTIVE || closing) {
		atomic_fetch_add_explicit(&vm->stats->resample_aborted_on_close, 1,
					  memory_order_relaxed);
		return;
	}

	act = atomic_load_explicit(&vm->activity, memory_order_relaxed);
	if (act != ifd->seen_activity) {
		ifd->seen_activity = act;
		atomic_store_explicit(&ifd->backoff_ms, 8U, memory_order_relaxed);
	} else {
		unsigned int cur = atomic_load_explicit(&ifd->backoff_ms,
							memory_order_relaxed);
		if (cur < 512U)
			atomic_store_explicit(&ifd->backoff_ms, cur * 2U,
					      memory_order_relaxed);
	}
	atomic_fetch_add_explicit(&vm->stats->resample_executed, 1,
				  memory_order_relaxed);
	/* Mirrors xk_eventfd_signal(ifd->resample): acquires resample wqh.lock. */
	sim_eventfd_signal(ifd->resample, SIM_EPOLLIN);
}

static void sim_irqfd_shutdown_sync(struct sim_irqfd *ifd)
{
	struct sim_vm *vm = ifd->vm;
	struct sim_slot_tracker *trk = ifd->tracker;

	/*
	 * 1. Detach from eventfd waitqueue FIRST under wqh.lock
	 *    (mirrors eventfd_ctx_remove_wait_queue).
	 */
	sim_lock_acquire(&ifd->trigger->wqh_lock);
	if (ifd->trigger->waiter == ifd)
		ifd->trigger->waiter = NULL;
	sim_lock_release(&ifd->trigger->wqh_lock);

	/*
	 * 2. Synchronously cancel/drain resample_work BEFORE releasing eventfd
	 *    refs or freeing ifd (mirrors cancel_delayed_work_sync).
	 */
	if (ifd->resample) {
		sim_wq_cancel_work_sync(vm->wq, &ifd->resample_work);
		sim_eventfd_put(ifd->resample);
	}
	sim_eventfd_put(ifd->trigger);

	/* 3. Single-owner free invariant: strictly 1 free per irqfd object. */
	assert(atomic_fetch_add_explicit(&trk->free_count, 1,
					 memory_order_acq_rel) == 0);
	assert(!atomic_load_explicit(&vm->vm_freed, memory_order_acquire));
	atomic_fetch_add_explicit(&vm->freed_total, 1, memory_order_acq_rel);
	ifd->state = XK_IRQFD_FREED;
	atomic_store_explicit(&ifd->state_atomic, XK_IRQFD_FREED,
			      memory_order_release);
	free(ifd);
}

static void sim_irqfd_shutdown_cb(struct sim_work *w)
{
	sim_irqfd_shutdown_sync((struct sim_irqfd *)w->owner);
}

/* Called with ifd->trigger->wqh_lock HELD (mirrors xk_irqfd_wakeup). */
static void sim_irqfd_wakeup(struct sim_irqfd *ifd, unsigned int poll_flags)
{
	struct sim_vm *vm = ifd->vm;

	sim_lock_acquire(&vm->irq_lock);
	if (!xk_irqfd_can_fire(ifd->state, vm->irq_closing)) {
		sim_lock_release(&vm->irq_lock);
		return;
	}

	if (poll_flags & SIM_EPOLLIN) {
		atomic_fetch_add_explicit(&vm->stats->injected_irqs, 1,
					  memory_order_relaxed);
		if (ifd->resample) {
			(void)atomic_load_explicit(&ifd->backoff_ms,
						   memory_order_relaxed);
			atomic_fetch_add_explicit(&vm->stats->resample_queued, 1,
						  memory_order_relaxed);
			sim_wq_queue_work(vm->wq, &ifd->resample_work);
		}
	}
	if (poll_flags & SIM_EPOLLHUP) {
		if (xk_irqfd_claim_hup(&ifd->state, vm->irq_closing)) {
			atomic_store_explicit(&ifd->state_atomic, ifd->state,
					      memory_order_release);
			if (vm->irqfds[ifd->slot_id] == ifd)
				vm->irqfds[ifd->slot_id] = NULL;
			atomic_fetch_add_explicit(&vm->stats->wins_hup, 1,
						  memory_order_relaxed);
			sim_wq_queue_work(vm->wq, &ifd->shutdown_work);
		}
	}
	sim_lock_release(&vm->irq_lock);
}

static void sim_eventfd_signal(struct sim_eventfd *evt, unsigned int poll_flags)
{
	sim_lock_acquire(&evt->wqh_lock);
	atomic_fetch_add_explicit(&evt->signals, 1, memory_order_relaxed);
	if (evt->waiter)
		sim_irqfd_wakeup(evt->waiter, poll_flags);
	sim_lock_release(&evt->wqh_lock);
}

static int sim_irqfd_assign(struct sim_vm *vm, int slot_id,
			    struct sim_slot_tracker *trk,
			    struct sim_eventfd *trigger,
			    struct sim_eventfd *resample)
{
	struct sim_irqfd *ifd;

	ifd = (struct sim_irqfd *)calloc(1, sizeof(*ifd));
	assert(ifd != NULL);
	ifd->vm = vm;
	ifd->tracker = trk;
	ifd->slot_id = slot_id;
	ifd->trigger = trigger;
	ifd->resample = resample;
	ifd->state = XK_IRQFD_INIT;
	atomic_store_explicit(&ifd->state_atomic, XK_IRQFD_INIT,
			      memory_order_relaxed);
	atomic_store_explicit(&ifd->backoff_ms, 8U, memory_order_relaxed);
	sim_work_init(&ifd->shutdown_work, sim_irqfd_shutdown_cb, ifd, true);
	sim_work_init(&ifd->resample_work, sim_irqfd_resample_cb, ifd, false);

	sim_eventfd_get(trigger);
	if (resample)
		sim_eventfd_get(resample);

	sim_lock_acquire(&vm->irqfd_lock);
	sim_lock_acquire(&vm->irq_lock);
	if (vm->irq_closing || vm->irqfds[slot_id] != NULL) {
		sim_lock_release(&vm->irq_lock);
		sim_lock_release(&vm->irqfd_lock);
		if (resample)
			sim_eventfd_put(resample);
		sim_eventfd_put(trigger);
		free(ifd);
		return -1;
	}
	ifd->state = XK_IRQFD_ACTIVE;
	atomic_store_explicit(&ifd->state_atomic, XK_IRQFD_ACTIVE,
			      memory_order_release);
	sim_lock_release(&vm->irq_lock);

	/* Track ownership once waitqueue registration begins. */
	atomic_fetch_add_explicit(&vm->created_total, 1, memory_order_acq_rel);

	/* Mirrors vfs_poll(): irqfd_lock -> wqh.lock outside irq_lock. */
	sim_lock_acquire(&trigger->wqh_lock);
	trigger->waiter = ifd;
	sim_lock_release(&trigger->wqh_lock);

	sim_lock_acquire(&vm->irq_lock);
	if (vm->irq_closing) {
		ifd->state = XK_IRQFD_VM_CLOSING;
		atomic_store_explicit(&ifd->state_atomic, XK_IRQFD_VM_CLOSING,
				      memory_order_release);
		sim_lock_release(&vm->irq_lock);
		sim_lock_release(&vm->irqfd_lock);
		atomic_fetch_add_explicit(&vm->stats->assign_closing_rollbacks,
					  1, memory_order_relaxed);
		sim_irqfd_shutdown_sync(ifd);
		return -1;
	}
	vm->irqfds[slot_id] = ifd;
	sim_lock_release(&vm->irq_lock);
	sim_lock_release(&vm->irqfd_lock);
	return 0;
}

static void sim_irqfd_deassign(struct sim_vm *vm, int slot_id)
{
	struct sim_irqfd *claimed = NULL;

	sim_lock_acquire(&vm->irqfd_lock);
	sim_lock_acquire(&vm->irq_lock);
	if (vm->irqfds[slot_id] &&
	    xk_irqfd_claim_deassign(&vm->irqfds[slot_id]->state)) {
		claimed = vm->irqfds[slot_id];
		atomic_store_explicit(&claimed->state_atomic, claimed->state,
				      memory_order_release);
		vm->irqfds[slot_id] = NULL;
		atomic_fetch_add_explicit(&vm->stats->wins_deassign, 1,
					  memory_order_relaxed);
	}
	sim_lock_release(&vm->irq_lock);
	sim_lock_release(&vm->irqfd_lock);

	if (claimed)
		sim_irqfd_shutdown_sync(claimed);
}

static int sim_ioeventfd_register(struct sim_vm *vm, uint64_t addr,
				  struct sim_eventfd *evt)
{
	struct sim_ioeventfd *e = (struct sim_ioeventfd *)calloc(1, sizeof(*e));

	assert(e != NULL);
	sim_eventfd_get(evt);
	e->addr = addr;
	e->evt = evt;

	sim_lock_acquire(&vm->ioevent_lock);
	if (vm->ioevent_closing) {
		sim_lock_release(&vm->ioevent_lock);
		sim_eventfd_put(evt);
		free(e);
		return -1;
	}
	e->next = vm->ioeventfds;
	vm->ioeventfds = e;
	sim_lock_release(&vm->ioevent_lock);
	return 0;
}

static void sim_ioeventfd_unregister(struct sim_vm *vm, uint64_t addr)
{
	struct sim_ioeventfd *prev = NULL;
	struct sim_ioeventfd *cur;
	struct sim_ioeventfd *found = NULL;

	sim_lock_acquire(&vm->ioevent_lock);
	cur = vm->ioeventfds;
	while (cur) {
		if (cur->addr == addr) {
			if (prev)
				prev->next = cur->next;
			else
				vm->ioeventfds = cur->next;
			cur->next = NULL;
			found = cur;
			break;
		}
		prev = cur;
		cur = cur->next;
	}
	sim_lock_release(&vm->ioevent_lock);

	if (found) {
		sim_eventfd_put(found->evt);
		free(found);
	}
}

/* Mirrors xk_ioeventfd_signal: ioevent_lock -> wqh.lock (-> irq_lock). */
static void sim_ioeventfd_signal(struct sim_vm *vm, uint64_t addr)
{
	struct sim_ioeventfd *cur;

	sim_lock_acquire(&vm->ioevent_lock);
	for (cur = vm->ioeventfds; cur != NULL; cur = cur->next) {
		if (cur->addr == addr) {
			atomic_fetch_add_explicit(&vm->stats->ioevent_signals, 1,
						  memory_order_relaxed);
			sim_eventfd_signal(cur->evt, SIM_EPOLLIN);
		}
	}
	sim_lock_release(&vm->ioevent_lock);
}

static void sim_irq_release(struct sim_vm *vm)
{
	struct sim_irqfd *dead[SIM_NUM_SLOTS];
	struct sim_ioeventfd *dead_io;
	int n_dead = 0;
	int i;

	sim_lock_acquire(&vm->irq_lock);
	vm->irq_closing = true;
	atomic_store_explicit(&vm->irq_closing_atomic, true,
			      memory_order_release);
	for (i = 0; i < SIM_NUM_SLOTS; i++) {
		if (vm->irqfds[i]) {
			if (xk_irqfd_claim_vm_close(&vm->irqfds[i]->state)) {
				atomic_store_explicit(&vm->irqfds[i]->state_atomic,
						      vm->irqfds[i]->state,
						      memory_order_release);
				dead[n_dead++] = vm->irqfds[i];
				atomic_fetch_add_explicit(&vm->stats->wins_vm_close,
							  1, memory_order_relaxed);
			}
			vm->irqfds[i] = NULL;
		}
	}
	sim_lock_release(&vm->irq_lock);

	for (i = 0; i < n_dead; i++)
		sim_irqfd_shutdown_sync(dead[i]);

	/* Flush all EPOLLHUP-queued shutdown and resample_work items. */
	sim_wq_flush(vm->wq);

	sim_lock_acquire(&vm->ioevent_lock);
	vm->ioevent_closing = true;
	dead_io = vm->ioeventfds;
	vm->ioeventfds = NULL;
	sim_lock_release(&vm->ioevent_lock);

	while (dead_io) {
		struct sim_ioeventfd *nxt = dead_io->next;

		sim_eventfd_put(dead_io->evt);
		free(dead_io);
		dead_io = nxt;
	}
}

struct sim_race_ctx {
	struct sim_vm *vm;
	struct sim_eventfd *triggers;
	struct sim_eventfd *resamples;
	struct sim_slot_tracker *trackers;
	atomic_bool *slot2_assigned;
	pthread_barrier_t *bar;
	int iter;
	int role;
};

static void *sim_race_thread(void *arg)
{
	struct sim_race_ctx *c = (struct sim_race_ctx *)arg;
	struct sim_vm *vm = c->vm;
	int k;

	pthread_barrier_wait(c->bar);

	if (c->role == 0) {
		/*
		 * Role 0: Async resample & ioeventfd signal driver.
		 * Continuously drives ioevent_lock -> wqh.lock -> irq_lock and
		 * direct EPOLLIN wakeups to keep resample_work actively queued
		 * and executing on concurrent worker threads during races.
		 */
		for (k = 0; k < 12; k++) {
			atomic_fetch_add_explicit(&vm->activity, 1,
						  memory_order_relaxed);
			sim_ioeventfd_signal(vm, 0x1000ULL);
			sim_ioeventfd_signal(vm, 0x2000ULL);
			sim_eventfd_signal(&c->triggers[k & 1], SIM_EPOLLIN);
			if ((k & 3) == 0)
				sched_yield();
		}
	} else if (c->role == 1) {
		/*
		 * Role 1: irqfd trigger/activation & EPOLLHUP wakeup racer.
		 * Fires EPOLLIN and EPOLLHUP (including combined EPOLLIN|EPOLLHUP)
		 * directly under eventfd wqh.lock -> vm->irq_lock.
		 */
		for (k = 0; k < 4; k++)
			sim_eventfd_signal(&c->triggers[0], SIM_EPOLLIN);

		if ((c->iter & 3) == 0) {
			sim_eventfd_signal(&c->triggers[0],
					   SIM_EPOLLIN | SIM_EPOLLHUP);
		} else {
			sim_eventfd_signal(&c->triggers[0], SIM_EPOLLHUP);
		}
		sim_eventfd_signal(&c->triggers[1], SIM_EPOLLIN);
		if ((c->iter % 3) != 0)
			sim_eventfd_signal(&c->triggers[1], SIM_EPOLLHUP);
		if (atomic_load_explicit(c->slot2_assigned, memory_order_acquire))
			sim_eventfd_signal(&c->triggers[2], SIM_EPOLLHUP);
	} else if (c->role == 2) {
		/*
		 * Role 2: Dynamic assign/deassign & ioeventfd register/unregister.
		 * Alternates deassign-first vs assign-first across iterations so
		 * deassign, HUP, vm_close, and mid-assign closing rollbacks all
		 * contend head-to-head under both ASan/UBSan and TSan timings.
		 */
		if ((c->iter & 1) == 0)
			sim_irqfd_deassign(vm, 1);

		if (sim_ioeventfd_register(vm, 0x2000ULL, &c->triggers[1]) == 0) {
			sim_ioeventfd_signal(vm, 0x2000ULL);
			sim_ioeventfd_unregister(vm, 0x2000ULL);
		}

		if (sim_irqfd_assign(vm, 2, &c->trackers[2],
				     &c->triggers[2], &c->resamples[2]) == 0) {
			atomic_store_explicit(c->slot2_assigned, true,
					      memory_order_release);
			sim_eventfd_signal(&c->triggers[2], SIM_EPOLLIN);
			if ((c->iter & 1) == 0)
				sim_irqfd_deassign(vm, 2);
		}

		if ((c->iter & 1) != 0)
			sim_irqfd_deassign(vm, 1);
		if ((c->iter % 3) == 0)
			sim_irqfd_deassign(vm, 0);
	} else {
		/*
		 * Role 3: VM destroy drain (xk_irq_release + flush_workqueue).
		 * Varies stagger across rounds so HUP, deassign, vm_close, and
		 * mid-assign closing rollbacks all win frequently under contention.
		 */
		int stagger = (c->iter % 6) * 4;

		for (k = 0; k < stagger; k++)
			sched_yield();
		sim_irq_release(vm);
	}

	assert(tls_held_depth == 0);
	return NULL;
}

static void test_p0_08_irqfd_concurrency_tsan(void)
{
	struct sim_wq wq;
	struct sim_p0_08_stats stats;
	int iter;
	int i, j;

	memset(&stats, 0, sizeof(stats));
	sim_lock_reset_edges();
	sim_wq_init(&wq);

	for (iter = 0; iter < SIM_P0_08_ROUNDS; iter++) {
		struct sim_vm *vm = (struct sim_vm *)calloc(1, sizeof(*vm));
		struct sim_eventfd triggers[SIM_NUM_SLOTS];
		struct sim_eventfd resamples[SIM_NUM_SLOTS];
		struct sim_slot_tracker trackers[SIM_NUM_SLOTS];
		atomic_bool slot2_assigned;
		pthread_barrier_t bar;
		pthread_t tids[4];
		struct sim_race_ctx ctx[4];

		assert(vm != NULL);
		sim_lock_init(&vm->irqfd_lock, SIM_LOCK_IRQFD);
		sim_lock_init(&vm->ioevent_lock, SIM_LOCK_IOEVENT);
		sim_lock_init(&vm->irq_lock, SIM_LOCK_IRQ);
		atomic_store_explicit(&vm->irq_closing_atomic, false,
				      memory_order_relaxed);
		atomic_store_explicit(&vm->vm_freed, false,
				      memory_order_relaxed);
		vm->wq = &wq;
		vm->stats = &stats;

		atomic_store_explicit(&slot2_assigned, false,
				      memory_order_relaxed);
		for (i = 0; i < SIM_NUM_SLOTS; i++) {
			sim_eventfd_init(&triggers[i]);
			sim_eventfd_init(&resamples[i]);
			atomic_store_explicit(&trackers[i].free_count, 0,
					      memory_order_relaxed);
		}

		/* Pre-assign slots 0 & 1 and ioeventfd -> trigger[0] (ioevent->wqh->irq). */
		assert(sim_irqfd_assign(vm, 0, &trackers[0],
					&triggers[0], &resamples[0]) == 0);
		assert(sim_irqfd_assign(vm, 1, &trackers[1],
					&triggers[1], &resamples[1]) == 0);
		assert(sim_ioeventfd_register(vm, 0x1000ULL, &triggers[0]) == 0);

		/*
		 * Deliberately fire EPOLLIN WITHOUT flushing the workqueue so
		 * resample_work is ALREADY queued / executing concurrently on
		 * the background workers when all 4 operational threads launch.
		 */
		sim_eventfd_signal(&triggers[0], SIM_EPOLLIN);
		sim_eventfd_signal(&triggers[1], SIM_EPOLLIN);

		pthread_barrier_init(&bar, NULL, 4);
		for (i = 0; i < 4; i++) {
			ctx[i].vm = vm;
			ctx[i].triggers = triggers;
			ctx[i].resamples = resamples;
			ctx[i].trackers = trackers;
			ctx[i].slot2_assigned = &slot2_assigned;
			ctx[i].bar = &bar;
			ctx[i].iter = iter;
			ctx[i].role = i;
			assert(pthread_create(&tids[i], NULL, sim_race_thread,
					      &ctx[i]) == 0);
		}
		for (i = 0; i < 4; i++)
			pthread_join(tids[i], NULL);
		pthread_barrier_destroy(&bar);

		/*
		 * Strict post-destroy invariants:
		 *  - zero in-flight or pending workqueue tasks remain;
		 *  - every created irqfd was freed strictly once (free_count == 1);
		 *  - zero remaining list entries or eventfd ref leaks.
		 */
		sim_wq_assert_idle(&wq);
		assert(atomic_load_explicit(&vm->freed_total, memory_order_acquire) ==
		       atomic_load_explicit(&vm->created_total, memory_order_acquire));
		assert(atomic_load_explicit(&trackers[0].free_count, memory_order_acquire) == 1);
		assert(atomic_load_explicit(&trackers[1].free_count, memory_order_acquire) == 1);
		assert(atomic_load_explicit(&trackers[2].free_count, memory_order_acquire) <= 1);
		if (atomic_load_explicit(&vm->created_total, memory_order_acquire) == 3)
			assert(atomic_load_explicit(&trackers[2].free_count, memory_order_acquire) == 1);

		for (i = 0; i < SIM_NUM_SLOTS; i++) {
			assert(vm->irqfds[i] == NULL);
			sim_eventfd_destroy(&triggers[i]);
			sim_eventfd_destroy(&resamples[i]);
		}
		assert(vm->ioeventfds == NULL);

		atomic_store_explicit(&vm->vm_freed, true, memory_order_release);
		sim_lock_destroy(&vm->irqfd_lock);
		sim_lock_destroy(&vm->ioevent_lock);
		sim_lock_destroy(&vm->irq_lock);
		free(vm);
	}

	sim_wq_destroy(&wq);

	/* Verify ALL lock-order forward edges were exercised and ZERO reverse edges occurred. */
	for (i = 0; i < SIM_LOCK_MAX; i++) {
		for (j = 0; j <= i; j++)
			assert(atomic_load_explicit(&g_lock_edges[i][j],
						    memory_order_relaxed) == 0);
	}
	assert(atomic_load_explicit(&g_lock_edges[SIM_LOCK_IRQFD][SIM_LOCK_WQH],
				    memory_order_relaxed) > 0);
	assert(atomic_load_explicit(&g_lock_edges[SIM_LOCK_IRQFD][SIM_LOCK_IRQ],
				    memory_order_relaxed) > 0);
	assert(atomic_load_explicit(&g_lock_edges[SIM_LOCK_IOEVENT][SIM_LOCK_WQH],
				    memory_order_relaxed) > 0);
	assert(atomic_load_explicit(&g_lock_edges[SIM_LOCK_WQH][SIM_LOCK_IRQ],
				    memory_order_relaxed) > 0);

	/* Verify concurrent race coverage: real async resample & all teardown paths hit. */
	assert(atomic_load(&stats.wins_hup) > 0);
	assert(atomic_load(&stats.wins_deassign) > 0);
	assert(atomic_load(&stats.wins_vm_close) > 0);
	assert(atomic_load(&stats.resample_queued) > 0);
	assert(atomic_load(&stats.resample_executed) > 0);
	assert(atomic_load(&stats.ioevent_signals) > 0);
	assert((atomic_load(&wq.cancelled_pending) +
		atomic_load(&wq.cancelled_requeue) +
		atomic_load(&wq.cancel_waited_running) +
		atomic_load(&stats.resample_aborted_on_close)) > 0);

	printf("[PASS] test_p0_08_irqfd_concurrency_tsan "
	       "(%d rounds, %d workers + 4 racers, hup=%u deassign=%u vm_close=%u "
	       "assign_rollback=%u resample_q=%u resample_run=%u resample_abort=%u "
	       "cancel_pend=%u cancel_req=%u cancel_wait=%u ioevent_sig=%u "
	       "edges: irqfd->wqh=%u irqfd->irq=%u ioevent->wqh=%u wqh->irq=%u rev_edges=0)\n",
	       SIM_P0_08_ROUNDS, SIM_WQ_WORKERS,
	       atomic_load(&stats.wins_hup),
	       atomic_load(&stats.wins_deassign),
	       atomic_load(&stats.wins_vm_close),
	       atomic_load(&stats.assign_closing_rollbacks),
	       atomic_load(&stats.resample_queued),
	       atomic_load(&stats.resample_executed),
	       atomic_load(&stats.resample_aborted_on_close),
	       atomic_load(&wq.cancelled_pending),
	       atomic_load(&wq.cancelled_requeue),
	       atomic_load(&wq.cancel_waited_running),
	       atomic_load(&stats.ioevent_signals),
	       atomic_load(&g_lock_edges[SIM_LOCK_IRQFD][SIM_LOCK_WQH]),
	       atomic_load(&g_lock_edges[SIM_LOCK_IRQFD][SIM_LOCK_IRQ]),
	       atomic_load(&g_lock_edges[SIM_LOCK_IOEVENT][SIM_LOCK_WQH]),
	       atomic_load(&g_lock_edges[SIM_LOCK_WQH][SIM_LOCK_IRQ]));
}

/* ------------------------------------------- 4. P0-10 caps & devname */

static void test_p0_10_caps_and_devname_policy(void)
{
	/* Truthful capability denials. */
	assert(xk_minimal_check_extension(KVM_CAP_ARM_PROTECTED_VM, 4, 1, 39, 32) == 0);
	assert(xk_minimal_check_extension(KVM_CAP_SYNC_MMU, 4, 1, 39, 32) == 0);
	assert(xk_minimal_check_extension(KVM_CAP_ARM_PMU_V3, 4, 1, 39, 32) == 0);
	assert(xk_minimal_check_extension(KVM_CAP_ENABLE_CAP_VM, 4, 1, 39, 32) == 0);

	/* Core supported capabilities. */
	assert(xk_minimal_check_extension(KVM_CAP_USER_MEMORY, 4, 1, 39, 32) == 1);
	assert(xk_minimal_check_extension(KVM_CAP_IRQFD, 4, 1, 39, 32) == 1);
	assert(xk_minimal_check_extension(KVM_CAP_IOEVENTFD, 4, 1, 39, 32) == 1);
	assert(xk_minimal_check_extension(KVM_CAP_ARM_VM_IPA_SIZE, 4, 1, 39, 32) == 39);
	assert(xk_minimal_check_extension(KVM_CAP_NR_MEMSLOTS, 4, 1, 39, 32) == 32);

	/* Default max_vcpus=1 cap enforced consistently. */
	assert(xk_minimal_check_extension(KVM_CAP_NR_VCPUS, 6, 1, 39, 32) == 1);
	assert(xk_minimal_check_extension(KVM_CAP_MAX_VCPUS, 6, 1, 39, 32) == 1);
	assert(xk_minimal_check_extension(KVM_CAP_MAX_VCPU_ID, 6, 1, 39, 32) == 1);
	assert(xk_minimal_check_extension(KVM_CAP_NR_VCPUS, 4, 8, 39, 32) == 4);
	assert(xk_minimal_check_extension(KVM_CAP_MAX_VCPUS, 4, 8, 39, 32) == 8);

	/* Clamp bounds. */
	assert(xk_clamp_max_vcpus(0, 10) == 1);
	assert(xk_clamp_max_vcpus(1, 10) == 1);
	assert(xk_clamp_max_vcpus(4, 10) == 4);
	assert(xk_clamp_max_vcpus(99, 10) == 10);

	/* Devname mutual exclusion. */
	assert(xk_devname_is_allowed("xhee_kvm", false) == true);
	assert(xk_devname_is_allowed("kvm", false) == false);
	assert(xk_devname_is_allowed("kvm", true) == true);
	assert(xk_devname_is_allowed("", false) == false);
	assert(xk_devname_is_allowed(NULL, true) == false);
	assert(xk_devname_is_allowed("../kvm", true) == false);
	assert(xk_devname_is_allowed("a/b", true) == false);
	assert(xk_devname_is_allowed("0123456789012345678901234567890123", true) == false);

	printf("[PASS] test_p0_10_caps_and_devname_policy\n");
}

/* ------------------------------------------- 5. FDT build/walk/edit */

static void test_fdt_build_walk_and_malformed(void)
{
	u8 buf[4096];
	u8 out[4096];
	struct xk_range ranges[16];
	struct xk_fdt_info info;
	struct xk_fdt_edit edit;
	size_t sz, edited;
	int n;

	/* Valid /config FDT build and parse. */
	sz = xk_build_cfg_fdt(buf, sizeof(buf), 0x7fff0000U, 0x4000U);
	assert(sz > 40 && sz <= sizeof(buf));
	assert(get_unaligned_be32(buf) == 0xd00dfeedU);
	assert(get_unaligned_be32(buf + 4) == (u32)sz);

	/* Too small buffer must cleanly return 0. */
	assert(xk_build_cfg_fdt(buf, 32, 0x7fff0000U, 0x4000U) == 0);

	/* Collect on valid cfg FDT: zero devices, valid root cells. */
	n = xk_fdt_collect_mmio(buf, sz, ranges, ARRAY_SIZE(ranges), 0x1000000ULL, &info);
	assert(n == 0);
	assert(info.addr_cells == 2 && info.size_cells == 1);

	/* Edit with power_ipa injects syscon poweroff/reboot cleanly. */
	memset(&edit, 0, sizeof(edit));
	edit.power_ipa = 0x5000ULL;
	edit.phandle = 1U;
	edit.addr_cells = 2;
	edit.size_cells = 1;
	edited = xk_fdt_edit(buf, sz, out, sizeof(out), &edit);
	assert(edited > sz && edited <= sizeof(out));
	n = xk_fdt_collect_mmio(out, edited, ranges, ARRAY_SIZE(ranges), 0x1000000ULL, &info);
	assert(n == 1);
	assert(ranges[0].start == 0x5000ULL && ranges[0].end == 0x6000ULL);
	assert(info.power_nodes == true);

	/* Malformed/truncated blobs must fail closed without OOB reads. */
	assert(xk_fdt_collect_mmio(buf, 16, ranges, ARRAY_SIZE(ranges), 0x1000000ULL, &info) == -EINVAL);
	buf[0] = 0x00;
	assert(xk_fdt_collect_mmio(buf, sz, ranges, ARRAY_SIZE(ranges), 0x1000000ULL, &info) == -EINVAL);
	assert(xk_fdt_edit(buf, sz, out, sizeof(out), &edit) == 0);

	printf("[PASS] test_fdt_build_walk_and_malformed\n");
}

int main(void)
{
	test_math_128_div_64();
	test_p0_06_destroy_quarantine_matrix();
	test_p0_08_irqfd_concurrency_tsan();
	test_p0_10_caps_and_devname_policy();
	test_fdt_build_walk_and_malformed();
	printf("ALL XHEE2KVM MINIMAL PORT HOST TESTS PASSED\n");
	return 0;
}
