// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode concurrency & regression suite for xring_vdec.ko:
 *   - P0-7: per-slot atomic state machine (cross-fd ABA, RELEASE vs LINK_RUN
 *     deterministic & stress, linked down_killable wakeup ABA, drop_release_cmdbufs
 *     multi-node next_node safety, owner!=NULL while LINKING, failed vcmd_abort,
 *     link_and_run_cmdbuf work_sem error unlock symmetry).
 *   - P1-05: _vcmd_process_bus_err_bh vs concurrent vcmd_pm_suspend (barrier
 *     inside isr_process_node + stochastic stress + tail !has_next + no-suspend).
 *   - P2: po->abi_mode cmpxchg latch after reserve_cmdbuf success; hantro_axife.c
 *     AXIFEFlush operator precedence fix.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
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
#define CONFIG_DEC_PM 1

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
static inline uint64_t next_seq(void) { return atomic_fetch_add(&g_seq, 1) + 1; }

typedef struct { int counter; } atomic_t;
static inline void atomic_set(atomic_t *v, int i) { __atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST); }
static inline int atomic_read(const atomic_t *v) { return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST); }
static inline int atomic_xchg(atomic_t *v, int i) { return __atomic_exchange_n(&v->counter, i, __ATOMIC_SEQ_CST); }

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

struct mutex { pthread_mutex_t m; _Atomic int depth; };
static inline void mutex_init(struct mutex *l) { pthread_mutex_init(&l->m, NULL); atomic_store(&l->depth, 0); }
static inline void mutex_lock(struct mutex *l) { pthread_mutex_lock(&l->m); atomic_fetch_add(&l->depth, 1); }
static inline void mutex_unlock(struct mutex *l) { atomic_fetch_sub(&l->depth, 1); pthread_mutex_unlock(&l->m); }

struct list_head { struct list_head *next, *prev; };
struct semaphore {
	struct list_head wait_list;
	pthread_mutex_t m;
	pthread_cond_t cv;
	int count;
	bool is_work_sem;
};

static __thread int tls_tid = 0;
static _Atomic int g_work_sem_hook_tid = -1;
static _Atomic int g_work_sem_hook_skip = 0;
static _Atomic int g_down_hook_entered = 0;
static _Atomic int g_down_hook_release = 0;
static _Atomic int g_fail_next_work_down = 0;
static _Atomic int g_fail_work_down_skip = 0;
static _Atomic int g_always_fail_work_down = 0;
static _Atomic int g_fail_next_free_down = 0;
static _Atomic int g_work_sem_down_unintr_cnt = 0;
static _Atomic int g_work_sem_down_kill_cnt = 0;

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
	if (s->is_work_sem)
		atomic_fetch_add(&g_work_sem_down_unintr_cnt, 1);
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
		atomic_fetch_add(&g_work_sem_down_kill_cnt, 1);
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
		if (atomic_load(&g_always_fail_work_down))
			return -EINTR;
		if (atomic_load(&g_fail_next_work_down)) {
			int fsk = atomic_load(&g_fail_work_down_skip);
			if (fsk > 0) {
				atomic_fetch_sub(&g_fail_work_down_skip, 1);
			} else if (atomic_exchange(&g_fail_next_work_down, 0)) {
				return -EINTR;
			}
		}
	}
	pthread_mutex_lock(&s->m);
	while (s->count <= 0)
		pthread_cond_wait(&s->cv, &s->m);
	s->count--;
	pthread_mutex_unlock(&s->m);
	if (s->is_work_sem)
		tls_work_sem_depth++;
	return 0;
}

static void up(struct semaphore *s)
{
	if (s->is_work_sem)
		tls_work_sem_depth--;
	pthread_mutex_lock(&s->m);
	s->count++;
	pthread_cond_signal(&s->cv);
	pthread_mutex_unlock(&s->m);
}

typedef struct {
	pthread_mutex_t m;
	pthread_cond_t cv;
	_Atomic int waiters;
} wait_queue_head_t;

static inline void wq_init(wait_queue_head_t *q)
{
	pthread_mutex_init(&q->m, NULL);
	pthread_cond_init(&q->cv, NULL);
	atomic_store(&q->waiters, 0);
}
static inline void wake_up_all(wait_queue_head_t *q)
{
	pthread_mutex_lock(&q->m);
	pthread_cond_broadcast(&q->cv);
	pthread_mutex_unlock(&q->m);
}
static inline void wake_up_interruptible_all(wait_queue_head_t *q) { wake_up_all(q); }
static inline bool waitqueue_active(wait_queue_head_t *q) { return atomic_load(&q->waiters) > 0; }
#define msecs_to_jiffies(ms) (((ms) / 25) ? ((ms) / 25) : 1)
#define wait_event_interruptible(q, cond) ((void)(q), (void)(cond), 0)
#define wait_event_timeout(wq, cond, timeout_ms) ({ \
	int __ret = 1; \
	struct timespec __ts; \
	clock_gettime(CLOCK_REALTIME, &__ts); \
	__ts.tv_sec += (timeout_ms) / 1000; \
	__ts.tv_nsec += ((timeout_ms) % 1000) * 1000000L; \
	if (__ts.tv_nsec >= 1000000000L) { __ts.tv_sec++; __ts.tv_nsec -= 1000000000L; } \
	pthread_mutex_lock(&(wq).m); \
	atomic_fetch_add(&(wq).waiters, 1); \
	while (!(cond)) { \
		if (pthread_cond_timedwait(&(wq).cv, &(wq).m, &__ts) == ETIMEDOUT) { \
			__ret = (cond) ? 1 : 0; \
			break; \
		} \
	} \
	atomic_fetch_sub(&(wq).waiters, 1); \
	pthread_mutex_unlock(&(wq).m); \
	__ret; \
})

#define WARN_ON(c) ((void)(c))
#define LOGLVL_ERROR 0
#define LOGLVL_WARNING 1
#define LOGLVL_INFO 2
#define LOGLVL_DEBUG 3
#define vcmd_klog(lvl, fmt, ...) ((void)(lvl))
#define vdec_pm_klog(lvl, fmt, ...) ((void)(lvl))
#define vdec_cm_klog(lvl, fmt, ...) ((void)(lvl))
#define vdec_axife_klog(lvl, fmt, ...) ((void)(lvl))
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
#define ANY_CMDBUF_ID 0xFFFF
#define MAX_VCMD_TYPE 3
#define VCMD_TYPE_DECODER 0
#define CMDBUF_PRIORITY_NORMAL 0
#define CMDBUF_PRIORITY_HIGH 1
#define CMDBUF_EXE_STATUS_OK 0
#define CMDBUF_EXE_STATUS_BUSERR 2
#define CMDBUF_EXE_STATUS_SLICE_DECODING_SUSPEND 3
#define PROCESS_MAX_WORKLOAD (1ULL << 40)
#define HW_ID_1_0_C 0x43421001U
#define HW_ID_1_5_0 0x43421500U
#define HW_ID_1_5_5 0x43421505U
#define REG_ID_CMDBUF_EXE_ID 26
#define REG_ID2_CMDBUF_EXE_ID 27
#define HWIF_VCMD_CMDBUF_EXE_ADDR 1
#define HWIF_VCMD_RDY_CMDBUF_COUNT 2
#define HWIF_VCMD_WORK_STATE 3
#define HWIF_VCMD_ABORT_MODE 4
#define HWIF_VCMD_START_TRIGGER 5
#define HW_WORK_STATE_IDLE 0
#define VCMD_REGISTER_INT_STATUS_OFFSET 0x44
#define HANTRODEC_IRQ_STAT_DEC_OFF 0x04
#define HANTRODEC_DEC_E 0x01U
#define VCMD_TIMER_BUFFER_EMPTY 0
#define VCMD_SLICE_LINE_CNT_CTRL 0
#define VCMD_SLICE_ENABLE_MASK (1U << 31)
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
#define VCD_STATUS_SLICE_READY_INT (1U << 11)
#define SUB_MOD_MAIN 1
#define ONE_SLICE_WAIT_TIME 50
#define DUMP_REGISTER_LEVEL_BRIEF_ONERROR 1
#define DUMP_VCMD_REG 1
#define DUMP_AXIFE_REG 2
#define DUMP_STATE_REG 4
#define DUMP_INTERRUPT_REG 8
#define DUMP_CORE_REG 16
#define HANTRO_AXIFE_OFFSET 0
#define AXI_REG0_SW_HWCFG 0
#define HANTRO_VCMD_IOCH_RESERVE_CMDBUF 0xc0087619U

static u32 vcmd_isr_polling = 0;
static u32 vsi_dumplvl = 0;

enum {
	VCMD_STATE_POWER_OFF = 0,
	VCMD_STATE_POWER_ON = 1,
	VCMD_STATE_IDLE = 2,
	VCMD_STATE_WORKING = 3,
};

enum link_and_run_stage { PROBE_STAGE = 0, NORMAL_STAGE = 1 };

struct cmd_jmp_t { u32 opcode; u32 lsb; u32 msb; u32 id; };

typedef struct bi_list_node {
	void *data;
	struct bi_list_node *next;
	struct bi_list_node *prev;
} bi_list_node;

typedef struct bi_list {
	bi_list_node *head;
	bi_list_node *tail;
} bi_list;

struct si_linked_node { void *data; struct si_linked_node *next; };
struct si_linked_list {
	spinlock_t spinlock;
	struct si_linked_node *head;
	struct si_linked_node *tail;
	struct si_linked_node nodes[SLOT_NUM_CMDBUF];
};
struct noncache_mem { u32 *va; addr_t pa; size_t mmu_ba; };

#include "vdec_uapi_extracted.inc"
#include "vdec_enum_extracted.inc"

struct device { int dummy; };
struct platform_device { struct device dev; void *drvdata; };
static inline void *platform_get_drvdata(struct platform_device *p) { return p ? p->drvdata : NULL; }

typedef struct {
	struct mutex pm_runtime_lock;
	struct mutex pm_lock;
	bool runtime_idled;
	struct xring_k5_vpu_dvfs_cfg dvfs_cfg;
} vdec_power_mgr;
typedef struct { struct xring_k5_vpu_dvfs_cfg dvfs_cfg; } vdec_clk_mgr;
struct hantrodec_dev { vdec_power_mgr *pm; vdec_clk_mgr *cm; };

struct inode { int dummy; };
struct file { void *private_data; };
struct vcmd_priv_ctx { void *vcmd_mgr; void *po; };
#define _GET_PO(filp) ((struct proc_obj *)((struct vcmd_priv_ctx *)(filp)->private_data)->po)

struct proc_obj {
	u64 total_workload;
	spinlock_t spinlock;
	spinlock_t job_lock;
	bi_list job_done_list;
	wait_queue_head_t resource_waitq;
	wait_queue_head_t job_waitq;
	u32 in_wait;
	u32 vcmd_get_slice_info_flags;
	u64 xplayer_iova[2];
	struct file *filp;
	u32 module_type;
	u8 abi_mode;
};

struct cmdbuf_obj {
	u32 module_type;
	u32 priority;
	u64 workload;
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
	u8 cmdbuf_processed;
	u8 has_jmp_cmd;
	u8 jmp_ie;
	u8 xring_slice_mode;
	u32 core_mask;
	u64 clk_rate;
	atomic_t need_restart;
	struct file *filp;
	struct proc_obj *po;
	void *owner;
	spinlock_t slot_lock;
	u64 slot_gen;
	u8 slot_state;
};

