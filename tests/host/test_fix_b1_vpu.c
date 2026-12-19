// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for B1:
 *   xring_vdec.ko + xring_venc.ko QoS readback non-fatal, BUG_ON removal +
 *   symmetric rollback, VDEC core SMMU TBU power-on/off symmetry, VENC
 *   deferred open() power-on + symmetric release(), OS4 axife0-size DTS
 *   parsing, and 0xc0086b1b SET_CMDBUF_POOL_BASE ioctl validation.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096UL
#endif
#ifndef U16_MAX
#define U16_MAX ((u16)0xffffU)
#endif
#ifndef IS_ALIGNED
#define IS_ALIGNED(x, a) (((x) & ((typeof(x))(a) - 1)) == 0)
#endif
#define __iomem
#define __user

/* ---- Harness failure collector (strict assertion tracking) ---- */
static int g_failures = 0;

static void record_failure(const char *tag, const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "[FAIL] %s: ", tag);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	g_failures++;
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
		if (ent->d_name[0] == '.')
			continue;
		cnt++;
	}
	closedir(d);
	return cnt;
}

/* ---- Minimal Linux kernel primitives for verbatim extraction ---- */
typedef struct {
	int counter;
} atomic_t;

static inline int atomic_read(const atomic_t *v)
{
	return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST);
}
static inline void atomic_set(atomic_t *v, int i)
{
	__atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST);
}
static inline void atomic_inc(atomic_t *v)
{
	__atomic_add_fetch(&v->counter, 1, __ATOMIC_SEQ_CST);
}
static inline void atomic_dec(atomic_t *v)
{
	__atomic_sub_fetch(&v->counter, 1, __ATOMIC_SEQ_CST);
}

struct mutex {
	pthread_mutex_t m;
	int lock_depth;
};

static inline void mutex_init(struct mutex *lock)
{
	pthread_mutex_init(&lock->m, NULL);
	lock->lock_depth = 0;
}
static inline void mutex_lock(struct mutex *lock)
{
	pthread_mutex_lock(&lock->m);
	lock->lock_depth++;
}
static inline void mutex_unlock(struct mutex *lock)
{
	lock->lock_depth--;
	pthread_mutex_unlock(&lock->m);
}

typedef pthread_mutex_t spinlock_t;
#define spin_lock_irqsave(l, f) do { (void)(f); pthread_mutex_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); pthread_mutex_unlock(l); } while (0)
#define READ_ONCE(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define WRITE_ONCE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)

struct list_head {
	struct list_head *next, *prev;
};

struct semaphore {
	struct list_head wait_list;
	int count;
};

static inline void down(struct semaphore *sem) { sem->count--; }
static inline void up(struct semaphore *sem) { sem->count++; }

static int g_bug_on_hits = 0;
static int g_warn_on_hits = 0;

#define BUG_ON(cond) \
	do { \
		if (cond) \
			__atomic_add_fetch(&g_bug_on_hits, 1, __ATOMIC_SEQ_CST); \
	} while (0)

#define WARN_ON(cond) \
	({ \
		int __ret_warn = !!(cond); \
		if (__ret_warn) \
			__atomic_add_fetch(&g_warn_on_hits, 1, __ATOMIC_SEQ_CST); \
		__ret_warn; \
	})

/* ---- Mock device / regulator / clock / ioremap / trace ---- */
enum trace_ev {
	EV_VDEC_TCU_ON = 1,
	EV_VDEC_SID_SET = 2,
	EV_VDEC_TBU_ON = 3,
	EV_VDEC_QOS_WRITE = 4,
	EV_VDEC_AXIFE_EN = 5,
	EV_VDEC_TBU_OFF = 6,
	EV_VDEC_TCU_OFF = 7,
};

static int g_trace[64];
static int g_trace_len = 0;

static void trace_push(int ev)
{
	if (g_trace_len < 64)
		g_trace[g_trace_len++] = ev;
}

struct device_node {
	const char *name;
};

struct device {
	struct device_node *of_node;
	void *drvdata;
};

struct platform_device {
	struct device dev;
};

struct resource {
	unsigned long start;
	unsigned long end;
};

static inline void *dev_get_drvdata(const struct device *dev)
{
	return dev ? dev->drvdata : NULL;
}

struct regulator {
	const char *name;
	int refcnt;
	int fail_enable_ret;
};

static int regulator_is_enabled(struct regulator *r)
{
	return (r && r->refcnt > 0) ? 1 : 0;
}

static int regulator_enable(struct regulator *r)
{
	if (!r)
		return -EINVAL;
	if (r->fail_enable_ret)
		return r->fail_enable_ret;
	r->refcnt++;
	return 0;
}

static int regulator_disable(struct regulator *r)
{
	if (!r)
		return -EINVAL;
	r->refcnt--;
	return 0;
}

struct clk {
	int enable_cnt;
	unsigned long rate;
};

static int g_vdec_clk_enabled = 0;
static unsigned long g_vdec_clk_rate = 0;
static int g_vdec_clk_fail_ret = 0;

static int g_venc_clk_enabled = 0;
static unsigned long g_venc_clk_rate = 0;
static int g_venc_clk_fail_ret = 0;

/* ---- Logging capture ---- */
enum {
	LOGLVL_ERROR = 0,
	LOGLVL_WARNING = 1,
	LOGLVL_INFO = 2,
	LOGLVL_DEBUG = 3,
	LOGLVL_VERBOSE = 4,
};

static int g_vdec_warn_logs = 0;
static int g_venc_warn_logs = 0;

#define vdec_klog(lvl, fmt, ...) \
	do { \
		if ((lvl) == LOGLVL_WARNING) \
			g_vdec_warn_logs++; \
	} while (0)

#define vdec_pm_klog(lvl, fmt, ...) ((void)(lvl))
#define venc_klog(lvl, fmt, ...) \
	do { \
		if ((lvl) == LOGLVL_WARNING) \
			g_venc_warn_logs++; \
	} while (0)
#define venc_pm_klog(lvl, fmt, ...) ((void)(lvl))
#define vcmd_klog(lvl, fmt, ...) ((void)(lvl))

/* ---- QoS & MMIO mocks ---- */
#define MST_VPU_QOS_ID 1
#define ACPU_AXIFE_VDEC 0xe7400400UL
#define ACPU_AXIFE_VDEC_SIZE 0x200UL
#define ACPU_AXIFE_VENC 0xe5302000UL
#define ACPU_AXIFE_VENC_SIZE 0x200UL

enum {
	VDEC_AXI_REM_RQOS_ID = 0,
	VDEC_RDCH1_WQOS_ID = 5,
	VENC_AXI_REM_RQOS_ID = 6,
	VENC_RDCH1_WQOS_ID = 11,
};

struct vpu_qos_map {
	u32 offset;
	u32 val;
};

static struct vpu_qos_map g_qos_table[12] = {
	{ 0x34, 0x700 }, { 0x38, 0x700 }, { 0x10c, 0x700 },
	{ 0x11c, 0x700 }, { 0x12c, 0x700 }, { 0x13c, 0x700 },
	{ 0x34, 0x700 }, { 0x38, 0x700 }, { 0x10c, 0x700 },
	{ 0x11c, 0x700 }, { 0x12c, 0x700 }, { 0x13c, 0x700 },
};

static bool g_qos_table_null = false;
static bool g_qos_readback_zero = false;
static int g_ioremap_balance = 0;
static u8 g_mmio_vdec[0x200];
static u8 g_mmio_venc[0x200];

static void *xring_flowctrl_get_cfg_table(int id)
{
	(void)id;
	if (g_qos_table_null)
		return NULL;
	return g_qos_table;
}

static void __iomem *ioremap(unsigned long phys, unsigned long size)
{
	(void)size;
	g_ioremap_balance++;
	if (phys == ACPU_AXIFE_VDEC)
		return g_mmio_vdec;
	if (phys == ACPU_AXIFE_VENC)
		return g_mmio_venc;
	return NULL;
}

