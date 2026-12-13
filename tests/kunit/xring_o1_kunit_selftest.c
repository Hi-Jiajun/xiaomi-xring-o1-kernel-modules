// SPDX-License-Identifier: GPL-2.0-only
/*
 * Linux 6.18.32-4k In-Kernel Self-Test & KUnit-Compatible Verification Module
 * for XRING O1 Core ABI, BBML2 Policy, and Protocol Codecs (K-2).
 */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/sysfs.h>

#include "xring_o1_abi_contracts.h"
#include "xring_bbml2_policy.h"
#include "xring_protocol_codecs.h"

/* Compile-time ABI assertions inside real Linux 6.18.32-4k kernel build */
static_assert(sizeof(struct xring_plane_ext_state) == 16);
static_assert(sizeof(struct xring_crtc_ext_state) == 72);
static_assert(sizeof(struct xring_vcmd_core_reg_wr_cfg) == 80);
static_assert(sizeof(struct xr_dmabuf_helper_args_v2) == 64);
static_assert(sizeof(struct xring_aud_msg_header) == 8);
static_assert(sizeof(struct xring_aud_cal_context) == 32);
static_assert(offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt) + 81 * sizeof(s32) == 0xDC4);
static_assert(sizeof(struct xring_sys_pm_shm_layout) == 0xDC8);
static_assert(sizeof(struct xring_shub_shm_manager) == 64);
static_assert(sizeof(struct xring_shub_shm_pkt_hdr) == 32);

static int g_selftest_passed;
static int g_selftest_failed;
static struct kobject *g_kobj;

static void check_case(bool cond, const char *name)
{
	if (cond) {
		g_selftest_passed++;
	} else {
		pr_err("xring_o1_kunit_selftest: FAIL: %s\n", name);
		g_selftest_failed++;
	}
}