struct vcmd_subsys_info {
	u16 reg_off[4];
	volatile u8 *hwregs[4];
};

struct hantrovcmd_dev {
	u32 core_id;
	u32 hw_version_id;
	u64 total_workload;
	u32 abort_mode;
	u32 aborted_cmdbuf_id;
	u32 abort_waiters;
	u32 sw_cmdbuf_rdy_num;
	u32 state;
	u32 reset_count;
	u32 wdt_trigger_count;
	addr_t pa_trans_offset;
	u8 mmu_enable;
	volatile u8 *hwregs;
	u32 reg_mirror[64];
	u32 *reg_mem_va;
	struct vcmd_subsys_info *subsys_info;
	spinlock_t *spinlock;
	spinlock_t *po_spinlock;
	struct semaphore work_sem;
	wait_queue_head_t *abort_waitq;
	bi_list work_list;
};

struct vcmd_module_mgr {
	u32 num;
	struct hantrovcmd_dev *dev[2];
	struct semaphore sem;
};

typedef struct {
	int subsys_num;
	struct platform_device *platformdev;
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

static _Atomic int g_select_hook_enable = 0;
static _Atomic int g_select_hook_entered = 0;
static _Atomic int g_select_hook_release = 0;
static _Atomic int g_post_link_hook_enable = 0;
static _Atomic int g_post_link_hook_entered = 0;
static _Atomic int g_post_link_hook_release = 0;
static _Atomic int g_abort_hook_enable = 0;
static _Atomic int g_abort_hook_entered = 0;
static _Atomic int g_abort_hook_release = 0;
static _Atomic int g_isr_hook_enable = 0;
static _Atomic int g_isr_hook_entered = 0;
static _Atomic int g_isr_hook_release = 0;
static _Atomic int g_vcmd_start_cnt = 0;
static _Atomic u32 g_last_hw_rdy_count = 0;
static _Atomic uint64_t g_vcmd_start_seq = 0;
static _Atomic uint64_t g_abort_enter_seq = 0;
static _Atomic int g_force_abort_fail = 0;
static _Atomic int g_force_abort_bad_id = 0;
static _Atomic int g_force_abort_ret1_bad_id = 0;
static _Atomic u32 g_abort_target_id = 0;
static _Atomic int g_abort_in_lock_errs = 0;
static _Atomic int g_start_no_spin_errs = 0;
static _Atomic int g_force_stage1_fail = 0;
static _Atomic uint32_t g_axife_hwcfg = 0;
static _Atomic int g_axife_reads = 0;
static _Atomic int g_list_dump_errs = 0;
static _Atomic int g_last_buserr_id = -1;
static bi_list_node *g_exec_node = NULL;
static struct hantrovcmd_dev *g_auto_abort_dev = NULL;
static _Atomic int g_auto_abort_hw = 0;
static u32 enable_dev_list_check = 0;
static u8 g_vcd_regs[32];

static void check_list_insert(bi_list *l, struct cmdbuf_obj *o, const char *fn) { (void)l; (void)o; (void)fn; }
static void _set_cmds(struct hantrovcmd_dev *d, struct cmdbuf_obj *o) { (void)d; (void)o; }
static void _update_jmp_ie(struct hantrovcmd_dev *d, struct cmdbuf_obj *o) { (void)d; (void)o; }
static void real_dev_link_cmdbuf(struct hantrovcmd_dev *d, bi_list_node *p, bi_list_node *n);
static void dev_link_cmdbuf_dispatch(struct hantrovcmd_dev *d, bi_list_node *p, bi_list_node *n)
{
	real_dev_link_cmdbuf(d, p, n);
	if (n != NULL && atomic_load(&g_post_link_hook_enable)) {
		pthread_mutex_lock(&g_hook_m);
		atomic_store(&g_post_link_hook_entered, 1);
		pthread_cond_broadcast(&g_hook_cv);
		while (!atomic_load(&g_post_link_hook_release))
			pthread_cond_wait(&g_hook_cv, &g_hook_m);
		pthread_mutex_unlock(&g_hook_m);
	}
}
static void hantor_dump_all_cmdbuf_id_by_list(bi_list *l, const char *f, int ln) { (void)l; (void)f; (void)ln; atomic_fetch_add(&g_list_dump_errs, 1); }
static void hantor_dump_cmdbuf_id_by_node(bi_list_node *n, const char *f, int ln) { (void)n; (void)f; (void)ln; atomic_fetch_add(&g_list_dump_errs, 1); }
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
static bi_list_node *get_cmdbuf_node_by_addr(vcmd_mgr_t *m, struct hantrovcmd_dev *d, addr_t a) { (void)m; (void)d; (void)a; return NULL; }
static u64 calc_workload_after_node(bi_list_node *n) { (void)n; return 1; }
static void _vcmd_del_timer(struct hantrovcmd_dev *d, int t) { (void)d; (void)t; }
static void dump_brief_regs(struct hantrovcmd_dev *d, u32 m) { (void)d; (void)m; }
static bi_list_node *vcmd_get_exec_node(struct hantrovcmd_dev *d, int f)
{
	(void)d; (void)f;
	return g_exec_node;
}
static u32 vcmd_get_register_value(const void *r, u32 *m, u32 f)
{
	(void)r; (void)m;
	if (f == HWIF_VCMD_WORK_STATE)
		return HW_WORK_STATE_IDLE;
	return 0;
}
static void vcmd_set_reg_mirror(u32 *m, u32 f, u32 v) { (void)m; (void)f; (void)v; }
static void vcmd_write_register_value(const void *r, u32 *m, u32 f, u32 v)
{
	(void)r; (void)m;
	if (f == HWIF_VCMD_RDY_CMDBUF_COUNT) {
		atomic_store(&g_last_hw_rdy_count, v);
		return;
	}
	if (f == HWIF_VCMD_START_TRIGGER && v == 0) {
		atomic_store(&g_abort_enter_seq, next_seq());
		if (atomic_load(&g_auto_abort_hw) && g_auto_abort_dev) {
			g_auto_abort_dev->aborted_cmdbuf_id = atomic_load(&g_abort_target_id);
			g_auto_abort_dev->state = VCMD_STATE_IDLE;
		}
	}
}
static u32 vcmd_read_reg(const void *r, u32 off) { (void)r; (void)off; return 0; }
static void vcmd_write_reg(const void *r, u32 off, u32 v) { (void)r; (void)off; (void)v; }
static void vcmd_reset_current_asic(struct hantrovcmd_dev *d) { (void)d; }
static void abort_vcd(volatile u8 *r) { (void)r; }
static int vcmd_set_slice_param(vcmd_mgr_t *m, struct cmdbuf_obj *o) { (void)m; (void)o; return 0; }
static struct cmd_jmp_t *_get_jmp_cmd(struct cmdbuf_obj *o)
{
	return (struct cmd_jmp_t *)((u8 *)o->cmd_va + o->cmdbuf_size - sizeof(struct cmd_jmp_t));
}
static void hantrodec_pm_runtime_get(struct device *d, vdec_power_mgr *pm) { (void)d; (void)pm; }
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
	atomic_store(&g_vcmd_start_seq, next_seq());
	atomic_fetch_add(&g_vcmd_start_cnt, 1);
}
static void udelay(unsigned long us) { (void)us; }
static void mdelay(unsigned long ms) { (void)ms; }
static void usleep_range(unsigned long a, unsigned long b) { (void)a; (void)b; }
static void iowrite32(u32 v, void __iomem *p) { (void)v; (void)p; }
static u32 ioread32(const void __iomem *p)
{
	if ((const u8 *)p >= g_vcd_regs && (const u8 *)p < g_vcd_regs + sizeof(g_vcd_regs))
		return 0; /* DEC_E drained */
	atomic_fetch_add(&g_axife_reads, 1);
	return atomic_load(&g_axife_hwcfg);
}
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
static int xring_vdec_clk_mgr_update_owner_po(vdec_clk_mgr *cm, void *po, unsigned long o, u64 r)
{
	(void)cm; (void)po; (void)o; (void)r;
	return 0;
}
static void xring_vdec_clk_mgr_remove_by_po(vdec_clk_mgr *cm, void *po) { (void)cm; (void)po; }
static void unmap_slice_buf(struct device *d, struct proc_obj *po) { (void)d; (void)po; }
static void vfree(void *p)
{
	if (p && (uintptr_t)p == atomic_load(&g_watched_po)) {
		if (atomic_load(&g_isr_in_po_lock) > 0)
			atomic_store(&g_po_freed_while_isr_in_lock, 1);
		atomic_store(&g_seq_watched_po_free, next_seq());
		atomic_store(&g_watched_po, 0);
	}
	free(p);
}
static void *vmalloc(size_t sz) { return calloc(1, sz); }

/* Dispatch wrapper around verbatim real_isr_process_node() */
static int real_isr_process_node(vcmd_mgr_t *vcmd_mgr, bi_list_node *node, u32 exe_status);
static int isr_process_node_dispatch(vcmd_mgr_t *vcmd_mgr, bi_list_node *node, u32 exe_status)
{
	struct cmdbuf_obj *obj = (struct cmdbuf_obj *)node->data;
	u16 id = obj->cmdbuf_id;
	if (exe_status == CMDBUF_EXE_STATUS_BUSERR)
		atomic_store(&g_last_buserr_id, id);
	int r = real_isr_process_node(vcmd_mgr, node, exe_status);
	if (atomic_load(&g_isr_hook_enable)) {
		pthread_mutex_lock(&g_hook_m);
		atomic_store(&g_isr_hook_entered, 1);
		pthread_cond_broadcast(&g_hook_cv);
		while (!atomic_load(&g_isr_hook_release))
			pthread_cond_wait(&g_hook_cv, &g_hook_m);
		pthread_mutex_unlock(&g_hook_m);
	}
	return r;
}

