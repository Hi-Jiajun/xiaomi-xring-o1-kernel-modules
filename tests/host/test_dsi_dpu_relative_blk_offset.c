// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host regression tests for real DPU-relative DSI hardware block offset
 * parsing, runtime aperture enforcement, and DSI TMG/CTRL lifecycle extracted
 * verbatim from:
 *   - xring-modules/drivers/display/dpu/dsi/dsi_common.h
 *   - xring-modules/drivers/display/dpu/dsi/hw/dsi_tmg_hw.c
 *   - xring-modules/drivers/display/dpu/dsi/dsi_tmg.c
 *   - xring-modules/drivers/display/dpu/dsi/hw/dsi_ctrl_hw.c
 *   - xring-modules/drivers/display/dpu/dsi/dsi_ctrl.c
 *   - xring-modules/drivers/display/dpu/dsi/dsi_display.c
 *   - xring-modules/drivers/display/dpu/dpu_reg_ops.c
 */

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
typedef uint64_t resource_size_t;

#define __iomem
#define noinline __attribute__((noinline))
#define U32_MAX UINT32_MAX
#define IORESOURCE_MEM 0x00000200U
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define BIT(nr) (1UL << (nr))
#define MAX_ERRNO 4095

#define DSI_DISPLAY_MAX 2
#define DSI_PORT_MAX 2

static inline void *ERR_PTR(long error)
{
	return (void *)(intptr_t)error;
}

static inline bool IS_ERR(const void *ptr)
{
	return (uintptr_t)ptr >= (uintptr_t)-MAX_ERRNO;
}

static inline bool IS_ERR_OR_NULL(const void *ptr)
{
	return !ptr || IS_ERR(ptr);
}

struct list_head {
	struct list_head *next, *prev;
};

struct mutex {
	int locked;
};

static inline void INIT_LIST_HEAD(struct list_head *list)
{
	list->next = list;
	list->prev = list;
}

static inline void mutex_init(struct mutex *lock)
{
	lock->locked = 0;
}

struct dpu_iomem {
	void __iomem *base;
	u32 addr;
	u32 len;
};

#define MERGE_MASK_BITS(reg, val, shift, mask) \
	(((reg) & ~(mask)) | (((val) << (shift)) & (mask)))

struct resource {
	resource_size_t start;
	resource_size_t end;
	const char *name;
	unsigned long flags;
};

static inline resource_size_t resource_size(const struct resource *res)
{
	return res->end - res->start + 1;
}

struct dpu_hw_blk {
	void __iomem *iomem_base;
	u32 base_addr;

	int blk_id;
	u32 blk_offset;
	u32 blk_len;

	unsigned long features;
	void *priv;
	s64 *cmd_node;
};

struct dsi_tmg_hw {
	struct dpu_hw_blk hw_blk;
};

struct dsi_ctrl_hw_blk {
	struct dpu_hw_blk *ctrl_blk;
	struct dpu_hw_blk *sctrl_blk;
	struct dpu_hw_blk *dctrl_blk;
	struct dpu_hw_blk *dsctrl_blk;
};

enum dsi_ctrl_version {
	DSI_CTRL_VERSION_UNKNOWN = 0,
	DSI_CTRL_VERSION_2_0,
	DSI_CTRL_VERSION_MAX,
};

struct dsi_ctrl_hw {
	struct dpu_hw_blk ctrl_blk;
	struct dpu_hw_blk sctrl_blk;
	struct dpu_hw_blk dctrl_blk;
	struct dpu_hw_blk dsctrl_blk;
	struct dsi_ctrl_hw_blk ctrl_blks;
	enum dsi_ctrl_version version;
};

struct dsi_tmg {
	struct dsi_tmg_hw tmg_hw;
};

struct dsi_ctrl {
	struct device *dev;
	struct dsi_ctrl_hw ctrl_hw;
	struct mutex ctrl_lock;
	struct list_head list;
};

struct dsi_display_port {
	struct dsi_ctrl *ctrl;
	struct dsi_tmg *tmg;
};

struct dsi_display {
	struct dsi_display_port port[DSI_PORT_MAX];
	u32 port_count;
};

#define display_for_each_port(index, display) \
	for (index = 0; (index < (int)(display)->port_count) && \
			(index < DSI_PORT_MAX); index++)

struct device_node {
	bool disabled;
	bool has_cell_index;
	u32 cell_index;
	bool has_tmg_res;
	struct resource tmg_res;
	const char *vesrion_str;
};

struct device {
	struct device_node *of_node;
};

struct platform_device {
	struct device dev;
	struct resource *resources;
	size_t num_resources;
};

/* Minimal MMIO / logging / ioremap shims for extracted real functions */
static int g_err_logs;
static int g_info_logs;
static int g_dbg_logs;
static int g_active_ioremaps;
static int g_total_ioremaps;
static int g_total_iounmaps;
static int g_invalid_iounmaps;
static int g_fail_ioremap_on_call;
static int g_invalid_kfree_err_ptrs;
static int g_valid_kfrees;
static struct dsi_display *g_disp_slots[DSI_DISPLAY_MAX];

#define MAX_MOCK_IOREMAPS 16
static void *g_mock_ioremap_ptrs[MAX_MOCK_IOREMAPS];

static void record_vprintf(int *counter, const char *fmt, ...)
{
	va_list ap;
	char buf[256];

	(*counter)++;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
}

#define DSI_ERROR(fmt, ...) record_vprintf(&g_err_logs, fmt, ##__VA_ARGS__)
#define DSI_INFO(fmt, ...)  record_vprintf(&g_info_logs, fmt, ##__VA_ARGS__)
#define DSI_DEBUG(fmt, ...) record_vprintf(&g_dbg_logs, fmt, ##__VA_ARGS__)
#define DPU_REG_DEBUG(fmt, ...) record_vprintf(&g_dbg_logs, fmt, ##__VA_ARGS__)

static int of_property_read_u32(const struct device_node *np,
		const char *propname, u32 *out_value)
{
	if (!np || !out_value)
		return -EINVAL;
	if (strcmp(propname, "cell-index") == 0 && np->has_cell_index) {
		*out_value = np->cell_index;
		return 0;
	}
	return -EINVAL;
}

