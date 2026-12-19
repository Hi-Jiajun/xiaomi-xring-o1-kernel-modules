// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode concurrency & regression suite for xring_venc.ko:
 *   - P0-6: dma_buf_vunmap_unlocked strictly after dev_remove_job (and outside
 *     work_sem/spinlocks), single-unmap under concurrent RELEASE/close/ISR,
 *     tail-JMP deferred delink + second-job reap, link_and_run error unwind.
 *   - P0-7: per-slot atomic state machine (cross-fd ABA, RELEASE vs LINK_RUN
 *     deterministic & stress, linked down_killable wakeup ABA, failed
 *     vcmd_abort keeping linked node intact).
 *   - P2: concurrent po->abi_mode cmpxchg latch after reserve_cmdbuf success.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define _XRING_K5_STANDALONE_TYPES_
#include "xring_k5_logic.h"

#define TEST_FAIL_EXIT_CODE 42

typedef uint64_t addr_t;
#define __user
#define __iomem
#define __maybe_unused __attribute__((unused))
#define ERESTARTSYS 512

#define READ_ONCE(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define WRITE_ONCE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)
#define cmpxchg(ptr, oldv, newv) ({ \
	__typeof__(*(ptr)) __old = (oldv); \
	__atomic_compare_exchange_n((ptr), &__old, (newv), false, \
				    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
	__old; \
})

static _Atomic int g_failures = 0;
#define EXPECT_TRUE(tag, cond, fmt, ...) do { \
	if (!(cond)) { \
		fprintf(stderr, "[FAIL] %s: " fmt "\n", (tag), ##__VA_ARGS__); \
		atomic_fetch_add(&g_failures, 1); \
	} \
} while (0)

static int count_open_fds(void)
{
	DIR *d = opendir("/proc/self/fd");
	struct dirent *de;
	int cnt = 0;

	if (!d)
		return -1;
	while ((de = readdir(d)) != NULL)
		if (de->d_name[0] != '.')
			cnt++;
	closedir(d);
	return cnt;
}

static __thread int tls_spin_depth = 0;
static __thread int tls_work_sem_depth = 0;
static _Atomic uint64_t g_seq = 0;
static inline uint64_t next_seq(void)
{
	return atomic_fetch_add_explicit(&g_seq, 1, memory_order_seq_cst) + 1;
}

typedef struct {
	pthread_mutex_t m;
	bool is_po_spinlock;
	bool is_job_lock;
} spinlock_t;

static pthread_mutex_t g_hook_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_hook_cv = PTHREAD_COND_INITIALIZER;
static _Atomic int g_po_job_lock_hook_enable = 0;
static _Atomic int g_po_job_lock_hook_entered = 0;
static _Atomic int g_po_job_lock_hook_release = 0;
static _Atomic int g_isr_in_po_lock = 0;
static _Atomic int g_po_spinlock_contend = 0;
static _Atomic uint64_t g_seq_isr_po_unlock = 0;
static _Atomic uintptr_t g_watched_po = 0;
static _Atomic uint64_t g_seq_watched_po_free = 0;
static _Atomic int g_po_freed_while_isr_in_lock = 0;

static inline void spin_lock_init(spinlock_t *l)
{
	pthread_mutex_init(&l->m, NULL);
	l->is_po_spinlock = false;
	l->is_job_lock = false;
}
static inline void spin_lock(spinlock_t *l)
{
	if (l->is_job_lock && atomic_load(&g_po_job_lock_hook_enable)) {
		pthread_mutex_lock(&g_hook_m);
		atomic_store(&g_po_job_lock_hook_entered, 1);
		pthread_cond_broadcast(&g_hook_cv);
		while (!atomic_load(&g_po_job_lock_hook_release))
			pthread_cond_wait(&g_hook_cv, &g_hook_m);
		pthread_mutex_unlock(&g_hook_m);
	}
	pthread_mutex_lock(&l->m);
	tls_spin_depth++;
}
static inline void spin_unlock(spinlock_t *l)
{
	tls_spin_depth--;
	pthread_mutex_unlock(&l->m);
}
static inline void _spin_lock_irqsave_impl(spinlock_t *l)
{
	if (l->is_po_spinlock && atomic_load(&g_isr_in_po_lock) > 0)
		atomic_fetch_add(&g_po_spinlock_contend, 1);
	pthread_mutex_lock(&l->m);
	tls_spin_depth++;
}
static inline void _spin_unlock_irqrestore_impl(spinlock_t *l)
{
	tls_spin_depth--;
	if (l->is_po_spinlock && atomic_load(&g_isr_in_po_lock) > 0) {
		atomic_store(&g_seq_isr_po_unlock, next_seq());
		atomic_fetch_sub(&g_isr_in_po_lock, 1);
	}
	pthread_mutex_unlock(&l->m);
}
#define spin_lock_irqsave(l, f) do { (void)(f); _spin_lock_irqsave_impl(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); _spin_unlock_irqrestore_impl(l); } while (0)

struct list_head {
	struct list_head *next, *prev;
};

struct semaphore {
	struct list_head wait_list;
	pthread_mutex_t m;
	pthread_cond_t cv;
	int count;
	bool is_work_sem;
};

static _Atomic int g_work_sem_hook_tid = -1;
static _Atomic int g_work_sem_hook_skip = 0;
static __thread int tls_tid = 0;
static _Atomic int g_down_hook_entered = 0;
static _Atomic int g_down_hook_release = 0;
static _Atomic uint64_t g_seq_work_sem_up = 0;
static _Atomic int g_work_sem_up_cnt = 0;
static _Atomic int g_fail_next_work_down = 0;
static _Atomic int g_fail_work_down_skip = 0;
static _Atomic int g_fail_next_free_down = 0;

static void sema_init(struct semaphore *s, int val)
{
	s->wait_list.prev = &s->wait_list;
	s->wait_list.next = &s->wait_list;
	pthread_mutex_init(&s->m, NULL);
	pthread_cond_init(&s->cv, NULL);
	s->count = val;
	s->is_work_sem = false;
}

static void down(struct semaphore *s)
{
	pthread_mutex_lock(&s->m);
	while (s->count <= 0)
		pthread_cond_wait(&s->cv, &s->m);
	s->count--;
	pthread_mutex_unlock(&s->m);
	if (s->is_work_sem)
		tls_work_sem_depth++;
}

static int down_killable(struct semaphore *s)
{
	if (!s->is_work_sem && atomic_exchange(&g_fail_next_free_down, 0))
		return -EINTR;
	if (s->is_work_sem) {
		int htid = atomic_load(&g_work_sem_hook_tid);
		if (htid >= 0 && htid == tls_tid) {
			int sk = atomic_load(&g_work_sem_hook_skip);
			if (sk > 0) {
				atomic_fetch_sub(&g_work_sem_hook_skip, 1);
			} else {
				pthread_mutex_lock(&g_hook_m);
				atomic_store(&g_down_hook_entered, 1);
				pthread_cond_broadcast(&g_hook_cv);
				while (!atomic_load(&g_down_hook_release))
					pthread_cond_wait(&g_hook_cv, &g_hook_m);
				pthread_mutex_unlock(&g_hook_m);
			}
		}
		if (atomic_load(&g_fail_next_work_down)) {
			int fsk = atomic_load(&g_fail_work_down_skip);
			if (fsk > 0) {
				atomic_fetch_sub(&g_fail_work_down_skip, 1);
			} else if (atomic_exchange(&g_fail_next_work_down, 0)) {
				return -EINTR;
			}
		}
	}
	down(s);
	return 0;
}

static void up(struct semaphore *s)
{
	if (s->is_work_sem) {
		atomic_store(&g_seq_work_sem_up, next_seq());
		atomic_fetch_add(&g_work_sem_up_cnt, 1);
		tls_work_sem_depth--;
	}
	pthread_mutex_lock(&s->m);
	s->count++;
	pthread_cond_signal(&s->cv);
	pthread_mutex_unlock(&s->m);
}

typedef struct { int dummy; } wait_queue_head_t;
static inline void wake_up_interruptible_all(wait_queue_head_t *q) { (void)q; }
#define wait_event_interruptible(q, cond) ((void)(q), (void)(cond), 0)

#define LOGLVL_ERROR 0
#define LOGLVL_WARNING 1
#define LOGLVL_INFO 2
#define LOGLVL_DEBUG 3
#define LOGLVL_VERBOSE 4
#define vcmd_klog(lvl, fmt, ...) ((void)(lvl))
#define venc_klog(lvl, fmt, ...) ((void)(lvl))
#define PDEBUG(fmt, ...) ((void)0)
#define trace_link_and_run_cmdbuf(msg, id) ((void)(msg), (void)(id))
#define vcmd_wfd_trace(fmt, ...) ((void)0)

#define SLOT_NUM_CMDBUF 8
#define SLOT_SIZE_CMDBUF (512 * 4)
#define SLOT_SIZE_CMDBUF_MIN 32
#define SLOT_SIZE_STATUSBUF 128
#define CMDBUF_OFF(i) ((i) * SLOT_SIZE_CMDBUF)
#define CMDBUF_OFF_32(i) ((i) * (SLOT_SIZE_CMDBUF / 4))
#define STATUSBUF_OFF(i) ((i) * SLOT_SIZE_STATUSBUF)
#define STATUSBUF_OFF_32(i) ((i) * (SLOT_SIZE_STATUSBUF / 4))
#define CMDBUF_ID_CHECK(id) (((u32)(id) >= SLOT_NUM_CMDBUF) ? -1 : 0)
#define MAX_VCMD_TYPE 3
#define VCMD_TYPE_ENCODER 0
#define CMDBUF_PRIORITY_NORMAL 0
#define CMDBUF_PRIORITY_HIGH 1
#define CMDBUF_EXE_STATUS_OK 0
#define PROCESS_MAX_WORKLOAD (1ULL << 40)
#define HW_ID_1_0_C 0x43421001U
#define HW_ID_1_5_0 0x43421500U
#define HW_ID_1_5_5 0x43421505U
#define REG_ID_CMDBUF_EXE_ID 26
#define REG_ID2_CMDBUF_EXE_ID 27
#define HWIF_VCMD_CMDBUF_EXE_ADDR 1
#define HWIF_VCMD_RDY_CMDBUF_COUNT 2
#define OPCODE_MASK (0x1fU << 27)
#define OPCODE_JMP (0x19U << 27)
#define JMP_RDY(a) (((a) & 1U) << 26)
#define JMP_G_RDY(a) (((a) >> 26) & 1U)
#define JMP_IE(a) (((a) & 1U) << 25)
#define JMP_G_IE(a) (((a) >> 25) & 1U)
#define JMP_NEXT_LEN(a) ((a) & 0xFFFFU)
#define CMD_SET_ADDR(cmd, ba) do { \
	(cmd)->lsb = (u32)(ba); \
	(cmd)->msb = (sizeof(addr_t) == 4) ? 0 : ((u32)((u64)(ba) >> 32)); \
} while (0)
#define MAX_SLICE_NUM 4
#define SEND_SLICE_FRAME_READY 1
#define SEND_SLICE_READY 0
#define SUB_MOD_MAIN 1
#define VCMD_OS4_FLAG_PRIORITY (1U << 0)
#define VCMD_OS4_FLAG_HAS_END_CMD (1U << 1)
#define HANTRO_IOCH_RESERVE_CMDBUF 0xc0086b1dU

enum {
	VCMD_STATE_POWER_OFF = 0,
	VCMD_STATE_POWER_ON = 1,
	VCMD_STATE_IDLE = 2,
	VCMD_STATE_WORKING = 3,
};

struct cmd_jmp_t { u32 opcode; u32 lsb; u32 msb; u32 id; };

struct dma_buf {
	size_t size;
	_Atomic int map_cnt;
	_Atomic int unmap_cnt;
	_Atomic uint64_t last_unmap_seq;
};

struct iosys_map {
	void *vaddr;
};

struct venc_sizetbl_unmap {
	struct dma_buf *dma_buf;
	struct iosys_map map;
};

typedef struct bi_list_node {
	void *data;
	struct bi_list_node *next;
	struct bi_list_node *prev;
} bi_list_node;