static int real_vcmd_abort(struct hantrovcmd_dev *dev, u32 *aborted_id);
static int vcmd_abort_dispatch(struct hantrovcmd_dev *dev, u32 *aborted_id)
{
	if (tls_work_sem_depth != 0 || tls_spin_depth != 0)
		atomic_fetch_add(&g_abort_in_lock_errs, 1);
	int r;
	if (atomic_load(&g_force_abort_fail)) {
		if (aborted_id)
			*aborted_id = (u32)-1;
		r = -ERESTARTSYS;
	} else if (atomic_load(&g_force_abort_ret1_bad_id)) {
		unsigned long fl = 0;
		spin_lock_irqsave(dev->spinlock, fl);
		if (dev->state != VCMD_STATE_POWER_OFF)
			dev->state = VCMD_STATE_IDLE;
		spin_unlock_irqrestore(dev->spinlock, fl);
		if (aborted_id)
			*aborted_id = 0xFFFFU;
		r = 1;
	} else {
		r = real_vcmd_abort(dev, aborted_id);
		if (atomic_load(&g_force_abort_bad_id) && aborted_id)
			*aborted_id = 0xFFFFU;
	}
	if (atomic_load(&g_abort_hook_enable)) {
		pthread_mutex_lock(&g_hook_m);
		atomic_store(&g_abort_hook_entered, 1);
		pthread_cond_broadcast(&g_hook_cv);
		while (!atomic_load(&g_abort_hook_release))
			pthread_cond_wait(&g_hook_cv, &g_hook_m);
		pthread_mutex_unlock(&g_hook_m);
	}
	return r;
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-label"
#pragma GCC diagnostic ignored "-Wpointer-sign"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "vdec_conc_extracted.inc"
#pragma GCC diagnostic pop

static long dispatch_vdec_reserve(vcmd_mgr_t *vcmd_mgr, struct file *filp, unsigned long arg)
{
	long tmp = 0;
	unsigned int cmd = HANTRO_VCMD_IOCH_RESERVE_CMDBUF;
	switch (cmd) {
#include "vdec_reserve_case_extracted.inc"
	default:
		return -ENOTTY;
	}
	return 0;
}

struct env {
	vcmd_mgr_t mgr;
	struct hantrovcmd_dev dev;
	struct platform_device pdev;
	struct hantrodec_dev hdev;
	vdec_power_mgr pm;
	vdec_clk_mgr cm;
	struct vcmd_subsys_info sinfo;
	spinlock_t dev_sl;
	spinlock_t po_sl;
	wait_queue_head_t abort_wq;
	u8 hwregs[256];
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
	mutex_init(&e->pm.pm_runtime_lock);
	mutex_init(&e->pm.pm_lock);
	xring_k5_vdec_dvfs_defaults(&e->cm.dvfs_cfg);
	e->pm.dvfs_cfg = e->cm.dvfs_cfg;
	e->hdev.pm = &e->pm;
	e->hdev.cm = &e->cm;
	e->pdev.drvdata = &e->hdev;
	sema_init(&e->dev.work_sem, 1);
	e->dev.work_sem.is_work_sem = true;
	wq_init(&e->abort_wq);
	init_bi_list(&e->dev.work_list);
	e->dev.core_id = 0;
	e->dev.hw_version_id = HW_ID_1_5_0;
	e->dev.state = VCMD_STATE_IDLE;
	e->dev.hwregs = e->hwregs;
	e->dev.reg_mem_va = e->reg_mem;
	e->dev.spinlock = &e->dev_sl;
	e->dev.po_spinlock = &e->po_sl;
	e->dev.abort_waitq = &e->abort_wq;
	e->sinfo.hwregs[SUB_MOD_MAIN] = g_vcd_regs;
	e->dev.subsys_info = &e->sinfo;

	e->mgr.subsys_num = 1;
	e->mgr.platformdev = &e->pdev;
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

	atomic_store(&g_work_sem_hook_tid, -1);
	atomic_store(&g_work_sem_hook_skip, 0);
	atomic_store(&g_down_hook_entered, 0);
	atomic_store(&g_down_hook_release, 0);
	atomic_store(&g_fail_next_work_down, 0);
	atomic_store(&g_fail_work_down_skip, 0);
	atomic_store(&g_always_fail_work_down, 0);
	atomic_store(&g_fail_next_free_down, 0);
	atomic_store(&g_work_sem_down_unintr_cnt, 0);
	atomic_store(&g_work_sem_down_kill_cnt, 0);
	atomic_store(&g_select_hook_enable, 0);
	atomic_store(&g_select_hook_entered, 0);
	atomic_store(&g_select_hook_release, 0);
	atomic_store(&g_post_link_hook_enable, 0);
	atomic_store(&g_post_link_hook_entered, 0);
	atomic_store(&g_post_link_hook_release, 0);
	atomic_store(&g_abort_hook_enable, 0);
	atomic_store(&g_abort_hook_entered, 0);
	atomic_store(&g_abort_hook_release, 0);
	atomic_store(&g_isr_hook_enable, 0);
	atomic_store(&g_isr_hook_entered, 0);
	atomic_store(&g_isr_hook_release, 0);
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
	atomic_store(&g_vcmd_start_seq, 0);
	atomic_store(&g_abort_enter_seq, 0);
	atomic_store(&g_force_abort_fail, 0);
	atomic_store(&g_force_abort_bad_id, 0);
	atomic_store(&g_force_abort_ret1_bad_id, 0);
	atomic_store(&g_abort_target_id, 0);
	atomic_store(&g_abort_in_lock_errs, 0);
	atomic_store(&g_start_no_spin_errs, 0);
	atomic_store(&g_force_stage1_fail, 0);
	atomic_store(&g_auto_abort_hw, 0);
	g_auto_abort_dev = &e->dev;
	atomic_store(&g_list_dump_errs, 0);
	atomic_store(&g_last_buserr_id, -1);
	g_exec_node = NULL;
}

static void po_init(struct proc_obj *po, struct file *f)
{
	memset(po, 0, sizeof(*po));
	spin_lock_init(&po->spinlock);
	spin_lock_init(&po->job_lock);
	init_bi_list(&po->job_done_list);
	wq_init(&po->resource_waitq);
	wq_init(&po->job_waitq);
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
	atomic_store(&g_fail_next_work_down, 0);
	atomic_store(&g_fail_work_down_skip, 0);
	atomic_store(&g_always_fail_work_down, 0);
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
	atomic_store(&g_force_abort_fail, 0);
	atomic_store(&g_force_abort_bad_id, 0);
	atomic_store(&g_force_abort_ret1_bad_id, 0);
	atomic_store(&g_auto_abort_hw, 0);
}

static void prep_jmp(struct env *e, u16 id, u32 sz)
{
	memset(e->mgr.objs[id].cmd_va, 0, sz);
	e->mgr.objs[id].cmd_va[(sz - 16) / 4] = OPCODE_JMP;
}

static u16 helper_reserve_prio(struct env *e, struct proc_obj *po, void *owner, u32 wl, u32 prio)
{
	struct exchange_parameter p = { 0 };
	p.module_type = 0;
	p.priority = prio;
	p.cmdbuf_size = 512;
	p.core_mask = 1;
	p.owner = owner;
	p.interrupt_ctrl = wl;
	long r = reserve_cmdbuf(&e->mgr, po, &p);
	EXPECT_TRUE("VDEC_HELPER_RESERVE", r == 0, "r=%ld", r);
	return p.cmdbuf_id;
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

static u16 helper_reserve(struct env *e, struct proc_obj *po, void *owner, u32 wl)
{
	struct exchange_parameter p = { 0 };
	p.module_type = 0;
	p.cmdbuf_size = 512;
	p.core_mask = 1;
	p.owner = owner;
	p.interrupt_ctrl = wl;
	long r = reserve_cmdbuf(&e->mgr, po, &p);
	EXPECT_TRUE("VDEC_HELPER_RESERVE", r == 0, "r=%ld", r);
	return p.cmdbuf_id;
}

static bool verify_list_and_pool(struct env *e)
{
	bool in_w[SLOT_NUM_CMDBUF] = { false }, in_f[SLOT_NUM_CMDBUF] = { false };
	int wc = 0, fc = 0;
	down(&e->dev.work_sem);
	bi_list_node *prev = NULL, *n = e->dev.work_list.head;
	while (n) {
		if (++wc > SLOT_NUM_CMDBUF || n->prev != prev) { up(&e->dev.work_sem); return false; }
		struct cmdbuf_obj *o = (struct cmdbuf_obj *)n->data;
		if (o->cmdbuf_id >= SLOT_NUM_CMDBUF || in_w[o->cmdbuf_id] || !o->cmdbuf_linked) {
			up(&e->dev.work_sem); return false;
		}
		in_w[o->cmdbuf_id] = true;
		prev = n;
		n = n->next;
	}
	if (e->dev.work_list.tail != prev) { up(&e->dev.work_sem); return false; }
	up(&e->dev.work_sem);

	spin_lock(&e->mgr.free_obj_list.spinlock);
	struct si_linked_node *sn = e->mgr.free_obj_list.head;
	while (sn) {
		if (++fc > SLOT_NUM_CMDBUF) { spin_unlock(&e->mgr.free_obj_list.spinlock); return false; }
		struct cmdbuf_obj *o = (struct cmdbuf_obj *)sn->data;
		if (in_f[o->cmdbuf_id] || in_w[o->cmdbuf_id] || o->is_occupied) {
			spin_unlock(&e->mgr.free_obj_list.spinlock); return false;
		}
		in_f[o->cmdbuf_id] = true;
		sn = sn->next;
	}
	spin_unlock(&e->mgr.free_obj_list.spinlock);
	return true;
}

/* ---- Test 1: P1-05 bus-err BH vs concurrent vcmd_pm_suspend ---- */
struct susp_arg {
	struct env *e;
	int ret;
	uint64_t ret_seq;
};

static void *susp_worker(void *p)
{
	struct susp_arg *a = (struct susp_arg *)p;
	a->ret = vcmd_pm_suspend(&a->e->mgr);
	a->ret_seq = next_seq();
	return NULL;
}

static void *bh_worker(void *p)
{
	struct env *e = (struct env *)p;
	_vcmd_process_bus_err_bh(&e->mgr, &e->dev);
	return NULL;
}

static void setup_two_jobs(struct env *e, struct proc_obj *po, u16 *id1, u16 *id2, bool jmp_tail)
{
	*id1 = helper_reserve(e, po, NULL, 10);
	*id2 = helper_reserve(e, po, NULL, 20);
	struct exchange_parameter l1 = { .cmdbuf_id = *id1, .cmdbuf_size = 64, .has_end_cmd = 1 };
	struct exchange_parameter l2 = { .cmdbuf_id = *id2, .cmdbuf_size = 64, .has_end_cmd = jmp_tail ? 0 : 1 };
	if (jmp_tail)
		e->mgr.objs[*id2].cmd_va[(64 - 16) / 4] = OPCODE_JMP;
	link_and_run_cmdbuf(&e->mgr, po, &l1, PROBE_STAGE);
	link_and_run_cmdbuf(&e->mgr, po, &l2, PROBE_STAGE);
	g_exec_node = &e->mgr.nodes[*id1];
	atomic_store(&g_vcmd_start_cnt, 0);
	atomic_store(&g_vcmd_start_seq, 0);
	atomic_store(&g_abort_enter_seq, 0);
}

static void test_p1_05_bus_err_vs_suspend(void)
{
	struct env e;
	struct proc_obj po;
	struct file f = { 0 };

	/* 1a. Deterministic barrier: vcmd_pm_suspend enters while BH is in isr_process_node */
	env_init(&e);
	po_init(&po, &f);
	u16 id1, id2;
	setup_two_jobs(&e, &po, &id1, &id2, false);
	atomic_store(&g_isr_hook_enable, 1);

	pthread_t tbh, ts;
	pthread_create(&tbh, NULL, bh_worker, &e);
	pthread_mutex_lock(&g_hook_m);
	while (!atomic_load(&g_isr_hook_entered))
		pthread_cond_wait(&g_hook_cv, &g_hook_m);
	pthread_mutex_unlock(&g_hook_m);
	atomic_store(&g_isr_hook_enable, 0);

	/* Launch vcmd_pm_suspend while BH is unlocked inside isr_process_node */
	struct susp_arg sa = { .e = &e, .ret = -999 };
	pthread_create(&ts, NULL, susp_worker, &sa);
	/* Wait until vcmd_pm_suspend increments abort_waiters (proves it did NOT see transient IDLE!) */
	int waited = 0;
	while (waited < 2000) {
		unsigned long fl = 0;
		spin_lock_irqsave(&e.dev_sl, fl);
		u32 aw = e.dev.abort_waiters;
		spin_unlock_irqrestore(&e.dev_sl, fl);
		if (aw > 0)
			break;
		usleep(200);
		waited++;
	}
	EXPECT_TRUE("P105_SUSPEND_BLOCKED_ON_ABORT", waited < 2000, "waited=%d", waited);

	pthread_mutex_lock(&g_hook_m);
	atomic_store(&g_isr_hook_release, 1);
	pthread_cond_broadcast(&g_hook_cv);
	pthread_mutex_unlock(&g_hook_m);
	pthread_join(tbh, NULL);
	pthread_join(ts, NULL);

	EXPECT_TRUE("P105_NO_START_WHEN_SUSPENDING",
		    sa.ret == 0 && atomic_load(&g_vcmd_start_cnt) == 0 &&
		    e.dev.state == VCMD_STATE_IDLE &&
		    atomic_load(&g_last_buserr_id) == id1 &&
		    e.mgr.objs[id1].cmdbuf_linked == 0 &&
		    e.mgr.objs[id2].cmdbuf_linked == 1,
		    "sret=%d starts=%d state=%u l1=%u l2=%u",
		    sa.ret, atomic_load(&g_vcmd_start_cnt), e.dev.state,
		    e.mgr.objs[id1].cmdbuf_linked, e.mgr.objs[id2].cmdbuf_linked);

	/* 1b. No suspend, 2 jobs -> job 2 MUST restart */
	env_init(&e);
	po_init(&po, &f);
	setup_two_jobs(&e, &po, &id1, &id2, false);
	_vcmd_process_bus_err_bh(&e.mgr, &e.dev);
	EXPECT_TRUE("P105_RESTART_JOB2_NO_SUSPEND",
		    atomic_load(&g_vcmd_start_cnt) == 1 && e.dev.state == VCMD_STATE_WORKING &&
		    e.mgr.objs[id1].executing_status == CMDBUF_EXE_STATUS_BUSERR &&
		    e.mgr.objs[id2].cmdbuf_run_done == 0,
		    "starts=%d state=%u", atomic_load(&g_vcmd_start_cnt), e.dev.state);

	/* 1c. Single job (!has_next, tail JMP) -> transitions to IDLE first, delinks tail, no start */
	env_init(&e);
	po_init(&po, &f);
	u16 id0 = helper_reserve(&e, &po, NULL, 10);
	e.mgr.objs[id0].cmd_va[(64 - 16) / 4] = OPCODE_JMP;
	struct exchange_parameter l0 = { .cmdbuf_id = id0, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po, &l0, PROBE_STAGE);
	g_exec_node = &e.mgr.nodes[id0];
	atomic_store(&g_vcmd_start_cnt, 0);
	_vcmd_process_bus_err_bh(&e.mgr, &e.dev);
	EXPECT_TRUE("P105_SINGLE_TAIL_JMP_DELINKED",
		    atomic_load(&g_vcmd_start_cnt) == 0 && e.dev.state == VCMD_STATE_IDLE &&
		    e.dev.work_list.head == NULL && e.mgr.objs[id0].slot_state == CMDBUF_SLOT_DETACHED,
		    "starts=%d state=%u head=%p st=%u",
		    atomic_load(&g_vcmd_start_cnt), e.dev.state,
		    (void *)e.dev.work_list.head, e.mgr.objs[id0].slot_state);
	EXPECT_TRUE("P105_REL_DETACHED", release_cmdbuf(&e.mgr, &po, id0) == 0 &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF, "free=%d", e.mgr.free_obj_sema.count);

	/* 1d. Stochastic race: 40 rounds; if suspend returns 0, vcmd_start cannot fire without abort */
	for (int r = 0; r < 40; r++) {
		env_init(&e);
		po_init(&po, &f);
		setup_two_jobs(&e, &po, &id1, &id2, false);
		struct susp_arg s2 = { .e = &e, .ret = -999 };
		pthread_t t1, t2;
		pthread_create(&t1, NULL, bh_worker, &e);
		pthread_create(&t2, NULL, susp_worker, &s2);
		pthread_join(t1, NULL);
		pthread_join(t2, NULL);
		if (s2.ret == 0 && atomic_load(&g_vcmd_start_cnt) > 0) {
			/* Allowed ONLY if vcmd_pm_suspend returned AFTER vcmd_start and saw WORKING -> aborted */
			EXPECT_TRUE("P105_RACE_NO_POWEROFF_BEFORE_START",
				    atomic_load(&g_abort_enter_seq) > atomic_load(&g_vcmd_start_seq),
				    "r=%d start=%llu abort=%llu", r,
				    (unsigned long long)atomic_load(&g_vcmd_start_seq),
				    (unsigned long long)atomic_load(&g_abort_enter_seq));
		}
	}
}

/* ---- Test 2: P0-7 VDEC ABA, RELEASE vs LINK_RUN, drop_release_cmdbufs, unlock symmetry ---- */
struct rel_arg { struct env *e; struct proc_obj *po; u16 id; int tid; long ret; };
static void *rel_worker(void *p)
{
	struct rel_arg *a = (struct rel_arg *)p;
	tls_tid = a->tid;
	a->ret = release_cmdbuf(&a->e->mgr, a->po, a->id);
	return NULL;
}

struct link_arg { struct env *e; struct proc_obj *po; struct exchange_parameter p; int tid; long ret; };
static void *link_worker(void *p)
{
	struct link_arg *a = (struct link_arg *)p;
	tls_tid = a->tid;
	a->ret = link_and_run_cmdbuf(&a->e->mgr, a->po, &a->p, NORMAL_STAGE);
	return NULL;
}

static void test_p0_7_vdec_state_machine(void)
{
	struct env e;
	struct proc_obj po1, po2, po3;
	struct file f1 = { 0 }, f2 = { 0 }, f3 = { 0 };
	env_init(&e);
	po_init(&po1, &f1);
	po_init(&po2, &f2);
	po_init(&po3, &f3);

	/* 2a. Linked down_killable wakeup ABA via drop_release_cmdbufs(po1, NULL) */
	u16 id1 = helper_reserve(&e, &po1, (void *)0x1, 10);
	u16 id2 = helper_reserve(&e, &po2, (void *)0x2, 20);
	struct exchange_parameter l1 = { .cmdbuf_id = id1, .cmdbuf_size = 64, .has_end_cmd = 1 };
	struct exchange_parameter l2 = { .cmdbuf_id = id2, .cmdbuf_size = 64, .has_end_cmd = 1 };
	EXPECT_TRUE("VDEC_ABA_L1", link_and_run_cmdbuf(&e.mgr, &po1, &l1, NORMAL_STAGE) == 0, "l1");
	EXPECT_TRUE("VDEC_ABA_L2", link_and_run_cmdbuf(&e.mgr, &po2, &l2, NORMAL_STAGE) == 0, "l2");
	EXPECT_TRUE("VDEC_PM_LOCKS_BALANCED",
		    atomic_load(&e.pm.pm_lock.depth) == 0 &&
		    atomic_load(&e.pm.pm_runtime_lock.depth) == 0, "depth");

	atomic_store(&g_work_sem_hook_tid, 55);
	struct rel_arg ra2 = { .e = &e, .po = &po2, .id = id2, .tid = 55 };
	pthread_t th2;
	pthread_create(&th2, NULL, rel_worker, &ra2);
	pthread_mutex_lock(&g_hook_m);
	while (!atomic_load(&g_down_hook_entered))
		pthread_cond_wait(&g_hook_cv, &g_hook_m);
	pthread_mutex_unlock(&g_hook_m);
	atomic_store(&g_work_sem_hook_tid, -1);

	/* po1 closes via drop_release_cmdbufs(NULL) -> removes id1 and po2's REMOVING id2 */
	atomic_store(&g_auto_abort_hw, 1);
	down(&e.mgr.module_mgr[0].sem);
	EXPECT_TRUE("VDEC_ABA_DROP1", drop_release_cmdbufs(&e.mgr, &po1, NULL) == 0, "drop1");
	up(&e.mgr.module_mgr[0].sem);
	atomic_store(&g_auto_abort_hw, 0);
	EXPECT_TRUE("VDEC_ABA_ALL_FREE", e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF,
		    "free=%d", e.mgr.free_obj_sema.count);

	u16 held[SLOT_NUM_CMDBUF];
	int nh = 0;
	for (int k = 0; k < SLOT_NUM_CMDBUF; k++) {
		u16 g = helper_reserve(&e, &po3, (void *)0x3, 30);
		if (g == id2)
			break;
		held[nh++] = g;
	}
	struct exchange_parameter l3 = { .cmdbuf_id = id2, .cmdbuf_size = 64, .has_end_cmd = 1 };
	EXPECT_TRUE("VDEC_ABA_L3", link_and_run_cmdbuf(&e.mgr, &po3, &l3, NORMAL_STAGE) == 0, "l3");

	pthread_mutex_lock(&g_hook_m);
	atomic_store(&g_down_hook_release, 1);
	pthread_cond_broadcast(&g_hook_cv);
	pthread_mutex_unlock(&g_hook_m);
	pthread_join(th2, NULL);

	EXPECT_TRUE("VDEC_ABA_PO3_INTACT",
		    ra2.ret == 0 && e.mgr.objs[id2].po == &po3 &&
		    e.mgr.objs[id2].slot_state == CMDBUF_SLOT_LINKED &&
		    e.mgr.objs[id2].owner == (void *)0x3,
		    "r2=%ld po=%p st=%u", ra2.ret, (void *)e.mgr.objs[id2].po,
		    e.mgr.objs[id2].slot_state);
	release_cmdbuf(&e.mgr, &po3, id2);
	for (int k = 0; k < nh; k++)
		release_cmdbuf(&e.mgr, &po3, held[k]);

	/* 2b. drop_release_cmdbufs with owner != NULL across 3 linked nodes (next_node safety) */
	env_init(&e);
	po_init(&po1, &f1);
	void *ownA = (void *)0xaaa, *ownB = (void *)0xbbb;
	u16 a1 = helper_reserve(&e, &po1, ownA, 10);
	u16 b1 = helper_reserve(&e, &po1, ownB, 10);
	u16 a2 = helper_reserve(&e, &po1, ownA, 10);
	u16 a3_res = helper_reserve(&e, &po1, ownA, 15);
	struct exchange_parameter pa1 = { .cmdbuf_id = a1, .cmdbuf_size = 64, .has_end_cmd = 1 };
	struct exchange_parameter pb1 = { .cmdbuf_id = b1, .cmdbuf_size = 64, .has_end_cmd = 1 };
	struct exchange_parameter pa2 = { .cmdbuf_id = a2, .cmdbuf_size = 64, .has_end_cmd = 1 };
	link_and_run_cmdbuf(&e.mgr, &po1, &pa1, NORMAL_STAGE);
	link_and_run_cmdbuf(&e.mgr, &po1, &pb1, NORMAL_STAGE);
	link_and_run_cmdbuf(&e.mgr, &po1, &pa2, NORMAL_STAGE);
	atomic_store(&g_auto_abort_hw, 1);
	down(&e.mgr.module_mgr[0].sem);
	long dropped = drop_release_cmdbufs(&e.mgr, &po1, ownA);
	up(&e.mgr.module_mgr[0].sem);
	atomic_store(&g_auto_abort_hw, 0);
	EXPECT_TRUE("VDEC_DROP_OWNER_MULTI_NODE",
		    dropped == 2 && e.mgr.objs[a1].slot_state == CMDBUF_SLOT_FREE &&
		    e.mgr.objs[a2].slot_state == CMDBUF_SLOT_FREE &&
		    e.mgr.objs[a3_res].slot_state == CMDBUF_SLOT_FREE &&
		    e.mgr.objs[b1].slot_state == CMDBUF_SLOT_LINKED &&
		    e.dev.work_list.head == &e.mgr.nodes[b1] &&
		    e.dev.work_list.tail == &e.mgr.nodes[b1] &&
		    atomic_load(&g_list_dump_errs) == 0 && verify_list_and_pool(&e),
		    "dropped=%ld free=%d", dropped, e.mgr.free_obj_sema.count);

	/* 2c. RELEASE vs LINK_RUN deterministic cancel inside select_vcmd */
	env_init(&e);
	po_init(&po1, &f1);
	u16 idc = helper_reserve(&e, &po1, ownA, 42);
	atomic_store(&g_select_hook_enable, 1);
	struct link_arg la = {
		.e = &e, .po = &po1,
		.p = { .cmdbuf_id = idc, .cmdbuf_size = 64, .has_end_cmd = 1 },
	};
	pthread_t tl;
	pthread_create(&tl, NULL, link_worker, &la);
	pthread_mutex_lock(&g_hook_m);
	while (!atomic_load(&g_select_hook_entered))
		pthread_cond_wait(&g_hook_cv, &g_hook_m);
	pthread_mutex_unlock(&g_hook_m);
	atomic_store(&g_select_hook_enable, 0);

	long r1 = release_cmdbuf(&e.mgr, &po1, idc);
	long r2 = release_cmdbuf(&e.mgr, &po1, idc);
	pthread_mutex_lock(&g_hook_m);
	atomic_store(&g_select_hook_release, 1);
	pthread_cond_broadcast(&g_hook_cv);
	pthread_mutex_unlock(&g_hook_m);
	pthread_join(tl, NULL);
	EXPECT_TRUE("VDEC_LINKING_CANCEL_DET",
		    r1 == 0 && r2 == -1 && la.ret == -ECANCELED &&
		    e.mgr.objs[idc].slot_state == CMDBUF_SLOT_FREE &&
		    po1.total_workload == 0 && e.dev.work_list.head == NULL &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF,
		    "r1=%ld r2=%ld lr=%ld wl=%llu free=%d",
		    r1, r2, la.ret, (unsigned long long)po1.total_workload, e.mgr.free_obj_sema.count);

	/* 2d. link_and_run_cmdbuf work_sem uninit (-EINVAL) AND down_killable (-EINTR) unlock symmetry */
	env_init(&e);
	po_init(&po1, &f1);
	u16 idu = helper_reserve(&e, &po1, NULL, 10);
	e.dev.work_sem.wait_list.prev = NULL;
	e.dev.work_sem.wait_list.next = NULL;
	struct exchange_parameter lu = { .cmdbuf_id = idu, .cmdbuf_size = 64, .has_end_cmd = 1 };
	long ru = link_and_run_cmdbuf(&e.mgr, &po1, &lu, NORMAL_STAGE);
	EXPECT_TRUE("VDEC_WORKSEM_UNINIT_UNLOCKS",
		    ru == -EINVAL && atomic_load(&e.pm.pm_lock.depth) == 0 &&
		    atomic_load(&e.pm.pm_runtime_lock.depth) == 0 &&
		    e.mgr.module_mgr[0].sem.count == 1,
		    "ru=%ld pm=%d pmr=%d msem=%d", ru,
		    atomic_load(&e.pm.pm_lock.depth),
		    atomic_load(&e.pm.pm_runtime_lock.depth),
		    e.mgr.module_mgr[0].sem.count);
	e.dev.work_sem.wait_list.prev = &e.dev.work_sem.wait_list;
	e.dev.work_sem.wait_list.next = &e.dev.work_sem.wait_list;

	/* Now test real down_killable -EINTR via g_fail_next_work_down on 2nd down_killable */
	env_init(&e);
	po_init(&po1, &f1);
	u16 idu2 = helper_reserve(&e, &po1, NULL, 10);
	reset_hooks();
	atomic_store(&g_fail_work_down_skip, 1); /* skip select_vcmd free-dev probe */
	atomic_store(&g_fail_next_work_down, 1);
	struct exchange_parameter lu2 = { .cmdbuf_id = idu2, .cmdbuf_size = 64, .has_end_cmd = 1 };
	long ri = link_and_run_cmdbuf(&e.mgr, &po1, &lu2, NORMAL_STAGE);
	EXPECT_TRUE("VDEC_WORKSEM_EINTR_UNLOCKS",
		    ri == -EINTR && atomic_load(&e.pm.pm_lock.depth) == 0 &&
		    atomic_load(&e.pm.pm_runtime_lock.depth) == 0 &&
		    e.mgr.module_mgr[0].sem.count == 1 &&
		    e.dev.work_sem.count == 1 &&
		    e.mgr.objs[idu2].slot_state == CMDBUF_SLOT_RESERVED,
		    "ri=%ld pm=%d pmr=%d msem=%d wsem=%d st=%u", ri,
		    atomic_load(&e.pm.pm_lock.depth),
		    atomic_load(&e.pm.pm_runtime_lock.depth),
		    e.mgr.module_mgr[0].sem.count, e.dev.work_sem.count,
		    e.mgr.objs[idu2].slot_state);

	/* 2e. drop_release_cmdbufs(NULL) with failed vcmd_abort keeps linked node */
	env_init(&e);
	po_init(&po1, &f1);
	u16 idf = helper_reserve(&e, &po1, NULL, 10);
	struct exchange_parameter lf = { .cmdbuf_id = idf, .cmdbuf_size = 64, .has_end_cmd = 1 };
	EXPECT_TRUE("VDEC_ABORT_FAIL_LINK", link_and_run_cmdbuf(&e.mgr, &po1, &lf, NORMAL_STAGE) == 0, "lf");
	atomic_store(&g_force_abort_fail, 1);
	down(&e.mgr.module_mgr[0].sem);
	EXPECT_TRUE("VDEC_ABORT_FAIL_DROP", drop_release_cmdbufs(&e.mgr, &po1, NULL) == 0, "df");
	up(&e.mgr.module_mgr[0].sem);
	EXPECT_TRUE("VDEC_ABORT_FAIL_NODE_KEPT",
		    e.mgr.objs[idf].cmdbuf_linked == 1 &&
		    e.mgr.objs[idf].slot_state == CMDBUF_SLOT_REMOVING &&
		    e.mgr.objs[idf].po == NULL &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF - 1 &&
		    verify_list_and_pool(&e),
		    "linked=%u st=%u free=%d", e.mgr.objs[idf].cmdbuf_linked,
		    e.mgr.objs[idf].slot_state, e.mgr.free_obj_sema.count);

	/* 2f. drop_owner(owner != NULL) while cmdbuf is LINKING inside select_vcmd */
	env_init(&e);
	po_init(&po1, &f1);
	u16 ido = helper_reserve(&e, &po1, ownA, 33);
	u16 ido_b = helper_reserve(&e, &po1, ownB, 11);
	reset_hooks();
	atomic_store(&g_select_hook_enable, 1);
	la = (struct link_arg){
		.e = &e, .po = &po1, .tid = 61,
		.p = { .cmdbuf_id = ido, .cmdbuf_size = 64, .has_end_cmd = 1 },
	};
	pthread_create(&tl, NULL, link_worker, &la);
	wait_flag(&g_select_hook_entered);
	atomic_store(&g_select_hook_enable, 0);
	/* Note: link_worker holds module_mgr.sem; invoke drop_release_cmdbufs directly for LINKING */
	long dr = drop_release_cmdbufs(&e.mgr, &po1, ownA);
	release_flag(&g_select_hook_release);
	pthread_join(tl, NULL);
	EXPECT_TRUE("VDEC_DROP_OWNER_WHILE_LINKING",
		    dr >= 0 && la.ret == -ECANCELED &&
		    e.mgr.objs[ido].slot_state == CMDBUF_SLOT_FREE &&
		    e.mgr.objs[ido_b].slot_state == CMDBUF_SLOT_RESERVED &&
		    e.mgr.objs[ido_b].owner == ownB &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF - 1,
		    "dr=%ld lr=%ld st_a=%u st_b=%u free=%d", dr, la.ret,
		    e.mgr.objs[ido].slot_state, e.mgr.objs[ido_b].slot_state,
		    e.mgr.free_obj_sema.count);
	/* Also test real drop_owner() entry point (acquires module_mgr.sem) on ownB */
	EXPECT_TRUE("VDEC_DROP_OWNER_ENTRY",
		    drop_owner(&e.mgr, &po1, ownB) == 0 &&
		    e.mgr.objs[ido_b].slot_state == CMDBUF_SLOT_FREE &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF,
		    "st_b=%u free=%d", e.mgr.objs[ido_b].slot_state, e.mgr.free_obj_sema.count);

	/* 2g. True 4-thread x 300-iter cross-fd po1/po2 RELEASE vs RESERVE ABA */
	env_init(&e);
	po_init(&po1, &f1);
	po_init(&po2, &f2);
	for (int iter = 0; iter < 300; iter++) {
		u16 id = helper_reserve(&e, &po1, NULL, 5);
		pthread_t t1, t2, t3, t4;
		struct rel_arg a1 = { .e = &e, .po = &po1, .id = id };
		struct rel_arg a2 = { .e = &e, .po = &po1, .id = id };
		struct rel_arg a3 = { .e = &e, .po = &po2, .id = id }; /* cross-fd steal attempt */
		struct link_arg a4 = {
			.e = &e, .po = &po2,
			.p = { .module_type = 0, .cmdbuf_size = 512, .core_mask = 1, .interrupt_ctrl = 6 },
		};
		/* t4 reserves on po2, releases immediately after join */
		pthread_create(&t1, NULL, rel_worker, &a1);
		pthread_create(&t2, NULL, rel_worker, &a2);
		pthread_create(&t3, NULL, rel_worker, &a3);
		a4.ret = reserve_cmdbuf(&e.mgr, &po2, &a4.p);
		pthread_create(&t4, NULL, rel_worker, &(struct rel_arg){ .e = &e, .po = &po2, .id = (u16)((id + 1) % SLOT_NUM_CMDBUF) });
		pthread_join(t1, NULL);
		pthread_join(t2, NULL);
		pthread_join(t3, NULL);
		pthread_join(t4, NULL);
		/* Ensure po2's reserved slot is still owned by po2 (not stolen by po1 double-release!) */
		if (a4.ret == 0) {
			unsigned long sf = 0;
			spin_lock_irqsave(&e.mgr.objs[a4.p.cmdbuf_id].slot_lock, sf);
			bool still_po2 = (e.mgr.objs[a4.p.cmdbuf_id].po == &po2);
			spin_unlock_irqrestore(&e.mgr.objs[a4.p.cmdbuf_id].slot_lock, sf);
			if (still_po2)
				release_cmdbuf(&e.mgr, &po2, a4.p.cmdbuf_id);
		}
		EXPECT_TRUE("VDEC_CROSS_FD_4T_ABA",
			    (a1.ret == 0) + (a2.ret == 0) == 1 &&
			    a4.ret == 0 &&
			    po1.total_workload == 0 && po2.total_workload == 0 &&
			    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF,
			    "iter=%d r=%ld,%ld,%ld a4=%ld wl=%llu/%llu free=%d",
			    iter, a1.ret, a2.ret, a3.ret, a4.ret,
			    (unsigned long long)po1.total_workload,
			    (unsigned long long)po2.total_workload,
			    e.mgr.free_obj_sema.count);
	}
}

/* ---- Test 3: P2 abi_mode cmpxchg & VDEC AXIFEFlush ---- */
struct abi_arg {
	struct env *e;
	struct file *f;
	pthread_barrier_t *bar;
	bool is_os4;
	long ret;
	union {
		struct exchange_parameter r40;
		struct exchange_parameter_os4 r56;
	} buf;
};

static void *abi_worker(void *p)
{
	struct abi_arg *a = (struct abi_arg *)p;
	memset(&a->buf, 0, sizeof(a->buf));
	if (a->is_os4) {
		a->buf.r56.module_type = 0;
		a->buf.r56.cmdbuf_size = 512;
		a->buf.r56.core_mask = 1;
		a->buf.r56.interrupt_ctrl = 9;
	} else {
		a->buf.r40.module_type = 0;
		a->buf.r40.cmdbuf_size = 512;
		a->buf.r40.core_mask = 1;
		a->buf.r40.has_end_cmd = 1;
		a->buf.r40.owner = (void *)0x55a1234560UL;
		a->buf.r40.interrupt_ctrl = 9;
	}
	pthread_barrier_wait(a->bar);
	a->ret = dispatch_vdec_reserve(&a->e->mgr, a->f, (unsigned long)&a->buf);
	return NULL;
}

static void test_abi_and_axife(void)
{
	struct env e;
	struct proc_obj po;
	struct file f = { 0 };
	struct vcmd_priv_ctx ctx = { .vcmd_mgr = &e.mgr, .po = &po };
	f.private_data = &ctx;
	env_init(&e);
	po_init(&po, &f);

	struct exchange_parameter_os4 bad56 = { 0 };
	bad56.module_type = 2;
	bad56.cmdbuf_size = SLOT_SIZE_CMDBUF + 16;
	EXPECT_TRUE("P2_VDEC_ABI_FAIL_NO_LATCH_SZ",
		    dispatch_vdec_reserve(&e.mgr, &f, (unsigned long)&bad56) == -1 &&
		    READ_ONCE(po.abi_mode) == XRING_K5_VDEC_ABI_UNKNOWN,
		    "abi=%u", READ_ONCE(po.abi_mode));

	for (int r = 0; r < 40; r++) {
		WRITE_ONCE(po.abi_mode, XRING_K5_VDEC_ABI_UNKNOWN);
		pthread_barrier_t bar;
		pthread_barrier_init(&bar, NULL, 4);
		pthread_t th[4];
		struct abi_arg aa[4];
		for (int i = 0; i < 4; i++) {
			memset(&aa[i], 0, sizeof(aa[i]));
			aa[i].e = &e; aa[i].f = &f; aa[i].bar = &bar;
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
				u16 rid = (latched == XRING_K5_VDEC_ABI_OS4_56B)
					? aa[i].buf.r56.cmdbuf_id : aa[i].buf.r40.cmdbuf_id;
				EXPECT_TRUE("P2_VDEC_ABI_REL_WINNER",
					    release_cmdbuf(&e.mgr, &po, rid) == 0, "rid=%u", rid);
			} else if (aa[i].ret == -EINVAL) {
				einvals++;
			} else if (aa[i].ret == -1) {
				errs++;
			}
		}
		EXPECT_TRUE("P2_VDEC_ABI_RACE_CLEAN",
			    (latched == XRING_K5_VDEC_ABI_OS4_56B || latched == XRING_K5_VDEC_ABI_LEGACY_40B) &&
			    winners >= 1 && winners + einvals + errs == 4 &&
			    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF && po.total_workload == 0,
			    "r=%d latched=%u w=%d e=%d err=%d free=%d wl=%llu",
			    r, latched, winners, einvals, errs, e.mgr.free_obj_sema.count,
			    (unsigned long long)po.total_workload);
	}

	/* AXIFEFlush precedence fix */
	volatile unsigned char regs[256] = { 0 };
	EXPECT_TRUE("P2_VDEC_AXIFE_NULL", AXIFEFlush(NULL) == -1, "null");
	atomic_store(&g_axife_reads, 0);
	atomic_store(&g_axife_hwcfg, 0x80000000U);
	EXPECT_TRUE("P2_VDEC_AXIFE_BIT31_SET",
		    AXIFEFlush(regs) == 0 && atomic_load(&g_axife_reads) == 1,
		    "reads=%d", atomic_load(&g_axife_reads));
	atomic_store(&g_axife_reads, 0);
	atomic_store(&g_axife_hwcfg, 0x7fffffffU);
	EXPECT_TRUE("P2_VDEC_AXIFE_BIT31_CLR_TIMEOUT",
		    AXIFEFlush(regs) == -1 && atomic_load(&g_axife_reads) == 21,
		    "reads=%d", atomic_load(&g_axife_reads));
}

/* ---- Test 4: P0-1 WORKING tail-JMP cancel & rdy_num sync + prev_obj guard ---- */
static void test_p0_1_tail_jmp_sync(void)
{
	struct env e;
	struct proc_obj po;
	struct file f = { 0 };

	/* 4a. Path i: cancel in vcmd_finish_publish_linked */
	env_init(&e);
	po_init(&po, &f);
	u16 id4 = helper_reserve(&e, &po, NULL, 10);
	prep_jmp(&e, id4, 64);
	struct exchange_parameter l4 = { .cmdbuf_id = id4, .cmdbuf_size = 64, .has_end_cmd = 0 };
	EXPECT_TRUE("P01_I_L4", link_and_run_cmdbuf(&e.mgr, &po, &l4, NORMAL_STAGE) == 0, "l4");
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id4;
	e.reg_mem[REG_ID_CMDBUF_EXE_ID] = id4;

	u16 id5 = helper_reserve(&e, &po, NULL, 20);
	prep_jmp(&e, id5, 64);
	reset_hooks();
	atomic_store(&g_auto_abort_hw, 1);
	atomic_store(&g_abort_target_id, id4);
	atomic_store(&g_post_link_hook_enable, 1);
	struct link_arg la5 = {
		.e = &e, .po = &po, .tid = 31,
		.p = { .cmdbuf_id = id5, .cmdbuf_size = 64, .has_end_cmd = 0 },
	};
	pthread_t tl5;
	pthread_create(&tl5, NULL, link_worker, &la5);
	wait_flag(&g_post_link_hook_entered);
	atomic_store(&g_post_link_hook_enable, 0);
	EXPECT_TRUE("P01_I_REL5", release_cmdbuf(&e.mgr, &po, id5) == 0, "rel5");
	release_flag(&g_post_link_hook_release);
	pthread_join(tl5, NULL);
	EXPECT_TRUE("P01_I_CANCELLED_ABORTED_AND_FREED",
		    la5.ret == -ECANCELED &&
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_FREE &&
		    e.dev.work_list.tail == &e.mgr.nodes[id4] &&
		    JMP_G_RDY(_get_jmp_cmd(&e.mgr.objs[id4])->opcode) == 0 &&
		    e.dev.state == VCMD_STATE_WORKING,
		    "ret=%ld st5=%u state=%u rdy=%u", la5.ret, e.mgr.objs[id5].slot_state,
		    e.dev.state, e.dev.sw_cmdbuf_rdy_num);
	verify_jmp_chain_and_rdy(&e, "P01_I_CHAIN_AFTER_CANCEL");

	u16 id6 = helper_reserve(&e, &po, NULL, 30);
	prep_jmp(&e, id6, 64);
	struct exchange_parameter l6 = { .cmdbuf_id = id6, .cmdbuf_size = 64, .has_end_cmd = 0 };
	EXPECT_TRUE("P01_I_L6", link_and_run_cmdbuf(&e.mgr, &po, &l6, NORMAL_STAGE) == 0, "l6");
	verify_jmp_chain_and_rdy(&e, "P01_I_CHAIN_AFTER_NODE6");

	/* 4b. Path ii: cancel before 2nd down_killable (!still_linked) */
	env_init(&e);
	po_init(&po, &f);
	id4 = helper_reserve(&e, &po, NULL, 10);
	prep_jmp(&e, id4, 64);
	l4 = (struct exchange_parameter){ .cmdbuf_id = id4, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po, &l4, NORMAL_STAGE);
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id4;
	id5 = helper_reserve(&e, &po, NULL, 20);
	prep_jmp(&e, id5, 64);
	reset_hooks();
	atomic_store(&g_auto_abort_hw, 1);
	atomic_store(&g_abort_target_id, id4);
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
		    la5.ret == 0 && e.mgr.objs[id5].slot_state == CMDBUF_SLOT_FREE &&
		    e.dev.work_list.tail == &e.mgr.nodes[id4] &&
		    e.dev.state == VCMD_STATE_WORKING,
		    "ret=%ld st5=%u state=%u", la5.ret, e.mgr.objs[id5].slot_state, e.dev.state);
	verify_jmp_chain_and_rdy(&e, "P01_II_CHAIN_AFTER_CANCEL");

	/* 4c. Premature prev_obj return guard + dev_delink_job undone non-tail refusal */
	id5 = helper_reserve(&e, &po, NULL, 20);
	prep_jmp(&e, id5, 64);
	struct exchange_parameter l5 = { .cmdbuf_id = id5, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po, &l5, NORMAL_STAGE);
	release_cmdbuf(&e.mgr, &po, id5);
	id6 = helper_reserve(&e, &po, NULL, 30);
	prep_jmp(&e, id6, 64);
	l6 = (struct exchange_parameter){ .cmdbuf_id = id6, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po, &l6, NORMAL_STAGE);
	EXPECT_TRUE("P01_C_NODE5_NOT_PREMATURELY_FREED",
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_REMOVING &&
		    e.mgr.objs[id5].cmdbuf_linked == 1,
		    "st5=%u linked=%u", e.mgr.objs[id5].slot_state, e.mgr.objs[id5].cmdbuf_linked);
	down(&e.dev.work_sem);
	EXPECT_TRUE("P01_C_DELINK_REFUSED", dev_delink_job(&e.dev, &e.mgr.nodes[id5], &e.mgr) == 0, "dl");
	real_isr_process_node(&e.mgr, &e.mgr.nodes[id5], CMDBUF_EXE_STATUS_OK);
	up(&e.dev.work_sem);
	EXPECT_TRUE("P01_C_NODE5_FREED_AFTER_ISR",
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_FREE, "st5=%u", e.mgr.objs[id5].slot_state);

	/* 4d. Path i with vcmd_abort failure: keep REMOVING and unchanged rdy_num */
	env_init(&e);
	po_init(&po, &f);
	id4 = helper_reserve(&e, &po, NULL, 10);
	prep_jmp(&e, id4, 64);
	l4 = (struct exchange_parameter){ .cmdbuf_id = id4, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po, &l4, NORMAL_STAGE);
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id4;
	id5 = helper_reserve(&e, &po, NULL, 20);
	prep_jmp(&e, id5, 64);
	reset_hooks();
	atomic_store(&g_force_abort_fail, 1);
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
	EXPECT_TRUE("P01_D_ABORT_FAIL_KEEPS_REMOVING",
		    la5.ret == -ECANCELED &&
		    e.mgr.objs[id5].slot_state == CMDBUF_SLOT_REMOVING &&
		    e.dev.sw_cmdbuf_rdy_num == 1 &&
		    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF - 2,
		    "ret=%ld st5=%u rdy=%u free=%d", la5.ret, e.mgr.objs[id5].slot_state,
		    e.dev.sw_cmdbuf_rdy_num, e.mgr.free_obj_sema.count);

	EXPECT_TRUE("P01_offline_ERRS",
		    atomic_load(&g_abort_in_lock_errs) == 0 &&
		    atomic_load(&g_start_no_spin_errs) == 0,
		    "ab=%d st=%d", atomic_load(&g_abort_in_lock_errs),
		    atomic_load(&g_start_no_spin_errs));
}

