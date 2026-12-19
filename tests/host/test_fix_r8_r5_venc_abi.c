// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode host test suite for VENC OS4.0.5.0 64B dual-ABI parity
 * (0017) + AXIFEFlush precedence (0018) + 48B legacy/U-3a tail-page guard.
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
#include <sys/mman.h>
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
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] != '.')
			cnt++;
	}
	closedir(d);
	return cnt;
}

typedef struct { pthread_mutex_t m; } spinlock_t;
static inline void spin_lock_init(spinlock_t *l) { pthread_mutex_init(&l->m, NULL); }
static inline void spin_lock(spinlock_t *l) { pthread_mutex_lock(&l->m); }
static inline void spin_unlock(spinlock_t *l) { pthread_mutex_unlock(&l->m); }
#define spin_lock_irqsave(l, f) do { (void)(f); pthread_mutex_lock(&(l)->m); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); pthread_mutex_unlock(&(l)->m); } while (0)
typedef struct { int dummy; } wait_queue_head_t;
struct semaphore { pthread_mutex_t m; };
static inline int down_killable(struct semaphore *s) { pthread_mutex_lock(&s->m); return 0; }
static inline void up(struct semaphore *s) { pthread_mutex_unlock(&s->m); }
static inline void wake_up_interruptible_all(wait_queue_head_t *q) { (void)q; }
#define wait_event_interruptible(q, cond) ((void)(q), (void)(cond), 0)

#define LOGLVL_ERROR 0
#define LOGLVL_WARNING 1
#define LOGLVL_INFO 2
#define LOGLVL_DEBUG 3
#define vcmd_klog(lvl, fmt, ...) ((void)(lvl))
#define venc_axife_klog(lvl, fmt, ...) ((void)(lvl))

#define HW_ID_1_0_C 0x43421001U
#define HW_ID_1_5_0 0x43421500U
#define HW_ID_1_5_5 0x43421505U
#define SLOT_SIZE_CMDBUF (512 * 4 * 4)
#define SLOT_NUM_CMDBUF 16
#define MAX_VCMD_TYPE 5
#define REG_ID2_CMDBUF_EXE_ID 27
#define CMDBUF_PRIORITY_NORMAL 0
#define CMDBUF_PRIORITY_HIGH 1
#define PROCESS_MAX_WORKLOAD (1ULL << 40)
#define OPCODE_JMP (0x19U << 27)
#define JMP_RDY(A) (((A) & 1U) << 26)
#define JMP_NEXT_LEN(A) ((A) & 0xFFFFU)

#define HANTRO_IOCH_RESERVE_CMDBUF 0xc0086b1dU
#define HANTRO_IOCH_LINK_RUN_CMDBUF 0x80086b1eU
#define HANTRO_IOCH_RELEASE_CMDBUF 0x80086b20U
#define VCMD_OS4_FLAG_PRIORITY (1U << 0)
#define VCMD_OS4_FLAG_HAS_END_CMD (1U << 1)

#define AXI_REG0_SW_HWCFG 0x00
#define AXI_REG35_SW_FLUSH_EN 0x8c

static _Atomic uint32_t g_axife_hwcfg = 0;
static _Atomic int g_axife_reads = 0;
static _Atomic int g_axife_flush_writes = 0;
static inline void iowrite32(u32 v, void __iomem *p)
{
	(void)v;
	(void)p;
	atomic_fetch_add(&g_axife_flush_writes, 1);
}
static inline u32 ioread32(const void __iomem *p)
{
	(void)p;
	int n = atomic_fetch_add(&g_axife_reads, 1);
	if (n == 0)
		return 0; /* debug print of reg35 */
	return atomic_load(&g_axife_hwcfg);
}
static inline void mdelay(unsigned long ms) { (void)ms; }

