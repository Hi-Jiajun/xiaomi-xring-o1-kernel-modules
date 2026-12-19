// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode host test suite for PCIe P2-B4-1 (pcie-xring.c).
 * Compiled with -DXRING_PCIE_R8R7_HOST_TEST=1 under Normal/ASan+UBSan+LSan/TSan.
 */
#define XRING_PCIE_R8R7_HOST_TEST 1

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int irqreturn_t;

#define IRQ_NONE 0
#define IRQ_HANDLED 1
#define BIT(n) (1U << (n))
#define SYS_INT_PER_REG 32
#define SYS_INT_SET_NUM 4
#define SYS_INT_BLOCK_SIZE 0x10
#define PCIE_CTRL_SYS_INT0_IRQ_INT_MASK 0x00
#define PCIE_CTRL_SYS_INT1_IRQ_INT_MASK 0x10
#define PCIE_CTRL_SYS_INT2_IRQ_INT_MASK 0x20
#define PCIE_CTRL_SYS_INT3_IRQ_INT_MASK 0x30
#define PCIE_CTRL_SYS_INT0_IRQ_INT_STATUS 0x04
#define PCIE_CTRL_SYS_INT0_IRQ_INT_RAW 0x08
#define PCI_EXP_LNKCTL2_TLS_2_5GT 1
enum sys_int_reg_count { SYS_INT_COUNTER0, SYS_INT_COUNTER1, SYS_INT_COUNTER2, SYS_INT_COUNTER3 };
struct device_attribute { int dummy; };
static int kstrtoint(const char *s, unsigned int base, int *res)
{
	char *end = NULL;
	long v = strtol(s, &end, (int)base);
	if (end == s)
		return -EINVAL;
	*res = (int)v;
	return 0;
}

#define container_of(ptr, type, member) ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define READ_ONCE(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
enum ord_kind {
	ORD_WRITEL_MASK = 1,
	ORD_READL_MASK,
	ORD_SMP_WMB,
	ORD_FLAG_TRUE,
	ORD_FLAG_FALSE,
};
static bool g_ord_trace;
static void ord_note_flag(const void *addr, bool val);
static void ord_note_wmb(void);
#define WRITE_ONCE(x, v) do { \
	__typeof__(x) __wo_v = (v); \
	__atomic_store_n(&(x), __wo_v, __ATOMIC_RELAXED); \
	if (g_ord_trace) \
		ord_note_flag(&(x), (bool)__wo_v); \
} while (0)
#define smp_mb() atomic_thread_fence(memory_order_seq_cst)
#define smp_wmb() do { atomic_thread_fence(memory_order_release); if (g_ord_trace) ord_note_wmb(); } while (0)
#define dev_info(d, ...) do { (void)(d); } while (0)
#define dev_err(d, ...) do { (void)(d); } while (0)
#define dev_err_ratelimited(d, ...) do { (void)(d); } while (0)

static _Atomic int g_checks, g_fails;
#define CHECK(cond, msg) do { \
	atomic_fetch_add(&g_checks, 1); \
	if (!(cond)) { \
		fprintf(stderr, "[FAIL] %s:%d: %s\n", __func__, __LINE__, msg); \
		atomic_fetch_add(&g_fails, 1); \
	} \
} while (0)