/* ---- Test 5: P0-2 vcmd_abort failure + concurrent isr_process_node/proc_add_done_job ---- */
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
	real_isr_process_node(&a->e->mgr, &a->e->mgr.nodes[a->id], CMDBUF_EXE_STATUS_OK);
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

	u16 id = helper_reserve(&e, po, NULL, 10);
	prep_jmp(&e, id, 64);
	struct exchange_parameter lp = { .cmdbuf_id = id, .cmdbuf_size = 64, .has_end_cmd = 0 };
	EXPECT_TRUE("P02_LINK", link_and_run_cmdbuf(&e.mgr, po, &lp, NORMAL_STAGE) == 0, "link");

	struct vcmd_priv_ctx *ctx = vmalloc(sizeof(*ctx));
	ctx->vcmd_mgr = &e.mgr;
	ctx->po = po;
	f.private_data = ctx;
	atomic_store(&g_watched_po, (uintptr_t)po);
	atomic_store(&g_force_abort_fail, 1);
	atomic_store(&g_abort_hook_enable, 1);

	struct close_arg ca = { .f = &f, .ret = -999 };
	pthread_t tc, ti;
	pthread_create(&tc, NULL, close_worker, &ca);
	wait_flag(&g_abort_hook_entered);
	atomic_store(&g_abort_hook_enable, 0);

	atomic_store(&g_po_job_lock_hook_enable, 1);
	struct isr_node_arg ia = { .e = &e, .id = id };
	pthread_create(&ti, NULL, isr_node_worker, &ia);
	wait_flag(&g_po_job_lock_hook_entered);
	atomic_store(&g_po_job_lock_hook_enable, 0);

	release_flag(&g_abort_hook_release);
	for (int w = 0; w < 200; w++) {
		if (atomic_load(&g_po_spinlock_contend) > 0 ||
		    atomic_load(&g_seq_watched_po_free) > 0)
			break;
		usleep(200);
	}
	usleep(2000);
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
}