typedef struct bi_list {
	bi_list_node *head;
	bi_list_node *tail;
} bi_list;

struct si_linked_node {
	void *data;
	struct si_linked_node *next;
};

struct si_linked_list {
	spinlock_t spinlock;
	struct si_linked_node *head;
	struct si_linked_node *tail;
	struct si_linked_node nodes[SLOT_NUM_CMDBUF];
};

struct noncache_mem {
	u32 *va;
	addr_t pa;
	size_t mmu_ba;
};

#include "venc_uapi_extracted.inc"
#include "venc_enum_extracted.inc"

struct inode { int dummy; };
struct file { void *private_data; };
struct device { void *drvdata; };
struct hantroenc_dev { int dummy; };
struct vcmd_priv_ctx {
	void *vcmd_mgr;
	void *po;
	bool power_acquired;
	bool venc_subsys_acquired;
};
#define _GET_PO(filp) ((struct proc_obj *)((struct vcmd_priv_ctx *)(filp)->private_data)->po)

struct proc_obj {
	u64 total_workload;
	spinlock_t spinlock;
	spinlock_t job_lock;
	wait_queue_head_t resource_waitq;
	wait_queue_head_t job_waitq;
	bi_list job_done_list;
	u32 in_wait;
	struct file *filp;
	u32 module_type;
	u8 abi_mode;
};

struct slice_buf_info {
	unsigned long iova;
	unsigned long offset;
	struct dma_buf *dma_buf;
	struct iosys_map map;
	u32 *va;
};

struct cmdbuf_obj {
	u32 module_type;
	u32 priority;
	u32 workload;
	u64 interrupt_ctrl;
	u32 cmdbuf_size;
	u32 *cmd_va;
	addr_t cmd_pa;
	size_t mmu_cmd_ba;
	u32 status_size;
	u32 *status_va;
	addr_t status_pa;
	size_t mmu_status_ba;
	u32 executing_status;
	u16 core_id;
	u16 cmdbuf_id;
	u8 is_occupied;
	u8 cmdbuf_run_done;
	u8 slice_run_done;
	u8 cmdbuf_linked;
	u8 cmdbuf_need_remove;
	u8 has_jmp_cmd;
	u8 jmp_ie;
	u8 frame_error;
	u8 ufbc_decoder_err;
	u8 segment_polling_timeout;
	u32 core_mask;
	u64 clk_rate;
	u64 timestamp;
	struct file *filp;
	struct proc_obj *po;
	spinlock_t slot_lock;
	u64 slot_gen;
	u8 slot_state;
	struct {
		u32 slice_mode;
		u32 slice_num;
		u32 slice_rdy_num;
		u32 slice_send_num;
		u32 frame_rdy;
		size_t slice_out_size;
		u32 slice_size[MAX_SLICE_NUM];
		struct slice_buf_info out_buf;
		struct slice_buf_info sizeTbl_buf;
	} slice_info;
};

struct vcmd_subsys_info {
	volatile u8 *hwregs[4];
};

struct hantrovcmd_dev {
	u32 core_id;
	u32 id_in_type;
	u32 hw_version_id;
	u32 total_workload;
	u32 abort_mode;
	u32 sw_cmdbuf_rdy_num;
	u32 state;
	u32 reset_count;
	u32 wdt_trigger_count;
	addr_t pa_trans_offset;
	u8 mmu_enable;
	u8 ufbc_decoder_err;
	u8 segment_polling_timeout;
	u8 slice_to_send;
	int send_slice_info_queue;
	volatile u8 *hwregs;
	u32 reg_mirror[64];
	u32 *reg_mem_va;
	struct vcmd_subsys_info *subsys_info;
	spinlock_t *spinlock;
	spinlock_t *po_spinlock;
	struct semaphore work_sem;
	bi_list work_list;
};

struct vcmd_module_mgr {
	u32 num;
	struct hantrovcmd_dev *dev[2];
	struct semaphore sem;
};

typedef struct {
	int subsys_num;
	struct noncache_mem mem_vcmd;
	struct noncache_mem mem_status;
	struct si_linked_list free_obj_list;
	struct semaphore free_obj_sema;
	struct vcmd_module_mgr module_mgr[MAX_VCMD_TYPE];
	struct cmdbuf_obj objs[SLOT_NUM_CMDBUF];
	bi_list_node nodes[SLOT_NUM_CMDBUF];
	bi_list_node po_jobs[SLOT_NUM_CMDBUF];
	struct hantrovcmd_dev *dev_ctx;
} vcmd_mgr_t;

static struct device *platform_dev = NULL;
static inline void *dev_get_drvdata(struct device *d) { return d ? d->drvdata : NULL; }
static inline void *vmalloc(size_t sz) { return calloc(1, sz); }
static inline void vfree(void *p)
{
	if (p && (uintptr_t)p == atomic_load(&g_watched_po)) {
		if (atomic_load(&g_isr_in_po_lock) > 0)
			atomic_store(&g_po_freed_while_isr_in_lock, 1);
		atomic_store(&g_seq_watched_po_free, next_seq());
		atomic_store(&g_watched_po, 0);
	}
	free(p);
}
static inline void hantrovcmd_power_put_flags(struct hantroenc_dev *e, bool a, bool b)
{
	(void)e; (void)a; (void)b;
}

static _Atomic int g_vmap_in_lock_errs = 0;
static _Atomic int g_vmap_in_worksem_errs = 0;
static _Atomic int g_vunmap_in_lock_errs = 0;
static _Atomic int g_vunmap_in_worksem_errs = 0;
static _Atomic int g_vunmap_double_errs = 0;
static _Atomic int g_vunmap_total = 0;
static _Atomic int g_abort_in_lock_errs = 0;
static _Atomic int g_start_no_spin_errs = 0;
static _Atomic int g_abort_cnt = 0;
static _Atomic uint64_t g_seq_last_delink = 0;
static _Atomic uint64_t g_seq_last_vunmap = 0;
static _Atomic int g_abort_fail = 0;
static _Atomic u32 g_abort_target_id = 0;
static _Atomic int g_abort_bad_id = 0;
static _Atomic int g_abort_hook_enable = 0;
static _Atomic int g_abort_hook_entered = 0;
static _Atomic int g_abort_hook_release = 0;
static _Atomic int g_post_link_hook_enable = 0;
static _Atomic int g_post_link_hook_entered = 0;
static _Atomic int g_post_link_hook_release = 0;
static _Atomic int g_select_hook_enable = 0;
static _Atomic int g_select_hook_entered = 0;
static _Atomic int g_select_hook_release = 0;
static _Atomic int g_vcmd_start_cnt = 0;
static _Atomic u32 g_last_hw_rdy_count = 0;
static _Atomic int g_kfifo_cnt = 0;
static pthread_mutex_t g_kfifo_m = PTHREAD_MUTEX_INITIALIZER;
static struct dma_buf g_dummy_out_db = { .size = 4096 };
static struct dma_buf *g_next_tbl_db = NULL;
static pthread_mutex_t g_tbl_m = PTHREAD_MUTEX_INITIALIZER;

static int get_dma_buf_by_iova(unsigned long iova, unsigned long *off, struct dma_buf **db)
{
	*off = 0;
	if (iova == 0x1000UL) {
		*db = &g_dummy_out_db;
		return 0;
	}
	if (iova == 0x2000UL) {
		pthread_mutex_lock(&g_tbl_m);
		*db = g_next_tbl_db;
		pthread_mutex_unlock(&g_tbl_m);
		return *db ? 0 : -ENOENT;
	}
	return -ENOENT;
}

static int dma_buf_vmap_unlocked(struct dma_buf *db, struct iosys_map *map)
{
	if (tls_spin_depth != 0)
		atomic_fetch_add(&g_vmap_in_lock_errs, 1);
	if (tls_work_sem_depth != 0)
		atomic_fetch_add(&g_vmap_in_worksem_errs, 1);
	u32 *mem = calloc(MAX_SLICE_NUM, sizeof(u32));
	if (!mem)
		return -ENOMEM;
	for (int i = 0; i < MAX_SLICE_NUM; i++)
		mem[i] = 0x11110000U + (u32)i;
	map->vaddr = mem;
	atomic_fetch_add(&db->map_cnt, 1);
	return 0;
}

static void dma_buf_vunmap_unlocked(struct dma_buf *db, struct iosys_map *map)
{
	if (tls_spin_depth != 0)
		atomic_fetch_add(&g_vunmap_in_lock_errs, 1);
	if (tls_work_sem_depth != 0)
		atomic_fetch_add(&g_vunmap_in_worksem_errs, 1);
	uint64_t s = next_seq();
	atomic_store(&g_seq_last_vunmap, s);
	atomic_store(&db->last_unmap_seq, s);
	int prev = atomic_fetch_add(&db->unmap_cnt, 1);
	atomic_fetch_add(&g_vunmap_total, 1);
	if (prev != 0) {
		atomic_fetch_add(&g_vunmap_double_errs, 1);
		return;
	}
	free(map->vaddr);
}

static void _set_cmds(struct hantrovcmd_dev *d, struct cmdbuf_obj *o) { (void)d; (void)o; }
static void _update_jmp_ie(struct hantrovcmd_dev *d, struct cmdbuf_obj *o) { (void)d; (void)o; }
static void real_dev_link_cmdbuf(struct hantrovcmd_dev *d, bi_list_node *p, bi_list_node *n);
static void dev_link_cmdbuf_dispatch(struct hantrovcmd_dev *d, bi_list_node *p, bi_list_node *n)
{
	real_dev_link_cmdbuf(d, p, n);
	atomic_store(&g_seq_last_delink, next_seq());
	if (n != NULL && atomic_load(&g_post_link_hook_enable)) {
		pthread_mutex_lock(&g_hook_m);
		atomic_store(&g_post_link_hook_entered, 1);
		pthread_cond_broadcast(&g_hook_cv);
		while (!atomic_load(&g_post_link_hook_release))
			pthread_cond_wait(&g_hook_cv, &g_hook_m);
		pthread_mutex_unlock(&g_hook_m);
	}
}
static int is_supported_core(u32 mask, u32 id)
{
	if (atomic_load(&g_select_hook_enable)) {
		pthread_mutex_lock(&g_hook_m);
		atomic_store(&g_select_hook_entered, 1);
		pthread_cond_broadcast(&g_hook_cv);
		while (!atomic_load(&g_select_hook_release))
			pthread_cond_wait(&g_hook_cv, &g_hook_m);
		pthread_mutex_unlock(&g_hook_m);
	}
	return (mask & (1U << id)) != 0;
}
static addr_t VCMDGetAddrRegisterValue(const void *r, u32 *m, u32 f) { (void)r; (void)m; (void)f; return 0; }
static bi_list_node *get_cmdbuf_node_by_addr(vcmd_mgr_t *m, struct hantrovcmd_dev *d, addr_t a)
{
	(void)m; (void)d; (void)a; return NULL;
}
static u32 calc_workload_after_node(bi_list_node *n) { (void)n; return 1; }
static int vcmd_abort(vcmd_mgr_t *m, struct hantrovcmd_dev *d, u32 *id)
{
	unsigned long f = 0;
	(void)m;
	if (tls_work_sem_depth != 0 || tls_spin_depth != 0)
		atomic_fetch_add(&g_abort_in_lock_errs, 1);
	atomic_fetch_add(&g_abort_cnt, 1);
	if (id)
		*id = atomic_load(&g_abort_bad_id) ? 0xFFFFU : atomic_load(&g_abort_target_id);
	if (!atomic_load(&g_abort_fail)) {
		spin_lock_irqsave(d->spinlock, f);
		if (d->state != VCMD_STATE_POWER_OFF)
			d->state = VCMD_STATE_IDLE;
		spin_unlock_irqrestore(d->spinlock, f);
	}
	if (atomic_load(&g_abort_hook_enable)) {
		pthread_mutex_lock(&g_hook_m);
		atomic_store(&g_abort_hook_entered, 1);
		pthread_cond_broadcast(&g_hook_cv);
		while (!atomic_load(&g_abort_hook_release))
			pthread_cond_wait(&g_hook_cv, &g_hook_m);
		pthread_mutex_unlock(&g_hook_m);
	}
	if (atomic_load(&g_abort_fail))
		return -ERESTARTSYS;
	return 0;
}
static struct cmd_jmp_t *_get_jmp_cmd(struct cmdbuf_obj *o)
{
	return (struct cmd_jmp_t *)((u8 *)o->cmd_va + o->cmdbuf_size - sizeof(struct cmd_jmp_t));
}
static u32 dev_get_job_num(struct hantrovcmd_dev *dev);
static void vcmd_start(struct hantrovcmd_dev *d)
{
	if (tls_spin_depth < 1)
		atomic_fetch_add(&g_start_no_spin_errs, 1);
	if (d->state == VCMD_STATE_POWER_OFF || d->state == VCMD_STATE_WORKING)
		return;
	d->sw_cmdbuf_rdy_num = dev_get_job_num(d);
	if (d->sw_cmdbuf_rdy_num == 0)
		return;
	atomic_store(&g_last_hw_rdy_count, d->sw_cmdbuf_rdy_num);
	d->state = VCMD_STATE_WORKING;
	atomic_fetch_add(&g_vcmd_start_cnt, 1);
}
static void vcmd_start2(struct hantrovcmd_dev *d, int f)
{
	unsigned long fl = 0;
	(void)f;
	spin_lock_irqsave(d->spinlock, fl);
	if (d->state == VCMD_STATE_WORKING)
		d->state = VCMD_STATE_IDLE;
	vcmd_start(d);
	spin_unlock_irqrestore(d->spinlock, fl);
}
static void vcmd_write_register_value(const void *r, u32 *m, u32 f, u32 v)
{
	(void)r; (void)m;
	if (f == HWIF_VCMD_RDY_CMDBUF_COUNT)
		atomic_store(&g_last_hw_rdy_count, v);
}
static u32 ioread32(const void __iomem *p)
{
	(void)p;
	return (2U << 17);
}
static void kfifo_in(int *q, const void *b, size_t n)
{
	(void)q; (void)b; (void)n;
	pthread_mutex_lock(&g_kfifo_m);
	atomic_fetch_add(&g_kfifo_cnt, 1);
	pthread_mutex_unlock(&g_kfifo_m);
}
static void _vcmd_kthread_wakeup(vcmd_mgr_t *m) { (void)m; }
static unsigned long copy_from_user(void *to, const void __user *from, unsigned long n)
{
	memcpy(to, from, n);
	return 0;
}
static unsigned long copy_to_user(void __user *to, const void *from, unsigned long n)
{
	memcpy(to, from, n);
	return 0;
}
static int hantrovcmd_ctx_power_get(struct vcmd_priv_ctx *ctx) { (void)ctx; return 0; }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wpointer-sign"
#include "venc_conc_extracted.inc"
#pragma GCC diagnostic pop