static void iounmap(void __iomem *addr)
{
	(void)addr;
	g_ioremap_balance--;
}

static int g_vdec_tcu_on = 0;
static int g_vdec_tbu_on = 0;
static int g_vdec_qos_write_cnt = 0;
static int g_vdec_qos_tbu_on_cnt = 0;
static int g_vdec_axife_en_cnt = 0;
static int g_vdec_axife_tbu_on_cnt = 0;

static void writel(u32 val, void __iomem *addr)
{
	if ((u8 *)addr >= g_mmio_vdec && (u8 *)addr < g_mmio_vdec + sizeof(g_mmio_vdec)) {
		trace_push(EV_VDEC_QOS_WRITE);
		g_vdec_qos_write_cnt++;
		if (g_vdec_tbu_on == 1)
			g_vdec_qos_tbu_on_cnt++;
	}
	memcpy(addr, &val, sizeof(val));
}

static u32 readl(const void __iomem *addr)
{
	u32 val = 0;

	if (g_qos_readback_zero)
		return 0;
	memcpy(&val, addr, sizeof(val));
	return val;
}

/* ---- VDEC types & mocks ---- */
typedef enum {
	POWER_VDEC_CORE = 0,
	POWER_VDEC_SUBSYS = 1,
	POWER_VDEC_MAX = 2,
} vdec_power_domain_e;

typedef enum {
	POWER_IS_ACTIVE = 0,
	POWER_IS_SUSPENDING = 1,
	POWER_IS_SUSPENDED = 2,
} vdec_sr_status_e;

enum {
	VCMD_STATE_POWER_OFF = 0,
	VCMD_STATE_POWER_ON = 1,
	VCMD_STATE_IDLE = 2,
	VCMD_STATE_WORKING = 3,
};

typedef struct {
	struct clk *clk;
	char *clk_name;
	unsigned long default_rate;
	unsigned long work_rate;
} vdec_clock;

typedef struct vdec_power_mgr {
	struct device *dev;
	struct regulator *vdec_rg;
	struct regulator *subsys_rg;
	vdec_clock *vdec_clk;
	atomic_t power_count[POWER_VDEC_MAX];
	spinlock_t pm_sr_lock;
	vdec_sr_status_e sr_status;
	bool cur_always_on;
	bool runtime_init;
	char tbu_name[32];
	char sid_name[32];
	unsigned int sid;
	unsigned int ssid;
	bool core_tbu_on;
} vdec_power_mgr;

struct hantrodec_dev {
	void *priv_data;
};

struct hantrovcmd_dev {
	spinlock_t *spinlock;
	spinlock_t *po_spinlock;
	int state;
	int core_id;
	void *hwregs;
	struct semaphore work_sem;
	struct bi_list_s {
		struct bi_list_node_s *head;
	} work_list;
};

typedef struct bi_list_s bi_list;
typedef struct bi_list_node_s {
	void *data;
	struct bi_list_node_s *next;
} bi_list_node;

struct proc_obj {
	void *filp;
	u32 module_type;
};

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
	struct proc_obj *po;
	u32 cmdbuf_id;
	void *filp;
	int cmdbuf_need_remove;
	u8 cmdbuf_linked;
	u32 core_id;
	spinlock_t slot_lock;
	u64 slot_gen;
	u8 slot_state;
	struct {
		int slice_mode;
		struct {
			void *va;
			struct dma_buf *dma_buf;
			struct iosys_map map;
		} sizeTbl_buf;
	} slice_info;
};

static inline void dma_buf_vunmap(void *dma_buf, void *map)
{
	(void)dma_buf;
	(void)map;
}
static inline void venc_detach_sizetbl_locked(struct cmdbuf_obj *obj,
					      struct venc_sizetbl_unmap *out)
{
	if (out)
		memset(out, 0, sizeof(*out));
	if (obj->slice_info.sizeTbl_buf.va) {
		if (out && obj->slice_info.slice_mode &&
		    obj->slice_info.sizeTbl_buf.dma_buf) {
			out->dma_buf = obj->slice_info.sizeTbl_buf.dma_buf;
			out->map = obj->slice_info.sizeTbl_buf.map;
		}
		obj->slice_info.sizeTbl_buf.va = NULL;
		obj->slice_info.sizeTbl_buf.dma_buf = NULL;
	}
	obj->slice_info.slice_mode = 0;
}
static inline void venc_vunmap_sizetbl(struct venc_sizetbl_unmap *st)
{
	if (st && st->dma_buf) {
		dma_buf_vunmap(st->dma_buf, &st->map);
		memset(st, 0, sizeof(*st));
	}
}

#define MAX_VCMD_TYPE 5
#define SLOT_NUM_CMDBUF 4

struct vcmd_module_mgr {
	struct semaphore sem;
};

typedef struct {
	int subsys_num;
	struct hantrovcmd_dev dev_ctx[2];
	struct vcmd_module_mgr module_mgr[MAX_VCMD_TYPE];
	struct cmdbuf_obj objs[SLOT_NUM_CMDBUF];
	struct {
		u32 sub_module_type;
	} core_array[2];
} vcmd_mgr_t;

#define HW_AXIFE 0
struct {
	struct {
		int cores;
		void *hwregs[2][2];
	} hantrodec_data;
} subsys_mgr;

enum xring_smmu_tcu_option {
	XRING_SMMU_TCU_POWER_ON = 0,
	XRING_SMMU_TCU_POWER_OFF = 1,
};

enum xring_smmu_tbu_option {
	XRING_SMMU_TBU_POWER_ON = 0,
	XRING_SMMU_TBU_POWER_OFF = 1,
};

static int g_vdec_tcu_on_cnt = 0;
static int g_vdec_tcu_off_cnt = 0;
static int g_vdec_sid_set_cnt = 0;
static int g_vdec_tbu_on_cnt = 0;
static int g_vdec_tbu_off_cnt = 0;
static int g_vdec_tcu_double_on_errs = 0;
static int g_vdec_tcu_double_off_errs = 0;
static int g_vdec_tbu_double_on_errs = 0;
static int g_vdec_tbu_double_off_errs = 0;
static int g_vdec_tbu_on_without_tcu_errs = 0;
static int g_vdec_tcu_off_with_tbu_on_errs = 0;
static int g_vdec_null_dev_smmu_calls = 0;
static int g_vdec_tcu_fail_ret = 0;
static int g_vdec_sid_fail_ret = 0;
static int g_vdec_tbu_fail_ret = 0;

/*
 * Hardware-faithful non-reentrant SMMU TCU/SID/TBU mocks backing the verbatim
 * vdec_subsys_hw_init() and vdec_subsys_hw_deinit() extracted from
 * vdec_power_manager.c (never stubbing out vdec_subsys_hw_init/deinit).
 */
static int xring_smmu_tcu_ctrl(struct device *dev, enum xring_smmu_tcu_option option)
{
	if (!dev) {
		g_vdec_null_dev_smmu_calls++;
		return -EINVAL;
	}
	if (option == XRING_SMMU_TCU_POWER_ON) {
		if (g_vdec_tcu_fail_ret)
			return g_vdec_tcu_fail_ret;
		if (g_vdec_tcu_on != 0) {
			g_vdec_tcu_double_on_errs++;
			return -EBUSY;
		}
		g_vdec_tcu_on = 1;
		g_vdec_tcu_on_cnt++;
		trace_push(EV_VDEC_TCU_ON);
		return 0;
	}
	if (option == XRING_SMMU_TCU_POWER_OFF) {
		if (g_vdec_tcu_on == 0) {
			g_vdec_tcu_double_off_errs++;
			return -EINVAL;
		}
		if (g_vdec_tbu_on != 0) {
			g_vdec_tcu_off_with_tbu_on_errs++;
			return -EBUSY;
		}
		g_vdec_tcu_on = 0;
		g_vdec_tcu_off_cnt++;
		trace_push(EV_VDEC_TCU_OFF);
		return 0;
	}
	return -EINVAL;
}