struct device_node { int dummy; };
struct device { struct device_node *of_node; void *drvdata; };
struct platform_device { struct device dev; };
struct clk { int refcnt; bool fail; };
struct xring_pcie_clk {
	struct clk *pclk_hss2_tcu_slv, *aclk_hss2_tcu, *clk_tcu_tpc;
	struct clk *pclk_pcie_apb, *aclk_pcie_axi_slv, *aclk_hss2_tbu;
	struct clk *aclk_pcie_axi_mst, *clk_pcie_aux, *clk_pcie_tpc;
	struct clk *clk_pcie_fw, *clk_pcie_pll;
};
struct dw_pcie;
struct dw_pcie_ops { void (*stop_link)(struct dw_pcie *); };
struct dw_pcie_rp { int dummy; };
struct dw_pcie { struct device *dev; struct dw_pcie_rp pp; const struct dw_pcie_ops *ops; };
struct xring_pcie {
	struct dw_pcie *pci;
	struct xring_pcie_clk *clk;
	u8 *pci_ctrl;
	u32 sys_int_mask[SYS_INT_SET_NUM];
	int sys_intr;
	bool is_fpga;
	bool clk_enable;
	bool pll_enabled;
	bool sys_irq_requested;
	bool sysint_mask_flag;
	bool insr;
};

static void *platform_get_drvdata(struct platform_device *p) { return p->dev.drvdata; }

/* IRQ synchronization & concurrency fault check */
static pthread_rwlock_t g_irq_rwlock = PTHREAD_RWLOCK_INITIALIZER;
static _Atomic bool g_mmio_allowed = true;
static _Atomic int g_mmio_reads, g_mmio_writes, g_mmio_while_off;
static _Atomic u32 g_ctrl_regs[64];

enum ev {
	EV_MASK = 1, EV_CLEAR, EV_SYNC_IRQ, EV_DEV_RST, EV_PLL_DIS,
	EV_DIFFBUF, EV_RC_RST, EV_SRAM_FALSE, EV_DBI_RST, EV_CLK_DIS_FIRST,
};
static int g_tr[128], g_tr_n;
static bool g_record_tr = true;
static void tr(int e) { if (g_record_tr && g_tr_n < 128) g_tr[g_tr_n++] = e; }
static int tr_find(int from, int e) { for (int i = from; i < g_tr_n; i++) if (g_tr[i] == e) return i; return -1; }

struct ord_ev { int kind; u32 set; };
static struct ord_ev g_ord[64];
static int g_ord_n;
static bool g_posted_model;
static bool g_in_preempt_isr;
static u32 g_posted_mask[SYS_INT_SET_NUM];
static u32 g_hw_mask[SYS_INT_SET_NUM];
static u32 g_hw_raw[SYS_INT_SET_NUM];
static u32 g_rearm_raw[SYS_INT_SET_NUM];
static int g_preempt_probes;
static int g_level_storm_hits;
static int g_flag_true_while_enabled;
static struct xring_pcie *g_xp_ref;
static irqreturn_t xring_pcie_sys_irq_handler(int irq, void *arg);

static void ord_reset(void)
{
	g_ord_n = 0;
	g_preempt_probes = 0;
	g_level_storm_hits = 0;
	g_flag_true_while_enabled = 0;
}
static void ord_record(int kind, u32 set)
{
	if (g_ord_n < 64) {
		g_ord[g_ord_n].kind = kind;
		g_ord[g_ord_n].set = set;
		g_ord_n++;
	}
	if (g_in_preempt_isr || !g_xp_ref)
		return;
	bool line_high = false;
	for (int i = 0; i < SYS_INT_SET_NUM; i++)
		if (g_hw_raw[i] & ~g_hw_mask[i])
			line_high = true;
	if (line_high) {
		g_in_preempt_isr = true;
		g_preempt_probes++;
		if (READ_ONCE(g_xp_ref->sysint_mask_flag))
			g_flag_true_while_enabled++;
		if (xring_pcie_sys_irq_handler(g_xp_ref->sys_intr, g_xp_ref) == IRQ_NONE)
			g_level_storm_hits++;
		for (int i = 0; i < SYS_INT_SET_NUM; i++)
			g_hw_raw[i] = g_rearm_raw[i];
		g_in_preempt_isr = false;
	}
}
static void ord_note_flag(const void *addr, bool val)
{
	if (g_xp_ref && addr == (const void *)&g_xp_ref->sysint_mask_flag)
		ord_record(val ? ORD_FLAG_TRUE : ORD_FLAG_FALSE, 0);
}
static void ord_note_wmb(void)
{
	ord_record(ORD_SMP_WMB, 0);
}