static long dispatch_venc_reserve(vcmd_mgr_t *vcmd_mgr, struct vcmd_priv_ctx *ctx,
				  struct file *filp, unsigned long arg)
{
	int tmp = 0;
	unsigned int cmd = HANTRO_IOCH_RESERVE_CMDBUF;
	switch (cmd) {
#include "venc_reserve_case_extracted.inc"
	default:
		return -ENOTTY;
	}
	return 0;
}

struct env {
	vcmd_mgr_t mgr;
	struct hantrovcmd_dev dev;
	struct vcmd_subsys_info sinfo;
	spinlock_t dev_sl;
	spinlock_t po_sl;
	u8 hwregs[256];
	u8 main_regs[256];
	u32 reg_mem[64];
	u32 cmd_mem[SLOT_NUM_CMDBUF * (SLOT_SIZE_CMDBUF / 4)];
	u32 stat_mem[SLOT_NUM_CMDBUF * (SLOT_SIZE_STATUSBUF / 4)];
};

static void env_init(struct env *e)
{
	memset(e, 0, sizeof(*e));
	spin_lock_init(&e->dev_sl);
	spin_lock_init(&e->po_sl);
	e->po_sl.is_po_spinlock = true;
	sema_init(&e->dev.work_sem, 1);
	e->dev.work_sem.is_work_sem = true;
	init_bi_list(&e->dev.work_list);
	e->dev.core_id = 0;
	e->dev.id_in_type = 0;
	e->dev.hw_version_id = HW_ID_1_5_0;
	e->dev.state = VCMD_STATE_IDLE;
	e->dev.hwregs = e->hwregs;
	e->dev.reg_mem_va = e->reg_mem;
	e->dev.spinlock = &e->dev_sl;
	e->dev.po_spinlock = &e->po_sl;
	e->sinfo.hwregs[SUB_MOD_MAIN] = e->main_regs;
	e->dev.subsys_info = &e->sinfo;

	e->mgr.subsys_num = 1;
	e->mgr.dev_ctx = &e->dev;
	e->mgr.mem_vcmd.va = e->cmd_mem;
	e->mgr.mem_vcmd.pa = 0x100000;
	e->mgr.mem_status.va = e->stat_mem;
	e->mgr.mem_status.pa = 0x200000;
	for (int i = 0; i < MAX_VCMD_TYPE; i++)
		sema_init(&e->mgr.module_mgr[i].sem, 1);
	e->mgr.module_mgr[0].num = 1;
	e->mgr.module_mgr[0].dev[0] = &e->dev;

	vcmd_init_objs(&e->mgr);
	vcmd_init_nodes(&e->mgr);
	vcmd_init_free_obj_list(&e->mgr);
	platform_dev = NULL;

	atomic_store(&g_vmap_in_lock_errs, 0);
	atomic_store(&g_vmap_in_worksem_errs, 0);
	atomic_store(&g_vunmap_in_lock_errs, 0);
	atomic_store(&g_vunmap_in_worksem_errs, 0);
	atomic_store(&g_vunmap_double_errs, 0);
	atomic_store(&g_vunmap_total, 0);
	atomic_store(&g_abort_in_lock_errs, 0);
	atomic_store(&g_start_no_spin_errs, 0);
	atomic_store(&g_abort_cnt, 0);
	atomic_store(&g_seq_last_delink, 0);
	atomic_store(&g_seq_last_vunmap, 0);
	atomic_store(&g_seq_work_sem_up, 0);
	atomic_store(&g_work_sem_up_cnt, 0);
	atomic_store(&g_abort_fail, 0);
	atomic_store(&g_abort_target_id, 0);
	atomic_store(&g_abort_bad_id, 0);
	atomic_store(&g_abort_hook_enable, 0);
	atomic_store(&g_abort_hook_entered, 0);
	atomic_store(&g_abort_hook_release, 0);
	atomic_store(&g_post_link_hook_enable, 0);
	atomic_store(&g_post_link_hook_entered, 0);
	atomic_store(&g_post_link_hook_release, 0);
	atomic_store(&g_work_sem_hook_tid, -1);
	atomic_store(&g_work_sem_hook_skip, 0);
	atomic_store(&g_down_hook_entered, 0);
	atomic_store(&g_down_hook_release, 0);
	atomic_store(&g_select_hook_enable, 0);
	atomic_store(&g_select_hook_entered, 0);
	atomic_store(&g_select_hook_release, 0);
	atomic_store(&g_po_job_lock_hook_enable, 0);
	atomic_store(&g_po_job_lock_hook_entered, 0);
	atomic_store(&g_po_job_lock_hook_release, 0);
	atomic_store(&g_isr_in_po_lock, 0);
	atomic_store(&g_po_spinlock_contend, 0);
	atomic_store(&g_seq_isr_po_unlock, 0);
	atomic_store(&g_watched_po, 0);
	atomic_store(&g_seq_watched_po_free, 0);
	atomic_store(&g_po_freed_while_isr_in_lock, 0);
	atomic_store(&g_vcmd_start_cnt, 0);
	atomic_store(&g_last_hw_rdy_count, 0);
	atomic_store(&g_fail_next_work_down, 0);
	atomic_store(&g_fail_work_down_skip, 0);
	atomic_store(&g_fail_next_free_down, 0);
}

static void po_init(struct proc_obj *po, struct file *f)
{
	memset(po, 0, sizeof(*po));
	spin_lock_init(&po->spinlock);
	spin_lock_init(&po->job_lock);
	init_bi_list(&po->job_done_list);
	po->filp = f;
	po->module_type = 0;
}

static struct proc_obj *po_alloc(struct file *f)
{
	struct proc_obj *po = vmalloc(sizeof(*po));
	po_init(po, f);
	return po;
}

static void reset_hooks(void)
{
	atomic_store(&g_work_sem_hook_tid, -1);
	atomic_store(&g_work_sem_hook_skip, 0);
	atomic_store(&g_down_hook_entered, 0);
	atomic_store(&g_down_hook_release, 0);
	atomic_store(&g_select_hook_enable, 0);
	atomic_store(&g_select_hook_entered, 0);
	atomic_store(&g_select_hook_release, 0);
	atomic_store(&g_post_link_hook_enable, 0);
	atomic_store(&g_post_link_hook_entered, 0);
	atomic_store(&g_post_link_hook_release, 0);
	atomic_store(&g_abort_hook_enable, 0);
	atomic_store(&g_abort_hook_entered, 0);
	atomic_store(&g_abort_hook_release, 0);
	atomic_store(&g_po_job_lock_hook_enable, 0);
	atomic_store(&g_po_job_lock_hook_entered, 0);
	atomic_store(&g_po_job_lock_hook_release, 0);
	atomic_store(&g_fail_next_work_down, 0);
	atomic_store(&g_fail_work_down_skip, 0);
	atomic_store(&g_abort_fail, 0);
	atomic_store(&g_abort_bad_id, 0);
}

static u16 helper_reserve_prio(struct env *e, struct proc_obj *po, u32 wl, u32 prio)
{
	struct exchange_parameter p = { 0 };
	p.module_type = 0;
	p.priority = prio;
	p.cmdbuf_size = 512;
	p.core_mask = 1;
	p.interrupt_ctrl = wl;
	long r = reserve_cmdbuf(&e->mgr, po, &p);
	EXPECT_TRUE("HELPER_RESERVE", r == 0, "r=%ld", r);
	return p.cmdbuf_id;
}

static void prep_cmdbuf_linear(struct cmdbuf_obj *o, u32 sz)
{
	memset(o->cmd_va, 0, sz);
	/* Linear WFD offsets: out_lsb=20, out_msb=71, tbl_lsb=22, tbl_msb=70 */
	o->cmd_va[12] = 0;
	o->cmd_va[20] = 0x1000U;
	o->cmd_va[22] = 0x2000U;
	struct cmd_jmp_t *jmp = (struct cmd_jmp_t *)((u8 *)o->cmd_va + sz - sizeof(*jmp));
	jmp->opcode = OPCODE_JMP;
}

static u16 helper_reserve(struct env *e, struct proc_obj *po, u32 wl)
{
	struct exchange_parameter p = { 0 };
	p.module_type = 0;
	p.cmdbuf_size = 512;
	p.core_mask = 1;
	p.interrupt_ctrl = wl;
	long r = reserve_cmdbuf(&e->mgr, po, &p);
	EXPECT_TRUE("HELPER_RESERVE", r == 0, "r=%ld", r);
	return p.cmdbuf_id;
}

