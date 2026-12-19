// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source unit test for R8-r5 xring_audio_asoc.ko fixes:
 *   1. event_handler() extracted verbatim from asoc/fk-pcm.c:
 *        - OP_PLAYBACK_COPY with size = 0, 0.5p, 1p, 1.5p, 2p, 3p, 3.9p
 *        - period_bytes == 0 and NULL runtime / NULL prtd / NULL substream
 *        - OP_CAPTURE_COPY always advances 1 period
 *        - unknown opcode does not advance
 *        - pointer wrap semantics matching fk_pcm_pointer()
 *   2. fk_mbx_msg_get() and fk_mbx_msg_is_empty() extracted verbatim from
 *      common/fk-audio-mailbox.c:
 *        - normal dequeue without retry (sleep_calls == 0)
 *        - transient overflow (get + 28 < put) triggers exactly 1 retry via
 *          usleep_range_state(1000, 1500, TASK_UNINTERRUPTIBLE) + rmb()
 *          with mutex unlocked during sleep, then succeeds when counters settle
 *        - persistent overflow still fails with -1 after exactly 1 retry
 *        - structural invalid fields (idx >= 28, blk_size != 256, blk_num == 0,
 *          blk_num > 28) fail immediately with -1 and 0 sleep calls
 *        - concurrent teardown (smem_vir_base cleared to NULL during retry
 *          sleep) returns -ENODEV without accessing freed header (ASan/TSan)
 *        - empty queue returns -1 (both direct and after retry)
 *        - invalid channel / NULL msg / uninitialized locks checks
 *        - wrap-around of get_msg_idx and get_msg_cnt == 0xFFFFFFFF -> 0
 *        - multi-threaded TSan stress (reader retry vs concurrent writer / teardown)
 */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#define TEST_FAIL_EXIT 42
#define __packed __attribute__((packed))
#define EOK 0
#define GFP_KERNEL 0
#define PLAYBACK_MAX_NUM_PERIODS 16

#define min_t(type, x, y) ({ \
	type __min1 = (type)(x); \
	type __min2 = (type)(y); \
	__min1 < __min2 ? __min1 : __min2; \
})

#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))

#define READ_ONCE(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define WRITE_ONCE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)

#define TASK_UNINTERRUPTIBLE 2
#define AUD_SOC 0
#define AUD_CORE 1
#define AUD_COMM 2

static _Atomic int g_clamp_logs;
static _Atomic int g_warn_cnt;
static _Atomic int g_sim_in_atomic;
static _Atomic int g_sim_irqs_disabled;

#define pr_err_ratelimited(fmt, ...) do { \
	atomic_fetch_add(&g_clamp_logs, 1); \
	if (0) printf(fmt, ##__VA_ARGS__); \
} while (0)
#define WARN_ON_ONCE(cond) ({ \
	int __ret_warn = !!(cond); \
	if (__ret_warn) atomic_fetch_add(&g_warn_cnt, 1); \
	__ret_warn; \
})
static inline int in_atomic(void) { return atomic_load(&g_sim_in_atomic); }
static inline int irqs_disabled(void) { return atomic_load(&g_sim_irqs_disabled); }

#define AUD_LOG_DBG(id, fmt, ...) do { (void)(id); if (0) printf(fmt, ##__VA_ARGS__); } while (0)
#define AUD_LOG_DBG_LIM(id, fmt, ...) do { (void)(id); if (0) printf(fmt, ##__VA_ARGS__); } while (0)
#define AUD_LOG_INFO(id, fmt, ...) do { (void)(id); if (0) printf(fmt, ##__VA_ARGS__); } while (0)
#define AUD_LOG_INFO_LIM(id, fmt, ...) do { (void)(id); if (0) printf(fmt, ##__VA_ARGS__); } while (0)
#define AUD_LOG_ERR(id, fmt, ...) do { (void)(id); if (0) printf(fmt, ##__VA_ARGS__); } while (0)

enum op_code {
	OP_NONE = 0,
	OP_STARTUP = 0x10,
	OP_UNREGISTER = 0x11,
	OP_PLAYBACK_COPY = 0x25,
	OP_CAPTURE_COPY = 0x26,
	OP_OTHER = 0x7f,
};

typedef uint64_t phys_addr_t;

struct buf_blk {
	void *vir_addr;
	phys_addr_t phy_addr;
	uint32_t size;
	uint32_t result;
};

union u_rsp_info {
	uint8_t result;
	struct buf_blk buf_info;
};

struct rsp_payload {
	enum op_code opCode;
	union u_rsp_info payload;
};

struct snd_pcm_runtime {
	unsigned long period_size;
	unsigned int periods;
	unsigned int frame_bits;
	void *private_data;
};

struct snd_pcm_substream {
	struct snd_pcm_runtime *runtime;
};

struct fk_audio {
	struct snd_pcm_substream *substream;
	unsigned int pcm_size;
	unsigned int pcm_count;
	unsigned int pcm_irq_pos;
	uint16_t source;
	uint16_t session_id;
	uint32_t samp_rate;
	uint32_t channel_mode;
};

static int g_elapsed_calls;
static unsigned int g_elapsed_positions[32];
static bool g_wrap_in_elapsed = true;

static ssize_t snd_pcm_lib_period_bytes(struct snd_pcm_substream *substream)
{
	struct snd_pcm_runtime *rt = substream->runtime;
	return (ssize_t)((rt->period_size * rt->frame_bits) / 8);
}

static void snd_pcm_period_elapsed(struct snd_pcm_substream *substream)
{
	struct fk_audio *prtd = (struct fk_audio *)substream->runtime->private_data;
	if (g_elapsed_calls < 32)
		g_elapsed_positions[g_elapsed_calls] = prtd->pcm_irq_pos;
	g_elapsed_calls++;
	if (g_wrap_in_elapsed && prtd->pcm_size > 0 && prtd->pcm_irq_pos >= prtd->pcm_size)
		prtd->pcm_irq_pos = 0;
}

/* Verbatim event_handler() from xring-modules/drivers/audio/asoc/fk-pcm.c */
#include "extracted_event_handler.inc"

/* Mailbox structures matching common/fk-audio-mailbox.h */
enum aud_mbx_ch_idx {
	MBX_CH_AP_DSP = 0,
	MBX_CH_DSP_AP,
	MBX_CH_MAX,
};

#define AP_DSP_MBX_BLK_NUM (12)
#define DSP_AP_MBX_BLK_NUM (28)
#define MBX_BLK_SIZE (256)

struct aud_mbx_head {
	uint32_t msg_base;
	uint16_t mbx_blk_num;
	uint16_t mbx_blk_size;
	uint32_t put_msg_cnt;
	uint32_t put_msg_idx;
	uint32_t get_msg_cnt;
	uint32_t get_msg_idx;
	uint32_t ov_flag;
	uint32_t reserver;
};
_Static_assert(sizeof(struct aud_mbx_head) == 32, "aud_mbx_head size");

struct mutex {
	pthread_mutex_t m;
	_Atomic int locked;
};

static void mutex_init(struct mutex *lk)
{
	pthread_mutex_init(&lk->m, NULL);
	atomic_store(&lk->locked, 0);
}

static void mutex_destroy(struct mutex *lk)
{
	pthread_mutex_destroy(&lk->m);
}

static void mutex_lock(struct mutex *lk)
{
	pthread_mutex_lock(&lk->m);
	atomic_fetch_add(&lk->locked, 1);
}

static void mutex_unlock(struct mutex *lk)
{
	atomic_fetch_sub(&lk->locked, 1);
	pthread_mutex_unlock(&lk->m);
}

struct aud_mbx_ch_info {
	void *smem_vir_base;
	uint32_t smem_phy_h;
	uint32_t smem_phy_l;
	uint32_t mbx_blk_num;
	uint32_t mbx_blk_size;
	struct mutex lock;
};

struct aud_mbx_drv {
	struct aud_mbx_ch_info mbx_info[MBX_CH_MAX];
};

static struct aud_mbx_drv mbx_drv_priv;
static bool g_mbx_locks_inited;

static _Atomic int g_sleep_calls;
static _Atomic unsigned long g_last_sleep_min;
static _Atomic unsigned long g_last_sleep_max;
static _Atomic unsigned int g_last_sleep_state;
static _Atomic int g_sleep_saw_lock_held;
static _Atomic int g_rmb_calls;
static _Atomic int g_dma_rmb_calls;
static _Atomic int g_dma_mb_calls;
static _Atomic int g_dma_wmb_calls;
static _Atomic int g_mbx_is_empty_in_get;
static _Atomic int g_mbx_put_reads;
static void (*g_sleep_hook)(void);
static void (*g_mbx_after_put_read_hook)(struct aud_mbx_head *h);

enum {
	MBX_EV_DMA_RMB = 1,
	MBX_EV_MEMCPY = 2,
	MBX_EV_DMA_MB = 3,
	MBX_EV_DMA_WMB = 4,
};
static _Atomic int g_mbx_trace[16];
static _Atomic int g_mbx_trace_len;
static _Atomic uint32_t g_mbx_idx_at_rmb;
static _Atomic uint32_t g_mbx_cnt_at_rmb;
static _Atomic uint32_t g_mbx_idx_at_mb;
static _Atomic uint32_t g_mbx_cnt_at_mb;
static _Atomic uint32_t g_mbx_idx_at_wmb;
static _Atomic uint32_t g_mbx_cnt_at_wmb;

static void mbx_record_ev(int ev)
{
	int pos = atomic_fetch_add(&g_mbx_trace_len, 1);
	if (pos >= 0 && pos < 16)
		atomic_store(&g_mbx_trace[pos], ev);
}

static void mbx_snap_hdr(_Atomic uint32_t *out_idx, _Atomic uint32_t *out_cnt)
{
	struct aud_mbx_head *h = (struct aud_mbx_head *)READ_ONCE(
		mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].smem_vir_base);
	if (h) {
		atomic_store(out_idx, READ_ONCE(h->get_msg_idx));
		atomic_store(out_cnt, READ_ONCE(h->get_msg_cnt));
	}
}

static void usleep_range_state(unsigned long min, unsigned long max, unsigned int state)
{
	atomic_fetch_add(&g_sleep_calls, 1);
	atomic_store(&g_last_sleep_min, min);
	atomic_store(&g_last_sleep_max, max);
	atomic_store(&g_last_sleep_state, state);
	if (atomic_load(&mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].lock.locked) != 0)
		atomic_store(&g_sleep_saw_lock_held, 1);
	if (g_sleep_hook)
		g_sleep_hook();
}

static void rmb(void)
{
	atomic_fetch_add(&g_rmb_calls, 1);
	atomic_thread_fence(memory_order_acquire);
}

static void dma_rmb(void)
{
	atomic_fetch_add(&g_dma_rmb_calls, 1);
	mbx_snap_hdr(&g_mbx_idx_at_rmb, &g_mbx_cnt_at_rmb);
	mbx_record_ev(MBX_EV_DMA_RMB);
	atomic_thread_fence(memory_order_acquire);
}