static int xring_smmu_sid_set(struct device *dev, char *sid_name, int sid, int ssid, int ssidv)
{
	(void)sid;
	(void)ssid;
	(void)ssidv;
	if (!dev || !sid_name || !sid_name[0]) {
		g_vdec_null_dev_smmu_calls++;
		return -EINVAL;
	}
	if (g_vdec_tcu_on != 1)
		return -EIO;
	if (g_vdec_sid_fail_ret)
		return g_vdec_sid_fail_ret;
	g_vdec_sid_set_cnt++;
	trace_push(EV_VDEC_SID_SET);
	return 0;
}

static int xring_smmu_tbu_ctrl(struct device *dev, char *tbu_name, enum xring_smmu_tbu_option option)
{
	if (!dev || !tbu_name || !tbu_name[0]) {
		g_vdec_null_dev_smmu_calls++;
		return -EINVAL;
	}
	if (option == XRING_SMMU_TBU_POWER_ON) {
		if (g_vdec_tbu_fail_ret)
			return g_vdec_tbu_fail_ret;
		if (g_vdec_tcu_on != 1) {
			g_vdec_tbu_on_without_tcu_errs++;
			return -EIO;
		}
		if (g_vdec_tbu_on != 0) {
			g_vdec_tbu_double_on_errs++;
			return -EBUSY;
		}
		g_vdec_tbu_on = 1;
		g_vdec_tbu_on_cnt++;
		trace_push(EV_VDEC_TBU_ON);
		return 0;
	}
	if (option == XRING_SMMU_TBU_POWER_OFF) {
		if (g_vdec_tbu_on == 0) {
			g_vdec_tbu_double_off_errs++;
			return -EINVAL;
		}
		g_vdec_tbu_on = 0;
		g_vdec_tbu_off_cnt++;
		trace_push(EV_VDEC_TBU_OFF);
		return 0;
	}
	return -EINVAL;
}

static void AXIFEEnable(void *reg)
{
	(void)reg;
	trace_push(EV_VDEC_AXIFE_EN);
	g_vdec_axife_en_cnt++;
	if (g_vdec_tbu_on == 1)
		g_vdec_axife_tbu_on_cnt++;
}

static void vcmd_reset_asic(void *priv)
{
	(void)priv;
}

static int vdec_clk_enable(vdec_power_mgr *pm)
{
	if (!pm || !regulator_is_enabled(pm->subsys_rg))
		return -EINVAL;
	if (g_vdec_clk_fail_ret)
		return g_vdec_clk_fail_ret;
	g_vdec_clk_enabled++;
	return 0;
}

static void vdec_clk_disable(vdec_power_mgr *pm)
{
	(void)pm;
	g_vdec_clk_enabled--;
}

static unsigned long vdec_get_work_rate(vdec_clock *c) { return c->work_rate; }
static unsigned long vdec_get_default_rate(vdec_clock *c) { return c->default_rate; }
static void vdec_clk_rate_config(vdec_power_mgr *pm, unsigned long rate)
{
	(void)pm;
	g_vdec_clk_rate = rate;
}

/* ---- VENC types & mocks ---- */
#define CONFIG_ENC_PM 1
typedef enum {
	POWER_VENC_SUBSYS = 0,
	POWER_MEDIA2_SUBSYS = 1,
	POWER_VENC_MAX = 2,
} venc_power_domain_e;

typedef struct {
	unsigned long default_rate;
	unsigned long work_rate;
} venc_clock;

typedef struct {
	struct device *dev;
	struct regulator *venc_rg;
	struct regulator *media2_rg;
	venc_clock *venc_clk;
	atomic_t power_count[POWER_VENC_MAX];
	struct mutex pm_lock;
	bool is_suspended;
} venc_power_mgr;

struct hantroenc_dev {
	venc_power_mgr *pm;
	void *priv_data;
};

struct vcmd_priv_ctx {
	void *vcmd_mgr;
	void *po;
	bool power_acquired;
	bool venc_subsys_acquired;
};

struct inode { int dummy; };
struct file { void *private_data; };

static int g_venc_tbu_refcnt = 0;
static int g_venc_tbu_fail_ret = 0;
static int g_venc_tcu_refcnt = 0;
static int g_venc_tcu_fail_ret = 0;
static int g_venc_hw_init_fail_ret = 0;

static int venc_clk_enable(venc_power_mgr *pm)
{
	(void)pm;
	if (g_venc_clk_fail_ret)
		return g_venc_clk_fail_ret;
	g_venc_clk_enabled++;
	return 0;
}
static void venc_clk_disable(venc_power_mgr *pm)
{
	(void)pm;
	g_venc_clk_enabled--;
}
static unsigned long venc_get_work_rate(venc_clock *c) { return c->work_rate; }
static unsigned long venc_get_default_rate(venc_clock *c) { return c->default_rate; }
static void venc_clk_rate_config(venc_power_mgr *pm, unsigned long rate)
{
	(void)pm;
	g_venc_clk_rate = rate;
}
static int hantroenc_enable_tbu(struct device *dev)
{
	(void)dev;
	if (g_venc_tbu_fail_ret)
		return g_venc_tbu_fail_ret;
	g_venc_tbu_refcnt++;
	return 0;
}
static void hantroenc_disable_tbu(struct device *dev)
{
	(void)dev;
	g_venc_tbu_refcnt--;
}
static int hantroenc_enable_tcu(struct device *dev)
{
	(void)dev;
	if (g_venc_tcu_fail_ret)
		return g_venc_tcu_fail_ret;
	g_venc_tcu_refcnt++;
	return 0;
}
static void hantroenc_disable_tcu(struct device *dev)
{
	(void)dev;
	g_venc_tcu_refcnt--;
}
static int hantroenc_pm_hw_init(struct device *dev)
{
	(void)dev;
	return g_venc_hw_init_fail_ret;
}

static void venc_power_off(venc_power_mgr *pm, venc_power_domain_e pd)
{
	if (!pm)
		return;
	if (pd == POWER_VENC_SUBSYS) {
		if (atomic_read(&pm->power_count[pd]) > 0) {
			atomic_dec(&pm->power_count[pd]);
			if (atomic_read(&pm->power_count[pd]) == 0) {
				hantroenc_disable_tbu(pm->dev);
				regulator_disable(pm->venc_rg);
				venc_clk_disable(pm);
			}
		} else {
			/* Deliberately decrement so negative refcount bugs are caught */
			regulator_disable(pm->venc_rg);
		}
	} else if (pd == POWER_MEDIA2_SUBSYS) {
		if (atomic_read(&pm->power_count[pd]) > 0) {
			atomic_dec(&pm->power_count[pd]);
			if (atomic_read(&pm->power_count[pd]) == 0) {
				hantroenc_disable_tcu(pm->dev);
				regulator_disable(pm->media2_rg);
			}
		} else {
			regulator_disable(pm->media2_rg);
		}
	}
}

/* ---- DTS mocks for venc_parse_dts ---- */
#define IORESOURCE_MEM 0x200
#define REG_IOMEM_NAME "venc_vcmd"
#define IRQ_GET_NAME "venc_irq"
#define ASIC_VCMD_SWREG_AMOUNT 64

enum {
	SUB_MOD_VCMD = 0,
	SUB_MOD_MAIN = 1,
	SUB_MOD_DEC400 = 2,
	SUB_MOD_L2CACHE = 3,
	SUB_MOD_MMU0 = 4,
	SUB_MOD_MMU1 = 5,
	SUB_MOD_AXIFE0 = 6,
	SUB_MOD_AXIFE1 = 7,
	SUB_MOD_UFBC = 8,
	SUB_MOD_MAX = 9,
};