static bool verify_work_list_and_pool(struct env *e)
{
	bool in_work[SLOT_NUM_CMDBUF] = { false };
	bool in_free[SLOT_NUM_CMDBUF] = { false };
	int wcnt = 0, fcnt = 0;
	down(&e->dev.work_sem);
	bi_list_node *prev = NULL, *n = e->dev.work_list.head;
	while (n) {
		if (++wcnt > SLOT_NUM_CMDBUF || n->prev != prev) {
			up(&e->dev.work_sem);
			return false;
		}
		struct cmdbuf_obj *o = (struct cmdbuf_obj *)n->data;
		if (o->cmdbuf_id >= SLOT_NUM_CMDBUF || in_work[o->cmdbuf_id]) {
			up(&e->dev.work_sem);
			return false;
		}
		unsigned long sf = 0;
		spin_lock_irqsave(&o->slot_lock, sf);
		u8 linked = o->cmdbuf_linked;
		spin_unlock_irqrestore(&o->slot_lock, sf);
		if (!linked) {
			up(&e->dev.work_sem);
			return false;
		}
		in_work[o->cmdbuf_id] = true;
		prev = n;
		n = n->next;
	}
	if (e->dev.work_list.tail != prev) {
		up(&e->dev.work_sem);
		return false;
	}
	up(&e->dev.work_sem);

	spin_lock(&e->mgr.free_obj_list.spinlock);
	struct si_linked_node *sn = e->mgr.free_obj_list.head;
	while (sn) {
		if (++fcnt > SLOT_NUM_CMDBUF) {
			spin_unlock(&e->mgr.free_obj_list.spinlock);
			return false;
		}
		struct cmdbuf_obj *o = (struct cmdbuf_obj *)sn->data;
		if (in_free[o->cmdbuf_id] || in_work[o->cmdbuf_id] || o->is_occupied) {
			spin_unlock(&e->mgr.free_obj_list.spinlock);
			return false;
		}
		in_free[o->cmdbuf_id] = true;
		sn = sn->next;
	}
	spin_unlock(&e->mgr.free_obj_list.spinlock);
	return true;
}

/* ---- Test 1: P0-6 concurrent RELEASE + ISR slice_size + strict ordering ---- */
struct isr_arg {
	struct env *e;
	u16 id;
	_Atomic int stop;
	_Atomic int calls;
};

static void *isr_worker(void *p)
{
	struct isr_arg *a = (struct isr_arg *)p;
	while (!atomic_load_explicit(&a->stop, memory_order_acquire)) {
		process_vce_slice_size(&a->e->mgr, &a->e->dev, &a->e->mgr.objs[a->id],
				       SEND_SLICE_READY);
		atomic_fetch_add(&a->calls, 1);
	}
	return NULL;
}

struct rel_arg {
	struct env *e;
	struct proc_obj *po;
	u16 id;
	pthread_barrier_t *bar;
	int tid;
	long ret;
};

static void *rel_worker(void *p)
{
	struct rel_arg *a = (struct rel_arg *)p;
	tls_tid = a->tid;
	if (a->bar)
		pthread_barrier_wait(a->bar);
	a->ret = release_cmdbuf(&a->e->mgr, a->po, a->id);
	return NULL;
}

static void test_p0_6_release_order_and_isr(void)
{
	struct env e;
	struct proc_obj po;
	struct file f = { 0 };
	env_init(&e);
	po_init(&po, &f);

	/* 1a. 4-thread concurrent release + 2 ISR threads over 40 rounds */
	for (int round = 0; round < 40; round++) {
		struct dma_buf db = { .size = 4096 };
		u16 id = helper_reserve(&e, &po, 100);
		prep_cmdbuf_linear(&e.mgr.objs[id], 512);
		g_next_tbl_db = &db;
		struct exchange_parameter lp = {
			.cmdbuf_id = id, .cmdbuf_size = 512, .has_end_cmd = 1,
			.slice_en = 1, .slice_num = 2,
		};
		long lr = link_and_run_cmdbuf(&e.mgr, &po, &lp);
		EXPECT_TRUE("P06_LINK_OK", lr == 0 && atomic_load(&db.map_cnt) == 1, "lr=%ld", lr);
		/* Keep device IDLE on even rounds, WORKING with has_end_cmd=1 on odd rounds */
		unsigned long fl = 0;
		spin_lock_irqsave(&e.dev_sl, fl);
		e.dev.state = (round & 1) ? VCMD_STATE_WORKING : VCMD_STATE_IDLE;
		spin_unlock_irqrestore(&e.dev_sl, fl);

		struct isr_arg ia = { .e = &e, .id = id, .stop = 0, .calls = 0 };
		pthread_t isr_th[2], rel_th[4];
		pthread_barrier_t bar;
		pthread_barrier_init(&bar, NULL, 4);
		for (int i = 0; i < 2; i++)
			pthread_create(&isr_th[i], NULL, isr_worker, &ia);
		struct rel_arg ra[4];
		for (int i = 0; i < 4; i++) {
			ra[i] = (struct rel_arg){ .e = &e, .po = &po, .id = id, .bar = &bar, .tid = i + 10 };
			pthread_create(&rel_th[i], NULL, rel_worker, &ra[i]);
		}
		for (int i = 0; i < 4; i++)
			pthread_join(rel_th[i], NULL);
		atomic_store(&ia.stop, 1);
		for (int i = 0; i < 2; i++)
			pthread_join(isr_th[i], NULL);
		pthread_barrier_destroy(&bar);

		int ok_cnt = 0;
		for (int i = 0; i < 4; i++)
			if (ra[i].ret == 0)
				ok_cnt++;
		uint64_t sd = atomic_load(&g_seq_last_delink);
		uint64_t su = atomic_load(&g_seq_work_sem_up);
		uint64_t sv = atomic_load(&db.last_unmap_seq);
		EXPECT_TRUE("P06_SINGLE_VUNMAP_AFTER_REMOVE",
			    ok_cnt == 1 && atomic_load(&db.unmap_cnt) == 1 &&
			    sd < su && su < sv && po.total_workload == 0,
			    "round=%d ok=%d vu=%d seq=%llu<%llu<%llu wl=%llu",
			    round, ok_cnt, atomic_load(&db.unmap_cnt),
			    (unsigned long long)sd, (unsigned long long)su,
			    (unsigned long long)sv, (unsigned long long)po.total_workload);
	}

	/* 1b. Tail-JMP deferred delink (dev WORKING, has_end_cmd=0) + 2nd job reap */
	struct dma_buf db1 = { .size = 4096 };
	u16 id1 = helper_reserve(&e, &po, 50);
	prep_cmdbuf_linear(&e.mgr.objs[id1], 512);
	g_next_tbl_db = &db1;
	struct exchange_parameter lp1 = {
		.cmdbuf_id = id1, .cmdbuf_size = 512, .has_end_cmd = 0,
		.slice_en = 1, .slice_num = 2,
	};
	EXPECT_TRUE("P06_TAIL_LINK1", link_and_run_cmdbuf(&e.mgr, &po, &lp1) == 0, "link1");
	EXPECT_TRUE("P06_TAIL_REL1", release_cmdbuf(&e.mgr, &po, id1) == 0, "rel1");
	EXPECT_TRUE("P06_TAIL_RETAINED_BUT_UNMAPPED_ONCE",
		    e.mgr.objs[id1].cmdbuf_linked == 1 &&
		    e.mgr.objs[id1].slot_state == CMDBUF_SLOT_REMOVING &&
		    e.mgr.objs[id1].po == NULL &&
		    atomic_load(&db1.unmap_cnt) == 1 &&
		    atomic_load(&g_seq_work_sem_up) < atomic_load(&db1.last_unmap_seq),
		    "linked=%u st=%u vu=%d", e.mgr.objs[id1].cmdbuf_linked,
		    e.mgr.objs[id1].slot_state, atomic_load(&db1.unmap_cnt));
	/* ISR firing after deferred release must safely see slice_mode==0 and no UAF */
	process_vce_slice_size(&e.mgr, &e.dev, &e.mgr.objs[id1], SEND_SLICE_FRAME_READY);
	/* Mark id1 run_done via real isr_process_node (tail in WORKING stays retained),
	 * then 2nd job links after id1 and reaps id1 without second vunmap. */
	down(&e.dev.work_sem);
	isr_process_node(&e.mgr, &e.mgr.nodes[id1], CMDBUF_EXE_STATUS_OK);
	up(&e.dev.work_sem);
	u16 id2 = helper_reserve(&e, &po, 20);
	prep_cmdbuf_linear(&e.mgr.objs[id2], 512);
	struct exchange_parameter lp2 = { .cmdbuf_id = id2, .cmdbuf_size = 512, .has_end_cmd = 1 };
	EXPECT_TRUE("P06_TAIL_LINK2_REAP", link_and_run_cmdbuf(&e.mgr, &po, &lp2) == 0, "link2");
	EXPECT_TRUE("P06_TAIL_REAPED_ONCE",
		    e.mgr.objs[id1].slot_state == CMDBUF_SLOT_FREE &&
		    e.mgr.objs[id1].cmdbuf_linked == 0 &&
		    atomic_load(&db1.unmap_cnt) == 1 &&
		    e.dev.work_list.head == &e.mgr.nodes[id2],
		    "st1=%u vu=%d", e.mgr.objs[id1].slot_state, atomic_load(&db1.unmap_cnt));
	EXPECT_TRUE("P06_TAIL_REL2", release_cmdbuf(&e.mgr, &po, id2) == 0, "rel2");

	/* 1c. link_and_run_cmdbuf error unwind (bad JMP opcode) unmaps sizeTbl & restores RESERVED */
	struct dma_buf db_err = { .size = 4096 };
	u16 id3 = helper_reserve(&e, &po, 30);
	prep_cmdbuf_linear(&e.mgr.objs[id3], 512);
	e.mgr.objs[id3].cmd_va[(512 - 16) / 4] = 0; /* invalid JMP opcode */
	g_next_tbl_db = &db_err;
	struct exchange_parameter lp3 = {
		.cmdbuf_id = id3, .cmdbuf_size = 512, .has_end_cmd = 0,
		.slice_en = 1, .slice_num = 1,
	};
	EXPECT_TRUE("P06_UNWIND_BAD_JMP",
		    link_and_run_cmdbuf(&e.mgr, &po, &lp3) == -1 &&
		    e.mgr.objs[id3].slot_state == CMDBUF_SLOT_RESERVED &&
		    atomic_load(&db_err.unmap_cnt) == 1,
		    "st=%u vu=%d", e.mgr.objs[id3].slot_state, atomic_load(&db_err.unmap_cnt));
	EXPECT_TRUE("P06_UNWIND_REL3", release_cmdbuf(&e.mgr, &po, id3) == 0 &&
		    atomic_load(&db_err.unmap_cnt) == 1 && po.total_workload == 0,
		    "vu=%d wl=%llu", atomic_load(&db_err.unmap_cnt), (unsigned long long)po.total_workload);

	EXPECT_TRUE("P06_offline_OR_DOUBLE_ERRS",
		    atomic_load(&g_vmap_in_lock_errs) == 0 &&
		    atomic_load(&g_vmap_in_worksem_errs) == 0 &&
		    atomic_load(&g_vunmap_in_lock_errs) == 0 &&
		    atomic_load(&g_vunmap_in_worksem_errs) == 0 &&
		    atomic_load(&g_vunmap_double_errs) == 0 &&
		    atomic_load(&g_abort_in_lock_errs) == 0 &&
		    atomic_load(&g_start_no_spin_errs) == 0 &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF &&
		    verify_work_list_and_pool(&e),
		    "vm=%d/%d lk=%d ws=%d dbl=%d ab=%d st=%d free=%d",
		    atomic_load(&g_vmap_in_lock_errs), atomic_load(&g_vmap_in_worksem_errs),
		    atomic_load(&g_vunmap_in_lock_errs),
		    atomic_load(&g_vunmap_in_worksem_errs),
		    atomic_load(&g_vunmap_double_errs),
		    atomic_load(&g_abort_in_lock_errs),
		    atomic_load(&g_start_no_spin_errs),
		    e.mgr.free_obj_sema.count);
}