/* ---- Test 6: P0-3 drop_release_cmdbufs(NULL) down() + bad_cid + restart ---- */
static void test_p0_3_down_and_bad_cid(void)
{
	struct env e;
	struct proc_obj po_bg;
	struct file fb = { 0 }, fc = { 0 };

	/* 6a. owner==NULL under SIGKILL (g_always_fail_work_down=1): must NOT exit early */
	env_init(&e);
	po_init(&po_bg, &fb);
	struct proc_obj *po_c = po_alloc(&fc);
	u16 bg = helper_reserve(&e, &po_bg, NULL, 10);
	u16 cj = helper_reserve(&e, po_c, NULL, 10);
	prep_jmp(&e, bg, 64);
	prep_jmp(&e, cj, 64);
	struct exchange_parameter lbg = { .cmdbuf_id = bg, .cmdbuf_size = 64, .has_end_cmd = 0 };
	struct exchange_parameter lcj = { .cmdbuf_id = cj, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po_bg, &lbg, NORMAL_STAGE);
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = bg;
	link_and_run_cmdbuf(&e.mgr, po_c, &lcj, NORMAL_STAGE);
	u16 cres = helper_reserve(&e, po_c, NULL, 5);

	reset_hooks();
	atomic_store(&g_auto_abort_hw, 1);
	atomic_store(&g_abort_target_id, bg);
	atomic_store(&g_always_fail_work_down, 1);
	atomic_store(&g_work_sem_down_unintr_cnt, 0);
	atomic_store(&g_work_sem_down_kill_cnt, 0);
	atomic_store(&g_vcmd_start_cnt, 0);
	struct vcmd_priv_ctx *ctx = vmalloc(sizeof(*ctx));
	ctx->vcmd_mgr = &e.mgr;
	ctx->po = po_c;
	fc.private_data = ctx;
	struct inode ino = { 0 };
	int rc = hantrovcmd_release(&ino, &fc);
	EXPECT_TRUE("P03_A_SIGKILL_NO_EARLY_EXIT",
		    rc == 0 &&
		    atomic_load(&g_work_sem_down_kill_cnt) == 0 &&
		    atomic_load(&g_work_sem_down_unintr_cnt) >= 2 &&
		    e.mgr.objs[cj].po == NULL && e.mgr.objs[cj].slot_state == CMDBUF_SLOT_FREE &&
		    e.mgr.objs[cres].po == NULL && e.mgr.objs[cres].slot_state == CMDBUF_SLOT_FREE &&
		    e.dev.state == VCMD_STATE_WORKING &&
		    atomic_load(&g_vcmd_start_cnt) >= 1 &&
		    e.mgr.objs[bg].cmdbuf_linked == 1,
		    "rc=%d kill=%d unintr=%d st_cj=%u st_cr=%u dev=%u starts=%d",
		    rc, atomic_load(&g_work_sem_down_kill_cnt),
		    atomic_load(&g_work_sem_down_unintr_cnt),
		    e.mgr.objs[cj].slot_state, e.mgr.objs[cres].slot_state,
		    e.dev.state, atomic_load(&g_vcmd_start_cnt));

	/* 6b. owner!=NULL fails 2nd down_killable after vcmd_abort -> returns -EINTR & restarts dev */
	env_init(&e);
	po_init(&po_bg, &fb);
	bg = helper_reserve(&e, &po_bg, (void *)0x1, 10);
	cj = helper_reserve(&e, &po_bg, (void *)0x2, 10);
	prep_jmp(&e, bg, 64);
	prep_jmp(&e, cj, 64);
	lbg = (struct exchange_parameter){ .cmdbuf_id = bg, .cmdbuf_size = 64, .has_end_cmd = 0 };
	lcj = (struct exchange_parameter){ .cmdbuf_id = cj, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po_bg, &lbg, NORMAL_STAGE);
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = bg;
	link_and_run_cmdbuf(&e.mgr, &po_bg, &lcj, NORMAL_STAGE);
	reset_hooks();
	atomic_store(&g_auto_abort_hw, 1);
	atomic_store(&g_abort_target_id, bg);
	atomic_store(&g_fail_work_down_skip, 1); /* fail 4945, not 4862 */
	atomic_store(&g_fail_next_work_down, 1);
	atomic_store(&g_vcmd_start_cnt, 0);
	long dr = drop_owner(&e.mgr, &po_bg, (void *)0x2);
	EXPECT_TRUE("P03_B_OWNER_EINTR_RESTARTS_DEV",
		    dr == -EINTR && e.dev.state == VCMD_STATE_WORKING &&
		    atomic_load(&g_vcmd_start_cnt) >= 1 &&
		    atomic_load(&e.pm.pm_lock.depth) == 0,
		    "dr=%ld state=%u starts=%d pm=%d", dr, e.dev.state,
		    atomic_load(&g_vcmd_start_cnt), atomic_load(&e.pm.pm_lock.depth));

	/* 6c. bad_cid when owner==NULL: clears po & continues to clean later slots */
	env_init(&e);
	struct proc_obj *po_bad = po_alloc(&fc);
	u16 s1 = helper_reserve(&e, po_bad, (void *)0x11, 10);
	u16 s2 = helper_reserve(&e, po_bad, (void *)0x11, 10);
	e.mgr.objs[s1].slot_state = CMDBUF_SLOT_DETACHED;
	e.mgr.objs[s1].core_id = 99; /* bad_cid */
	e.mgr.objs[s2].slot_state = CMDBUF_SLOT_DETACHED;
	e.mgr.objs[s2].core_id = 0;  /* valid later slot */
	ctx = vmalloc(sizeof(*ctx));
	ctx->vcmd_mgr = &e.mgr;
	ctx->po = po_bad;
	fc.private_data = ctx;
	rc = hantrovcmd_release(&ino, &fc);
	EXPECT_TRUE("P03_C_BADCID_NULL_OWNER_CONTINUES",
		    rc == 0 &&
		    e.mgr.objs[s1].po == NULL && e.mgr.objs[s1].owner == NULL &&
		    e.mgr.objs[s2].po == NULL && e.mgr.objs[s2].slot_state == CMDBUF_SLOT_FREE,
		    "rc=%d s1.po=%p s2.po=%p s2.st=%u", rc,
		    (void *)e.mgr.objs[s1].po, (void *)e.mgr.objs[s2].po,
		    e.mgr.objs[s2].slot_state);

	/* 6d. vcmd_abort returns 0 with bad aborted_cmdbuf_id -> still cleans & restarts */
	env_init(&e);
	po_init(&po_bg, &fb);
	struct proc_obj *po_d = po_alloc(&fc);
	bg = helper_reserve(&e, &po_bg, NULL, 10);
	cj = helper_reserve(&e, po_d, NULL, 10);
	prep_jmp(&e, bg, 64);
	prep_jmp(&e, cj, 64);
	lbg = (struct exchange_parameter){ .cmdbuf_id = bg, .cmdbuf_size = 64, .has_end_cmd = 0 };
	lcj = (struct exchange_parameter){ .cmdbuf_id = cj, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po_bg, &lbg, NORMAL_STAGE);
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = bg;
	link_and_run_cmdbuf(&e.mgr, po_d, &lcj, NORMAL_STAGE);
	reset_hooks();
	atomic_store(&g_auto_abort_hw, 1);
	atomic_store(&g_force_abort_bad_id, 1);
	atomic_store(&g_vcmd_start_cnt, 0);
	ctx = vmalloc(sizeof(*ctx));
	ctx->vcmd_mgr = &e.mgr;
	ctx->po = po_d;
	fc.private_data = ctx;
	rc = hantrovcmd_release(&ino, &fc);
	EXPECT_TRUE("P03_D_BAD_ABORT_ID_RET0_CLEANS_AND_RESTARTS",
		    rc == 0 && e.mgr.objs[cj].slot_state == CMDBUF_SLOT_FREE &&
		    e.dev.state == VCMD_STATE_WORKING && atomic_load(&g_vcmd_start_cnt) >= 1,
		    "rc=%d st_cj=%u dev=%u starts=%d", rc, e.mgr.objs[cj].slot_state,
		    e.dev.state, atomic_load(&g_vcmd_start_cnt));

	/* 6e. bad_cid when owner!=NULL returns -EINVAL and unlocks pm_lock */
	env_init(&e);
	po_init(&po_bg, &fb);
	s1 = helper_reserve(&e, &po_bg, (void *)0x22, 10);
	e.mgr.objs[s1].slot_state = CMDBUF_SLOT_DETACHED;
	e.mgr.objs[s1].core_id = 99;
	dr = drop_owner(&e.mgr, &po_bg, (void *)0x22);
	EXPECT_TRUE("P03_E_BADCID_OWNER_RETURNS_EINVAL",
		    dr == -EINVAL && atomic_load(&e.pm.pm_lock.depth) == 0 &&
		    e.mgr.objs[s1].po == &po_bg,
		    "dr=%ld pm=%d po=%p", dr, atomic_load(&e.pm.pm_lock.depth),
		    (void *)e.mgr.objs[s1].po);

	/* 6f. vcmd_abort returns 1 (slice) with bad aborted_cmdbuf_id -> restarts & continues */
	env_init(&e);
	po_init(&po_bg, &fb);
	struct proc_obj *po_f = po_alloc(&fc);
	bg = helper_reserve(&e, &po_bg, NULL, 10);
	cj = helper_reserve(&e, po_f, NULL, 10);
	prep_jmp(&e, bg, 64);
	prep_jmp(&e, cj, 64);
	lbg = (struct exchange_parameter){ .cmdbuf_id = bg, .cmdbuf_size = 64, .has_end_cmd = 0 };
	lcj = (struct exchange_parameter){ .cmdbuf_id = cj, .cmdbuf_size = 64, .has_end_cmd = 0 };
	link_and_run_cmdbuf(&e.mgr, &po_bg, &lbg, NORMAL_STAGE);
	e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = bg;
	link_and_run_cmdbuf(&e.mgr, po_f, &lcj, NORMAL_STAGE);
	reset_hooks();
	atomic_store(&g_auto_abort_hw, 1);
	atomic_store(&g_force_abort_ret1_bad_id, 1);
	atomic_store(&g_vcmd_start_cnt, 0);
	ctx = vmalloc(sizeof(*ctx));
	ctx->vcmd_mgr = &e.mgr;
	ctx->po = po_f;
	fc.private_data = ctx;
	rc = hantrovcmd_release(&ino, &fc);
	EXPECT_TRUE("P03_F_BAD_ABORT_ID_RET1_RESTARTS_AND_DETACHES",
		    rc == 0 && e.mgr.objs[cj].po == NULL &&
		    e.mgr.objs[cj].slot_state == CMDBUF_SLOT_REMOVING &&
		    e.dev.state == VCMD_STATE_WORKING && atomic_load(&g_vcmd_start_cnt) >= 1,
		    "rc=%d po=%p st=%u dev=%u starts=%d", rc, (void *)e.mgr.objs[cj].po,
		    e.mgr.objs[cj].slot_state, e.dev.state, atomic_load(&g_vcmd_start_cnt));
}

