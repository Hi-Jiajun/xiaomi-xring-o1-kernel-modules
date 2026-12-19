// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host unit tests for pcie-xring.c (patch 0023):
 *   - xring_handle_msi_irq(): demux dispatch, M3 route mask preservation
 *     (never clears M3-routed bits), ratelimited warning when raw_status != 0
 *     and (raw_status & msi_mask) == 0, and IRQ_NONE vs IRQ_HANDLED.
 *   - xring_pcie_sys_irq_handler(): IRQ_NONE when no set is pending,
 *     IRQ_HANDLED when at least one set is pending, W1C raw clear, and
 *     ratelimited logging.
 *
 * Includes real extracted function bodies from xring-modules/drivers/pci/pcie-xring.c.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned long irq_hw_number_t;

enum irqreturn {
	IRQ_NONE = 0,
	IRQ_HANDLED = 1,
};
typedef enum irqreturn irqreturn_t;

#define MAX_MSI_IRQS_PER_CTRL 32
#define MSI_REG_CTRL_BLOCK_SIZE 0x0c
#define PCIE_MSI_INTR0_STATUS 0x830
#define PCIE_CTRL_ACPU_MSI_ROUTE_0 0x100
#define MSI_ROUTE_BLOCK_SIZE 0x04
#define SYS_INT_SET_NUM 4
#define SYS_INT_BLOCK_SIZE 0x10
#define PCIE_CTRL_SYS_INT0_IRQ_INT_RAW 0x200
#define PCIE_CTRL_SYS_INT0_IRQ_INT_STATUS 0x208

struct device {
	const char *name;
};

struct irq_domain {
	int id;
};

struct dw_pcie_rp {
	u32 num_vectors;
	struct irq_domain *irq_domain;
};

struct dw_pcie {
	struct device *dev;
	struct dw_pcie_rp pp;
};

struct xring_pcie {
	struct dw_pcie *pci;
	u8 *pci_ctrl;
};

#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - __builtin_offsetof(type, member)))

static inline struct dw_pcie *to_dw_pcie_from_pp(struct dw_pcie_rp *pp)
{
	return container_of(pp, struct dw_pcie, pp);
}

static struct xring_pcie *g_bound_xring_pcie;
static inline struct xring_pcie *to_xring_pcie(struct dw_pcie *pci)
{
	assert(g_bound_xring_pcie && g_bound_xring_pcie->pci == pci);
	return g_bound_xring_pcie;
}

static u32 g_dbi_msi_status[8];
static int g_dbi_write_cnt;
static u32 g_ctrl_msi_route[8];
static u32 g_ctrl_sys_status[SYS_INT_SET_NUM];
static u32 g_ctrl_sys_raw_w1c[SYS_INT_SET_NUM];
static int g_ctrl_sys_raw_write_cnt[SYS_INT_SET_NUM];
static int g_ctrl_unknown_write_cnt;

static u32 dw_pcie_readl_dbi(struct dw_pcie *pci, u32 reg)
{
	u32 idx;
	(void)pci;
	assert(reg >= PCIE_MSI_INTR0_STATUS);
	idx = (reg - PCIE_MSI_INTR0_STATUS) / MSI_REG_CTRL_BLOCK_SIZE;
	assert((reg - PCIE_MSI_INTR0_STATUS) % MSI_REG_CTRL_BLOCK_SIZE == 0);
	assert(idx < 8);
	return g_dbi_msi_status[idx];
}