static u32 readl(const void *addr)
{
	size_t off = (size_t)((const u8 *)addr - (const u8 *)g_ctrl_regs);
	size_t idx = off / 4;
	atomic_fetch_add(&g_mmio_reads, 1);
	if (!atomic_load_explicit(&g_mmio_allowed, memory_order_acquire))
		atomic_fetch_add(&g_mmio_while_off, 1);
	if (g_ord_trace) {
		u32 set = (u32)(off / SYS_INT_BLOCK_SIZE);
		u32 sub = (u32)(off % SYS_INT_BLOCK_SIZE);
		if (set < SYS_INT_SET_NUM && sub == PCIE_CTRL_SYS_INT0_IRQ_INT_STATUS)
			return g_hw_raw[set] & ~g_hw_mask[set];
		if (set < SYS_INT_SET_NUM && sub == PCIE_CTRL_SYS_INT0_IRQ_INT_MASK) {
			if (g_posted_model) {
				for (int i = 0; i < SYS_INT_SET_NUM; i++)
					g_hw_mask[i] = g_posted_mask[i];
			}
			u32 v = g_hw_mask[set];
			ord_record(ORD_READL_MASK, set);
			return v;
		}
	}
	return atomic_load_explicit(&g_ctrl_regs[idx], memory_order_relaxed);
}
static void writel(u32 val, void *addr)
{
	size_t off = (size_t)((const u8 *)addr - (const u8 *)g_ctrl_regs);
	size_t idx = off / 4;
	atomic_fetch_add(&g_mmio_writes, 1);
	if (!atomic_load_explicit(&g_mmio_allowed, memory_order_acquire))
		atomic_fetch_add(&g_mmio_while_off, 1);
	atomic_store_explicit(&g_ctrl_regs[idx], val, memory_order_relaxed);
	if (g_ord_trace) {
		u32 set = (u32)(off / SYS_INT_BLOCK_SIZE);
		u32 sub = (u32)(off % SYS_INT_BLOCK_SIZE);
		if (set < SYS_INT_SET_NUM && sub == PCIE_CTRL_SYS_INT0_IRQ_INT_RAW) {
			g_hw_raw[set] &= ~val;
			return;
		}
		if (set < SYS_INT_SET_NUM && sub == PCIE_CTRL_SYS_INT0_IRQ_INT_MASK) {
			if (g_posted_model)
				g_posted_mask[set] = val;
			else
				g_hw_mask[set] = val;
			ord_record(ORD_WRITEL_MASK, set);
			return;
		}
	}
	if (val == 0xffffffffU && (off % SYS_INT_BLOCK_SIZE) == PCIE_CTRL_SYS_INT0_IRQ_INT_MASK)
		tr(EV_MASK);
	if (val == 0xffffffffU && (off % SYS_INT_BLOCK_SIZE) == PCIE_CTRL_SYS_INT0_IRQ_INT_RAW)
		tr(EV_CLEAR);
}
static u32 peek_reg(u32 off) { return atomic_load(&g_ctrl_regs[off / 4]); }
static void poke_reg(u32 off, u32 val) { atomic_store(&g_ctrl_regs[off / 4], val); }

static _Atomic int g_sync_irq_calls;
static void synchronize_irq(unsigned int irq)
{
	(void)irq;
	tr(EV_SYNC_IRQ);
	atomic_fetch_add(&g_sync_irq_calls, 1);
	pthread_rwlock_wrlock(&g_irq_rwlock);
	pthread_rwlock_unlock(&g_irq_rwlock);
}

static bool g_prop_diffbuf = true;
static bool g_prop_fw_upd = true;
static int g_crg_ret, g_mem_sd_ret, g_pwr_de_ret, g_fw_ret, g_start_link_ret;
static int g_rc_init_calls;
static bool g_clk_seen_true_in_dis;
static bool g_first_clk_dis_recorded;

