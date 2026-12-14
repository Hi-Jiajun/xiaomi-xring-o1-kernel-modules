// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright 2010-2011 Picochip Ltd., Jamie Iles
 * https://www.picochip.com
 *
 * This file implements a driver for the Synopsys DesignWare watchdog device
 * in the many subsystems. The watchdog has 16 different timeout periods
 * and these are a function of the input clock frequency.
 *
 * The DesignWare watchdog cannot be stopped once it has been started so we
 * do not implement a stop function. The watchdog core will continue to send
 * heartbeat requests after the watchdog device has been closed.
 */

#define pr_fmt(fmt)	"[xr_dfx][wdt]:%s:%d " fmt, __func__, __LINE__

#include <linux/bitops.h>
#include <linux/clk.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/watchdog.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/reset.h>
#include <linux/workqueue.h>
#include <linux/devm-helpers.h>
#include <linux/sched/debug.h>
#include <linux/kmsg_dump.h>
#include <linux/cpumask.h>
#include <linux/reboot.h>
#include <linux/version.h>
#include <linux/delay.h>
#include <linux/syscore_ops.h>
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/gic.h>
#endif
#include <soc/xring/dfx_switch.h>
#include <dt-bindings/xring/platform-specific/DW_apb_wdt_header.h>
#include <dt-bindings/xring/platform-specific/peri_crg.h>
#include <dt-bindings/xring/platform-specific/fcm_acpu_address_map.h>
#include <dt-bindings/xring/platform-specific/common/mdr/include/mdr_pub.h>
#include <soc/xring/flush_cache.h>
#include <soc/xring/dfx_bootup.h>

#include "dw_wdt.h"

static struct dw_wdt *old_wdt;
static struct syscore_ops wdt_syscore_ops;
static bool fiq_dump_vh_registered;

/*******************************************************************************
 * Function:  dw_wdt_update_mode
 *
 * Description:
 * Set the wdt mode, which has two modes: RESET and INTERRUPT
 *
 * Input:
 * @dw_wdt: struct dw_wdt
 * @rmod:   mode selection
 ********************************************************************************/
static void dw_wdt_update_mode(struct dw_wdt *dw_wdt, enum dw_wdt_rmod rmod)
{
	u32 val;

	val = readl(dw_wdt->regs + DW_APB_WDT_CR);
	if (rmod == DW_WDT_RMOD_IRQ)
		val |= WDOG_CONTROL_REG_RESP_MODE_MASK;
	else
		val &= ~WDOG_CONTROL_REG_RESP_MODE_MASK;
	writel(val, dw_wdt->regs + DW_APB_WDT_CR);

	dw_wdt->rmod = rmod;
}

int dw_wdt_update_mode_ctl(enum dw_wdt_rmod rmod)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);

	if (!dw_wdt)
		return -ENODEV;

	dev_info(dw_wdt->dev, "%s : rmodval = 0x%x\n", __func__, rmod);

	if (DW_WDT_RMOD_RESET != rmod && DW_WDT_RMOD_IRQ != rmod) {
		dev_err(dw_wdt->dev, "rmod value is invalid\n");
		return -EINVAL;
	}

	dw_wdt_update_mode(dw_wdt, rmod);

	return 0;
}
EXPORT_SYMBOL(dw_wdt_update_mode_ctl);

/*******************************************************************************
 * Function:  dw_wdt_restart
 *
 * Description:
 *   Feed dog function
 *
 * Input:
 *   @wdd: struct watchdog_device
 ********************************************************************************/
static void dw_wdt_restart(struct watchdog_device *wdd)
{
	struct dw_wdt *dw_wdt = to_dw_wdt(wdd);

	writel(WDOG_COUNTER_RESTART_KICK_VALUE, dw_wdt->regs + DW_APB_WDT_CRR);
	dev_err(dw_wdt->dev, "feed wdt\n");
}

/*******************************************************************************
 * Function: dw_wdt_set_timeout
 *
 * Description:
 *   Set timeout
 *
 * Input:
 *   @wdd: struct watchdog_device
 *   @timeout
 ********************************************************************************/
/*
 * WDT Timeout Range Register
 *  - timeout period define:
 *     --> 8/9/a/b:  64K/128K/256K/512K cnt
 *     --> c/d/e/f:  1M/2M/4M/8M cnt
 *     --> 7/8/9/a:  1s/2s/4s/8s
 *     --> b/c/d/e:  16s/32s/64s/128s
 */