static const void *of_get_property(const struct device_node *np,
		const char *name, int *lenp)
{
	if (lenp)
		*lenp = 0;
	if (!np || !name)
		return NULL;
	if (strcmp(name, "vesrion") == 0)
		return np->vesrion_str;
	return NULL;
}

static int of_address_to_resource(struct device_node *np, int index,
		struct resource *r)
{
	if (!np || !r || index != 0 || !np->has_tmg_res)
		return -EINVAL;
	*r = np->tmg_res;
	return 0;
}

static struct resource *platform_get_resource_byname(struct platform_device *pdev,
		unsigned int type, const char *name)
{
	size_t i;

	if (!pdev || !name || !pdev->resources)
		return NULL;
	for (i = 0; i < pdev->num_resources; i++) {
		if (pdev->resources[i].flags == type &&
		    pdev->resources[i].name &&
		    strcmp(pdev->resources[i].name, name) == 0)
			return &pdev->resources[i];
	}
	return NULL;
}

static void __iomem *ioremap(resource_size_t offset, size_t size)
{
	void *p;
	int i;

	(void)offset;
	g_total_ioremaps++;
	if (g_fail_ioremap_on_call > 0 && g_total_ioremaps == g_fail_ioremap_on_call)
		return NULL;
	p = calloc(1, size > 0 ? size : 1);
	if (!p)
		return NULL;
	for (i = 0; i < MAX_MOCK_IOREMAPS; i++) {
		if (!g_mock_ioremap_ptrs[i]) {
			g_mock_ioremap_ptrs[i] = p;
			g_active_ioremaps++;
			return p;
		}
	}
	free(p);
	return NULL;
}

static void iounmap(void __iomem *addr)
{
	int i;

	if (!addr)
		return;
	for (i = 0; i < MAX_MOCK_IOREMAPS; i++) {
		if (g_mock_ioremap_ptrs[i] == addr) {
			g_mock_ioremap_ptrs[i] = NULL;
			g_active_ioremaps--;
			g_total_iounmaps++;
			free(addr);
			return;
		}
	}
	g_invalid_iounmaps++;
}

static bool of_device_is_available(const struct device_node *np)
{
	return np && !np->disabled;
}

static int dsi_ctrl_version_ctrl(struct dsi_ctrl_hw *ctrl_hw)
{
	if (!ctrl_hw || ctrl_hw->version != DSI_CTRL_VERSION_2_0)
		return -EINVAL;
	return 0;
}

static struct dsi_display *dsi_display_get(u8 index)
{
	if (index >= DSI_DISPLAY_MAX)
		return NULL;
	return g_disp_slots[index];
}

static void kfree(const void *ptr)
{
	if (!ptr)
		return;
	if (IS_ERR(ptr)) {
		g_invalid_kfree_err_ptrs++;
		return;
	}
	g_valid_kfrees++;
	free((void *)ptr);
}

static inline u32 readl(const volatile void __iomem *addr)
{
	u32 val;

	memcpy(&val, (const void *)addr, sizeof(val));
	return val;
}

static inline void writel(u32 val, volatile void __iomem *addr)
{
	memcpy((void *)addr, &val, sizeof(val));
}

/* Verbatim extracted real driver code under test */
#include "dsi_dpu_blk_offset_extracted.inc"

/* Test assertion harness */
static int g_suites;
static int g_assertions;
static int g_failures;

#define EXPECT_EQ_U64(actual, expected) do { \
	u64 _a = (u64)(actual); \
	u64 _e = (u64)(expected); \
	g_assertions++; \
	if (_a != _e) { \
		fprintf(stderr, "FAIL %s:%d: %s == 0x%llx (expected 0x%llx)\n", \
			__FILE__, __LINE__, #actual, \
			(unsigned long long)_a, (unsigned long long)_e); \
		g_failures++; \
	} \
} while (0)

#define EXPECT_EQ_INT(actual, expected) do { \
	int _a = (int)(actual); \
	int _e = (int)(expected); \
	g_assertions++; \
	if (_a != _e) { \
		fprintf(stderr, "FAIL %s:%d: %s == %d (expected %d)\n", \
			__FILE__, __LINE__, #actual, _a, _e); \
		g_failures++; \
	} \
} while (0)

#define EXPECT_TRUE(cond) do { \
	g_assertions++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: condition false: %s\n", \
			__FILE__, __LINE__, #cond); \
		g_failures++; \
	} \
} while (0)

static void reset_mocks(void)
{
	int i;

	for (i = 0; i < MAX_MOCK_IOREMAPS; i++) {
		if (g_mock_ioremap_ptrs[i]) {
			free(g_mock_ioremap_ptrs[i]);
			g_mock_ioremap_ptrs[i] = NULL;
		}
	}
	g_active_ioremaps = 0;
	g_total_ioremaps = 0;
	g_total_iounmaps = 0;
	g_invalid_iounmaps = 0;
	g_fail_ioremap_on_call = 0;
	g_invalid_kfree_err_ptrs = 0;
	g_valid_kfrees = 0;
	g_disp_slots[0] = NULL;
	g_disp_slots[1] = NULL;
	g_err_logs = 0;
	g_info_logs = 0;
	g_dbg_logs = 0;
}

static void unmap_ctrl_hw(struct dsi_ctrl_hw *ctrl_hw)
{
	if (ctrl_hw->ctrl_blk.iomem_base) {
		iounmap(ctrl_hw->ctrl_blk.iomem_base);
		ctrl_hw->ctrl_blk.iomem_base = NULL;
	}
	if (ctrl_hw->sctrl_blk.iomem_base) {
		iounmap(ctrl_hw->sctrl_blk.iomem_base);
		ctrl_hw->sctrl_blk.iomem_base = NULL;
	}
}

