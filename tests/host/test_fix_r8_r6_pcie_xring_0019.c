// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host unit tests for pcie-xring.c selectively rebased 0019 (excluding H29)
 * on top of R8-r4 0023:
 *   - H01/H02/H13: xring_pcie_status_lock concurrency (TSan) & regmap_update_bits
 *   - H07+H18: xring_pcie_mem_shutdown uses pctrl & NULL guard
 *   - H10..H12: DT sr_reg_list / route_data_address bounds before dw_pcie_host_init
 *     and save/restore clamping
 *   - H23..H27: resume_noirq Gen1 target speed, conditional restore when
 *     start_link == 0 vs != 0, resume_early target speed & xfer_pending(false),
 *     resume_complete upgrade to max_link_speed + pci_dev_put, runtime_resume
 *     error propagation
 *   - H29 excluded: xring_pcie_remove clears pdev_list[port_num] under port_lock
 *     and calls of_reserved_mem_device_release; disable_data_trans NULL bridge
 *     releases put_device
 *   - xring_pcie_disable_ordering returns 0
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

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef enum { IRQ_NONE = 0, IRQ_HANDLED = 1 } irqreturn_t;

#define EXPORT_SYMBOL(sym)
#define __iomem
#define BIT(n) (1U << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min_t(type, x, y) ((type)(x) < (type)(y) ? (type)(x) : (type)(y))
#define PTR_ALIGN_DOWN(p, a) ((__typeof__(p))((uintptr_t)(p) & ~((uintptr_t)(a) - 1)))
#define IS_ALIGNED(x, a) (((x) & ((__typeof__(x))(a) - 1)) == 0)
#define PCI_SLOT(devfn) (((devfn) >> 3) & 0x1f)
#define PCIBIOS_SUCCESSFUL 0x00
#define PCIBIOS_DEVICE_NOT_FOUND 0x86
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define READ_ONCE(x) atomic_load_explicit((_Atomic __typeof__(x) *)&(x), memory_order_relaxed)
#define WRITE_ONCE(x, v) atomic_store_explicit((_Atomic __typeof__(x) *)&(x), (v), memory_order_relaxed)

#define MAX_ERRNO 4095
#define IS_ERR_VALUE(x) ((unsigned long)(void *)(x) >= (unsigned long)-MAX_ERRNO)
static inline bool IS_ERR(const void *ptr) { return IS_ERR_VALUE((unsigned long)ptr); }
static inline bool IS_ERR_OR_NULL(const void *ptr) { return !ptr || IS_ERR(ptr); }

#define XRING_PCIE_MAX_PORT 2
#define MAX_MSI_IRQS 256
#define IRQF_SHARED 0x80
#define PCI_CAP_ID_EXP 0x10
#define PCI_EXP_LNKCAP 0x0c
#define PCI_EXP_LNKCAP_SLS 0x0000000fU
#define PCI_EXP_LNKSTA 0x12
#define PCI_EXP_LNKSTA_CLS 0x000fU
#define PCI_EXP_LNKCTL2 0x30
#define PCI_EXP_LNKCTL2_TLS 0x000fU
#define PCI_EXP_LNKCTL2_TLS_2_5GT 0x0001U
#define PCI_EXP_LNKCTL2_TLS_5_0GT 0x0002U
#define PCI_EXP_LNKCTL2_TLS_8_0GT 0x0003U
#define PCI_EXP_LNKCTL2_TLS_16_0GT 0x0004U
#define PCI_EXP_LNKCTL2_HASD 0x0020U

#define PCTRL_MEM_LGROUP0 0x10
#define PCTRL_MEM_LPSTATUS0 0x14
#define PCTRL_MEM_LGROUP0_SC_PCIE0_MEM_SD_MASK 0x1U
#define PCTRL_MEM_LPSTATUS0_PCIE0_MEM_SD_ACK_MASK 0x1U
#define PCTRL_MEM_LGROUP1 0x20
#define PCTRL_MEM_LPSTATUS1 0x24
#define PCTRL_MEM_LGROUP1_SC_PCIE1_MEM_SD_MASK 0x2U
#define PCTRL_MEM_LPSTATUS1_PCIE1_MEM_SD_ACK_MASK 0x2U
#define PCIE_CTRL_SII_POWER_MANAGEMENT_0 0x40
#define PCIE_CTRL_SII_POWER_MANAGEMENT_0_APP_XFER_PENDING_SHIFT 4
#define PCIE_CTRL_PERST_N_OVERRIDE 0x50
#define PCIE_CTRL_PERST_N_OVERRIDE_PERST_N_SRC_OVER_MASK 0x1U
#define PCIE_CTRL_SII_GENERAL_CORE_CTRL 0x60
#define PCIE_CTRL_SII_GENERAL_CORE_CTRL_APP_LTSSM_ENABLE_MASK 0x1U
#define PCIE_CTRL_SII_DEBUG_INFO_0 0x70
#define PCIE_CTRL_SII_DEBUG_INFO_0_RDLH_LINK_UP_MASK 0x1U
#define PCIE_CTRL_SII_LINK_RST_OR_STATU 0x74
#define PCIE_CTRL_SII_LINK_RST_OR_STATU_SMLH_LINK_UP_MASK 0x2U
#define HSS2_TOP_HSS2_DOZE_MASK 0x100
#define HSS2_TOP_HSS2_DOZE_MASK_PCIE0_L1SS_STATE_MASK_MASK 0x1U
#define HSS2_TOP_HSS2_DOZE_MASK_PCIE1_L1SS_STATE_MASK_MASK 0x2U

#define SYS_INT_PER_REG 32
#define SYS_INT_SET_NUM 4
#define SYS_INT_BLOCK_SIZE 0x10
enum sys_int_reg_count {
	SYS_INT_COUNTER0 = 0,
	SYS_INT_COUNTER1 = 1,
	SYS_INT_COUNTER2 = 2,
	SYS_INT_COUNTER3 = 3,
};
#define PCIE_CTRL_SYS_INT0_IRQ_INT_MASK 0x200
#define PCIE_CTRL_SYS_INT1_IRQ_INT_MASK 0x210
#define PCIE_CTRL_SYS_INT2_IRQ_INT_MASK 0x220
#define PCIE_CTRL_SYS_INT3_IRQ_INT_MASK 0x230

enum pci_bus_speed {
	PCI_SPEED_UNKNOWN = 0xff,
	PCIE_SPEED_2_5GT = 0x14,
	PCIE_SPEED_5_0GT = 0x15,
	PCIE_SPEED_8_0GT = 0x16,
	PCIE_SPEED_16_0GT = 0x17,
};

static const enum pci_bus_speed pcie_link_speed[16] = {
	PCI_SPEED_UNKNOWN,
	PCIE_SPEED_2_5GT,
	PCIE_SPEED_5_0GT,
	PCIE_SPEED_8_0GT,
	PCIE_SPEED_16_0GT,
	PCI_SPEED_UNKNOWN, PCI_SPEED_UNKNOWN, PCI_SPEED_UNKNOWN,
	PCI_SPEED_UNKNOWN, PCI_SPEED_UNKNOWN, PCI_SPEED_UNKNOWN,
	PCI_SPEED_UNKNOWN, PCI_SPEED_UNKNOWN, PCI_SPEED_UNKNOWN,
	PCI_SPEED_UNKNOWN, PCI_SPEED_UNKNOWN,
};

typedef pthread_mutex_t spinlock_t;
#define DEFINE_SPINLOCK(x) spinlock_t x = PTHREAD_MUTEX_INITIALIZER
#define spin_lock_irqsave(l, f) do { (f) = 0; pthread_mutex_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); pthread_mutex_unlock(l); } while (0)

#define pr_info(fmt, ...) do { (void)sizeof(fmt); } while (0)
#define pr_err(fmt, ...) do { (void)sizeof(fmt); } while (0)
#define dev_info(dev, fmt, ...) do { (void)(dev); (void)sizeof(fmt); } while (0)
#define dev_warn(dev, fmt, ...) do { (void)(dev); (void)sizeof(fmt); } while (0)
#define dev_err(dev, fmt, ...) do { (void)(dev); (void)sizeof(fmt); } while (0)

struct device_attribute { int dummy; };
static int kstrtoint(const char *s, unsigned int base, int *res)
{
	char *end = NULL;
	long v = strtol(s, &end, (int)base);
	if (end == s || (*end != '\0' && *end != '\n'))
		return -EINVAL;
	*res = (int)v;
	return 0;
}

struct list_head { struct list_head *next, *prev; };
#define list_for_each_entry(pos, head, member) \
	for ((pos) = NULL, (void)(head); (pos) != NULL; (pos) = NULL)

struct device_node { int id; };
struct device {
	struct device_node *of_node;
	void *drvdata;
	int refcnt;
};
struct platform_device { struct device dev; };
struct clk { int id; int refcnt; int enable_calls; int disable_calls; int underflow; };
struct xring_pcie_clk {
	struct clk *pclk_hss2_tcu_slv;
	struct clk *aclk_hss2_tcu;
	struct clk *clk_tcu_tpc;
	struct clk *clk_pcie_pll;
	struct clk *pclk_pcie_apb;
	struct clk *aclk_pcie_axi_slv;
	struct clk *aclk_hss2_tbu;
	struct clk *aclk_pcie_axi_mst;
	struct clk *clk_pcie_aux;
	struct clk *clk_pcie_tpc;
	struct clk *clk_pcie_fw;
};
struct regmap { u32 val; int update_calls; u32 last_mask; u32 last_val; };
struct pci_dev;
struct pci_bus { void *sysdata; struct pci_dev *self; struct list_head devices; };
struct pci_dev { struct pci_bus *bus; struct device dev; struct list_head bus_list; };
struct pci_host_bridge { struct pci_bus *bus; struct device dev; };