static int dw_wdt_set_timeout(struct dw_wdt *dw_wdt, enum dw_wdt_timeout timeout)
{
	u32 val;

	if (timeout < C256 || timeout > C8M) {
		dev_err(dw_wdt->dev, "top value is invalid\n");
		return -EINVAL;
	}

	val = readl(dw_wdt->regs + DW_APB_WDT_TORR);
	val &= WDT_TORR_MASK;
	val |= timeout;

	writel(val, dw_wdt->regs + DW_APB_WDT_TORR);

	return 0;
}

static int dw_wdt_top_init_hw(struct dw_wdt *dw_wdt, enum dw_wdt_timeout timeout)
{
	u32 val;

	dev_info(dw_wdt->dev, "%s : timeoutval = 0x%x\n", __func__, timeout);
	if (timeout < C256 || timeout > C8M) {
		dev_err(dw_wdt->dev, "top init value is invalid\n");
		return -EINVAL;
	}

	val = readl(dw_wdt->regs + DW_APB_WDT_TORR);
	val &= ~WDT_TORR_MASK;
	val |= (timeout << DW_APB_WDT_TORR_TOP_INIT_BITADDRESSOFFSET);
	writel(val, dw_wdt->regs + DW_APB_WDT_TORR);

	return 0;
}

int dw_wdt_top_init(enum dw_wdt_timeout timeout)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);

	if (!dw_wdt)
		return -ENODEV;

	return dw_wdt_top_init_hw(dw_wdt, timeout);
}
EXPORT_SYMBOL(dw_wdt_top_init);

/*******************************************************************************
 * Function: dw_wdt_set_timeout_ctl
 *
 * Description:
 *   Set timeout external interface
 *
 * Input:
 *   @timeout
 ********************************************************************************/
int dw_wdt_set_timeout_ctl(enum dw_wdt_timeout timeout)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);

	if (!dw_wdt)
		return -ENODEV;

	if (timeout < C256 || timeout > C8M) {
		dev_err(dw_wdt->dev, "timeout value is invalid\n");
		return -EINVAL;
	}

	dw_wdt_set_timeout(dw_wdt, timeout);

	return 0;
}
EXPORT_SYMBOL(dw_wdt_set_timeout_ctl);

/*******************************************************************************
 * Function: restart_work_fn
 *
 * Description:
 *   Feeding dogs in the work queue
 *
 * Input:
 *   @work: struct work_struct
 ********************************************************************************/
static void restart_work_fn(struct work_struct *work)
{
	struct dw_wdt *dw_wdt = container_of(work, struct dw_wdt, wdt_delay_wq.work);

	if (cpu_online(CPU0))
		queue_delayed_work_on(CPU0, dw_wdt->wdt_wq, &dw_wdt->wdt_delay_wq,
			msecs_to_jiffies(dw_wdt->restart_time));
	else
		queue_delayed_work(dw_wdt->wdt_wq, &dw_wdt->wdt_delay_wq,
			msecs_to_jiffies(dw_wdt->restart_time));
	dw_wdt_restart(&dw_wdt->wdd);
}

/*******************************************************************************
 * Function: dw_wdt_enable
 *
 * Description:
 *   Enable wdt
 *
 * Input:
 *   @dw_wdt: struct dw_wdt
 ********************************************************************************/
static void dw_wdt_enable(struct dw_wdt *dw_wdt)
{
	u32 val = readl(dw_wdt->regs + DW_APB_WDT_CR);

	/* Enable watchdog. */
	val |= WDOG_CONTROL_REG_WDT_EN_MASK;
	writel(val, dw_wdt->regs + DW_APB_WDT_CR);
}

/*******************************************************************************
 * Function: dw_wdt_start
 *
 * Description:
 *   Start wdt
 *
 * Input:
 *   @wdd: struct watchdog_device
 ********************************************************************************/
static void dw_wdt_start(struct watchdog_device *wdd)
{
	struct dw_wdt *dw_wdt = to_dw_wdt(wdd);

	dw_wdt_enable(dw_wdt);
	dw_wdt_pause(WDOG_UNPAUSE);
}