/* Suite 1: Exact OS4 dijun DT contract (tmg_0/1 & ctrl_0/1) */
static void test_suite_os4_dijun_dt_contract(void)
{
	struct platform_device pdev;
	struct device_node np;
	struct dsi_tmg_hw tmg0, tmg1;
	struct dsi_ctrl_hw ctrl0, ctrl1;
	struct resource ctrl0_res[] = {
		{ 0xe8081000ULL, 0xe80817ffULL, "ctrl_base", IORESOURCE_MEM },
		{ 0xe8080000ULL, 0xe8080fffULL, "sctrl_base", IORESOURCE_MEM },
		{ 0x52400ULL,    0x52bffULL,    "dctrl_base", IORESOURCE_MEM },
		{ 0x51400ULL,    0x523ffULL,    "dsctrl_base", IORESOURCE_MEM },
	};
	struct resource ctrl1_res[] = {
		{ 0xe8181000ULL, 0xe81817ffULL, "ctrl_base", IORESOURCE_MEM },
		{ 0xe8180000ULL, 0xe8180fffULL, "sctrl_base", IORESOURCE_MEM },
		{ 0x55400ULL,    0x55bffULL,    "dctrl_base", IORESOURCE_MEM },
		{ 0x54400ULL,    0x553ffULL,    "dsctrl_base", IORESOURCE_MEM },
	};

	g_suites++;
	reset_mocks();

	/* xring_dsi_tmg_0: reg = <0x00 0x51200 0x00 0x200> */
	memset(&pdev, 0, sizeof(pdev));
	memset(&np, 0, sizeof(np));
	memset(&tmg0, 0, sizeof(tmg0));
	np.has_cell_index = true;
	np.cell_index = 0;
	np.has_tmg_res = true;
	np.tmg_res.start = 0x51200ULL;
	np.tmg_res.end = 0x513ffULL;
	np.tmg_res.flags = IORESOURCE_MEM;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg0), 0);
	EXPECT_EQ_U64(tmg0.hw_blk.base_addr, 0xE7000000U);
	EXPECT_EQ_INT(tmg0.hw_blk.blk_id, 0);
	EXPECT_EQ_U64(tmg0.hw_blk.blk_offset, 0x51200U);
	EXPECT_EQ_U64(tmg0.hw_blk.blk_len, 0x200U);

	/* xring_dsi_tmg_1: reg = <0x00 0x54200 0x00 0x200> */
	memset(&tmg1, 0, sizeof(tmg1));
	np.cell_index = 1;
	np.tmg_res.start = 0x54200ULL;
	np.tmg_res.end = 0x543ffULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg1), 0);
	EXPECT_EQ_U64(tmg1.hw_blk.base_addr, 0xE7000000U);
	EXPECT_EQ_INT(tmg1.hw_blk.blk_id, 1);
	EXPECT_EQ_U64(tmg1.hw_blk.blk_offset, 0x54200U);
	EXPECT_EQ_U64(tmg1.hw_blk.blk_len, 0x200U);

	/* xring_dsi_ctrl_0 */
	memset(&pdev, 0, sizeof(pdev));
	memset(&np, 0, sizeof(np));
	memset(&ctrl0, 0, sizeof(ctrl0));
	np.has_cell_index = true;
	np.cell_index = 0;
	np.vesrion_str = "v2.0";
	pdev.dev.of_node = &np;
	pdev.resources = ctrl0_res;
	pdev.num_resources = ARRAY_SIZE(ctrl0_res);
	EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, &ctrl0), 0);
	EXPECT_EQ_INT(g_active_ioremaps, 2);
	EXPECT_TRUE(ctrl0.ctrl_blk.iomem_base != NULL);
	EXPECT_TRUE(ctrl0.sctrl_blk.iomem_base != NULL);
	EXPECT_EQ_U64(ctrl0.ctrl_blk.base_addr, 0xe8081000U);
	EXPECT_EQ_U64(ctrl0.ctrl_blk.blk_offset, 0U);
	EXPECT_EQ_U64(ctrl0.ctrl_blk.blk_len, 0x800U);
	EXPECT_EQ_U64(ctrl0.sctrl_blk.base_addr, 0xe8080000U);
	EXPECT_EQ_U64(ctrl0.sctrl_blk.blk_offset, 0U);
	EXPECT_EQ_U64(ctrl0.sctrl_blk.blk_len, 0x1000U);
	EXPECT_EQ_U64(ctrl0.dctrl_blk.base_addr, 0xE7000000U);
	EXPECT_EQ_U64(ctrl0.dctrl_blk.blk_offset, 0x52400U);
	EXPECT_EQ_U64(ctrl0.dctrl_blk.blk_len, 0x800U);
	EXPECT_EQ_U64(ctrl0.dsctrl_blk.base_addr, 0xE7000000U);
	EXPECT_EQ_U64(ctrl0.dsctrl_blk.blk_offset, 0x51400U);
	EXPECT_EQ_U64(ctrl0.dsctrl_blk.blk_len, 0x1000U);
	EXPECT_EQ_INT(ctrl0.version, DSI_CTRL_VERSION_2_0);
	unmap_ctrl_hw(&ctrl0);
	EXPECT_EQ_INT(g_active_ioremaps, 0);

	/* xring_dsi_ctrl_1 */
	memset(&ctrl1, 0, sizeof(ctrl1));
	np.cell_index = 1;
	pdev.resources = ctrl1_res;
	pdev.num_resources = ARRAY_SIZE(ctrl1_res);
	EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, &ctrl1), 0);
	EXPECT_EQ_U64(ctrl1.dctrl_blk.blk_offset, 0x55400U);
	EXPECT_EQ_U64(ctrl1.dsctrl_blk.blk_offset, 0x54400U);
	EXPECT_EQ_INT(ctrl1.dctrl_blk.blk_id, 1);
	EXPECT_EQ_INT(ctrl1.dsctrl_blk.blk_id, 1);
	unmap_ctrl_hw(&ctrl1);
	EXPECT_EQ_INT(g_active_ioremaps, 0);
#ifdef HAVE_DSI_RESOLVE_HELPER
	/* 2 TMGs + 2 ctrls * (dctrl + dsctrl) = 6 probe-time DSI_INFO lines */
	EXPECT_EQ_INT(g_info_logs, 6);
	EXPECT_EQ_INT(g_err_logs, 0);
#endif
}