static void dma_mb(void)
{
	atomic_fetch_add(&g_dma_mb_calls, 1);
	mbx_snap_hdr(&g_mbx_idx_at_mb, &g_mbx_cnt_at_mb);
	mbx_record_ev(MBX_EV_DMA_MB);
	atomic_thread_fence(memory_order_seq_cst);
}

static void dma_wmb(void)
{
	atomic_fetch_add(&g_dma_wmb_calls, 1);
	mbx_snap_hdr(&g_mbx_idx_at_wmb, &g_mbx_cnt_at_wmb);
	mbx_record_ev(MBX_EV_DMA_WMB);
	atomic_thread_fence(memory_order_release);
}

static void *test_mbx_memcpy(void *dst, const void *src, size_t n)
{
	mbx_record_ev(MBX_EV_MEMCPY);
	return memcpy(dst, src, n);
}

static void test_mbx_note_read(const volatile void *p)
{
	struct aud_mbx_head *h = (struct aud_mbx_head *)READ_ONCE(
		mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].smem_vir_base);
	if (h && p == (const void *)&h->put_msg_cnt) {
		atomic_fetch_add(&g_mbx_put_reads, 1);
		if (g_mbx_after_put_read_hook)
			g_mbx_after_put_read_hook(h);
	}
}

/* Verbatim fk_mbx_msg_is_empty() and fk_mbx_msg_get() from common/fk-audio-mailbox.c */
#include "extracted_mbx_empty.inc"

__attribute__((unused))
static bool test_mbx_forbid_is_empty(enum aud_mbx_ch_idx ch)
{
	atomic_fetch_add(&g_mbx_is_empty_in_get, 1);
	return fk_mbx_msg_is_empty(ch);
}

#undef READ_ONCE
#define READ_ONCE(x) ({ \
	__typeof__(x) __v = __atomic_load_n(&(x), __ATOMIC_RELAXED); \
	test_mbx_note_read(&(x)); \
	__v; \
})
#define memcpy test_mbx_memcpy
#define fk_mbx_msg_is_empty test_mbx_forbid_is_empty
#include "extracted_mbx_get.inc"
#undef fk_mbx_msg_is_empty
#undef memcpy
#undef READ_ONCE
#define READ_ONCE(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)

/* Minimal Linux kernel list/atomic/spinlock/waitqueue stubs for verbatim fk-acore.c */
struct list_head {
	struct list_head *next, *prev;
};
#define LIST_HEAD_INIT(name) { &(name), &(name) }
#define LIST_HEAD(name) struct list_head name = LIST_HEAD_INIT(name)
static inline void INIT_LIST_HEAD(struct list_head *list)
{
	list->next = list;
	list->prev = list;
}
static inline void list_add_tail(struct list_head *n, struct list_head *head)
{
	n->next = head;
	n->prev = head->prev;
	head->prev->next = n;
	head->prev = n;
}
static inline void list_del(struct list_head *entry)
{
	entry->next->prev = entry->prev;
	entry->prev->next = entry->next;
	entry->next = NULL;
	entry->prev = NULL;
}
static inline int list_empty(const struct list_head *head)
{
	return head->next == head;
}
static inline void list_splice_init(struct list_head *list, struct list_head *head)
{
	if (!list_empty(list)) {
		struct list_head *first = list->next;
		struct list_head *last = list->prev;
		struct list_head *at = head->next;
		first->prev = head;
		head->next = first;
		last->next = at;
		at->prev = last;
		INIT_LIST_HEAD(list);
	}
}
#define list_first_entry(ptr, type, member) container_of((ptr)->next, type, member)
#define list_next_entry(pos, member) container_of((pos)->member.next, __typeof__(*(pos)), member)
#define list_entry_is_head(pos, head, member) (&(pos)->member == (head))
#define list_for_each_entry(pos, head, member) \
	for (pos = list_first_entry(head, __typeof__(*(pos)), member); \
	     !list_entry_is_head(pos, head, member); \
	     pos = list_next_entry(pos, member))
#define list_for_each_entry_safe(pos, n, head, member) \
	for (pos = list_first_entry(head, __typeof__(*(pos)), member), \
	     n = list_next_entry(pos, member); \
	     !list_entry_is_head(pos, head, member); \
	     pos = n, n = list_next_entry(n, member))

typedef struct { _Atomic int counter; } atomic_t;
static inline int atomic_read(const atomic_t *v) { return atomic_load_explicit(&v->counter, memory_order_acquire); }
static inline void atomic_set(atomic_t *v, int i) { atomic_store_explicit(&v->counter, i, memory_order_release); }
static inline void atomic_inc(atomic_t *v) { atomic_fetch_add_explicit(&v->counter, 1, memory_order_acq_rel); }
static inline void atomic_dec(atomic_t *v) { atomic_fetch_sub_explicit(&v->counter, 1, memory_order_acq_rel); }
static inline int atomic_xchg(atomic_t *v, int n) { return atomic_exchange_explicit(&v->counter, n, memory_order_acq_rel); }

typedef struct { pthread_mutex_t m; } spinlock_t;
static inline void spin_lock_init(spinlock_t *l) { pthread_mutex_init(&l->m, NULL); }
#define spin_lock_irqsave(l, flags) do { (flags) = 0; pthread_mutex_lock(&(l)->m); } while (0)
#define spin_unlock_irqrestore(l, flags) do { (void)(flags); pthread_mutex_unlock(&(l)->m); } while (0)

typedef struct {
	pthread_mutex_t m;
	pthread_cond_t c;
	uint64_t seq;
	unsigned int waiters;
} wait_queue_head_t;
static inline void init_waitqueue_head(wait_queue_head_t *q)
{
	pthread_mutex_init(&q->m, NULL);
	pthread_cond_init(&q->c, NULL);
	q->seq = 0;
	q->waiters = 0;
}
static inline bool waitqueue_active(wait_queue_head_t *q)
{
	bool active;
	pthread_mutex_lock(&q->m);
	active = (q->waiters > 0);
	pthread_mutex_unlock(&q->m);
	return active;
}
static inline unsigned int waitqueue_waiters(wait_queue_head_t *q)
{
	unsigned int n;
	pthread_mutex_lock(&q->m);
	n = q->waiters;
	pthread_mutex_unlock(&q->m);
	return n;
}
typedef void (*wq_after_wake_fn)(wait_queue_head_t *);
static _Atomic(wq_after_wake_fn) g_wq_after_wake_hook;
static inline void wake_up(wait_queue_head_t *q)
{
	pthread_mutex_lock(&q->m);
	q->seq++;
	pthread_cond_signal(&q->c);
	pthread_mutex_unlock(&q->m);
}
static inline void wake_up_all(wait_queue_head_t *q)
{
	pthread_mutex_lock(&q->m);
	q->seq++;
	pthread_cond_broadcast(&q->c);
	pthread_mutex_unlock(&q->m);
}
#define wait_event(wq, cond) do { \
	for (;;) { \
		pthread_mutex_lock(&(wq).m); \
		(wq).waiters++; \
		uint64_t __seq = (wq).seq; \
		pthread_mutex_unlock(&(wq).m); \
		if (cond) { \
			pthread_mutex_lock(&(wq).m); \
			(wq).waiters--; \
			pthread_mutex_unlock(&(wq).m); \
			break; \
		} \
		pthread_mutex_lock(&(wq).m); \
		while ((wq).seq == __seq) \
			pthread_cond_wait(&(wq).c, &(wq).m); \
		(wq).waiters--; \
		pthread_mutex_unlock(&(wq).m); \
		{ \
			wq_after_wake_fn __wh = atomic_load_explicit( \
				&g_wq_after_wake_hook, memory_order_acquire); \
			if (__wh) \
				__wh(&(wq)); \
		} \
	} \
} while (0)

struct task_struct;
static inline struct task_struct *host_current(void)
{
	return (struct task_struct *)(uintptr_t)pthread_self();
}
#define current host_current()

typedef void (*kfree_hook_fn)(void *);
static _Atomic(kfree_hook_fn) g_kfree_hook;
static _Atomic int g_kfree_count;
static inline void *kzalloc(size_t sz, int gfp) { (void)gfp; return calloc(1, sz); }
static inline void kfree(void *p)
{
	if (p) {
		kfree_hook_fn hook = atomic_load_explicit(&g_kfree_hook, memory_order_acquire);
		if (hook)
			hook(p);
		atomic_fetch_add(&g_kfree_count, 1);
	}
	free(p);
}

typedef void (*fk_acore_cb)(uint16_t session_id, void *priv, struct rsp_payload payload);
enum acore_stream_state { ACORE_STATE_IDLE = 0, ACORE_STATE_PREPARE = 1 };
enum stream_dir { STREAM_DIR_PLAY = 0, STREAM_DIR_CAP = 1 };
enum adsp_scene_type {
	ADSP_SCENE_PRIMARY_PLAY = 1,
	ADSP_SCENE_OFFLOAD_PLAY = 2,
	ADSP_SCENE_MMAP_PLAY = 3,
	ADSP_SCENE_MMAP_RECORD = 4,
	ADSP_SCENE_ULTRA_FAST_PLAY = 5,
	ADSP_SCENE_ULTRA_FAST_RECORD = 6,
};
enum adsp_scene_ctrl_type {
	ADSP_GET_RTC_TIME = 1,
	ADSP_SEND_RTC_TIME = 2,
	ADSP_DEBUG_CTRL = 3,
	ADSP_AUD_SCENE_STARTUP = 4,
	ADSP_AUD_SCENE_SHUTDOWN = 5,
	ADSP_AUD_CTRL = 6,
	ADSP_VOICE_CTRL = 7,
	ADSP_PARAM_CTRL = 8,
	ADSP_KWS_CTRL = 9,
	ADSP_HW_MODULE_CTRL = 10,
	ADSP_SYS_CTRL = 11,
};
#define RSP_MSG_OK 0
#define MMAP_OFFSET 0
#define MMAP_OFFSET_SIZE 64