static int clk_prepare_enable(struct clk *c)
{
	if (c->fail)
		return -EIO;
	c->refcnt++;
	return 0;
}
static void clk_disable_unprepare(struct clk *c)
{
	if (!g_first_clk_dis_recorded && c != g_xp_ref->clk->clk_pcie_pll) {
		g_first_clk_dis_recorded = true;
		tr(EV_CLK_DIS_FIRST);
		if (READ_ONCE(g_xp_ref->clk_enable))
			g_clk_seen_true_in_dis = true;
		atomic_store(&g_mmio_allowed, false);
	}
	if (c == g_xp_ref->clk->clk_pcie_pll)
		tr(EV_PLL_DIS);
	c->refcnt--;
}
static bool of_property_read_bool(const struct device_node *np, const char *p)
{
	(void)np;
	if (strcmp(p, "l2-diffbuf-shutdown") == 0) return g_prop_diffbuf;
	if (strcmp(p, "phy_firmware_upd") == 0) return g_prop_fw_upd;
	return false;
}
static int of_property_read_variable_u32_array(const struct device_node *np, const char *p, u32 *out, size_t mn, size_t mx)
{
	(void)np; (void)p; (void)mx;
	for (size_t i = 0; i < mn; i++) out[i] = 0x10U + (u32)i;
	return (int)mn;
}
static void usleep_range(unsigned long a, unsigned long b) { (void)a; (void)b; }
static void xring_pcie_powerup_rst_assert(struct platform_device *p) { (void)p; }
static int xring_pcie_crg_init(struct platform_device *p)
{
	(void)p;
	if (!g_crg_ret) atomic_store(&g_mmio_allowed, true);
	return g_crg_ret;
}
static void xring_pcie_diffbuf_shutdown(struct xring_pcie *x, bool sd) { (void)x; if (sd) tr(EV_DIFFBUF); }
static void xring_pcie_dev_rst_deassert(struct xring_pcie *x) { (void)x; }
static void xring_pcie_dev_rst_assert(struct xring_pcie *x) { (void)x; tr(EV_DEV_RST); }
static void xring_pcie_rc_rst_assert(struct xring_pcie *x) { (void)x; tr(EV_RC_RST); }
static void xring_pcie_sram_load_done(struct xring_pcie *x, bool s) { (void)x; if (!s) tr(EV_SRAM_FALSE); }
static void xring_pcie_phy_init(struct xring_pcie *x) { (void)x; }
static void xring_pcie_clkreq_sw_mux_set(struct xring_pcie *x, int v) { (void)x; (void)v; }
static void xring_pcie_config_phy_pg_mode(struct xring_pcie *x, bool v) { (void)x; (void)v; }
static void xring_pcie_sram_boot_mode(struct xring_pcie *x) { (void)x; }
static int xring_pcie_mem_shutdown(struct platform_device *p) { (void)p; return g_mem_sd_ret; }
static int xring_pcie_powerup_rst_deassert(struct platform_device *p) { (void)p; return g_pwr_de_ret; }
static int xring_pcie_phy_firmware_upd(struct xring_pcie *x) { (void)x; return g_fw_ret; }
static void xring_pcie_unmask_sys_int(struct xring_pcie *xring_pcie);
static int xring_pcie_rc_init(struct dw_pcie_rp *pp)
{
	(void)pp;
	g_rc_init_calls++;
	xring_pcie_unmask_sys_int(g_xp_ref);
	return 0;
}
static void dw_pcie_setup_rc(struct dw_pcie_rp *pp) { (void)pp; }
static void xring_pcie_set_target_speed(struct dw_pcie *p, int s) { (void)p; (void)s; }
static int xring_pcie_start_link(struct dw_pcie *p) { (void)p; return g_start_link_ret; }
static void xring_pcie_irq_save_restore(struct xring_pcie *x, bool s) { (void)x; (void)s; }
static void bypass_smmu(struct platform_device *p) { (void)p; }
static void xring_pcie_xfer_pending(struct dw_pcie_rp *pp, bool v) { (void)pp; (void)v; }
static void xring_pcie_L12_doze(struct xring_pcie *x, int v) { (void)x; (void)v; }
static void xring_pcie_hss2_top_doze_unmask(struct xring_pcie *x, bool v) { (void)x; (void)v; }
static void xring_pcie_save_l1ss_ctrl(struct xring_pcie *x) { (void)x; }
static void xring_pcie_restore_l1ss_ctrl(struct xring_pcie *x) { (void)x; }
static int xring_pcie_config_l2(struct xring_pcie *x) { (void)x; return 0; }
static void xring_pcie_linkup_retry(struct platform_device *p, struct xring_pcie *x, struct device *d) { (void)p; (void)x; (void)d; }
static void xring_pcie_hss2_dbi_rst(struct platform_device *p)
{
	(void)p;
	tr(EV_DBI_RST);
	atomic_store(&g_mmio_allowed, false);
}
static void mock_stop_link(struct dw_pcie *p) { (void)p; }