/* Suite 2: Simulate Step B2 Frame 1 MMIO (360 KiB DPU aperture + ASan bounds) */
static void test_suite_step_b2_mmio_and_cmdlist(void)
{
	const size_t dpu_reg_len = 0x5A000;
	u8 *dpu_mmio;
	struct platform_device pdev;
	struct device_node np;
	struct dsi_tmg_hw tmg0;
	struct dsi_ctrl_hw ctrl0;
	struct resource ctrl0_res[] = {
		{ 0xe8081000ULL, 0xe80817ffULL, "ctrl_base", IORESOURCE_MEM },
		{ 0xe8080000ULL, 0xe8080fffULL, "sctrl_base", IORESOURCE_MEM },
		{ 0x52400ULL,    0x52bffULL,    "dctrl_base", IORESOURCE_MEM },
		{ 0x51400ULL,    0x523ffULL,    "dsctrl_base", IORESOURCE_MEM },
	};
	u32 seed = 0xA5000001U;
	u32 got;

	g_suites++;
	reset_mocks();

	dpu_mmio = calloc(1, dpu_reg_len);
	EXPECT_TRUE(dpu_mmio != NULL);
	memcpy(dpu_mmio + 0x5127c, &seed, sizeof(seed));

	memset(&pdev, 0, sizeof(pdev));
	memset(&np, 0, sizeof(np));
	memset(&tmg0, 0, sizeof(tmg0));
	np.has_cell_index = true;
	np.cell_index = 0;
	np.has_tmg_res = true;
	np.tmg_res.start = 0x51200ULL;
	np.tmg_res.end = 0x513ffULL;
	np.tmg_res.flags = IORESOURCE_MEM;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg0), 0);

	memset(&ctrl0, 0, sizeof(ctrl0));
	np.vesrion_str = "v2.0";
	pdev.dev.of_node = &np;
	pdev.resources = ctrl0_res;
	pdev.num_resources = ARRAY_SIZE(ctrl0_res);
	EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, &ctrl0), 0);

	/* Mimic dsi_display_post_init() assigning the 0x5A000 DPU ioremap */
	tmg0.hw_blk.iomem_base = dpu_mmio;
	ctrl0.dctrl_blk.iomem_base = dpu_mmio;
	ctrl0.dsctrl_blk.iomem_base = dpu_mmio;

	/* Verify in-bounds before touching real memory (catches +0x1905127c bug!) */
	EXPECT_TRUE((u64)tmg0.hw_blk.blk_offset + 0x7cULL + 4ULL <= dpu_reg_len);
	EXPECT_TRUE((u64)ctrl0.dctrl_blk.blk_offset + 0x2d0ULL + 4ULL <= dpu_reg_len);
	EXPECT_TRUE((u64)ctrl0.dsctrl_blk.blk_offset + 4ULL <= dpu_reg_len);

	if ((u64)tmg0.hw_blk.blk_offset + 0x7cULL + 4ULL <= dpu_reg_len) {
		/* Exact Step B2 first TMG access: dsi_hw_tmg_obufen_config(hw, 0xf) */
		got = dpu_reg_read(&tmg0.hw_blk, 0x7c);
		EXPECT_EQ_U64(got, seed);
		cpu_write(&tmg0.hw_blk, 0x7c, (got & ~(0xfU << 1)) | (0xfU << 1));
		EXPECT_EQ_U64(dpu_reg_read(&tmg0.hw_blk, 0x7c), 0xA500001FU);
	}
	if ((u64)ctrl0.dctrl_blk.blk_offset + 0x2d0ULL + 4ULL <= dpu_reg_len) {
		cpu_write(&ctrl0.dctrl_blk, 0x2d0, 0x12345678U);
		EXPECT_EQ_U64(dpu_reg_read(&ctrl0.dctrl_blk, 0x2d0), 0x12345678U);
	}
	if ((u64)ctrl0.dsctrl_blk.blk_offset + 4ULL <= dpu_reg_len) {
		cpu_write(&ctrl0.dsctrl_blk, 0x0, 0xCAFEBABEU);
		EXPECT_EQ_U64(dpu_reg_read(&ctrl0.dsctrl_blk, 0x0), 0xCAFEBABEU);
	}

	/* Verify CMDList descriptor relative offset matches stock (0x5127c / 0x526d0 / 0x51400) */
	EXPECT_EQ_U64(tmg0.hw_blk.blk_offset + 0x7cU, 0x5127cU);
	EXPECT_EQ_U64(ctrl0.dctrl_blk.blk_offset + 0x2d0U, 0x526d0U);
	EXPECT_EQ_U64(ctrl0.dsctrl_blk.blk_offset + 0x0U, 0x51400U);

	unmap_ctrl_hw(&ctrl0);
	free(dpu_mmio);
}

/* Suite 3: Legacy OS3 DT backwards compatibility (absolute 0xE705xxxx PAs) */
static void test_suite_legacy_os3_dt_compat(void)
{
	struct platform_device pdev;
	struct device_node np;
	struct dsi_tmg_hw tmg0, tmg1;
	struct dsi_ctrl_hw ctrl0, ctrl1;
	struct resource ctrl0_res[] = {
		{ 0xe8081000ULL, 0xe80817ffULL, "ctrl_base", IORESOURCE_MEM },
		{ 0xe8080000ULL, 0xe8080fffULL, "sctrl_base", IORESOURCE_MEM },
		{ 0xe7052400ULL, 0xe7052bffULL, "dctrl_base", IORESOURCE_MEM },
		{ 0xe7051400ULL, 0xe70523ffULL, "dsctrl_base", IORESOURCE_MEM },
	};
	struct resource ctrl1_res[] = {
		{ 0xe8181000ULL, 0xe81817ffULL, "ctrl_base", IORESOURCE_MEM },
		{ 0xe8180000ULL, 0xe8180fffULL, "sctrl_base", IORESOURCE_MEM },
		{ 0xe7055400ULL, 0xe7055bffULL, "dctrl_base", IORESOURCE_MEM },
		{ 0xe7054400ULL, 0xe70553ffULL, "dsctrl_base", IORESOURCE_MEM },
	};

	g_suites++;
	reset_mocks();

	memset(&pdev, 0, sizeof(pdev));
	memset(&np, 0, sizeof(np));
	memset(&tmg0, 0, sizeof(tmg0));
	np.has_cell_index = true;
	np.cell_index = 0;
	np.has_tmg_res = true;
	np.tmg_res.start = 0xe7051200ULL;
	np.tmg_res.end = 0xe70513ffULL;
	np.tmg_res.flags = IORESOURCE_MEM;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg0), 0);
	EXPECT_EQ_U64(tmg0.hw_blk.base_addr, 0xE7000000U);
	EXPECT_EQ_U64(tmg0.hw_blk.blk_offset, 0x51200U);
	EXPECT_EQ_U64(tmg0.hw_blk.blk_len, 0x200U);

	memset(&tmg1, 0, sizeof(tmg1));
	np.cell_index = 1;
	np.tmg_res.start = 0xe7054200ULL;
	np.tmg_res.end = 0xe70543ffULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg1), 0);
	EXPECT_EQ_U64(tmg1.hw_blk.blk_offset, 0x54200U);

	memset(&ctrl0, 0, sizeof(ctrl0));
	np.cell_index = 0;
	np.vesrion_str = "v2.0";
	pdev.dev.of_node = &np;
	pdev.resources = ctrl0_res;
	pdev.num_resources = ARRAY_SIZE(ctrl0_res);
	EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, &ctrl0), 0);
	EXPECT_EQ_U64(ctrl0.dctrl_blk.blk_offset, 0x52400U);
	EXPECT_EQ_U64(ctrl0.dsctrl_blk.blk_offset, 0x51400U);
	unmap_ctrl_hw(&ctrl0);

	memset(&ctrl1, 0, sizeof(ctrl1));
	np.cell_index = 1;
	pdev.resources = ctrl1_res;
	pdev.num_resources = ARRAY_SIZE(ctrl1_res);
	EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, &ctrl1), 0);
	EXPECT_EQ_U64(ctrl1.dctrl_blk.blk_offset, 0x55400U);
	EXPECT_EQ_U64(ctrl1.dsctrl_blk.blk_offset, 0x54400U);
	unmap_ctrl_hw(&ctrl1);
}