static u32 readl(const volatile void *addr)
{
	uintptr_t off = (const u8 *)addr - g_bound_xring_pcie->pci_ctrl;
	if (off >= PCIE_CTRL_ACPU_MSI_ROUTE_0 &&
	    off < PCIE_CTRL_ACPU_MSI_ROUTE_0 + 8 * MSI_ROUTE_BLOCK_SIZE) {
		return g_ctrl_msi_route[(off - PCIE_CTRL_ACPU_MSI_ROUTE_0) / MSI_ROUTE_BLOCK_SIZE];
	}
	if (off >= PCIE_CTRL_SYS_INT0_IRQ_INT_STATUS &&
	    (off - PCIE_CTRL_SYS_INT0_IRQ_INT_STATUS) % SYS_INT_BLOCK_SIZE == 0) {
		uintptr_t idx = (off - PCIE_CTRL_SYS_INT0_IRQ_INT_STATUS) / SYS_INT_BLOCK_SIZE;
		assert(idx < SYS_INT_SET_NUM);
		return g_ctrl_sys_status[idx];
	}
	assert(!"Unexpected readl offset");
	return 0;
}

static void writel(u32 val, volatile void *addr)
{
	uintptr_t off = (const u8 *)addr - g_bound_xring_pcie->pci_ctrl;
	if (off >= PCIE_CTRL_SYS_INT0_IRQ_INT_RAW &&
	    (off - PCIE_CTRL_SYS_INT0_IRQ_INT_RAW) % SYS_INT_BLOCK_SIZE == 0) {
		uintptr_t idx = (off - PCIE_CTRL_SYS_INT0_IRQ_INT_RAW) / SYS_INT_BLOCK_SIZE;
		assert(idx < SYS_INT_SET_NUM);
		g_ctrl_sys_raw_w1c[idx] |= val;
		g_ctrl_sys_raw_write_cnt[idx]++;
		return;
	}
	g_ctrl_unknown_write_cnt++;
	(void)val;
}

static int find_next_bit(const unsigned long *addr, int size, int offset)
{
	int bit;
	for (bit = offset; bit < size; bit++) {
		if ((*addr) & (1UL << bit))
			return bit;
	}
	return size;
}

static irq_hw_number_t g_demux_irqs[256];
static int g_demux_cnt;
static int g_legacy_domain_irq_cnt;
static bool g_demux_ret = true;

static bool generic_handle_demux_domain_irq(struct irq_domain *domain,
					    irq_hw_number_t hwirq)
{
	assert(domain && domain->id == 77);
	assert(g_demux_cnt < 256);
	g_demux_irqs[g_demux_cnt++] = hwirq;
	return g_demux_ret;
}

static int generic_handle_domain_irq(struct irq_domain *domain,
				     irq_hw_number_t hwirq)
{
	(void)domain;
	(void)hwirq;
	g_legacy_domain_irq_cnt++;
	return 0;
}

static int g_rl_err_calls;
static int g_unrl_err_calls;
static char g_last_err[256];