/* ---- Test 2: P0-6/P0-7 linked down_killable wakeup ABA (fd2 release vs fd1 close vs fd3 reuse) ---- */
static void test_linked_aba_and_abort_fail(void)
{
	struct env e;
	struct proc_obj *po1, po2, po3;
	struct file f1 = { 0 }, f2 = { 0 }, f3 = { 0 };
	env_init(&e);
	po1 = po_alloc(&f1);
	po_init(&po2, &f2);
	po_init(&po3, &f3);

	/* 2a. fd1 has a job, fd2 has a slice job; fd2 blocks in release_cmdbuf before work_sem;
	 *     fd1 closes (hantrovcmd_release) and removes fd2's REMOVING job + unmaps once;
	 *     fd3 drains pool to reclaim exact same slot & maps new db3;
	 *     fd2 wakes up -> must NOT touch fd3 or double-vunmap db2! */
	u16 id1 = helper_reserve(&e, po1, 10);
	struct exchange_parameter lp1 = { .cmdbuf_id = id1, .cmdbuf_size = 64, .has_end_cmd = 1 };
	EXPECT_TRUE("ABA_LINK1", link_and_run_cmdbuf(&e.mgr, po1, &lp1) == 0, "l1");

	struct dma_buf db2 = { .size = 4096 };
	u16 id2 = helper_reserve(&e, &po2, 20);
	prep_cmdbuf_linear(&e.mgr.objs[id2], 512);
	g_next_tbl_db = &db2;
	struct exchange_parameter lp2 = {
		.cmdbuf_id = id2, .cmdbuf_size = 512, .has_end_cmd = 1,
		.slice_en = 1, .slice_num = 2,
	};
	EXPECT_TRUE("ABA_LINK2", link_and_run_cmdbuf(&e.mgr, &po2, &lp2) == 0, "l2");

	atomic_store(&g_work_sem_hook_tid, 77);
	struct rel_arg ra2 = { .e = &e, .po = &po2, .id = id2, .tid = 77 };
	pthread_t th2;
	pthread_create(&th2, NULL, rel_worker, &ra2);
	pthread_mutex_lock(&g_hook_m);
	while (!atomic_load(&g_down_hook_entered))
		pthread_cond_wait(&g_hook_cv, &g_hook_m);
	pthread_mutex_unlock(&g_hook_m);
	atomic_store(&g_work_sem_hook_tid, -1);

	/* fd1 closes -> removes id1 and fd2's REMOVING id2 */
	struct vcmd_priv_ctx *ctx1 = vmalloc(sizeof(*ctx1));
	ctx1->vcmd_mgr = &e.mgr;
	ctx1->po = po1;
	f1.private_data = ctx1;
	struct inode ino = { 0 };
	EXPECT_TRUE("ABA_FD1_CLOSE", hantrovcmd_release(&ino, &f1) == 0, "close1");
	EXPECT_TRUE("ABA_DB2_UNMAPPED_BY_FD1", atomic_load(&db2.unmap_cnt) == 1 &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF,
		    "vu2=%d free=%d", atomic_load(&db2.unmap_cnt), e.mgr.free_obj_sema.count);

	/* fd3 allocates until it gets exact slot id2 (FIFO free list) */
	u16 held[SLOT_NUM_CMDBUF];
	int nheld = 0;
	bool got_same = false;
	for (int k = 0; k < SLOT_NUM_CMDBUF; k++) {
		u16 got = helper_reserve(&e, &po3, 30);
		if (got == id2) {
			got_same = true;
			break;
		}
		held[nheld++] = got;
	}
	EXPECT_TRUE("ABA_FD3_REUSED_ID2", got_same, "id2=%u", id2);
	struct dma_buf db3 = { .size = 4096 };
	prep_cmdbuf_linear(&e.mgr.objs[id2], 512);
	g_next_tbl_db = &db3;
	struct exchange_parameter lp3 = {
		.cmdbuf_id = id2, .cmdbuf_size = 512, .has_end_cmd = 1,
		.slice_en = 1, .slice_num = 1,
	};
	EXPECT_TRUE("ABA_FD3_LINK", link_and_run_cmdbuf(&e.mgr, &po3, &lp3) == 0, "l3");

	/* Wake fd2 */
	pthread_mutex_lock(&g_hook_m);
	atomic_store(&g_down_hook_release, 1);
	pthread_cond_broadcast(&g_hook_cv);
	pthread_mutex_unlock(&g_hook_m);
	pthread_join(th2, NULL);

	EXPECT_TRUE("ABA_FD3_INTACT_AFTER_FD2_WAKE",
		    ra2.ret == 0 && e.mgr.objs[id2].po == &po3 &&
		    e.mgr.objs[id2].slot_state == CMDBUF_SLOT_LINKED &&
		    atomic_load(&db2.unmap_cnt) == 1 &&
		    atomic_load(&db3.unmap_cnt) == 0,
		    "r2=%ld po=%p st=%u vu2=%d vu3=%d", ra2.ret,
		    (void *)e.mgr.objs[id2].po, e.mgr.objs[id2].slot_state,
		    atomic_load(&db2.unmap_cnt), atomic_load(&db3.unmap_cnt));

	EXPECT_TRUE("ABA_FD3_REL_ID2", release_cmdbuf(&e.mgr, &po3, id2) == 0 &&
		    atomic_load(&db3.unmap_cnt) == 1, "vu3=%d", atomic_load(&db3.unmap_cnt));
	for (int k = 0; k < nheld; k++)
		EXPECT_TRUE("ABA_FD3_REL_HELD", release_cmdbuf(&e.mgr, &po3, held[k]) == 0, "k=%d", k);

	/* 2b. hantrovcmd_release with failed vcmd_abort keeps linked node in work_list */
	env_init(&e);
	po1 = po_alloc(&f1);
	struct dma_buf dbf = { .size = 4096 };
	u16 idf = helper_reserve(&e, po1, 10);
	prep_cmdbuf_linear(&e.mgr.objs[idf], 512);
	g_next_tbl_db = &dbf;
	struct exchange_parameter lpf = {
		.cmdbuf_id = idf, .cmdbuf_size = 512, .has_end_cmd = 1,
		.slice_en = 1, .slice_num = 1,
	};
	EXPECT_TRUE("ABORTF_LINK", link_and_run_cmdbuf(&e.mgr, po1, &lpf) == 0, "lf");
	atomic_store(&g_abort_fail, 1);
	struct vcmd_priv_ctx *ctxf = vmalloc(sizeof(*ctxf));
	ctxf->vcmd_mgr = &e.mgr;
	ctxf->po = po1;
	f1.private_data = ctxf;
	EXPECT_TRUE("ABORTF_CLOSE", hantrovcmd_release(&ino, &f1) == 0, "cf");
	EXPECT_TRUE("ABORTF_NODE_KEPT_AND_UNMAPPED",
		    e.mgr.objs[idf].cmdbuf_linked == 1 &&
		    e.mgr.objs[idf].slot_state == CMDBUF_SLOT_REMOVING &&
		    e.mgr.objs[idf].po == NULL &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF - 1 &&
		    atomic_load(&dbf.unmap_cnt) == 1 &&
		    verify_work_list_and_pool(&e),
		    "linked=%u st=%u free=%d vu=%d", e.mgr.objs[idf].cmdbuf_linked,
		    e.mgr.objs[idf].slot_state, e.mgr.free_obj_sema.count,
		    atomic_load(&dbf.unmap_cnt));
}

/* ---- Test 3: P0-7 RELEASE vs LINK_RUN deterministic cancel + stress ---- */
struct link_arg {
	struct env *e;
	struct proc_obj *po;
	struct exchange_parameter p;
	int tid;
	long ret;
};

static void *link_worker(void *p)
{
	struct link_arg *a = (struct link_arg *)p;
	tls_tid = a->tid;
	a->ret = link_and_run_cmdbuf(&a->e->mgr, a->po, &a->p);
	return NULL;
}

struct stress_arg {
	struct env *e;
	struct proc_obj *po;
	struct proc_obj *other_po;
	_Atomic int stop;
	_Atomic int steal_errs;
};

static void *stress_worker(void *p)
{
	struct stress_arg *a = (struct stress_arg *)p;
	for (int iter = 0; iter < 400; iter++) {
		u16 id = 0;
		struct exchange_parameter rp = { .module_type = 0, .cmdbuf_size = 512, .core_mask = 1, .interrupt_ctrl = 7 };
		if (reserve_cmdbuf(&a->e->mgr, a->po, &rp) != 0)
			continue;
		id = rp.cmdbuf_id;
		/* Spawn concurrent release against link_and_run */
		struct rel_arg ra = { .e = a->e, .po = a->po, .id = id, .tid = 1 };
		struct link_arg la = {
			.e = a->e, .po = a->po,
			.p = { .cmdbuf_id = id, .cmdbuf_size = 64, .has_end_cmd = 1 },
		};
		pthread_t tr;
		pthread_create(&tr, NULL, rel_worker, &ra);
		la.ret = link_and_run_cmdbuf(&a->e->mgr, a->po, &la.p);
		pthread_join(tr, NULL);
		/* Second release from same po (must fail, never double-free!) */
		release_cmdbuf(&a->e->mgr, a->po, id);
		/* Ensure clean release if link won before release (release returns 0 once) */
		unsigned long sf = 0;
		spin_lock_irqsave(&a->e->mgr.objs[id].slot_lock, sf);
		if (a->e->mgr.objs[id].po == a->po) {
			spin_unlock_irqrestore(&a->e->mgr.objs[id].slot_lock, sf);
			release_cmdbuf(&a->e->mgr, a->po, id);
		} else {
			spin_unlock_irqrestore(&a->e->mgr.objs[id].slot_lock, sf);
		}
		/* Other po tries to steal random slot -> must fail */
		u16 rid = (u16)(iter % SLOT_NUM_CMDBUF);
		if (release_cmdbuf(&a->e->mgr, a->other_po, rid) == 0)
			atomic_fetch_add(&a->steal_errs, 1);
	}
	return NULL;
}

static void test_release_vs_link_and_stress(void)
{
	struct env e;
	struct proc_obj po1, po2;
	struct file f1 = { 0 }, f2 = { 0 };
	env_init(&e);
	po_init(&po1, &f1);
	po_init(&po2, &f2);

	/* 3a. Deterministic barrier inside select_vcmd(is_supported_core) */
	struct dma_buf dbc = { .size = 4096 };
	u16 id = helper_reserve(&e, &po1, 77);
	prep_cmdbuf_linear(&e.mgr.objs[id], 512);
	g_next_tbl_db = &dbc;
	atomic_store(&g_select_hook_enable, 1);
	struct link_arg la = {
		.e = &e, .po = &po1,
		.p = { .cmdbuf_id = id, .cmdbuf_size = 512, .has_end_cmd = 1,
		       .slice_en = 1, .slice_num = 1 },
	};
	pthread_t tl;
	pthread_create(&tl, NULL, link_worker, &la);
	pthread_mutex_lock(&g_hook_m);
	while (!atomic_load(&g_select_hook_entered))
		pthread_cond_wait(&g_hook_cv, &g_hook_m);
	pthread_mutex_unlock(&g_hook_m);
	atomic_store(&g_select_hook_enable, 0);

	/* Concurrent release during LINKING -> 0 once, -1 second time */
	long r1 = release_cmdbuf(&e.mgr, &po1, id);
	long r2 = release_cmdbuf(&e.mgr, &po1, id);

	pthread_mutex_lock(&g_hook_m);
	atomic_store(&g_select_hook_release, 1);
	pthread_cond_broadcast(&g_hook_cv);
	pthread_mutex_unlock(&g_hook_m);
	pthread_join(tl, NULL);

	EXPECT_TRUE("P07_LINKING_CANCEL_DETERMINISTIC",
		    r1 == 0 && r2 == -1 && la.ret == -ECANCELED &&
		    e.mgr.objs[id].slot_state == CMDBUF_SLOT_FREE &&
		    e.dev.work_list.head == NULL &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF &&
		    po1.total_workload == 0 &&
		    atomic_load(&dbc.unmap_cnt) == 1,
		    "r1=%ld r2=%ld lr=%ld st=%u free=%d wl=%llu vu=%d",
		    r1, r2, la.ret, e.mgr.objs[id].slot_state,
		    e.mgr.free_obj_sema.count, (unsigned long long)po1.total_workload,
		    atomic_load(&dbc.unmap_cnt));

	/* 3b. Multi-threaded stochastic stress (cross-fd ABA + release vs link) */
	struct proc_obj pos[4];
	struct file fs[4];
	pthread_t th[4];
	struct stress_arg sa[4];
	for (int i = 0; i < 4; i++) {
		memset(&fs[i], 0, sizeof(fs[i]));
		po_init(&pos[i], &fs[i]);
	}
	for (int i = 0; i < 2; i++) {
		sa[i] = (struct stress_arg){ .e = &e, .po = &pos[i], .other_po = &pos[i + 2], .stop = 0, .steal_errs = 0 };
		pthread_create(&th[i], NULL, stress_worker, &sa[i]);
	}
	for (int i = 0; i < 2; i++)
		pthread_join(th[i], NULL);
	EXPECT_TRUE("P07_STRESS_CLEAN",
		    atomic_load(&sa[0].steal_errs) == 0 &&
		    atomic_load(&sa[1].steal_errs) == 0 &&
		    pos[0].total_workload == 0 && pos[1].total_workload == 0 &&
		    e.dev.work_list.head == NULL &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF &&
		    verify_work_list_and_pool(&e),
		    "steal=%d/%d wl=%llu/%llu free=%d",
		    atomic_load(&sa[0].steal_errs), atomic_load(&sa[1].steal_errs),
		    (unsigned long long)pos[0].total_workload,
		    (unsigned long long)pos[1].total_workload,
		    e.mgr.free_obj_sema.count);
}