/* Suite 4: Exact DPU window boundaries & fail-closed rejection */
static void test_suite_window_boundaries_and_fail_closed(void)
{
	struct platform_device pdev;
	struct device_node np;
	struct dsi_tmg_hw tmg;

	g_suites++;
	reset_mocks();
	memset(&pdev, 0, sizeof(pdev));
	memset(&np, 0, sizeof(np));
	np.has_tmg_res = true;
	np.tmg_res.flags = IORESOURCE_MEM;

	/* Valid lower boundary: relative 0x0 */
	memset(&tmg, 0, sizeof(tmg));
	np.tmg_res.start = 0x0ULL;
	np.tmg_res.end = 0x1ffULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), 0);
	EXPECT_EQ_U64(tmg.hw_blk.blk_offset, 0x0U);
	EXPECT_EQ_INT(tmg.hw_blk.blk_id, 0); /* default when cell-index absent */

	/* Valid lower boundary: absolute MEM_DPU_BASE_ADDR */
	memset(&tmg, 0, sizeof(tmg));
	np.tmg_res.start = 0xE7000000ULL;
	np.tmg_res.end = 0xE70001ffULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), 0);
	EXPECT_EQ_U64(tmg.hw_blk.blk_offset, 0x0U);

	/* Valid exact upper boundary: offset + size == 0x200000 */
	memset(&tmg, 0, sizeof(tmg));
	np.tmg_res.start = 0x1FFE00ULL;
	np.tmg_res.end = 0x1FFFFFULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), 0);
	EXPECT_EQ_U64(tmg.hw_blk.blk_offset, 0x1FFE00U);

	memset(&tmg, 0, sizeof(tmg));
	np.tmg_res.start = 0xE71FFE00ULL;
	np.tmg_res.end = 0xE71FFFFFULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), 0);
	EXPECT_EQ_U64(tmg.hw_blk.blk_offset, 0x1FFE00U);

	/* Invalid: straddles upper window by 0x100 */
	memset(&tmg, 0, sizeof(tmg));
	np.tmg_res.start = 0x1FFF00ULL;
	np.tmg_res.end = 0x2000FFULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), -ERANGE);

	/* Invalid: starts right at upper window (VEU at 0xE7200000) */
	np.tmg_res.start = 0x200000ULL;
	np.tmg_res.end = 0x2001FFULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), -ERANGE);

	np.tmg_res.start = 0xE7200000ULL;
	np.tmg_res.end = 0xE72001FFULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), -ERANGE);

	/* Invalid: bogus mid-range PA < 0xE7000000 */
	np.tmg_res.start = 0x50000000ULL;
	np.tmg_res.end = 0x500001FFULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), -ERANGE);

	/* Invalid: 64-bit PA above 4 GiB (must NOT truncate to u32!) */
	np.tmg_res.start = 0x1E7051200ULL;
	np.tmg_res.end = 0x1E70513FFULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), -ERANGE);

	/* Invalid: inverted bounds end < start */
	np.tmg_res.start = 0x51400ULL;
	np.tmg_res.end = 0x51200ULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), -EINVAL);

	/* Invalid: 64-bit resource_size wraparound (start=0, end=ULLONG_MAX -> size==0) */
	np.tmg_res.start = 0ULL;
	np.tmg_res.end = ~0ULL;
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, &tmg), -EINVAL);

	/* Invalid: NULL arguments (added by fix; guarded so negative mutation reports clean assertion diffs) */
#ifdef HAVE_DSI_RESOLVE_HELPER
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, NULL, &tmg), -EINVAL);
	EXPECT_EQ_INT(dsi_tmg_hw_parse(&pdev, &np, NULL), -EINVAL);
	{
		u32 off = 0xDEADU;
		EXPECT_EQ_INT(dsi_resolve_dpu_blk_offset(0x51200ULL, 0, &off), -EINVAL);
		EXPECT_EQ_INT(dsi_resolve_dpu_blk_offset(0x51200ULL, 0x200, NULL), -EINVAL);
		EXPECT_EQ_INT(dsi_resolve_dpu_blk_offset(0x0ULL, 0x200001ULL, &off), -EINVAL);
		EXPECT_EQ_U64(off, 0xDEADU);
	}
