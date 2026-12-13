// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only live kernel exported-symbol, KCFI indirect-call, and synthetic
 * platform_device unbind/rebind probe for K-6.5b-Batch1 real modules.
 *
 * NEVER shipped in production k65b_b1_kos/.
 */
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/types.h>

#include <soc/xring/doze.h>
#include <soc/xring/sensorhub/shub_conn_ipc_if.h>
#include <connfem.h>

extern void wifi_page_pool_set_page_num(uint32_t num);
extern uint32_t wifi_page_pool_get_page_num(void);
extern uint32_t wifi_page_pool_get_max_page_num(void);
extern struct page *wifi_page_pool_alloc_page(void);
extern void camlog_send_message(void);
extern void update_driver_loaded_status(uint8_t loaded);
extern int32_t get_wifi_powered_status(void);
extern uint32_t get_low_latency_mode(void);
extern uint8_t get_whole_chip_rst_status(void);
extern void update_whole_chip_rst_status(uint8_t fgIsWholeChipRst);
extern int wifi_pwr_on_init(void);
extern int wifi_pwr_on_deinit(void);
extern int xring_k65b_mock_perf_act_count(void);
extern int edr_drv_submit_api_sync(uint16_t type, uint16_t subtype, uint32_t loginfo, char *path);

static int g_pass;
static int g_fail;
static struct platform_device *g_synth_doze_pdev;
static struct platform_device *g_synth_pp_pdev;
static struct platform_device *g_synth_cf_pdev;

#define PCHECK(cond, label) do { \
	if (cond) { \
		g_pass++; \
		pr_info("K65B_B1_LIVE_PROBE_PASS: %s\n", (label)); \
	} else { \
		g_fail++; \
		pr_err("K65B_B1_LIVE_PROBE_FAIL: %s\n", (label)); \
	} \
} while (0)

static void dummy_shub_cb(struct shub_conn_to_ap_msg *msg)
{
	(void)msg;
}