/* ---- Test 4: P2 abi_mode cmpxchg & unlatched on reserve failure ---- */
struct abi_arg {
	struct env *e;
	struct vcmd_priv_ctx *ctx;
	struct file *f;
	pthread_barrier_t *bar;
	bool is_os4;
	long ret;
	union {
		struct exchange_parameter r48;
		struct exchange_parameter_os4 r64;
	} buf;
};

static void *abi_worker(void *p)
{
	struct abi_arg *a = (struct abi_arg *)p;
	memset(&a->buf, 0, sizeof(a->buf));
	if (a->is_os4) {
		a->buf.r64.cmdbuf_size = 512;
		a->buf.r64.cmdbuf_id = 0xFFFF;
		a->buf.r64.core_mask = 1;
		a->buf.r64.interrupt_ctrl = 11;
	} else {
		a->buf.r48.cmdbuf_size = 512;
		a->buf.r48.core_mask = 1;
		a->buf.r48.interrupt_ctrl = 11;
	}
	pthread_barrier_wait(a->bar);
	a->ret = dispatch_venc_reserve(&a->e->mgr, a->ctx, a->f, (unsigned long)&a->buf);
	return NULL;
}

static void test_abi_mode_cmpxchg(void)
{
	struct env e;
	struct proc_obj po;
	struct file f = { 0 };
	struct vcmd_priv_ctx ctx = { .vcmd_mgr = &e.mgr, .po = &po };
	f.private_data = &ctx;
	env_init(&e);
	po_init(&po, &f);

	/* Failed reserve (cmdbuf_size > SLOT_SIZE_CMDBUF) must NOT latch abi_mode */
	struct exchange_parameter_os4 bad64 = { 0 };
	bad64.cmdbuf_size = SLOT_SIZE_CMDBUF + 16;
	bad64.cmdbuf_id = 0xFFFF;
	EXPECT_TRUE("P2_VENC_ABI_FAIL_NO_LATCH_SZ",
		    dispatch_venc_reserve(&e.mgr, &ctx, &f, (unsigned long)&bad64) == -1 &&
		    READ_ONCE(po.abi_mode) == XRING_K5_VENC_ABI_UNKNOWN,
		    "abi=%u", READ_ONCE(po.abi_mode));

	atomic_store(&g_fail_next_free_down, 1);
	struct exchange_parameter bad48 = { .cmdbuf_size = 512, .core_mask = 1 };
	EXPECT_TRUE("P2_VENC_ABI_FAIL_NO_LATCH_INTR",
		    dispatch_venc_reserve(&e.mgr, &ctx, &f, (unsigned long)&bad48) == -ERESTARTSYS &&
		    READ_ONCE(po.abi_mode) == XRING_K5_VENC_ABI_UNKNOWN,
		    "abi=%u", READ_ONCE(po.abi_mode));

	/* 4 threads racing 2x OS4 64B vs 2x Legacy 48B over 40 rounds */
	int total_einvals = 0;
	for (int r = 0; r < 40; r++) {
		WRITE_ONCE(po.abi_mode, XRING_K5_VENC_ABI_UNKNOWN);
		pthread_barrier_t bar;
		pthread_barrier_init(&bar, NULL, 4);
		pthread_t th[4];
		struct abi_arg aa[4];
		for (int i = 0; i < 4; i++) {
			memset(&aa[i], 0, sizeof(aa[i]));
			aa[i].e = &e; aa[i].ctx = &ctx; aa[i].f = &f; aa[i].bar = &bar;
			aa[i].is_os4 = (i & 1) != 0;
			pthread_create(&th[i], NULL, abi_worker, &aa[i]);
		}
		for (int i = 0; i < 4; i++)
			pthread_join(th[i], NULL);
		pthread_barrier_destroy(&bar);
		u8 latched = READ_ONCE(po.abi_mode);
		int winners = 0, einvals = 0, errs = 0;
		for (int i = 0; i < 4; i++) {
			if (aa[i].ret == 0) {
				winners++;
				u16 rid = (latched == XRING_K5_VENC_ABI_OS4_64B)
					? aa[i].buf.r64.cmdbuf_id : aa[i].buf.r48.cmdbuf_id;
				EXPECT_TRUE("P2_VENC_ABI_REL_WINNER",
					    release_cmdbuf(&e.mgr, &po, rid) == 0, "rid=%u", rid);
			} else if (aa[i].ret == -EINVAL) {
				einvals++;
			} else if (aa[i].ret == -1) {
				/* Post-latch opposite-ABI caller may see cmdbuf_size > SLOT_SIZE_CMDBUF */
				errs++;
			}
		}
		total_einvals += einvals;
		EXPECT_TRUE("P2_VENC_ABI_RACE_CLEAN",
			    (latched == XRING_K5_VENC_ABI_OS4_64B || latched == XRING_K5_VENC_ABI_LEGACY_48B) &&
			    winners >= 1 && winners + einvals + errs == 4 &&
			    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF && po.total_workload == 0,
			    "r=%d latched=%u w=%d e=%d err=%d free=%d wl=%llu",
			    r, latched, winners, einvals, errs, e.mgr.free_obj_sema.count,
			    (unsigned long long)po.total_workload);
	}
	(void)total_einvals;
}

static bool verify_jmp_chain_and_rdy(struct env *e, const char *tag)
{
	u32 undone = 0;
	bool ok = true;
	down(&e->dev.work_sem);
	bi_list_node *n = e->dev.work_list.head;
	while (n) {
		struct cmdbuf_obj *o = (struct cmdbuf_obj *)n->data;
		if (READ_ONCE(o->cmdbuf_run_done) == 0)
			undone++;
		if (o->has_jmp_cmd) {
			struct cmd_jmp_t *jmp = _get_jmp_cmd(o);
			u32 rdy = JMP_G_RDY(jmp->opcode);
			if (n->next) {
				struct cmdbuf_obj *nx = (struct cmdbuf_obj *)n->next->data;
				if (rdy != 1 || jmp->id != nx->cmdbuf_id)
					ok = false;
			} else if (rdy != 0) {
				ok = false;
			}
		}
		n = n->next;
	}
	u32 rdy_num = e->dev.sw_cmdbuf_rdy_num;
	u32 hw_rdy = atomic_load(&g_last_hw_rdy_count);
	u32 st = e->dev.state;
	up(&e->dev.work_sem);
	if (st == VCMD_STATE_WORKING && (rdy_num != undone || hw_rdy != undone))
		ok = false;
	EXPECT_TRUE(tag, ok, "state=%u undone=%u rdy_num=%u hw_rdy=%u", st, undone, rdy_num, hw_rdy);
	return ok;
}

static void wait_flag(_Atomic int *flag)
{
	pthread_mutex_lock(&g_hook_m);
	while (!atomic_load(flag))
		pthread_cond_wait(&g_hook_cv, &g_hook_m);
	pthread_mutex_unlock(&g_hook_m);
}

static void release_flag(_Atomic int *flag)
{
	pthread_mutex_lock(&g_hook_m);
	atomic_store(flag, 1);
	pthread_cond_broadcast(&g_hook_cv);
	pthread_mutex_unlock(&g_hook_m);
}

