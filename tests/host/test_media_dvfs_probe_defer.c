/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Real-source host C unit tests for patch 0051 (xr-media-hw-dvs.c):
 * Verifies devm_clk_get -EPROBE_DEFER/-ENOENT/-ENOMEM/NULL error propagation,
 * link_clock_num bounds check, DVS_CHANNEL / deferred DVS_MEDIAxBUS preflight
 * retry without partial-list UAF, intentional unpopulated mediabus compatibility,
 * and strict preservation of 4-slot struct dvfs_vote_ops & exported APIs.
 */
#include "media_dvfs_host_shim.h"

/* Pull in real headers from staged xring-modules clk tree */
#include "clk/xr-dvfs-vote.h"
#include "xr-common-hw-dvs.h"
#include "xr-dvs-ctrl.h"
#include <soc/xring/xr-clk-provider.h>

struct mock_host_env g_mock_env;

/* Stubs for external xring-modules symbols called by xr-media-hw-dvs.c */
int dvs_is_low_temperature(const struct dvs_config *const dvs_cfg)
{
	(void)dvs_cfg;
	return NORMAL_TEMPRATURE;
}

void dvs_per_vote_record(const struct dvs_channel *const dvs_channel,
			 const struct dvs_config *const dvs_cfg)
{
	(void)dvs_channel;
	(void)dvs_cfg;
}

int dvs_get_base(const struct device_node *const np, void __iomem **base)
{
	(void)np;
	if (g_mock_env.dvs_base_rc)
		return g_mock_env.dvs_base_rc;
	*base = (void __iomem *)g_mock_env.fake_reg;
	return 0;
}

int dvs_write_no_wait_ack(struct dvs_hw *hw, uint8_t data)
{
	(void)hw;
	(void)data;
	return 0;
}

int dvs_get_cur_volt(struct dvs_hw *hw, uint8_t *data)
{
	(void)hw;
	*data = 60;
	return 0;
}

int dvs_wait_ack(struct dvs_hw *hw)
{
	(void)hw;
	return 0;
}

irqreturn_t dvs_timeout_interrupt_handle(int irq, void *dev)
{
	(void)irq;
	(void)dev;
	return IRQ_HANDLED;
}

int dvfs_vote_register(struct dvfs_volt_vote *vote_inst)
{
	if (g_mock_env.dvfs_vote_register_rc)
		return g_mock_env.dvfs_vote_register_rc;
	if (g_mock_env.dvfs_vote_register_calls < 16)
		g_mock_env.registered_votes[g_mock_env.dvfs_vote_register_calls] = vote_inst;
	g_mock_env.dvfs_vote_register_calls++;
	return 0;
}

bool is_media_dvfs_ft_on(void)
{
	return true;
}

/* Include actual patched driver source directly */
#include "xr-media-hw-dvs.c"

/* Test helper machinery */
static int g_checks_run;

#define CHECK(cond) do { \
	g_checks_run++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

static struct clk g_clk_dm0 = { .name = "dm0_clock", .rate = 400000000UL };
static struct clk g_clk_dm1 = { .name = "dm1_clock", .rate = 600000000UL };
static struct clk g_clk_dm2 = { .name = "dm2_clock", .rate = 800000000UL };

static int g_clk_policy_mode;
/*
 * policy_mode:
 *   0: all dm*_clock succeed
 *   1: dm0_clock returns ERR_PTR(-EPROBE_DEFER)
 *   2: dm1_clock returns ERR_PTR(-EPROBE_DEFER), dm0 succeeds
 *   3: dm0_clock returns ERR_PTR(-ENOENT)
 *   4: dm0_clock returns ERR_PTR(-ENOMEM)
 *   5: dm0_clock returns NULL
 */
static struct clk *mock_clk_cb(struct device *dev, const char *id)
{
	(void)dev;
	switch (g_clk_policy_mode) {
	case 0:
		if (strcmp(id, "dm0_clock") == 0) return &g_clk_dm0;
		if (strcmp(id, "dm1_clock") == 0) return &g_clk_dm1;
		if (strcmp(id, "dm2_clock") == 0) return &g_clk_dm2;
		return (struct clk *)ERR_PTR(-ENOENT);
	case 1:
		return (struct clk *)ERR_PTR(-EPROBE_DEFER);
	case 2:
		if (strcmp(id, "dm0_clock") == 0) return &g_clk_dm0;
		return (struct clk *)ERR_PTR(-EPROBE_DEFER);
	case 3:
		return (struct clk *)ERR_PTR(-ENOENT);
	case 4:
		return (struct clk *)ERR_PTR(-ENOMEM);
	case 5:
		return NULL;
	default:
		return (struct clk *)ERR_PTR(-EINVAL);
	}
}