struct cmd_rreg_t { u32 opcode; u32 lsb; u32 msb; u32 padding; };
struct cmd_jmp_t { u32 opcode; u32 lsb; u32 msb; u32 id; };
struct cmd_end_t { u32 opcode; u32 padding; };
#define CMD_SET_ADDR(cmd, ba) do { (cmd)->lsb = (u32)(ba); (cmd)->msb = (u32)((u64)(ba) >> 32); } while (0)
#define CMDBUF_ID_CHECK(id) (((id) >= SLOT_NUM_CMDBUF) ? -1 : 0)

#include "venc_uapi_extracted.inc"

struct bi_list_node { void *data; struct bi_list_node *next; struct bi_list_node *prev; };
typedef struct bi_list_node bi_list_node;
struct file { void *private_data; };
struct proc_obj {
	u64 total_workload;
	spinlock_t spinlock;
	wait_queue_head_t resource_waitq;
	struct file *filp;
	u8 abi_mode;
};
struct vcmd_priv_ctx { void *vcmd_mgr; void *po; };
#define _GET_PO(filp) ((struct proc_obj *)((struct vcmd_priv_ctx *)(filp)->private_data)->po)

enum cmdbuf_slot_state {
	CMDBUF_SLOT_FREE = 0,
	CMDBUF_SLOT_RESERVED,
	CMDBUF_SLOT_LINKING,
	CMDBUF_SLOT_LINKED,
	CMDBUF_SLOT_DETACHED,
	CMDBUF_SLOT_REMOVING,
	CMDBUF_SLOT_RELEASING,
};

struct dma_buf { int dummy; };
struct iosys_map { void *vaddr; };
struct venc_sizetbl_unmap {
	struct dma_buf *dma_buf;
	struct iosys_map map;
};

struct cmdbuf_obj {
	u32 module_type;
	u32 priority;
	u32 workload;
	u64 interrupt_ctrl;
	u32 cmdbuf_size;
	u32 *cmd_va;
	u16 core_id;
	u16 cmdbuf_id;
	u8 cmdbuf_linked;
	u8 cmdbuf_need_remove;
	u8 has_jmp_cmd;
	addr_t cmd_pa;
	u32 core_mask;
	struct file *filp;
	struct proc_obj *po;
	size_t mmu_cmd_ba;
	u64 clk_rate;
	u64 timestamp;
	spinlock_t slot_lock;
	u64 slot_gen;
	u8 slot_state;
	struct {
		int slice_mode;
		struct { void *va; struct dma_buf *dma_buf; struct iosys_map map; } sizeTbl_buf;
	} slice_info;
};

struct hantrovcmd_dev {
	u32 hw_version_id;
	struct semaphore work_sem;
	addr_t reg_mem_ba;
	size_t mmu_reg_mem_ba;
	addr_t pa_trans_offset;
	u8 mmu_enable;
};
struct vcmd_module_mgr { u32 num; struct hantrovcmd_dev *dev[2]; };
typedef struct {
	u32 subsys_num;
	struct vcmd_module_mgr module_mgr[MAX_VCMD_TYPE];
	struct cmdbuf_obj objs[SLOT_NUM_CMDBUF];
	bi_list_node nodes[SLOT_NUM_CMDBUF];
	struct hantrovcmd_dev *dev_ctx;
} vcmd_mgr_t;

static _Atomic uintptr_t g_guard_lo = 0;
static _Atomic uintptr_t g_guard_hi = 0;
static _Atomic int g_pwr_get_cnt = 0;
static _Atomic int g_vunmap_cnt = 0;
static _Atomic int g_ret_cnt = 0;
static pthread_mutex_t g_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_slot_used[SLOT_NUM_CMDBUF];
static struct exchange_parameter g_last_link;