#endif
#ifdef HAVE_DSI_VALIDATE_RANGE_HELPER
	/* Real XRING O1 360 KiB (0x5A000) DPU aperture boundaries */
	EXPECT_EQ_INT(dsi_validate_dpu_blk_range(0x51200U, 0x200U, 0x5A000U), 0);
	EXPECT_EQ_INT(dsi_validate_dpu_blk_range(0x55400U, 0x800U, 0x5A000U), 0);
	EXPECT_EQ_INT(dsi_validate_dpu_blk_range(0x59E00U, 0x200U, 0x5A000U), 0);
	EXPECT_EQ_INT(dsi_validate_dpu_blk_range(0x59F00U, 0x200U, 0x5A000U), -ERANGE);
	EXPECT_EQ_INT(dsi_validate_dpu_blk_range(0x5A000U, 0x200U, 0x5A000U), -ERANGE);
	EXPECT_EQ_INT(dsi_validate_dpu_blk_range(0x60000U, 0x200U, 0x5A000U), -ERANGE);
	EXPECT_EQ_INT(dsi_validate_dpu_blk_range(0x19051200U, 0x200U, 0x5A000U), -ERANGE);
	EXPECT_EQ_INT(dsi_validate_dpu_blk_range(0x51200U, 0U, 0x5A000U), -EINVAL);
	EXPECT_EQ_INT(dsi_validate_dpu_blk_range(0x51200U, 0x200U, 0U), -EINVAL);
#endif
}

/* Suite 5: dsi_ctrl_hw_parse() error propagation & iounmap rollback */
static void test_suite_ctrl_error_propagation_and_unmap(void)
{
	struct platform_device pdev;
	struct device_node np;
	struct dsi_ctrl_hw ctrl;

	g_suites++;

	/* Case A: missing dctrl_base -> must fail AND unmap ctrl_blk + sctrl_blk */
	reset_mocks();
	{
		struct resource res_missing_dctrl[] = {
			{ 0xe8081000ULL, 0xe80817ffULL, "ctrl_base", IORESOURCE_MEM },
			{ 0xe8080000ULL, 0xe8080fffULL, "sctrl_base", IORESOURCE_MEM },
			{ 0x51400ULL,    0x523ffULL,    "dsctrl_base", IORESOURCE_MEM },
		};
		memset(&pdev, 0, sizeof(pdev));
		memset(&np, 0, sizeof(np));
		memset(&ctrl, 0, sizeof(ctrl));
		np.vesrion_str = "v2.0";
		pdev.dev.of_node = &np;
		pdev.resources = res_missing_dctrl;
		pdev.num_resources = ARRAY_SIZE(res_missing_dctrl);

		EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, &ctrl), -EINVAL);
		EXPECT_EQ_INT(g_total_ioremaps, 2);
		EXPECT_EQ_INT(g_total_iounmaps, 2);
		EXPECT_EQ_INT(g_active_ioremaps, 0);
		EXPECT_TRUE(ctrl.ctrl_blk.iomem_base == NULL);
		EXPECT_TRUE(ctrl.sctrl_blk.iomem_base == NULL);
	}

	/* Case B: out-of-range dsctrl_base (0xe8080000) -> -ERANGE & unmap rollback */
	reset_mocks();
	{
		struct resource res_oob_dsctrl[] = {
			{ 0xe8081000ULL, 0xe80817ffULL, "ctrl_base", IORESOURCE_MEM },
			{ 0xe8080000ULL, 0xe8080fffULL, "sctrl_base", IORESOURCE_MEM },
			{ 0x52400ULL,    0x52bffULL,    "dctrl_base", IORESOURCE_MEM },
			{ 0xe8080000ULL, 0xe8080fffULL, "dsctrl_base", IORESOURCE_MEM },
		};
		memset(&pdev, 0, sizeof(pdev));
		memset(&np, 0, sizeof(np));
		memset(&ctrl, 0, sizeof(ctrl));
		np.vesrion_str = "v2.0";
		pdev.dev.of_node = &np;
		pdev.resources = res_oob_dsctrl;
		pdev.num_resources = ARRAY_SIZE(res_oob_dsctrl);

		EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, &ctrl), -ERANGE);
		EXPECT_EQ_INT(g_active_ioremaps, 0);
		EXPECT_TRUE(ctrl.ctrl_blk.iomem_base == NULL);
		EXPECT_TRUE(ctrl.sctrl_blk.iomem_base == NULL);
	}

	/* Case C: 2nd ioremap (sctrl_base) fails -> -ENOMEM & unmap ctrl_blk */
	reset_mocks();
	g_fail_ioremap_on_call = 2;
	{
		struct resource res_ok[] = {
			{ 0xe8081000ULL, 0xe80817ffULL, "ctrl_base", IORESOURCE_MEM },
			{ 0xe8080000ULL, 0xe8080fffULL, "sctrl_base", IORESOURCE_MEM },
			{ 0x52400ULL,    0x52bffULL,    "dctrl_base", IORESOURCE_MEM },
			{ 0x51400ULL,    0x523ffULL,    "dsctrl_base", IORESOURCE_MEM },
		};
		memset(&pdev, 0, sizeof(pdev));
		memset(&np, 0, sizeof(np));
		memset(&ctrl, 0, sizeof(ctrl));
		np.vesrion_str = "v2.0";
		pdev.dev.of_node = &np;
		pdev.resources = res_ok;
		pdev.num_resources = ARRAY_SIZE(res_ok);

		EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, &ctrl), -ENOMEM);
		EXPECT_EQ_INT(g_active_ioremaps, 0);
		EXPECT_TRUE(ctrl.ctrl_blk.iomem_base == NULL);
		EXPECT_TRUE(ctrl.sctrl_blk.iomem_base == NULL);
	}

#ifdef HAVE_DSI_RESOLVE_HELPER
	/* Case D: NULL arguments */
	EXPECT_EQ_INT(dsi_ctrl_hw_parse(NULL, &ctrl), -EINVAL);
	EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, NULL), -EINVAL);

	/* Case E: Dirty-struct safety (stale sctrl_blk.iomem_base must NOT trigger wild iounmap) */
	reset_mocks();
	{
		struct resource res_missing_ctrl[] = {
			{ 0xe8080000ULL, 0xe8080fffULL, "sctrl_base", IORESOURCE_MEM },
		};
		memset(&pdev, 0, sizeof(pdev));
		memset(&np, 0, sizeof(np));
		memset(&ctrl, 0, sizeof(ctrl));
		ctrl.sctrl_blk.iomem_base = (void *)(uintptr_t)0xDEADBEEFULL;
		pdev.dev.of_node = &np;
		pdev.resources = res_missing_ctrl;
		pdev.num_resources = ARRAY_SIZE(res_missing_ctrl);

		EXPECT_EQ_INT(dsi_ctrl_hw_parse(&pdev, &ctrl), -EINVAL);
		EXPECT_EQ_INT(g_invalid_iounmaps, 0);
		EXPECT_TRUE(ctrl.ctrl_blk.iomem_base == NULL);
		EXPECT_TRUE(ctrl.sctrl_blk.iomem_base == NULL);
	}