void dw_wdt_start_ctl(void);
void dw_wdt_start_ctl(void)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);

	if (!dw_wdt)
		return;
	dw_wdt_start(&dw_wdt->wdd);
}
EXPORT_SYMBOL(dw_wdt_start_ctl);

static __maybe_unused void dw_wdt_clear_irq(void)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);

	if (!dw_wdt)
		return;
	readl(dw_wdt->regs + DW_APB_WDT_EOI);
}

int dw_wdt_pause(u32 val)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);
	u32 wdt_debug_val;

	if (!dw_wdt)
		return -ENODEV;
	if (val != WDOG_PAUSE && val != WDOG_UNPAUSE) {
		dev_err(dw_wdt->dev, "pause value is invalid\n");
		return -EINVAL;
	}

	dev_info(dw_wdt->dev, "val = 0x%x\n", val);
	wdt_debug_val = readl(dw_wdt->wdt_pause);
	wdt_debug_val |= PAUSE_MASK;

	if (val == WDOG_PAUSE)
		wdt_debug_val |= val;

	if (val == WDOG_UNPAUSE)
		wdt_debug_val &= PAUSE_MASK;

	dev_info(dw_wdt->dev, "wdt_debug_val = 0x%x\n", wdt_debug_val);
	writel(wdt_debug_val, dw_wdt->wdt_pause);

	return 0;
}
EXPORT_SYMBOL(dw_wdt_pause);

/* wdt ip reset */
static int dw_wdt_reset_crg(struct dw_wdt *dw_wdt, u32 reset_val)
{
	if (!dw_wdt || !dw_wdt->wdt_rst_crg)
		return -ENODEV;
	dev_info(dw_wdt->dev, "%s : resetval = 0x%x\n", __func__, reset_val);

	if (reset_val != RESET && reset_val != NORESET) {
		dev_err(dw_wdt->dev, "reset value is invalid\n");
		return -EINVAL;
	}

	if (reset_val == RESET)
		writel(dw_wdt->rst_mask, dw_wdt->wdt_rst_crg + dw_wdt->rst_clr);

	if (reset_val == NORESET)
		writel(dw_wdt->rst_mask, dw_wdt->wdt_rst_crg + dw_wdt->rst_set);

	return 0;
}

static void dw_wdt_clk(struct dw_wdt *dw_wdt)
{
	writel(dw_wdt->clk_mask, dw_wdt->wdt_clk_crg + dw_wdt->clk_clr);
	writel(dw_wdt->clk_mask, dw_wdt->wdt_clk_crg + dw_wdt->clk_set);
}

u32 dw_wdt_ccvr(void)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);

	if (!dw_wdt)
		return 0;

	return readl(dw_wdt->regs + DW_APB_WDT_CCVR);
}
EXPORT_SYMBOL(dw_wdt_ccvr);

/*******************************************************************************
 * Function: dw_wdt_irq
 *
 * Description:
 * Interrupt handling function
 *
 * Input:
 *   @irq: interrupt number
 *   @devid: dw_wdt
 ********************************************************************************/
static irqreturn_t dw_wdt_irq(int irq, void *devid)
{
	struct dw_wdt *dw_wdt = devid;
	u32 val;

	dev_err(dw_wdt->dev, "wdt timeout !!!\n");
	dw_wdt_restart(&dw_wdt->wdd);
	/*
	 * We don't clear the IRQ status. It's supposed to be done by the
	 * following ping operations.
	 */
	val = readl(dw_wdt->regs + DW_APB_WDT_STAT);
	if (!val)
		return IRQ_NONE;

	return IRQ_HANDLED;
}

static bool wdt_crg_offset_valid(u32 off)
{
	return (off & 0x3U) == 0U && off <= (PERI_CRG_SIZE - sizeof(u32));
}

static bool wdt_mmio_addr_valid(u32 addr, u32 size)
{
	return addr != 0U && (addr & 0x3U) == 0U &&
	       size != 0U && addr <= (U32_MAX - size + 1U);
}