/* ---- Test 7: P1-1 CMDBUF_PRIORITY_HIGH abort + cancel/error restarts smallest_dev ---- */
static void test_p1_1_high_prio_restart(void)
{
	for (int mode = 0; mode < 7; mode++) {
		struct env e;
		struct proc_obj po_bg, po_hi;
		struct file fb = { 0 }, fh = { 0 };
		env_init(&e);
		po_init(&po_bg, &fb);
		po_init(&po_hi, &fh);
		e.dev.abort_mode = 1;

		u16 bg = helper_reserve(&e, &po_bg, NULL, 10);
		prep_jmp(&e, bg, 64);
		struct exchange_parameter lbg = { .cmdbuf_id = bg, .cmdbuf_size = 64, .has_end_cmd = 0 };
		link_and_run_cmdbuf(&e.mgr, &po_bg, &lbg, NORMAL_STAGE);
		e.reg_mem[REG_ID_CMDBUF_EXE_ID] = bg;
		e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = bg;

		u16 hi = helper_reserve_prio(&e, &po_hi, NULL, 20, CMDBUF_PRIORITY_HIGH);
		prep_jmp(&e, hi, 64);
		reset_hooks();
		atomic_store(&g_auto_abort_hw, 1);
		atomic_store(&g_abort_target_id, bg);
		atomic_store(&g_vcmd_start_cnt, 0);

		struct link_arg lh = {
			.e = &e, .po = &po_hi, .tid = 40 + mode,
			.p = { .cmdbuf_id = hi, .cmdbuf_size = 64, .has_end_cmd = 0 },
		};
		if (mode == 0) {
			atomic_store(&g_force_abort_bad_id, 1);
			lh.ret = link_and_run_cmdbuf(&e.mgr, &po_hi, &lh.p, NORMAL_STAGE);
		} else if (mode == 1) {
			atomic_store(&g_fail_work_down_skip, 2);
			atomic_store(&g_fail_next_work_down, 1);
			lh.ret = link_and_run_cmdbuf(&e.mgr, &po_hi, &lh.p, NORMAL_STAGE);
		} else if (mode == 2) {
			atomic_store(&g_abort_hook_enable, 1);
			pthread_t th;
			pthread_create(&th, NULL, link_worker, &lh);
			wait_flag(&g_abort_hook_entered);
			atomic_store(&g_abort_hook_enable, 0);
			release_cmdbuf(&e.mgr, &po_hi, hi);
			release_flag(&g_abort_hook_release);
			pthread_join(th, NULL);
		} else if (mode == 3) {
			atomic_store(&g_post_link_hook_enable, 1);
			pthread_t th;
			pthread_create(&th, NULL, link_worker, &lh);
			wait_flag(&g_post_link_hook_entered);
			atomic_store(&g_post_link_hook_enable, 0);
			release_cmdbuf(&e.mgr, &po_hi, hi);
			release_flag(&g_post_link_hook_release);
			pthread_join(th, NULL);
		} else if (mode == 4) {
			atomic_store(&g_work_sem_hook_tid, 40 + mode);
			atomic_store(&g_work_sem_hook_skip, 3);
			pthread_t th;
			pthread_create(&th, NULL, link_worker, &lh);
			wait_flag(&g_down_hook_entered);
			atomic_store(&g_work_sem_hook_tid, -1);
			release_cmdbuf(&e.mgr, &po_hi, hi);
			release_flag(&g_down_hook_release);
			pthread_join(th, NULL);
		} else if (mode == 5) {
			atomic_store(&g_fail_work_down_skip, 3);
			atomic_store(&g_fail_next_work_down, 1);
			lh.ret = link_and_run_cmdbuf(&e.mgr, &po_hi, &lh.p, NORMAL_STAGE);
		} else {
			/* do_normal_stage1 failure (platformdev->drvdata = NULL) */
			e.pdev.drvdata = NULL;
			lh.ret = link_and_run_cmdbuf(&e.mgr, &po_hi, &lh.p, NORMAL_STAGE);
		}

		EXPECT_TRUE("P11_HIGH_PRIO_RESTARTED_DEV",
			    e.dev.state == VCMD_STATE_WORKING &&
			    atomic_load(&g_vcmd_start_cnt) >= 1 &&
			    e.dev.sw_cmdbuf_rdy_num == 1 &&
			    e.mgr.objs[bg].cmdbuf_linked == 1 &&
			    e.mgr.module_mgr[0].sem.count == 1 &&
			    e.dev.work_sem.count == 1 &&
			    atomic_load(&e.pm.pm_lock.depth) == 0 &&
			    atomic_load(&e.pm.pm_runtime_lock.depth) == 0,
			    "mode=%d ret=%ld state=%u starts=%d rdy=%u pm=%d/%d",
			    mode, lh.ret, e.dev.state, atomic_load(&g_vcmd_start_cnt),
			    e.dev.sw_cmdbuf_rdy_num, atomic_load(&e.pm.pm_lock.depth),
			    atomic_load(&e.pm.pm_runtime_lock.depth));
		verify_jmp_chain_and_rdy(&e, "P11_CHAIN_OK");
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
		u16 id = helper_reserve(&e, &po, NULL, 10);
		prep_jmp(&e, id, 64);
		struct exchange_parameter lp = { .cmdbuf_id = id, .cmdbuf_size = 64, .has_end_cmd = 0 };
		EXPECT_TRUE("P12_LINK", link_and_run_cmdbuf(&e.mgr, &po, &lp, NORMAL_STAGE) == 0, "l");
		EXPECT_TRUE("P12_REL", release_cmdbuf(&e.mgr, &po, id) == 0, "r");
		if ((iter & 1) == 0) {
			e.dev.state = VCMD_STATE_IDLE;
			down(&e.dev.work_sem);
			real_isr_process_node(&e.mgr, &e.mgr.nodes[id], CMDBUF_EXE_STATUS_OK);
			up(&e.dev.work_sem);
			EXPECT_TRUE("P12_REAPED_ON_IDLE",
				    e.mgr.objs[id].slot_state == CMDBUF_SLOT_FREE &&
				    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF,
				    "iter=%d st=%u free=%d", iter, e.mgr.objs[id].slot_state,
				    e.mgr.free_obj_sema.count);
		} else {
			e.reg_mem[REG_ID2_CMDBUF_EXE_ID] = id;
			u16 id2 = helper_reserve(&e, &po, NULL, 10);
			struct exchange_parameter lp2 = { .cmdbuf_id = id2, .cmdbuf_size = 64, .has_end_cmd = 1 };
			link_and_run_cmdbuf(&e.mgr, &po, &lp2, NORMAL_STAGE);
			EXPECT_TRUE("P12_NOT_PREMATURELY_REAPED",
				    e.mgr.objs[id].slot_state == CMDBUF_SLOT_REMOVING &&
				    e.mgr.objs[id].cmdbuf_linked == 1,
				    "iter=%d st=%u linked=%u", iter, e.mgr.objs[id].slot_state,
				    e.mgr.objs[id].cmdbuf_linked);
			down(&e.dev.work_sem);
			real_isr_process_node(&e.mgr, &e.mgr.nodes[id], CMDBUF_EXE_STATUS_OK);
			up(&e.dev.work_sem);
			EXPECT_TRUE("P12_REAPED_ON_NONTAIL",
				    e.mgr.objs[id].slot_state == CMDBUF_SLOT_FREE &&
				    e.mgr.free_obj_sema.count == SLOT_NUM_CMDBUF - 1,
				    "iter=%d st=%u free=%d", iter, e.mgr.objs[id].slot_state,
				    e.mgr.free_obj_sema.count);
			release_cmdbuf(&e.mgr, &po, id2);
			e.dev.state = VCMD_STATE_IDLE;
		}
		if (atomic_load(&g_failures) > 0)
			break;
	}
}