struct dw_pcie;
struct dw_pcie_rp;
struct dw_pcie_ops { void (*stop_link)(struct dw_pcie *pci); };
struct dw_pcie_host_ops { void (*deinit)(struct dw_pcie_rp *pp); };
struct dw_pcie_rp {
	u32 num_vectors;
	const struct dw_pcie_host_ops *ops;
	bool use_linkup_irq;
	struct pci_host_bridge *bridge;
};
struct dw_pcie {
	struct device *dev;
	const struct dw_pcie_ops *ops;
	struct dw_pcie_rp pp;
	u8 *dbi_base;
	int max_link_speed;
};

struct pcie_sr_data {
	uint32_t sr_route_data[100];
	uint32_t sr_restore_data[100];
	uint32_t sr_route_reg_addr[2];
	uint32_t sr_route_reg_len;
	uint32_t sr_reg_list[100];
	uint32_t sr_reg_list_len;
};

struct xring_pcie {
	struct dw_pcie *pci;
	u8 *pci_ctrl;
	u8 *pctrl;
	int port_num;
	int sys_intr;
	struct pcie_sr_data sr_data;
	struct regmap *regmap_hss2_top;
	struct xring_pcie_clk *clk;
	bool is_fpga;
	bool soft_off;
	bool sysint_mask_flag;
	bool clk_enable;
	bool pll_enabled;
	bool sys_irq_requested;
	bool insr;
};

struct pcie_info {
	unsigned int modem:1;
	unsigned int wifi:1;
};

static DEFINE_SPINLOCK(xring_pcie_port_lock);
static DEFINE_SPINLOCK(xring_pcie_status_lock);
static struct pcie_info xring_pcie_status;
static struct platform_device *pdev_list[XRING_PCIE_MAX_PORT];
static const struct dw_pcie_host_ops xring_pcie_host_ops;

static inline void *platform_get_drvdata(const struct platform_device *pdev)
{
	return pdev->dev.drvdata;
}
static inline struct dw_pcie *to_dw_pcie_from_pp(struct dw_pcie_rp *pp)
{
	return container_of(pp, struct dw_pcie, pp);
}
static inline struct xring_pcie *to_xring_pcie(struct dw_pcie *pci)
{
	return pci->dev->drvdata;
}

static u8 *g_ctrl_mmio_base;
static u8 *g_dbi_mmio_base;
static struct clk *g_main_clk_ptrs[10];
static bool g_dbi_powered;
static bool g_dbi_rst_asserted = true;
static bool g_powerup_rst_asserted = true;
static int g_powerup_rst_assert_calls;
static int g_dbi_access_while_off;
static int g_dbi_access_total;

static void refresh_dbi_powered(void)
{
	bool on = true;
	for (int i = 0; i < 10; i++) {
		if (!g_main_clk_ptrs[i] || g_main_clk_ptrs[i]->refcnt <= 0) {
			on = false;
			break;
		}
	}
	g_dbi_powered = on;
}

static inline void note_dbi_access(void)
{
	g_dbi_access_total++;
	if (!g_dbi_powered || g_dbi_rst_asserted)
		g_dbi_access_while_off++;
}

static inline bool is_pci_mmio(const volatile void *addr)
{
	uintptr_t p = (uintptr_t)addr;
	if (g_ctrl_mmio_base &&
	    p >= (uintptr_t)g_ctrl_mmio_base &&
	    p < (uintptr_t)g_ctrl_mmio_base + 0x1000U)
		return true;
	if (g_dbi_mmio_base &&
	    p >= (uintptr_t)g_dbi_mmio_base &&
	    p < (uintptr_t)g_dbi_mmio_base + 0x1000U)
		return true;
	return false;
}

static inline u32 peek_u32(const void *addr)
{
	u32 v;
	memcpy(&v, addr, sizeof(v));
	return v;
}

static inline void poke_u32(u32 val, void *addr)
{
	memcpy(addr, &val, sizeof(val));
}

static inline void set_mock_link_up(bool up)
{
	if (!g_ctrl_mmio_base)
		return;
	poke_u32(up ? PCIE_CTRL_SII_DEBUG_INFO_0_RDLH_LINK_UP_MASK : 0U,
		 g_ctrl_mmio_base + PCIE_CTRL_SII_DEBUG_INFO_0);
	poke_u32(up ? PCIE_CTRL_SII_LINK_RST_OR_STATU_SMLH_LINK_UP_MASK : 0U,
		 g_ctrl_mmio_base + PCIE_CTRL_SII_LINK_RST_OR_STATU);
}

static inline u32 readl(const volatile void *addr)
{
	u32 v;
	if (is_pci_mmio(addr))
		note_dbi_access();
	memcpy(&v, (const void *)addr, sizeof(v));
	return v;
}
static inline void writel(u32 val, volatile void *addr)
{
	if (is_pci_mmio(addr))
		note_dbi_access();
	memcpy((void *)addr, &val, sizeof(val));
}

static int regmap_update_bits(struct regmap *map, u32 reg, u32 mask, u32 val)
{
	(void)reg;
	map->val = (map->val & ~mask) | (val & mask);
	map->last_mask = mask;
	map->last_val = val;
	map->update_calls++;
	return 0;
}

/* Mock DBI & trace */
static u32 g_dbi_lnkcap = 4; /* Gen4 */
static u16 g_dbi_lnksta = 1; /* Gen1 */
static u32 g_dbi_lnkctl2 = PCI_EXP_LNKCTL2_HASD | 3;
static u32 g_target_speed_history[16];
static int g_target_speed_cnt;
static int g_cfg_access_cnt;
static int g_retrain_cnt;
static int g_retrain_last_speed;
static int g_retrain_ret;
static u32 g_parent_lnkcap = 4;
static u32 g_ep_lnkcap = 4;
static u16 g_parent_lnksta = 2;
static u16 g_parent_lnkctl2 = 2;

static u32 xring_pcie_read_apb32_to_dbi(struct dw_pcie *pci, void *base, u32 reg, size_t size);
static void xring_pcie_write_apb32_to_dbi(struct dw_pcie *pci, void *base, u32 reg, size_t size, u32 val);
static int xring_pcie_rd_own_conf(struct pci_bus *bus, unsigned int devfn, int where, int size, u32 *val);
static int xring_pcie_wr_own_conf(struct pci_bus *bus, unsigned int devfn, int where, int size, u32 val);
static void xring_pcie_rc_rst_assert(struct xring_pcie *xring_pcie);
static void xring_pcie_rc_deinit(struct dw_pcie_rp *pp);
static void xring_pcie_stop_link(struct dw_pcie *pci);
static bool xring_pcie_link_up(struct dw_pcie *pci);

static u32 dw_pcie_read_dbi(struct dw_pcie *pci, u32 reg, size_t size)
{
	return xring_pcie_read_apb32_to_dbi(pci, pci->dbi_base, reg, size);
}
static void dw_pcie_write_dbi(struct dw_pcie *pci, u32 reg, size_t size, u32 val)
{
	xring_pcie_write_apb32_to_dbi(pci, pci->dbi_base, reg, size, val);
}

static u8 dw_pcie_find_capability(struct dw_pcie *pci, int cap)
{
	(void)pci; (void)cap;
	note_dbi_access();
	return 0x70;
}
static u32 dw_pcie_readl_dbi(struct dw_pcie *pci, u32 reg)
{
	(void)pci;
	note_dbi_access();
	if (reg == 0x70 + PCI_EXP_LNKCAP) return g_dbi_lnkcap;
	if (reg == 0x70 + PCI_EXP_LNKCTL2) return g_dbi_lnkctl2;
	return 0;
}
static u16 dw_pcie_readw_dbi(struct dw_pcie *pci, u32 reg)
{
	(void)pci;
	note_dbi_access();
	if (reg == 0x70 + PCI_EXP_LNKSTA) return g_dbi_lnksta;
	return 0;
}
static void dw_pcie_writel_dbi(struct dw_pcie *pci, u32 reg, u32 val)
{
	(void)pci;
	note_dbi_access();
	if (reg == 0x70 + PCI_EXP_LNKCTL2) {
		g_dbi_lnkctl2 = val;
		if (g_target_speed_cnt < 16)
			g_target_speed_history[g_target_speed_cnt++] = val & PCI_EXP_LNKCTL2_TLS;
	}
}