static int wdt_dt_parse_crg(struct device_node *np, struct dw_wdt *dw_wdt)
{
	bool has_legacy_prop;
	bool has_any_os4_param;
	int ret_peri_crg;
	int ret_clk_mask, ret_rst_mask;
	int ret_clk_set, ret_clk_clr;
	int ret_rst_set, ret_rst_clr;
	int ret_legacy;

	ret_peri_crg = of_property_read_u32(np, "peri_crg_reg", &dw_wdt->peri_crg_reg);
	ret_clk_mask = of_property_read_u32(np, "clk_mask", &dw_wdt->clk_mask);
	ret_rst_mask = of_property_read_u32(np, "rst_mask", &dw_wdt->rst_mask);
	ret_clk_set = of_property_read_u32(np, "clk_set", &dw_wdt->clk_set);
	ret_clk_clr = of_property_read_u32(np, "clk_clr", &dw_wdt->clk_clr);
	ret_rst_set = of_property_read_u32(np, "rst_set", &dw_wdt->rst_set);
	ret_rst_clr = of_property_read_u32(np, "rst_clr", &dw_wdt->rst_clr);
	ret_legacy = of_property_read_u32(np, "peri_wdt_clk", &dw_wdt->peri_wdt_clk);

	/*
	 * Distinguish property-absent (-EINVAL) from property-present-but-malformed
	 * (-ENODATA / -EOVERFLOW) so corrupt OS4 or legacy properties fail closed
	 * rather than silently falling back to defaults.
	 */
	has_legacy_prop = (ret_legacy != -EINVAL);
	has_any_os4_param = (ret_clk_mask != -EINVAL || ret_rst_mask != -EINVAL ||
			     ret_clk_set != -EINVAL || ret_clk_clr != -EINVAL ||
			     ret_rst_set != -EINVAL || ret_rst_clr != -EINVAL);

	/*
	 * OS4 DTB binding (primary): peri_crg_reg + 6 CRG masks/offsets,
	 * matching stock OS4 dw_wdt.ko. Partial or malformed OS4 bindings
	 * fail closed.
	 */
	if (!has_legacy_prop || has_any_os4_param) {
		if (ret_peri_crg) {
			dev_err(dw_wdt->dev, "Failed to get peri_crg_reg.\n");
			return ret_peri_crg;
		}
		if (ret_clk_mask) {
			dev_err(dw_wdt->dev, "Failed to get clk_mask.\n");
			return ret_clk_mask;
		}
		if (ret_rst_mask) {
			dev_err(dw_wdt->dev, "Failed to get rst_mask.\n");
			return ret_rst_mask;
		}
		if (ret_clk_set) {
			dev_err(dw_wdt->dev, "Failed to get clk_set.\n");
			return ret_clk_set;
		}
		if (ret_clk_clr) {
			dev_err(dw_wdt->dev, "Failed to get clk_clr.\n");
			return ret_clk_clr;
		}
		if (ret_rst_set) {
			dev_err(dw_wdt->dev, "Failed to get rst_set.\n");
			return ret_rst_set;
		}
		if (ret_rst_clr) {
			dev_err(dw_wdt->dev, "Failed to get rst_clr.\n");
			return ret_rst_clr;
		}
		if (!wdt_mmio_addr_valid(dw_wdt->peri_crg_reg, PERI_CRG_SIZE) ||
		    !dw_wdt->clk_mask || !dw_wdt->rst_mask ||
		    !wdt_crg_offset_valid(dw_wdt->clk_set) ||
		    !wdt_crg_offset_valid(dw_wdt->clk_clr) ||
		    !wdt_crg_offset_valid(dw_wdt->rst_set) ||
		    !wdt_crg_offset_valid(dw_wdt->rst_clr)) {
			dev_err(dw_wdt->dev, "Invalid OS4 CRG register parameters.\n");
			return -EINVAL;
		}
		dw_wdt->peri_wdt_clk = dw_wdt->peri_crg_reg;
		dw_wdt->use_os4_crg_dt = true;
		return 0;
	}

	/* Legacy OS2/OS3 DTB fallback: peri_wdt_clk with default CRG masks/offsets. */
	if (ret_legacy) {
		dev_err(dw_wdt->dev, "Failed to get peri_wdt_clk.\n");
		return ret_legacy;
	}
	if (!wdt_mmio_addr_valid(dw_wdt->peri_wdt_clk, W1C_SHIFT + sizeof(u32))) {
		dev_err(dw_wdt->dev, "Invalid peri_wdt_clk address.\n");
		return -EINVAL;
	}
	if (ret_peri_crg == -EINVAL) {
		dw_wdt->peri_crg_reg = ACPU_PERI_CRG;
	} else if (ret_peri_crg) {
		dev_err(dw_wdt->dev, "Failed to get peri_crg_reg.\n");
		return ret_peri_crg;
	} else if (!wdt_mmio_addr_valid(dw_wdt->peri_crg_reg, PERI_CRG_SIZE)) {
		dev_err(dw_wdt->dev, "Invalid peri_crg_reg address.\n");
		return -EINVAL;
	}

	dw_wdt->clk_mask = CLK_MASK;
	dw_wdt->rst_mask = RESET_MASK;
	dw_wdt->clk_set = 0;
	dw_wdt->clk_clr = W1C_SHIFT;
	dw_wdt->rst_set = PERI_CRG_RST0_W1S;
	dw_wdt->rst_clr = PERI_CRG_RST0_W1C;
	dw_wdt->use_os4_crg_dt = false;

	return 0;
}

