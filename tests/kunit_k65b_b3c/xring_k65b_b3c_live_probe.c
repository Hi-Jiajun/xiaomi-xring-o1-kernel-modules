// SPDX-License-Identifier: GPL-2.0-only
/*
 * Live cross-module kernel API & destructive platform-device probe for
 * XRING O1 K-6.5b-Batch3C QEMU 4-core SMP MTE KASAN + KCFI gate.
 *
 * Also binds real synthetic platform_devices for smart_charge, strategy_pd_auth,
 * nanosic,platform, and xr_kdump while loaded so guest userspace can attack
 * /dev/smart_charge_cdev and strategy_pd_auth/request_vdm_cmd, and exercises
 * non-empty remove() paths cleanly on rmmod!
 *
 * NEVER shipped in production k65b_b3c_kos/.
 */
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/string.h>
#include <mca/battmngr/battmngr_voter.h>
#include <mca/battmngr/platform_class.h>
#include <mca/battmngr/xm_charger_core.h>
#include <mca/common/mca_charge_mievent.h>
#include <mca/common/mca_event.h>
#include <mca/common/mca_sysfs.h>
struct mca_votable;
struct mca_votable *mca_find_votable(const char *name);
#include <mca/hardware/hw_connector_antiburn.h>
#include <mca/hardware/hw_lpd_detect.h>
#include <mca/hardware/hw_path_control.h>
#include <mca/platform/platform_buckchg_class.h>
#include <mca/platform/platform_cp_class.h>
#include <mca/platform/platform_fg_ic_ops.h>
#include <mca/platform/platform_wireless_class.h>
#include <mca/protocol/protocol_class.h>
#include <mca/protocol/protocol_pd_class.h>
#include <mca/shared_memory/charger_partition_class.h>
#include <mca/smartchg/smart_chg_class.h>
#include <mca/strategy/strategy_class.h>
#include <mca/strategy/strategy_fg_class.h>
#include "nano_macro.h"

static struct platform_device *g_pdev_smartchg;
static struct platform_device *g_pdev_pd_auth;
static struct platform_device *g_pdev_nanosic;
static struct platform_device *g_pdev_kdump;

static int g_cp_pogo_state;
static int g_cp_kbd_state;

static int mock_cp_get_pogo_online(int *online, void *data)
{
	*online = g_cp_pogo_state;
	return 0;
}

static int mock_cp_set_pogo_plugin(bool en, void *data)
{
	g_cp_pogo_state = en ? 1 : 0;
	return 0;
}

static int mock_cp_set_keyboard_plugin(bool en, void *data)
{
	g_cp_kbd_state = en ? 1 : 0;
	return 0;
}

static int mock_cp_get_keyboard_plugin(int *en, void *data)
{
	*en = g_cp_kbd_state;
	return 0;
}

static struct platform_class_cp_ops g_probe_cp_ops = {
	.cp_get_pogo_online = mock_cp_get_pogo_online,
	.cp_set_pogo_plugin = mock_cp_set_pogo_plugin,
	.cp_set_keyboard_plugin = mock_cp_set_keyboard_plugin,
	.cp_get_keyboard_plugin = mock_cp_get_keyboard_plugin,
};

static int mock_fg_is_init_ok(void *data)
{
	return 1;
}

static struct strategy_fg_class_ops g_probe_fg_ops = {
	.strategy_fg_is_init_ok = mock_fg_is_init_ok,
};

static struct platform_class_buckchg_ops g_probe_buck_ops;
static struct fuelguage_ic_ops g_probe_fg_ic_ops;
static struct platform_class_wireless_ops g_probe_wls_ops;
static struct protocol_class_pd_ops g_probe_pd_ops;
static struct battmngr_ops g_probe_bm_ops;
static struct mca_smartchg_if_ops g_probe_sc_ops = {
	.type = MCA_SMARTCHG_IF_CHG_TYPE_BUCK,
};

static int mock_nano_i2c_write(void *buf, size_t len)
{
	return 0;
}

static void cleanup_pdevs(void)
{
	if (!IS_ERR_OR_NULL(g_pdev_kdump)) {
		platform_device_unregister(g_pdev_kdump);
		g_pdev_kdump = NULL;
	}
	if (!IS_ERR_OR_NULL(g_pdev_nanosic)) {
		platform_device_unregister(g_pdev_nanosic);
		g_pdev_nanosic = NULL;
	}
	if (!IS_ERR_OR_NULL(g_pdev_pd_auth)) {
		platform_device_unregister(g_pdev_pd_auth);
		g_pdev_pd_auth = NULL;
	}
	if (!IS_ERR_OR_NULL(g_pdev_smartchg)) {
		platform_device_unregister(g_pdev_smartchg);
		g_pdev_smartchg = NULL;
	}
}