/* Mock DT & lifecycle counters */
static int g_sr_reg_cnt = 4;
static u32 g_sr_reg_vals[128] = { 0, 4, 8, 12 };
static int g_route_cnt = 2;
static u32 g_route_vals[4] = { 0x100, 0x108 };
static bool g_bool_bypass_smmu = true;
static bool g_bool_l12_doze = true;
static bool g_bool_l2_diffbuf_sd = true;
static bool g_bool_no_diffbuf_sd;
static int g_host_init_calls;
static int g_host_deinit_calls;
static int g_rmem_release_calls;
static struct clk *g_fail_clk_ptr;
static int g_fail_clk_ret = -EIO;
static int g_crg_init_ret;
static int g_crg_init_calls;
static int g_crg_init_without_clk;
static int g_start_link_ret;
static int g_start_link_calls;
static int g_bypass_smmu_calls;
static int g_l12_doze_calls;
static int g_clkreq_mux_calls;
static int g_clkreq_mux_last;
static int g_req_irq_calls;
static int g_req_irq_ret;
static int g_free_irq_calls;
static bool g_irq_active;
static int g_irq_double_free;
static int g_irq_double_req;
static int g_pci_dev_put_calls;
static int g_config_l2_ret;
static int g_save_l1ss_calls;
static int g_config_l2_calls;
static int g_dev_rst_assert_calls;
static int g_dev_rst_deassert_calls;
static int g_diffbuf_sd_true_calls;
static int g_diffbuf_sd_false_calls;
static int g_hss2_dbi_rst_calls;
static int g_sram_load_done_calls;
static int g_deinit_saw_dbi_ready;
static int g_deinit_rd_own_ret;
static u32 g_deinit_rd_own_val;
static int g_deinit_wr_own_ret;
static int g_deinit_other_conf_link_up;
static int g_trace_len;
static int g_trace[64];
enum {
	EV_DEV_RST_ASSERT = 1,
	EV_PLL_DISABLE = 2,
	EV_DIFFBUF_SD_TRUE = 3,
	EV_HSS2_DBI_RST = 4,
	EV_MAIN_CLK_DISABLE = 5,
};
static void record_ev(int ev)
{
	if (g_trace_len < (int)ARRAY_SIZE(g_trace))
		g_trace[g_trace_len++] = ev;
}
static struct pci_bus *g_find_bus_ret;
static struct pci_dev *g_get_slot_ret;
static struct platform_device *g_bound_pdev_ret;

static int platform_get_irq_byname(struct platform_device *p, const char *n) { (void)p; (void)n; return 55; }
static irqreturn_t xring_pcie_sys_irq_handler(int irq, void *arg) { (void)irq; (void)arg; return IRQ_NONE; }
static int devm_request_irq(struct device *d, int irq, irqreturn_t (*h)(int, void *),
			    unsigned long f, const char *n, void *arg)
{
	(void)d; (void)irq; (void)h; (void)f; (void)n; (void)arg;
	g_req_irq_calls++;
	if (g_req_irq_ret == 0) {
		if (g_irq_active)
			g_irq_double_req++;
		g_irq_active = true;
	}
	return g_req_irq_ret;
}
static void devm_free_irq(struct device *d, unsigned int irq, void *dev_id)
{
	(void)d; (void)irq; (void)dev_id;
	g_free_irq_calls++;
	if (!g_irq_active)
		g_irq_double_free++;
	g_irq_active = false;
}
static int of_property_count_elems_of_size(const struct device_node *np, const char *prop, int sz)
{
	(void)np; (void)sz;
	if (strcmp(prop, "xring,sr_reg_list") == 0) return g_sr_reg_cnt;
	if (strcmp(prop, "xring,route_data_address") == 0) return g_route_cnt;
	return -EINVAL;
}
static int of_property_read_u32_array(const struct device_node *np, const char *prop, u32 *out, size_t sz)
{
	(void)np;
	if (strcmp(prop, "xring,sr_reg_list") == 0) {
		memcpy(out, g_sr_reg_vals, sz * sizeof(u32));
		return 0;
	}
	if (strcmp(prop, "xring,route_data_address") == 0) {
		memcpy(out, g_route_vals, sz * sizeof(u32));
		return 0;
	}
	return -EINVAL;
}
static bool of_property_read_bool(const struct device_node *np, const char *prop)
{
	(void)np;
	if (strcmp(prop, "bypass-smmu") == 0) return g_bool_bypass_smmu;
	if (strcmp(prop, "l12-doze-unmask") == 0) return g_bool_l12_doze;
	if (strcmp(prop, "l2-diffbuf-shutdown") == 0) return g_bool_l2_diffbuf_sd;
	if (strcmp(prop, "no-diffbuf-shutdown") == 0) return g_bool_no_diffbuf_sd;
	return false;
}
static int xring_pcie_phy_firmware_upd(struct xring_pcie *x) { (void)x; return 0; }
static int dw_pcie_link_up(struct dw_pcie *pci)
{
	return xring_pcie_link_up(pci) ? 1 : 0;
}
static int dw_pcie_host_init(struct dw_pcie_rp *pp) { (void)pp; g_host_init_calls++; return 0; }
static void dw_pcie_host_deinit(struct dw_pcie_rp *pp)
{
	struct dw_pcie *pci = to_dw_pcie_from_pp(pp);
	struct pci_bus root_bus = { .sysdata = pp };
	u32 val = 0x12345678U;

	g_host_deinit_calls++;
	if (g_dbi_powered && !g_dbi_rst_asserted)
		g_deinit_saw_dbi_ready++;

	/* Simulate pci_stop_root_bus / pci_remove_root_bus own & child conf accesses */
	g_deinit_rd_own_ret = xring_pcie_rd_own_conf(&root_bus, 0, 0x04, 4, &val);
	g_deinit_rd_own_val = val;
	g_deinit_wr_own_ret = xring_pcie_wr_own_conf(&root_bus, 0, 0x08, 2, 0x0000U);
	if (dw_pcie_link_up(pci))
		g_deinit_other_conf_link_up++;

	/* Simulate dw_pci_bottom_mask() writing MSI mask via DBI during EP free_irq */
	dw_pcie_write_dbi(pci, 0x82c, 4, 0xffffffffU);

	/* Simulate dw_pcie_stop_link() and pp->ops->deinit() */
	if (pci->ops && pci->ops->stop_link)
		pci->ops->stop_link(pci);
	if (pp->ops && pp->ops->deinit)
		pp->ops->deinit(pp);
}
static void of_reserved_mem_device_release(struct device *d) { (void)d; g_rmem_release_calls++; }
static void xring_pcie_powerup_rst_assert(struct platform_device *p)
{
	(void)p;
	g_powerup_rst_asserted = true;
	g_powerup_rst_assert_calls++;
}
static int xring_pcie_powerup_rst_deassert(struct platform_device *p)
{
	(void)p;
	g_powerup_rst_asserted = false;
	return 0;
}
static int xring_pcie_crg_init(struct platform_device *p)
{
	(void)p;
	g_crg_init_calls++;
	if (!g_dbi_powered)
		g_crg_init_without_clk++;
	if (g_crg_init_ret == 0)
		g_dbi_rst_asserted = false;
	return g_crg_init_ret;
}
static void xring_pcie_diffbuf_shutdown(struct xring_pcie *x, bool s)
{
	(void)x;
	note_dbi_access();
	if (s) {
		g_diffbuf_sd_true_calls++;
		record_ev(EV_DIFFBUF_SD_TRUE);
	} else {
		g_diffbuf_sd_false_calls++;
	}
}
static int clk_prepare_enable(struct clk *c)
{
	c->enable_calls++;
	if (g_fail_clk_ptr && c == g_fail_clk_ptr)
		return g_fail_clk_ret;
	c->refcnt++;
	refresh_dbi_powered();
	return 0;
}
static void clk_disable_unprepare(struct clk *c)
{
	c->disable_calls++;
	if (c->refcnt <= 0) {
		c->underflow++;
	} else {
		c->refcnt--;
	}
	refresh_dbi_powered();
	if (c->id == 100)
		record_ev(EV_PLL_DISABLE);
	else if (c->id == 0)
		record_ev(EV_MAIN_CLK_DISABLE);
}
static void xring_pcie_dev_rst_deassert(struct xring_pcie *x)
{
	(void)x;
	g_dev_rst_deassert_calls++;
}
static void xring_pcie_sram_load_done(struct xring_pcie *x, bool d)
{
	(void)x; (void)d;
	note_dbi_access();
	g_sram_load_done_calls++;
}
static void xring_pcie_phy_init(struct xring_pcie *x) { (void)x; }
static void xring_pcie_clkreq_sw_mux_set(struct xring_pcie *x, int v)
{
	(void)x;
	g_clkreq_mux_calls++;
	g_clkreq_mux_last = v;
}
static void xring_pcie_config_phy_pg_mode(struct xring_pcie *x, bool e) { (void)x; (void)e; }
static void xring_pcie_sram_boot_mode(struct xring_pcie *x) { (void)x; }
static void usleep_range(unsigned long a, unsigned long b) { (void)a; (void)b; }
static void xring_pcie_rc_init(struct dw_pcie_rp *pp) { (void)pp; }
static void dw_pcie_setup_rc(struct dw_pcie_rp *pp) { (void)pp; }
static int xring_pcie_start_link(struct dw_pcie *pci)
{
	(void)pci;
	g_start_link_calls++;
	set_mock_link_up(g_start_link_ret == 0);
	return g_start_link_ret;
}
static void bypass_smmu(struct platform_device *p) { (void)p; g_bypass_smmu_calls++; }
static void xring_pcie_L12_doze(struct xring_pcie *x, bool s) { (void)x; (void)s; g_l12_doze_calls++; }
static void xring_pcie_disable_rpm(struct xring_pcie *x) { (void)x; }
static void xring_pcie_remove_sysfs(struct device *d) { (void)d; }
static void xring_pcie_hss2_dbi_rst(struct platform_device *p)
{
	(void)p;
	g_hss2_dbi_rst_calls++;
	g_dbi_rst_asserted = true;
	record_ev(EV_HSS2_DBI_RST);
}
static struct pci_bus *pci_find_bus(int dom, int nr) { (void)dom; (void)nr; return g_find_bus_ret; }
static struct pci_dev *pci_get_slot(struct pci_bus *b, unsigned int devfn)
{
	(void)b; (void)devfn;
	return g_get_slot_ret;
}
static void pci_dev_put(struct pci_dev *d) { if (d) g_pci_dev_put_calls++; }
static int pcie_capability_read_dword(struct pci_dev *d, int pos, u32 *val)
{
	note_dbi_access();
	g_cfg_access_cnt++;
	if (pos == PCI_EXP_LNKCAP)
		*val = (d->bus && d->bus->self == d) ? g_parent_lnkcap : g_ep_lnkcap;
	else
		*val = 0;
	return 0;
}
static int pcie_capability_read_word(struct pci_dev *d, int pos, u16 *val)
{
	(void)d;
	note_dbi_access();
	g_cfg_access_cnt++;
	if (pos == PCI_EXP_LNKSTA) *val = g_parent_lnksta;
	else if (pos == PCI_EXP_LNKCTL2) *val = g_parent_lnkctl2;
	else *val = 0;
	return 0;
}
static int pcie_capability_write_word(struct pci_dev *d, int pos, u16 val)
{
	(void)d;
	note_dbi_access();
	g_cfg_access_cnt++;
	if (pos == PCI_EXP_LNKCTL2) g_parent_lnkctl2 = val;
	return 0;
}
static int xring_pcie_retrain_link(struct pci_dev *parent, int speed)
{
	(void)parent;
	note_dbi_access();
	g_retrain_cnt++;
	g_retrain_last_speed = speed;
	return g_retrain_ret;
}
static int xring_pcie_config_l2(struct xring_pcie *x)
{
	(void)x;
	note_dbi_access();
	g_config_l2_calls++;
	return g_config_l2_ret;
}
static void xring_pcie_linkup_retry(struct platform_device *p, struct xring_pcie *x, struct device *d)
{
	(void)p; (void)x; (void)d;
}
static void xring_pcie_restore_l1ss_ctrl(struct xring_pcie *x) { (void)x; }
static void xring_pcie_dev_rst_assert(struct xring_pcie *x)
{
	(void)x;
	g_dev_rst_assert_calls++;
	record_ev(EV_DEV_RST_ASSERT);
}
static struct platform_device *xring_pcie_get_bound_pdev_by_port(int port)
{
	(void)port;
	if (g_bound_pdev_ret)
		g_bound_pdev_ret->dev.refcnt++;
	return g_bound_pdev_ret;
}
static void put_device(struct device *d) { if (d) d->refcnt--; }
static void pci_save_state(struct pci_dev *d) { (void)d; }
static void xring_pcie_save_l1ss_ctrl(struct xring_pcie *x)
{
	(void)x;
	note_dbi_access();
	g_save_l1ss_calls++;
}
static void xring_pcie_save_msi(struct xring_pcie *x) { (void)x; }
static void xring_pcie_hot_reset(struct xring_pcie *x, int v) { (void)x; (void)v; }