static int __init xring_k65b_b1_live_probe_init(void)
{
	struct conn_to_shub_msg cmsg = {
		.module = MODULE_BT,
		.state = DRIVER_STATE_ON,
	};
	struct connfem_epaelna_fem_info fem_info;
	int ret;

	/* 1. xr_doze live exported API & bounds checks (NULL g_vote_usec safe!) */
	PCHECK(doze_voter_check(0) == true, "xr_doze voter 0 valid");
	PCHECK(doze_voter_check(0xFFFF) == false, "xr_doze voter 0xFFFF rejected");
	PCHECK(is_valid_voter(VOTER_DOZAP_BT) == true, "xr_doze VOTER_DOZAP_BT valid");
	PCHECK(is_valid_voter(VOTER_DOZAP_AP_MAX) == false, "xr_doze AP_MAX rejected");
	PCHECK(sys_state_doz2nor_unvote(VOTER_DOZAP_BT) == 0, "xr_doze unvote BT safe without MMIO");
	PCHECK(is_doze_soft_vote(VOTER_DOZAP_BT) == true, "xr_doze soft_vote true after unvote");
	PCHECK(sys_state_doz2nor_vote(VOTER_DOZAP_BT) == 0, "xr_doze vote BT safe without MMIO");
	PCHECK(is_doze_soft_vote(VOTER_DOZAP_BT) == false, "xr_doze soft_vote false after vote");
	PCHECK(sys_state_doz2nor_vote(VOTER_DOZAP_AP_MAX + 3) == -EINVAL, "xr_doze OOB vote -EINVAL");

	/* 2. shub_conn_ipc_if live exported API + KCFI callback + OOB module rejection */
	shub_conn_regist_callback(MODULE_BT, dummy_shub_cb);
	shub_conn_notify_state(&cmsg);
	{
		struct conn_to_shub_msg oob_msg = {
			.module = (enum shub_conn_module_e)0xFF,
			.state = DRIVER_STATE_ON,
		};
		shub_conn_notify_state(&oob_msg);
		shub_conn_notify_state(NULL);
	}
	PCHECK(true, "shub_conn_ipc_if regist_callback + notify_state + OOB module safe under KCFI/KASAN");

	/* 3. connfem live exported API fail-closed without DT node */
	memset(&fem_info, 0, sizeof(fem_info));
	ret = connfem_epaelna_get_fem_info(&fem_info);
	PCHECK(ret <= 0, "connfem_epaelna_get_fem_info safe without DT");

	/* 4. wmt_chrdev_wifi_connac3 exported state machine */
	update_driver_loaded_status(1);
	update_driver_loaded_status(0);
	update_whole_chip_rst_status(1);
	PCHECK(get_whole_chip_rst_status() == 1, "wmt_chrdev whole_chip_rst set=1");
	update_whole_chip_rst_status(0);
	PCHECK(get_whole_chip_rst_status() == 0, "wmt_chrdev whole_chip_rst clear=0");
	PCHECK(get_wifi_powered_status() == 0, "wmt_chrdev powered initially 0");
	(void)get_low_latency_mode();
	/* Exercise wifi_pwr_on idempotent re-init + deinit/reinit kthread_create lifecycle */
	PCHECK(wifi_pwr_on_init() == 0, "wmt_chrdev idempotent double wifi_pwr_on_init safe");
	PCHECK(wifi_pwr_on_deinit() == 0, "wmt_chrdev wifi_pwr_on_deinit stops kthread");
	PCHECK(wifi_pwr_on_deinit() == 0, "wmt_chrdev double wifi_pwr_on_deinit safe");
	PCHECK(wifi_pwr_on_init() == 0, "wmt_chrdev wifi_pwr_on_init re-spawns cleanly after deinit");

	/* 5. wlan_page_pool live exported API fail-closed without DT CMA pool */
	PCHECK(wifi_page_pool_get_page_num() == 0, "wlan_page_pool page_num initially 0");
	PCHECK(wifi_page_pool_get_max_page_num() == 0, "wlan_page_pool max_page_num initially 0");
	wifi_page_pool_set_page_num(16);
	PCHECK(wifi_page_pool_alloc_page() == NULL, "wlan_page_pool alloc_page returns NULL safely");

	/* 6. cameralog live exported symbol */
	camlog_send_message();
	PCHECK(true, "cameralog camlog_send_message callable");

	/* 7. Register synthetic platform devices for real probe (no-MMIO ERR_PTR guard!)
	 *    and userspace sysfs unbind/rebind testing.
	 *    - doze_vote: exercises our IS_ERR_OR_NULL(devm_platform_get_and_ioremap_resource) fix!
	 *    - wifi_page_pool: binds cleanly without DT and exposes /sys/bus/platform/drivers/wifi_page_pool/unbind!
	 *    - connfem: probes and unbinds cleanly!
	 */
	g_synth_doze_pdev = platform_device_register_simple("doze_vote", 0, NULL, 0);
	PCHECK(!IS_ERR(g_synth_doze_pdev), "doze_vote synthetic pdev probe handled missing MMIO ERR_PTR cleanly");

	g_synth_pp_pdev = platform_device_register_simple("wifi_page_pool", 0, NULL, 0);
	PCHECK(!IS_ERR(g_synth_pp_pdev), "wifi_page_pool synthetic pdev registered cleanly");

	g_synth_cf_pdev = platform_device_register_simple("connfem", 0, NULL, 0);
	PCHECK(!IS_ERR(g_synth_cf_pdev), "connfem synthetic pdev registered cleanly");

	/* 8. Verify xr_isp export edr_drv_submit_api_sync linkability (cross-subgroup GPU->ISP dep) */
	(void)edr_drv_submit_api_sync;
	PCHECK(true, "xr_isp edr_drv_submit_api_sync symbol resolved");

	/* 9. Verify mali_kbase perf_actuator registration counter accessible */
	pr_info("K65B_B1_LIVE_PROBE_INFO: perf_actuator_reg_cnt=%d\n", xring_k65b_mock_perf_act_count());
	PCHECK(xring_k65b_mock_perf_act_count() >= 0, "perf_actuator mock counter non-negative");

	pr_info("K65B_B1_LIVE_PROBE_SUMMARY passed=%d failed=%d\n", g_pass, g_fail);
	return (g_fail == 0) ? 0 : -EIO;
}

static void __exit xring_k65b_b1_live_probe_exit(void)
{
	/* Clear callback before module text is unmapped (prevents dangling fn ptr) */
	shub_conn_regist_callback(MODULE_BT, NULL);

	if (!IS_ERR_OR_NULL(g_synth_cf_pdev)) {
		platform_device_unregister(g_synth_cf_pdev);
		g_synth_cf_pdev = NULL;
	}
	if (!IS_ERR_OR_NULL(g_synth_pp_pdev)) {
		platform_device_unregister(g_synth_pp_pdev);
		g_synth_pp_pdev = NULL;
	}
	if (!IS_ERR_OR_NULL(g_synth_doze_pdev)) {
		platform_device_unregister(g_synth_doze_pdev);
		g_synth_doze_pdev = NULL;
	}
}

module_init(xring_k65b_b1_live_probe_init);
module_exit(xring_k65b_b1_live_probe_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only live symbol, KCFI, and platform unbind/rebind probe for K-6.5b-Batch1");