struct xring_aud_msg_header {
	uint8_t scene_id;
	uint8_t ins_id;
	uint8_t cmd_id;
	uint8_t result;
	int len;
};
struct xring_aud_msg {
	struct xring_aud_msg_header header;
};
struct share_mem {
	void *vir_addr;
	phys_addr_t p_addr;
};
struct acore_stream {
	struct list_head strm_list;
	uint16_t sess_id;
	atomic_t init_flag;
	spinlock_t strm_lock;
	enum adsp_scene_type adsp_sc_t;
	uint8_t adsp_ins_id;
	struct mutex cap_lock;
	struct mutex play_lock;
	fk_acore_cb cb;
	void *priv;
	int fe_flag;
	int be_flag;
	enum acore_stream_state state;
	enum stream_dir strm_dir;
	atomic_t put_block_no;
	atomic_t rel_block_no;
	int cur_len;
	int total_len;
	bool bypass_dsp;
	struct share_mem smem;
	atomic_t write_flag;
	atomic_t start_flag;
	atomic_t stop_flag;
	atomic_t flush_flag;
	atomic_t resume_flag;
	atomic_t last_frame;
	wait_queue_head_t cmd_wait_que;
	atomic_t startup_wait;
	atomic_t start_wait;
	atomic_t stop_wait;
	atomic_t shutdown_wait;
	atomic_t timestamp_wait;
	atomic_t event_wait;
	atomic_t start_rec_wait;
	atomic_t stop_rec_wait;
	uint32_t cur_timestamp;
	uint32_t use_gapless;
	uint32_t initial_samples;
	uint32_t trailing_samples;
	bool speech_status;
	uint32_t mmap_offset_paddr;
	void *mmap_offset_vaddr;
};
struct acore_client {
	int init_flag;
	atomic_t ac_num;
	atomic_t ssr_flag;
	struct list_head ac_strm_list;
	struct mutex list_lock;
};
static struct acore_client aclient;

#include "extracted_acore_helpers.inc"

static void fk_acore_get_rtc_time(struct xring_aud_msg *m) { (void)m; }
static void fk_acore_adsp_panic_handle(struct xring_aud_msg *m) { (void)m; }
static void fk_acore_aud_ctrl_handle(struct xring_aud_msg *m, struct acore_stream *s)
{
	struct rsp_payload pl = { .opCode = OP_PLAYBACK_COPY };
	(void)m;
	fk_acore_invoke_cb(s, pl);
}
static void fk_acore_voice_ctrl_handle(struct xring_aud_msg *m, struct acore_stream *s) { (void)m; (void)s; }
static void fk_acore_param_ctrl_handle(struct xring_aud_msg *m, struct acore_stream *s) { (void)m; (void)s; }
static void fk_acore_kws_ctrl_handle(struct xring_aud_msg *m, struct acore_stream *s) { (void)m; (void)s; }
static void fk_acore_hw_module_ctrl_handle(struct xring_aud_msg *m, struct acore_stream *s) { (void)m; (void)s; }
static void fk_acore_sys_ctrl_handle(struct xring_aud_msg *m, struct acore_stream *s) { (void)m; (void)s; }
static int fk_acore_get_stream_dir(uint16_t sid) { (void)sid; return STREAM_DIR_PLAY; }
static int fk_acore_get_scene_id(uint16_t sid) { return (sid >> 8) & 0xFF; }
static int fk_acore_get_ins_id(uint16_t sid) { return sid & 0xFF; }
static void *fk_get_audio_static_mem(int id, uint32_t *pa, uint32_t sz) { (void)id; (void)pa; (void)sz; return NULL; }

#include "extracted_acore_fns.inc"

static _Atomic int g_vote_reg_calls;
static void get_adsp_time(void) {}
static void get_utc_time(void) {}
static void fk_adsp_vote_register(uint16_t sid) { (void)sid; atomic_fetch_add(&g_vote_reg_calls, 1); }
static int fk_acore_create_data_proc(struct acore_stream *s) { (void)s; return 0; }
#include "extracted_acore_api_fns.inc"

static int g_pass;
static int g_fail;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
	} \
} while (0)

static void reset_pcm(struct fk_audio *prtd, struct snd_pcm_substream *sub,
		      struct snd_pcm_runtime *rt, unsigned long p_frames,
		      unsigned int frame_bits, unsigned int periods)
{
	memset(prtd, 0, sizeof(*prtd));
	memset(sub, 0, sizeof(*sub));
	memset(rt, 0, sizeof(*rt));
	rt->period_size = p_frames;
	rt->periods = periods;
	rt->frame_bits = frame_bits;
	rt->private_data = prtd;
	sub->runtime = rt;
	prtd->substream = sub;
	prtd->pcm_count = (unsigned int)((p_frames * frame_bits) / 8);
	prtd->pcm_size = prtd->pcm_count * periods;
	g_elapsed_calls = 0;
	memset(g_elapsed_positions, 0, sizeof(g_elapsed_positions));
	g_wrap_in_elapsed = true;
	atomic_store(&g_clamp_logs, 0);
}

static void test_event_handler(void)
{
	struct fk_audio prtd;
	struct snd_pcm_substream sub;
	struct snd_pcm_runtime rt;
	struct rsp_payload pl;
	const unsigned int p = 3840; /* 960 frames * 32 frame_bits / 8 (20ms 48k stereo S16) */

	/* size = 0 -> early return */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	memset(&pl, 0, sizeof(pl));
	pl.opCode = OP_PLAYBACK_COPY;
	pl.payload.buf_info.size = 0;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 0 && prtd.pcm_irq_pos == 0, "pb size=0: 0 elapsed");

	/* size = 0.5p -> early return */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.payload.buf_info.size = p / 2;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 0 && prtd.pcm_irq_pos == 0, "pb size=0.5p: 0 elapsed");

	/* size = p - 1 -> early return */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.payload.buf_info.size = p - 1;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 0 && prtd.pcm_irq_pos == 0, "pb size=p-1: 0 elapsed");

	/* size = 1p -> 1 elapsed */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.payload.buf_info.size = p;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 1 && prtd.pcm_irq_pos == p, "pb size=1p: 1 elapsed");

	/* size = 1.5p -> 1 elapsed (floor division matching OS4 udiv) */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.payload.buf_info.size = p + p / 2;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 1 && prtd.pcm_irq_pos == p, "pb size=1.5p: 1 elapsed");

	/* size = 3p -> 3 elapsed, positions p, 2p, 3p */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.payload.buf_info.size = 3 * p;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 3 &&
	      g_elapsed_positions[0] == p &&
	      g_elapsed_positions[1] == 2 * p &&
	      g_elapsed_positions[2] == 3 * p &&
	      prtd.pcm_irq_pos == 3 * p, "pb size=3p: 3 elapsed in order");

	/* size = 4p -> 4 elapsed and wraps back to 0 */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.payload.buf_info.size = 4 * p;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 4 && g_elapsed_positions[3] == 4 * p && prtd.pcm_irq_pos == 0,
	      "pb size=4p: 4 elapsed and wraps");

	/* period_bytes == 0 -> no div-by-zero */
	reset_pcm(&prtd, &sub, &rt, 0, 32, 4);
	pl.payload.buf_info.size = p;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 0, "pb period_bytes=0: safe return");

	/* NULL guards */
	event_handler(1, NULL, pl);
	prtd.substream = NULL;
	event_handler(1, &prtd, pl);
	prtd.substream = &sub;
	sub.runtime = NULL;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 0, "pb NULL guards");

	/* OP_CAPTURE_COPY: always 1 elapsed even if size=0 or 3p */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.opCode = OP_CAPTURE_COPY;
	pl.payload.buf_info.size = 3 * p;
	event_handler(2, &prtd, pl);
	CHECK(g_elapsed_calls == 1 && prtd.pcm_irq_pos == p, "cap size=3p: 1 elapsed");

	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.opCode = OP_CAPTURE_COPY;
	pl.payload.buf_info.size = 0;
	event_handler(2, &prtd, pl);
	CHECK(g_elapsed_calls == 1 && prtd.pcm_irq_pos == p, "cap size=0: 1 elapsed");

	/* Unknown opcode */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.opCode = OP_OTHER;
	pl.payload.buf_info.size = p;
	event_handler(3, &prtd, pl);
	CHECK(g_elapsed_calls == 0 && atomic_load(&g_clamp_logs) == 0, "unknown opcode: 0 elapsed");

	/* P0-4: clamp 0xFFFFFFFF to runtime->periods (4) */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 4);
	pl.opCode = OP_PLAYBACK_COPY;
	pl.payload.buf_info.size = 0xFFFFFFFFU;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 4 && atomic_load(&g_clamp_logs) == 1,
	      "P0-4 pb 0xFFFFFFFF clamped to rt->periods=4 with log");

	/* P0-4: clamp 0xFFFFFFFF at min period (16B) with rt->periods=32 to PLAYBACK_MAX_NUM_PERIODS (16) */
	reset_pcm(&prtd, &sub, &rt, 4, 32, 32);
	pl.opCode = OP_PLAYBACK_COPY;
	pl.payload.buf_info.size = 0xFFFFFFFFU;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == PLAYBACK_MAX_NUM_PERIODS && atomic_load(&g_clamp_logs) == 1,
	      "P0-4 pb 0xFFFFFFFF rt->periods=32 clamped to 16 with log");

	/* P0-4: exact max_periods (16) does NOT trigger clamp log */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 16);
	pl.opCode = OP_PLAYBACK_COPY;
	pl.payload.buf_info.size = 16 * p;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 16 && atomic_load(&g_clamp_logs) == 0,
	      "P0-4 pb 16p with rt->periods=16 no clamp log");

	/* P0-4: rt->periods=0 clamps to 0 */
	reset_pcm(&prtd, &sub, &rt, 960, 32, 0);
	pl.opCode = OP_PLAYBACK_COPY;
	pl.payload.buf_info.size = p;
	event_handler(1, &prtd, pl);
	CHECK(g_elapsed_calls == 0 && atomic_load(&g_clamp_logs) == 1,
	      "P0-4 pb rt->periods=0 clamped to 0 with log");
}

static uint8_t *g_smem;

static void reset_mbx(void)
{
	free(g_smem);
	g_smem = calloc(1, sizeof(struct aud_mbx_head) + DSP_AP_MBX_BLK_NUM * MBX_BLK_SIZE);
	struct aud_mbx_head *h = (struct aud_mbx_head *)g_smem;
	h->mbx_blk_num = DSP_AP_MBX_BLK_NUM;
	h->mbx_blk_size = MBX_BLK_SIZE;
	h->put_msg_cnt = 1;
	h->put_msg_idx = 1;
	h->get_msg_cnt = 0;
	h->get_msg_idx = 0;
	for (uint32_t i = 0; i < DSP_AP_MBX_BLK_NUM; i++) {
		memset(g_smem + sizeof(struct aud_mbx_head) + i * MBX_BLK_SIZE, (int)(0x40 + i), MBX_BLK_SIZE);
	}
	WRITE_ONCE(mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].smem_vir_base, g_smem);
	WRITE_ONCE(g_mbx_locks_inited, true);
	atomic_store(&g_sleep_calls, 0);
	atomic_store(&g_last_sleep_min, 0);
	atomic_store(&g_last_sleep_max, 0);
	atomic_store(&g_last_sleep_state, 0);
	atomic_store(&g_sleep_saw_lock_held, 0);
	atomic_store(&g_rmb_calls, 0);
	atomic_store(&g_dma_rmb_calls, 0);
	atomic_store(&g_dma_mb_calls, 0);
	atomic_store(&g_dma_wmb_calls, 0);
	atomic_store(&g_mbx_is_empty_in_get, 0);
	atomic_store(&g_mbx_put_reads, 0);
	atomic_store(&g_mbx_trace_len, 0);
	for (int i = 0; i < 16; i++)
		atomic_store(&g_mbx_trace[i], 0);
	atomic_store(&g_mbx_idx_at_rmb, 0xFFFFU);
	atomic_store(&g_mbx_cnt_at_rmb, 0xFFFFU);
	atomic_store(&g_mbx_idx_at_mb, 0xFFFFU);
	atomic_store(&g_mbx_cnt_at_mb, 0xFFFFU);
	atomic_store(&g_mbx_idx_at_wmb, 0xFFFFU);
	atomic_store(&g_mbx_cnt_at_wmb, 0xFFFFU);
	g_sleep_hook = NULL;
	g_mbx_after_put_read_hook = NULL;
}