#include "extracted_pcie_0019.inc"

static const struct dw_pcie_host_ops xring_pcie_host_ops = {
	.deinit = xring_pcie_rc_deinit,
};

struct status_race_ctx {
	struct xring_pcie *xp;
	int iters;
};

static void *status_thread(void *arg)
{
	struct status_race_ctx *ctx = arg;
	for (int i = 0; i < ctx->iters; i++) {
		xring_pcie_status_update(ctx->xp, (i & 1) != 0);
		xring_pcie_hss2_top_doze_unmask(ctx->xp, (i & 2) != 0);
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
	static u8 ctrl_mmio[0x1000];
	static u8 pctrl_mmio[0x100];
	static u8 dbi_mmio[0x1000];
	memset(ctrl_mmio, 0, sizeof(ctrl_mmio));
	memset(pctrl_mmio, 0, sizeof(pctrl_mmio));
	memset(dbi_mmio, 0, sizeof(dbi_mmio));
	g_ctrl_mmio_base = ctrl_mmio;
	g_dbi_mmio_base = dbi_mmio;
	struct device_node dn = { .id = 1 };
	struct platform_device pdev = { .dev = { .of_node = &dn, .refcnt = 1 } };
	struct dw_pcie_ops dops = { .stop_link = xring_pcie_stop_link };
	struct clk main_clks[10];
	memset(main_clks, 0, sizeof(main_clks));
	for (int i = 0; i < 10; i++) {
		main_clks[i].id = i;
		g_main_clk_ptrs[i] = &main_clks[i];
	}
	struct clk pll = { .id = 100 };
	struct xring_pcie_clk clk = {
		.pclk_hss2_tcu_slv = &main_clks[0],
		.aclk_hss2_tcu = &main_clks[1],
		.clk_tcu_tpc = &main_clks[2],
		.clk_pcie_pll = &pll,
		.pclk_pcie_apb = &main_clks[3],
		.aclk_pcie_axi_slv = &main_clks[4],
		.aclk_hss2_tbu = &main_clks[5],
		.aclk_pcie_axi_mst = &main_clks[6],
		.clk_pcie_aux = &main_clks[7],
		.clk_pcie_tpc = &main_clks[8],
		.clk_pcie_fw = &main_clks[9],
	};
	struct regmap top_map = { .val = 0x3, .update_calls = 0 };
	struct dw_pcie pci = {
		.dev = &pdev.dev,
		.ops = &dops,
		.pp = { .ops = &xring_pcie_host_ops },
		.dbi_base = dbi_mmio,
		.max_link_speed = 4,
	};
	struct xring_pcie xp = {
		.pci = &pci,
		.pci_ctrl = ctrl_mmio,
		.pctrl = pctrl_mmio,
		.port_num = 1,
		.sys_intr = 55,
		.regmap_hss2_top = &top_map,
		.clk = &clk,
		.is_fpga = false,
	};
	pdev.dev.drvdata = &xp;

	/* Power up main clocks & release DBI reset for active-state tests 1..5 */
	CHECK(xring_pcie_clk_enable(&xp) == 0 && xring_pcie_crg_init(&pdev) == 0,
	      "enable clocks and CRG for active tests 1..5");

	/* 1. xring_pcie_disable_ordering & P2-10 enable_sys_int_store */
	CHECK(xring_pcie_disable_ordering(0) == 0, "disable_ordering returns 0");
	struct device_attribute dummy_attr = { 0 };
	CHECK(enable_sys_int_store(&pdev.dev, &dummy_attr, "-1", 2) == -EINVAL,
	      "P2-10: enable_sys_int_store rejects negative irq_num with -EINVAL");
	u32 mask_init = 0xFFFFFFFFU;
	poke_u32(mask_init, ctrl_mmio + PCIE_CTRL_SYS_INT1_IRQ_INT_MASK);
	CHECK(enable_sys_int_store(&pdev.dev, &dummy_attr, "33", 2) == 2 &&
	      peek_u32(ctrl_mmio + PCIE_CTRL_SYS_INT1_IRQ_INT_MASK) == (0xFFFFFFFFU & ~BIT(1)),
	      "enable_sys_int_store unmasks bit 1 of reg 1");

	/* 2. mem_shutdown uses pctrl & NULL guard */
	xp.pctrl = NULL;
	CHECK(xring_pcie_mem_shutdown(&pdev) == -EINVAL, "mem_shutdown null pctrl -> -EINVAL");
	xp.pctrl = pctrl_mmio;
	CHECK(xring_pcie_mem_shutdown(&pdev) == 0, "mem_shutdown port 1 ok");
	u32 ack = PCTRL_MEM_LPSTATUS1_PCIE1_MEM_SD_ACK_MASK;
	memcpy(pctrl_mmio + PCTRL_MEM_LPSTATUS1, &ack, 4);
	CHECK(xring_pcie_mem_shutdown(&pdev) == -EINVAL, "mem_shutdown port 1 ack!=0 -> -EINVAL");
	ack = 0;
	memcpy(pctrl_mmio + PCTRL_MEM_LPSTATUS1, &ack, 4);
	xp.port_num = 3;
	CHECK(xring_pcie_mem_shutdown(&pdev) == -EINVAL, "mem_shutdown invalid port -> -EINVAL");
	xp.port_num = 1;

	/* 3. xring_add_pcie_port DT bounds before dw_pcie_host_init */
	g_host_init_calls = 0;
	g_sr_reg_cnt = 101;
	CHECK(xring_add_pcie_port(&xp, &pdev) == -EINVAL && g_host_init_calls == 0,
	      "sr_reg_list > 100 rejected before host_init");
	g_sr_reg_cnt = 4;
	g_route_cnt = 3;
	CHECK(xring_add_pcie_port(&xp, &pdev) == -EINVAL && g_host_init_calls == 0,
	      "route_data_address cnt != 2 rejected before host_init");
	g_route_cnt = 2;
	g_route_vals[0] = 0x500;
	g_route_vals[1] = 0x400;
	CHECK(xring_add_pcie_port(&xp, &pdev) == -EINVAL && g_host_init_calls == 0,
	      "inverted route_data_address rejected");
	g_route_vals[0] = 0x400;
	g_route_vals[1] = 0x590; /* (0x190/4)+1 = 101 > 100 */
	CHECK(xring_add_pcie_port(&xp, &pdev) == -EINVAL && g_host_init_calls == 0,
	      "route_data_address range > 100 rejected");
	g_route_vals[0] = 0x100;
	g_route_vals[1] = 0x108; /* 3 regs */
	CHECK(xring_add_pcie_port(&xp, &pdev) == 0 && g_host_init_calls == 1 &&
	      pci.pp.use_linkup_irq == true,
	      "valid DT passes, sets use_linkup_irq=true, calls host_init");

	/* 4. irq_save_restore clamping (no OOB under ASan) */
	xp.sr_data.sr_reg_list_len = 250;
	xp.sr_data.sr_route_reg_addr[0] = 0x100;
	xp.sr_data.sr_route_reg_addr[1] = 0x300;
	xring_pcie_irq_save_restore(&xp, true);
	xring_pcie_irq_save_restore(&xp, false);
	CHECK(true, "irq_save_restore clamped without OOB");
	xp.sr_data.sr_reg_list_len = 2;
	xp.sr_data.sr_route_reg_addr[0] = 0x100;
	xp.sr_data.sr_route_reg_addr[1] = 0x104;

	/* 5. xring_pcie_set_target_speed bounds & mapping */
	g_dbi_lnkctl2 = PCI_EXP_LNKCTL2_HASD | 3;
	xring_pcie_set_target_speed(&pci, 99);
	CHECK((g_dbi_lnkctl2 & PCI_EXP_LNKCTL2_TLS) == 4 &&
	      (g_dbi_lnkctl2 & PCI_EXP_LNKCTL2_HASD) == 0,
	      "oob speed falls back to SLS and clears HASD");
	xring_pcie_set_target_speed(&pci, PCI_EXP_LNKCTL2_TLS_2_5GT);
	CHECK((g_dbi_lnkctl2 & PCI_EXP_LNKCTL2_TLS) == PCI_EXP_LNKCTL2_TLS_2_5GT,
	      "Gen1 speed sets TLS=1");

	/* 6. resume_noirq start_link == 0 path */
	xring_pcie_hss2_dbi_rst(&pdev);
	xring_pcie_clk_disable(&xp);
	memset(ctrl_mmio, 0, sizeof(ctrl_mmio));
	u32 marker = 0xdeadbeefU;
	xp.sr_data.sr_route_data[0] = marker;
	g_target_speed_cnt = 0;
	g_fail_clk_ptr = NULL;
	g_crg_init_ret = 0;
	g_start_link_ret = 0;
	g_bypass_smmu_calls = g_l12_doze_calls = 0;
	top_map.update_calls = 0;
	xp.insr = true;
	xp.pll_enabled = false;
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == 0, "resume_noirq succeeds");
	CHECK(g_target_speed_cnt == 1 && g_target_speed_history[0] == PCI_EXP_LNKCTL2_TLS_2_5GT,
	      "resume_noirq drops target speed to Gen1 before start_link");
	CHECK(peek_u32(ctrl_mmio + 0x100) == marker, "irq_save_restore(false) ran when link up");
	CHECK((peek_u32(ctrl_mmio + PCIE_CTRL_SII_POWER_MANAGEMENT_0) &
	       (1U << PCIE_CTRL_SII_POWER_MANAGEMENT_0_APP_XFER_PENDING_SHIFT)) != 0,
	      "xfer_pending enabled when link up");
	CHECK(g_bypass_smmu_calls == 1 && g_l12_doze_calls == 1 && top_map.update_calls == 1,
	      "smmu/l12/doze restored when link up");
	CHECK(xp.insr == false, "insr cleared after resume_noirq");

	/* 7. P1-3: resume_noirq start_link != 0 returns -ETIMEDOUT, keeps insr=true, chains safely */
	struct pci_dev fake_rc = { 0 };
	struct pci_bus fake_bus = { .sysdata = &pci.pp, .self = &fake_rc };
	struct pci_dev fake_ep = { .bus = &fake_bus };
	fake_rc.bus = &fake_bus;
	g_find_bus_ret = &fake_bus;
	g_get_slot_ret = &fake_ep;

	/* Suspend back cleanly before P1-3 failure tests */
	g_config_l2_ret = 0;
	CHECK(xring_pcie_suspend_noirq(&pdev.dev) == 0 && xp.insr == true &&
	      !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0,
	      "suspend_noirq after success turns off clk and pll");

	memset(ctrl_mmio, 0, sizeof(ctrl_mmio));
	g_dbi_access_while_off = 0;
	g_target_speed_cnt = 0;
	g_fail_clk_ptr = NULL;
	g_start_link_ret = -ETIMEDOUT;
	g_bypass_smmu_calls = g_l12_doze_calls = 0;
	top_map.update_calls = 0;
	xp.insr = true;
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == -ETIMEDOUT,
	      "P1-3: resume_noirq linkdown returns -ETIMEDOUT");
	CHECK(g_target_speed_cnt == 1 && g_target_speed_history[0] == PCI_EXP_LNKCTL2_TLS_2_5GT,
	      "resume_noirq sets Gen1 before start_link");
	CHECK(peek_u32(ctrl_mmio + 0x100) == 0 && g_bypass_smmu_calls == 0 &&
	      g_l12_doze_calls == 0 && top_map.update_calls == 0 &&
	      peek_u32(ctrl_mmio + PCIE_CTRL_SII_POWER_MANAGEMENT_0) == 0,
	      "restore block skipped when start_link != 0");
	CHECK(xp.insr == true, "P1-3: insr stays true on start_link failure");

	/* Chain resume_early -> resume_complete -> real xring_pcie_set_speed with DBI powered off */
	set_mock_link_up(false);
	g_dbi_access_while_off = 0;
	g_cfg_access_cnt = 0;
	g_retrain_cnt = 0;
	g_clkreq_mux_calls = 0;
	g_target_speed_cnt = 0;
	CHECK(xring_pcie_resume_early(&pdev.dev) == 0, "P1-3: resume_early skips when insr=true");
	xring_pcie_resume_complete(&pdev.dev);
	CHECK(xring_pcie_set_speed(&fake_ep, 4) == -ENODEV,
	      "P1-3: real xring_pcie_set_speed returns -ENODEV when insr=true");
	CHECK(g_dbi_access_while_off == 0 && g_cfg_access_cnt == 0 &&
	      g_retrain_cnt == 0 && g_clkreq_mux_calls == 0 && g_target_speed_cnt == 0,
	      "P1-3: zero DBI/TLS/cfg/retrain ops while insr=true");

	/* Early clk_enable failure via err_resume MUST keep insr=true and skip rollback */
	g_dbi_access_while_off = 0;
	g_fail_clk_ptr = &main_clks[0];
	g_fail_clk_ret = -EIO;
	g_dev_rst_assert_calls = g_diffbuf_sd_true_calls = g_hss2_dbi_rst_calls = 0;
	xp.insr = true;
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == -EIO, "P1-3: clk_enable error propagated");
	CHECK(xp.insr == true && !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0,
	      "P1-3: err_resume MUST NOT clear insr or leak clocks");
	CHECK(g_dev_rst_assert_calls == 0 && g_diffbuf_sd_true_calls == 0 && g_hss2_dbi_rst_calls == 0,
	      "NEW-P1-2: clk_enable failure performs zero extraneous rollback");
	CHECK(xring_pcie_resume_early(&pdev.dev) == 0, "P1-3: resume_early gated after err_resume");
	xring_pcie_resume_complete(&pdev.dev);
	CHECK(xring_pcie_set_speed(&fake_ep, 4) == -ENODEV && g_dbi_access_while_off == 0,
	      "P1-3: zero DBI ops after early err_resume failure");
	g_fail_clk_ptr = NULL;

	/* suspend_noirq after failed resume_noirq short-circuits with zero DBI access / underflow */
	g_dbi_access_while_off = 0;
	g_save_l1ss_calls = g_config_l2_calls = 0;
	CHECK(xring_pcie_suspend_noirq(&pdev.dev) == 0 && xp.insr == true &&
	      g_dbi_access_while_off == 0 && g_save_l1ss_calls == 0 && g_config_l2_calls == 0 &&
	      pll.underflow == 0,
	      "NEW-P1-2: suspend_noirq short-circuits when insr && !clk_enable && !pll_enabled");

	/* Active suspend_noirq sets insr=true; config_l2 failure restores insr=false */
	xp.insr = false;
	CHECK(xring_pcie_clk_enable(&xp) == 0 && xring_pcie_crg_init(&pdev) == 0,
	      "enable 10 clks and CRG for active suspend test");
	CHECK(clk_prepare_enable(xp.clk->clk_pcie_pll) == 0, "enable pll for active suspend test");
	xp.pll_enabled = true;
	g_config_l2_ret = 0;
	g_save_l1ss_calls = g_config_l2_calls = 0;
	CHECK(xring_pcie_suspend_noirq(&pdev.dev) == 0 && xp.insr == true &&
	      !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0 &&
	      g_save_l1ss_calls == 1 && g_config_l2_calls == 1,
	      "suspend_noirq sets insr=true and disables clocks");
	xp.insr = false;
	CHECK(xring_pcie_clk_enable(&xp) == 0 && xring_pcie_crg_init(&pdev) == 0,
	      "re-enable 10 clks and CRG for L2 failure test");
	CHECK(clk_prepare_enable(xp.clk->clk_pcie_pll) == 0, "re-enable pll for L2 failure test");
	xp.pll_enabled = true;
	g_config_l2_ret = -ETIMEDOUT;
	CHECK(xring_pcie_suspend_noirq(&pdev.dev) == -ETIMEDOUT && xp.insr == false &&
	      xp.clk_enable && xp.pll_enabled && pll.refcnt == 1,
	      "suspend_noirq L2 failure restores insr=false and keeps clocks enabled");
	g_config_l2_ret = 0;
	CHECK(xring_pcie_suspend_noirq(&pdev.dev) == 0 && xp.insr == true &&
	      !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0,
	      "cleanup suspend_noirq after L2 failure test");

	/* 8. resume_early & resume_complete (with insr=false) & runtime_resume */
	CHECK(xring_pcie_clk_enable(&xp) == 0 && xring_pcie_crg_init(&pdev) == 0,
	      "enable clks and CRG for resume_early/complete tests");
	set_mock_link_up(false);
	xp.insr = false;
	g_target_speed_cnt = 0;
	g_clkreq_mux_calls = 0;
	g_cfg_access_cnt = 0;
	g_retrain_cnt = 0;
	CHECK(xring_pcie_resume_early(&pdev.dev) == 0 && g_target_speed_cnt == 0 &&
	      g_clkreq_mux_calls == 0, "P1-3: resume_early skips when dw_pcie_link_up==false");
	xring_pcie_resume_complete(&pdev.dev);
	CHECK(g_cfg_access_cnt == 0 && g_retrain_cnt == 0,
	      "P1-3: resume_complete skips when dw_pcie_link_up==false");

	set_mock_link_up(true);
	g_dbi_lnksta = 2; /* Gen2 */
	g_target_speed_cnt = 0;
	g_clkreq_mux_calls = 0;
	u32 pm0 = 1U << PCIE_CTRL_SII_POWER_MANAGEMENT_0_APP_XFER_PENDING_SHIFT;
	poke_u32(pm0, ctrl_mmio + PCIE_CTRL_SII_POWER_MANAGEMENT_0);
	CHECK(xring_pcie_resume_early(&pdev.dev) == 0, "resume_early ok when link up");
	CHECK(g_target_speed_history[0] == 2 && g_clkreq_mux_last == 0 &&
	      peek_u32(ctrl_mmio + PCIE_CTRL_SII_POWER_MANAGEMENT_0) == 0,
	      "resume_early syncs target speed, mux=0, xfer_pending=false");

	g_find_bus_ret = NULL;
	g_retrain_cnt = g_pci_dev_put_calls = 0;
	xring_pcie_resume_complete(&pdev.dev);
	CHECK(g_retrain_cnt == 0 && g_pci_dev_put_calls == 0, "resume_complete missing bus safe");
	g_find_bus_ret = &fake_bus;
	g_get_slot_ret = &fake_ep;
	g_parent_lnkcap = 4;
	g_ep_lnkcap = 4;
	g_parent_lnksta = 2;
	g_retrain_ret = 0;
	xring_pcie_resume_complete(&pdev.dev);
	CHECK(g_retrain_cnt == 1 && g_retrain_last_speed == 4 && g_pci_dev_put_calls == 1,
	      "resume_complete upgrades via real xring_pcie_set_speed to Gen4 and calls pci_dev_put");

	xring_pcie_hss2_dbi_rst(&pdev);
	xring_pcie_clk_disable(&xp);
	xp.insr = true;
	g_fail_clk_ptr = &main_clks[0];
	g_req_irq_calls = g_retrain_cnt = 0;
	CHECK(xring_pcie_runtime_resume(&pdev.dev) == -EIO && xp.insr == true,
	      "runtime_resume propagates clk_enable error and keeps insr=true");
	CHECK(g_req_irq_calls == 0 && g_retrain_cnt == 0, "runtime_resume aborts on error");
	g_fail_clk_ptr = NULL;

	/* 8b. NEW-P1-2: repeated runtime_resume start_link failures keep all 11 clks == 0 */
	g_bool_l2_diffbuf_sd = true;
	for (int iter = 0; iter < 3; iter++) {
		g_trace_len = 0;
		g_start_link_ret = (iter == 1) ? 1 : -ETIMEDOUT;
		CHECK(xring_pcie_runtime_resume(&pdev.dev) == -ETIMEDOUT && xp.insr == true &&
		      !xp.clk_enable && !xp.pll_enabled &&
		      g_req_irq_calls == 0 && g_retrain_cnt == 0,
		      "NEW-P1-2: repeated runtime_resume start_link failure returns -ETIMEDOUT");
		CHECK(pll.refcnt == 0 && pll.underflow == 0,
		      "NEW-P1-2: clk_pcie_pll refcnt strictly 0 after failed runtime_resume");
		for (int i = 0; i < 10; i++)
			CHECK(main_clks[i].refcnt == 0 && main_clks[i].underflow == 0,
			      "NEW-P1-2: main clock refcnt strictly 0 after failed runtime_resume");
		CHECK(g_trace_len >= 5 &&
		      g_trace[g_trace_len - 5] == EV_DEV_RST_ASSERT &&
		      g_trace[g_trace_len - 4] == EV_PLL_DISABLE &&
		      g_trace[g_trace_len - 3] == EV_DIFFBUF_SD_TRUE &&
		      g_trace[g_trace_len - 2] == EV_HSS2_DBI_RST &&
		      g_trace[g_trace_len - 1] == EV_MAIN_CLK_DISABLE,
		      "NEW-P1-2: err_resume unwinds in exact reverse order");
	}
	/* Follow-up suspend_noirq with DBI off short-circuits safely */
	g_dbi_access_while_off = 0;
	g_save_l1ss_calls = g_config_l2_calls = 0;
	CHECK(xring_pcie_suspend_noirq(&pdev.dev) == 0 &&
	      g_dbi_access_while_off == 0 && g_save_l1ss_calls == 0 && g_config_l2_calls == 0 &&
	      pll.refcnt == 0 && pll.underflow == 0,
	      "NEW-P1-2: suspend_noirq after repeated runtime_resume timeout is a safe no-op");
	for (int i = 0; i < 10; i++)
		CHECK(main_clks[i].underflow == 0, "NEW-P1-2: no main clock underflow on no-op suspend");

	/* Early stage failure: crg_init fails -> only clk_disable */
	g_crg_init_ret = -EINVAL;
	g_dev_rst_assert_calls = g_diffbuf_sd_true_calls = g_hss2_dbi_rst_calls = 0;
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == -EINVAL && xp.insr == true &&
	      !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0 && main_clks[0].refcnt == 0 &&
	      g_dev_rst_assert_calls == 0 && g_diffbuf_sd_true_calls == 0 && g_hss2_dbi_rst_calls == 0,
	      "NEW-P1-2: crg_init failure disables only 10 main clocks");
	g_crg_init_ret = 0;

	/* Early stage failure: pll enable fails -> diffbuf + hss2_dbi_rst + clk_disable, no pll disable */
	g_fail_clk_ptr = &pll;
	int pll_dis_before = pll.disable_calls;
	g_dev_rst_assert_calls = g_diffbuf_sd_true_calls = g_hss2_dbi_rst_calls = 0;
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == -EIO && xp.insr == true &&
	      !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0 &&
	      pll.disable_calls == pll_dis_before && pll.underflow == 0 &&
	      main_clks[0].refcnt == 0 && g_diffbuf_sd_true_calls == 1 &&
	      g_hss2_dbi_rst_calls == 1 && g_dev_rst_assert_calls == 0,
	      "NEW-P1-2: pll enable failure skips pll_disable/dev_rst_assert and unwinds prior stages");
	g_fail_clk_ptr = NULL;

	/* Without l2-diffbuf-shutdown DT flag, err_resume skips diffbuf_shutdown */
	g_bool_l2_diffbuf_sd = false;
	g_diffbuf_sd_true_calls = 0;
	g_start_link_ret = -ETIMEDOUT;
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == -ETIMEDOUT && g_diffbuf_sd_true_calls == 0 &&
	      !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0,
	      "NEW-P1-2: err_resume respects l2-diffbuf-shutdown DT property");
	g_bool_l2_diffbuf_sd = true;

	/* 8c. NEW-P1-R3-1 (a): remove after failed resume_noirq (clks off, DBI in reset)
	 * temporarily re-enables main clocks + CRG (no PLL/start_link/dev_rst_deassert),
	 * runs real sys_int_deinit + dw_pcie_host_deinit safely, then idempotently powers down.
	 */
	CHECK(!xp.clk_enable && !xp.pll_enabled && xp.insr &&
	      !g_dbi_powered && g_dbi_rst_asserted && !g_powerup_rst_asserted,
	      "NEW-P1-R3-1(a): precondition clocks off, DBI asserted, powerup_rst deasserted");
	g_bool_no_diffbuf_sd = false;
	set_mock_link_up(false);
	for (int i = 0; i < SYS_INT_SET_NUM; i++)
		poke_u32(0x11223344U, ctrl_mmio + PCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE);
	poke_u32(0x1U, ctrl_mmio + PCIE_CTRL_SII_GENERAL_CORE_CTRL);
	poke_u32(0x1U, ctrl_mmio + PCIE_CTRL_PERST_N_OVERRIDE);
	poke_u32(0x00100006U, dbi_mmio + 0x04);
	poke_u32(0x55667788U, dbi_mmio + 0x82c);
	g_dbi_access_while_off = 0;
	g_crg_init_calls = g_crg_init_without_clk = 0;
	g_host_deinit_calls = g_deinit_saw_dbi_ready = g_deinit_other_conf_link_up = 0;
	g_diffbuf_sd_true_calls = g_sram_load_done_calls = g_hss2_dbi_rst_calls = 0;
	g_powerup_rst_assert_calls = 0;
	g_free_irq_calls = g_irq_double_free = 0;
	g_irq_active = true;
	xp.sys_irq_requested = true;
	int pll_en_before = pll.enable_calls;
	int start_before = g_start_link_calls;
	int dev_deassert_before = g_dev_rst_deassert_calls;
	pdev_list[1] = &pdev;
	xring_pcie_remove(&pdev);
	CHECK(pdev_list[1] == NULL && g_dbi_access_while_off == 0,
	      "NEW-P1-R3-1(a): zero DBI/pci_ctrl MMIO while clocks off or DBI in reset");
	CHECK(g_crg_init_calls == 1 && g_crg_init_without_clk == 0,
	      "NEW-P1-R3-1(a): crg_init ran exactly once after main clocks enabled");
	CHECK(g_host_deinit_calls == 1 && g_deinit_saw_dbi_ready == 1 &&
	      g_deinit_rd_own_ret == PCIBIOS_SUCCESSFUL && g_deinit_rd_own_val == 0x00100006U &&
	      g_deinit_wr_own_ret == PCIBIOS_SUCCESSFUL && g_deinit_other_conf_link_up == 0,
	      "NEW-P1-R3-1(a): dw_pcie_host_deinit ran once with DBI powered and out of reset");
	for (int i = 0; i < SYS_INT_SET_NUM; i++)
		CHECK(peek_u32(ctrl_mmio + PCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE) == 0xffffffffU,
		      "NEW-P1-R3-1(a): sys_int_deinit masked all sys_int registers");
	CHECK(peek_u32(ctrl_mmio + PCIE_CTRL_SII_GENERAL_CORE_CTRL) == 0U &&
	      peek_u32(ctrl_mmio + PCIE_CTRL_PERST_N_OVERRIDE) == 0U &&
	      peek_u32(dbi_mmio + 0x82c) == 0xffffffffU,
	      "NEW-P1-R3-1(a): stop_link, rc_rst_assert, and MSI mask wrote MMIO while active");
	CHECK(pll.enable_calls == pll_en_before && g_start_link_calls == start_before &&
	      g_dev_rst_deassert_calls == dev_deassert_before,
	      "NEW-P1-R3-1(a): remove never enables PLL, calls start_link, or deasserts dev_rst");
	CHECK(g_diffbuf_sd_true_calls == 1 && g_sram_load_done_calls == 1 &&
	      g_hss2_dbi_rst_calls == 1 && g_powerup_rst_assert_calls == 1 &&
	      !xp.clk_enable && !xp.pll_enabled && !g_dbi_powered &&
	      g_dbi_rst_asserted && g_powerup_rst_asserted &&
	      pll.refcnt == 0 && pll.underflow == 0,
	      "NEW-P1-R3-1(a): trailing shutdown cleanly asserts resets and turns off all clocks");
	for (int i = 0; i < 10; i++)
		CHECK(main_clks[i].refcnt == 0 && main_clks[i].underflow == 0,
		      "NEW-P1-R3-1(a): every main clock refcnt==0 with zero underflow");

	/* 8d. NEW-P1-R3-1 (b): temporary clk_enable fails during remove -> still runs
	 * dw_pcie_host_deinit (freeing root bus), skips all MMIO, returns DEVICE_NOT_FOUND
	 * with ~0U, and triggers zero clk_disable underflow.
	 */
	for (int i = 0; i < SYS_INT_SET_NUM; i++)
		poke_u32(0x11223344U, ctrl_mmio + PCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE);
	poke_u32(0x1U, ctrl_mmio + PCIE_CTRL_SII_GENERAL_CORE_CTRL);
	poke_u32(0x1U, ctrl_mmio + PCIE_CTRL_PERST_N_OVERRIDE);
	set_mock_link_up(true); /* Stale link-up bits must not be read while clocks off */
	poke_u32(0x11223344U, dbi_mmio + 0x04);
	poke_u32(0x55667788U, dbi_mmio + 0x82c);
	g_fail_clk_ptr = &main_clks[3];
	g_fail_clk_ret = -EIO;
	g_dbi_access_while_off = 0;
	g_crg_init_calls = 0;
	g_host_deinit_calls = g_deinit_saw_dbi_ready = g_deinit_other_conf_link_up = 0;
	g_diffbuf_sd_true_calls = g_sram_load_done_calls = g_hss2_dbi_rst_calls = 0;
	g_free_irq_calls = g_irq_double_free = 0;
	g_irq_active = true;
	xp.sys_irq_requested = true;
	int clk3_dis_before = main_clks[3].disable_calls;
	pdev_list[1] = &pdev;
	xring_pcie_remove(&pdev);
	g_fail_clk_ptr = NULL;
	CHECK(g_host_deinit_calls == 1 && g_deinit_saw_dbi_ready == 0 && g_crg_init_calls == 0 &&
	      g_deinit_other_conf_link_up == 0 && g_dbi_access_while_off == 0,
	      "NEW-P1-R3-1(b): clk_enable failure still calls host_deinit with zero gated MMIO");
	CHECK(g_deinit_rd_own_ret == PCIBIOS_DEVICE_NOT_FOUND && g_deinit_rd_own_val == 0xffffffffU &&
	      g_deinit_wr_own_ret == PCIBIOS_DEVICE_NOT_FOUND,
	      "NEW-P1-R3-1(b): rd/wr_own_conf return PCIBIOS_DEVICE_NOT_FOUND and *val==~0U");
	CHECK(xring_pcie_read_apb32_to_dbi(&pci, dbi_mmio, 0x04, 1) == 0xffU &&
	      xring_pcie_read_apb32_to_dbi(&pci, dbi_mmio, 0x04, 2) == 0xffffU &&
	      xring_pcie_read_apb32_to_dbi(&pci, dbi_mmio, 0x04, 4) == 0xffffffffU &&
	      !xring_pcie_link_up(&pci) && g_dbi_access_while_off == 0,
	      "NEW-P1-R3-1(b): apb32 read and link_up skip MMIO cleanly when clocks off");
	for (int i = 0; i < SYS_INT_SET_NUM; i++)
		CHECK(peek_u32(ctrl_mmio + PCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE) == 0x11223344U,
		      "NEW-P1-R3-1(b): sys_int_deinit skips mask_sys_int when clocks off");
	CHECK(peek_u32(ctrl_mmio + PCIE_CTRL_SII_GENERAL_CORE_CTRL) == 0x1U &&
	      peek_u32(ctrl_mmio + PCIE_CTRL_PERST_N_OVERRIDE) == 0x1U &&
	      peek_u32(dbi_mmio + 0x82c) == 0x55667788U,
	      "NEW-P1-R3-1(b): stop_link, rc_rst_assert, and apb32 write skip MMIO when clocks off");
	CHECK(g_diffbuf_sd_true_calls == 0 && g_sram_load_done_calls == 0 &&
	      g_hss2_dbi_rst_calls == 0 && main_clks[3].disable_calls == clk3_dis_before &&
	      !xp.clk_enable && !xp.pll_enabled && !g_dbi_powered && g_dbi_rst_asserted &&
	      g_free_irq_calls == 1 && g_irq_double_free == 0 && !xp.sys_irq_requested,
	      "NEW-P1-R3-1(b): no trailing clk_disable on unenabled clocks, sys_irq freed once");
	for (int i = 0; i < 10; i++)
		CHECK(main_clks[i].refcnt == 0 && main_clks[i].underflow == 0,
		      "NEW-P1-R3-1(b): all 10 main clocks rolled back to 0 without underflow");

	/* 8e. NEW-P1-R3-1 (d): temporary clk_enable succeeds but crg_init fails -> unwind
	 * main clocks immediately, do not touch DBI while in reset, still run host_deinit.
	 */
	for (int i = 0; i < SYS_INT_SET_NUM; i++)
		poke_u32(0x11223344U, ctrl_mmio + PCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE);
	poke_u32(0x1U, ctrl_mmio + PCIE_CTRL_SII_GENERAL_CORE_CTRL);
	poke_u32(0x1U, ctrl_mmio + PCIE_CTRL_PERST_N_OVERRIDE);
	poke_u32(0x55667788U, dbi_mmio + 0x82c);
	g_crg_init_ret = -EINVAL;
	g_dbi_access_while_off = 0;
	g_crg_init_calls = 0;
	g_host_deinit_calls = g_deinit_saw_dbi_ready = 0;
	g_diffbuf_sd_true_calls = g_sram_load_done_calls = g_hss2_dbi_rst_calls = 0;
	g_free_irq_calls = g_irq_double_free = 0;
	g_irq_active = true;
	xp.sys_irq_requested = true;
	pdev_list[1] = &pdev;
	xring_pcie_remove(&pdev);
	g_crg_init_ret = 0;
	CHECK(g_crg_init_calls == 1 && g_host_deinit_calls == 1 && g_deinit_saw_dbi_ready == 0 &&
	      g_dbi_access_while_off == 0 && g_deinit_rd_own_ret == PCIBIOS_DEVICE_NOT_FOUND &&
	      g_deinit_rd_own_val == 0xffffffffU && g_deinit_wr_own_ret == PCIBIOS_DEVICE_NOT_FOUND,
	      "NEW-P1-R3-1(d): crg_init failure avoids DBI access while still calling host_deinit");
	CHECK(peek_u32(ctrl_mmio + PCIE_CTRL_SYS_INT0_IRQ_INT_MASK) == 0x11223344U &&
	      g_diffbuf_sd_true_calls == 0 && g_sram_load_done_calls == 0 &&
	      g_hss2_dbi_rst_calls == 0 && !xp.clk_enable && !g_dbi_powered && g_dbi_rst_asserted &&
	      g_free_irq_calls == 1 && g_irq_double_free == 0 && !xp.sys_irq_requested,
	      "NEW-P1-R3-1(d): crg_init failure cleanly disables temp clocks and skips trailing MMIO");
	for (int i = 0; i < 10; i++)
		CHECK(main_clks[i].refcnt == 0 && main_clks[i].underflow == 0,
		      "NEW-P1-R3-1(d): all 10 main clocks balanced at 0 after crg_init failure");
	set_mock_link_up(false);

	/* 8f. P2-1 (c): sys_irq_requested tracks runtime_suspend -> failed runtime_resume -> remove
	 * (path A: pcie0), failed devm_request_irq on runtime_resume, and normal remove.
	 */
	xp.port_num = 0;
	xp.insr = false;
	g_req_irq_calls = g_free_irq_calls = g_irq_double_free = g_irq_double_req = 0;
	g_irq_active = false;
	xp.sys_irq_requested = false;
	CHECK(xring_pcie_clk_enable(&xp) == 0 && xring_pcie_crg_init(&pdev) == 0,
	      "P2-1(c): power on for path A test");
	CHECK(clk_prepare_enable(xp.clk->clk_pcie_pll) == 0, "P2-1(c): enable pll");
	xp.pll_enabled = true;
	g_req_irq_ret = 0;
	CHECK(xring_add_pcie_port(&xp, &pdev) == 0 && xp.sys_irq_requested &&
	      g_req_irq_calls == 1 && g_irq_active,
	      "P2-1(c): xring_add_pcie_port marks sys_irq_requested=true");
	g_config_l2_ret = 0;
	CHECK(xring_pcie_runtime_suspend(&pdev.dev) == 0 && !xp.sys_irq_requested &&
	      g_free_irq_calls == 1 && !g_irq_active && !xp.clk_enable && !xp.pll_enabled &&
	      g_dbi_rst_asserted,
	      "P2-1(c): runtime_suspend frees sys_intr once and clears sys_irq_requested");
	g_start_link_ret = -ETIMEDOUT;
	CHECK(xring_pcie_runtime_resume(&pdev.dev) == -ETIMEDOUT && !xp.sys_irq_requested &&
	      g_req_irq_calls == 1 && !g_irq_active && !xp.clk_enable && !xp.pll_enabled,
	      "P2-1(c): failed runtime_resume leaves sys_irq_requested=false");
	g_dbi_access_while_off = 0;
	g_host_deinit_calls = 0;
	pdev_list[0] = &pdev;
	xring_pcie_remove(&pdev);
	CHECK(g_free_irq_calls == 1 && g_irq_double_free == 0 && g_irq_double_req == 0 &&
	      !xp.sys_irq_requested && g_host_deinit_calls == 1 && g_dbi_access_while_off == 0 &&
	      !xp.clk_enable && !xp.pll_enabled && g_dbi_rst_asserted,
	      "P2-1(c): remove after runtime_suspend + failed runtime_resume has zero IRQ double-free");

	/* runtime_resume where resume_noirq succeeds but devm_request_irq fails -> remove safe */
	g_start_link_ret = 0;
	g_req_irq_ret = -EBUSY;
	g_free_irq_calls = g_irq_double_free = 0;
	CHECK(xring_pcie_runtime_resume(&pdev.dev) == -EBUSY && !xp.sys_irq_requested &&
	      !g_irq_active && xp.clk_enable && xp.pll_enabled,
	      "P2-1(c): failed devm_request_irq keeps sys_irq_requested=false");
	g_req_irq_ret = 0;
	g_dbi_access_while_off = 0;
	pdev_list[0] = &pdev;
	xring_pcie_remove(&pdev);
	CHECK(g_free_irq_calls == 0 && g_irq_double_free == 0 && !xp.sys_irq_requested &&
	      !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0 && main_clks[0].refcnt == 0 &&
	      g_dbi_access_while_off == 0,
	      "P2-1(c): remove after failed devm_request_irq skips devm_free_irq and closes clks");

	/* Normal probe/active remove frees sys_intr exactly once without extra crg_init */
	xp.port_num = 1;
	CHECK(xring_pcie_clk_enable(&xp) == 0 && xring_pcie_crg_init(&pdev) == 0,
	      "P2-1(c): power on for normal remove");
	CHECK(clk_prepare_enable(xp.clk->clk_pcie_pll) == 0, "P2-1(c): enable pll for normal remove");
	xp.pll_enabled = true;
	CHECK(xring_add_pcie_port(&xp, &pdev) == 0 && xp.sys_irq_requested && g_irq_active,
	      "P2-1(c): probe acquires sys_intr");
	g_crg_init_calls = 0;
	g_free_irq_calls = g_irq_double_free = 0;
	pdev_list[1] = &pdev;
	xring_pcie_remove(&pdev);
	CHECK(g_crg_init_calls == 0 && g_free_irq_calls == 1 && g_irq_double_free == 0 &&
	      !xp.sys_irq_requested && !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0,
	      "P2-1(c): normal active remove skips temp crg_init and frees sys_intr exactly once");

	/* Normal runtime_resume recovery followed by normal suspend_noirq */
	g_start_link_ret = 0;
	g_parent_lnksta = 2;
	g_req_irq_calls = 0;
	g_retrain_cnt = 0;
	CHECK(xring_pcie_runtime_resume(&pdev.dev) == 0 && xp.insr == false &&
	      xp.clk_enable && xp.pll_enabled && xp.sys_irq_requested &&
	      pll.refcnt == 1 && main_clks[0].refcnt == 1 &&
	      g_req_irq_calls == 1 && g_retrain_cnt == 1 && g_retrain_last_speed == 4,
	      "runtime_resume succeeds, clears insr, upgrades via real set_speed");
	g_save_l1ss_calls = g_config_l2_calls = 0;
	CHECK(xring_pcie_suspend_noirq(&pdev.dev) == 0 && xp.insr == true &&
	      !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0 && main_clks[0].refcnt == 0 &&
	      g_save_l1ss_calls == 1 && g_config_l2_calls == 1,
	      "NEW-P1-2: normal suspend_noirq after successful resume still disables all clocks");
	CHECK(xring_pcie_resume_noirq(&pdev.dev) == 0 && xp.clk_enable && xp.pll_enabled,
	      "re-resume before active remove test");

	/* 9. H29 excluded: remove clears pdev_list & releases reserved mem */
	pdev_list[1] = &pdev;
	g_rmem_release_calls = g_host_deinit_calls = 0;
	xring_pcie_remove(&pdev);
	CHECK(pdev_list[1] == NULL, "H29 excluded: remove clears pdev_list[1]");
	CHECK(g_host_deinit_calls == 1 && g_rmem_release_calls == 1 &&
	      !xp.clk_enable && !xp.pll_enabled && pll.refcnt == 0 && pll.underflow == 0 &&
	      main_clks[0].refcnt == 0 && main_clks[0].underflow == 0,
	      "remove calls host_deinit, of_reserved_mem_device_release, and disables active clocks");

	/* 10. disable_data_trans NULL bridge balances put_device */
	CHECK(xring_pcie_clk_enable(&xp) == 0 && xring_pcie_crg_init(&pdev) == 0,
	      "enable clks and CRG for disable_data_trans test");
	set_mock_link_up(true);
	pci.pp.bridge = NULL;
	g_bound_pdev_ret = &pdev;
	int ref_before = pdev.dev.refcnt;
	CHECK(xring_pcie_disable_data_trans(1) == -ENODEV, "disable_data_trans null bridge -> -ENODEV");
	CHECK(pdev.dev.refcnt == ref_before, "put_device balanced on null bridge");
	xring_pcie_hss2_dbi_rst(&pdev);
	xring_pcie_clk_disable(&xp);

	/* 11. status_lock concurrency (TSan) */
	struct xring_pcie xp0 = xp;
	xp0.port_num = 0;
	struct status_race_ctx c0 = { .xp = &xp0, .iters = 20000 };
	struct status_race_ctx c1 = { .xp = &xp, .iters = 20000 };
	pthread_t t0, t1;
	CHECK(pthread_create(&t0, NULL, status_thread, &c0) == 0, "spawn status thread 0");
	CHECK(pthread_create(&t1, NULL, status_thread, &c1) == 0, "spawn status thread 1");
	pthread_join(t0, NULL);
	pthread_join(t1, NULL);
	CHECK(top_map.update_calls >= 1, "concurrent doze_unmask serialized via status_lock");

	(void)g_start_link_calls;
	(void)g_clkreq_mux_calls;
	printf("PCIE_XRING_0019_HOST_TEST_PASS checks=%d\n", g_pass);
	return 0;
}