/* ---- Test 5: P0-1 WORKING tail-JMP cancel & rdy_num sync + prev_obj guard ---- */
static void test_p0_1_tail_jmp_sync(void)
{
	struct env e;
	struct proc_obj po;
	struct file f = { 0 };

	EXPECT_TRUE("P01_CMDBUF_ID_CHECK_NEG", CMDBUF_ID_CHECK(-1) == -1 && CMDBUF_ID_CHECK(0) == 0,
		    "signed check");

	/* 5a. Path i: cancel in vcmd_finish_publish_linked (after dev_add_job rewrote node4->JMP) */
	env_init(&e);
	po_init(&po, &f);
	u16 id4 = helper_reserve(&e, &po, 10);
	prep_cmdbuf_linear(&e.mgr.objs[id4], 64);
	struct exchange_parameter l4 = { .cmdbuf_id = id4, .cmdbuf_size = 64, .has_end_cmd = 0 };
	EXPECT_TRUE("P01_I_L4", link_and_run_cmdbuf(&e.mgr, &po, &l4) == 0, "l4");
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id4;
	e.reg_mem[REG_ID_CMDBUF_EXE_ID] = id4;
	atomic_store(&g_abort_target_id, id4);

	struct dma_buf db5 = { .size = 4096 };
	u16 id5 = helper_reserve(&e, &po, 20);
	prep_cmdbuf_linear(&e.mgr.objs[id5], 512);
	g_next_tbl_db = &db5;
	reset_hooks();
	atomic_store(&g_abort_target_id, id4);
	atomic_store(&g_post_link_hook_enable, 1);
	struct link_arg la5 = {
		.e = &e, .po = &po, .tid = 31,
		.p = { .cmdbuf_id = id5, .cmdbuf_size = 512, .has_end_cmd = 0,
		       .slice_en = 1, .slice_num = 1 },
	};
	pthread_t tl5;
	pthread_create(&tl5, NULL, link_worker, &la5);
	wait_flag(&g_post_link_hook_entered);
	atomic_store(&g_post_link_hook_enable, 0);
	/* node4->JMP is now JMP_RDY(1) -> id5! Cancel id5 while LINKING. */
	EXPECT_TRUE("P01_I_JMP_WAS_SET",
		    JMP_G_RDY(_get_jmp_cmd(&e.mgr.objs[id4])->opcode) == 1 &&
		    _get_jmp_cmd(&e.mgr.objs[id4])->id == id5, "jmp4");
	EXPECT_TRUE("P01_I_REL5", release_cmdbuf(&e.mgr, &po, id5) == 0, "rel5");
	release_flag(&g_post_link_hook_release);
	pthread_join(tl5, NULL);

	EXPECT_TRUE("P01_I_CANCELLED_ABORTED_AND_FREED",
		    la5.ret == -ECANCELED &&
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_FREE &&
		    e.mgr.objs[id5].cmdbuf_linked == 0 &&
		    e.dev.work_list.tail == &e.mgr.nodes[id4] &&
		    JMP_G_RDY(_get_jmp_cmd(&e.mgr.objs[id4])->opcode) == 0 &&
		    atomic_load(&db5.unmap_cnt) == 1 &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF - 1 &&
		    e.dev.state == VCMD_STATE_WORKING,
		    "ret=%ld st5=%u free=%d state=%u rdy=%u jmp4=%x",
		    la5.ret, e.mgr.objs[id5].slot_state, e.mgr.free_obj_sema.count,
		    e.dev.state, e.dev.sw_cmdbuf_rdy_num, _get_jmp_cmd(&e.mgr.objs[id4])->opcode);
	verify_jmp_chain_and_rdy(&e, "P01_I_CHAIN_AFTER_CANCEL");

	/* Submit node6 -> must chain directly after node4 with rdy_num == 2 */
	u16 id6 = helper_reserve(&e, &po, 30);
	prep_cmdbuf_linear(&e.mgr.objs[id6], 64);
	struct exchange_parameter l6 = { .cmdbuf_id = id6, .cmdbuf_size = 64, .has_end_cmd = 0 };
	EXPECT_TRUE("P01_I_L6", link_and_run_cmdbuf(&e.mgr, &po, &l6) == 0, "l6");
	verify_jmp_chain_and_rdy(&e, "P01_I_CHAIN_AFTER_NODE6");

	/* 5b. Path ii: cancel between select_vcmd() return and 2nd down_killable(&work_sem) */
	env_init(&e);
	po_init(&po, &f);
	id4 = helper_reserve(&e, &po, 10);
	prep_cmdbuf_linear(&e.mgr.objs[id4], 64);
	l4 = (struct exchange_parameter){ .cmdbuf_id = id4, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po, &l4);
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id4;
	e.reg_mem[REG_ID_CMDBUF_EXE_ID] = id4;
	id5 = helper_reserve(&e, &po, 20);
	prep_cmdbuf_linear(&e.mgr.objs[id5], 64);
	reset_hooks();
	atomic_store(&g_abort_target_id, id4);
	/* select_vcmd does 3 work_sem downs (probe, workload, insert); 4th is in link_and_run_cmdbuf */
	atomic_store(&g_work_sem_hook_tid, 32);
	atomic_store(&g_work_sem_hook_skip, 3);
	la5 = (struct link_arg){
		.e = &e, .po = &po, .tid = 32,
		.p = { .cmdbuf_id = id5, .cmdbuf_size = 64, .has_end_cmd = 0 },
	};
	pthread_create(&tl5, NULL, link_worker, &la5);
	wait_flag(&g_down_hook_entered);
	atomic_store(&g_work_sem_hook_tid, -1);
	EXPECT_TRUE("P01_II_REL5", release_cmdbuf(&e.mgr, &po, id5) == 0, "rel5");
	release_flag(&g_down_hook_release);
	pthread_join(tl5, NULL);
	EXPECT_TRUE("P01_II_CANCELLED_AND_FREED",
		    la5.ret == 0 &&
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_FREE &&
		    e.dev.work_list.tail == &e.mgr.nodes[id4] &&
		    e.dev.state == VCMD_STATE_WORKING,
		    "ret=%ld st5=%u state=%u", la5.ret, e.mgr.objs[id5].slot_state, e.dev.state);
	verify_jmp_chain_and_rdy(&e, "P01_II_CHAIN_AFTER_CANCEL");

	/* 5c. Submitted node5 (run_done==0) released while WORKING -> node6 MUST NOT return node5 */
	id5 = helper_reserve(&e, &po, 20);
	prep_cmdbuf_linear(&e.mgr.objs[id5], 64);
	struct exchange_parameter l5 = { .cmdbuf_id = id5, .cmdbuf_size = 64, .has_end_cmd = 0 };
	EXPECT_TRUE("P01_C_L5", link_and_run_cmdbuf(&e.mgr, &po, &l5) == 0, "l5");
	EXPECT_TRUE("P01_C_REL5", release_cmdbuf(&e.mgr, &po, id5) == 0, "rel5");
	id6 = helper_reserve(&e, &po, 30);
	prep_cmdbuf_linear(&e.mgr.objs[id6], 64);
	l6 = (struct exchange_parameter){ .cmdbuf_id = id6, .cmdbuf_size = 64, .has_end_cmd = 0 };
	EXPECT_TRUE("P01_C_L6", link_and_run_cmdbuf(&e.mgr, &po, &l6) == 0, "l6");
	EXPECT_TRUE("P01_C_NODE5_NOT_PREMATURELY_FREED",
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_REMOVING &&
		    e.mgr.objs[id5].cmdbuf_linked == 1 &&
		    e.mgr.objs[id5].is_occupied == 1,
		    "st5=%u linked=%u occ=%u", e.mgr.objs[id5].slot_state,
		    e.mgr.objs[id5].cmdbuf_linked, e.mgr.objs[id5].is_occupied);
	/* dev_delink_job on unfinished non-tail JMP node while WORKING must return 0 */
	down(&e.dev.work_sem);
	int dl = dev_delink_job(&e.dev, &e.mgr.nodes[id5]);
	EXPECT_TRUE("P01_C_DELINK_REFUSED_UNDONE_NONTAIL", dl == 0, "dl=%d", dl);
	/* Completing node5 via isr_process_node delinks & returns it */
	isr_process_node(&e.mgr, &e.mgr.nodes[id5], CMDBUF_EXE_STATUS_OK);
	up(&e.dev.work_sem);
	EXPECT_TRUE("P01_C_NODE5_FREED_AFTER_ISR",
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_FREE,
		    "st5=%u", e.mgr.objs[id5].slot_state);

	/* 5d. Path i with vcmd_abort failure: keep REMOVING, do NOT return slot or alter rdy_num */
	env_init(&e);
	po_init(&po, &f);
	id4 = helper_reserve(&e, &po, 10);
	prep_cmdbuf_linear(&e.mgr.objs[id4], 64);
	l4 = (struct exchange_parameter){ .cmdbuf_id = id4, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po, &l4);
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id4;
	id5 = helper_reserve(&e, &po, 20);
	prep_cmdbuf_linear(&e.mgr.objs[id5], 64);
	reset_hooks();
	atomic_store(&g_abort_fail, 1);
	atomic_store(&g_post_link_hook_enable, 1);
	la5 = (struct link_arg){
		.e = &e, .po = &po, .tid = 33,
		.p = { .cmdbuf_id = id5, .cmdbuf_size = 64, .has_end_cmd = 0 },
	};
	pthread_create(&tl5, NULL, link_worker, &la5);
	wait_flag(&g_post_link_hook_entered);
	atomic_store(&g_post_link_hook_enable, 0);
	release_cmdbuf(&e.mgr, &po, id5);
	release_flag(&g_post_link_hook_release);
	pthread_join(tl5, NULL);
	EXPECT_TRUE("P01_D_ABORT_FAIL_KEEPS_REMOVING_AND_RDY",
		    la5.ret == -ECANCELED &&
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_REMOVING &&
		    e.mgr.objs[id5].po == NULL &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF - 2 &&
		    e.dev.sw_cmdbuf_rdy_num == 1,
		    "ret=%ld st5=%u free=%d rdy=%u", la5.ret, e.mgr.objs[id5].slot_state,
		    e.mgr.free_obj_sema.count, e.dev.sw_cmdbuf_rdy_num);

	/* 5e. Activate g_fail_next_work_down on 2nd down_killable -> -EINTR unwinds cleanly */
	env_init(&e);
	po_init(&po, &f);
	id4 = helper_reserve(&e, &po, 10);
	prep_cmdbuf_linear(&e.mgr.objs[id4], 64);
	l4 = (struct exchange_parameter){ .cmdbuf_id = id4, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po, &l4);
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id4;
	id5 = helper_reserve(&e, &po, 20);
	prep_cmdbuf_linear(&e.mgr.objs[id5], 64);
	reset_hooks();
	atomic_store(&g_abort_target_id, id4);
	atomic_store(&g_fail_work_down_skip, 3);
	atomic_store(&g_fail_next_work_down, 1);
	l5 = (struct exchange_parameter){ .cmdbuf_id = id5, .cmdbuf_size = 64, .has_end_cmd = 0 };
	long r_intr = link_and_run_cmdbuf(&e.mgr, &po, &l5);
	EXPECT_TRUE("P01_E_WORKSEM_EINTR_UNWIND",
		    r_intr == -EINTR &&
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_RESERVED &&
		    e.mgr.objs[id5].cmdbuf_linked == 0 &&
		    e.dev.work_list.tail == &e.mgr.nodes[id4] &&
		    e.mgr.module_mgr[0].sem.count == 1 &&
		    e.dev.work_sem.count == 1,
		    "r=%ld st5=%u linked=%u msem=%d wsem=%d", r_intr,
		    e.mgr.objs[id5].slot_state, e.mgr.objs[id5].cmdbuf_linked,
		    e.mgr.module_mgr[0].sem.count, e.dev.work_sem.count);
	verify_jmp_chain_and_rdy(&e, "P01_E_CHAIN_SYNC");
	EXPECT_TRUE("P01_offline_ERRS",
		    atomic_load(&g_abort_in_lock_errs) == 0 &&
		    atomic_load(&g_start_no_spin_errs) == 0,
		    "ab=%d st=%d", atomic_load(&g_abort_in_lock_errs),
		    atomic_load(&g_start_no_spin_errs));
}

/* ---- Test 6: P0-2 vcmd_abort failure + concurrent isr_process_node/proc_add_done_job ---- */
struct close_arg { struct inode ino; struct file *f; int ret; };
static void *close_worker(void *p)
{
	struct close_arg *a = (struct close_arg *)p;
	a->ret = hantrovcmd_release(&a->ino, a->f);
	return NULL;
}

struct isr_node_arg { struct env *e; u16 id; };
static void *isr_node_worker(void *p)
{
	struct isr_node_arg *a = (struct isr_node_arg *)p;
	down(&a->e->dev.work_sem);
	atomic_fetch_add(&g_isr_in_po_lock, 1);
	isr_process_node(&a->e->mgr, &a->e->mgr.nodes[a->id], CMDBUF_EXE_STATUS_OK);
	up(&a->e->dev.work_sem);
	return NULL;
}

static void test_p0_2_po_spinlock_barrier(void)
{
	struct env e;
	struct file f = { 0 };
	env_init(&e);
	struct proc_obj *po = po_alloc(&f);
	po->job_lock.is_job_lock = true;

	u16 id = helper_reserve(&e, po, 10);
	prep_cmdbuf_linear(&e.mgr.objs[id], 64);
	struct exchange_parameter lp = { .cmdbuf_id = id, .cmdbuf_size = 64, .has_end_cmd = 0 };
	EXPECT_TRUE("P02_LINK", link_and_run_cmdbuf(&e.mgr, po, &lp) == 0, "link");

	struct vcmd_priv_ctx *ctx = vmalloc(sizeof(*ctx));
	ctx->vcmd_mgr = &e.mgr;
	ctx->po = po;
	f.private_data = ctx;
	atomic_store(&g_watched_po, (uintptr_t)po);
	atomic_store(&g_abort_fail, 1);
	atomic_store(&g_abort_hook_enable, 1);

	struct close_arg ca = { .f = &f, .ret = -999 };
	pthread_t tc, ti;
	pthread_create(&tc, NULL, close_worker, &ca);
	wait_flag(&g_abort_hook_entered);
	atomic_store(&g_abort_hook_enable, 0);

	/* Release has exited 1st work_sem; now ISR enters proc_add_done_job under po_spinlock */
	atomic_store(&g_po_job_lock_hook_enable, 1);
	struct isr_node_arg ia = { .e = &e, .id = id };
	pthread_create(&ti, NULL, isr_node_worker, &ia);
	wait_flag(&g_po_job_lock_hook_entered);
	atomic_store(&g_po_job_lock_hook_enable, 0);

	/* Let hantrovcmd_release fail vcmd_abort and hit else-if (LINKED || REMOVING) */
	release_flag(&g_abort_hook_release);
	for (int w = 0; w < 200; w++) {
		if (atomic_load(&g_po_spinlock_contend) > 0 ||
		    atomic_load(&g_seq_watched_po_free) > 0)
			break;
		usleep(200);
	}
	usleep(2000); /* Give close thread time to erroneously free if barrier missing */
	release_flag(&g_po_job_lock_hook_release);
	pthread_join(ti, NULL);
	pthread_join(tc, NULL);

	uint64_t su = atomic_load(&g_seq_isr_po_unlock);
	uint64_t sf = atomic_load(&g_seq_watched_po_free);
	EXPECT_TRUE("P02_FREE_AFTER_PO_BARRIER",
		    ca.ret == 0 &&
		    atomic_load(&g_po_freed_while_isr_in_lock) == 0 &&
		    su > 0 && sf > su &&
		    atomic_load(&g_po_spinlock_contend) >= 1,
		    "ret=%d early_free=%d contend=%d su=%llu sf=%llu",
		    ca.ret, atomic_load(&g_po_freed_while_isr_in_lock),
		    atomic_load(&g_po_spinlock_contend),
		    (unsigned long long)su, (unsigned long long)sf);

	/* Clean up retained slot */
	e.dev.state = VCMD_STATE_IDLE;
	down(&e.dev.work_sem);
	dev_remove_job(&e.mgr, &e.dev, &e.mgr.nodes[id], NULL);
	up(&e.dev.work_sem);
}

/* ---- Test 7: P1-1 CMDBUF_PRIORITY_HIGH abort + cancel/error restarts smallest_dev ---- */
static bool g_stop_on_fail = false;