static void hook_clear_put_after_snapshot(struct aud_mbx_head *h)
{
	/* Simulate ADSP/peer mutating put_msg_cnt after snapshot: must NOT be re-read */
	g_mbx_after_put_read_hook = NULL;
	__atomic_store_n(&h->put_msg_cnt, 0U, __ATOMIC_RELAXED);
}

static void hook_settle_counters(void)
{
	struct aud_mbx_head *h = (struct aud_mbx_head *)g_smem;
	WRITE_ONCE(h->put_msg_cnt, 10);
	WRITE_ONCE(h->get_msg_cnt, 5);
	WRITE_ONCE(h->get_msg_idx, 5);
}

static void hook_teardown_smem(void)
{
	struct mutex *lk = &mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].lock;
	mutex_lock(lk);
	WRITE_ONCE(mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].smem_vir_base, NULL);
	mutex_unlock(lk);
	free(g_smem);
	g_smem = NULL;
}

static void hook_become_empty(void)
{
	struct aud_mbx_head *h = (struct aud_mbx_head *)g_smem;
	WRITE_ONCE(h->put_msg_cnt, 5);
	WRITE_ONCE(h->get_msg_cnt, 5);
}

static _Atomic int g_tsan_entered_sleep;
static _Atomic int g_tsan_writer_done;

static void *tsan_writer_thread(void *arg)
{
	struct aud_mbx_head *h = (struct aud_mbx_head *)arg;
	struct mutex *lk = &mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].lock;
	while (!atomic_load_explicit(&g_tsan_entered_sleep, memory_order_acquire))
		usleep(50);
	mutex_lock(lk);
	WRITE_ONCE(h->put_msg_cnt, 8);
	mutex_unlock(lk);
	atomic_store_explicit(&g_tsan_writer_done, 1, memory_order_release);
	return NULL;
}

static void hook_tsan_yield(void)
{
	atomic_store_explicit(&g_tsan_entered_sleep, 1, memory_order_release);
	while (!atomic_load_explicit(&g_tsan_writer_done, memory_order_acquire))
		usleep(50);
}

static void test_mbx_get(void)
{
	uint8_t out[MBX_BLK_SIZE];
	struct aud_mbx_head *h;
	int rc;

	mutex_init(&mbx_drv_priv.mbx_info[MBX_CH_AP_DSP].lock);
	mutex_init(&mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].lock);

	/* Invalid args / uninited */
	WRITE_ONCE(g_mbx_locks_inited, false);
	CHECK(fk_mbx_msg_get(MBX_CH_MAX, out) == -EINVAL, "mbx bad ch");
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, NULL) == -EINVAL, "mbx null msg");
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -ENODEV, "mbx uninited");

	/* Normal dequeue: no sleep, no rmb, 1 dma_rmb before memcpy */
	reset_mbx();
	memset(out, 0, sizeof(out));
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	h = (struct aud_mbx_head *)g_smem;
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x40 && out[255] == 0x40 &&
	      h->get_msg_cnt == 1 && h->get_msg_idx == 1 &&
	      atomic_load(&g_sleep_calls) == 0 && atomic_load(&g_rmb_calls) == 0 &&
	      atomic_load(&g_dma_rmb_calls) == 1,
	      "mbx normal dequeue with dma_rmb");

	/* Exact boundary get + 28 == put: valid, no retry */
	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 10;
	h->put_msg_cnt = 38;
	h->get_msg_idx = 2;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x42 && atomic_load(&g_sleep_calls) == 0,
	      "mbx boundary get+28==put no retry");

	/* Transient overflow get + 28 < put -> 1 retry with (1000,1500,2) + rmb, unlocked, succeeds */
	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 5;
	h->put_msg_cnt = 34; /* 5 + 28 = 33 < 34 */
	h->get_msg_idx = 5;
	g_sleep_hook = hook_settle_counters;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x45 &&
	      atomic_load(&g_sleep_calls) == 1 &&
	      atomic_load(&g_last_sleep_min) == 1000 &&
	      atomic_load(&g_last_sleep_max) == 1500 &&
	      atomic_load(&g_last_sleep_state) == TASK_UNINTERRUPTIBLE &&
	      atomic_load(&g_sleep_saw_lock_held) == 0 &&
	      atomic_load(&g_rmb_calls) == 1 &&
	      atomic_load(&mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].lock.locked) == 0,
	      "mbx transient overflow retries once unlocked and succeeds");

	/* Persistent overflow -> 1 retry, returns -1 */
	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 0;
	h->put_msg_cnt = 29;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == -1 && atomic_load(&g_sleep_calls) == 1 &&
	      atomic_load(&g_rmb_calls) == 1 &&
	      atomic_load(&mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].lock.locked) == 0,
	      "mbx persistent overflow returns -1 after 1 retry");

	/* Structural invalid fields -> NO sleep */
	reset_mbx();
	((struct aud_mbx_head *)g_smem)->get_msg_idx = DSP_AP_MBX_BLK_NUM;
	((struct aud_mbx_head *)g_smem)->put_msg_cnt = 99;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 && atomic_load(&g_sleep_calls) == 0,
	      "mbx invalid idx no sleep");

	reset_mbx();
	((struct aud_mbx_head *)g_smem)->mbx_blk_size = 128;
	((struct aud_mbx_head *)g_smem)->put_msg_cnt = 99;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 && atomic_load(&g_sleep_calls) == 0,
	      "mbx invalid blk_size no sleep");

	reset_mbx();
	((struct aud_mbx_head *)g_smem)->mbx_blk_num = 0;
	((struct aud_mbx_head *)g_smem)->put_msg_cnt = 99;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 && atomic_load(&g_sleep_calls) == 0,
	      "mbx invalid blk_num=0 no sleep");

	/* Teardown during retry sleep -> -ENODEV, zero UAF under ASan */
	reset_mbx();
	((struct aud_mbx_head *)g_smem)->put_msg_cnt = 40;
	g_sleep_hook = hook_teardown_smem;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -ENODEV &&
	      atomic_load(&g_sleep_calls) == 1 &&
	      atomic_load(&mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].lock.locked) == 0,
	      "mbx teardown during sleep returns -ENODEV safely");

	/* Empty after retry -> -1 */
	reset_mbx();
	((struct aud_mbx_head *)g_smem)->get_msg_cnt = 5;
	((struct aud_mbx_head *)g_smem)->put_msg_cnt = 40;
	g_sleep_hook = hook_become_empty;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 && atomic_load(&g_sleep_calls) == 1,
	      "mbx empty after retry returns -1");

	/* Direct empty -> -1, 0 sleep */
	reset_mbx();
	((struct aud_mbx_head *)g_smem)->put_msg_cnt = 0;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 && atomic_load(&g_sleep_calls) == 0,
	      "mbx direct empty");

	/* Index wrap at blk_num - 1 -> 0 */
	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_idx = DSP_AP_MBX_BLK_NUM - 1;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == MBX_BLK_SIZE && out[0] == (uint8_t)(0x40 + DSP_AP_MBX_BLK_NUM - 1) &&
	      h->get_msg_idx == 0, "mbx idx wraps to 0");

	/* Concurrent TSan test: writer settles put_msg_cnt during sleep window */
	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 4;
	h->put_msg_cnt = 50;
	h->get_msg_idx = 4;
	g_sleep_hook = hook_tsan_yield;
	pthread_t th;
	pthread_create(&th, NULL, tsan_writer_thread, h);
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	pthread_join(th, NULL);
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x44 && atomic_load(&g_sleep_calls) == 1,
	      "mbx concurrent settle under TSan");

	/* P2: Real 32-bit wrap-around tests around 0xFFFFFFFF -> 0x00000000 */
	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 0xFFFFFFF0U;
	h->put_msg_cnt = 0x00000010U; /* signed diff = 32 > 28 -> overflow */
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 &&
	      atomic_load(&g_sleep_calls) == 1 && atomic_load(&g_rmb_calls) == 1 &&
	      atomic_load(&g_dma_rmb_calls) == 0,
	      "mbx wrap 0xFFFFFFF0->0x10 overflow triggers 1 retry");

	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 0xFFFFFFF0U;
	h->put_msg_cnt = 0xFFFFFFFFU; /* signed diff = 15 <= 28 (old unsigned +28 falsely failed) */
	h->get_msg_idx = 3;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x43 &&
	      h->get_msg_cnt == 0xFFFFFFF1U &&
	      atomic_load(&g_sleep_calls) == 0 && atomic_load(&g_dma_rmb_calls) == 1,
	      "mbx wrap 0xFFFFFFF0->0xFFFFFFFF valid 15 msgs no retry");

	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 0xFFFFFFF0U;
	h->put_msg_cnt = 0x00000000U; /* signed diff = 16 (old put<=get falsely empty) */
	h->get_msg_idx = 6;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x46 &&
	      atomic_load(&g_sleep_calls) == 0 && atomic_load(&g_dma_rmb_calls) == 1,
	      "mbx wrap 0xFFFFFFF0->0x0 not empty valid 16 msgs");

	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 0xFFFFFFF0U;
	h->put_msg_cnt = 0x0000000CU; /* signed diff = 28 exact boundary */
	h->get_msg_idx = 7;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x47 && atomic_load(&g_sleep_calls) == 0,
	      "mbx wrap 0xFFFFFFF0->0xC exact 28 msgs no retry");

	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 0xFFFFFFF0U;
	h->put_msg_cnt = 0x0000000DU; /* signed diff = 29 overflow */
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 && atomic_load(&g_sleep_calls) == 1,
	      "mbx wrap 0xFFFFFFF0->0xD 29 msgs triggers 1 retry");

	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 0xFFFFFFFFU;
	h->put_msg_cnt = 0x00000000U; /* signed diff = 1 */
	h->get_msg_idx = 8;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x48 && h->get_msg_cnt == 0U,
	      "mbx wrap 0xFFFFFFFF->0x0 dequeues and wraps get_msg_cnt to 0");

	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 0x00000000U;
	h->put_msg_cnt = 0xFFFFFFFFU; /* signed diff = -1 -> empty */
	CHECK(fk_mbx_msg_is_empty(MBX_CH_DSP_AP) == true &&
	      fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 &&
	      atomic_load(&g_sleep_calls) == 0,
	      "mbx wrap 0x0 vs 0xFFFFFFFF treated as empty");

	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->mbx_blk_num = 10;
	h->get_msg_idx = 10;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 && atomic_load(&g_sleep_calls) == 0,
	      "mbx get_idx >= blk_num rejected with 0 sleep");

	/* P1-E3: barrier order dma_rmb -> memcpy -> dma_mb -> get_idx -> dma_wmb -> get_cnt */
	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 7;
	h->put_msg_cnt = 8;
	h->get_msg_idx = 3;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x43 &&
	      atomic_load(&g_dma_rmb_calls) == 1 &&
	      atomic_load(&g_dma_mb_calls) == 1 &&
	      atomic_load(&g_dma_wmb_calls) == 1 &&
	      atomic_load(&g_mbx_trace_len) == 4 &&
	      atomic_load(&g_mbx_trace[0]) == MBX_EV_DMA_RMB &&
	      atomic_load(&g_mbx_trace[1]) == MBX_EV_MEMCPY &&
	      atomic_load(&g_mbx_trace[2]) == MBX_EV_DMA_MB &&
	      atomic_load(&g_mbx_trace[3]) == MBX_EV_DMA_WMB &&
	      atomic_load(&g_mbx_idx_at_mb) == 3 && atomic_load(&g_mbx_cnt_at_mb) == 7 &&
	      atomic_load(&g_mbx_idx_at_wmb) == 4 && atomic_load(&g_mbx_cnt_at_wmb) == 7 &&
	      h->get_msg_idx == 4 && h->get_msg_cnt == 8,
	      "P1-E3 mbx barrier order dma_rmb->memcpy->dma_mb->idx->dma_wmb->cnt");

	/* P1-E3: snapshot TOCTOU - no second fk_mbx_msg_is_empty() / put_msg_cnt read */
	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->get_msg_cnt = 0;
	h->put_msg_cnt = 1;
	h->get_msg_idx = 1;
	g_mbx_after_put_read_hook = hook_clear_put_after_snapshot;
	rc = fk_mbx_msg_get(MBX_CH_DSP_AP, out);
	CHECK(rc == MBX_BLK_SIZE && out[0] == 0x41 &&
	      atomic_load(&g_mbx_put_reads) == 1 &&
	      atomic_load(&g_mbx_is_empty_in_get) == 0,
	      "P1-E3 mbx uses validated snapshot without re-reading put_msg_cnt");

	/* P1-E3: overflow upper bound tightened to dynamic blk_num (and blk_num > 28 rejected) */
	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->mbx_blk_num = 10;
	h->get_msg_cnt = 0;
	h->put_msg_cnt = 10;
	h->get_msg_idx = 2;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == MBX_BLK_SIZE && atomic_load(&g_sleep_calls) == 0,
	      "P1-E3 mbx blk_num=10 diff=10 valid without sleep");

	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->mbx_blk_num = 10;
	h->get_msg_cnt = 0;
	h->put_msg_cnt = 11; /* <= 28, but > blk_num=10 */
	h->get_msg_idx = 2;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 && atomic_load(&g_sleep_calls) == 1,
	      "P1-E3 mbx blk_num=10 diff=11 rejected as overflow after 1 retry");

	reset_mbx();
	h = (struct aud_mbx_head *)g_smem;
	h->mbx_blk_num = DSP_AP_MBX_BLK_NUM + 1;
	h->get_msg_cnt = 0;
	h->put_msg_cnt = 1;
	CHECK(fk_mbx_msg_get(MBX_CH_DSP_AP, out) == -1 && atomic_load(&g_sleep_calls) == 0,
	      "P1-E3 mbx blk_num=29 rejected with 0 sleep");

	free(g_smem);
	g_smem = NULL;
	mutex_destroy(&mbx_drv_priv.mbx_info[MBX_CH_AP_DSP].lock);
	mutex_destroy(&mbx_drv_priv.mbx_info[MBX_CH_DSP_AP].lock);
}