static struct mca_debugfs_attr_info g_probe_dbg_attrs[] = {
	{ .file = "probe_val", .mode = 0444, .debugfs_attr_name = 0 },
};

static int __init xring_k65b_b3c_live_probe_init(void)
{
	int passed = 0;
	const int total = 14;
	int val = 0, dummy = 1;
	bool eu = false;
	struct votable *v;
	struct battmngr_device *bdev, *found;
	struct kprobe kp = { .symbol_name = "kallsyms_lookup_name" };
	u8 big_raw[96];

	/* 1. mca_charge_mievent bounds & plug/time reporting */
	mca_charge_mievent_report(-1, &val, 1);
	mca_charge_mievent_report(63, &val, 1);
	mca_charge_mievent_report(CHARGE_DFX_PD_AUTH_FAILED, &dummy, 1);
	mca_charge_mievent_set_state(MIEVENT_STATE_END, CHARGE_DFX_PD_AUTH_FAILED);
	mca_charge_mievent_set_state(MIEVENT_STATE_END, -1);
	mca_charge_mievent_set_state(MIEVENT_STATE_END, 63);
	mca_charge_mievent_set_state(MIEVENT_STATE_PLUG, 0);
	passed++;

	/* 2. SG1 CP class pogo/keyboard KCFI indirect call + invalid role + NULL unreg */
	if (platform_class_cp_register_ops(0, &g_probe_cp_ops, &dummy) == 0 &&
	    platform_class_cp_set_pogo_plugin(0, true) == 0 &&
	    platform_class_cp_get_pogo_online(0, &val) == 0 && val == 1 &&
	    platform_class_cp_set_keyboard_plugin(0, true) == 0 &&
	    platform_class_cp_get_keyboard_plugin(0, &val) == 0 && val == 1 &&
	    platform_class_cp_register_ops(99, &g_probe_cp_ops, &dummy) != 0 &&
	    platform_class_cp_register_ops(0, NULL, NULL) == 0 &&
	    platform_class_cp_get_pogo_online(0, &val) != 0)
		passed++;
	else
		pr_err("K65B_B3C_LIVE_PROBE_FAIL check=2 cp_class\n");

	/* 3. SG1 buckchg / fg_ic / wireless / strategy_fg class round-trip */
	if (platform_class_buckchg_ops_register(0, &dummy, &g_probe_buck_ops) == 0 &&
	    platform_class_buckchg_ops_register(0, NULL, NULL) == 0 &&
	    platform_fg_ic_ops_register(0, &dummy, &g_probe_fg_ic_ops) == 0 &&
	    platform_fg_ic_ops_register(0, NULL, NULL) == 0 &&
	    platform_class_wireless_register_ops(0, &dummy, &g_probe_wls_ops) == 0 &&
	    platform_class_wireless_register_ops(0, NULL, NULL) == 0 &&
	    strategy_class_fg_ops_register(&dummy, &g_probe_fg_ops) == 0 &&
	    strategy_class_fg_ops_is_init_ok() == 1 &&
	    strategy_class_fg_ops_register(NULL, NULL) == 0 &&
	    strategy_class_fg_ops_is_init_ok() == -1)
		passed++;
	else
		pr_err("K65B_B3C_LIVE_PROBE_FAIL check=3 sg1_classes\n");

	/* 4. SG2 protocol_pd_class register / OOB port / NULL unreg */
	if (protocol_class_pd_register_ops(0, &g_probe_pd_ops, &dummy) == 0 &&
	    protocol_class_pd_register_ops(99, &g_probe_pd_ops, &dummy) != 0 &&
	    protocol_class_pd_register_ops(0, NULL, NULL) == 0)
		passed++;
	else
		pr_err("K65B_B3C_LIVE_PROBE_FAIL check=4 pd_class\n");

	/* 5. SG5 xm_utils battmngr_voter negative type + NULL callback vote_override */
	v = create_votable("B3C_BAD_TYPE", -1, NULL, NULL);
	if (IS_ERR(v)) {
		v = create_votable("B3C_PROBE_V", VOTE_MIN, NULL, NULL);
		if (!IS_ERR(v)) {
			int r1 = vote(v, "c1", true, 3000);
			int r2 = vote(v, "c2", true, 1500);
			int eff1 = get_effective_result(v);
			int r3 = vote_override(v, "ovr", true, 900);
			int eff2 = get_effective_result(v);
			int r4 = vote_override(v, "ovr", false, 0);
			int eff3 = get_effective_result(v);

			destroy_votable(v);
			if (r1 == 0 && r2 == 0 && eff1 == 1500 &&
			    r3 == 0 && eff2 == 900 && r4 == 0 && eff3 == 1500)
				passed++;
			else
				pr_err("K65B_B3C_LIVE_PROBE_FAIL check=5 voter eff=%d/%d/%d\n",
				       eff1, eff2, eff3);
		} else {
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=5 create VOTE_MIN failed\n");
		}
	} else {
		destroy_votable(v);
		pr_err("K65B_B3C_LIVE_PROBE_FAIL check=5 accepted negative type\n");
	}

	/* 6. SG5 xm_utils battmngr_device register / lookup / unregister */
	bdev = battmngr_device_register("b3c_probe_dev", NULL, &dummy, &g_probe_bm_ops, NULL);
	if (!IS_ERR_OR_NULL(bdev)) {
		found = get_adapter_by_name("b3c_probe_dev");
		if (found == bdev) {
			passed++;
		} else {
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=6 lookup mismatch\n");
		}
		if (found)
			put_device(&found->dev);
		battmngr_device_unregister(bdev);
	} else {
		pr_err("K65B_B3C_LIVE_PROBE_FAIL check=6 register failed\n");
	}

	/* 7. SG4 unprobed NULL guards + charger_partition fail-closed + smartchg unreg */
	g_probe_sc_ops.data = &dummy;
	if (mca_path_control_enable_gate(0x3, true) == -ENODEV &&
	    lpd_is_charging_limit() == 0 &&
	    connector_antiburn_is_triggered() == 0 &&
	    charger_partition_get_eu_model(&eu) != 0 &&
	    mca_smartchg_if_ops_register(NULL) == -1 &&
	    mca_smartchg_if_ops_register(&g_probe_sc_ops) == 0) {
		g_probe_sc_ops.data = NULL;
		if (mca_smartchg_if_ops_register(&g_probe_sc_ops) == 0)
			passed++;
		else
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=7 smartchg unreg\n");
	} else {
		pr_err("K65B_B3C_LIVE_PROBE_FAIL check=7 null guards\n");
	}

	/* 8. SG5 nanosic_platform bind + raw_data_inject oversize/NULL rejection + cb reg/unreg */
	memset(big_raw, 0x5a, sizeof(big_raw));
	g_pdev_nanosic = platform_device_register_simple("nanosic,platform", -1, NULL, 0);
	if (!IS_ERR_OR_NULL(g_pdev_nanosic)) {
		u8 ok_raw[16] = { 0 };
		int r_reg = Nanosic_charge_i2c_write_callback_register(mock_nano_i2c_write);
		int r_big = Nanosic_vendor_raw_data_inject(big_raw, sizeof(big_raw));
		int r_null = Nanosic_vendor_raw_data_inject(NULL, 4);
		int r_zero = Nanosic_vendor_raw_data_inject(ok_raw, 0);
		int r_ok = Nanosic_vendor_raw_data_inject(ok_raw, sizeof(ok_raw));
		int r_unreg = Nanosic_charge_i2c_write_callback_unregister();

		if (r_reg == 0 && r_big == -EINVAL && r_null == -EINVAL &&
		    r_zero == -EINVAL && r_ok == 0 && r_unreg == 0)
			passed++;
		else
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=8 nanosic rc=%d/%d/%d/%d/%d/%d\n",
			       r_reg, r_big, r_null, r_zero, r_ok, r_unreg);
	} else {
		pr_err("K65B_B3C_LIVE_PROBE_FAIL check=8 nanosic pdev\n");
	}

	/* 9. SG6 kprobe kallsyms_lookup_name live KCFI call + xr_kdump no-DT -ENODEV guard */
	if (register_kprobe(&kp) == 0) {
		unsigned long (*fn)(const char *) = (unsigned long (*)(const char *))kp.addr;
		unsigned long text_addr = fn ? fn("_text") : 0;

		unregister_kprobe(&kp);
		g_pdev_kdump = platform_device_register_simple("xr_kdump", -1, NULL, 0);
		if (text_addr != 0 && !IS_ERR_OR_NULL(g_pdev_kdump) &&
		    !g_pdev_kdump->dev.driver)
			passed++;
		else
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=9 kdump drv=%p text=0x%lx\n",
			       IS_ERR_OR_NULL(g_pdev_kdump) ? NULL : g_pdev_kdump->dev.driver,
			       text_addr);
	} else {
		pr_err("K65B_B3C_LIVE_PROBE_FAIL check=9 kprobe\n");
	}

	/* 10. Bind smart_charge + strategy_pd_auth for live userspace destructive tests */
	g_pdev_smartchg = platform_device_register_simple("smart_charge", -1, NULL, 0);
	g_pdev_pd_auth = platform_device_register_simple("strategy_pd_auth", -1, NULL, 0);
	if (!IS_ERR_OR_NULL(g_pdev_smartchg) && g_pdev_smartchg->dev.driver &&
	    !IS_ERR_OR_NULL(g_pdev_pd_auth) && g_pdev_pd_auth->dev.driver) {
		mca_smartchg_set_board_temp(345);
		mca_smartchg_set_scene(2);
		if (mca_smartchg_get_board_temp() == 345)
			passed++;
		else
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=10 board_temp=%d\n",
			       mca_smartchg_get_board_temp());
	} else {
		pr_err("K65B_B3C_LIVE_PROBE_FAIL check=10 smartchg=%p pd_auth=%p\n",
		       IS_ERR_OR_NULL(g_pdev_smartchg) ? NULL : g_pdev_smartchg->dev.driver,
		       IS_ERR_OR_NULL(g_pdev_pd_auth) ? NULL : g_pdev_pd_auth->dev.driver);
	}

	/* 11. R3: business_battery 2x bind/unbind (regression for devm_power_supply double-free panic) */
	{
		int round_ok = 1;

		for (int r = 0; r < 2; r++) {
			struct platform_device *pb =
				platform_device_register_simple("business_battery", -1, NULL, 0);

			if (IS_ERR_OR_NULL(pb) || !pb->dev.driver) {
				round_ok = 0;
				if (!IS_ERR_OR_NULL(pb))
					platform_device_unregister(pb);
				break;
			}
			platform_device_unregister(pb);
		}
		if (round_ok)
			passed++;
		else
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=11 business_battery bind/unbind\n");
	}

	/* 12. R3: strategy_buckchg_class bind/unbind destroys all 11 votables cleanly */
	{
		struct platform_device *ps =
			platform_device_register_simple("strategy_buckchg_class", -1, NULL, 0);
		bool had_v = false, gone_v = false;

		if (!IS_ERR_OR_NULL(ps) && ps->dev.driver) {
			had_v = (mca_find_votable("chg_enable") != NULL &&
				 mca_find_votable("buck_9v_ich") != NULL);
			platform_device_unregister(ps);
			gone_v = (mca_find_votable("chg_enable") == NULL &&
				  mca_find_votable("buck_9v_ich") == NULL &&
				  mca_find_votable("term_curr") == NULL);
		} else if (!IS_ERR_OR_NULL(ps)) {
			platform_device_unregister(ps);
		}
		if (had_v && gone_v)
			passed++;
		else
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=12 buckchg had=%d gone=%d\n",
			       had_v, gone_v);
	}

	/* 13. R3: protocol_pd_class 2x bind/unbind (ops NULL-unreg + sysfs removal) & debugfs group teardown */
	{
		bool ok13 = true;

		for (int r = 0; r < 2; r++) {
			struct platform_device *pp =
				platform_device_register_simple("protocol_pd_class", -1, NULL, 0);

			if (IS_ERR_OR_NULL(pp) || !pp->dev.driver) {
				ok13 = false;
				if (!IS_ERR_OR_NULL(pp))
					platform_device_unregister(pp);
				break;
			}
			platform_device_unregister(pp);
		}
		if (protocol_class_register_ops(ADAPTER_PROTOCOL_PD, NULL, &dummy) == 0)
			ok13 = false;
		if (protocol_class_register_ops(ADAPTER_PROTOCOL_PD, NULL, NULL) != 0)
			ok13 = false;
		if (mca_debugfs_create_group("b3c_probe_dbg", NULL, 0, NULL) != -EINVAL)
			ok13 = false;
		if (mca_debugfs_create_group("b3c_probe_dbg", g_probe_dbg_attrs,
					     ARRAY_SIZE(g_probe_dbg_attrs), &dummy) != 0 ||
		    mca_debugfs_create_group("b3c_probe_dbg", NULL, 0, &dummy) != 0)
			ok13 = false;
		if (ok13)
			passed++;
		else
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=13 pd_class/debugfs teardown\n");
	}

	/* 14. R3: xm_charger NULL chg_feature on PD_VERIFED + NULL guards + OS4 enum BUILD_BUG_ON */
	{
		struct xm_charger fake_chg;
		struct xm_charger *saved = g_xm_charger;
		struct battmngr_notify n;
		int r_null_pd, r_null_mc, r_null_cp, r_ver;

		BUILD_BUG_ON(USBPD_UVDM_CMD_INIT != 50);
		BUILD_BUG_ON(USBPD_UVDM_CMD_NAK != 100);
		BUILD_BUG_ON(USBPD_UVDM_REQUEST_PD_DR != 200);
		BUILD_BUG_ON(USBPD_UVDM_RESET_VSAFE0V != 255);
		BUILD_BUG_ON(XM_CHARGER_TYPE_PD != 10);
		BUILD_BUG_ON(XM_CHARGER_TYPE_PPS != 11);
		BUILD_BUG_ON(XM_CHARGER_TYPE_PD_VERIFY != 12);
		BUILD_BUG_ON(XM_CHARGER_TYPE_POGO != 16);
		BUILD_BUG_ON(MCA_EVENT_WIRELESS_DISCONNECT != 2);
		BUILD_BUG_ON(MCA_EVENT_WIRELESS_CONNECT != 3);
		BUILD_BUG_ON(MCA_EVENT_CID_DISCONNECT != 7);
		BUILD_BUG_ON(MCA_EVENT_CHARGE_CANCEL_MONITOR_WORK != 10);
		BUILD_BUG_ON(MCA_EVENT_CHARGE_VERIFY_PROCESS_END != 11);
		BUILD_BUG_ON(MCA_EVENT_THERMAL_BOARD_TEMP_CHANGE != 65);
		BUILD_BUG_ON(MCA_EVENT_USB_SUSPEND != 73);
		BUILD_BUG_ON(STRATEGY_STATUS_TYPE_CHARGING != 1);
		BUILD_BUG_ON(STRATEGY_STATUS_TYPE_QC_TYPE != 3);
		BUILD_BUG_ON(STRATEGY_STATUS_TYPE_POWER_MAX != 8);
		BUILD_BUG_ON(POWER_SUPPLY_TYPE_USB_HVDCP != 20);
		BUILD_BUG_ON(POWER_SUPPLY_TYPE_USB_FLOAT != 23);

		memset(&fake_chg, 0, sizeof(fake_chg));
		memset(&n, 0, sizeof(n));
		r_null_pd = charger_process_event_pd(NULL);
		r_null_mc = charger_process_event_mainchg(NULL);
		r_null_cp = charger_process_event_cp(NULL);
		g_xm_charger = &fake_chg;
		n.pd_msg.msg_type = BATTMNGR_MSG_PD_VERIFED;
		r_ver = charger_process_event_pd(&n);
		g_xm_charger = saved;
		if (r_null_pd == -EINVAL && r_null_mc == -EINVAL &&
		    r_null_cp == -EINVAL && r_ver == 0)
			passed++;
		else
			pr_err("K65B_B3C_LIVE_PROBE_FAIL check=14 xm_charger rc=%d/%d/%d/%d\n",
			       r_null_pd, r_null_mc, r_null_cp, r_ver);
	}

	if (passed != total) {
		cleanup_pdevs();
		pr_err("K65B_B3C_LIVE_PROBE_FAIL checks=%d/%d\n", passed, total);
		return -EINVAL;
	}

	pr_info("K65B_B3C_LIVE_PROBE_PASS checks=%d/%d\n", passed, total);
	return 0;
}

static void __exit xring_k65b_b3c_live_probe_exit(void)
{
	cleanup_pdevs();
	pr_info("K65B_B3C_LIVE_PROBE_EXIT ok\n");
}

module_init(xring_k65b_b3c_live_probe_init);
module_exit(xring_k65b_b3c_live_probe_exit);

MODULE_DESCRIPTION("Live cross-module probe for XRING O1 K-6.5b-Batch3C");
MODULE_LICENSE("GPL");