static bool hits_guard(const void *ptr, size_t n)
{
	uintptr_t lo = atomic_load(&g_guard_lo), hi = atomic_load(&g_guard_hi);
	uintptr_t a = (uintptr_t)ptr;
	if (!lo || lo >= hi)
		return false;
	if (a > UINTPTR_MAX - n)
		return true;
	return (a + n > lo) && (a < hi);
}
static unsigned long copy_from_user(void *to, const void __user *from, unsigned long n)
{
	if (!from || hits_guard(from, n))
		return n;
	memcpy(to, from, n);
	return 0;
}
static unsigned long copy_to_user(void __user *to, const void *from, unsigned long n)
{
	if (!to || hits_guard(to, n))
		return n;
	memcpy(to, from, n);
	return 0;
}
#define get_user(x, ptr) ({ int __r = (!(ptr) || hits_guard((ptr), sizeof(x))) ? -EFAULT : ((x) = *(ptr), 0); __r; })
static int hantrovcmd_ctx_power_get(struct vcmd_priv_ctx *ctx)
{
	(void)ctx;
	atomic_fetch_add(&g_pwr_get_cnt, 1);
	return 0;
}
static void dma_buf_vunmap_unlocked(struct dma_buf *db, struct iosys_map *map) { (void)db; (void)map; atomic_fetch_add(&g_vunmap_cnt, 1); }
static int acquire_cmdbuf(vcmd_mgr_t *m, u32 *id)
{
	(void)m;
	pthread_mutex_lock(&g_pool_lock);
	for (u32 i = 0; i < SLOT_NUM_CMDBUF; i++) {
		if (!g_slot_used[i]) { g_slot_used[i] = true; *id = i; pthread_mutex_unlock(&g_pool_lock); return 0; }
	}
	pthread_mutex_unlock(&g_pool_lock);
	return -1;
}
static void return_cmdbuf(vcmd_mgr_t *m, u32 id)
{
	if (id < SLOT_NUM_CMDBUF) {
		unsigned long f = 0;

		spin_lock_irqsave(&m->objs[id].slot_lock, f);
		WRITE_ONCE(m->objs[id].po, NULL);
		m->objs[id].cmdbuf_linked = 0;
		m->objs[id].cmdbuf_need_remove = 0;
		m->objs[id].slot_state = CMDBUF_SLOT_FREE;
		spin_unlock_irqrestore(&m->objs[id].slot_lock, f);
		pthread_mutex_lock(&g_pool_lock);
		g_slot_used[id] = false;
		pthread_mutex_unlock(&g_pool_lock);
	}
	atomic_fetch_add(&g_ret_cnt, 1);
}
static void reset_cmdbuf_obj(vcmd_mgr_t *m, u32 id)
{
	struct cmdbuf_obj *o = &m->objs[id];

	o->module_type = 0;
	o->priority = 0;
	o->workload = 0;
	o->interrupt_ctrl = 0;
	o->cmd_va = NULL;
	o->cmdbuf_id = (u16)id;
	o->core_id = 0xFFFF;
	o->cmdbuf_size = SLOT_SIZE_CMDBUF;
	o->cmdbuf_linked = 0;
	o->cmdbuf_need_remove = 0;
	o->has_jmp_cmd = 1;
	o->cmd_pa = 0;
	o->core_mask = 0;
	o->filp = NULL;
	o->mmu_cmd_ba = 0;
	o->clk_rate = 0;
	o->timestamp = 0;
	memset(&o->slice_info, 0, sizeof(o->slice_info));
}
static void reset_cmdbuf_node(vcmd_mgr_t *m, u32 id) { m->nodes[id].next = m->nodes[id].prev = NULL; }
static void venc_detach_sizetbl_locked(struct cmdbuf_obj *obj, struct venc_sizetbl_unmap *out);
static int dev_remove_job(vcmd_mgr_t *m, struct hantrovcmd_dev *d, bi_list_node *n,
			  struct venc_sizetbl_unmap *unmap)
{
	struct cmdbuf_obj *o = (struct cmdbuf_obj *)n->data;
	unsigned long f = 0;