/* Forward declare real extracted functions to intercept MASK/CLEAR in order check */
static void xring_pcie_mask_sys_int(struct xring_pcie *xring_pcie);
static void xring_pcie_clear_sys_int(struct xring_pcie *xring_pcie);

/* Wrap writel logging via raw register side-effects in order checks */
#include "pcie_r8r7.inc"

/* Note: pcie_ctrl uses pointer arithmetic in bytes in original kernel void __iomem *,
 * so we convert pci_ctrl in test struct via byte offset wrapper: */
static u8 *g_byte_base(void) { return (u8 *)g_ctrl_regs; }

static _Atomic bool g_stop_isr;
static void *isr_thread(void *arg)
{
	struct xring_pcie *xp = arg;
	while (!atomic_load_explicit(&g_stop_isr, memory_order_acquire)) {
		pthread_rwlock_rdlock(&g_irq_rwlock);
		(void)xring_pcie_sys_irq_handler(xp->sys_intr, xp);
		pthread_rwlock_unlock(&g_irq_rwlock);
	}
	return NULL;
}

int main(void)
{
	struct device_node np = { 0 };
	struct platform_device pdev = { .dev = { .of_node = &np } };
	struct clk c[11] = { 0 };
	struct xring_pcie_clk clks = {
		&c[0], &c[1], &c[2], &c[3], &c[4], &c[5], &c[6], &c[7], &c[8], &c[9], &c[10]
	};
	struct dw_pcie_ops dops = { .stop_link = mock_stop_link };
	struct dw_pcie pci = { .dev = &pdev.dev, .ops = &dops };
	struct xring_pcie xp = {
		.pci = &pci, .clk = &clks, .pci_ctrl = g_byte_base(),
		.sys_intr = 42, .sys_irq_requested = true, .sysint_mask_flag = true, .insr = true,
	};
	pdev.dev.drvdata = &xp;
	g_xp_ref = &xp;
	(void)tr_find;

	/* 1. sys_irq_handler gating */
	atomic_store(&g_mmio_allowed, false);
	atomic_store(&g_mmio_reads, 0);
	poke_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_STATUS, 0x55);
	CHECK(xring_pcie_sys_irq_handler(42, &xp) == IRQ_NONE && atomic_load(&g_mmio_reads) == 0,
	      "ISR skips MMIO when clk_enable=false");
	WRITE_ONCE(xp.clk_enable, true);
	CHECK(xring_pcie_sys_irq_handler(42, &xp) == IRQ_NONE && atomic_load(&g_mmio_reads) == 0,
	      "ISR skips MMIO when sysint_mask_flag=true");
	atomic_store(&g_mmio_allowed, true);
	WRITE_ONCE(xp.sysint_mask_flag, false);
	CHECK(xring_pcie_sys_irq_handler(42, &xp) == IRQ_HANDLED &&
	      peek_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_RAW) == 0x55,
	      "ISR handles & clears RAW when enabled and unmasked");

	/* 2. suspend_noirq masks, clears, syncs IRQ before DBI reset & disables clk_enable before clk_disable_unprepare */
	for (int i = 0; i < 11; i++) c[i].refcnt = 1;
	WRITE_ONCE(xp.clk_enable, true);
	xp.pll_enabled = true;
	WRITE_ONCE(xp.sysint_mask_flag, false);
	WRITE_ONCE(xp.insr, false);
	for (int i = 0; i < SYS_INT_SET_NUM; i++) {
		poke_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE, 0);
		poke_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_RAW + i * SYS_INT_BLOCK_SIZE, 0);
	}
	g_tr_n = 0;
	g_first_clk_dis_recorded = false;
	g_clk_seen_true_in_dis = false;
	atomic_store(&g_mmio_while_off, 0);
	CHECK(xring_pcie_suspend_noirq(&pdev.dev) == 0, "suspend_noirq ok");
	CHECK(READ_ONCE(xp.sysint_mask_flag) == true && READ_ONCE(xp.clk_enable) == false,
	      "suspend_noirq masks sys_int and clears clk_enable");
	CHECK(peek_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_MASK) == 0xffffffffU &&
	      peek_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_RAW) == 0xffffffffU,
	      "suspend_noirq wrote MASK=0xffffffff and RAW=0xffffffff");
	int p_sync = tr_find(0, EV_SYNC_IRQ);
	int p_dbi = tr_find(0, EV_DBI_RST);
	int p_cd = tr_find(0, EV_CLK_DIS_FIRST);
	CHECK(p_sync >= 0 && p_dbi > p_sync && p_cd > p_dbi,
	      "suspend_noirq: synchronize_irq < hss2_dbi_rst < clk_disable_unprepare");
	CHECK(!g_clk_seen_true_in_dis, "clk_enable cleared BEFORE first clk_disable_unprepare");
	CHECK(atomic_load(&g_mmio_while_off) == 0, "0 MMIO while off in suspend_noirq");

	/* 3. resume_noirq start_link fail -> err_resume masks+clears+syncs before dev_rst/pll/dbi, rc_rst+sram before dbi */
	g_start_link_ret = -ETIMEDOUT;
	g_crg_ret = g_fw_ret = 0;
	for (int i = 0; i < SYS_INT_SET_NUM; i++) {
		poke_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE, 0);
		poke_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_RAW + i * SYS_INT_BLOCK_SIZE, 0);
	}
	g_tr_n = 0;
	g_first_clk_dis_recorded = false;
	g_clk_seen_true_in_dis = false;
	atomic_store(&g_mmio_while_off, 0);
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == -ETIMEDOUT, "resume_noirq fails -ETIMEDOUT");
	CHECK(READ_ONCE(xp.sysint_mask_flag) == true && READ_ONCE(xp.clk_enable) == false &&
	      !xp.pll_enabled && READ_ONCE(xp.insr) == true,
	      "err_resume restores masked/off/insr state");
	for (int i = 0; i < SYS_INT_SET_NUM; i++) {
		CHECK(peek_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE) == 0xffffffffU,
		      "err_resume masks all SYS_INT sets");
		CHECK(peek_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_RAW + i * SYS_INT_BLOCK_SIZE) == 0xffffffffU,
		      "err_resume clears all SYS_INT RAW sets");
	}
	int e_dr = tr_find(0, EV_DEV_RST);
	int e_mk = tr_find(0, EV_MASK);
	int e_cl = tr_find(e_mk, EV_CLEAR);
	int e_sy = tr_find(e_cl, EV_SYNC_IRQ);
	int e_rc = tr_find(e_dr, EV_RC_RST);
	int e_sr = tr_find(e_dr, EV_SRAM_FALSE);
	int e_db = tr_find(e_dr, EV_DBI_RST);
	CHECK(e_mk >= 0 && e_cl > e_mk && e_sy > e_cl && e_sy < e_dr,
	      "err_resume: mask < clear < synchronize_irq < dev_rst_assert");
	CHECK(e_rc > e_dr && e_sr > e_rc && e_db > e_sr, "err_resume: rc_rst & sram_false precede dbi_rst");
	CHECK(atomic_load(&g_mmio_while_off) == 0, "0 MMIO while off in err_resume");
	for (int i = 0; i < 11; i++)
		CHECK(c[i].refcnt == 0, "all 11 clocks refcnt 0 after err_resume");

	/* 4. crg_init fail -> 0 MMIO touches */
	g_crg_ret = -EINVAL;
	atomic_store(&g_mmio_allowed, false);
	atomic_store(&g_mmio_writes, 0);
	g_tr_n = 0;
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == -EINVAL && atomic_load(&g_mmio_writes) == 0,
	      "crg_init fail performs 0 MMIO writes");
	g_crg_ret = 0;

	/* 5. phy_firmware_upd fail -> masks if unmasked, does NOT call rc_rst/sram_false in err_resume */
	g_fw_ret = -EIO;
	WRITE_ONCE(xp.sysint_mask_flag, false);
	g_tr_n = 0;
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == -EIO && READ_ONCE(xp.sysint_mask_flag) == true,
	      "fw fail still masks sys_int when unmasked");
	e_dr = tr_find(0, EV_DEV_RST);
	CHECK(tr_find(e_dr, EV_RC_RST) < 0 && tr_find(e_dr, EV_SRAM_FALSE) < 0,
	      "fw fail skips rc_rst/sram_false in err_resume");
	g_fw_ret = 0;

	/* 5b. P1-2: exact MMIO/barrier/flag ordering & same-core level-IRQ preemption */
	atomic_store(&g_mmio_allowed, true);
	WRITE_ONCE(xp.clk_enable, true);
	WRITE_ONCE(xp.sysint_mask_flag, false);
	for (int posted = 1; posted >= 0; posted--) {
		for (int i = 0; i < SYS_INT_SET_NUM; i++) {
			g_hw_mask[i] = g_posted_mask[i] = 0x10U + (u32)i;
			g_hw_raw[i] = g_rearm_raw[i] = 0x100U;
		}
		WRITE_ONCE(xp.sysint_mask_flag, false);
		g_posted_model = (posted != 0);
		ord_reset();
		g_ord_trace = true;
		xring_pcie_mask_sys_int(&xp);
		g_ord_trace = false;
		CHECK(g_ord_n == 7 &&
		      g_ord[0].kind == ORD_WRITEL_MASK && g_ord[0].set == 0 &&
		      g_ord[1].kind == ORD_WRITEL_MASK && g_ord[1].set == 1 &&
		      g_ord[2].kind == ORD_WRITEL_MASK && g_ord[2].set == 2 &&
		      g_ord[3].kind == ORD_WRITEL_MASK && g_ord[3].set == 3 &&
		      g_ord[4].kind == ORD_READL_MASK &&
		      g_ord[5].kind == ORD_SMP_WMB &&
		      g_ord[6].kind == ORD_FLAG_TRUE,
		      "P1-2: mask order is 4x writel -> readl -> smp_wmb -> WRITE_ONCE(true)");
		CHECK(g_preempt_probes == (posted ? 4 : 3) &&
		      g_level_storm_hits == 0 && g_flag_true_while_enabled == 0,
		      "P1-2: mask has 0 IRQ_NONE level-IRQ storms across every preemption point");
	}
	for (int i = 0; i < SYS_INT_SET_NUM; i++) {
		g_hw_mask[i] = g_posted_mask[i] = 0xffffffffU;
		g_hw_raw[i] = g_rearm_raw[i] = 0x100U;
	}
	WRITE_ONCE(xp.sysint_mask_flag, true);
	g_posted_model = false;
	ord_reset();
	g_ord_trace = true;
	xring_pcie_unmask_sys_int(&xp);
	g_ord_trace = false;
	CHECK(g_ord_n == 6 &&
	      g_ord[0].kind == ORD_FLAG_FALSE &&
	      g_ord[1].kind == ORD_SMP_WMB &&
	      g_ord[2].kind == ORD_WRITEL_MASK && g_ord[2].set == 0 &&
	      g_ord[3].kind == ORD_WRITEL_MASK && g_ord[3].set == 1 &&
	      g_ord[4].kind == ORD_WRITEL_MASK && g_ord[4].set == 2 &&
	      g_ord[5].kind == ORD_WRITEL_MASK && g_ord[5].set == 3,
	      "P1-2: unmask order is WRITE_ONCE(false) -> smp_wmb -> 4x writel");
	CHECK(g_preempt_probes == 4 && g_level_storm_hits == 0 && g_flag_true_while_enabled == 0,
	      "P1-2: unmask has 0 IRQ_NONE level-IRQ storms across every preemption point");

	/* P2-6: enable_sys_int_store clears sysint_mask_flag with smp_wmb before writel */
	struct device_attribute attr = { 0 };
	for (int i = 0; i < SYS_INT_SET_NUM; i++) {
		g_hw_mask[i] = g_posted_mask[i] = 0xffffffffU;
		g_hw_raw[i] = g_rearm_raw[i] = 0;
	}
	g_hw_raw[1] = g_rearm_raw[1] = BIT(1);
	WRITE_ONCE(xp.sysint_mask_flag, true);
	g_posted_model = false;
	ord_reset();
	g_ord_trace = true;
	CHECK(enable_sys_int_store(&pdev.dev, &attr, "33", 2) == 2,
	      "P2-6: enable_sys_int_store returns count=2");
	g_ord_trace = false;
	CHECK(g_ord_n == 4 &&
	      g_ord[0].kind == ORD_READL_MASK && g_ord[0].set == 1 &&
	      g_ord[1].kind == ORD_FLAG_FALSE &&
	      g_ord[2].kind == ORD_SMP_WMB &&
	      g_ord[3].kind == ORD_WRITEL_MASK && g_ord[3].set == 1 &&
	      READ_ONCE(xp.sysint_mask_flag) == false &&
	      g_preempt_probes == 1 && g_level_storm_hits == 0,
	      "P2-6: enable_sys_int_store orders WRITE_ONCE(false) -> smp_wmb -> writel");
	WRITE_ONCE(xp.sysint_mask_flag, true);
	WRITE_ONCE(xp.clk_enable, false);
	atomic_store(&g_mmio_allowed, false);

	/* 6. TSan concurrent ISR vs resume_noirq failure */
	g_record_tr = false;
	g_start_link_ret = -ETIMEDOUT;
	atomic_store(&g_mmio_while_off, 0);
	atomic_store(&g_stop_isr, false);
	poke_reg(PCIE_CTRL_SYS_INT0_IRQ_INT_STATUS, 0x1);
	pthread_t th;
	CHECK(pthread_create(&th, NULL, isr_thread, &xp) == 0, "spawn ISR thread");
	for (int it = 0; it < 200; it++) {
		g_first_clk_dis_recorded = false;
		(void)xring_pcie_resume_noirq(&pdev.dev);
	}
	atomic_store_explicit(&g_stop_isr, true, memory_order_release);
	pthread_join(th, NULL);
	CHECK(atomic_load(&g_mmio_while_off) == 0, "TSan: 0 MMIO while DBI/clk off under concurrent ISR");

	printf("TEST_R8R7_PCIE checks=%d failures=%d\n", atomic_load(&g_checks), atomic_load(&g_fails));
	return atomic_load(&g_fails) ? 42 : 0;
}