struct acore_cb_test_priv {
	uint64_t magic;
	uint64_t touches;
	_Atomic int entered;
	_Atomic int exited;
	_Atomic int release_go;
	struct acore_stream *self_idle_strm;
};

static void acore_slow_cb(uint16_t sid, void *priv, struct rsp_payload pl)
{
	struct acore_cb_test_priv *p = (struct acore_cb_test_priv *)priv;
	(void)sid;
	(void)pl;
	atomic_store_explicit(&p->entered, 1, memory_order_release);
	while (!atomic_load_explicit(&p->release_go, memory_order_acquire))
		usleep(50);
	/* Touches heap priv; ASan/TSan would flag immediately if idle/free raced ahead */
	if (p->magic == 0xC0FFEE1234567890ULL)
		p->touches++;
	atomic_store_explicit(&p->exited, 1, memory_order_release);
}

static void acore_self_idle_cb(uint16_t sid, void *priv, struct rsp_payload pl)
{
	struct acore_cb_test_priv *p = (struct acore_cb_test_priv *)priv;
	(void)sid;
	(void)pl;
	fk_acore_stream_idle(p->self_idle_strm);
	atomic_store_explicit(&p->exited, 1, memory_order_release);
}

struct acore_dual_priv {
	struct acore_stream *strm;
	_Atomic int entered;
	_Atomic int a_calling_idle;
	_Atomic int a_idle_done;
	_Atomic int release_b;
	_Atomic int b_exited;
};

static void acore_dual_self_idle_cb(uint16_t sid, void *priv, struct rsp_payload pl)
{
	struct acore_dual_priv *d = (struct acore_dual_priv *)priv;
	(void)sid;
	(void)pl;
	int role = atomic_fetch_add_explicit(&d->entered, 1, memory_order_acq_rel);
	if (role == 0) {
		/* Thread B: hold token until Thread A is sleeping inside wait_event */
		while (!atomic_load_explicit(&d->release_b, memory_order_acquire))
			usleep(50);
		atomic_store_explicit(&d->b_exited, 1, memory_order_release);
	} else {
		/* Thread A: wait until both tokens active (cb_active=2, self_cnt=1), then idle */
		while (atomic_load_explicit(&d->entered, memory_order_acquire) < 2)
			usleep(50);
		atomic_store_explicit(&d->a_calling_idle, 1, memory_order_release);
		fk_acore_stream_idle(d->strm);
		atomic_store_explicit(&d->a_idle_done, 1, memory_order_release);
	}
}

struct acore_defer_priv {
	struct acore_stream *strm;
	bool use_free_all;
	_Atomic int kfree_after_call;
	_Atomic int exited;
};

static void acore_self_free_cb(uint16_t sid, void *priv, struct rsp_payload pl)
{
	struct acore_defer_priv *d = (struct acore_defer_priv *)priv;
	(void)sid;
	(void)pl;
	if (d->use_free_all)
		fk_acore_stream_free_all();
	else
		fk_acore_stream_free(d->strm);
	atomic_store_explicit(&d->kfree_after_call, atomic_load(&g_kfree_count),
			      memory_order_release);
	atomic_store_explicit(&d->exited, 1, memory_order_release);
}

static _Atomic uintptr_t g_watch_wrap;
static _Atomic int g_watch_kfree_hits;
static _Atomic int g_watch_kfree_bad_state;
static _Atomic int g_watch_kfree_lock_held;

static void acore_kfree_watch_hook(void *p)
{
	uintptr_t target = atomic_load_explicit(&g_watch_wrap, memory_order_acquire);
	if (target && (uintptr_t)p == target) {
		struct fk_acore_stream_priv *w = (struct fk_acore_stream_priv *)p;
		atomic_fetch_add_explicit(&g_watch_kfree_hits, 1, memory_order_acq_rel);
		if (pthread_mutex_trylock(&w->strm.strm_lock.m) != 0) {
			atomic_fetch_add_explicit(&g_watch_kfree_lock_held, 1, memory_order_acq_rel);
		} else {
			if (w->cb_active != 0 || w->idle_active != 0 || w->free_pending)
				atomic_fetch_add_explicit(&g_watch_kfree_bad_state, 1, memory_order_acq_rel);
			pthread_mutex_unlock(&w->strm.strm_lock.m);
		}
	}
}

static void acore_watch_begin(struct acore_stream *s)
{
	atomic_store_explicit(&g_watch_kfree_hits, 0, memory_order_release);
	atomic_store_explicit(&g_watch_kfree_bad_state, 0, memory_order_release);
	atomic_store_explicit(&g_watch_kfree_lock_held, 0, memory_order_release);
	atomic_store_explicit(&g_watch_wrap, (uintptr_t)fk_acore_wrap(s), memory_order_release);
	atomic_store_explicit(&g_kfree_hook, acore_kfree_watch_hook, memory_order_release);
}

static void acore_watch_end(void)
{
	atomic_store_explicit(&g_kfree_hook, NULL, memory_order_release);
	atomic_store_explicit(&g_watch_wrap, 0, memory_order_release);
}

static _Atomic uintptr_t g_wq_stall_target;
static _Atomic int g_wq_stall_tid_set;
static pthread_t g_wq_stall_tid;
static _Atomic int g_wq_stalled;
static _Atomic int g_wq_release;

static void acore_wq_after_wake_hook(wait_queue_head_t *q)
{
	uintptr_t tgt = atomic_load_explicit(&g_wq_stall_target, memory_order_acquire);
	if (tgt && (uintptr_t)q == tgt &&
	    atomic_load_explicit(&g_wq_stall_tid_set, memory_order_acquire) &&
	    pthread_equal(pthread_self(), g_wq_stall_tid)) {
		atomic_store_explicit(&g_wq_stalled, 1, memory_order_release);
		while (!atomic_load_explicit(&g_wq_release, memory_order_acquire))
			usleep(50);
	}
}

static void acore_stall_begin(struct acore_stream *s)
{
	atomic_store_explicit(&g_wq_stalled, 0, memory_order_release);
	atomic_store_explicit(&g_wq_release, 0, memory_order_release);
	atomic_store_explicit(&g_wq_stall_tid_set, 0, memory_order_release);
	atomic_store_explicit(&g_wq_stall_target, (uintptr_t)&fk_acore_wrap(s)->cb_wq,
			      memory_order_release);
	atomic_store_explicit(&g_wq_after_wake_hook, acore_wq_after_wake_hook,
			      memory_order_release);
}

static void acore_stall_end(void)
{
	atomic_store_explicit(&g_wq_after_wake_hook, NULL, memory_order_release);
	atomic_store_explicit(&g_wq_stall_target, 0, memory_order_release);
	atomic_store_explicit(&g_wq_stall_tid_set, 0, memory_order_release);
}