	(void)d;
	spin_lock_irqsave(&o->slot_lock, f);
	venc_detach_sizetbl_locked(o, unmap);
	spin_unlock_irqrestore(&o->slot_lock, f);
	return_cmdbuf(m, o->cmdbuf_id);
	return 1;
}
static long link_and_run_cmdbuf(vcmd_mgr_t *m, struct proc_obj *po, struct exchange_parameter *p)
{
	(void)m; (void)po;
	pthread_mutex_lock(&g_pool_lock);
	g_last_link = *p;
	p->core_id = 0;
	pthread_mutex_unlock(&g_pool_lock);
	return 0;
}
static int wait_process_resource_rdy(struct proc_obj *po) { return po->total_workload <= PROCESS_MAX_WORKLOAD; }
static struct cmd_jmp_t *_get_jmp_cmd(struct cmdbuf_obj *o) { return (struct cmd_jmp_t *)((u8 *)o->cmd_va + o->cmdbuf_size - 16); }
static struct cmd_end_t *_get_end_cmd(struct cmdbuf_obj *o) { return (struct cmd_end_t *)((u8 *)o->cmd_va + o->cmdbuf_size - 8); }

#include "venc_funcs_extracted.inc"

static long dispatch_venc_ioctl(vcmd_mgr_t *vcmd_mgr, struct vcmd_priv_ctx *ctx,
				struct file *filp, unsigned int cmd, unsigned long arg)
{
	int tmp = 0;
	switch (cmd) {
#include "venc_ioctl_cases_extracted.inc"
	default:
		return -ENOTTY;
	}
	return 0;
}

