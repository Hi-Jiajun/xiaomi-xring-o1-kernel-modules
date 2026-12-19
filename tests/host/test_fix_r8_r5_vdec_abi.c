// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode host test suite for VDEC OS4.0.5.0 56B dual-ABI parity
 * and legacy/U-3a 40B compatibility (xring_vdec.ko).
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
struct semaphore { pthread_mutex_t m; int fail_down; };
static inline int down_killable(struct semaphore *s)
{
	if (s->fail_down)
		return -EINTR;
	pthread_mutex_lock(&s->m);
	return 0;
}
static inline void up(struct semaphore *s) { pthread_mutex_unlock(&s->m); }

static _Atomic int g_wait_res_intr = 0;
static _Atomic int g_wake_res_cnt = 0;
static inline void wake_up_interruptible_all(wait_queue_head_t *q)
{
	(void)q;
	atomic_fetch_add(&g_wake_res_cnt, 1);
}
#define wait_event_interruptible(q, cond) \
	(atomic_load(&g_wait_res_intr) ? -ERESTARTSYS : ((void)(q), (void)(cond), 0))

#define LOGLVL_ERROR 0
#define LOGLVL_WARNING 1
#define LOGLVL_INFO 2
#define LOGLVL_DEBUG 3
#define vcmd_klog(lvl, fmt, ...) ((void)(lvl))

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
#define VCMD_INTR_INTERVAL 1000000ULL

#define OPCODE_JMP (0x19U << 27)
#define JMP_RDY(A) (((A) & 1U) << 26)
#define JMP_IE(A) (((A) & 1U) << 25)
#define JMP_G_IE(A) (((A) >> 25) & 1U)
#define JMP_NEXT_LEN(A) ((A) & 0xFFFFU)

struct cmd_rreg_t { u32 opcode; u32 lsb; u32 msb; u32 padding; };
struct cmd_jmp_t { u32 opcode; u32 lsb; u32 msb; u32 id; };
struct cmd_end_t { u32 opcode; u32 padding; };

#define CMD_SET_ADDR(cmd, ba) do { \
	(cmd)->lsb = (u32)(ba); \
	(cmd)->msb = (u32)((u64)(ba) >> 32); \
} while (0)

#define CMDBUF_ID_CHECK(id) (((id) >= SLOT_NUM_CMDBUF) ? -1 : 0)

#define HANTRO_VCMD_IOCH_RESERVE_CMDBUF 0xc0087619U
#define HANTRO_VCMD_IOCH_LINK_RUN_CMDBUF 0xc008761aU
#define HANTRO_VCMD_IOCH_RELEASE_CMDBUF 0x8008761cU

enum link_and_run_stage { PROBE_STAGE = 0, NORMAL_STAGE = 1 };

#include "vdec_uapi_extracted.inc"

struct bi_list_node {
	void *data;
	struct bi_list_node *next;
	struct bi_list_node *prev;
};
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

struct cmdbuf_obj {
	u32 module_type;
	u32 priority;
	u64 workload;
	u64 interrupt_ctrl;
	u32 cmdbuf_size;
	u32 *cmd_va;
	u16 core_id;
	u16 cmdbuf_id;
	u8 cmdbuf_linked;
	u8 cmdbuf_need_remove;
	u8 has_jmp_cmd;
	u8 jmp_ie;
	addr_t cmd_pa;
	u32 core_mask;
	struct file *filp;
	struct proc_obj *po;
	void *owner;
	size_t mmu_cmd_ba;
	u64 clk_rate;
	spinlock_t slot_lock;
	u64 slot_gen;
	u8 slot_state;
};

struct hantrovcmd_dev {
	u32 hw_version_id;
	struct semaphore work_sem;
	u64 duration;
	addr_t reg_mem_ba;
	size_t mmu_reg_mem_ba;
	addr_t pa_trans_offset;
	u8 mmu_enable;
};

struct vcmd_module_mgr {
	u32 num;
	struct hantrovcmd_dev *dev[2];
};

struct platform_device { void *drvdata; };
typedef struct { struct xring_k5_vpu_dvfs_cfg dvfs_cfg; } vdec_clk_mgr;
typedef struct { struct xring_k5_vpu_dvfs_cfg dvfs_cfg; } vdec_power_mgr;
struct hantrodec_dev { vdec_power_mgr *pm; vdec_clk_mgr *cm; };

static inline void *platform_get_drvdata(struct platform_device *pdev)
{
	return pdev ? pdev->drvdata : NULL;
}

typedef struct {
	int subsys_num;
	struct platform_device *platformdev;
	struct vcmd_module_mgr module_mgr[MAX_VCMD_TYPE];
	struct cmdbuf_obj objs[SLOT_NUM_CMDBUF];
	bi_list_node nodes[SLOT_NUM_CMDBUF];
	struct hantrovcmd_dev *dev_ctx;
} vcmd_mgr_t;