struct submod_cfg {
	u16 io_off;
	u16 io_size;
};

struct vcmd_core_cfg_mock {
	unsigned long vcmd_base_addr;
	int vcmd_irq;
	u32 sub_module_type;
	struct submod_cfg submodule_cfg[SUB_MOD_MAX];
};

static struct vcmd_core_cfg_mock vcmd_core_array[1];
static int vcmd_irq_flags;
static struct resource g_mock_res = { .start = 0xe5200000UL, .end = 0xe520ffffUL };
static bool g_dts_has_axife0_size = false;
static u16 g_dts_axife0_size_val = 0x1000;

static struct resource *platform_get_resource_byname(struct platform_device *pdev,
						     unsigned int type, const char *name)
{
	(void)pdev; (void)type; (void)name;
	return &g_mock_res;
}
static int platform_get_irq_byname(struct platform_device *pdev, const char *name)
{
	(void)pdev; (void)name;
	return 42;
}
static void *irq_get_irq_data(int irq) { (void)irq; return (void *)1; }
static int irqd_get_trigger_type(void *d) { (void)d; return 4; }

static int of_property_read_u32(const struct device_node *np, const char *prop, u32 *out)
{
	(void)np;
	if (strcmp(prop, "io-size") == 0) { *out = 4; return 0; }
	if (strcmp(prop, "moduletype-property") == 0) { *out = 0; return 0; }
	return -EINVAL;
}

static int of_property_read_u16(const struct device_node *np, const char *prop, u16 *out)
{
	(void)np;
	if (strcmp(prop, "axife0-size") == 0) {
		if (!g_dts_has_axife0_size)
			return -EINVAL;
		*out = g_dts_axife0_size_val;
		return 0;
	}
	*out = 0x100;
	return 0;
}

static int of_property_read_u16_array(const struct device_node *np, const char *prop,
				      u16 *out, size_t sz)
{
	(void)np; (void)prop;
	for (size_t i = 0; i < sz; i++)
		out[i] = (u16)(0x200 + i * 0x100);
	return 0;
}

/* ---- VCMD open/release/ioctl mocks ---- */
static struct device *platform_dev = NULL;
static vcmd_mgr_t *vcmd_manager = NULL;
static int g_po_alloc_balance = 0;
static int g_vmalloc_balance = 0;

static void *vmalloc(size_t sz)
{
	void *p = malloc(sz);
	if (p)
		g_vmalloc_balance++;
	return p;
}
static void vfree(void *p)
{
	if (p) {
		g_vmalloc_balance--;
		free(p);
	}
}
static struct proc_obj *create_process_object(void)
{
	struct proc_obj *po = calloc(1, sizeof(*po));
	if (po)
		g_po_alloc_balance++;
	return po;
}
static void free_process_object(void *po)
{
	if (po) {
		g_po_alloc_balance--;
		free(po);
	}
}
static void vcmd_abort(vcmd_mgr_t *m, struct hantrovcmd_dev *d, int *id)
{
	(void)m; (void)d; *id = 0;
}
#define dev_remove_job(...) (0)
static void vcmd_start2(struct hantrovcmd_dev *d, int f) { (void)d; (void)f; }
static void return_cmdbuf(vcmd_mgr_t *m, u32 idx) { (void)m; (void)idx; }

#define HANTRO_IOC_MAGIC 'k'
#define HANTRO_IOCH_SET_CMDBUF_POOL_BASE _IOWR(HANTRO_IOC_MAGIC, 27, unsigned long)

static bool g_fail_copy_from_user = false;
static unsigned long copy_from_user(void *to, const void __user *from, unsigned long n)
{
	if (g_fail_copy_from_user || !from)
		return n;
	memcpy(to, from, n);
	return 0;
}

/* ---- Include verbatim extracted driver functions ---- */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "b1_vpu_extracted.inc"
#pragma GCC diagnostic pop

/* ---- TSan thread worker for concurrent hantrovcmd_ctx_power_get ---- */
#ifdef HAS_HANTROVCMD_CTX_POWER_GET
struct pwr_thread_arg {
	struct vcmd_priv_ctx *ctx;
	int ret;
};

static void *pwr_get_worker(void *arg)
{
	struct pwr_thread_arg *a = (struct pwr_thread_arg *)arg;
	a->ret = hantrovcmd_ctx_power_get(a->ctx);
	return NULL;
}
#endif

static void reset_globals(void)
{
	g_bug_on_hits = 0;
	g_warn_on_hits = 0;
	g_trace_len = 0;
	g_vdec_warn_logs = 0;
	g_venc_warn_logs = 0;
	g_qos_table_null = false;
	g_qos_readback_zero = false;
	g_ioremap_balance = 0;
	g_vdec_clk_enabled = 0;
	g_vdec_clk_rate = 0;
	g_vdec_clk_fail_ret = 0;
	g_vdec_tcu_on = 0;
	g_vdec_tbu_on = 0;
	g_vdec_qos_write_cnt = 0;
	g_vdec_qos_tbu_on_cnt = 0;
	g_vdec_axife_en_cnt = 0;
	g_vdec_axife_tbu_on_cnt = 0;
	g_vdec_tcu_on_cnt = 0;
	g_vdec_tcu_off_cnt = 0;
	g_vdec_sid_set_cnt = 0;
	g_vdec_tbu_on_cnt = 0;
	g_vdec_tbu_off_cnt = 0;
	g_vdec_tcu_double_on_errs = 0;
	g_vdec_tcu_double_off_errs = 0;
	g_vdec_tbu_double_on_errs = 0;
	g_vdec_tbu_double_off_errs = 0;
	g_vdec_tbu_on_without_tcu_errs = 0;
	g_vdec_tcu_off_with_tbu_on_errs = 0;
	g_vdec_null_dev_smmu_calls = 0;
	g_vdec_tcu_fail_ret = 0;
	g_vdec_sid_fail_ret = 0;
	g_vdec_tbu_fail_ret = 0;
	g_venc_clk_enabled = 0;
	g_venc_clk_rate = 0;
	g_venc_clk_fail_ret = 0;
	g_venc_tbu_refcnt = 0;
	g_venc_tbu_fail_ret = 0;
	g_venc_tcu_refcnt = 0;
	g_venc_tcu_fail_ret = 0;
	g_venc_hw_init_fail_ret = 0;
	g_fail_copy_from_user = false;
}

static void test_qos_readback_mismatch(void)
{
	int ret;

	reset_globals();
	g_qos_readback_zero = true;
	ret = vdec_qos_cfg();
	EXPECT_TRUE("B1_VDEC_QOS_READBACK_NONFATAL",
		    ret == 0 && g_vdec_warn_logs == 6 && g_ioremap_balance == 0,
		    "vdec_qos_cfg ret=%d warns=%d ioremap=%d",
		    ret, g_vdec_warn_logs, g_ioremap_balance);

	reset_globals();
	g_qos_readback_zero = true;
	ret = venc_qos_cfg();
	EXPECT_TRUE("B1_VENC_QOS_READBACK_NONFATAL",
		    ret == 0 && g_venc_warn_logs == 6 && g_ioremap_balance == 0,
		    "venc_qos_cfg ret=%d warns=%d ioremap=%d",
		    ret, g_venc_warn_logs, g_ioremap_balance);
}

static void reset_vdec_fixture(vdec_power_mgr *pm, struct regulator *vdec_rg,
			       struct regulator *subsys_rg)
{
	reset_globals();
	vdec_rg->refcnt = 0;
	vdec_rg->fail_enable_ret = 0;
	subsys_rg->refcnt = 0;
	subsys_rg->fail_enable_ret = 0;
	atomic_set(&pm->power_count[POWER_VDEC_CORE], 0);
	atomic_set(&pm->power_count[POWER_VDEC_SUBSYS], 0);
	pm->sr_status = POWER_IS_ACTIVE;
	pm->cur_always_on = false;
	pm->core_tbu_on = false;
}