int main(void)
{
	int fd_before = count_open_fds();
	long pg = sysconf(_SC_PAGESIZE);
	u8 *gm = mmap(NULL, (size_t)pg * 2U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	EXPECT_TRUE("VENC_MMAP_GUARD", gm != MAP_FAILED, "mmap failed");
	if (gm == MAP_FAILED)
		return TEST_FAIL_EXIT_CODE;
	mprotect(gm + pg, (size_t)pg, PROT_NONE);

	vcmd_mgr_t mgr;
	struct hantrovcmd_dev dev;
	struct proc_obj po;
	struct vcmd_priv_ctx ctx;
	struct file filp;
	memset(&mgr, 0, sizeof(mgr));
	memset(&dev, 0, sizeof(dev));
	memset(&po, 0, sizeof(po));
	memset(g_slot_used, 0, sizeof(g_slot_used));
	spin_lock_init(&po.spinlock);
	pthread_mutex_init(&dev.work_sem.m, NULL);
	dev.hw_version_id = HW_ID_1_5_0;
	mgr.subsys_num = 1;
	mgr.dev_ctx = &dev;
	mgr.module_mgr[0].num = 1;
	mgr.module_mgr[0].dev[0] = &dev;
	for (u32 i = 0; i < SLOT_NUM_CMDBUF; i++) {
		mgr.nodes[i].data = &mgr.objs[i];
		spin_lock_init(&mgr.objs[i].slot_lock);
		mgr.objs[i].slot_state = CMDBUF_SLOT_FREE;
	}
	ctx.vcmd_mgr = &mgr;
	ctx.po = &po;
	po.filp = &filp;
	filp.private_data = &ctx;

	/* 1. 48B legacy tail-page PROT_NONE guard */
	struct exchange_parameter *u48 = (struct exchange_parameter *)(gm + pg - 48);
	memset(u48, 0, sizeof(*u48));
	u48->module_type = 0;
	u48->cmdbuf_size = 0x2000;
	u48->priority = 0;
	u48->core_id = 0;
	u48->core_mask = 1;
	long r = dispatch_venc_ioctl(&mgr, &ctx, &filp, HANTRO_IOCH_RESERVE_CMDBUF, (unsigned long)u48);
	EXPECT_TRUE("VENC_48B_RESERVE_MMU_SAFE",
		    r == 0 && po.abi_mode == XRING_K5_VENC_ABI_LEGACY_48B &&
		    u48->cmdbuf_size == SLOT_SIZE_CMDBUF && u48->cmdbuf_id == 0 &&
		    atomic_load(&g_pwr_get_cnt) == 1,
		    "r=%ld abi=%u sz=%u id=%u pwr=%d", r, po.abi_mode, u48->cmdbuf_size,
		    u48->cmdbuf_id, atomic_load(&g_pwr_get_cnt));

	/* 2. OS4 64B with cmdbuf_id=0xFFFF returns cmdbuf_id=1 at +0x0c and cmdbuf_size=8 */
	po.abi_mode = XRING_K5_VENC_ABI_UNKNOWN;
	struct exchange_parameter_os4 u64;
	memset(&u64, 0, sizeof(u64));
	u64.module_type = 0;
	u64.cmdbuf_size = 0x2000;
	u64.cmdbuf_id = 0xFFFF;
	u64.core_mask = 1;
	u64.flags = VCMD_OS4_FLAG_PRIORITY;
	r = dispatch_venc_ioctl(&mgr, &ctx, &filp, HANTRO_IOCH_RESERVE_CMDBUF, (unsigned long)&u64);
	EXPECT_TRUE("VENC_OS4_64B_RESERVE_OK",
		    r == 0 && po.abi_mode == XRING_K5_VENC_ABI_OS4_64B &&
		    u64.cmdbuf_id == 1 && u64.cmdbuf_size == 8 &&
		    mgr.objs[1].priority == CMDBUF_PRIORITY_HIGH,
		    "r=%ld id=0x%x sz=%u", r, u64.cmdbuf_id, u64.cmdbuf_size);

	/* 3. Truncated OS4 48B returns -EFAULT without latching */
	po.abi_mode = XRING_K5_VENC_ABI_UNKNOWN;
	u64.cmdbuf_id = 0xFFFF;
	memcpy(gm + pg - 48, &u64, 48);
	atomic_store(&g_guard_lo, (uintptr_t)(gm + pg));
	atomic_store(&g_guard_hi, (uintptr_t)(gm + pg * 2));
	r = dispatch_venc_ioctl(&mgr, &ctx, &filp, HANTRO_IOCH_RESERVE_CMDBUF, (unsigned long)(gm + pg - 48));
	atomic_store(&g_guard_lo, 0);
	atomic_store(&g_guard_hi, 0);
	EXPECT_TRUE("VENC_OS4_TRUNC48_NO_LATCH",
		    r == -EFAULT && po.abi_mode == XRING_K5_VENC_ABI_UNKNOWN,
		    "r=%ld abi=%u", r, po.abi_mode);

	/* 4. Unlinked release with core_id=0xFFFF + dma_buf_vunmap_unlocked */
	int dummy_buf = 0;
	struct dma_buf dummy_db = { 0 };
	mgr.objs[1].slice_info.slice_mode = 1;
	mgr.objs[1].slice_info.sizeTbl_buf.va = &dummy_buf;
	mgr.objs[1].slice_info.sizeTbl_buf.dma_buf = &dummy_db;
	r = release_cmdbuf(&mgr, &po, 1);
	EXPECT_TRUE("VENC_RELEASE_UNLINKED_FFFF_OK",
		    r == 0 && !g_slot_used[1] && atomic_load(&g_vunmap_cnt) == 1,
		    "r=%ld used1=%d vu=%d", r, (int)g_slot_used[1], atomic_load(&g_vunmap_cnt));

	/* 5. NULL po must NOT invoke hantrovcmd_ctx_power_get */
	int pwr_before = atomic_load(&g_pwr_get_cnt);
	ctx.po = NULL;
	r = dispatch_venc_ioctl(&mgr, &ctx, &filp, HANTRO_IOCH_RESERVE_CMDBUF, 0);
	EXPECT_TRUE("VENC_NULL_PO_NO_POWER_GET",
		    r == -EINVAL && atomic_load(&g_pwr_get_cnt) == pwr_before,
		    "r=%ld pwr=%d vs %d", r, atomic_load(&g_pwr_get_cnt), pwr_before);

	/* 6. Freeze ret + WFD UFBC offsets + DVFS dirty-pad immunity */
	EXPECT_TRUE("VENC_FREEZE_RET",
		    xring_k5_venc_wait_freezing_ret(XRING_K5_VENC_ABI_OS4_64B) == 0x100 &&
		    xring_k5_venc_wait_freezing_ret(XRING_K5_VENC_ABI_LEGACY_48B) == -512,
		    "freeze ret mismatch");
	struct xring_k5_venc_wfd_offsets off;
	xring_k5_venc_wfd_cmdbuf_offsets(XRING_K5_VENC_UFBC_WREG_HEADER, &off);
	EXPECT_TRUE("VENC_WFD_UFBC", off.out_lsb == 30U && off.out_msb == 81U, "lsb=%u", off.out_lsb);
	xring_k5_venc_wfd_cmdbuf_offsets(0U, &off);
	EXPECT_TRUE("VENC_WFD_LINEAR", off.out_lsb == 20U && off.out_msb == 71U, "lsb=%u", off.out_lsb);

	struct xring_k5_vpu_dvfs_cfg dcfg;
	u32 rate = 0;
	xring_k5_venc_dvfs_defaults(&dcfg);
	xring_k5_venc_select_dvfs_rate(&dcfg, 1920, 1080, 30, 0, false, &rate);
	EXPECT_TRUE("VENC_DVFS_1080P30_MIN", rate == XRING_K5_VENC_CLK_MIN_HZ, "rate=%u", rate);
	xring_k5_venc_select_dvfs_rate(&dcfg, 1920, 1080, 30, 1, true, &rate);
	EXPECT_TRUE("VENC_DVFS_BOOST_LOWTEMP", rate == XRING_K5_VENC_LOW_TEMP_RATE_HZ, "rate=%u", rate);

	/* 7. AXIFEFlush (0018) operator precedence fix: bit31=1 completes immediately; bit31=0 times out */
	volatile u8 dummy_regs[256] = { 0 };
	EXPECT_TRUE("VENC_AXIFE_NULL", AXIFEFlush(NULL) == -1, "expected -1");
	atomic_store(&g_axife_reads, 0);
	atomic_store(&g_axife_hwcfg, 0x80000000U);
	EXPECT_TRUE("VENC_AXIFE_BIT31_DONE",
		    AXIFEFlush(dummy_regs) == 0 && atomic_load(&g_axife_reads) == 2,
		    "reads=%d", atomic_load(&g_axife_reads));
	atomic_store(&g_axife_reads, 0);
	atomic_store(&g_axife_hwcfg, 0x7fffffffU);
	EXPECT_TRUE("VENC_AXIFE_BIT31_CLEAR_TIMEOUT",
		    AXIFEFlush(dummy_regs) == -1 && atomic_load(&g_axife_reads) > 20,
		    "reads=%d", atomic_load(&g_axife_reads));

	/* 8. _set_cmds prologue RREG 0xB0010068 + padding=0 */
	u32 cbuf[32];
	memset(cbuf, 0xaa, sizeof(cbuf));
	struct cmdbuf_obj cobj;
	memset(&cobj, 0, sizeof(cobj));
	cobj.cmd_va = cbuf;
	cobj.cmdbuf_size = 128;
	cobj.has_jmp_cmd = 1;
	dev.hw_version_id = HW_ID_1_5_0;
	_set_cmds(&dev, &cobj);
	struct cmd_rreg_t *pro = (struct cmd_rreg_t *)((u8 *)cbuf + 16);
	EXPECT_TRUE("VENC_PROLOGUE_RREG",
		    pro->opcode == 0xb0010068U && pro->padding == 0U,
		    "op=0x%x pad=0x%x", pro->opcode, pro->padding);

	munmap(gm, (size_t)pg * 2U);
	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "before=%d after=%d", fd_before, fd_after);
	int fails = atomic_load(&g_failures);
	if (fails > 0) {
		printf("VENC_64B_ABI_FAILED failures=%d\n", fails);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("VENC_64B_ABI_SUITE_PASS fd_delta=0\n");
	return 0;
}