static _Atomic uintptr_t g_guard_lo = 0;
static _Atomic uintptr_t g_guard_hi = 0;
static _Atomic int g_fail_copy_to_user = 0;
static _Atomic int g_fail_get_user = 0;
static _Atomic int g_fail_acquire_cmdbuf = 0;
static _Atomic int g_return_cmdbuf_cnt = 0;
static _Atomic int g_dev_remove_cnt = 0;
static _Atomic int g_update_owner_cnt = 0;
static _Atomic unsigned long g_last_owner = 0;
static _Atomic uint64_t g_last_owner_rate = 0;
static _Atomic int g_link_run_calls = 0;
static pthread_mutex_t g_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_slot_used[SLOT_NUM_CMDBUF];
static struct exchange_parameter g_last_link_param;
static u16 g_link_out_core_id = 0;
static long g_link_run_ret = 0;

static bool hits_guard(const void *ptr, size_t n)
{
	uintptr_t lo = atomic_load(&g_guard_lo);
	uintptr_t hi = atomic_load(&g_guard_hi);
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
	if (atomic_load(&g_fail_copy_to_user) || !to || hits_guard(to, n))
		return n;
	memcpy(to, from, n);
	return 0;
}

#define get_user(x, ptr) ({ \
	int __r = 0; \
	if (atomic_load(&g_fail_get_user) || !(ptr) || hits_guard((ptr), sizeof(x))) \
		__r = -EFAULT; \
	else \
		(x) = *(ptr); \
	__r; \
})

static int acquire_cmdbuf(vcmd_mgr_t *mgr, u32 *id)
{
	(void)mgr;
	if (atomic_load(&g_fail_acquire_cmdbuf))
		return -1;
	pthread_mutex_lock(&g_pool_lock);
	for (u32 i = 0; i < SLOT_NUM_CMDBUF; i++) {
		if (!g_slot_used[i]) {
			g_slot_used[i] = true;
			*id = i;
			pthread_mutex_unlock(&g_pool_lock);
			return 0;
		}
	}
	pthread_mutex_unlock(&g_pool_lock);
	return -1;
}

static void return_cmdbuf(vcmd_mgr_t *mgr, u32 id)
{
	if (id < SLOT_NUM_CMDBUF) {
		unsigned long f = 0;

		spin_lock_irqsave(&mgr->objs[id].slot_lock, f);
		WRITE_ONCE(mgr->objs[id].po, NULL);
		mgr->objs[id].owner = NULL;
		mgr->objs[id].cmdbuf_linked = 0;
		mgr->objs[id].cmdbuf_need_remove = 0;
		mgr->objs[id].slot_state = CMDBUF_SLOT_FREE;
		spin_unlock_irqrestore(&mgr->objs[id].slot_lock, f);
		pthread_mutex_lock(&g_pool_lock);
		g_slot_used[id] = false;
		pthread_mutex_unlock(&g_pool_lock);
	}
	atomic_fetch_add(&g_return_cmdbuf_cnt, 1);
}

static void reset_cmdbuf_obj(vcmd_mgr_t *mgr, u32 id)
{
	struct cmdbuf_obj *obj = &mgr->objs[id];

	obj->module_type = 0;
	obj->priority = 0;
	obj->workload = 0;
	obj->interrupt_ctrl = 0;
	obj->cmd_va = NULL;
	obj->cmdbuf_id = (u16)id;
	obj->core_id = 0xFFFF;
	obj->cmdbuf_size = SLOT_SIZE_CMDBUF;
	obj->cmdbuf_linked = 0;
	obj->cmdbuf_need_remove = 0;
	obj->has_jmp_cmd = 1;
	obj->jmp_ie = 0;
	obj->cmd_pa = 0;
	obj->core_mask = 0;
	obj->filp = NULL;
	obj->owner = NULL;
	obj->mmu_cmd_ba = 0;
	obj->clk_rate = 0;
}

static void reset_cmdbuf_node(vcmd_mgr_t *mgr, u32 id)
{
	mgr->nodes[id].next = NULL;
	mgr->nodes[id].prev = NULL;
}

static int dev_remove_job(vcmd_mgr_t *mgr, struct hantrovcmd_dev *dev, bi_list_node *node)
{
	(void)dev;
	atomic_fetch_add(&g_dev_remove_cnt, 1);
	return_cmdbuf(mgr, ((struct cmdbuf_obj *)node->data)->cmdbuf_id);
	return 0;
}

static int xring_vdec_clk_mgr_update_owner_po(vdec_clk_mgr *cm, void *po,
					      unsigned long owner, u64 clk_rate)
{
	(void)cm;
	(void)po;
	atomic_fetch_add(&g_update_owner_cnt, 1);
	atomic_store(&g_last_owner, owner);
	atomic_store(&g_last_owner_rate, clk_rate);
	return 0;
}

static long link_and_run_cmdbuf(vcmd_mgr_t *mgr, struct proc_obj *po,
				struct exchange_parameter *param,
				enum link_and_run_stage stage)
{
	(void)mgr;
	(void)po;
	(void)stage;
	pthread_mutex_lock(&g_pool_lock);
	g_last_link_param = *param;
	param->core_id = g_link_out_core_id;
	long r = g_link_run_ret;
	pthread_mutex_unlock(&g_pool_lock);
	atomic_fetch_add(&g_link_run_calls, 1);
	return r;
}

static int wait_process_resource_rdy(struct proc_obj *po)
{
	return po->total_workload <= PROCESS_MAX_WORKLOAD;
}

static struct cmd_jmp_t *_get_jmp_cmd(struct cmdbuf_obj *obj)
{
	u8 *p = (u8 *)obj->cmd_va;