static void dt_add_u32(struct device_node *np, const char *name, u32 val)
{
	struct mock_dt_prop *p = &np->props[np->prop_cnt++];
	p->name = name;
	p->kind = 1;
	p->arr[0] = val;
	p->arr_len = 1;
}

static void dt_add_u32_arr(struct device_node *np, const char *name, const u32 *vals, size_t n)
{
	struct mock_dt_prop *p = &np->props[np->prop_cnt++];
	p->name = name;
	p->kind = 1;
	memcpy(p->arr, vals, n * sizeof(u32));
	p->arr_len = n;
}

static void dt_add_str(struct device_node *np, const char *name, const char *val)
{
	struct mock_dt_prop *p = &np->props[np->prop_cnt++];
	p->name = name;
	p->kind = 2;
	p->str = val;
}

static void reset_driver_globals(struct device *devs[], size_t ndevs)
{
	for (size_t i = 0; i < ndevs; i++) {
		if (devs[i])
			mock_devres_release_all(devs[i]);
	}
	g_max_chan_num = 0;
	g_dvs_cfg = NULL;
	memset(g_mediabus_cfg, 0, sizeof(g_mediabus_cfg));
	memset(g_dvs_channels, 0, sizeof(g_dvs_channels));
	g_dvs_mntn = NULL;
	g_mediabus_deferred_mask = 0;
	g_media_dvs_dbgfs = NULL;
	memset(&g_mock_env, 0, sizeof(g_mock_env));
	g_mock_env.clk_get_cb = mock_clk_cb;
	g_clk_policy_mode = 0;
}

static struct device_node make_mediabus_node(const char *name, u32 bus_id, u32 link_num)
{
	struct device_node np;
	static const u32 tbl0[3] = { 400000, 600000, 800000 };
	static const u32 tbl1[3] = { 200000, 300000, 400000 };
	static const u32 tbl2[3] = { 300000, 450000, 600000 };
	memset(&np, 0, sizeof(np));
	np.name = name;
	dt_add_u32(&np, "xring,mediabus_id", bus_id);
	dt_add_u32(&np, "xring,link_clock_num", link_num);
	dt_add_u32(&np, "xring,mediabus-lowtemp-volt-level", 1);
	if (link_num >= 1) dt_add_u32_arr(&np, "xring,mediabus-clock0-freq-tbl", tbl0, 3);
	if (link_num >= 2) dt_add_u32_arr(&np, "xring,mediabus-clock1-freq-tbl", tbl1, 3);
	if (link_num >= 3) dt_add_u32_arr(&np, "xring,mediabus-clock2-freq-tbl", tbl2, 3);
	if (link_num >= 4) dt_add_u32_arr(&np, "xring,mediabus-clock3-freq-tbl", tbl2, 3);
	return np;
}

static struct device_node make_channel_node(void)
{
	struct device_node np;
	static const u32 rec0[3] = { 0x790, 0x03, 0x00 };
	static const u32 rec1[3] = { 0x790, 0x0c, 0x02 };
	static const u32 rec2[3] = { 0x790, 0x30, 0x04 };
	static const u32 rec3[3] = { 0x790, 0xc0, 0x06 };
	memset(&np, 0, sizeof(np));
	np.name = "dvs_media_channel";
	dt_add_u32(&np, "xring,channel-num", 4);
	dt_add_u32_arr(&np, "xring,ch0-record-reg", rec0, 3);
	dt_add_u32_arr(&np, "xring,ch1-record-reg", rec1, 3);
	dt_add_u32_arr(&np, "xring,ch2-record-reg", rec2, 3);
	dt_add_u32_arr(&np, "xring,ch3-record-reg", rec3, 3);
	return np;
}