struct acore_cb_free_idle_priv {
	struct acore_stream *strm;
	bool use_free_all;
	_Atomic int entered;
	_Atomic int do_free_go;
	_Atomic int free_done;
	_Atomic int exit_go;
};

static void acore_cb_free_with_idle_cb(uint16_t sid, void *priv, struct rsp_payload pl)
{
	struct acore_cb_free_idle_priv *d = (struct acore_cb_free_idle_priv *)priv;
	(void)sid;
	(void)pl;
	atomic_store_explicit(&d->entered, 1, memory_order_release);
	while (!atomic_load_explicit(&d->do_free_go, memory_order_acquire))
		usleep(50);
	if (d->use_free_all)
		fk_acore_stream_free_all();
	else
		fk_acore_stream_free(d->strm);
	atomic_store_explicit(&d->free_done, 1, memory_order_release);
	while (!atomic_load_explicit(&d->exit_go, memory_order_acquire))
		usleep(50);
}

struct acore_idle_worker_arg {
	struct acore_stream *strm;
	bool arm_stall;
	_Atomic int done;
};

static void *acore_idle_worker_thread(void *arg)
{
	struct acore_idle_worker_arg *a = (struct acore_idle_worker_arg *)arg;
	if (a->arm_stall) {
		g_wq_stall_tid = pthread_self();
		atomic_store_explicit(&g_wq_stall_tid_set, 1, memory_order_release);
	}
	fk_acore_stream_idle(a->strm);
	atomic_store_explicit(&a->done, 1, memory_order_release);
	return NULL;
}

struct acore_free_worker_arg {
	struct acore_stream *strm;
	bool use_free_all;
};

static void *acore_free_worker_thread(void *arg)
{
	struct acore_free_worker_arg *a = (struct acore_free_worker_arg *)arg;
	if (a->use_free_all)
		fk_acore_stream_free_all();
	else
		fk_acore_stream_free(a->strm);
	return NULL;
}

static void acore_noop_cb(uint16_t sid, void *priv, struct rsp_payload pl)
{
	(void)sid;
	(void)priv;
	(void)pl;
}

static _Atomic int g_ssr_race_stop;
static void *acore_ssr_toggle_thread(void *arg)
{
	(void)arg;
	while (!atomic_load_explicit(&g_ssr_race_stop, memory_order_acquire)) {
		atomic_set(&aclient.ssr_flag, 1);
		usleep(10);
		fk_acore_post_ssr(NULL);
		usleep(10);
	}
	return NULL;
}

static void *acore_msg_thread(void *arg)
{
	uint16_t sid = (uint16_t)(uintptr_t)arg;
	struct xring_aud_msg msg;
	memset(&msg, 0, sizeof(msg));
	msg.header.scene_id = (uint8_t)((sid >> 8) & 0xFF);
	msg.header.ins_id = (uint8_t)(sid & 0xFF);
	msg.header.cmd_id = ADSP_AUD_CTRL;
	msg.header.len = (int)sizeof(msg);
	fk_acore_msg_handle(&msg, (int)sizeof(msg), NULL);
	return NULL;
}

static void *acore_releaser_thread(void *arg)
{
	struct acore_cb_test_priv *p = (struct acore_cb_test_priv *)arg;
	while (!atomic_load_explicit(&p->entered, memory_order_acquire))
		usleep(50);
	usleep(2000);
	atomic_store_explicit(&p->release_go, 1, memory_order_release);
	return NULL;
}