static int wdt_dt_parse(struct device_node *np, struct dw_wdt *dw_wdt)
{
	int ret;

	if (!np)
		return -EINVAL;

	ret = of_property_read_u32(np, "pctrl_wdt_debug", &dw_wdt->pctrl_wdt_debug);
	if (ret) {
		dev_err(dw_wdt->dev, "Failed to get pctrl_wdt_debug.\n");
		return ret;
	}
	if (!wdt_mmio_addr_valid(dw_wdt->pctrl_wdt_debug, sizeof(u32))) {
		dev_err(dw_wdt->dev, "Invalid pctrl_wdt_debug address.\n");
		return -EINVAL;
	}

	ret = wdt_dt_parse_crg(np, dw_wdt);
	if (ret)
		return ret;

	ret = of_property_read_u32(np, "top_time", &dw_wdt->top_time);
	if (ret) {
		dev_err(dw_wdt->dev, "Failed to get top_time.\n");
		return ret;
	}
	if (dw_wdt->top_time > C8M) {
		dev_err(dw_wdt->dev, "top value is invalid\n");
		return -EINVAL;
	}

	ret = of_property_read_u32(np, "top_init_time", &dw_wdt->top_init_time);
	if (ret) {
		dev_err(dw_wdt->dev, "Failed to get top_init_time.\n");
		return ret;
	}
	if (dw_wdt->top_init_time > C8M) {
		dev_err(dw_wdt->dev, "top init value is invalid\n");
		return -EINVAL;
	}

	ret = of_property_read_u32(np, "restart_time", &dw_wdt->restart_time);
	if (ret) {
		dev_err(dw_wdt->dev, "Failed to get restart_time.\n");
		return ret;
	}
	if (!dw_wdt->restart_time) {
		dev_err(dw_wdt->dev, "Invalid restart_time.\n");
		return -EINVAL;
	}

	return 0;
}

static void show_state_filter_wdt(unsigned long state_filter)
{
	struct task_struct *g, *p;

	rcu_read_lock();
	for_each_process_thread(g, p) {
		/*
		 * reset the NMI-timeout, listing all files on a slow
		 * console might take a lot of time:
		 * Also, reset softlockup watchdogs on all CPUs, because
		 * another CPU might be blocked waiting for us to process
		 * an IPI.
		 */
		//touch_nmi_watchdog();
		if (p->__state == state_filter)
			sched_show_task(p);
	}
	rcu_read_unlock();
}

static void regs_dump(void)
{
	pr_err("wdt fiq regs dump  !!!\n");
}

static void android_rvh_fiq_dump_handler(void *unused, struct pt_regs *regs)
{
	u8 reboot_reason;

	pr_err("wdt fiq dump start!!!\n");

	reboot_reason = get_reboot_reason();
	pr_err("reboot reason is 0x%x\n", reboot_reason);

	set_subtype_exception(APWDT_AP, true);

	regs_dump();
	show_regs(regs);
	dump_stack();
	show_state_filter_wdt(TASK_UNINTERRUPTIBLE);
	flush_cache_all_by_setway();
	flush_dfx_cache();

	panic("acpu wdt fiq");
}

/*******************************************************************************
 * Function: dw_wdt_drv_probe
 *
 * Description:
 *   Probe function
 *
 * Input:
 *   @pdev: struct platform_device
 ********************************************************************************/