static struct device_node make_vote_child(const char *nm, u32 id, u32 ch, u32 bus)
{
	struct device_node np;
	memset(&np, 0, sizeof(np));
	np.name = nm;
	dt_add_str(&np, "mediavote-output-names", nm);
	dt_add_u32(&np, "mediavote-poll-id", id);
	dt_add_u32(&np, "mediavote-poll-channel", ch);
	dt_add_u32(&np, "mediavote-poll-mediabus", bus);
	return np;
}

static int run_probe(struct platform_device *pdev, struct device_node *np, enum media_dvs_dev t)
{
	pdev->name = np->name;
	pdev->dev.init_name = np->name;
	pdev->dev.of_node = np;
	pdev->dev.match_data = (const void *)(uintptr_t)t;
	int rc = media_dvs_probe(pdev);
	if (rc < 0)
		mock_devres_release_all(&pdev->dev);
	return rc;
}

/* Suite 1: -EPROBE_DEFER propagation on dm0 & dm1 clocks + deferred mask tracking */
static void test_eprobe_defer_propagation(void)
{
	struct platform_device pd_bus1 = { 0 }, pd_bus2 = { 0 };
	struct device *devs[] = { &pd_bus1.dev, &pd_bus2.dev };
	reset_driver_globals(devs, 2);

	struct device_node np1 = make_mediabus_node("dvs_media1bus", MEDIA1_BUS, 2);
	struct device_node np2 = make_mediabus_node("dvs_media2bus", MEDIA2_BUS, 3);

	/* dm0 fails with -EPROBE_DEFER */
	g_clk_policy_mode = 1;
	int rc = run_probe(&pd_bus1, &np1, DVS_MEDIA1BUS);
	CHECK(rc == -EPROBE_DEFER);
	CHECK(g_mediabus_cfg[MEDIA1_BUS] == NULL);
	CHECK((g_mediabus_deferred_mask & BIT(MEDIA1_BUS)) != 0);
	CHECK(g_mock_env.clkerr_calls == 0);
	CHECK(g_mock_env.dev_dbg_calls == 1);

	/* dm0 succeeds, dm1 fails with -EPROBE_DEFER */
	g_clk_policy_mode = 2;
	rc = run_probe(&pd_bus2, &np2, DVS_MEDIA2BUS);
	CHECK(rc == -EPROBE_DEFER);
	CHECK(g_mediabus_cfg[MEDIA2_BUS] == NULL);
	CHECK((g_mediabus_deferred_mask & BIT(MEDIA2_BUS)) != 0);
	CHECK(g_mock_env.clkerr_calls == 0);
	CHECK(g_mock_env.dev_dbg_calls == 2);

	/* Clocks become available -> re-probe succeeds and clears deferred mask */
	g_clk_policy_mode = 0;
	CHECK(run_probe(&pd_bus1, &np1, DVS_MEDIA1BUS) == 0);
	CHECK(run_probe(&pd_bus2, &np2, DVS_MEDIA2BUS) == 0);
	CHECK(g_mediabus_cfg[MEDIA1_BUS] != NULL);
	CHECK(g_mediabus_cfg[MEDIA2_BUS] != NULL);
	CHECK(g_mediabus_deferred_mask == 0UL);
	CHECK(g_mediabus_cfg[MEDIA1_BUS]->bus_clk[0] == &g_clk_dm0);
	CHECK(g_mediabus_cfg[MEDIA2_BUS]->bus_clk[2] == &g_clk_dm2);

	reset_driver_globals(devs, 2);
}