int main(int argc, char **argv)
{
	const char *only = (argc >= 3 && strcmp(argv[1], "--only") == 0) ? argv[2] : NULL;
	int fd_before = count_open_fds();
	if (!only || strcmp(only, "p105") == 0)
		test_p1_05_bus_err_vs_suspend();
	if (!only || strcmp(only, "p07") == 0)
		test_p0_7_vdec_state_machine();
	if (!only || strcmp(only, "abi") == 0)
		test_abi_and_axife();
	if (!only || strcmp(only, "p01") == 0)
		test_p0_1_tail_jmp_sync();
	if (!only || strcmp(only, "p02") == 0)
		test_p0_2_po_spinlock_barrier();
	if (!only || strcmp(only, "p03") == 0)
		test_p0_3_down_and_bad_cid();
	if (!only || strcmp(only, "p11") == 0)
		test_p1_1_high_prio_restart();
	if (!only || strcmp(only, "p12") == 0)
		test_p1_2_isr_reap_removing();
	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "before=%d after=%d", fd_before, fd_after);
	int fails = atomic_load(&g_failures);
	if (fails > 0) {
		printf("R8_R6_VDEC_CONC_FAILED failures=%d\n", fails);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("R8_R6_VDEC_CONC_SUITE_PASS fd_delta=0\n");
	return 0;
}