static int dw_wdt_drv_probe(struct platform_device *pdev)
{
	struct dw_wdt *dw_wdt = NULL;
	int irq;
	int ret;

	dev_info(&pdev->dev, "probe\n");

	if (smp_load_acquire(&old_wdt)) {
		dev_err(&pdev->dev, "dw_wdt instance already bound\n");
		return -EBUSY;
	}

	dw_wdt = devm_kzalloc(&pdev->dev, sizeof(*dw_wdt), GFP_KERNEL);
	if (!dw_wdt)
		return -ENOMEM;

	dw_wdt->dev = &pdev->dev;

	ret = wdt_dt_parse(pdev->dev.of_node, dw_wdt);
	if (ret) {
		dev_err(&pdev->dev, "failed to assign device tree parsing\n");
		return ret;
	}

	irq = platform_get_irq_optional(pdev, 0);
	if (irq <= 0) {
		dev_err(&pdev->dev, "No IRQ for wdt\n");
		return irq < 0 ? irq : -ENXIO;
	}

	dw_wdt->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(dw_wdt->regs)) {
		dev_err(&pdev->dev, "failed to claim register region\n");
		ret = PTR_ERR(dw_wdt->regs);
		return ret;
	}

	dw_wdt->wdt_pause = devm_ioremap(&pdev->dev, dw_wdt->pctrl_wdt_debug, sizeof(u32));
	if (!dw_wdt->wdt_pause) {
		dev_err(&pdev->dev, "Cannot map device memory\n");
		return -ENOMEM;
	}

	dw_wdt->wdt_rst_crg = devm_ioremap(&pdev->dev, dw_wdt->peri_crg_reg, PERI_CRG_SIZE);
	if (!dw_wdt->wdt_rst_crg) {
		dev_err(&pdev->dev, "Cannot map device memory\n");
		return -ENOMEM;
	}

	if (dw_wdt->use_os4_crg_dt || dw_wdt->peri_wdt_clk == dw_wdt->peri_crg_reg) {
		dw_wdt->wdt_clk_crg = dw_wdt->wdt_rst_crg;
	} else {
		dw_wdt->wdt_clk_crg = devm_ioremap(&pdev->dev, dw_wdt->peri_wdt_clk,
						   W1C_SHIFT + sizeof(u32));
		if (!dw_wdt->wdt_clk_crg) {
			dev_err(&pdev->dev, "Cannot map device memory\n");
			return -ENOMEM;
		}
	}

	ret = dw_wdt_reset_crg(dw_wdt, RESET);
	if (ret) {
		dev_err(&pdev->dev, "reset value is invalid\n");
		return -EINVAL;
	}

	udelay(200);

	ret = dw_wdt_reset_crg(dw_wdt, NORESET);
	if (ret) {
		dev_err(&pdev->dev, "reset value is invalid\n");
		return -EINVAL;
	}

	dw_wdt_clk(dw_wdt);

	ret = dw_wdt_top_init_hw(dw_wdt, dw_wdt->top_init_time);
	if (ret) {
		dev_err(&pdev->dev, "top init value is invalid\n");
		return -EINVAL;
	}

	ret = dw_wdt_set_timeout(dw_wdt, dw_wdt->top_time);
	if (ret) {
		dev_err(&pdev->dev, "top value is invalid\n");
		return -EINVAL;
	}

	dw_wdt_update_mode(dw_wdt, DW_WDT_RMOD_IRQ);

	ret = devm_request_irq(&pdev->dev, irq, dw_wdt_irq, IRQF_SHARED, pdev->name,
			       dw_wdt);
	if (ret) {
		dev_err(&pdev->dev, "failed to request irq\n");
		return ret;
	}

	INIT_DELAYED_WORK(&dw_wdt->wdt_delay_wq, restart_work_fn);

	dw_wdt->wdt_wq = alloc_workqueue("wdt_wq", WQ_MEM_RECLAIM | WQ_HIGHPRI, 1);
	if (dw_wdt->wdt_wq == NULL) {
		dev_err(&pdev->dev, "alloc workqueue failed\n");
		return -ENOMEM;
	}

	if (!fiq_dump_vh_registered) {
		ret = XRING_VH_REGISTER(android_rvh_fiq_dump, android_rvh_fiq_dump_handler, NULL);
		if (ret) {
			dev_err(&pdev->dev, "register_trace_android_vh_fiq_dump filed(ret = %d)\n", ret);
			destroy_workqueue(dw_wdt->wdt_wq);
			dw_wdt->wdt_wq = NULL;
			return ret;
		}
		fiq_dump_vh_registered = true;
		/* Restricted vendor hook cannot be unregistered; pin module once registered. */
		(void)try_module_get(THIS_MODULE);
	}

	platform_set_drvdata(pdev, dw_wdt);
	smp_store_release(&old_wdt, dw_wdt);