/* Suite 2: DVS_VOTE defers safely before DVS_CHANNEL & while DVS_MEDIAxBUS deferred; 0 partial list UAF */
static void test_vote_defer_and_full_retry(void)
{
	struct platform_device pd_chan = { 0 }, pd_b1 = { 0 }, pd_b2 = { 0 }, pd_vote = { 0 };
	struct device *devs[] = { &pd_chan.dev, &pd_b1.dev, &pd_b2.dev, &pd_vote.dev };
	reset_driver_globals(devs, 4);

	struct device_node np_ch = make_channel_node();
	struct device_node np_b1 = make_mediabus_node("dvs_media1bus", MEDIA1_BUS, 2);
	struct device_node np_b2 = make_mediabus_node("dvs_media2bus", MEDIA2_BUS, 3);
	struct device_node children[7] = {
		make_vote_child("clk_dpucore0_vt", 1, 0, 0),
		make_vote_child("clk_dpuveu_vt", 2, 0, 0),
		make_vote_child("clk_vdec_vt", 3, 1, 0),
		make_vote_child("clk_isp_func1_vt", 4, 2, 1),
		make_vote_child("clk_isp_func2_vt", 5, 2, 1),
		make_vote_child("clk_isp_func3_vt", 6, 2, 1),
		make_vote_child("clk_venc_vt", 7, 3, 1),
	};
	struct device_node np_vote = { .name = "mediadvs_vote" };
	for (size_t i = 0; i < 7; i++)
		np_vote.children[np_vote.child_cnt++] = &children[i];

	/* 2A: DVS_VOTE probed before DVS_CHANNEL -> returns -EPROBE_DEFER without NULL deref or list_add */
	CHECK(run_probe(&pd_vote, &np_vote, DVS_VOTE) == -EPROBE_DEFER);
	CHECK(g_mock_env.dvfs_vote_register_calls == 0);
	for (size_t i = 0; i < 7; i++)
		CHECK(children[i].refcount == 0);

	/* Probe DVS_CHANNEL; bus1 succeeds, bus2 defers on dm1 */
	CHECK(run_probe(&pd_chan, &np_ch, DVS_CHANNEL) == 0);
	g_clk_policy_mode = 0;
	CHECK(run_probe(&pd_b1, &np_b1, DVS_MEDIA1BUS) == 0);
	g_clk_policy_mode = 2;
	CHECK(run_probe(&pd_b2, &np_b2, DVS_MEDIA2BUS) == -EPROBE_DEFER);

	/* 2B: DVS_VOTE probes while bus2 is deferred -> children 0..2 MUST NOT be partially registered! */
	CHECK(run_probe(&pd_vote, &np_vote, DVS_VOTE) == -EPROBE_DEFER);
	CHECK(g_mock_env.dvfs_vote_register_calls == 0);
	CHECK(g_dvs_channels[0]->chan_list.next == &g_dvs_channels[0]->chan_list);
	CHECK(g_mediabus_cfg[MEDIA1_BUS]->mediabus_list.next == &g_mediabus_cfg[MEDIA1_BUS]->mediabus_list);
	for (size_t i = 0; i < 7; i++)
		CHECK(children[i].refcount == 0);

	/* 2C: bus2 clocks arrive -> bus2 & vote both probe cleanly, all 7 OS4 nodes registered */
	g_clk_policy_mode = 0;
	CHECK(run_probe(&pd_b2, &np_b2, DVS_MEDIA2BUS) == 0);
	CHECK(run_probe(&pd_vote, &np_vote, DVS_VOTE) == 0);
	CHECK(g_mock_env.dvfs_vote_register_calls == 7);
	for (size_t i = 0; i < 7; i++)
		CHECK(children[i].refcount == 0);

	reset_driver_globals(devs, 4);
}

/* Suite 3: Preserve -ENOENT, -ENOMEM, NULL->-EINVAL, and clear bus_clk[i] to NULL */
static void test_non_defer_clk_errors_preserved(void)
{
	struct platform_device pd = { 0 };
	struct device *devs[] = { &pd.dev };
	reset_driver_globals(devs, 1);
	struct device_node np = make_mediabus_node("dvs_media1bus", MEDIA1_BUS, 2);

	g_clk_policy_mode = 3; /* -ENOENT */
	CHECK(run_probe(&pd, &np, DVS_MEDIA1BUS) == -ENOENT);
	CHECK(g_mediabus_deferred_mask == 0UL);
	CHECK(g_mock_env.clkerr_calls >= 1);

	g_clk_policy_mode = 4; /* -ENOMEM */
	CHECK(run_probe(&pd, &np, DVS_MEDIA1BUS) == -ENOMEM);
	CHECK(g_mediabus_deferred_mask == 0UL);

	g_clk_policy_mode = 5; /* NULL */
	CHECK(run_probe(&pd, &np, DVS_MEDIA1BUS) == -EINVAL);
	CHECK(g_mediabus_deferred_mask == 0UL);

	/* Also verify link_clock_per_init clears bus_clk[0] to NULL directly */
	struct clock_mediabus mb = { 0 };
	g_clk_policy_mode = 1;
	pd.dev.of_node = &np;
	CHECK(link_clock_per_init(&pd.dev, &mb, 0) == -EPROBE_DEFER);
	CHECK(mb.bus_clk[0] == NULL);

	reset_driver_globals(devs, 1);
}