static void test_vdec_tbu_order_and_rollback(void)
{
	struct regulator vdec_rg = { .name = "vdec", .refcnt = 0 };
	struct regulator subsys_rg = { .name = "subsys", .refcnt = 0 };
	vdec_clock clk = { .default_rate = 100, .work_rate = 800 };
	spinlock_t sl1, sl2;
	vcmd_mgr_t vmgr;
	struct hantrodec_dev dec_dev;
	struct device dev;
	vdec_power_mgr pm;
	int ret;

	pthread_mutex_init(&sl1, NULL);
	pthread_mutex_init(&sl2, NULL);
	memset(&vmgr, 0, sizeof(vmgr));
	vmgr.subsys_num = 1;
	vmgr.dev_ctx[0].spinlock = &sl1;
	dec_dev.priv_data = &vmgr;
	dev.drvdata = &dec_dev;
	dev.of_node = NULL;
	memset(&pm, 0, sizeof(pm));
	pm.dev = &dev;
	pm.vdec_rg = &vdec_rg;
	pm.subsys_rg = &subsys_rg;
	pm.vdec_clk = &clk;
	pm.runtime_init = true;
	strcpy(pm.tbu_name, "media1_smmu_tbu0");
	strcpy(pm.sid_name, "media1_smmu_sid0");
	pm.sid = 4;
	pm.ssid = 0;
	pthread_mutex_init(&pm.pm_sr_lock, NULL);
	subsys_mgr.hantrodec_data.cores = 1;

	/*
	 * 1. Full decoding lifecycle:
	 *    open -> runtime_resume -> runtime_suspend -> runtime_resume -> runtime_suspend -> close
	 *    Verifies OS4.0.5.0 single-domain SMMU TBU ownership: media1_smmu_tbu0
	 *    transitions strictly 1 ON (in vdec_subsys_hw_init) and 1 OFF (in vdec_subsys_hw_deinit),
	 *    stays 1 across every core runtime PM cycle and QoS/AXIFE programming,
	 *    with zero double-ON or double-OFF protocol violations.
	 */
	reset_vdec_fixture(&pm, &vdec_rg, &subsys_rg);
	{
		int r_open = vdec_power_on(&pm, POWER_VDEC_SUBSYS);
		int tbu_after_open = g_vdec_tbu_on;
		int r_res1 = vdec_power_on(&pm, POWER_VDEC_CORE);
		int tbu_during_core1 = g_vdec_tbu_on;
		vdec_power_off(&pm, POWER_VDEC_CORE);
		int tbu_after_susp1 = g_vdec_tbu_on;
		int r_res2 = vdec_power_on(&pm, POWER_VDEC_CORE);
		int tbu_during_core2 = g_vdec_tbu_on;
		vdec_power_off(&pm, POWER_VDEC_CORE);
		int tbu_after_susp2 = g_vdec_tbu_on;
		vdec_power_off(&pm, POWER_VDEC_SUBSYS);

		EXPECT_TRUE("B1_VDEC_FULL_LIFECYCLE_SINGLE_TBU",
			    r_open == 0 && r_res1 == 0 && r_res2 == 0 &&
			    tbu_after_open == 1 && tbu_during_core1 == 1 &&
			    tbu_after_susp1 == 1 && tbu_during_core2 == 1 &&
			    tbu_after_susp2 == 1 &&
			    g_vdec_tbu_on == 0 && g_vdec_tcu_on == 0 &&
			    g_vdec_tcu_on_cnt == 1 && g_vdec_tcu_off_cnt == 1 &&
			    g_vdec_sid_set_cnt == 1 &&
			    g_vdec_tbu_on_cnt == 1 && g_vdec_tbu_off_cnt == 1 &&
			    g_vdec_tbu_double_on_errs == 0 && g_vdec_tbu_double_off_errs == 0 &&
			    g_vdec_tcu_double_on_errs == 0 && g_vdec_tcu_double_off_errs == 0 &&
			    g_vdec_tbu_on_without_tcu_errs == 0 && g_vdec_tcu_off_with_tbu_on_errs == 0 &&
			    g_vdec_qos_write_cnt == 12 && g_vdec_qos_tbu_on_cnt == 12 &&
			    g_vdec_axife_en_cnt == 2 && g_vdec_axife_tbu_on_cnt == 2 &&
			    subsys_rg.refcnt == 0 && vdec_rg.refcnt == 0 && g_vdec_clk_enabled == 0 &&
			    atomic_read(&pm.power_count[POWER_VDEC_CORE]) == 0 &&
			    atomic_read(&pm.power_count[POWER_VDEC_SUBSYS]) == 0 &&
			    g_trace_len >= 19 &&
			    g_trace[0] == EV_VDEC_TCU_ON &&
			    g_trace[1] == EV_VDEC_SID_SET &&
			    g_trace[2] == EV_VDEC_TBU_ON &&
			    g_trace[3] == EV_VDEC_QOS_WRITE &&
			    g_trace[g_trace_len - 2] == EV_VDEC_TBU_OFF &&
			    g_trace[g_trace_len - 1] == EV_VDEC_TCU_OFF,
			    "open=%d res1=%d res2=%d tbu_seq=%d,%d,%d,%d,%d->%d on=%d off=%d dbl_on=%d dbl_off=%d qos=%d/%d axife=%d/%d",
			    r_open, r_res1, r_res2, tbu_after_open, tbu_during_core1,
			    tbu_after_susp1, tbu_during_core2, tbu_after_susp2, g_vdec_tbu_on,
			    g_vdec_tbu_on_cnt, g_vdec_tbu_off_cnt,
			    g_vdec_tbu_double_on_errs, g_vdec_tbu_double_off_errs,
			    g_vdec_qos_tbu_on_cnt, g_vdec_qos_write_cnt,
			    g_vdec_axife_tbu_on_cnt, g_vdec_axife_en_cnt);
	}

	/*
	 * 2. Inverted release order (daemon abnormal exit):
	 *    open -> runtime_resume -> close -> runtime_suspend
	 *    TBU must remain ON after close while core is still powered, and power off
	 *    strictly once when runtime_suspend drops power_count[SUBSYS] to 0.
	 */
	reset_vdec_fixture(&pm, &vdec_rg, &subsys_rg);
	{
		int r_open = vdec_power_on(&pm, POWER_VDEC_SUBSYS);
		int r_res = vdec_power_on(&pm, POWER_VDEC_CORE);
		vdec_power_off(&pm, POWER_VDEC_SUBSYS);
		int tbu_after_close_with_core = g_vdec_tbu_on;
		int subsys_cnt_after_close = atomic_read(&pm.power_count[POWER_VDEC_SUBSYS]);
		vdec_power_off(&pm, POWER_VDEC_CORE);

		EXPECT_TRUE("B1_VDEC_INVERTED_CLOSE_BEFORE_RPM_SUSPEND_SINGLE_TBU",
			    r_open == 0 && r_res == 0 &&
			    tbu_after_close_with_core == 1 && subsys_cnt_after_close == 1 &&
			    g_vdec_tbu_on == 0 && g_vdec_tcu_on == 0 &&
			    g_vdec_tbu_on_cnt == 1 && g_vdec_tbu_off_cnt == 1 &&
			    g_vdec_tcu_on_cnt == 1 && g_vdec_tcu_off_cnt == 1 &&
			    g_vdec_tbu_double_on_errs == 0 && g_vdec_tbu_double_off_errs == 0 &&
			    subsys_rg.refcnt == 0 && vdec_rg.refcnt == 0 && g_vdec_clk_enabled == 0 &&
			    atomic_read(&pm.power_count[POWER_VDEC_CORE]) == 0 &&
			    atomic_read(&pm.power_count[POWER_VDEC_SUBSYS]) == 0,
			    "open=%d res=%d tbu_mid=%d sub_mid=%d tbu=%d on=%d off=%d dbl_on=%d dbl_off=%d",
			    r_open, r_res, tbu_after_close_with_core, subsys_cnt_after_close,
			    g_vdec_tbu_on, g_vdec_tbu_on_cnt, g_vdec_tbu_off_cnt,
			    g_vdec_tbu_double_on_errs, g_vdec_tbu_double_off_errs);
	}

	/* 3. Regulator failure during core power-on: NO BUG_ON, clean clk rollback, TBU untouched */
	reset_vdec_fixture(&pm, &vdec_rg, &subsys_rg);
	{
		int r_open = vdec_power_on(&pm, POWER_VDEC_SUBSYS);
		vdec_rg.fail_enable_ret = -EIO;
		ret = vdec_power_on(&pm, POWER_VDEC_CORE);
		vdec_rg.fail_enable_ret = 0;
		int tbu_after_rg_fail = g_vdec_tbu_on;
		vdec_power_off(&pm, POWER_VDEC_SUBSYS);

		EXPECT_TRUE("B1_VDEC_RG_FAIL_NO_BUG_ON",
			    r_open == 0 && ret == -EIO && g_bug_on_hits == 0 &&
			    g_vdec_clk_enabled == 0 && vdec_rg.refcnt == 0 && subsys_rg.refcnt == 0 &&
			    tbu_after_rg_fail == 1 && g_vdec_tbu_on == 0 &&
			    g_vdec_tbu_on_cnt == 1 && g_vdec_tbu_off_cnt == 1 &&
			    g_vdec_tbu_double_on_errs == 0 && g_vdec_tbu_double_off_errs == 0 &&
			    atomic_read(&pm.power_count[POWER_VDEC_CORE]) == 0 &&
			    atomic_read(&pm.power_count[POWER_VDEC_SUBSYS]) == 0,
			    "open=%d ret=%d bug_on=%d clk=%d rg=%d tbu_mid=%d tbu=%d on=%d off=%d",
			    r_open, ret, g_bug_on_hits, g_vdec_clk_enabled, vdec_rg.refcnt,
			    tbu_after_rg_fail, g_vdec_tbu_on, g_vdec_tbu_on_cnt, g_vdec_tbu_off_cnt);
	}

	/*
	 * 4. vdec_core_hw_config failure (qos_table NULL) while subsys is open:
	 *    NO BUG_ON, full core clk/regulator rollback, TBU remains ON for surviving subsys,
	 *    then close powers TBU off strictly once.
	 */
	reset_vdec_fixture(&pm, &vdec_rg, &subsys_rg);
	{
		int r_open = vdec_power_on(&pm, POWER_VDEC_SUBSYS);
		g_qos_table_null = true;
		ret = vdec_power_on(&pm, POWER_VDEC_CORE);
		g_qos_table_null = false;
		int tbu_after_qos_fail = g_vdec_tbu_on;
		int tbu_off_after_qos_fail = g_vdec_tbu_off_cnt;
		int core_rg_after_qos_fail = vdec_rg.refcnt;
		int core_clk_after_qos_fail = g_vdec_clk_enabled;
		unsigned long rate_after_qos_fail = g_vdec_clk_rate;
		vdec_power_off(&pm, POWER_VDEC_SUBSYS);

		EXPECT_TRUE("B1_VDEC_HW_CFG_FAIL_ROLLBACK",
			    r_open == 0 && ret == -EINVAL && g_bug_on_hits == 0 &&
			    tbu_after_qos_fail == 1 && tbu_off_after_qos_fail == 0 &&
			    core_rg_after_qos_fail == 0 && core_clk_after_qos_fail == 0 &&
			    rate_after_qos_fail == 100 &&
			    g_vdec_tbu_on == 0 && g_vdec_tcu_on == 0 &&
			    g_vdec_tbu_on_cnt == 1 && g_vdec_tbu_off_cnt == 1 &&
			    g_vdec_tbu_double_on_errs == 0 && g_vdec_tbu_double_off_errs == 0 &&
			    subsys_rg.refcnt == 0 &&
			    atomic_read(&pm.power_count[POWER_VDEC_CORE]) == 0 &&
			    atomic_read(&pm.power_count[POWER_VDEC_SUBSYS]) == 0,
			    "open=%d ret=%d bug_on=%d tbu_mid=%d off_mid=%d rg=%d clk=%d rate=%lu on=%d off=%d dbl_on=%d dbl_off=%d",
			    r_open, ret, g_bug_on_hits, tbu_after_qos_fail, tbu_off_after_qos_fail,
			    core_rg_after_qos_fail, core_clk_after_qos_fail, rate_after_qos_fail,
			    g_vdec_tbu_on_cnt, g_vdec_tbu_off_cnt,
			    g_vdec_tbu_double_on_errs, g_vdec_tbu_double_off_errs);
	}

	/* 5. Subsys TBU power-on failure rolls back TCU and subsys regulator cleanly */
	reset_vdec_fixture(&pm, &vdec_rg, &subsys_rg);
	g_vdec_tbu_fail_ret = -EIO;
	ret = vdec_power_on(&pm, POWER_VDEC_SUBSYS);
	g_vdec_tbu_fail_ret = 0;
	EXPECT_TRUE("B1_VDEC_SUBSYS_TBU_FAIL_ROLLBACK",
		    ret == -EIO && g_bug_on_hits == 0 &&
		    subsys_rg.refcnt == 0 && g_vdec_tcu_on == 0 && g_vdec_tbu_on == 0 &&
		    g_vdec_tcu_on_cnt == 1 && g_vdec_tcu_off_cnt == 1 &&
		    g_vdec_tbu_on_cnt == 0 && g_vdec_tbu_off_cnt == 0 &&
		    atomic_read(&pm.power_count[POWER_VDEC_SUBSYS]) == 0,
		    "ret=%d bug=%d sub_rg=%d tcu=%d tbu=%d tcu_on=%d tcu_off=%d",
		    ret, g_bug_on_hits, subsys_rg.refcnt, g_vdec_tcu_on, g_vdec_tbu_on,
		    g_vdec_tcu_on_cnt, g_vdec_tcu_off_cnt);

	/* 6. force_power_on qos_cfg failure rollback & force SR full cycle */
	reset_vdec_fixture(&pm, &vdec_rg, &subsys_rg);
	{
		int r_open = vdec_power_on(&pm, POWER_VDEC_SUBSYS);
		g_qos_table_null = true;
		ret = vdec_force_power_on(&pm, POWER_VDEC_CORE);
		g_qos_table_null = false;
		int tbu_after_force_fail = g_vdec_tbu_on;
		vdec_power_off(&pm, POWER_VDEC_SUBSYS);

		EXPECT_TRUE("B1_VDEC_FORCE_HW_CFG_ROLLBACK",
			    r_open == 0 && ret == -EINVAL && g_bug_on_hits == 0 &&
			    tbu_after_force_fail == 1 && g_vdec_tbu_on == 0 &&
			    g_vdec_tbu_on_cnt == 1 && g_vdec_tbu_off_cnt == 1 &&
			    g_vdec_tbu_double_on_errs == 0 && g_vdec_tbu_double_off_errs == 0 &&
			    vdec_rg.refcnt == 0 && subsys_rg.refcnt == 0 && g_vdec_clk_enabled == 0,
			    "open=%d ret=%d bug_on=%d tbu_mid=%d tbu=%d on=%d off=%d dbl_on=%d rg=%d clk=%d",
			    r_open, ret, g_bug_on_hits, tbu_after_force_fail, g_vdec_tbu_on,
			    g_vdec_tbu_on_cnt, g_vdec_tbu_off_cnt, g_vdec_tbu_double_on_errs,
			    vdec_rg.refcnt, g_vdec_clk_enabled);
	}

	reset_vdec_fixture(&pm, &vdec_rg, &subsys_rg);
	{
		pm.cur_always_on = true;
		int r_fsub = vdec_force_power_on(&pm, POWER_VDEC_SUBSYS);
		int r_fcore = vdec_force_power_on(&pm, POWER_VDEC_CORE);
		vdec_force_power_off(&pm, POWER_VDEC_CORE);
		int tbu_after_fcore_off = g_vdec_tbu_on;
		vdec_force_power_off(&pm, POWER_VDEC_SUBSYS);

		EXPECT_TRUE("B1_VDEC_FORCE_SYMMETRIC_TBU",
			    r_fsub == 0 && r_fcore == 0 && tbu_after_fcore_off == 1 &&
			    g_vdec_tbu_on == 0 && g_vdec_tcu_on == 0 &&
			    g_vdec_tbu_on_cnt == 1 && g_vdec_tbu_off_cnt == 1 &&
			    g_vdec_tcu_on_cnt == 1 && g_vdec_tcu_off_cnt == 1 &&
			    g_vdec_tbu_double_on_errs == 0 && g_vdec_tbu_double_off_errs == 0 &&
			    vdec_rg.refcnt == 0 && subsys_rg.refcnt == 0 && g_vdec_clk_enabled == 0,
			    "fsub=%d fcore=%d tbu_mid=%d tbu=%d on=%d off=%d dbl_on=%d dbl_off=%d rg=%d clk=%d",
			    r_fsub, r_fcore, tbu_after_fcore_off, g_vdec_tbu_on,
			    g_vdec_tbu_on_cnt, g_vdec_tbu_off_cnt,
			    g_vdec_tbu_double_on_errs, g_vdec_tbu_double_off_errs,
			    vdec_rg.refcnt, g_vdec_clk_enabled);
	}

	/* 7. NULL pm->dev safety guards in vdec_subsys_hw_init/deinit & core/power_off paths */
	reset_vdec_fixture(&pm, &vdec_rg, &subsys_rg);
	{
		vdec_power_mgr pm_null_dev = pm;
		pm_null_dev.dev = NULL;
		int r_sub_init = vdec_subsys_hw_init(&pm_null_dev);
		vdec_subsys_hw_deinit(&pm_null_dev);
		vdec_power_off(&pm_null_dev, POWER_VDEC_CORE);
		pm_null_dev.cur_always_on = true;
		vdec_force_power_off(&pm_null_dev, POWER_VDEC_CORE);
		/*
		 * Only invoke vdec_core_hw_config(&pm_null_dev) when subsys_hw_init
		 * guarded NULL dev (pre-R1 1a00159 lacks the NULL dec_dev check and
		 * would SIGSEGV before completing remaining negative-mutation checks).
		 */
		int r_core_cfg = (g_vdec_null_dev_smmu_calls == 0)
			? vdec_core_hw_config(&pm_null_dev)
			: -EFAULT;

		EXPECT_TRUE("B1_VDEC_NULL_DEV_GUARDS",
			    r_sub_init == -EINVAL && r_core_cfg == -EINVAL &&
			    g_vdec_null_dev_smmu_calls == 0 &&
			    g_vdec_tcu_on == 0 && g_vdec_tbu_on == 0,
			    "sub_init=%d core_cfg=%d null_smmu_calls=%d",
			    r_sub_init, r_core_cfg, g_vdec_null_dev_smmu_calls);
	}
}