static int run_all_in_kernel_tests(void)
{
	const u64 bbm2 = 2ULL << XRING_MMFR2_BBM_SHIFT;
	const u64 bbm3 = 3ULL << XRING_MMFR2_BBM_SHIFT;
	u8 *shm = NULL;
	struct xring_shub_ring ring;
	struct xring_pm_shm_summary sum;
	struct xring_sys_pm_shm_layout *pm_shm;
	u8 pkt[32], out[64];
	u32 out_len = 0, out_seq = 0;
	bool healed = false;

	g_selftest_passed = 0;
	g_selftest_failed = 0;

	/* 1. BBML2 errata-safe policy & linear map decision */
	check_case(!xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_X925_R0P1, bbm2), "x925_erratum_3056274");
	check_case(xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_A725_R0P1, bbm2), "a725_allowlisted");
	check_case(!xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_A520_R0P1, bbm2), "a520_excluded");
	check_case(xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_X925_R0P1, bbm3), "bbml3_arch");
	check_case(!xring_force_pte_mapping(false, false, false, true, false), "rodata_noalias_blocks");

	/* 2. DSU-120 MPAM TRM 102547 guard */
	check_case(xring_mpam_validate_write(XRING_MPAMCFG_CPBM, 0xff, true) == 0, "mpam_cpbm_ok");
	check_case(xring_mpam_validate_write(XRING_MPAMCFG_MBW_PROP, 63, true) == 0, "mpam_prop_ok");
	check_case(xring_mpam_validate_write(XRING_MPAMCFG_MBW_MAX_FORBIDDEN, 1, true) == -EOPNOTSUPP, "mpam_no_mbw_max");
	check_case(xring_mpam_validate_write(XRING_MPAMCFG_CPBM, 0xff, false) == -EPERM, "mpam_require_cpuidle_lock");

	/* 3. Domain 2 VDEC hw_build_id 0x1fde recovery */
	shm = kzalloc(XRING_SHUB_SHM_SIZE, GFP_KERNEL);
	if (!shm)
		return -ENOMEM;

	memset(shm, 0x5A, 4096);
	check_case(xring_vdec_heal_hw_build_id(shm, 4096, 0, XRING_VDEC_HW_BUILD_ID_VC9000D, &healed) == 0 && healed,
		   "vdec_hw_build_id_healed");

	/* 4. Domain 5 PM SHM parser */
	memset(shm, 0, sizeof(*pm_shm));
	pm_shm = (struct xring_sys_pm_shm_layout *)shm;
	pm_shm->stage_ts[0].start_cnt = 10;
	pm_shm->stage_ts[0].end_cnt = 50;
	pm_shm->sw_wksrc_cnt[0] = 3;
	pm_shm->wksrc_stat[0].cur_wksrc = 4;
	pm_shm->wksrc_stat[0].entries[4].cnt = 9;
	pm_shm->last_wakeup.last_ipc_subsys = 1;
	pm_shm->last_wakeup.last_ipc_id = 7;
	check_case(xring_sys_pm_parse_shm(shm, sizeof(*pm_shm), 100, &sum) == 0 &&
		   sum.active_stages == 1 && sum.total_sw_wksrc == 3 &&
		   sum.wksrc_cur[0] == 4 && sum.wksrc_total_cnt[0] == 9 &&
		   sum.last_ipc_id == 7, "pm_shm_parse_ok");
	pm_shm->last_wakeup.last_ipc_subsys = 5;
	check_case(xring_sys_pm_parse_shm(shm, sizeof(*pm_shm), 100, &sum) == -EPROTO, "pm_shm_bad_subsys_rejected");

	/* 5. Domain 8 SensorHub 32 KiB ring buffer & full-ring wrap regression */
	memset(shm, 0, XRING_SHUB_SHM_SIZE);
	check_case(xring_shub_ring_init(&ring, shm, XRING_SHUB_SHM_SIZE, true) == 0, "shub_ring_init");
	memset(pkt, 0x3C, sizeof(pkt));
	check_case(xring_shub_ring_push(&ring, pkt, sizeof(pkt), 77) == 0, "shub_ring_push");
	check_case(xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == 0 &&
		   out_len == sizeof(pkt) && out_seq == 77 && out[0] == 0x3C, "shub_ring_pop");
	check_case(xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == -ENODATA, "shub_ring_empty");
	{
		/* Full-ring tail wrap check: 224B cap, 64B pkt (32B hdr + 32B payload) -> 3 pkts (0..192), 32B tail */
		memset(shm, 0, XRING_SHUB_SHM_HDR_SIZE + 224);
		check_case(xring_shub_ring_init(&ring, shm, XRING_SHUB_SHM_HDR_SIZE + 224, true) == 0, "shub_tiny_init");
		check_case(xring_shub_ring_push(&ring, pkt, sizeof(pkt), 1) == 0 &&
			   xring_shub_ring_push(&ring, pkt, sizeof(pkt), 2) == 0 &&
			   xring_shub_ring_push(&ring, pkt, sizeof(pkt), 3) == 0, "shub_tiny_fill");
		check_case(xring_shub_ring_push(&ring, pkt, sizeof(pkt), 4) == -ENOSPC, "shub_tiny_full_enospc");
	}
	{
		/* Corrupted header buffer_size < sizeof(pkt_hdr) (1..31) must fail-closed with -EINVAL */
		struct xring_shub_shm_manager cmgr;
		struct xring_shub_shm_pkt_hdr fhdr;

		memset(shm, 0, XRING_SHUB_SHM_HDR_SIZE + 128);
		check_case(xring_shub_ring_init(&ring, shm, XRING_SHUB_SHM_HDR_SIZE + 128, true) == 0, "shub_cor_init");
		memset(&fhdr, 0, sizeof(fhdr));
		fhdr.magic = XRING_SHUB_PKT_MAGIC;
		fhdr.data_len = 48U;
		memcpy(shm + XRING_SHUB_SHM_HDR_SIZE, &fhdr, sizeof(fhdr));
		memcpy(&cmgr, shm, sizeof(cmgr));
		cmgr.buffer_size = 16U;
		cmgr.write_cnt = 1U;
		cmgr.read_cnt = 0U;
		cmgr.shub_init_ready = 1U;
		memcpy(shm, &cmgr, sizeof(cmgr));
		check_case(xring_shub_ring_push(&ring, pkt, 16U, 1U) == -EINVAL &&
			   xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == -EINVAL,
			   "shub_cor_small_cap_einval");

		/* Corrupted OOB read_pos (>= data_cap) and inverted write_cnt < read_cnt -> -EFAULT */
		cmgr.buffer_size = 128U;
		cmgr.read_pos = 0xDEADBEEFU;
		cmgr.write_cnt = 1U;
		cmgr.read_cnt = 0U;
		memcpy(shm, &cmgr, sizeof(cmgr));
		check_case(xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == -EFAULT,
			   "shub_cor_oob_rpos_efault");
		cmgr.read_pos = 0U;
		cmgr.write_cnt = 1U;
		cmgr.read_cnt = 5U;
		memcpy(shm, &cmgr, sizeof(cmgr));
		check_case(xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == -EFAULT,
			   "shub_cor_inv_cnt_efault");
	}

	kfree(shm);
	return (g_selftest_failed == 0) ? 0 : -EIO;
}

static ssize_t status_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "passed=%d failed=%d result=%s\n",
			  g_selftest_passed, g_selftest_failed,
			  g_selftest_failed == 0 ? "PASS" : "FAIL");
}

static struct kobj_attribute status_attr = __ATTR_RO(status);

static int __init xring_o1_kunit_selftest_init(void)
{
	int rc = run_all_in_kernel_tests();

	if (rc != 0)
		return rc;

	g_kobj = kobject_create_and_add("xring_o1_k2_selftest", kernel_kobj);
	if (!g_kobj)
		return -ENOMEM;

	rc = sysfs_create_file(g_kobj, &status_attr.attr);
	if (rc != 0) {
		kobject_put(g_kobj);
		g_kobj = NULL;
		return rc;
	}

	pr_info("xring_o1_kunit_selftest: PASS passed=%d failed=%d\n",
		g_selftest_passed, g_selftest_failed);
	return 0;
}

static void __exit xring_o1_kunit_selftest_exit(void)
{
	if (g_kobj) {
		sysfs_remove_file(g_kobj, &status_attr.attr);
		kobject_put(g_kobj);
		g_kobj = NULL;
	}
	pr_info("xring_o1_kunit_selftest: unloaded cleanly\n");
}

module_init(xring_o1_kunit_selftest_init);
module_exit(xring_o1_kunit_selftest_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("XRING O1 K-2 In-Kernel ABI, BBML2 Policy, and Protocol Codec Self-Test");