static void test_acore_cb_drain(void)
{
	memset(&aclient, 0, sizeof(aclient));
	INIT_LIST_HEAD(&aclient.ac_strm_list);
	mutex_init(&aclient.list_lock);
	aclient.init_flag = 1;
	atomic_set(&aclient.ac_num, 0);
	atomic_set(&aclient.ssr_flag, 0);
	atomic_store(&g_warn_cnt, 0);
	atomic_store(&g_sim_in_atomic, 0);
	atomic_store(&g_sim_irqs_disabled, 0);

	/* 1. Concurrent close/idle vs in-flight callback: must wait until callback exits */
	uint16_t sid = (ADSP_SCENE_PRIMARY_PLAY << 8) | 1;
	struct acore_stream *s = fk_acore_stream_alloc(sid);
	CHECK(s != NULL && atomic_read(&aclient.ac_num) == 1, "acore alloc sets ac_num=1");
	for (int iter = 0; iter < 16; iter++) {
		struct acore_cb_test_priv *p = calloc(1, sizeof(*p));
		p->magic = 0xC0FFEE1234567890ULL;
		unsigned long flags;
		if (iter > 0)
			fk_acore_stream_prepare(s);
		spin_lock_irqsave(&s->strm_lock, flags);
		WRITE_ONCE(s->cb, acore_slow_cb);
		WRITE_ONCE(s->priv, p);
		spin_unlock_irqrestore(&s->strm_lock, flags);

		pthread_t t_msg, t_rel;
		pthread_create(&t_msg, NULL, acore_msg_thread, (void *)(uintptr_t)sid);
		pthread_create(&t_rel, NULL, acore_releaser_thread, p);
		while (!atomic_load_explicit(&p->entered, memory_order_acquire))
			usleep(50);
		fk_acore_stream_idle(s);
		int exited_now = atomic_load_explicit(&p->exited, memory_order_acquire);
		uint64_t touches = p->touches;
		free(p); /* safe iff idle waited for callback exit */
		pthread_join(t_msg, NULL);
		pthread_join(t_rel, NULL);
		CHECK(exited_now == 1 && touches == 1 && atomic_read(&aclient.ac_num) == 0,
		      "P0-4 acore_stream_idle waits for in-flight cb before kfree(prtd)");
	}

	/* Double idle keeps ac_num == 0 */
	fk_acore_stream_idle(s);
	CHECK(atomic_read(&aclient.ac_num) == 0, "acore double idle keeps ac_num=0");

	/* 2. Self-reentrant idle inside callback must not deadlock and warns once */
	fk_acore_stream_prepare(s);
	struct acore_cb_test_priv *sp = calloc(1, sizeof(*sp));
	sp->self_idle_strm = s;
	{
		unsigned long flags;
		spin_lock_irqsave(&s->strm_lock, flags);
		WRITE_ONCE(s->cb, acore_self_idle_cb);
		WRITE_ONCE(s->priv, sp);
		spin_unlock_irqrestore(&s->strm_lock, flags);
	}
	atomic_store(&g_warn_cnt, 0);
	acore_msg_thread((void *)(uintptr_t)sid);
	CHECK(atomic_load(&sp->exited) == 1 && atomic_load(&g_warn_cnt) == 1,
	      "P0-4 self-reentrant idle avoids deadlock and warns");
	free(sp);

	/* 3. Atomic-context idle while cb active warns instead of sleeping */
	fk_acore_stream_prepare(s);
	struct acore_cb_test_priv *ap = calloc(1, sizeof(*ap));
	ap->magic = 0xC0FFEE1234567890ULL;
	{
		unsigned long flags;
		spin_lock_irqsave(&s->strm_lock, flags);
		WRITE_ONCE(s->cb, acore_slow_cb);
		WRITE_ONCE(s->priv, ap);
		spin_unlock_irqrestore(&s->strm_lock, flags);
	}
	pthread_t t_msg;
	pthread_create(&t_msg, NULL, acore_msg_thread, (void *)(uintptr_t)sid);
	while (!atomic_load_explicit(&ap->entered, memory_order_acquire))
		usleep(50);
	atomic_store(&g_warn_cnt, 0);
	atomic_store(&g_sim_in_atomic, 1);
	fk_acore_stream_idle(s);
	atomic_store(&g_sim_in_atomic, 0);
	CHECK(atomic_load(&g_warn_cnt) == 1 && atomic_load(&ap->exited) == 0,
	      "P0-4 atomic-ctx idle warns without sleeping");
	atomic_store_explicit(&ap->release_go, 1, memory_order_release);
	pthread_join(t_msg, NULL);
	free(ap);

	/* 4. fk_acore_stream_free while cb active waits before freeing wrap */
	fk_acore_stream_prepare(s);
	struct acore_cb_test_priv *fp = calloc(1, sizeof(*fp));
	fp->magic = 0xC0FFEE1234567890ULL;
	{
		unsigned long flags;
		spin_lock_irqsave(&s->strm_lock, flags);
		WRITE_ONCE(s->cb, acore_slow_cb);
		WRITE_ONCE(s->priv, fp);
		spin_unlock_irqrestore(&s->strm_lock, flags);
	}
	pthread_t t_rel;
	pthread_create(&t_msg, NULL, acore_msg_thread, (void *)(uintptr_t)sid);
	pthread_create(&t_rel, NULL, acore_releaser_thread, fp);
	while (!atomic_load_explicit(&fp->entered, memory_order_acquire))
		usleep(50);
	fk_acore_stream_free(s);
	CHECK(atomic_load_explicit(&fp->exited, memory_order_acquire) == 1 && fp->touches == 1,
	      "P0-4 acore_stream_free drains in-flight cb before kfree(wrap)");
	free(fp);
	pthread_join(t_msg, NULL);
	pthread_join(t_rel, NULL);

	/* 5. fk_acore_stream_free_all drains and frees remaining streams */
	struct acore_stream *s2 = fk_acore_stream_alloc((ADSP_SCENE_PRIMARY_PLAY << 8) | 2);
	CHECK(s2 != NULL && atomic_read(&aclient.ac_num) == 1, "acore alloc s2");
	fk_acore_stream_free_all();
	CHECK(atomic_read(&aclient.ac_num) == 0 && list_empty(&aclient.ac_strm_list),
	      "P0-4 acore_stream_free_all empties list");

	/* 6. P1-E1: cb_active == 2, self_cnt == 1 -> peer exit wakes waiter (no D-state deadlock) */
	uint16_t sid_d = (ADSP_SCENE_PRIMARY_PLAY << 8) | 3;
	struct acore_stream *sd = fk_acore_stream_alloc(sid_d);
	struct fk_acore_stream_priv *wrap_d = fk_acore_wrap(sd);
	bool dual_ok = true;
	for (int iter = 0; iter < 8; iter++) {
		struct acore_dual_priv *dp = calloc(1, sizeof(*dp));
		dp->strm = sd;
		if (iter > 0)
			fk_acore_stream_prepare(sd);
		{
			unsigned long flags;
			spin_lock_irqsave(&sd->strm_lock, flags);
			WRITE_ONCE(sd->cb, acore_dual_self_idle_cb);
			WRITE_ONCE(sd->priv, dp);
			spin_unlock_irqrestore(&sd->strm_lock, flags);
		}
		atomic_store(&g_warn_cnt, 0);
		pthread_t ta, tb;
		pthread_create(&tb, NULL, acore_msg_thread, (void *)(uintptr_t)sid_d);
		pthread_create(&ta, NULL, acore_msg_thread, (void *)(uintptr_t)sid_d);
		while (!atomic_load_explicit(&dp->a_calling_idle, memory_order_acquire))
			usleep(50);
		while (!waitqueue_active(&wrap_d->cb_wq))
			usleep(50);
		if (atomic_load_explicit(&dp->a_idle_done, memory_order_acquire) != 0)
			dual_ok = false;
		atomic_store_explicit(&dp->release_b, 1, memory_order_release);
		pthread_join(tb, NULL);
		pthread_join(ta, NULL);
		if (atomic_load(&dp->a_idle_done) != 1 || atomic_load(&dp->b_exited) != 1 ||
		    atomic_load(&g_warn_cnt) != 1 || atomic_read(&aclient.ac_num) != 0)
			dual_ok = false;
		free(dp);
	}
	CHECK(dual_ok, "P1-E1 cb_active=2 self_cnt=1 peer exit 2->1 wakes waiter (8 iters)");
	fk_acore_stream_free(sd);

	/* 7a. P1-E1: self-reentrant fk_acore_stream_free defers kfree until cb exits */
	uint16_t sid_f1 = (ADSP_SCENE_PRIMARY_PLAY << 8) | 4;
	struct acore_stream *sf1 = fk_acore_stream_alloc(sid_f1);
	struct acore_defer_priv *df1 = calloc(1, sizeof(*df1));
	df1->strm = sf1;
	df1->use_free_all = false;
	{
		unsigned long flags;
		spin_lock_irqsave(&sf1->strm_lock, flags);
		WRITE_ONCE(sf1->cb, acore_self_free_cb);
		WRITE_ONCE(sf1->priv, df1);
		spin_unlock_irqrestore(&sf1->strm_lock, flags);
	}
	int kf0 = atomic_load(&g_kfree_count);
	atomic_store(&g_warn_cnt, 0);
	acore_msg_thread((void *)(uintptr_t)sid_f1);
	CHECK(atomic_load(&df1->exited) == 1 &&
	      atomic_load(&df1->kfree_after_call) == kf0 &&
	      atomic_load(&g_kfree_count) == kf0 + 1 &&
	      atomic_load(&g_warn_cnt) == 1,
	      "P1-E1 self fk_acore_stream_free defers kfree until cb_active==0");
	free(df1);

	/* 7b. P1-E1: atomic-ctx fk_acore_stream_free defers kfree until peer cb exits */
	uint16_t sid_f2 = (ADSP_SCENE_PRIMARY_PLAY << 8) | 5;
	struct acore_stream *sf2 = fk_acore_stream_alloc(sid_f2);
	struct acore_cb_test_priv *df2 = calloc(1, sizeof(*df2));
	df2->magic = 0xC0FFEE1234567890ULL;
	{
		unsigned long flags;
		spin_lock_irqsave(&sf2->strm_lock, flags);
		WRITE_ONCE(sf2->cb, acore_slow_cb);
		WRITE_ONCE(sf2->priv, df2);
		spin_unlock_irqrestore(&sf2->strm_lock, flags);
	}
	pthread_create(&t_msg, NULL, acore_msg_thread, (void *)(uintptr_t)sid_f2);
	while (!atomic_load_explicit(&df2->entered, memory_order_acquire))
		usleep(50);
	kf0 = atomic_load(&g_kfree_count);
	atomic_store(&g_warn_cnt, 0);
	atomic_store(&g_sim_in_atomic, 1);
	fk_acore_stream_free(sf2);
	atomic_store(&g_sim_in_atomic, 0);
	int kf_mid = atomic_load(&g_kfree_count);
	atomic_store_explicit(&df2->release_go, 1, memory_order_release);
	pthread_join(t_msg, NULL);
	CHECK(kf_mid == kf0 && atomic_load(&g_kfree_count) == kf0 + 1 &&
	      atomic_load(&df2->exited) == 1 && atomic_load(&g_warn_cnt) == 1,
	      "P1-E1 atomic-ctx fk_acore_stream_free defers kfree until peer cb exits");
	free(df2);

	/* 7c. P1-E1: self-reentrant fk_acore_stream_free_all defers kfree until cb exits */
	uint16_t sid_f3 = (ADSP_SCENE_PRIMARY_PLAY << 8) | 6;
	struct acore_stream *sf3 = fk_acore_stream_alloc(sid_f3);
	struct acore_defer_priv *df3 = calloc(1, sizeof(*df3));
	df3->strm = sf3;
	df3->use_free_all = true;
	{
		unsigned long flags;
		spin_lock_irqsave(&sf3->strm_lock, flags);
		WRITE_ONCE(sf3->cb, acore_self_free_cb);
		WRITE_ONCE(sf3->priv, df3);
		spin_unlock_irqrestore(&sf3->strm_lock, flags);
	}
	kf0 = atomic_load(&g_kfree_count);
	atomic_store(&g_warn_cnt, 0);
	acore_msg_thread((void *)(uintptr_t)sid_f3);
	CHECK(atomic_load(&df3->exited) == 1 &&
	      atomic_load(&df3->kfree_after_call) == kf0 &&
	      atomic_load(&g_kfree_count) == kf0 + 1 &&
	      list_empty(&aclient.ac_strm_list),
	      "P1-E1 self fk_acore_stream_free_all defers kfree until cb_active==0");
	free(df3);

	/* 7d. P1-E1-R2: cb calls free/free_all while another thread waits in idle wait_event */
	bool r2_cb_free_ok = true;
	for (int iter = 0; iter < 8; iter++) {
		uint16_t sid_r2 = (ADSP_SCENE_PRIMARY_PLAY << 8) | 10;
		struct acore_stream *sr2 = fk_acore_stream_alloc(sid_r2);
		struct fk_acore_stream_priv *wr2 = fk_acore_wrap(sr2);
		struct acore_cb_free_idle_priv *cp = calloc(1, sizeof(*cp));
		struct acore_idle_worker_arg ia = { .strm = sr2, .arm_stall = true, .done = 0 };
		unsigned long flags;

		cp->strm = sr2;
		cp->use_free_all = (iter & 1) != 0;
		spin_lock_irqsave(&sr2->strm_lock, flags);
		WRITE_ONCE(sr2->cb, acore_cb_free_with_idle_cb);
		WRITE_ONCE(sr2->priv, cp);
		spin_unlock_irqrestore(&sr2->strm_lock, flags);

		acore_watch_begin(sr2);
		acore_stall_begin(sr2);
		pthread_t t_cb, t_idle;
		pthread_create(&t_cb, NULL, acore_msg_thread, (void *)(uintptr_t)sid_r2);
		while (!atomic_load_explicit(&cp->entered, memory_order_acquire))
			usleep(50);

		pthread_create(&t_idle, NULL, acore_idle_worker_thread, &ia);
		while (!waitqueue_active(&wr2->cb_wq))
			usleep(50);

		atomic_store_explicit(&cp->do_free_go, 1, memory_order_release);
		while (!atomic_load_explicit(&cp->free_done, memory_order_acquire))
			usleep(50);
		if (atomic_load_explicit(&g_watch_kfree_hits, memory_order_acquire) != 0)
			r2_cb_free_ok = false;

		/* Callback releases cb_active -> 0 and wakes t_idle; t_idle stays stalled */
		atomic_store_explicit(&cp->exit_go, 1, memory_order_release);
		pthread_join(t_cb, NULL);
		while (!atomic_load_explicit(&g_wq_stalled, memory_order_acquire))
			usleep(50);
		if (atomic_load_explicit(&g_watch_kfree_hits, memory_order_acquire) != 0 ||
		    atomic_load_explicit(&ia.done, memory_order_acquire) != 0)
			r2_cb_free_ok = false;

		/* Resume t_idle; it must finish wait_event + reset block and free wrap once */
		atomic_store_explicit(&g_wq_release, 1, memory_order_release);
		pthread_join(t_idle, NULL);
		acore_stall_end();
		acore_watch_end();

		if (atomic_load(&g_watch_kfree_hits) != 1 ||
		    atomic_load(&g_watch_kfree_bad_state) != 0 ||
		    atomic_load(&g_watch_kfree_lock_held) != 0 ||
		    atomic_load(&ia.done) != 1 ||
		    atomic_read(&aclient.ac_num) != 0 ||
		    !list_empty(&aclient.ac_strm_list))
			r2_cb_free_ok = false;
		free(cp);
	}
	CHECK(r2_cb_free_ok,
	      "P1-E1-R2 cb free/free_all defers kfree until woken idle waiter exits (8 iters)");

	/* 7e. P1-E1-R2: normal-ctx free finishes while concurrent idle waiter is stalled post-wake */
	bool r2_norm_free_ok = true;
	for (int iter = 0; iter < 8; iter++) {
		uint16_t sid_r2 = (ADSP_SCENE_PRIMARY_PLAY << 8) | 11;
		struct acore_stream *sr2 = fk_acore_stream_alloc(sid_r2);
		struct fk_acore_stream_priv *wr2 = fk_acore_wrap(sr2);
		struct acore_cb_test_priv *cp = calloc(1, sizeof(*cp));
		struct acore_idle_worker_arg ia = { .strm = sr2, .arm_stall = true, .done = 0 };
		struct acore_free_worker_arg fa = { .strm = sr2, .use_free_all = (iter & 1) != 0 };
		unsigned long flags;

		cp->magic = 0xC0FFEE1234567890ULL;
		spin_lock_irqsave(&sr2->strm_lock, flags);
		WRITE_ONCE(sr2->cb, acore_slow_cb);
		WRITE_ONCE(sr2->priv, cp);
		spin_unlock_irqrestore(&sr2->strm_lock, flags);

		acore_watch_begin(sr2);
		acore_stall_begin(sr2);
		pthread_t t_cb, t_idle, t_free;
		pthread_create(&t_cb, NULL, acore_msg_thread, (void *)(uintptr_t)sid_r2);
		while (!atomic_load_explicit(&cp->entered, memory_order_acquire))
			usleep(50);

		pthread_create(&t_idle, NULL, acore_idle_worker_thread, &ia);
		while (waitqueue_waiters(&wr2->cb_wq) < 1)
			usleep(50);
		pthread_create(&t_free, NULL, acore_free_worker_thread, &fa);
		while (waitqueue_waiters(&wr2->cb_wq) < 2)
			usleep(50);

		atomic_store_explicit(&cp->release_go, 1, memory_order_release);
		pthread_join(t_cb, NULL);
		pthread_join(t_free, NULL);
		while (!atomic_load_explicit(&g_wq_stalled, memory_order_acquire))
			usleep(50);
		if (atomic_load_explicit(&g_watch_kfree_hits, memory_order_acquire) != 0 ||
		    atomic_load_explicit(&ia.done, memory_order_acquire) != 0)
			r2_norm_free_ok = false;

		atomic_store_explicit(&g_wq_release, 1, memory_order_release);
		pthread_join(t_idle, NULL);
		acore_stall_end();
		acore_watch_end();

		if (atomic_load(&g_watch_kfree_hits) != 1 ||
		    atomic_load(&g_watch_kfree_bad_state) != 0 ||
		    atomic_load(&g_watch_kfree_lock_held) != 0 ||
		    atomic_load(&ia.done) != 1 ||
		    atomic_read(&aclient.ac_num) != 0 ||
		    !list_empty(&aclient.ac_strm_list))
			r2_norm_free_ok = false;
		free(cp);
	}
	CHECK(r2_norm_free_ok,
	      "P1-E1-R2 normal free/free_all defers kfree until concurrent idle exits (8 iters)");

	/* 7f. P1-E1-R2: unstalled 3-way race (2 idle waiters + free) & sequential idle->free */
	bool r2_race_ok = true;
	for (int iter = 0; iter < 16; iter++) {
		uint16_t sid_r2 = (ADSP_SCENE_PRIMARY_PLAY << 8) | 12;
		struct acore_stream *sr2 = fk_acore_stream_alloc(sid_r2);
		struct fk_acore_stream_priv *wr2 = fk_acore_wrap(sr2);
		struct acore_cb_test_priv *cp = calloc(1, sizeof(*cp));
		struct acore_idle_worker_arg ia1 = { .strm = sr2, .arm_stall = false, .done = 0 };
		struct acore_idle_worker_arg ia2 = { .strm = sr2, .arm_stall = false, .done = 0 };
		struct acore_free_worker_arg fa = { .strm = sr2, .use_free_all = (iter & 1) != 0 };
		unsigned long flags;

		cp->magic = 0xC0FFEE1234567890ULL;
		spin_lock_irqsave(&sr2->strm_lock, flags);
		WRITE_ONCE(sr2->cb, acore_slow_cb);
		WRITE_ONCE(sr2->priv, cp);
		spin_unlock_irqrestore(&sr2->strm_lock, flags);

		acore_watch_begin(sr2);
		pthread_t t_cb, t_i1, t_i2, t_free;
		pthread_create(&t_cb, NULL, acore_msg_thread, (void *)(uintptr_t)sid_r2);
		while (!atomic_load_explicit(&cp->entered, memory_order_acquire))
			usleep(50);

		pthread_create(&t_i1, NULL, acore_idle_worker_thread, &ia1);
		pthread_create(&t_i2, NULL, acore_idle_worker_thread, &ia2);
		pthread_create(&t_free, NULL, acore_free_worker_thread, &fa);
		while (waitqueue_waiters(&wr2->cb_wq) < 3)
			usleep(50);

		atomic_store_explicit(&cp->release_go, 1, memory_order_release);
		pthread_join(t_cb, NULL);
		pthread_join(t_i1, NULL);
		pthread_join(t_i2, NULL);
		pthread_join(t_free, NULL);
		acore_watch_end();

		if (atomic_load(&g_watch_kfree_hits) != 1 ||
		    atomic_load(&g_watch_kfree_bad_state) != 0 ||
		    atomic_load(&g_watch_kfree_lock_held) != 0 ||
		    atomic_read(&aclient.ac_num) != 0 ||
		    !list_empty(&aclient.ac_strm_list))
			r2_race_ok = false;
		free(cp);
	}
	{
		uint16_t sid_seq = (ADSP_SCENE_PRIMARY_PLAY << 8) | 13;
		struct acore_stream *sseq = fk_acore_stream_alloc(sid_seq);
		acore_watch_begin(sseq);
		fk_acore_stream_idle(sseq);
		if (atomic_load(&g_watch_kfree_hits) != 0)
			r2_race_ok = false;
		fk_acore_stream_free(sseq);
		acore_watch_end();
		if (atomic_load(&g_watch_kfree_hits) != 1 ||
		    atomic_load(&g_watch_kfree_bad_state) != 0 ||
		    atomic_load(&g_watch_kfree_lock_held) != 0 ||
		    atomic_read(&aclient.ac_num) != 0 ||
		    !list_empty(&aclient.ac_strm_list))
			r2_race_ok = false;
	}
	CHECK(r2_race_ok,
	      "P1-E1-R2 3-way concurrent idle+free race (16 iters) and idle->free single unlocked kfree");

	/* 8. P1-E2: fk_acore_register SSR failure & fk_acore_post_ssr ac_num/cb cleanup */
	uint16_t sid_r = (ADSP_SCENE_PRIMARY_PLAY << 8) | 7;
	int dummy1 = 1, dummy2 = 2;
	atomic_store(&g_vote_reg_calls, 0);
	int rrc = fk_acore_register(sid_r, acore_slow_cb, &dummy1);
	struct acore_stream *sr = fk_acore_stream_get(sid_r);
	CHECK(rrc == EOK && sr != NULL &&
	      atomic_read(&sr->init_flag) == 1 &&
	      atomic_read(&aclient.ac_num) == 1 &&
	      sr->cb == acore_slow_cb && sr->priv == &dummy1 &&
	      atomic_load(&g_vote_reg_calls) == 1,
	      "P1-E2 fk_acore_register publishes cb/priv with init_flag=1");

	/* post_ssr clears init_flag, decrements ac_num, and clears cb/priv */
	fk_acore_post_ssr(NULL);
	CHECK(atomic_read(&sr->init_flag) == 0 &&
	      atomic_read(&aclient.ac_num) == 0 &&
	      sr->cb == NULL && sr->priv == NULL,
	      "P1-E2 fk_acore_post_ssr decrements ac_num and clears cb/priv");

	/* Subsequent idle and second post_ssr do not underflow ac_num */
	fk_acore_stream_idle(sr);
	fk_acore_post_ssr(NULL);
	CHECK(atomic_read(&aclient.ac_num) == 0,
	      "P1-E2 post_ssr + idle does not leak or underflow ac_num");

	/* SSR active: fk_acore_register fails and does NOT write cb/priv or vote */
	atomic_set(&aclient.ssr_flag, 1);
	atomic_store(&g_vote_reg_calls, 0);
	rrc = fk_acore_register(sid_r, acore_slow_cb, &dummy2);
	CHECK(rrc != EOK && atomic_read(&sr->init_flag) == 0 &&
	      sr->cb == NULL && sr->priv == NULL &&
	      atomic_read(&aclient.ac_num) == 0 &&
	      atomic_load(&g_vote_reg_calls) == 0,
	      "P1-E2 fk_acore_register during SSR fails without writing cb/priv");

	/* Idle second reset block clears any stray cb/priv when init_flag == 0 */
	{
		unsigned long flags;
		spin_lock_irqsave(&sr->strm_lock, flags);
		WRITE_ONCE(sr->cb, acore_slow_cb);
		WRITE_ONCE(sr->priv, &dummy2);
		spin_unlock_irqrestore(&sr->strm_lock, flags);
	}
	fk_acore_stream_idle(sr);
	CHECK(sr->cb == NULL && sr->priv == NULL,
	      "P1-E2 fk_acore_stream_idle second reset clears cb/priv");

	/* After SSR ends, re-register succeeds cleanly */
	atomic_set(&aclient.ssr_flag, 0);
	rrc = fk_acore_register(sid_r, acore_slow_cb, &dummy2);
	CHECK(rrc == EOK && atomic_read(&sr->init_flag) == 1 &&
	      sr->cb == acore_slow_cb && sr->priv == &dummy2 &&
	      atomic_read(&aclient.ac_num) == 1,
	      "P1-E2 fk_acore_register after SSR succeeds");
	/* Concurrent fk_acore_register vs fk_acore_stream_idle: never leave cb/priv when init_flag==0 */
	struct acore_stream *sc = sr;
	bool reg_race_ok = true;
	for (int iter = 0; iter < 64; iter++) {
		unsigned long flags;
		if (iter & 1)
			atomic_set(&aclient.ssr_flag, 1);
		else
			atomic_set(&aclient.ssr_flag, 0);
		(void)fk_acore_register(sid_r, acore_slow_cb, &dummy1);
		fk_acore_stream_idle(sc);
		spin_lock_irqsave(&sc->strm_lock, flags);
		if (atomic_read(&sc->init_flag) == 0 &&
		    (READ_ONCE(sc->cb) != NULL || READ_ONCE(sc->priv) != NULL))
			reg_race_ok = false;
		spin_unlock_irqrestore(&sc->strm_lock, flags);
	}
	atomic_set(&aclient.ssr_flag, 0);
	CHECK(reg_race_ok && atomic_read(&aclient.ac_num) == 0,
	      "P1-E2 register/SSR/idle alternation never leaves stale cb/priv or ac_num leak");

	/* Multi-threaded concurrent fk_acore_register/idle vs ssr_flag + fk_acore_post_ssr */
	atomic_store_explicit(&g_ssr_race_stop, 0, memory_order_release);
	bool mt_ssr_ok = true;
	pthread_t t_ssr;
	pthread_create(&t_ssr, NULL, acore_ssr_toggle_thread, NULL);
	for (int iter = 0; iter < 200; iter++) {
		unsigned long flags;
		int rc_mt = fk_acore_register(sid_r, acore_noop_cb, &dummy1);
		if (rc_mt != EOK) {
			spin_lock_irqsave(&sr->strm_lock, flags);
			if (atomic_read(&sr->init_flag) != 0 ||
			    READ_ONCE(sr->cb) != NULL || READ_ONCE(sr->priv) != NULL)
				mt_ssr_ok = false;
			spin_unlock_irqrestore(&sr->strm_lock, flags);
		}
		fk_acore_stream_idle(sr);
		spin_lock_irqsave(&sr->strm_lock, flags);
		if (atomic_read(&sr->init_flag) == 0 &&
		    (READ_ONCE(sr->cb) != NULL || READ_ONCE(sr->priv) != NULL))
			mt_ssr_ok = false;
		spin_unlock_irqrestore(&sr->strm_lock, flags);
	}
	atomic_store_explicit(&g_ssr_race_stop, 1, memory_order_release);
	pthread_join(t_ssr, NULL);
	atomic_set(&aclient.ssr_flag, 0);
	fk_acore_stream_idle(sr);
	CHECK(mt_ssr_ok && atomic_read(&aclient.ac_num) == 0 &&
	      sr->cb == NULL && sr->priv == NULL,
	      "P1-E2 MT register/idle vs post_ssr keeps ac_num=0 and cb/priv=NULL on fail");

	fk_acore_stream_free_all();
	CHECK(atomic_read(&aclient.ac_num) == 0 && list_empty(&aclient.ac_strm_list),
	      "P1-E2 final cleanup ac_num=0");
	mutex_destroy(&aclient.list_lock);
}

int main(void)
{
	test_event_handler();
	test_mbx_get();
	test_acore_cb_drain();
	printf("TEST_FIX_R8_R5_AUDIO_ASOC pass=%d fail=%d\n", g_pass, g_fail);
	return g_fail ? TEST_FAIL_EXIT : 0;
}