	return (struct cmd_jmp_t *)(p + obj->cmdbuf_size - sizeof(struct cmd_jmp_t));
}

static struct cmd_end_t *_get_end_cmd(struct cmdbuf_obj *obj)
{
	u8 *p = (u8 *)obj->cmd_va;

	return (struct cmd_end_t *)(p + obj->cmdbuf_size - sizeof(struct cmd_end_t));
}

#include "vdec_funcs_extracted.inc"

static long dispatch_vdec_ioctl(vcmd_mgr_t *vcmd_mgr, struct file *filp,
				unsigned int cmd, unsigned long arg)
{
	long tmp = 0;

	switch (cmd) {
#include "vdec_ioctl_cases_extracted.inc"
	default:
		return -ENOTTY;
	}
	return 0;
}

static void init_env(vcmd_mgr_t *mgr, struct hantrovcmd_dev *dev,
		     struct platform_device *pdev, struct hantrodec_dev *hdev,
		     vdec_clk_mgr *cm, vdec_power_mgr *pm, u32 hw_ver)
{
	memset(mgr, 0, sizeof(*mgr));
	memset(dev, 0, sizeof(*dev));
	memset(pdev, 0, sizeof(*pdev));
	memset(hdev, 0, sizeof(*hdev));
	memset(cm, 0, sizeof(*cm));
	memset(pm, 0, sizeof(*pm));
	memset(g_slot_used, 0, sizeof(g_slot_used));
	atomic_store(&g_wait_res_intr, 0);
	atomic_store(&g_wake_res_cnt, 0);
	atomic_store(&g_fail_copy_to_user, 0);
	atomic_store(&g_fail_get_user, 0);
	atomic_store(&g_fail_acquire_cmdbuf, 0);
	atomic_store(&g_return_cmdbuf_cnt, 0);
	atomic_store(&g_dev_remove_cnt, 0);
	atomic_store(&g_update_owner_cnt, 0);
	atomic_store(&g_last_owner, 0);
	atomic_store(&g_last_owner_rate, 0);
	atomic_store(&g_link_run_calls, 0);
	g_link_out_core_id = 0;
	g_link_run_ret = 0;

	xring_k5_vdec_dvfs_defaults(&cm->dvfs_cfg);
	pm->dvfs_cfg = cm->dvfs_cfg;
	hdev->cm = cm;
	hdev->pm = pm;
	pdev->drvdata = hdev;

	dev->hw_version_id = hw_ver;
	pthread_mutex_init(&dev->work_sem.m, NULL);
	dev->reg_mem_ba = 0x1fc000ULL;
	dev->mmu_reg_mem_ba = 0x801fc000ULL;
	dev->mmu_enable = 1;

	mgr->subsys_num = 1;
	mgr->dev_ctx = dev;
	mgr->platformdev = pdev;
	mgr->module_mgr[2].num = 1;
	mgr->module_mgr[2].dev[0] = dev;
	for (u32 i = 0; i < SLOT_NUM_CMDBUF; i++) {
		mgr->nodes[i].data = &mgr->objs[i];
		spin_lock_init(&mgr->objs[i].slot_lock);
		mgr->objs[i].slot_state = CMDBUF_SLOT_FREE;
	}
}

struct mt_arg {
	vcmd_mgr_t *mgr;
	struct file *filp;
	int tid;
	int ok;
};

static void *mt_os4_worker(void *p)
{
	struct mt_arg *a = (struct mt_arg *)p;

	a->ok = 1;
	for (int iter = 0; iter < 50; iter++) {
		struct exchange_parameter_os4 req;

		memset(&req, 0, sizeof(req));
		req.owner = 0x7f10000000ULL + (u64)a->tid * 0x100ULL;
		req.interrupt_ctrl = 1920ULL * 1080ULL;
		req.module_type = 2;
		req.cmdbuf_size = 0x2000;
		req.core_mask = 1;
		req.flags = VDEC_VCMD_OS4_FLAG_PRIORITY;
		req.clk_info.width = 1920;
		req.clk_info.height = 1080;
		req.clk_info.fps = 60;
		req.pad[0] = 0xaa;
		long r = dispatch_vdec_ioctl(a->mgr, a->filp,
					     HANTRO_VCMD_IOCH_RESERVE_CMDBUF,
					     (unsigned long)&req);
		if (r != 0 || req.cmdbuf_size != 8 || req.cmdbuf_id >= SLOT_NUM_CMDBUF ||
		    req.pad[0] != 0) {
			a->ok = 0;
			return NULL;
		}
		u16 id = req.cmdbuf_id;
		r = dispatch_vdec_ioctl(a->mgr, a->filp,
					HANTRO_VCMD_IOCH_RELEASE_CMDBUF,
					(unsigned long)&id);
		if (r != 0) {
			a->ok = 0;
			return NULL;
		}
	}
	return NULL;
}