#ifndef CONFIG_XRING_WDT_DISABLE
	if (is_switch_on(SWITCH_AP_WDT))
		dw_wdt_start(&dw_wdt->wdd);
#endif

	if (cpu_online(CPU0))
		queue_delayed_work_on(CPU0, dw_wdt->wdt_wq, &dw_wdt->wdt_delay_wq,
			msecs_to_jiffies(dw_wdt->restart_time));
	else
		queue_delayed_work(dw_wdt->wdt_wq, &dw_wdt->wdt_delay_wq,
			msecs_to_jiffies(dw_wdt->restart_time));

	register_syscore_ops(&wdt_syscore_ops);

	ret = set_bootup_status(STAGE_KERNEL_WDT_INIT_OK);
	if (ret)
		dev_err(&pdev->dev, "set bootup keypoint[%u] failed\n", STAGE_KERNEL_WDT_INIT_OK);

	return 0;

}

/*******************************************************************************
 * Function: dw_wdt_drv_remove
 *
 * Description:
 *   remove function
 *
 * Input:
 *   @pdev: struct platform_device
 ********************************************************************************/
static void dw_wdt_drv_remove(struct platform_device *pdev)
{
	struct dw_wdt *dw_wdt = platform_get_drvdata(pdev);

	dev_info(&pdev->dev, "remove\n");

	if (!dw_wdt)
		return;
	unregister_syscore_ops(&wdt_syscore_ops);
	smp_store_release(&old_wdt, NULL);
	platform_set_drvdata(pdev, NULL);
	cancel_delayed_work_sync(&dw_wdt->wdt_delay_wq);
	if (dw_wdt->wdt_wq) {
		destroy_workqueue(dw_wdt->wdt_wq);
		dw_wdt->wdt_wq = NULL;
	}
	/* Let devres_release_all() free devm_request_irq before freeing dw_wdt. */
}

static void wdt_cancel_work(void)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);

	if (!dw_wdt)
		return;
	cancel_delayed_work(&dw_wdt->wdt_delay_wq);
}

static int wdt_suspend(void)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);

	pr_info("%s +\n", __func__);

	if (dw_wdt)
		dw_wdt_restart(&dw_wdt->wdd);
	wdt_cancel_work();

	pr_info("%s -\n", __func__);

	return 0;
}

static void wdt_resume(void)
{
	struct dw_wdt *dw_wdt = smp_load_acquire(&old_wdt);

	pr_info("%s +\n", __func__);
	if (!dw_wdt || !dw_wdt->wdt_wq)
		return;

	dw_wdt_restart(&dw_wdt->wdd);

	if (cpu_online(CPU0))
		queue_delayed_work_on(CPU0, dw_wdt->wdt_wq, &dw_wdt->wdt_delay_wq,
			msecs_to_jiffies(dw_wdt->restart_time));
	else
		queue_delayed_work(dw_wdt->wdt_wq, &dw_wdt->wdt_delay_wq,
			msecs_to_jiffies(dw_wdt->restart_time));

	pr_info("%s -\n", __func__);
}

static struct syscore_ops wdt_syscore_ops = {
	.suspend = wdt_suspend,
	.resume = wdt_resume
};

static const struct of_device_id dw_wdt_of_match[] = {
	{ .compatible = "snps,dw-wdt", },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, dw_wdt_of_match);

static struct platform_driver dw_wdt_driver = {
	.probe     = dw_wdt_drv_probe,
	.remove    = dw_wdt_drv_remove,
	.driver    = {
		.name  = "dw_wdt",
		.of_match_table = of_match_ptr(dw_wdt_of_match),
	},
};

module_platform_driver(dw_wdt_driver);

MODULE_AUTHOR("Ren Jie");
MODULE_DESCRIPTION("Synopsys DesignWare Watchdog Driver");
MODULE_LICENSE("GPL");
