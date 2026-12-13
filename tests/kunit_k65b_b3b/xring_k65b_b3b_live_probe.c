// SPDX-License-Identifier: GPL-2.0-only
/*
 * Isolated QEMU-only live cross-module API & negative-boundary probe for
 * K-6.5b-Batch3B modules (NEVER shipped in production outputs).
 */
#include <linux/err.h>
#include <linux/hwid.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <miev/mievent.h>
#include <mca/common/mca_charge_interface.h>
#include <mca/common/mca_event.h>
#include <mca/common/mca_hwid.h>
#include <mca/common/mca_panel.h>
#include <mca/common/mca_voter.h>
#include <mca/platform/platform_loadsw_class.h>
#include <mca/platform/platform_sc6601a_cid_class.h>
#include <mca/protocol/protocol_class.h>
#include <mca/strategy/strategy_class.h>
#include "millet.h"

static int g_panel_cb_hits;
static int g_panel_cb_val;

static int probe_panel_cb(struct notifier_block *nb, unsigned long ev, void *data)
{
	if (ev == MCA_EVENT_PANEL_HBM_STATE_CHANGE && data) {
		g_panel_cb_hits++;
		g_panel_cb_val = *(int *)data;
	}
	return NOTIFY_OK;
}

static struct notifier_block g_probe_nb = {
	.notifier_call = probe_panel_cb,
};

static int __init k65b_b3b_live_probe_init(void)
{
	const struct mca_hwid *mh;
	struct misight_mievent *ev;
	struct mca_votable *v;
	int hbm = 1;
	int eff;
	bool cid_st = false;
	int checks = 0;

	/* 1. hwid + mca_hwid live chain */
	if (!product_name_get() || !get_hw_version())
		return -EINVAL;
	(void)get_hw_id_value();
	(void)get_hw_version_platform();
	(void)get_hw_country_version();
	mh = mca_get_hwid_info();
	if (!mh || !mh->product_name) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: mca_get_hwid_info returned NULL\n");
		return -EINVAL;
	}
	checks++;

	/* 2. miev live event alloc/add/write/destroy + NULL negative guard */
	ev = cdev_tevent_alloc(909001004);
	if (!ev) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: cdev_tevent_alloc failed\n");
		return -ENOMEM;
	}
	cdev_tevent_add_int(ev, "probeCode", 42);
	cdev_tevent_add_str(ev, "probeKey", "ok");
	cdev_tevent_add_str(ev, NULL, "ignored");
	cdev_tevent_write(ev);
	cdev_tevent_destroy(ev);
	cdev_tevent_destroy(NULL);
	checks++;

	/* 3. mca_event live notifier roundtrip (MCA_EVENT_TYPE_PANEL=8, HBM=68) */
	g_panel_cb_hits = 0;
	g_panel_cb_val = 0;
	if (mca_event_block_notify_register(MCA_EVENT_TYPE_PANEL, &g_probe_nb))
		return -EINVAL;
	mca_event_block_notify(MCA_EVENT_TYPE_PANEL, MCA_EVENT_PANEL_HBM_STATE_CHANGE, &hbm);
	mca_event_block_notify_unregister(MCA_EVENT_TYPE_PANEL, &g_probe_nb);
	if (g_panel_cb_hits != 1 || g_panel_cb_val != 1) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: mca_event hits=%d val=%d\n",
		       g_panel_cb_hits, g_panel_cb_val);
		return -EIO;
	}
	/* Out-of-range event type, NULL nb, and negative/oversize uevent len must fail closed */
	if (mca_event_block_notify_register(MCA_EVENT_TYPE_END + 5, &g_probe_nb) != -EINVAL ||
	    mca_event_block_notify_register(MCA_EVENT_TYPE_PANEL, NULL) != -EINVAL) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: mca_event invalid register did not return -EINVAL\n");
		return -EINVAL;
	}
	{
		struct mca_event_notify_data bad_neg = { .event = "X", .event_len = -1 };
		struct mca_event_notify_data bad_big = { .event = "X", .event_len = MCA_EVENT_NOTIFY_SIZE };

		mca_event_report_uevent(&bad_neg);
		mca_event_report_uevent(&bad_big);
	}
	checks++;

	/* 4. mca_common (mca_voter) live MIN election + negative type rejection */
	v = mca_create_votable("b3b_bad_type", -1, NULL, 0, NULL);
	if (!IS_ERR(v)) {
		mca_destroy_votable(v);
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: negative votable_type accepted\n");
		return -EINVAL;
	}
	v = mca_create_votable("b3b_probe_min", MCA_VOTE_MIN, NULL, 5000, NULL);
	if (IS_ERR_OR_NULL(v)) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: mca_create_votable failed\n");
		return -ENOMEM;
	}
	mca_vote(v, "client_a", true, 3000);
	mca_vote(v, "client_b", true, 1500);
	eff = mca_get_effective_result(v);
	mca_destroy_votable(v);
	if (eff != 1500) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: voter eff=%d != 1500\n", eff);
		return -EIO;
	}
	checks++;

	/* 5. MCA platform/protocol/strategy/charge_if/panel negative guards */
	if (platform_class_loadsw_register_ops(99, NULL, NULL) == 0) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: loadsw invalid register succeeded\n");
		return -EINVAL;
	}
	(void)platform_class_buckchg_ops_get_cid_status(0, &cid_st);
	if (mca_charge_if_ops_register(NULL) == 0) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: charge_if NULL register succeeded\n");
		return -EINVAL;
	}
	if (protocol_class_register_ops(99, NULL, NULL) == 0) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: protocol invalid register succeeded\n");
		return -EINVAL;
	}
	(void)mca_panel_get_screen_state();
	(void)mca_panel_get_hbm_state();
	checks++;

	/* 6. millet NULL data/sk negative guard (regression test for crash fix) */
	if (millet_sendto_user(current, NULL, NULL) != RET_ERR) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: millet_sendto_user(NULL) did not fail\n");
		return -EINVAL;
	}
	if (millet_sendmsg((enum MILLET_TYPE)99, current, NULL) != RET_ERR) {
		pr_err("K65B_B3B_LIVE_PROBE_FAIL: millet_sendmsg(99) did not fail\n");
		return -EINVAL;
	}
	checks++;

	pr_info("K65B_B3B_LIVE_PROBE_PASS checks=%d/6\n", checks);
	return 0;
}

static void __exit k65b_b3b_live_probe_exit(void)
{
	pr_info("K65B_B3B_LIVE_PROBE_EXIT\n");
}

module_init(k65b_b3b_live_probe_init);
module_exit(k65b_b3b_live_probe_exit);

MODULE_DESCRIPTION("Isolated QEMU-only live probe for K-6.5b-Batch3B");
MODULE_LICENSE("GPL");