#endif

	/* Case F: dsi_ctrl_obj_init() must unmap on dsi_ctrl_version_ctrl() failure,
	 * and dsi_ctrl_obj_deinit() must unmap on remove (zero ioremap leaks). */
	reset_mocks();
	{
		struct dsi_ctrl ctrl_obj;
		struct resource res_ok[] = {
			{ 0xe8081000ULL, 0xe80817ffULL, "ctrl_base", IORESOURCE_MEM },
			{ 0xe8080000ULL, 0xe8080fffULL, "sctrl_base", IORESOURCE_MEM },
			{ 0x52400ULL,    0x52bffULL,    "dctrl_base", IORESOURCE_MEM },
			{ 0x51400ULL,    0x523ffULL,    "dsctrl_base", IORESOURCE_MEM },
		};
		memset(&pdev, 0, sizeof(pdev));
		memset(&np, 0, sizeof(np));
		memset(&ctrl_obj, 0, sizeof(ctrl_obj));
		np.vesrion_str = "v9.9-bad";
		pdev.dev.of_node = &np;
		pdev.resources = res_ok;
		pdev.num_resources = ARRAY_SIZE(res_ok);

		EXPECT_EQ_INT(dsi_ctrl_obj_init(&ctrl_obj, &pdev), -EINVAL);
		EXPECT_EQ_INT(g_active_ioremaps, 0);
		EXPECT_EQ_INT(g_invalid_iounmaps, 0);
		EXPECT_TRUE(ctrl_obj.ctrl_hw.ctrl_blk.iomem_base == NULL);
		EXPECT_TRUE(ctrl_obj.ctrl_hw.sctrl_blk.iomem_base == NULL);

		/* Valid init followed by deinit -> must release both mappings */
		reset_mocks();
		memset(&ctrl_obj, 0, sizeof(ctrl_obj));
		np.vesrion_str = "v2.0";
		EXPECT_EQ_INT(dsi_ctrl_obj_init(&ctrl_obj, &pdev), 0);
		EXPECT_EQ_INT(g_active_ioremaps, 2);
		dsi_ctrl_obj_deinit(&ctrl_obj);
		EXPECT_EQ_INT(g_active_ioremaps, 0);
		EXPECT_EQ_INT(g_invalid_iounmaps, 0);
		EXPECT_TRUE(ctrl_obj.ctrl_hw.ctrl_blk.iomem_base == NULL);
		EXPECT_TRUE(ctrl_obj.ctrl_hw.sctrl_blk.iomem_base == NULL);
	}

	/* Case G: dsi_ctrl_obj_init() propagates real -ERANGE error code */
	reset_mocks();
	{
		struct dsi_ctrl ctrl_obj;
		struct resource res_oob[] = {
			{ 0xe8081000ULL, 0xe80817ffULL, "ctrl_base", IORESOURCE_MEM },
			{ 0xe8080000ULL, 0xe8080fffULL, "sctrl_base", IORESOURCE_MEM },
			{ 0x52400ULL,    0x52bffULL,    "dctrl_base", IORESOURCE_MEM },
			{ 0x200000ULL,   0x200fffULL,   "dsctrl_base", IORESOURCE_MEM },
		};
		memset(&pdev, 0, sizeof(pdev));
		memset(&np, 0, sizeof(np));
		memset(&ctrl_obj, 0, sizeof(ctrl_obj));
		np.vesrion_str = "v2.0";
		pdev.dev.of_node = &np;
		pdev.resources = res_oob;
		pdev.num_resources = ARRAY_SIZE(res_oob);

		EXPECT_EQ_INT(dsi_ctrl_obj_init(&ctrl_obj, &pdev), -ERANGE);
		EXPECT_EQ_INT(g_active_ioremaps, 0);
	}

	reset_mocks();
}