static void test_venc_power_rollback_and_deferred_open(void)
{
	struct regulator venc_rg = { .name = "venc", .refcnt = 0 };
	struct regulator media2_rg = { .name = "media2", .refcnt = 0 };
	venc_clock vclk = { .default_rate = 200, .work_rate = 900 };
	spinlock_t sl1, sl2;
	vcmd_mgr_t vmgr;
	venc_power_mgr pm;
	struct hantroenc_dev enc_dev;
	struct device dev;
	struct inode ino = { 0 };
	struct file filp = { 0 };
	int ret;

	pthread_mutex_init(&sl1, NULL);
	pthread_mutex_init(&sl2, NULL);
	memset(&vmgr, 0, sizeof(vmgr));
	vmgr.subsys_num = 1;
	vmgr.dev_ctx[0].spinlock = &sl1;
	vmgr.dev_ctx[0].po_spinlock = &sl2;
	vmgr.module_mgr[0].sem.wait_list.prev = &vmgr.module_mgr[0].sem.wait_list;
	vmgr.module_mgr[0].sem.wait_list.next = &vmgr.module_mgr[0].sem.wait_list;
	vmgr.module_mgr[0].sem.count = 1;
	for (int i = 0; i < SLOT_NUM_CMDBUF; i++)
		pthread_mutex_init(&vmgr.objs[i].slot_lock, NULL);

	memset(&pm, 0, sizeof(pm));
	pm.dev = &dev;
	pm.venc_rg = &venc_rg;
	pm.media2_rg = &media2_rg;
	pm.venc_clk = &vclk;
	mutex_init(&pm.pm_lock);

	enc_dev.pm = &pm;
	enc_dev.priv_data = &vmgr;
	dev.drvdata = &enc_dev;
	dev.of_node = NULL;
	platform_dev = &dev;
	vcmd_manager = &vmgr;

	/* 1. POWER_MEDIA2_SUBSYS on, then POWER_VENC_SUBSYS fails in hw_init */
	reset_globals();
	ret = venc_power_on(&pm, POWER_MEDIA2_SUBSYS);
	EXPECT_TRUE("B1_VENC_MEDIA2_ON", ret == 0 && media2_rg.refcnt == 1 && g_venc_tcu_refcnt == 1,
		    "ret=%d m2=%d tcu=%d", ret, media2_rg.refcnt, g_venc_tcu_refcnt);

	g_venc_hw_init_fail_ret = -EIO;
	ret = venc_power_on(&pm, POWER_VENC_SUBSYS);
	EXPECT_TRUE("B1_VENC_HWINIT_FAIL_NO_BUGON_AND_TBU_ROLLBACK",
		    ret == -EIO && g_bug_on_hits == 0 &&
		    g_venc_tbu_refcnt == 0 && venc_rg.refcnt == 0 && g_venc_clk_enabled == 0 &&
		    media2_rg.refcnt == 1 && g_venc_tcu_refcnt == 1,
		    "ret=%d bug=%d tbu=%d vrg=%d clk=%d m2=%d tcu=%d",
		    ret, g_bug_on_hits, g_venc_tbu_refcnt, venc_rg.refcnt,
		    g_venc_clk_enabled, media2_rg.refcnt, g_venc_tcu_refcnt);
	g_venc_hw_init_fail_ret = 0;

	/* 2. POWER_VENC_SUBSYS regulator failure must NOT touch media2/tcu */
	venc_rg.fail_enable_ret = -EBUSY;
	ret = venc_power_on(&pm, POWER_VENC_SUBSYS);
	EXPECT_TRUE("B1_VENC_RG_FAIL_ISOLATES_MEDIA2",
		    ret == -EBUSY && g_bug_on_hits == 0 &&
		    g_venc_clk_enabled == 0 && media2_rg.refcnt == 1 && g_venc_tcu_refcnt == 1,
		    "ret=%d bug=%d clk=%d m2=%d tcu=%d",
		    ret, g_bug_on_hits, g_venc_clk_enabled, media2_rg.refcnt, g_venc_tcu_refcnt);
	venc_rg.fail_enable_ret = 0;

	venc_power_off(&pm, POWER_MEDIA2_SUBSYS);
	EXPECT_TRUE("B1_VENC_MEDIA2_OFF_CLEAN", media2_rg.refcnt == 0 && g_venc_tcu_refcnt == 0,
		    "m2=%d tcu=%d", media2_rg.refcnt, g_venc_tcu_refcnt);

	/* 3. hantroenc_power_on media2 failure must unlock pm_lock */
	reset_globals();
	media2_rg.fail_enable_ret = -ENODEV;
	ret = hantroenc_power_on(&pm);
	EXPECT_TRUE("B1_VENC_PROBE_MEDIA2_FAIL_UNLOCKS_MUTEX",
		    ret == -ENODEV && g_bug_on_hits == 0 && pm.pm_lock.lock_depth == 0,
		    "ret=%d bug=%d lock_depth=%d", ret, g_bug_on_hits, pm.pm_lock.lock_depth);
	if (pm.pm_lock.lock_depth > 0)
		mutex_unlock(&pm.pm_lock);
	media2_rg.fail_enable_ret = 0;

	/* 4. Deferred hantrovcmd_open() + symmetric probe-only hantrovcmd_release() */
	reset_globals();
	ret = hantrovcmd_open(&ino, &filp);
	EXPECT_TRUE("B1_VENC_OPEN_NO_EAGER_POWERON",
		    ret == 0 && media2_rg.refcnt == 0 && venc_rg.refcnt == 0 &&
		    g_venc_tcu_refcnt == 0 && g_venc_tbu_refcnt == 0,
		    "ret=%d m2=%d vrg=%d tcu=%d tbu=%d",
		    ret, media2_rg.refcnt, venc_rg.refcnt, g_venc_tcu_refcnt, g_venc_tbu_refcnt);

	ret = hantrovcmd_release(&ino, &filp);
	EXPECT_TRUE("B1_VENC_PROBE_ONLY_RELEASE_ZERO_REFCNT",
		    ret == 0 && media2_rg.refcnt == 0 && venc_rg.refcnt == 0 &&
		    g_vmalloc_balance == 0 && g_po_alloc_balance == 0,
		    "ret=%d m2=%d vrg=%d vmalloc=%d po=%d",
		    ret, media2_rg.refcnt, venc_rg.refcnt, g_vmalloc_balance, g_po_alloc_balance);

	/* 5. Multi-threaded deferred power-on + symmetric release (TSan exercised!) */
#ifdef HAS_HANTROVCMD_CTX_POWER_GET
	reset_globals();
	ret = hantrovcmd_open(&ino, &filp);
	EXPECT_TRUE("B1_VENC_OPEN_FOR_CONCURRENT_GET", ret == 0 && filp.private_data != NULL,
		    "ret=%d", ret);
	{
		pthread_t th[4];
		struct pwr_thread_arg args[4];
		for (int i = 0; i < 4; i++) {
			args[i].ctx = (struct vcmd_priv_ctx *)filp.private_data;
			args[i].ret = -1;
			pthread_create(&th[i], NULL, pwr_get_worker, &args[i]);
		}
		for (int i = 0; i < 4; i++)
			pthread_join(th[i], NULL);
		EXPECT_TRUE("B1_VENC_CONCURRENT_CTX_POWER_GET",
			    args[0].ret == 0 && args[1].ret == 0 &&
			    args[2].ret == 0 && args[3].ret == 0 &&
			    media2_rg.refcnt == 1 && venc_rg.refcnt == 1 &&
			    g_venc_tcu_refcnt == 1 && g_venc_tbu_refcnt == 1,
			    "rets=%d,%d,%d,%d m2=%d vrg=%d tcu=%d tbu=%d",
			    args[0].ret, args[1].ret, args[2].ret, args[3].ret,
			    media2_rg.refcnt, venc_rg.refcnt, g_venc_tcu_refcnt, g_venc_tbu_refcnt);
	}
	ret = hantrovcmd_release(&ino, &filp);
	EXPECT_TRUE("B1_VENC_ACTIVE_RELEASE_SYMMETRIC",
		    ret == 0 && media2_rg.refcnt == 0 && venc_rg.refcnt == 0 &&
		    g_venc_tcu_refcnt == 0 && g_venc_tbu_refcnt == 0 &&
		    g_vmalloc_balance == 0 && g_po_alloc_balance == 0,
		    "ret=%d m2=%d vrg=%d tcu=%d tbu=%d",
		    ret, media2_rg.refcnt, venc_rg.refcnt, g_venc_tcu_refcnt, g_venc_tbu_refcnt);
#else
	record_failure("B1_VENC_CONCURRENT_CTX_POWER_GET", "missing hantrovcmd_ctx_power_get");
#endif
}