int main(void)
{
	int fd_before = count_open_fds();
	long pg = sysconf(_SC_PAGESIZE);
	u8 *guard_map = mmap(NULL, (size_t)pg * 2U, PROT_READ | PROT_WRITE,
			     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	EXPECT_TRUE("VDEC_MMAP_GUARD", guard_map != MAP_FAILED && pg >= 4096, "pg=%ld", pg);
	if (guard_map == MAP_FAILED)
		return TEST_FAIL_EXIT_CODE;
	EXPECT_TRUE("VDEC_MPROTECT_GUARD",
		    mprotect(guard_map + pg, (size_t)pg, PROT_NONE) == 0, "errno=%d", errno);

	/* 1. Detector truth table */
	{
		u8 raw[40];
		struct exchange_parameter leg;
		struct exchange_parameter_os4 os4;

		EXPECT_TRUE("VDEC_DETECT_NULL",
			    xring_k5_vdec_detect_exchange_abi(NULL) == XRING_K5_VDEC_ABI_UNKNOWN,
			    "expected UNKNOWN");

		memset(&leg, 0, sizeof(leg));
		leg.module_type = 2;
		leg.cmdbuf_size = 0x2000;
		leg.core_id = 0;
		leg.core_mask = 1;
		leg.has_end_cmd = 1;
		leg.owner = (void *)0x55a1234560UL;
		memcpy(raw, &leg, 40);
		EXPECT_TRUE("VDEC_DETECT_U3A_40B",
			    xring_k5_vdec_detect_exchange_abi(raw) == XRING_K5_VDEC_ABI_LEGACY_40B,
			    "got=%u", xring_k5_vdec_detect_exchange_abi(raw));

		/* Legacy with core_id=0, core_mask=0x2000, owner=0 */
		leg.core_mask = 0x2000;
		leg.owner = NULL;
		memcpy(raw, &leg, 40);
		EXPECT_TRUE("VDEC_DETECT_LEG_CID0_MASK2000",
			    xring_k5_vdec_detect_exchange_abi(raw) == XRING_K5_VDEC_ABI_LEGACY_40B,
			    "got=%u", xring_k5_vdec_detect_exchange_abi(raw));

		/* Legacy with core_id=2, core_mask=0x0001 */
		leg.core_id = 2;
		leg.core_mask = 1;
		memcpy(raw, &leg, 40);
		EXPECT_TRUE("VDEC_DETECT_LEG_CID2_MASK1",
			    xring_k5_vdec_detect_exchange_abi(raw) == XRING_K5_VDEC_ABI_LEGACY_40B,
			    "got=%u", xring_k5_vdec_detect_exchange_abi(raw));

		/* Legacy with core_id=2, core_mask=0xFFFF */
		leg.core_mask = 0xFFFF;
		memcpy(raw, &leg, 40);
		EXPECT_TRUE("VDEC_DETECT_LEG_CID2_MASKFFFF",
			    xring_k5_vdec_detect_exchange_abi(raw) == XRING_K5_VDEC_ABI_LEGACY_40B,
			    "got=%u", xring_k5_vdec_detect_exchange_abi(raw));

		/* OS4 libvpudec.so */
		memset(&os4, 0, sizeof(os4));
		os4.owner = 0x7f12345678ULL;
		os4.interrupt_ctrl = 1080ULL * 2340ULL;
		os4.module_type = 2;
		os4.cmdbuf_size = 0x2000;
		os4.cmdbuf_id = 0;
		os4.core_id = 0;
		os4.core_mask = 1;
		os4.flags = 0;
		memcpy(raw, &os4, 40);
		EXPECT_TRUE("VDEC_DETECT_OS4_VCD",
			    xring_k5_vdec_detect_exchange_abi(raw) == XRING_K5_VDEC_ABI_OS4_56B,
			    "got=%u", xring_k5_vdec_detect_exchange_abi(raw));

		/* OS4 with core_id=0xFFFF and flags=3 and min cmdbuf_size=0x20 */
		os4.owner = 0;
		os4.interrupt_ctrl = 0;
		os4.cmdbuf_size = 0x20;
		os4.core_id = 0xFFFF;
		os4.flags = 3;
		memcpy(raw, &os4, 40);
		EXPECT_TRUE("VDEC_DETECT_OS4_MIN_FLAGS3",
			    xring_k5_vdec_detect_exchange_abi(raw) == XRING_K5_VDEC_ABI_OS4_56B,
			    "got=%u", xring_k5_vdec_detect_exchange_abi(raw));

		/* OS4 JPEGD module_type=4 */
		os4.module_type = 4;
		os4.cmdbuf_size = 0x2000;
		os4.core_id = 0;
		os4.flags = 1;
		memcpy(raw, &os4, 40);
		EXPECT_TRUE("VDEC_DETECT_OS4_JPEGD",
			    xring_k5_vdec_detect_exchange_abi(raw) == XRING_K5_VDEC_ABI_OS4_56B,
			    "got=%u", xring_k5_vdec_detect_exchange_abi(raw));
	}

	/* 2. 40B tail-page PROT_NONE guard on RESERVE + LINK_RUN */
	{
		vcmd_mgr_t mgr;
		struct hantrovcmd_dev dev;
		struct platform_device pdev;
		struct hantrodec_dev hdev;
		vdec_clk_mgr cm;
		vdec_power_mgr pm;
		struct proc_obj po;
		struct vcmd_priv_ctx ctx;
		struct file filp;
		struct exchange_parameter *u40 = (struct exchange_parameter *)(guard_map + pg - 40);

		init_env(&mgr, &dev, &pdev, &hdev, &cm, &pm, HW_ID_1_5_0);
		memset(&po, 0, sizeof(po));
		spin_lock_init(&po.spinlock);
		po.filp = &filp;
		ctx.vcmd_mgr = &mgr;
		ctx.po = &po;
		filp.private_data = &ctx;

		/* Real hardware MMU guard (do not intercept in copy_from_user for legacy 40B!) */
		atomic_store(&g_guard_lo, 0);
		atomic_store(&g_guard_hi, 0);
		memset(u40, 0, sizeof(*u40));
		u40->module_type = 2;
		u40->cmdbuf_size = 0x2000;
		u40->core_mask = 1;
		u40->has_end_cmd = 1;
		u40->owner = (void *)0x55aabbccddUL;
		u40->frequency = XRING_K5_VDEC_CLK_MID_HZ;

		long r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RESERVE_CMDBUF,
					     (unsigned long)u40);
		EXPECT_TRUE("VDEC_40B_RESERVE_MMU_SAFE",
			    r == 0 && po.abi_mode == XRING_K5_VDEC_ABI_LEGACY_40B &&
			    u40->cmdbuf_size == SLOT_SIZE_CMDBUF && u40->cmdbuf_id == 0 &&
			    atomic_load(&g_last_owner) == 0x55aabbccddUL &&
			    atomic_load(&g_last_owner_rate) == XRING_K5_VDEC_CLK_MID_HZ,
			    "r=%ld abi=%u sz=%u id=%u", r, po.abi_mode, u40->cmdbuf_size, u40->cmdbuf_id);

		u40->cmdbuf_size = 64;
		g_link_out_core_id = 0;
		r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_LINK_RUN_CMDBUF,
					(unsigned long)u40);
		EXPECT_TRUE("VDEC_40B_LINK_MMU_SAFE",
			    r == 0 && g_last_link_param.cmdbuf_size == 64 &&
			    g_last_link_param.has_end_cmd == 1,
			    "r=%ld sz=%u", r, g_last_link_param.cmdbuf_size);

		/* Truncated OS4 40B buffer MUST return -EFAULT without latching abi_mode */
		po.abi_mode = XRING_K5_VDEC_ABI_UNKNOWN;
		struct exchange_parameter_os4 tmp56;
		memset(&tmp56, 0, sizeof(tmp56));
		tmp56.module_type = 2;
		tmp56.cmdbuf_size = 0x2000;
		memcpy(guard_map + pg - 40, &tmp56, 40);
		atomic_store(&g_guard_lo, (uintptr_t)(guard_map + pg));
		atomic_store(&g_guard_hi, (uintptr_t)(guard_map + pg * 2));
		r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RESERVE_CMDBUF,
					(unsigned long)(guard_map + pg - 40));
		EXPECT_TRUE("VDEC_OS4_TRUNC40_NO_LATCH",
			    r == -EFAULT && po.abi_mode == XRING_K5_VDEC_ABI_UNKNOWN,
			    "r=%ld abi=%u", r, po.abi_mode);
		atomic_store(&g_guard_lo, 0);
		atomic_store(&g_guard_hi, 0);
	}

	/* 3. OS4 56B RESERVE (8 words vs 4 words) + LINK_RUN + DVFS + rollback */
	{
		vcmd_mgr_t mgr;
		struct hantrovcmd_dev dev;
		struct platform_device pdev;
		struct hantrodec_dev hdev;
		vdec_clk_mgr cm;
		vdec_power_mgr pm;
		struct proc_obj po;
		struct vcmd_priv_ctx ctx;
		struct file filp;
		struct exchange_parameter_os4 req;

		init_env(&mgr, &dev, &pdev, &hdev, &cm, &pm, HW_ID_1_5_0);
		memset(&po, 0, sizeof(po));
		spin_lock_init(&po.spinlock);
		po.filp = &filp;
		ctx.vcmd_mgr = &mgr;
		ctx.po = &po;
		filp.private_data = &ctx;

		memset(&req, 0, sizeof(req));
		req.owner = 0x7f11223344ULL;
		req.interrupt_ctrl = 1080ULL * 2340ULL;
		req.module_type = 2;
		req.cmdbuf_size = 0x2000;
		req.core_mask = 1;
		req.flags = VDEC_VCMD_OS4_FLAG_PRIORITY;
		req.clk_info.boost = 1;
		req.clk_info.pad[0] = 0xff;
		req.clk_info.pad[1] = 0xee;
		req.pad[0] = 0x55;
		req.pad[3] = 0xaa;

		long r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RESERVE_CMDBUF,
					     (unsigned long)&req);
		EXPECT_TRUE("VDEC_OS4_RESERVE_150_8WORDS",
			    r == 0 && po.abi_mode == XRING_K5_VDEC_ABI_OS4_56B &&
			    req.cmdbuf_size == 8 && req.cmdbuf_id == 0 &&
			    req.pad[0] == 0 && req.pad[3] == 0 &&
			    mgr.objs[0].owner == (void *)0x7f11223344UL &&
			    mgr.objs[0].priority == CMDBUF_PRIORITY_HIGH &&
			    mgr.objs[0].workload == 1080ULL * 2340ULL &&
			    mgr.objs[0].clk_rate == XRING_K5_VDEC_CLK_MAX_HZ &&
			    atomic_load(&g_last_owner) == 0x7f11223344UL &&
			    atomic_load(&g_last_owner_rate) == XRING_K5_VDEC_CLK_MAX_HZ,
			    "r=%ld sz=%u id=%u rate=%llu", r, req.cmdbuf_size, req.cmdbuf_id,
			    (unsigned long long)mgr.objs[0].clk_rate);

		/* HW_ID_1_5_5 returns 4 words; boost=0 with dirty pad uses min rate */
		dev.hw_version_id = HW_ID_1_5_5;
		memset(&req, 0, sizeof(req));
		req.owner = 0x7f11223344ULL;
		req.module_type = 2;
		req.cmdbuf_size = 0x2000;
		req.clk_info.boost = 0;
		req.clk_info.pad[0] = 0x7f;
		req.clk_info.width = 1920;
		req.clk_info.height = 1080;
		req.clk_info.fps = 30;
		r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RESERVE_CMDBUF,
					(unsigned long)&req);
		EXPECT_TRUE("VDEC_OS4_RESERVE_155_4WORDS",
			    r == 0 && req.cmdbuf_size == 4 && req.cmdbuf_id == 1 &&
			    mgr.objs[1].clk_rate == XRING_K5_VDEC_CLK_MIN_HZ,
			    "r=%ld sz=%u id=%u rate=%llu", r, req.cmdbuf_size, req.cmdbuf_id,
			    (unsigned long long)mgr.objs[1].clk_rate);

		/* copy_to_user failure rolls back reserved slot (core_id=0xFFFF) and workload */
		u64 wl_before = po.total_workload;
		atomic_store(&g_fail_copy_to_user, 1);
		memset(&req, 0, sizeof(req));
		req.interrupt_ctrl = 4096;
		req.module_type = 2;
		req.cmdbuf_size = 0x2000;
		r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RESERVE_CMDBUF,
					(unsigned long)&req);
		atomic_store(&g_fail_copy_to_user, 0);
		EXPECT_TRUE("VDEC_OS4_RESERVE_CTU_ROLLBACK",
			    r == -EFAULT && !g_slot_used[2] && po.total_workload == wl_before &&
			    mgr.objs[2].po == NULL && mgr.objs[2].owner == NULL,
			    "r=%ld used2=%d wl=%llu", r, (int)g_slot_used[2],
			    (unsigned long long)po.total_workload);

		/* acquire_cmdbuf failure rolls back workload */
		atomic_store(&g_fail_acquire_cmdbuf, 1);
		r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RESERVE_CMDBUF,
					(unsigned long)&req);
		atomic_store(&g_fail_acquire_cmdbuf, 0);
		EXPECT_TRUE("VDEC_RESERVE_ACQ_FAIL_WL_ROLLBACK",
			    r == -ERESTARTSYS && po.total_workload == wl_before,
			    "r=%ld wl=%llu", r, (unsigned long long)po.total_workload);

		/* acquire_process_resource interrupt rolls back workload */
		atomic_store(&g_wait_res_intr, 1);
		r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RESERVE_CMDBUF,
					(unsigned long)&req);
		atomic_store(&g_wait_res_intr, 0);
		EXPECT_TRUE("VDEC_RESERVE_WAIT_INTR_WL_ROLLBACK",
			    r == -1 && po.total_workload == wl_before,
			    "r=%ld wl=%llu", r, (unsigned long long)po.total_workload);

		/* LINK_RUN 56B unpacks cmdbuf_id@+0x14, cmdbuf_size@+0x12, flags@+0x1a, writes core_id@+0x16 */
		struct exchange_parameter_os4 lreq;
		memset(&lreq, 0, sizeof(lreq));
		lreq.cmdbuf_id = 1;
		lreq.cmdbuf_size = 256;
		lreq.flags = VDEC_VCMD_OS4_FLAG_HAS_END_CMD | VDEC_VCMD_OS4_FLAG_PRIORITY;
		lreq.pad[2] = 0xcc;
		g_link_out_core_id = 0;
		r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_LINK_RUN_CMDBUF,
					(unsigned long)&lreq);
		EXPECT_TRUE("VDEC_OS4_LINK_RUN_UNPACK",
			    r == 0 && g_last_link_param.cmdbuf_id == 1 &&
			    g_last_link_param.cmdbuf_size == 256 &&
			    g_last_link_param.has_end_cmd == 1 &&
			    g_last_link_param.priority == CMDBUF_PRIORITY_HIGH &&
			    lreq.core_id == 0 && lreq.pad[2] == 0,
			    "r=%ld id=%u sz=%u", r, g_last_link_param.cmdbuf_id,
			    g_last_link_param.cmdbuf_size);

		/* release_cmdbuf: unlinked slot core_id=0xFFFF returns 0, frees slot */
		EXPECT_TRUE("VDEC_SLOT0_IS_FFFF", mgr.objs[0].core_id == 0xFFFF &&
			    mgr.objs[0].cmdbuf_linked == 0, "cid=%u", mgr.objs[0].core_id);
		r = release_cmdbuf(&mgr, &po, 0);
		EXPECT_TRUE("VDEC_RELEASE_UNLINKED_FFFF_OK",
			    r == 0 && !g_slot_used[0] && mgr.objs[0].po == NULL &&
			    mgr.objs[0].owner == NULL && po.total_workload == 0,
			    "r=%ld used0=%d wl=%llu", r, (int)g_slot_used[0],
			    (unsigned long long)po.total_workload);

		/* release_cmdbuf: linked slot with invalid core_id=1 returns -EINVAL */
		mgr.objs[1].cmdbuf_linked = 1;
		mgr.objs[1].slot_state = CMDBUF_SLOT_LINKED;
		mgr.objs[1].core_id = 1;
		r = release_cmdbuf(&mgr, &po, 1);
		EXPECT_TRUE("VDEC_RELEASE_LINKED_BAD_CORE_EINVAL",
			    r == -EINVAL && g_slot_used[1] && mgr.objs[1].po == &po,
			    "r=%ld used1=%d", r, (int)g_slot_used[1]);

		/* release_cmdbuf: linked slot with valid core_id=0 removes job */
		mgr.objs[1].core_id = 0;
		r = release_cmdbuf(&mgr, &po, 1);
		EXPECT_TRUE("VDEC_RELEASE_LINKED_OK",
			    r == 0 && !g_slot_used[1] && atomic_load(&g_dev_remove_cnt) == 1 &&
			    mgr.objs[1].po == NULL,
			    "r=%ld rm=%d", r, atomic_load(&g_dev_remove_cnt));

		/* RELEASE_CMDBUF bad user ptr -> -EFAULT; NULL po -> -EINVAL */
		atomic_store(&g_fail_get_user, 1);
		r = dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RELEASE_CMDBUF, 0);
		atomic_store(&g_fail_get_user, 0);
		EXPECT_TRUE("VDEC_RELEASE_BAD_USER_EFAULT", r == -EFAULT, "r=%ld", r);
		ctx.po = NULL;
		EXPECT_TRUE("VDEC_NULL_PO_EINVAL",
			    dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RESERVE_CMDBUF, 0) == -EINVAL &&
			    dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_LINK_RUN_CMDBUF, 0) == -EINVAL &&
			    dispatch_vdec_ioctl(&mgr, &filp, HANTRO_VCMD_IOCH_RELEASE_CMDBUF, 0) == -EINVAL,
			    "expected -EINVAL");
	}

	/* 4. _set_cmds / _set_rreg_addr / dev_link_cmdbuf / _update_jmp_ie */
	{
		u32 buf[64];
		struct hantrovcmd_dev dev;
		struct cmdbuf_obj obj, next_obj;
		bi_list_node prev_n = { .data = &obj }, next_n = { .data = &next_obj };

		memset(&dev, 0, sizeof(dev));
		dev.hw_version_id = HW_ID_1_5_0;
		dev.mmu_enable = 1;
		dev.mmu_reg_mem_ba = 0x1001fc000ULL;

		memset(buf, 0xaa, sizeof(buf));
		memset(&obj, 0, sizeof(obj));
		obj.cmd_va = buf;
		obj.mmu_cmd_ba = 0x200000000ULL;
		obj.cmdbuf_size = 128;
		obj.cmdbuf_id = 3;
		obj.has_jmp_cmd = 1;
		buf[(128 - 16) / 4] = OPCODE_JMP | JMP_IE(1);
		_set_cmds(&dev, &obj);
		struct cmd_rreg_t *pro = (struct cmd_rreg_t *)((u8 *)buf + 16);
		struct cmd_rreg_t *tail = (struct cmd_rreg_t *)((u8 *)buf + 128 - 32);
		EXPECT_TRUE("VDEC_SET_CMDS_150_JMP",
			    pro->opcode == 0xb0010068U && pro->padding == 0U &&
			    pro->lsb == (u32)(0x1001fc000ULL + 27 * 4) &&
			    pro->msb == 1U &&
			    tail->lsb == 0x001fc000U && tail->msb == 1U,
			    "op=0x%x pad=0x%x lsb=0x%x", pro->opcode, pro->padding, pro->lsb);

		/* HW_ID_1_5_5 puts RREG at offset 0 even when has_jmp_cmd=1 */
		dev.hw_version_id = HW_ID_1_5_5;
		memset(buf, 0xaa, sizeof(buf));
		_set_cmds(&dev, &obj);
		pro = (struct cmd_rreg_t *)buf;
		EXPECT_TRUE("VDEC_SET_CMDS_155_NO_PROLOGUE_JMP",
			    pro->opcode == 0xb0010068U && pro->padding == 0U,
			    "op=0x%x pad=0x%x", pro->opcode, pro->padding);

		/* Underflow guard: cmdbuf_size=24 with has_jmp_cmd=1 must not write before cmd_va */
		u32 guarded[16];
		memset(guarded, 0x5a, sizeof(guarded));
		obj.cmd_va = guarded + 4;
		obj.cmdbuf_size = 24;
		_set_rreg_addr(&dev, &obj);
		EXPECT_TRUE("VDEC_RREG_TAIL_UNDERFLOW_GUARD",
			    guarded[0] == 0x5a5a5a5aU && guarded[3] == 0x5a5a5a5aU,
			    "g0=0x%x g3=0x%x", guarded[0], guarded[3]);

		/* dev_link_cmdbuf next_len: 2 on 1.5.0 JMP, (sz+7)>>3 on 1.5.5 */
		memset(buf, 0, sizeof(buf));
		obj.cmd_va = buf;
		obj.cmdbuf_size = 128;
		obj.has_jmp_cmd = 1;
		memset(&next_obj, 0, sizeof(next_obj));
		next_obj.cmdbuf_id = 4;
		next_obj.cmdbuf_size = 96;
		next_obj.has_jmp_cmd = 1;
		dev.hw_version_id = HW_ID_1_5_0;
		dev_link_cmdbuf(&dev, &prev_n, &next_n);
		EXPECT_TRUE("VDEC_LINK_NEXT_LEN_150",
			    (buf[(128 - 16) / 4] & 0xFFFFU) == 2U, "got=%u",
			    buf[(128 - 16) / 4] & 0xFFFFU);
		dev.hw_version_id = HW_ID_1_5_5;
		dev_link_cmdbuf(&dev, &prev_n, &next_n);
		EXPECT_TRUE("VDEC_LINK_NEXT_LEN_155",
			    (buf[(128 - 16) / 4] & 0xFFFFU) == 12U, "got=%u",
			    buf[(128 - 16) / 4] & 0xFFFFU);

		/* _update_jmp_ie HIGH priority forces IE and resets duration */
		dev.duration = 500;
		obj.jmp_ie = 0;
		obj.priority = CMDBUF_PRIORITY_HIGH;
		obj.workload = 10;
		_update_jmp_ie(&dev, &obj);
		EXPECT_TRUE("VDEC_UPDATE_JMP_IE_HIGH",
			    obj.jmp_ie == 1 && dev.duration == 0,
			    "ie=%u dur=%llu", obj.jmp_ie, (unsigned long long)dev.duration);
	}

	/* 5. Multi-threaded TSan stress on shared po */
	{
		vcmd_mgr_t mgr;
		struct hantrovcmd_dev dev;
		struct platform_device pdev;
		struct hantrodec_dev hdev;
		vdec_clk_mgr cm;
		vdec_power_mgr pm;
		struct proc_obj po;
		struct vcmd_priv_ctx ctx;
		struct file filp;
		pthread_t th[4];
		struct mt_arg args[4];

		init_env(&mgr, &dev, &pdev, &hdev, &cm, &pm, HW_ID_1_5_0);
		memset(&po, 0, sizeof(po));
		spin_lock_init(&po.spinlock);
		po.filp = &filp;
		ctx.vcmd_mgr = &mgr;
		ctx.po = &po;
		filp.private_data = &ctx;

		for (int i = 0; i < 4; i++) {
			args[i].mgr = &mgr;
			args[i].filp = &filp;
			args[i].tid = i;
			args[i].ok = 0;
			pthread_create(&th[i], NULL, mt_os4_worker, &args[i]);
		}
		for (int i = 0; i < 4; i++)
			pthread_join(th[i], NULL);
		EXPECT_TRUE("VDEC_MT_TSAN_STRESS",
			    args[0].ok && args[1].ok && args[2].ok && args[3].ok &&
			    po.total_workload == 0 &&
			    atomic_load(&g_return_cmdbuf_cnt) == 200,
			    "ok=%d%d%d%d wl=%llu ret=%d",
			    args[0].ok, args[1].ok, args[2].ok, args[3].ok,
			    (unsigned long long)po.total_workload,
			    atomic_load(&g_return_cmdbuf_cnt));
	}

	/* 6. DVFS overflow / low-temp / bitrate / secure / zero */
	{
		struct xring_k5_vpu_dvfs_cfg cfg;
		struct xring_k5_vdec_clk_info info;
		u32 rate = 0;

		xring_k5_vdec_dvfs_defaults(&cfg);
		memset(&info, 0, sizeof(info));
		EXPECT_TRUE("VDEC_DVFS_ZERO_MIN",
			    xring_k5_vdec_select_dvfs_rate(&cfg, &info, false, &rate) == 0 &&
			    rate == XRING_K5_VDEC_CLK_MIN_HZ, "rate=%u", rate);
		info.width = 0xffffffffU;
		info.height = 0xffffffffU;
		info.fps = 120;
		EXPECT_TRUE("VDEC_DVFS_OVERFLOW_LOWTEMP",
			    xring_k5_vdec_select_dvfs_rate(&cfg, &info, true, &rate) == 0 &&
			    rate == XRING_K5_VDEC_LOW_TEMP_RATE_HZ, "rate=%u", rate);
		memset(&info, 0, sizeof(info));
		info.secure = 1;
		info.format = 6;
		info.bitrate = 100;
		EXPECT_TRUE("VDEC_DVFS_SEC_BITRATE_MAX",
			    xring_k5_vdec_select_dvfs_rate(&cfg, &info, false, &rate) == 0 &&
			    rate == XRING_K5_VDEC_CLK_MAX_HZ, "rate=%u", rate);
	}

	munmap(guard_map, (size_t)pg * 2U);
	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "before=%d after=%d", fd_before, fd_after);

	int fails = atomic_load(&g_failures);
	if (fails > 0) {
		printf("VDEC_56B_ABI_FAILED failures=%d\n", fails);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("VDEC_56B_ABI_SUITE_PASS fd_delta=0\n");
	return 0;
}