/* Suite 6: dsi_display_post_init() 360 KiB aperture enforcement & dsi_tmg_destroy() ERR_PTR safety */
static void test_suite_post_init_aperture_and_tmg_destroy(void)
{
	u8 *dpu_mmio;
	struct dsi_display disp;
	struct dsi_tmg tmg0, tmg1;
	struct dsi_ctrl ctrl0, ctrl1;
	struct dpu_iomem dpu_mem;

	g_suites++;
	reset_mocks();

	dpu_mmio = calloc(1, 0x5A000U);
	EXPECT_TRUE(dpu_mmio != NULL);
	dpu_mem.base = dpu_mmio;
	dpu_mem.addr = 0xE7000000U;
	dpu_mem.len = 0x5A000U;

	memset(&disp, 0, sizeof(disp));
	memset(&tmg0, 0, sizeof(tmg0));
	memset(&tmg1, 0, sizeof(tmg1));
	memset(&ctrl0, 0, sizeof(ctrl0));
	memset(&ctrl1, 0, sizeof(ctrl1));

	/* Port 0: valid OS4 dijun blocks */
	tmg0.tmg_hw.hw_blk.blk_offset = 0x51200U;
	tmg0.tmg_hw.hw_blk.blk_len = 0x200U;
	ctrl0.ctrl_hw.dctrl_blk.blk_offset = 0x52400U;
	ctrl0.ctrl_hw.dctrl_blk.blk_len = 0x800U;
	ctrl0.ctrl_hw.dsctrl_blk.blk_offset = 0x51400U;
	ctrl0.ctrl_hw.dsctrl_blk.blk_len = 0x1000U;

	/* Port 1: valid OS4 dijun blocks */
	tmg1.tmg_hw.hw_blk.blk_offset = 0x54200U;
	tmg1.tmg_hw.hw_blk.blk_len = 0x200U;
	ctrl1.ctrl_hw.dctrl_blk.blk_offset = 0x55400U;
	ctrl1.ctrl_hw.dctrl_blk.blk_len = 0x800U;
	ctrl1.ctrl_hw.dsctrl_blk.blk_offset = 0x54400U;
	ctrl1.ctrl_hw.dsctrl_blk.blk_len = 0x1000U;

	disp.port_count = 2;
	disp.port[0].tmg = &tmg0;
	disp.port[0].ctrl = &ctrl0;
	disp.port[1].tmg = &tmg1;
	disp.port[1].ctrl = &ctrl1;
	g_disp_slots[0] = &disp;

#ifdef HAVE_DPU_IOMEM_POST_INIT
	/* Case A: Valid dual-port display within 0x5A000 aperture */
	EXPECT_EQ_INT(dsi_display_post_init(&dpu_mem), 0);
	EXPECT_TRUE(tmg0.tmg_hw.hw_blk.iomem_base == dpu_mmio);
	EXPECT_TRUE(ctrl0.ctrl_hw.dctrl_blk.iomem_base == dpu_mmio);
	EXPECT_TRUE(ctrl0.ctrl_hw.dsctrl_blk.iomem_base == dpu_mmio);
	EXPECT_TRUE(tmg1.tmg_hw.hw_blk.iomem_base == dpu_mmio);
	EXPECT_TRUE(ctrl1.ctrl_hw.dctrl_blk.iomem_base == dpu_mmio);
	EXPECT_TRUE(ctrl1.ctrl_hw.dsctrl_blk.iomem_base == dpu_mmio);
	EXPECT_EQ_U64(tmg0.tmg_hw.hw_blk.base_addr, 0xE7000000U);
	EXPECT_EQ_U64(ctrl1.ctrl_hw.dsctrl_blk.base_addr, 0xE7000000U);

	/* Case B: Port 1 TMG in [0x5A000, 0x200000) -> MUST reject -ERANGE atomically (port 0 stays NULL) */
	tmg0.tmg_hw.hw_blk.iomem_base = NULL;
	ctrl0.ctrl_hw.dctrl_blk.iomem_base = NULL;
	ctrl0.ctrl_hw.dsctrl_blk.iomem_base = NULL;
	tmg1.tmg_hw.hw_blk.iomem_base = NULL;
	ctrl1.ctrl_hw.dctrl_blk.iomem_base = NULL;
	ctrl1.ctrl_hw.dsctrl_blk.iomem_base = NULL;
	tmg1.tmg_hw.hw_blk.blk_offset = 0x60000U;
	EXPECT_EQ_INT(dsi_display_post_init(&dpu_mem), -ERANGE);
	EXPECT_TRUE(tmg0.tmg_hw.hw_blk.iomem_base == NULL);
	EXPECT_TRUE(ctrl0.ctrl_hw.dctrl_blk.iomem_base == NULL);
	EXPECT_TRUE(tmg1.tmg_hw.hw_blk.iomem_base == NULL);

	/* Case C: dctrl straddling 0x5A000 boundary -> -ERANGE */
	tmg1.tmg_hw.hw_blk.blk_offset = 0x54200U;
	ctrl0.ctrl_hw.dctrl_blk.blk_offset = 0x59C00U;
	EXPECT_EQ_INT(dsi_display_post_init(&dpu_mem), -ERANGE);
	EXPECT_TRUE(tmg0.tmg_hw.hw_blk.iomem_base == NULL);

	/* Case D: dsctrl straddling 0x5A000 boundary -> -ERANGE */
	ctrl0.ctrl_hw.dctrl_blk.blk_offset = 0x52400U;
	ctrl0.ctrl_hw.dsctrl_blk.blk_offset = 0x59800U;
	EXPECT_EQ_INT(dsi_display_post_init(&dpu_mem), -ERANGE);
	EXPECT_TRUE(tmg0.tmg_hw.hw_blk.iomem_base == NULL);

	/* Case E: NULL / zero-length dpu_mem & NULL port pointers -> -EINVAL */
	ctrl0.ctrl_hw.dsctrl_blk.blk_offset = 0x51400U;
	EXPECT_EQ_INT(dsi_display_post_init(NULL), -EINVAL);
	{
		struct dpu_iomem bad_mem = { NULL, 0xE7000000U, 0x5A000U };
		EXPECT_EQ_INT(dsi_display_post_init(&bad_mem), -EINVAL);
		bad_mem.base = dpu_mmio;
		bad_mem.len = 0;
		EXPECT_EQ_INT(dsi_display_post_init(&bad_mem), -EINVAL);
	}
	disp.port[1].tmg = NULL;
	EXPECT_EQ_INT(dsi_display_post_init(&dpu_mem), -EINVAL);
#else
	/* Unpatched baseline takes void __iomem * and fails to reject OOB 0x60000 */
	tmg1.tmg_hw.hw_blk.blk_offset = 0x60000U;
	EXPECT_EQ_INT(dsi_display_post_init(dpu_mmio), -ERANGE);
#endif

	/* Case F: dsi_tmg_destroy() must ignore ERR_PTR(-ENOMEM) and NULL, and free valid tmg */
	{
		struct dsi_tmg *heap_tmg = calloc(1, sizeof(*heap_tmg));
		EXPECT_TRUE(heap_tmg != NULL);
		dsi_tmg_destroy(ERR_PTR(-ENOMEM));
		dsi_tmg_destroy(NULL);
		EXPECT_EQ_INT(g_invalid_kfree_err_ptrs, 0);
		dsi_tmg_destroy(heap_tmg);
		EXPECT_EQ_INT(g_valid_kfrees, 1);
	}

	g_disp_slots[0] = NULL;
	free(dpu_mmio);
	reset_mocks();
}

int main(void)
{
	test_suite_os4_dijun_dt_contract();
	test_suite_step_b2_mmio_and_cmdlist();
	test_suite_legacy_os3_dt_compat();
	test_suite_window_boundaries_and_fail_closed();
	test_suite_ctrl_error_propagation_and_unmap();
	test_suite_post_init_aperture_and_tmg_destroy();

	if (g_failures != 0) {
		fprintf(stderr, "TESTS_FAILED suites=%d assertions=%d failures=%d info_logs=%d err_logs=%d\n",
			g_suites, g_assertions, g_failures, g_info_logs, g_err_logs);
		return 1;
	}
	printf("ALL_TESTS_PASS suites=%d assertions=%d info_logs=%d err_logs=%d\n",
		g_suites, g_assertions, g_info_logs, g_err_logs);
	return 0;
}