static void test_venc_parse_dts_and_ioctl(void)
{
	struct device_node np = { .name = "xring_vpu_venc" };
	struct platform_device pdev = { .dev = { .of_node = &np } };
	int ret;

	/* OS4 DTB with axife0-size = 0x1000 */
	memset(vcmd_core_array, 0, sizeof(vcmd_core_array));
	vcmd_core_array[0].submodule_cfg[SUB_MOD_AXIFE0].io_size = 0x200;
	g_dts_has_axife0_size = true;
	g_dts_axife0_size_val = 0x1000;
	ret = venc_parse_dts(&pdev);
	EXPECT_TRUE("B1_VENC_DTS_OS4_AXIFE0_SIZE",
		    ret == 0 && vcmd_core_array[0].submodule_cfg[SUB_MOD_AXIFE0].io_size == 0x1000,
		    "ret=%d axife0_size=0x%x", ret, vcmd_core_array[0].submodule_cfg[SUB_MOD_AXIFE0].io_size);

	/* OS3 DTB without axife0-size keeps default */
	vcmd_core_array[0].submodule_cfg[SUB_MOD_AXIFE0].io_size = 0x200;
	g_dts_has_axife0_size = false;
	ret = venc_parse_dts(&pdev);
	EXPECT_TRUE("B1_VENC_DTS_OS3_FALLBACK",
		    ret == 0 && vcmd_core_array[0].submodule_cfg[SUB_MOD_AXIFE0].io_size == 0x200,
		    "ret=%d axife0_size=0x%x", ret, vcmd_core_array[0].submodule_cfg[SUB_MOD_AXIFE0].io_size);

	/* 0xc0086b1b SET_CMDBUF_POOL_BASE ioctl contract */
	{
		unsigned long base_ok = 0x10000UL;
		unsigned long base_zero = 0UL;
		unsigned long base_bad = 0x1234UL;
		long r1 = b1_dispatch_set_cmdbuf_pool_base(HANTRO_IOCH_SET_CMDBUF_POOL_BASE, (unsigned long)&base_ok);
		long r2 = b1_dispatch_set_cmdbuf_pool_base(HANTRO_IOCH_SET_CMDBUF_POOL_BASE, (unsigned long)&base_zero);
		long r3 = b1_dispatch_set_cmdbuf_pool_base(HANTRO_IOCH_SET_CMDBUF_POOL_BASE, (unsigned long)&base_bad);
		g_fail_copy_from_user = true;
		long r4 = b1_dispatch_set_cmdbuf_pool_base(HANTRO_IOCH_SET_CMDBUF_POOL_BASE, (unsigned long)&base_ok);
		g_fail_copy_from_user = false;
		EXPECT_TRUE("B1_VENC_IOCTL_SET_CMDBUF_POOL_BASE",
			    r1 == 0 && r2 == 0 && r3 == -EINVAL && r4 == -EFAULT,
			    "r1=%ld r2=%ld r3=%ld r4=%ld", r1, r2, r3, r4);
	}
}

int main(void)
{
	int fd_before = count_open_fds();

	test_qos_readback_mismatch();
	test_vdec_tbu_order_and_rollback();
	test_venc_power_rollback_and_deferred_open();
	test_venc_parse_dts_and_ioctl();

	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "fd_before=%d fd_after=%d", fd_before, fd_after);

	if (g_failures > 0) {
		fprintf(stderr, "B1_VPU_SUITE_FAILED failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("B1_VPU_SUITE_PASS fd_delta=0\n");
	return 0;
}
