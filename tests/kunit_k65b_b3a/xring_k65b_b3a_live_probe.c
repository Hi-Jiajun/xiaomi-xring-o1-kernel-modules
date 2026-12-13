// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only isolated live kernel probe for K-6.5b-Batch3A exported APIs
 * (runs under Linux 6.18.32-4k with synchronous MTE KASAN + KCFI).
 *
 * NEVER shipped in production k65b_b3a_kos/.
 */
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/spi/spi.h>
#include <linux/workqueue.h>

#define CONFIG_XRING_RSP_MODULE 1
#include <soc/xring/dmd.h>
#include "xsp_ffa.h"

/* Real exports from Batch3A modules under test */
extern int mca_queue_work(struct work_struct *work);
extern int mca_cancel_work(struct work_struct *work);
extern int fsa4480_switch_event(struct device_node *node, u32 event);
extern int xr_tui_resource_request(struct spi_device *spidev);
extern int xr_tui_resource_release(struct spi_device *spidev);
extern int dw_wdt_pause(u32 val);
extern int dw_wdt_set_timeout_ctl(int timeout);
extern void bootprof_log_boot(char *str);
extern unsigned int ocm_query_avail_size(void);

static int g_pass;
static int g_fail;

#define PCHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
		pr_info("K65B_B3A_LIVE_PROBE_OK: %s\n", msg); \
	} else { \
		g_fail++; \
		pr_err("K65B_B3A_LIVE_PROBE_FAIL: %s\n", msg); \
	} \
} while (0)

struct probe_work_ctx {
	struct work_struct work;
	struct completion done;
	int ran;
};

static void probe_work_fn(struct work_struct *w)
{
	struct probe_work_ctx *ctx = container_of(w, struct probe_work_ctx, work);

	ctx->ran = 1;
	complete(&ctx->done);
}

static int __init xring_k65b_b3a_live_probe_init(void)
{
	/* 1. dmd.ko: NULL guard, buff_size<2 guard, slot-0 hole dup scan, mismatch unreg */
	struct dmd_dev bad_small = { .name = "b3a_small", .module_name = "t", .buff_size = 1 };
	struct dmd_dev bad_null_name = { .name = NULL, .module_name = "t", .buff_size = 64 };
	struct dmd_dev dev_a = { .name = "b3a_probe_a", .module_name = "t", .buff_size = 64 };
	struct dmd_dev dev_b = { .name = "b3a_probe_b", .module_name = "t", .buff_size = 256 };
	struct dmd_dev dev_s = { .name = "b3a_probe_s", .module_name = "t", .buff_size = 64 };
	struct dmd_client *ca, *cb, *cs, *cdup;
	struct probe_work_ctx wctx;
	unsigned long rem;
	char msg[] = "K65B_B3A_PROBE";

	PCHECK(dmd_register_client(NULL) == NULL, "dmd_register_client(NULL) rejected");
	PCHECK(dmd_register_client(&bad_null_name) == NULL, "dmd_register_client(name=NULL) rejected");
	PCHECK(dmd_register_client(&bad_small) == NULL, "dmd_register_client(buff_size=1) rejected");

	ca = dmd_register_client(&dev_a);
	cb = dmd_register_client(&dev_b);
	PCHECK(ca != NULL && cb != NULL && ca != cb, "dmd_register_client slots a & b");
	if (ca && cb) {
		dmd_unregister_client(ca, &dev_a);
		cdup = dmd_register_client(&dev_b);
		PCHECK(cdup == NULL, "dmd duplicate scan catches dev_b past free slot 0");
		PCHECK(dmd_client_record(cb, 9001, "probe %d", 42) >= 0, "dmd_client_record valid (256B)");
		cs = dmd_register_client(&dev_s);
		PCHECK(cs != NULL && dmd_client_record(cs, 9002, "overflow %d", 7) < 0,
		       "dmd_client_record rejects payload exceeding 64B buff_size");
		if (cs)
			dmd_unregister_client(cs, &dev_s);
		/* Mismatched client pointer must NOT unregister cb */
		dmd_unregister_client(ca, &dev_b);
		cdup = dmd_register_client(&dev_b);
		PCHECK(cdup == NULL, "dmd mismatched unregister leaves cb registered");
		dmd_unregister_client(cb, &dev_b);
	} else {
		if (ca)
			dmd_unregister_client(ca, &dev_a);
		if (cb)
			dmd_unregister_client(cb, &dev_b);
	}

	/* 2. mca_workqueue.ko: NULL guard + real SMP work execution (returns bool 0/1) */
	PCHECK(mca_queue_work(NULL) == 0, "mca_queue_work(NULL) returns 0");
	PCHECK(mca_cancel_work(NULL) == 0, "mca_cancel_work(NULL) returns 0");
	INIT_WORK(&wctx.work, probe_work_fn);
	init_completion(&wctx.done);
	wctx.ran = 0;
	PCHECK(mca_queue_work(&wctx.work) == 1, "mca_queue_work enqueued real work");
	rem = wait_for_completion_timeout(&wctx.done, msecs_to_jiffies(2000));
	PCHECK(rem > 0 && wctx.ran == 1, "mca_workqueue executed callback on SMP");

	/* 3. fsa4480-i2c.ko: !globol_priv_data guard */
	PCHECK(fsa4480_switch_event(NULL, 0U) < 0, "fsa4480_switch_event(NULL) returns error safely");

	/* 4. xr_spi_mmio.ko: NULL spidev TUI guards */
	PCHECK(xr_tui_resource_request(NULL) < 0, "xr_tui_resource_request(NULL) rejected");
	PCHECK(xr_tui_resource_release(NULL) < 0, "xr_tui_resource_release(NULL) rejected");

	/* 5. dw_wdt.ko: old_wdt == NULL safe guards when no DT node probed */
	PCHECK(dw_wdt_pause(1U) <= 0, "dw_wdt_pause without probed device does not fault");
	PCHECK(dw_wdt_set_timeout_ctl(0) == -ENODEV,
	       "dw_wdt_set_timeout_ctl without probed device returns -ENODEV");

	/* 6. xrsp_driver.ko: real FF-A driver loaded live, fails closed before probe */
	{
		struct xsp_ffa_msg xmsg = { 0 };

		PCHECK(xrsp_ffa_direct_message(NULL) == -EFAULT,
		       "xrsp_ffa_direct_message(NULL) returns -EFAULT");
		PCHECK(xrsp_ffa_direct_message(&xmsg) == -EAGAIN,
		       "xrsp_ffa_direct_message unprobed returns -EAGAIN");
	}

	/* 7. boottime.ko & xring-ocm.ko: safe calls without DT/HW */
	bootprof_log_boot(msg);
	PCHECK(ocm_query_avail_size() > 0U, "ocm_query_avail_size returns DPU_USED_SIZE constant safely");

	pr_info("K65B_B3A_LIVE_PROBE_SUMMARY: pass=%d fail=%d\n", g_pass, g_fail);
	return (g_fail == 0) ? 0 : -EIO;
}

static void __exit xring_k65b_b3a_live_probe_exit(void)
{
	pr_info("K65B_B3A_LIVE_PROBE_EXIT: ok\n");
}

module_init(xring_k65b_b3a_live_probe_init);
module_exit(xring_k65b_b3a_live_probe_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Isolated QEMU-only live API probe for K-6.5b-Batch3A");