/* Suite 4: Bounds check link_clock_num > MEDIA_LINK_CLK_NUM (3) & vote DT bounds */
static void test_link_clock_num_and_vote_bounds(void)
{
	struct platform_device pd = { 0 }, pd_ch = { 0 }, pd_vote = { 0 };
	struct device *devs[] = { &pd.dev, &pd_ch.dev, &pd_vote.dev };
	reset_driver_globals(devs, 3);

	/* link_clock_num = 4 > 3 must fail -EINVAL with 0 devm_clk_get calls (no OOB array write) */
	struct device_node np_oob = make_mediabus_node("dvs_media_oob", MEDIA1_BUS, 4);
	CHECK(run_probe(&pd, &np_oob, DVS_MEDIA1BUS) == -EINVAL);
	CHECK(g_mock_env.devm_clk_get_calls == 0);

	/* Invalid mediabus_id in DVS_VOTE child returns -EINVAL in preflight */
	struct device_node np_ch = make_channel_node();
	CHECK(run_probe(&pd_ch, &np_ch, DVS_CHANNEL) == 0);
	struct device_node bad_child = make_vote_child("bad_bus_child", 1, 0, MEDIABUS_MAX);
	struct device_node np_vbad = { .name = "mediadvs_vote", .children = { &bad_child }, .child_cnt = 1 };
	CHECK(run_probe(&pd_vote, &np_vbad, DVS_VOTE) == -EINVAL);
	CHECK(bad_child.refcount == 0);
	CHECK(g_mock_env.dvfs_vote_register_calls == 0);

	reset_driver_globals(devs, 3);
}

/* Suite 5: Deliberately disabled mediabus (never deferred) keeps original skip-and-return-0 behavior */
static void test_disabled_non_deferred_mediabus_compat(void)
{
	struct platform_device pd_ch = { 0 }, pd_b1 = { 0 }, pd_vote = { 0 };
	struct device *devs[] = { &pd_ch.dev, &pd_b1.dev, &pd_vote.dev };
	reset_driver_globals(devs, 3);

	struct device_node np_ch = make_channel_node();
	struct device_node np_b1 = make_mediabus_node("dvs_media1bus", MEDIA1_BUS, 2);
	struct device_node c0 = make_vote_child("clk_dpucore0_vt", 1, 0, MEDIA1_BUS);
	struct device_node c1 = make_vote_child("clk_venc_vt", 7, 3, MEDIA2_BUS); /* MEDIA2_BUS disabled */
	struct device_node np_v = { .name = "mediadvs_vote", .children = { &c0, &c1 }, .child_cnt = 2 };

	CHECK(run_probe(&pd_ch, &np_ch, DVS_CHANNEL) == 0);
	CHECK(run_probe(&pd_b1, &np_b1, DVS_MEDIA1BUS) == 0);
	CHECK(run_probe(&pd_vote, &np_v, DVS_VOTE) == 0);
	CHECK(g_mock_env.dvfs_vote_register_calls == 1);
	CHECK(g_mock_env.registered_votes[0]->dev_id == 1);
	reset_driver_globals(devs, 3);

	/* Permanent error (-ENOENT) on bus2 also clears deferred mask so vote doesn't spin forever */
	struct platform_device pd_b2 = { 0 }, pd_v2 = { 0 };
	struct device *devs2[] = { &pd_ch.dev, &pd_b1.dev, &pd_b2.dev, &pd_v2.dev };
	reset_driver_globals(devs2, 4);
	struct device_node np_b2 = make_mediabus_node("dvs_media2bus", MEDIA2_BUS, 3);
	CHECK(run_probe(&pd_ch, &np_ch, DVS_CHANNEL) == 0);
	CHECK(run_probe(&pd_b1, &np_b1, DVS_MEDIA1BUS) == 0);
	g_clk_policy_mode = 1;
	CHECK(run_probe(&pd_b2, &np_b2, DVS_MEDIA2BUS) == -EPROBE_DEFER);
	g_clk_policy_mode = 3;
	CHECK(run_probe(&pd_b2, &np_b2, DVS_MEDIA2BUS) == -ENOENT);
	CHECK((g_mediabus_deferred_mask & BIT(MEDIA2_BUS)) == 0);
	CHECK(run_probe(&pd_v2, &np_v, DVS_VOTE) == 0);
	CHECK(g_mock_env.dvfs_vote_register_calls == 1);

	reset_driver_globals(devs2, 4);
}