#define dev_err(dev, fmt, ...)                                      \
	do {                                                        \
		(void)(dev);                                        \
		g_unrl_err_calls++;                                 \
		snprintf(g_last_err, sizeof(g_last_err), fmt, ##__VA_ARGS__); \
	} while (0)

#define dev_err_ratelimited(dev, fmt, ...)                          \
	do {                                                        \
		(void)(dev);                                        \
		g_rl_err_calls++;                                   \
		snprintf(g_last_err, sizeof(g_last_err), fmt, ##__VA_ARGS__); \
	} while (0)

#include "extracted_pcie_xring_funcs.inc"

static u8 g_fake_ctrl_mmio[0x1000];
static struct device g_dev = { .name = "xring-pcie" };
static struct irq_domain g_dom = { .id = 77 };
static struct dw_pcie g_pci;
static struct xring_pcie g_xp;

static void reset_state(u32 num_vectors)
{
	memset(g_dbi_msi_status, 0, sizeof(g_dbi_msi_status));
	memset(g_ctrl_msi_route, 0, sizeof(g_ctrl_msi_route));
	memset(g_ctrl_sys_status, 0, sizeof(g_ctrl_sys_status));
	memset(g_ctrl_sys_raw_w1c, 0, sizeof(g_ctrl_sys_raw_w1c));
	memset(g_ctrl_sys_raw_write_cnt, 0, sizeof(g_ctrl_sys_raw_write_cnt));
	memset(g_demux_irqs, 0, sizeof(g_demux_irqs));
	memset(g_last_err, 0, sizeof(g_last_err));
	g_dbi_write_cnt = 0;
	g_ctrl_unknown_write_cnt = 0;
	g_demux_cnt = 0;
	g_legacy_domain_irq_cnt = 0;
	g_rl_err_calls = 0;
	g_unrl_err_calls = 0;
	g_demux_ret = true;
	g_pci.dev = &g_dev;
	g_pci.pp.num_vectors = num_vectors;
	g_pci.pp.irq_domain = &g_dom;
	g_xp.pci = &g_pci;
	g_xp.pci_ctrl = g_fake_ctrl_mmio;
	g_bound_xring_pcie = &g_xp;
}

static int g_pass;
#define CHECK(cond, msg)                                              \
	do {                                                          \
		if (!(cond)) {                                        \
			fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
			return 42;                                    \
		}                                                     \
		g_pass++;                                             \
	} while (0)

int main(void)
{
	irqreturn_t ret;

	/* Suppress unused warnings on intentionally uncalled legacy stub */
	(void)generic_handle_domain_irq;
	(void)generic_handle_demux_domain_irq;

	/* 1. MSI zero pending -> IRQ_NONE, no logs, no dispatch */
	reset_state(64);
	g_ctrl_msi_route[0] = 0xffffffffU;
	g_ctrl_msi_route[1] = 0xffffffffU;
	ret = xring_handle_msi_irq(&g_pci.pp);
	CHECK(ret == IRQ_NONE, "msi empty returns IRQ_NONE");
	CHECK(g_demux_cnt == 0, "msi empty dispatches 0");
	CHECK(g_rl_err_calls == 0 && g_unrl_err_calls == 0, "msi empty logs 0");

	/* 2. MSI normal dispatch across 2 controllers via demux only */
	reset_state(64);
	g_dbi_msi_status[0] = (1U << 0) | (1U << 29);
	g_ctrl_msi_route[0] = 0xffffffffU;
	g_dbi_msi_status[1] = (1U << 3);
	g_ctrl_msi_route[1] = 0x00000008U;
	ret = xring_handle_msi_irq(&g_pci.pp);
	CHECK(ret == IRQ_HANDLED, "msi normal returns IRQ_HANDLED");
	CHECK(g_legacy_domain_irq_cnt == 0, "must not call legacy generic_handle_domain_irq");
	CHECK(g_demux_cnt == 3, "msi dispatches exact 3 hwirqs");
	CHECK(g_demux_irqs[0] == 0 && g_demux_irqs[1] == 29 && g_demux_irqs[2] == 35,
	      "msi hwirq numbers match (0, 29, 35)");
	CHECK(g_rl_err_calls == 0 && g_unrl_err_calls == 0, "msi normal logs 0");

	/* 3. MSI purely M3-routed (raw != 0, raw & mask == 0): warn ratelimited, NEVER clear */
	reset_state(32);
	g_dbi_msi_status[0] = 0x000000f0U;
	g_ctrl_msi_route[0] = 0x0000000fU;
	ret = xring_handle_msi_irq(&g_pci.pp);
	CHECK(ret == IRQ_NONE, "m3-only msi returns IRQ_NONE");
	CHECK(g_demux_cnt == 0, "m3-only msi dispatches 0");
	CHECK(g_dbi_write_cnt == 0 && g_ctrl_unknown_write_cnt == 0, "m3-only msi never clears");
	CHECK(g_rl_err_calls == 1 && g_unrl_err_calls == 0, "m3-only msi emits 1 ratelimited warn");
	CHECK(strstr(g_last_err, "0xf0") != NULL && strstr(g_last_err, "0xf") != NULL,
	      "m3-only warning logs raw_status and msi_mask");

	/* 4. MSI mixed ACPU + M3 bits: dispatch only ACPU bits, no false masked-only error */
	reset_state(32);
	g_dbi_msi_status[0] = (1U << 5) | (1U << 12);
	g_ctrl_msi_route[0] = (1U << 5);
	ret = xring_handle_msi_irq(&g_pci.pp);
	CHECK(ret == IRQ_HANDLED, "mixed msi returns IRQ_HANDLED");
	CHECK(g_demux_cnt == 1 && g_demux_irqs[0] == 5, "mixed msi dispatches only bit 5");
	CHECK(g_rl_err_calls == 0 && g_unrl_err_calls == 0, "mixed msi does not spam masked-only warn");

	/* 5. MSI controller 0 masked-only, controller 1 routed: warn ctrl 0, handle ctrl 1 */
	reset_state(64);
	g_dbi_msi_status[0] = 0x80000000U;
	g_ctrl_msi_route[0] = 0x00000000U;
	g_dbi_msi_status[1] = 0x80000000U;
	g_ctrl_msi_route[1] = 0x80000000U;
	ret = xring_handle_msi_irq(&g_pci.pp);
	CHECK(ret == IRQ_HANDLED, "ctrl0 masked + ctrl1 valid returns IRQ_HANDLED");
	CHECK(g_demux_cnt == 1 && g_demux_irqs[0] == 63, "dispatches bit 63");
	CHECK(g_rl_err_calls == 1, "emits ratelimited warn for ctrl 0");
	CHECK(strstr(g_last_err, "0x80000000") != NULL && strstr(g_last_err, "0x0") != NULL,
	      "ctrl0 warning includes high bit and zero mask");

	/* 6. MSI num_vectors == 0 edge case */
	reset_state(0);
	ret = xring_handle_msi_irq(&g_pci.pp);
	CHECK(ret == IRQ_NONE && g_demux_cnt == 0 && g_rl_err_calls == 0, "zero vectors safe");

	/* 7. sys IRQ handler: all 4 sets zero -> IRQ_NONE, no writes, no logs */
	reset_state(32);
	ret = xring_pcie_sys_irq_handler(10, &g_xp);
	CHECK(ret == IRQ_NONE, "sys irq empty returns IRQ_NONE");
	CHECK(g_rl_err_calls == 0 && g_unrl_err_calls == 0, "sys irq empty logs 0");
	for (int i = 0; i < SYS_INT_SET_NUM; i++) {
		CHECK(g_ctrl_sys_raw_write_cnt[i] == 0, "sys irq empty writes 0");
	}

	/* 8. sys IRQ handler: sets 1 and 3 pending -> IRQ_HANDLED, W1C only 1 and 3, ratelimited */
	reset_state(32);
	g_ctrl_sys_status[1] = 0x12U;
	g_ctrl_sys_status[3] = 0xa000U;
	ret = xring_pcie_sys_irq_handler(10, &g_xp);
	CHECK(ret == IRQ_HANDLED, "sys irq pending returns IRQ_HANDLED");
	CHECK(g_unrl_err_calls == 0, "sys irq must not call unratelimited dev_err");
	CHECK(g_rl_err_calls == 2, "sys irq logs 2 ratelimited messages");
	CHECK(g_ctrl_sys_raw_write_cnt[0] == 0 && g_ctrl_sys_raw_write_cnt[2] == 0, "unset regs untouched");
	CHECK(g_ctrl_sys_raw_write_cnt[1] == 1 && g_ctrl_sys_raw_w1c[1] == 0x12U, "set 1 cleared with 0x12");
	CHECK(g_ctrl_sys_raw_write_cnt[3] == 1 && g_ctrl_sys_raw_w1c[3] == 0xa000U, "set 3 cleared with 0xa000");

	printf("PCIE_XRING_HOST_TEST_PASS checks=%d\n", g_pass);
	return 0;
}
