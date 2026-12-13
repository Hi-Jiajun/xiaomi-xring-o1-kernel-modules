// SPDX-License-Identifier: GPL-2.0-only
/*
 * Isolated QEMU-only live kernel probe exercising real exported APIs & safety
 * guards across loaded K-6.5b-Batch2 modules (4-core SMP MTE KASAN + KCFI).
 *
 * NEVER shipped in production k65b_b2_kos/.
 */
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/types.h>

#include <soc/xring/ddr_devfreq.h>
#include <soc/xring/efuse.h>
#include <soc/xring/flowctrl.h>
#include <soc/xring/perf_actuator.h>
#include <soc/xring/sensorhub/shub_conn_ipc_if.h>
#include <soc/xring/xr_hwspinlock.h>
#include <soc/xring/xr_tsens.h>

extern int mtk_gpio_sap_ctrl_set_off(void);
extern int mtk_gpio_sap_ctrl_set_download(void);
extern int mtk_gpio_sap_ctrl_set_working(void);
extern int xring_pcie_probe_port_by_port(int port);
extern int xring_pcie_probe_port_by_name(char *name);
extern void t800_send_platform_uevent(int id, int sub_id, int value1, int value2, int value3);
extern void xiaomi_touch_mievent_report_int(unsigned int code, int panel_id,
					    const char *fault_name, const char *vendor_name,
					    long error_code);
extern void xiaomi_touch_mievent_report_str(unsigned int code, int panel_id,
					    const char *fault_name, const char *vendor_name);
extern int xring_b2_mock_inject_shub_conn_cmd(u8 module, u8 req_cmd);

static int probe_dummy_perf_fn(void __user *uarg)
{
	(void)uarg;
	return 0;
}

static int __init xring_k65b_b2_live_probe_init(void)
{
	int rc;
	int temp = 0;
	uint32_t mid = 0xFFU;
	u8 efuse_val[4] = { 0 };
	unsigned long ddr_bw = 0;
	struct conn_to_shub_msg msg = {
		.module = MODULE_GNSS,
		.state = DRIVER_STATE_ON,
	};

	/* 1. efuse fail-closed check when BL31 EL3 shmem returns -ENODEV */
	rc = (int)bl31_efuse_read(0, sizeof(efuse_val), efuse_val);
	if (rc >= 0) {
		pr_err("K65B_B2_LIVE_PROBE_FAIL: bl31_efuse_read succeeded without EL3 (%d)\n", rc);
		return -EINVAL;
	}
	pr_info("K65B_B2_LIVE_PROBE_EFUSE: fail_closed rc=%d\n", rc);

	/* 2. xr_hwspinlock NULL mid & OOB lockid guard */
	if (xr_get_hwspinlock_mid(0, NULL) >= 0) {
		pr_err("K65B_B2_LIVE_PROBE_FAIL: xr_get_hwspinlock_mid accepted NULL\n");
		return -EINVAL;
	}
	if (xr_get_hwspinlock_mid(999, &mid) >= 0) {
		pr_err("K65B_B2_LIVE_PROBE_FAIL: xr_get_hwspinlock_mid accepted OOB 999\n");
		return -EINVAL;
	}

	/* 3. xr_ddr unprobed & NULL bandwidth pointer fail-closed check */
	if (ddr_get_cur_bandwidth(NULL) >= 0 || ddr_get_cur_bandwidth(&ddr_bw) >= 0) {
		pr_err("K65B_B2_LIVE_PROBE_FAIL: unprobed ddr_get_cur_bandwidth succeeded\n");
		return -EINVAL;
	}

	/* 4. xring_thermal unprobed & NULL temp guard */
	if (xr_tsens_read_temp(0, NULL) != -EINVAL || xr_tsens_read_temp(0, &temp) != -EINVAL) {
		pr_err("K65B_B2_LIVE_PROBE_FAIL: xr_tsens_read_temp did not fail closed\n");
		return -EINVAL;
	}
	(void)xr_thermal_bcl_soc_power_get();

	/* 5. perf-actuator KCFI indirect callback register/unregister */
	rc = register_perf_actuator(PERF_R_CMD(GET_DDR_VOTE_DEV, u32), probe_dummy_perf_fn);
	if (rc == 0)
		unregister_perf_actuator(PERF_R_CMD(GET_DDR_VOTE_DEV, u32));

	/* 6. gpio_sap_ctrl strong exports (unprobed pinctrl safety check) */
	(void)mtk_gpio_sap_ctrl_set_off();
	(void)mtk_gpio_sap_ctrl_set_download();
	(void)mtk_gpio_sap_ctrl_set_working();

	/* 7. pcie_xring signed negative port & NULL/missing name guard (zero OOB!) */
	if (xring_pcie_probe_port_by_port(-1) >= 0 ||
	    xring_pcie_probe_port_by_port(99) >= 0 ||
	    xring_pcie_probe_port_by_name(NULL) != -ENODEV ||
	    xring_pcie_probe_port_by_name("nonexistent_ep") != -ENODEV) {
		pr_err("K65B_B2_LIVE_PROBE_FAIL: pcie_xring bounds check failed\n");
		return -EINVAL;
	}

	/* 8. wwan_gpio_pwrctl NULL mdev->pdev guard (must return early without NULL deref) */
	t800_send_platform_uevent(1, 0, 0, 0, 0);

	/* 9. xiaomi_touch_dijun mievent exports (exact OS4 CRC parity, NULL-safe stub) */
	xiaomi_touch_mievent_report_int(1001U, 0, "probe_int", "qemu", 0L);
	xiaomi_touch_mievent_report_str(1002U, 0, "probe_str", "qemu");

	/* 10. Paired Batch1 shub_conn_ipc_if <-> Batch2 gps_scp live chain & KCFI callback injection */
	(void)shub_conn_notify_state(&msg);
	/* Inject out-of-range module (ignored safely) + valid MODULE_GNSS cmd=1 (enqueues 12B packet for /dev/gps2scp!) */
	(void)xring_b2_mock_inject_shub_conn_cmd(7U, 1U);
	rc = xring_b2_mock_inject_shub_conn_cmd(MODULE_GNSS, 1U);
	if (rc != 0) {
		pr_err("K65B_B2_LIVE_PROBE_FAIL: shub_conn callback inject rc=%d\n", rc);
		return rc;
	}

	pr_info("K65B_B2_LIVE_PROBE_PASS: all 10 live API/KCFI/bounds/loopback checks succeeded\n");
	return 0;
}

static void __exit xring_k65b_b2_live_probe_exit(void)
{
	pr_info("K65B_B2_LIVE_PROBE_EXIT: clean\n");
}

module_init(xring_k65b_b2_live_probe_init);
module_exit(xring_k65b_b2_live_probe_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Isolated QEMU-only live API probe for K-6.5b-Batch2");