/* Suite 6: DVS_CHANNEL unready defers DVS_VOTE cleanly without NULL deref */
static void test_vote_defers_when_channel_unready(void)
{
	struct platform_device pd_vote = { 0 };
	struct device *devs[] = { &pd_vote.dev };
	reset_driver_globals(devs, 1);

	struct device_node child = make_vote_child("clk_dpucore0_vt", 1, 0, MEDIA1_BUS);
	struct device_node np_v = { .name = "mediadvs_vote", .children = { &child }, .child_cnt = 1 };

	CHECK(run_probe(&pd_vote, &np_v, DVS_VOTE) == -EPROBE_DEFER);
	CHECK(g_mock_env.dvfs_vote_register_calls == 0);
	CHECK(child.refcount == 0);
	reset_driver_globals(devs, 1);
}

/* Suite 7: Malformed child / boundary channel_id rejected cleanly in preflight */
static void test_vote_preflight_channel_bounds(void)
{
	struct platform_device pd_vote = { 0 };
	struct device *devs[] = { &pd_vote.dev };
	reset_driver_globals(devs, 1);

	struct device_node bad_ch = make_vote_child("bad_ch_child", 1, MAX_CHANNEL_NUM, MEDIA1_BUS);
	struct device_node np_v = { .name = "mediadvs_vote", .children = { &bad_ch }, .child_cnt = 1 };

	CHECK(run_probe(&pd_vote, &np_v, DVS_VOTE) == -EINVAL);
	CHECK(bad_ch.refcount == 0);
	CHECK(g_mock_env.dvfs_vote_register_calls == 0);
	reset_driver_globals(devs, 1);
}

/* Suite 8: 4-slot struct dvfs_vote_ops layout & get_dpu_avs_volt / low_temp invariants */
static void test_4slot_dvfs_ops_and_avs_invariant(void)
{
	struct platform_device pd = { 0 };
	struct device *devs[] = { &pd.dev };
	reset_driver_globals(devs, 1);

	const size_t base_off = offsetof(struct dvfs_vote_ops, set_volt);
	CHECK(base_off == 0 || base_off == sizeof(void *));
	CHECK(sizeof(struct dvfs_vote_ops) == base_off + 4 * sizeof(void *));
	CHECK(offsetof(struct dvfs_vote_ops, wait_completed) == base_off + sizeof(void *));
	CHECK(offsetof(struct dvfs_vote_ops, is_low_temperature) == base_off + 2 * sizeof(void *));
	CHECK(offsetof(struct dvfs_vote_ops, get_volt_by_level) == base_off + 3 * sizeof(void *));
	CHECK(dvs_ops.set_volt == media_dvs_set_volt);
	CHECK(dvs_ops.wait_completed == media_dvs_wait_completed);
	CHECK(dvs_ops.is_low_temperature == media_dvs_is_low_temperature);
	CHECK(dvs_ops.get_volt_by_level == get_volt_by_volt_level);

	uint8_t dac = 0;
	CHECK(get_dpu_avs_volt(0, &dac) == 0 && dac == (600 - 300) / 5);
	CHECK(get_dpu_avs_volt(2, &dac) == 0 && dac == (750 - 300) / 5);
	CHECK(get_dpu_avs_volt(MEDIA_DVFS_VOLT_LEVEL, &dac) == -EINVAL);
	CHECK(get_dpu_avs_volt(0, NULL) == -EINVAL);
	CHECK(media_dvs_is_low_temperature() == NORMAL_TEMPRATURE);
}

int main(void)
{
	test_eprobe_defer_propagation();
	test_vote_defer_and_full_retry();
	test_non_defer_clk_errors_preserved();
	test_link_clock_num_and_vote_bounds();
	test_disabled_non_deferred_mediabus_compat();
	test_vote_defers_when_channel_unready();
	test_vote_preflight_channel_bounds();
	test_4slot_dvfs_ops_and_avs_invariant();
	printf("MEDIA_DVFS_0051_HOST_TESTS_PASS suites=8 checks=%d\n", g_checks_run);
	return 0;
}