static void test_p1_1_high_prio_restart(void)
{
	for (int mode = 0; mode < 6; mode++) {
		struct env e;
		struct proc_obj po_bg, po_hi;
		struct file fb = { 0 }, fh = { 0 };
		env_init(&e);
		po_init(&po_bg, &fb);
		po_init(&po_hi, &fh);
		e.dev.abort_mode = 1;

		u16 bg = helper_reserve(&e, &po_bg, 10);
		prep_cmdbuf_linear(&e.mgr.objs[bg], 64);
		struct exchange_parameter lbg = { .cmdbuf_id = bg, .cmdbuf_size = 64, .has_end_cmd = 0 };
		link_and_run_cmdbuf(&e.mgr, &po_bg, &lbg);
		e.reg_mem[REG_ID_CMDBUF_EXE_ID] = bg;
		e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = bg;

		u16 hi = helper_reserve_prio(&e, &po_hi, 20, CMDBUF_PRIORITY_HIGH);
		prep_cmdbuf_linear(&e.mgr.objs[hi], 64);
		reset_hooks();
		atomic_store(&g_abort_target_id, bg);
		atomic_store(&g_vcmd_start_cnt, 0);

		struct link_arg lh = {
			.e = &e, .po = &po_hi, .tid = 40 + mode,
			.p = { .cmdbuf_id = hi, .cmdbuf_size = 64, .has_end_cmd = 0 },
		};
		if (mode == 0) {
			/* down_killable fails inside select_vcmd right after vcmd_abort (skip 2: probe+wl) */
			atomic_store(&g_fail_work_down_skip, 2);
			atomic_store(&g_fail_next_work_down, 1);
			lh.ret = link_and_run_cmdbuf(&e.mgr, &po_hi, &lh.p);
		} else if (mode == 1) {
			/* cancelled inside vcmd_abort hook -> vcmd_linking_cancelled */
			atomic_store(&g_abort_hook_enable, 1);
			pthread_t th;
			pthread_create(&th, NULL, link_worker, &lh);
			wait_flag(&g_abort_hook_entered);
			atomic_store(&g_abort_hook_enable, 0);
			release_cmdbuf(&e.mgr, &po_hi, hi);
			release_flag(&g_abort_hook_release);
			pthread_join(th, NULL);
		} else if (mode == 2) {
			/* cancelled inside post_link_hook -> vcmd_finish_publish_linked */
			atomic_store(&g_post_link_hook_enable, 1);
			pthread_t th;
			pthread_create(&th, NULL, link_worker, &lh);
			wait_flag(&g_post_link_hook_entered);
			atomic_store(&g_post_link_hook_enable, 0);
			release_cmdbuf(&e.mgr, &po_hi, hi);
			release_flag(&g_post_link_hook_release);
			pthread_join(th, NULL);
		} else if (mode == 3) {
			/* cancelled between select_vcmd and link_and_run 2nd down_killable (!still_linked) */
			atomic_store(&g_work_sem_hook_tid, 40 + mode);
			atomic_store(&g_work_sem_hook_skip, 3);
			pthread_t th;
			pthread_create(&th, NULL, link_worker, &lh);
			wait_flag(&g_down_hook_entered);
			atomic_store(&g_work_sem_hook_tid, -1);
			release_cmdbuf(&e.mgr, &po_hi, hi);
			release_flag(&g_down_hook_release);
			pthread_join(th, NULL);
		} else if (mode == 4) {
			/* down_killable fails in link_and_run 2nd down_killable (skip 3) */
			atomic_store(&g_fail_work_down_skip, 3);
			atomic_store(&g_fail_next_work_down, 1);
			lh.ret = link_and_run_cmdbuf(&e.mgr, &po_hi, &lh.p);
		} else {
			/* bad aborted_cmdbuf_id (keep last so W5-D hits rc=42 restart fail before OOB) */
			atomic_store(&g_abort_bad_id, 1);
			lh.ret = link_and_run_cmdbuf(&e.mgr, &po_hi, &lh.p);
		}

		EXPECT_TRUE("P11_HIGH_PRIO_RESTARTED_DEV",
			    e.dev.state == VCMD_STATE_WORKING &&
			    atomic_load(&g_vcmd_start_cnt) >= 1 &&
			    e.dev.sw_cmdbuf_rdy_num == 1 &&
			    e.mgr.objs[bg].cmdbuf_linked == 1 &&
			    e.mgr.module_mgr[0].sem.count == 1 &&
			    e.dev.work_sem.count == 1,
			    "mode=%d ret=%ld state=%u starts=%d rdy=%u",
			    mode, lh.ret, e.dev.state, atomic_load(&g_vcmd_start_cnt),
			    e.dev.sw_cmdbuf_rdy_num);
		verify_jmp_chain_and_rdy(&e, "P11_CHAIN_OK");
		if (g_stop_on_fail && atomic_load(&g_failures) > 0)
			return;
	}
}

/* ---- Test 8: P1-2 REMOVING && po == NULL delinked by isr_process_node -> returned ---- */
static void test_p1_2_isr_reap_removing(void)
{
	struct env e;
	struct proc_obj po;
	struct file f = { 0 };
	env_init(&e);
	po_init(&po, &f);

	for (int iter = 0; iter < 20; iter++) {
		struct dma_buf db = { .size = 4096 };
		u16 id = helper_reserve(&e, &po, 10);
		prep_cmdbuf_linear(&e.mgr.objs[id], 512);
		g_next_tbl_db = &db;
		struct exchange_parameter lp = {
			.cmdbuf_id = id, .cmdbuf_size = 512, .has_end_cmd = 0,
			.slice_en = 1, .slice_num = 1,
		};
		EXPECT_TRUE("P12_LINK", link_and_run_cmdbuf(&e.mgr, &po, &lp) == 0, "l");
		EXPECT_TRUE("P12_REL", release_cmdbuf(&e.mgr, &po, id) == 0, "r");
		EXPECT_TRUE("P12_RETAINED",
			    e.mgr.objs[id].slot_state == CMDBUF_SLOT_REMOVING &&
			    e.mgr.objs[id].po == NULL &&
			    atomic_load(&db.unmap_cnt) == 1, "ret");
		if ((iter & 1) == 0) {
			/* Simulate VCMD_IRQ_ABORT -> IDLE */
			e.dev.state = VCMD_STATE_IDLE;
			down(&e.dev.work_sem);
			isr_process_node(&e.mgr, &e.mgr.nodes[id], CMDBUF_EXE_STATUS_OK);
			up(&e.dev.work_sem);
			EXPECT_TRUE("P12_REAPED_ON_IDLE",
				    e.mgr.objs[id].slot_state == CMDBUF_SLOT_FREE &&
				    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF &&
				    atomic_load(&db.unmap_cnt) == 1,
				    "iter=%d st=%u free=%d", iter, e.mgr.objs[id].slot_state,
				    e.mgr.free_obj_sema.count);
		} else {
			/* Simulate node6 linked behind id while WORKING */
			e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id;
			u16 id2 = helper_reserve(&e, &po, 10);
			prep_cmdbuf_linear(&e.mgr.objs[id2], 64);
			struct exchange_parameter lp2 = { .cmdbuf_id = id2, .cmdbuf_size = 64, .has_end_cmd = 1 };
			link_and_run_cmdbuf(&e.mgr, &po, &lp2);
			EXPECT_TRUE("P12_NOT_PREMATURELY_REAPED",
				    e.mgr.objs[id].slot_state == CMDBUF_SLOT_REMOVING &&
				    e.mgr.objs[id].cmdbuf_linked == 1,
				    "iter=%d st=%u linked=%u", iter, e.mgr.objs[id].slot_state,
				    e.mgr.objs[id].cmdbuf_linked);
			down(&e.dev.work_sem);
			isr_process_node(&e.mgr, &e.mgr.nodes[id], CMDBUF_EXE_STATUS_OK);
			up(&e.dev.work_sem);
			EXPECT_TRUE("P12_REAPED_ON_NONTAIL",
				    e.mgr.objs[id].slot_state == CMDBUF_SLOT_FREE &&
				    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF - 1 &&
				    atomic_load(&db.unmap_cnt) == 1,
				    "iter=%d st=%u free=%d", iter, e.mgr.objs[id].slot_state,
				    e.mgr.free_obj_sema.count);
			release_cmdbuf(&e.mgr, &po, id2);
			e.dev.state = VCMD_STATE_IDLE;
		}
		if (atomic_load(&g_failures) > 0)
			break;
	}
}

/* ---- Test 9: P2-3 hantrovcmd_release batches sizeTbl vunmap outside work_sem ---- */
static void test_p2_3_batch_vunmap(void)
{
	struct env e;
	struct file f = { 0 };
	env_init(&e);
	struct proc_obj *po = po_alloc(&f);
	struct dma_buf dbs[3] = { { .size = 4096 }, { .size = 4096 }, { .size = 4096 } };
	for (int i = 0; i < 3; i++) {
		u16 id = helper_reserve(&e, po, 10);
		prep_cmdbuf_linear(&e.mgr.objs[id], 512);
		g_next_tbl_db = &dbs[i];
		struct exchange_parameter lp = {
			.cmdbuf_id = id, .cmdbuf_size = 512, .has_end_cmd = 0,
			.slice_en = 1, .slice_num = 1,
		};
		EXPECT_TRUE("P23_LINK", link_and_run_cmdbuf(&e.mgr, po, &lp) == 0, "i=%d", i);
		if (i == 0)
			e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id;
	}
	struct vcmd_priv_ctx *ctx = vmalloc(sizeof(*ctx));
	ctx->vcmd_mgr = &e.mgr;
	ctx->po = po;
	f.private_data = ctx;
	atomic_store(&g_work_sem_up_cnt, 0);
	struct inode ino = { 0 };
	EXPECT_TRUE("P23_CLOSE", hantrovcmd_release(&ino, &f) == 0, "close");
	int ups = atomic_load(&g_work_sem_up_cnt);
	uint64_t last_up = atomic_load(&g_seq_work_sem_up);
	EXPECT_TRUE("P23_NO_MIDLOOP_WORKSEM_DROP",
		    ups == 2 &&
		    atomic_load(&dbs[0].unmap_cnt) == 1 &&
		    atomic_load(&dbs[1].unmap_cnt) == 1 &&
		    atomic_load(&dbs[2].unmap_cnt) == 1 &&
		    atomic_load(&dbs[0].last_unmap_seq) > last_up &&
		    atomic_load(&dbs[1].last_unmap_seq) > last_up &&
		    atomic_load(&dbs[2].last_unmap_seq) > last_up &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF &&
		    atomic_load(&g_vunmap_in_worksem_errs) == 0,
		    "ups=%d (expect 2) free=%d", ups, e.mgr.free_obj_sema.count);
}

int main(int argc, char **argv)
{
	const char *only = (argc >= 3 && strcmp(argv[1], "--only") == 0) ? argv[2] : NULL;
	g_stop_on_fail = (only != NULL);
	int fd_before = count_open_fds();
	if (!only || strcmp(only, "p06") == 0)
		test_p0_6_release_order_and_isr();
	if (!only || strcmp(only, "aba") == 0)
		test_linked_aba_and_abort_fail();
	if (!only || strcmp(only, "stress") == 0)
		test_release_vs_link_and_stress();
	if (!only || strcmp(only, "abi") == 0)
		test_abi_mode_cmpxchg();
	if (!only || strcmp(only, "p01") == 0)
		test_p0_1_tail_jmp_sync();
	if (!only || strcmp(only, "p02") == 0)
		test_p0_2_po_spinlock_barrier();
	if (!only || strcmp(only, "p11") == 0)
		test_p1_1_high_prio_restart();
	if (!only || strcmp(only, "p12") == 0)
		test_p1_2_isr_reap_removing();
	if (!only || strcmp(only, "p23") == 0)
		test_p2_3_batch_vunmap();
	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "before=%d after=%d", fd_before, fd_after);
	int fails = atomic_load(&g_failures);
	if (fails > 0) {
		printf("R8_R6_VENC_CONC_FAILED failures=%d\n", fails);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("R8_R6_VENC_CONC_SUITE_PASS fd_delta=0\n");
	return 0;
}
