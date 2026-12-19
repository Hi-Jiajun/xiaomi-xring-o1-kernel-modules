/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * L1 Host Tri-Mode Unit & Concurrency Stress Suite (Normal / ASan+UBSan+LSan /
 * TSan / Ubuntu 24.04 -O2 -D_FORTIFY_SOURCE=3) for XRING O1 Kernel Logic.
 */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xring_o1_abi_contracts.h"
#include "xring_bbml2_policy.h"
#include "xring_protocol_codecs.h"
#include "xring_k3_logic.h"
#include "xring_k4_logic.h"
#include "xring_k5_logic.h"
#include "xring_k6_logic.h"
#include "xring_k65b_b1_logic.h"
#include "xring_k65b_b2_logic.h"
#include "xring_k65b_b3a_logic.h"
#include "xring_k65b_b3b_logic.h"
#include "xring_k65b_b3c_logic.h"
#include "xring_k65b_b3d_logic.h"
#include "xring_k7_iommu_native_logic.h"

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_passed++; \
	} else { \
		fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg)); \
		g_failed++; \
	} \
} while (0)

static void test_bbml2_midr_and_linear_map(void)
{
	const u64 mmfr2_bbm2 = 2ULL << XRING_MMFR2_BBM_SHIFT;
	const u64 mmfr2_bbm3 = 3ULL << XRING_MMFR2_BBM_SHIFT;

	/* Real dijun (XRING O1) 10-core MIDR table from serial-v107.txt */
	const u32 dijun_midrs[10] = {
		XRING_O1_MIDR_A520_R0P1, XRING_O1_MIDR_A520_R0P1,
		XRING_O1_MIDR_A725_R0P1, XRING_O1_MIDR_A725_R0P1,
		XRING_O1_MIDR_A725_R0P1, XRING_O1_MIDR_A725_R0P1,
		XRING_O1_MIDR_A725_R0P1, XRING_O1_MIDR_A725_R0P1,
		XRING_O1_MIDR_X925_R0P1, XRING_O1_MIDR_X925_R0P1,
	};
	const u64 dijun_mmfr2[10] = {
		mmfr2_bbm2, mmfr2_bbm2, mmfr2_bbm2, mmfr2_bbm2, mmfr2_bbm2,
		mmfr2_bbm2, mmfr2_bbm2, mmfr2_bbm2, mmfr2_bbm2, mmfr2_bbm2,
	};

	/* Per-core errata-safe checks */
	CHECK(!xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_A520_R0P1, mmfr2_bbm2),
	      "A520 r0p1 must remain excluded pending Arm SDEN");
	CHECK(xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_A725_R0P1, mmfr2_bbm2),
	      "A725 r0p1 must be allowlisted");
	CHECK(!xring_cpu_supports_bbml2_noabort(XRING_O1_MIDR_X925_R0P1, mmfr2_bbm2),
	      "X925 r0p1 must be excluded due to Arm erratum #3056274 livelock");

	/* Errata-removed cores */
	CHECK(!xring_cpu_supports_bbml2_noabort(
		XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_CORTEX_X4) | 3U, mmfr2_bbm2),
	      "Cortex-X4 must be excluded due to Arm erratum #3043263");
	CHECK(!xring_cpu_supports_bbml2_noabort(
		XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_NEOVERSE_V3) | 2U, mmfr2_bbm2),
	      "Neoverse-V3 must be excluded due to Arm erratum #3053180");

	/* Boundary rev check for C1-Ultra erratum #3683289 (fixed in r1p1) */
	CHECK(!xring_cpu_supports_bbml2_noabort(
		XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_C1_ULTRA) | xring_midr_rev_val(1, 0), mmfr2_bbm2),
	      "C1-Ultra r1p0 excluded by erratum #3683289");
	CHECK(xring_cpu_supports_bbml2_noabort(
		XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_C1_ULTRA) | xring_midr_rev_val(1, 1), mmfr2_bbm2),
	      "C1-Ultra r1p1 allowed");

	/* Unknown future CPU without BBML3 rejected; with BBML3 accepted */
	CHECK(!xring_cpu_supports_bbml2_noabort(0x410F0FFFU, mmfr2_bbm2), "unknown CPU with BBM=2 rejected");
	CHECK(xring_cpu_supports_bbml2_noabort(0x410F0FFFU, mmfr2_bbm3), "architectural BBML3 accepted");

	/* Heterogeneous 10-core XRING O1 system check & edge inputs */
	CHECK(!xring_system_supports_bbml2_noabort(dijun_midrs, dijun_mmfr2, 10),
	      "heterogeneous XRING O1 must not claim system-wide BBML2_NOABORT");
	CHECK(!xring_system_supports_bbml2_noabort(NULL, dijun_mmfr2, 10), "NULL midrs rejected");
	CHECK(!xring_system_supports_bbml2_noabort(dijun_midrs, dijun_mmfr2, 0), "0 cpus rejected");

	/* Homogeneous A725 cluster passes system check */
	CHECK(xring_system_supports_bbml2_noabort(&dijun_midrs[2], &dijun_mmfr2[2], 6),
	      "homogeneous A725 cluster passes BBML2_NOABORT");

	/* Linear map block mapping decision (mmu.c::force_pte_mapping) */
	/* Stock OS4.0.5.0: rodata_full=true, bbml2=false, kfence_early_init=true -> forced 4KB PTE! */
	CHECK(xring_force_pte_mapping(false, false, true, true, false),
	      "stock rodata_full=true degrades linear map to 4KB PTE");
	/* K-1a patch: rodata_full=false (rodata=noalias), bbml2=false, kfence_early_init=true -> 1GB/2MB blocks! */
	CHECK(!xring_force_pte_mapping(false, false, false, true, false),
	      "K-1a rodata_full=false restores 1GB/2MB block mapping without X925 livelock");
	/* Safety invariants: debug_pagealloc / late kfence / realm still force PTE */
	CHECK(xring_force_pte_mapping(true, true, false, true, false), "debug_pagealloc forces PTE");
	CHECK(xring_force_pte_mapping(false, false, false, false, false), "late kfence forces PTE");
	CHECK(xring_force_pte_mapping(false, false, false, true, true), "realm forces PTE");
}

static void test_vpu_and_secmem_codecs(void)
{
	struct xring_vcmd_core_reg_wr_cfg cfg;
	u8 pool[4096];
	bool healed = false;
	u32 lo = 0, hi = 0, heap_id = 0, sz = 0;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id = 1;
	cfg.type = 6; /* bit 6 in 0x0c5f */
	cfg.reg_num = 4;
	cfg.reg_id = 10;
	CHECK(xring_vdec_validate_reg_wr(&cfg, 1024) == 0, "valid vcmd reg write");

	cfg.type = 5; /* bit 5 NOT in 0x0c5f */
	CHECK(xring_vdec_validate_reg_wr(&cfg, 1024) == -EINVAL, "invalid core type rejected");
	cfg.type = 6;
	cfg.id = 4;
	CHECK(xring_vdec_validate_reg_wr(&cfg, 1024) == -EINVAL, "core id >= 4 rejected");
	cfg.id = 0;
	cfg.reg_num = 0;
	CHECK(xring_vdec_validate_reg_wr(&cfg, 1024) == -EINVAL, "reg_num == 0 rejected");
	cfg.reg_num = 16;
	CHECK(xring_vdec_validate_reg_wr(&cfg, 1024) == -EINVAL, "reg_num >= 16 rejected");
	cfg.reg_num = 8;
	cfg.reg_id = 250; /* 250 + 8 > 1024/4 = 256 */
	CHECK(xring_vdec_validate_reg_wr(&cfg, 1024) == -ERANGE, "OOB reg_id rejected");
	CHECK(xring_vdec_validate_reg_wr(NULL, 1024) == -EINVAL, "NULL cfg rejected");

	/* VDEC hw_build_id 0x1fde bus-fault recovery */
	memset(pool, 0xA5, sizeof(pool));
	CHECK(xring_vdec_heal_hw_build_id(pool, sizeof(pool), 0, XRING_VDEC_HW_BUILD_ID_VC9000D, &healed) == 0,
	      "heal corrupted status_buf");
	CHECK(healed == true, "corrupted hw_build_id marked healed");
	CHECK(xring_vdec_heal_hw_build_id(pool, sizeof(pool), 0, XRING_VDEC_HW_BUILD_ID_VC9000D, &healed) == 0,
	      "second heal idempotent");
	CHECK(healed == false, "healthy hw_build_id does not re-dirty");
	CHECK(xring_vdec_heal_hw_build_id(pool, 0x4d4, 0, XRING_VDEC_HW_BUILD_ID_VC9000D, &healed) == -ERANGE,
	      "short pool rejected");
	CHECK(xring_vdec_heal_hw_build_id(pool, sizeof(pool), 0, 0xdeadbeefU, &healed) == -EINVAL,
	      "bad swreg[309] rejected");

	/* Domain 3: u64 sfd split/join and heap router */
	u64 sfd = (0x3ULL << 60) | 0x123456789ABCDEF0ULL;
	xring_secmem_split_sfd(sfd, &lo, &hi);
	CHECK(xring_secmem_join_sfd(lo, hi) == sfd, "u64 sfd round-trip");
	CHECK(xring_secmem_route_heap(((u64)XRING_SECMEM_HEAP_TUI_DISPLAY << 32) | 4096U, &heap_id, &sz) == 0 &&
	      heap_id == XRING_SECMEM_HEAP_TUI_DISPLAY && sz == 4096U, "TUI heap routed");
	CHECK(xring_secmem_route_heap(((u64)XRING_SECMEM_HEAP_SYSTEM << 32) | 65536U, &heap_id, &sz) == 0 &&
	      heap_id == XRING_SECMEM_HEAP_SYSTEM && sz == 65536U, "system heap routed");
	CHECK(xring_secmem_route_heap(((u64)0x99U << 32) | 4096U, &heap_id, &sz) == -ENODEV, "unknown heap rejected");
	CHECK(xring_secmem_route_heap(((u64)XRING_SECMEM_HEAP_SYSTEM << 32) | 0U, &heap_id, &sz) == -EINVAL, "0 size rejected");
}

static void test_sys_pm_and_mpam_and_ufs(void)
{
	struct xring_sys_pm_shm_layout shm;
	struct xring_pm_shm_summary sum;
	u8 fbo_raw[32];
	struct xring_ufs_fbo_desc fbo;
	u8 cdb[10];

	memset(&shm, 0, sizeof(shm));
	shm.stage_ts[0].start_cnt = 100;
	shm.stage_ts[0].end_cnt = 500;
	shm.stage_ts[1].start_cnt = 900;
	shm.stage_ts[1].end_cnt = 100; /* end <= start ignored */
	shm.subsys_lp[0].last_entry = 1000;
	shm.subsys_lp[0].last_exit = 800; /* currently sleeping -> accumulate now - last_entry */
	shm.subsys_lp[0].total_duration = 5000;
	shm.subsys_lp[0].count = 12;
	shm.crit_ts[2] = 42000;
	shm.sys_st_vote_bit[1] = 0x5;
	shm.enter_cnt[0] = 3;
	shm.enter_cnt[5] = 7;
	shm.sw_wksrc_cnt[0] = 4;
	shm.sw_wksrc_cnt[2] = 6;
	shm.wksrc_stat[0].cur_wksrc = 5;
	shm.wksrc_stat[0].entries[5].cnt = 13;
	shm.wksrc_stat[2].cur_wksrc = 12;
	shm.wksrc_stat[2].entries[12].cnt = 7;
	shm.last_wakeup.last_ipc_subsys = 1; /* shub */
	shm.last_wakeup.last_ipc_id = 17;
	shm.last_wakeup.last_gpio_subsys = 0; /* acpu */
	shm.last_wakeup.last_gpio_id = 42;
	shm.ipc_wakeup_cnt[17] = 5;
	shm.gpio_wakeup_cnt[42] = 9;

	CHECK(xring_sys_pm_parse_shm((const u8 *)&shm, sizeof(shm), 1300, &sum) == 0, "valid sys_pm SHM parsed");
	CHECK(sum.active_stages == 1, "active_stages == 1");
	CHECK(sum.subsys_total_dur[0] == 5300, "active-sleep duration accumulated");
	CHECK(sum.subsys_cnt[0] == 12, "subsys_cnt preserved");
	CHECK(sum.active_crit_ts == 1, "active_crit_ts == 1");
	CHECK(sum.pending_vote_states == 1, "pending_vote_states == 1");
	CHECK(sum.total_enter_cnt == 10, "total_enter_cnt == 10");
	CHECK(sum.total_sw_wksrc == 10, "segment 6 sw_wksrc_cnt summed");
	CHECK(sum.wksrc_cur[0] == 5 && sum.wksrc_total_cnt[0] == 13 &&
	      sum.wksrc_cur[2] == 12 && sum.wksrc_total_cnt[2] == 7,
	      "segment 7 wksrc_stat[4] decoded");
	CHECK(sum.has_last_ipc && sum.last_ipc_subsys == 1 && sum.last_ipc_id == 17, "last_ipc decoded");
	CHECK(sum.has_last_gpio && sum.last_gpio_subsys == 0 && sum.last_gpio_id == 42, "last_gpio decoded");
	CHECK(sum.total_ipc_wakeups == 5 && sum.total_gpio_wakeups == 9, "ipc/gpio wakeup sums");

	/* Fail-closed against invalid wksrc cur_wksrc >= 38 (must zero out partial summary) */
	shm.wksrc_stat[1].cur_wksrc = XRING_SYS_PM_WKSRC_ENTRIES;
	CHECK(xring_sys_pm_parse_shm((const u8 *)&shm, sizeof(shm), 1300, &sum) == -EPROTO &&
	      sum.active_stages == 0 && sum.total_enter_cnt == 0,
	      "wksrc cur_wksrc >= 38 rejected fail-closed with zeroed summary");
	shm.wksrc_stat[1].cur_wksrc = 0;

	/* Fail-closed against invalid subsys >= 4 (OS4 brk #0x5512, must zero out partial summary) */
	shm.last_wakeup.last_ipc_subsys = 4;
	CHECK(xring_sys_pm_parse_shm((const u8 *)&shm, sizeof(shm), 1300, &sum) == -EPROTO &&
	      sum.active_stages == 0 && sum.total_sw_wksrc == 0,
	      "subsys >= 4 rejected fail-closed with zeroed summary");
	shm.last_wakeup.last_ipc_subsys = 1;
	CHECK(xring_sys_pm_parse_shm((const u8 *)&shm, 0xDC4U - 1U, 1300, &sum) == -EINVAL,
	      "truncated PM SHM (< 0xDC4) rejected");

	/* Domain 7: DSU-120 MPAM TRM 102547 contract */
	CHECK(xring_mpam_validate_write(XRING_MPAMCFG_PART_SEL, 2, true) == 0, "PART_SEL valid with lock");
	CHECK(xring_mpam_validate_write(XRING_MPAMCFG_CPBM, 0xff, true) == 0, "CPBM 8-way valid");
	CHECK(xring_mpam_validate_write(XRING_MPAMCFG_CPBM, 0x00, true) == -EINVAL, "CPBM 0 invalid");
	CHECK(xring_mpam_validate_write(XRING_MPAMCFG_CPBM, 0x1ff, true) == -EINVAL, "CPBM >8-bit invalid");
	CHECK(xring_mpam_validate_write(XRING_MPAMCFG_MBW_PROP, 63, true) == 0, "MBW_PROP 63 valid");
	CHECK(xring_mpam_validate_write(XRING_MPAMCFG_MBW_PROP, 64, true) == -EINVAL, "MBW_PROP >63 invalid");
	CHECK(xring_mpam_validate_write(XRING_MPAMCFG_CPBM, 0xff, false) == -EPERM, "unlocked MMIO rejected");
	CHECK(xring_mpam_validate_write(XRING_MPAMCFG_MBW_MAX_FORBIDDEN, 1, true) == -EOPNOTSUPP, "MBW_MAX forbidden");
	CHECK(xring_mpam_validate_write(XRING_MPAMCFG_PRI_FORBIDDEN, 1, true) == -EOPNOTSUPP, "PRI forbidden");
	CHECK(xring_mpam_validate_write(XRING_MSMON_CFG_MON_SEL_FORBIDDEN, 1, true) == -EOPNOTSUPP, "MSMON forbidden");

	/* Domain 10: UFS 4.0 FBO descriptor & SCSI CDB */
	memset(fbo_raw, 0, sizeof(fbo_raw));
	fbo_raw[0] = 24;
	fbo_raw[1] = XRING_UFS_QUERY_DESC_FBO;
	fbo_raw[2] = 0x01; fbo_raw[3] = 0x00; /* ver 0x0100 */
	fbo_raw[7] = 8;   /* lra = 8 */
	fbo_raw[11] = 16; /* min_lrs = 16 */
	fbo_raw[15] = 64; /* max_lrs = 64 */
	fbo_raw[19] = 32; /* rec_lrs = 32 */
	fbo_raw[23] = 16; /* max_lrc = 16 */
	CHECK(xring_ufs_fbo_parse_desc(fbo_raw, sizeof(fbo_raw), &fbo) == 0 &&
	      fbo.version == 0x0100 && fbo.max_lrs == 64 && fbo.max_lrc == 16, "UFS FBO DESC 0x0A parsed");
	fbo_raw[1] = 0x00;
	CHECK(xring_ufs_fbo_parse_desc(fbo_raw, sizeof(fbo_raw), &fbo) == -EPROTO, "wrong DESC IDN rejected");
	CHECK(xring_ufs_fbo_build_cdb(XRING_UFS_SCSI_WRITE_BUFFER, 1, 4096, cdb) == 0 &&
	      cdb[0] == 0x3B && cdb[1] == 0x1D && cdb[2] == 1 && cdb[7] == 0x10 && cdb[8] == 0x00,
	      "SCSI 0x3B Mode 0x1D CDB built");
	CHECK(xring_ufs_fbo_build_cdb(XRING_UFS_SCSI_READ_BUFFER, 2, 512, cdb) == 0 &&
	      cdb[0] == 0x3C && cdb[1] == 0x1D && cdb[2] == 2, "SCSI 0x3C Mode 0x1D CDB built");
	CHECK(xring_ufs_fbo_build_cdb(0x28, 1, 512, cdb) == -EINVAL, "invalid SCSI opcode rejected");
	CHECK(xring_ufs_fbo_build_cdb(XRING_UFS_SCSI_WRITE_BUFFER, 1, 8192, cdb) == -EINVAL, "oversized FBO buf rejected");
}

struct tsan_ring_ctx {
	struct xring_shub_ring ring;
	u32 total_to_send;
	_Atomic u32 sent;
	_Atomic u32 received;
	_Atomic int errors;
};

static void *tsan_producer(void *arg)
{
	struct tsan_ring_ctx *ctx = (struct tsan_ring_ctx *)arg;
	u8 payload[48];
	u32 seq = 1;

	while (seq <= ctx->total_to_send && atomic_load(&ctx->errors) == 0) {
		memset(payload, (int)(seq & 0xFFU), sizeof(payload));
		int rc = xring_shub_ring_push(&ctx->ring, payload, sizeof(payload), seq);
		if (rc == 0) {
			atomic_fetch_add(&ctx->sent, 1);
			seq++;
		} else if (rc != -EBUSY && rc != -ENOSPC) {
			atomic_fetch_add(&ctx->errors, 1);
			break;
		}
	}
	return NULL;
}

static void *tsan_consumer(void *arg)
{
	struct tsan_ring_ctx *ctx = (struct tsan_ring_ctx *)arg;
	u8 out[64];
	u32 out_len = 0, out_seq = 0;
	u32 expect_seq = 1;

	while (expect_seq <= ctx->total_to_send && atomic_load(&ctx->errors) == 0) {
		int rc = xring_shub_ring_pop(&ctx->ring, out, sizeof(out), &out_len, &out_seq);
		if (rc == 0) {
			if (out_len != 48 || out_seq != expect_seq || out[0] != (u8)(expect_seq & 0xFFU)) {
				atomic_fetch_add(&ctx->errors, 1);
				break;
			}
			atomic_fetch_add(&ctx->received, 1);
			expect_seq++;
		} else if (rc != -EBUSY && rc != -ENODATA) {
			atomic_fetch_add(&ctx->errors, 1);
			break;
		}
	}
	return NULL;
}

static void test_shub_ring_and_tsan_concurrency(void)
{
	/* Small ring to force rapid wraparounds */
	u8 small_shm[XRING_SHUB_SHM_HDR_SIZE + 192];
	struct xring_shub_ring ring;
	u8 pkt[40], out[64];
	u32 out_len = 0, out_seq = 0;

	memset(small_shm, 0, sizeof(small_shm));
	CHECK(xring_shub_ring_init(&ring, small_shm, sizeof(small_shm), true) == 0, "shub ring init");
	CHECK(xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == -ENODATA, "empty ring -ENODATA");

	for (u32 i = 1; i <= 10; i++) {
		memset(pkt, (int)(0x10 + i), sizeof(pkt));
		CHECK(xring_shub_ring_push(&ring, pkt, sizeof(pkt), i) == 0, "ring push with wrap");
		CHECK(xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == 0 &&
		      out_len == sizeof(pkt) && out_seq == i && out[0] == (u8)(0x10 + i),
		      "ring pop with wrap");
	}

	/* Small output buffer -> -ENOMEM without losing packet */
	CHECK(xring_shub_ring_push(&ring, pkt, sizeof(pkt), 99) == 0, "push for ENOMEM test");
	CHECK(xring_shub_ring_pop(&ring, out, 8, &out_len, &out_seq) == -ENOMEM, "undersized out_buf -> -ENOMEM");
	CHECK(xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == 0 && out_seq == 99,
	      "packet retained after -ENOMEM");

	/* Bad magic injection -> -EIO recovery */
	CHECK(xring_shub_ring_push(&ring, pkt, sizeof(pkt), 100) == 0, "push for bad magic test");
	struct xring_shub_shm_manager mgr;
	memcpy(&mgr, small_shm, sizeof(mgr));
	u32 bad_magic = 0xDEADBEEFU;
	memcpy(small_shm + XRING_SHUB_SHM_HDR_SIZE + mgr.read_pos, &bad_magic, sizeof(bad_magic));
	CHECK(xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == -EIO, "corrupt magic -> -EIO");
	CHECK(xring_shub_ring_pop(&ring, out, sizeof(out), &out_len, &out_seq) == -ENODATA, "post-recovery empty");

	/*
	 * Regression test for corrupted SHM header buffer_size < sizeof(pkt_hdr) (0..31)
	 * u32 underflow in xring_shub_ring_push() and xring_shub_ring_pop().
	 */
	{
		static const u32 bad_caps[] = {
			0U, 1U, 16U, (u32)sizeof(struct xring_shub_shm_pkt_hdr) - 1U,
		};
		u8 cor_shm[XRING_SHUB_SHM_HDR_SIZE + 128];
		struct xring_shub_ring rcor;
		struct xring_shub_shm_manager cmgr;
		struct xring_shub_shm_pkt_hdr fake_hdr;
		u8 cor_out[64];

		for (size_t i = 0; i < sizeof(bad_caps) / sizeof(bad_caps[0]); i++) {
			memset(cor_shm, 0xCC, sizeof(cor_shm));
			CHECK(xring_shub_ring_init(&rcor, cor_shm, sizeof(cor_shm), true) == 0,
			      "corrupt-cap ring init");
			memset(&fake_hdr, 0, sizeof(fake_hdr));
			fake_hdr.magic = XRING_SHUB_PKT_MAGIC;
			fake_hdr.data_len = 48U;
			fake_hdr.seq_or_type = 0x55U;
			memcpy(cor_shm + XRING_SHUB_SHM_HDR_SIZE, &fake_hdr, sizeof(fake_hdr));
			cor_shm[XRING_SHUB_SHM_HDR_SIZE + sizeof(fake_hdr)] = 0xA5U;

			memcpy(&cmgr, cor_shm, sizeof(cmgr));
			cmgr.buffer_size = bad_caps[i];
			cmgr.write_pos = 0U;
			cmgr.read_pos = 0U;
			cmgr.write_cnt = 1U;
			cmgr.read_cnt = 0U;
			cmgr.shub_init_ready = 1U;
			memcpy(cor_shm, &cmgr, sizeof(cmgr));

			CHECK(xring_shub_ring_push(&rcor, pkt, 16U, 1U) == -EINVAL,
			      "push rejects buffer_size < sizeof(pkt_hdr)");
			CHECK(cor_shm[XRING_SHUB_SHM_HDR_SIZE + sizeof(fake_hdr)] == 0xA5U,
			      "failed push leaves SHM canary intact");
			memset(cor_out, 0x5A, sizeof(cor_out));
			out_len = 0xDEADU;
			CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == -EINVAL,
			      "pop rejects buffer_size < sizeof(pkt_hdr)");
			CHECK(cor_out[0] == 0x5AU && out_len == 0xDEADU,
			      "failed pop leaves out_buf/out_len untouched");
		}

		/* Exact boundary buffer_size == sizeof(pkt_hdr) (32B): 0 payload capacity, no underflow */
		memset(cor_shm, 0xCC, sizeof(cor_shm));
		CHECK(xring_shub_ring_init(&rcor, cor_shm, sizeof(cor_shm), true) == 0, "hdr-only cap ring init");
		memset(&fake_hdr, 0, sizeof(fake_hdr));
		fake_hdr.magic = XRING_SHUB_PKT_MAGIC;
		fake_hdr.data_len = 1U;
		memcpy(cor_shm + XRING_SHUB_SHM_HDR_SIZE, &fake_hdr, sizeof(fake_hdr));
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		cmgr.buffer_size = (u32)sizeof(struct xring_shub_shm_pkt_hdr);
		cmgr.write_cnt = 1U;
		cmgr.read_cnt = 0U;
		cmgr.shub_init_ready = 1U;
		memcpy(cor_shm, &cmgr, sizeof(cmgr));
		CHECK(xring_shub_ring_push(&rcor, pkt, 1U, 2U) == -ENOMEM,
		      "push with buffer_size == sizeof(pkt_hdr) returns -ENOMEM without underflow");
		CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == -EFAULT,
		      "pop with buffer_size == sizeof(pkt_hdr) and data_len=1 returns -EFAULT without underflow");

		/* Oversized buffer_size > shm_size - hdr and undersized struct ring.shm_size */
		cmgr.buffer_size = 129U;
		cmgr.write_cnt = 1U;
		cmgr.read_cnt = 0U;
		memcpy(cor_shm, &cmgr, sizeof(cmgr));
		CHECK(xring_shub_ring_push(&rcor, pkt, 8U, 3U) == -EINVAL, "push rejects oversized buffer_size");
		CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == -EINVAL,
		      "pop rejects oversized buffer_size");

		rcor.shm_size = XRING_SHUB_SHM_HDR_SIZE + 8U;
		CHECK(xring_shub_ring_push(&rcor, pkt, 4U, 4U) == -EINVAL, "push rejects undersized ring->shm_size");
		CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == -EINVAL,
		      "pop rejects undersized ring->shm_size");

		/* Exact-fit minimum packet capacity: buffer_size == sizeof(pkt_hdr) + 4 */
		memset(cor_shm, 0, sizeof(cor_shm));
		CHECK(xring_shub_ring_init(&rcor, cor_shm, sizeof(cor_shm), true) == 0, "exact-fit ring init");
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		cmgr.buffer_size = (u32)sizeof(struct xring_shub_shm_pkt_hdr) + 4U;
		memcpy(cor_shm, &cmgr, sizeof(cmgr));
		u8 p4[4] = { 0x11, 0x22, 0x33, 0x44 };
		CHECK(xring_shub_ring_push(&rcor, p4, 4U, 77U) == 0, "exact-fit 4B push succeeds");
		CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == 0 &&
		      out_len == 4U && out_seq == 77U && memcmp(cor_out, p4, 4U) == 0,
		      "exact-fit 4B pop succeeds");

		/* Corrupted oversized shm_size (> UINT32_MAX + hdr) rejected without u32 truncation */
		if (sizeof(size_t) > sizeof(u32)) {
			CHECK(xring_shub_ring_init(&rcor, cor_shm,
						   (size_t)XRING_SHUB_SHM_HDR_SIZE + (size_t)0x100000000ULL,
						   true) == -EINVAL,
			      "init rejects shm_size exceeding u32 buffer_size capacity");
		}

		/* Corrupted out-of-bounds read_pos (>= data_cap) must return -EFAULT, NOT wrap to offset 0 */
		memset(cor_shm, 0, sizeof(cor_shm));
		CHECK(xring_shub_ring_init(&rcor, cor_shm, sizeof(cor_shm), true) == 0, "oob-rpos ring init");
		CHECK(xring_shub_ring_push(&rcor, p4, 4U, 88U) == 0, "oob-rpos seed pkt at offset 0");
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		cmgr.read_pos = 0xDEADBEEFU;
		cmgr.write_pos = 0x9999U; /* also corrupt write_pos to verify clamping on drain */
		memcpy(cor_shm, &cmgr, sizeof(cmgr));
		memset(cor_out, 0x5A, sizeof(cor_out));
		out_len = 0xDEADU;
		CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == -EFAULT,
		      "pop rejects corrupted read_pos=0xDEADBEEF fail-closed");
		CHECK(cor_out[0] == 0x5AU && out_len == 0xDEADU,
		      "oob read_pos leaves out_buf/out_len untouched");
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		CHECK(cmgr.write_pos == 0U && cmgr.read_pos == 0U && cmgr.read_cnt == cmgr.write_cnt,
		      "corrupt drain clamps OOB write_pos/read_pos to 0");

		/* Exact boundary read_pos == data_cap rejected fail-closed */
		CHECK(xring_shub_ring_push(&rcor, p4, 4U, 89U) == 0, "eq-cap seed pkt");
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		cmgr.read_pos = cmgr.buffer_size;
		memcpy(cor_shm, &cmgr, sizeof(cmgr));
		CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == -EFAULT,
		      "pop rejects read_pos == data_cap fail-closed");

		/* Inverted write_cnt < read_cnt returns -EFAULT symmetrically in push and pop */
		memset(cor_shm, 0, sizeof(cor_shm));
		CHECK(xring_shub_ring_init(&rcor, cor_shm, sizeof(cor_shm), true) == 0, "inv-cnt ring init");
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		cmgr.write_cnt = 1U;
		cmgr.read_cnt = 5U;
		memcpy(cor_shm, &cmgr, sizeof(cmgr));
		CHECK(xring_shub_ring_push(&rcor, p4, 4U, 90U) == -EFAULT, "push rejects write_cnt < read_cnt");
		CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == -EFAULT,
		      "pop rejects write_cnt < read_cnt with -EFAULT");

		/* Double wrap marker (tail + offset 0) returns -EFAULT and drains ring (no permanent wedge) */
		memset(cor_shm, 0, sizeof(cor_shm));
		CHECK(xring_shub_ring_init(&rcor, cor_shm, sizeof(cor_shm), true) == 0, "dbl-wrap ring init");
		memset(&fake_hdr, 0, sizeof(fake_hdr));
		fake_hdr.magic = XRING_SHUB_PKT_MAGIC;
		fake_hdr.wrap_marker = XRING_SHUB_PKT_WRAP_MARKER;
		memcpy(cor_shm + XRING_SHUB_SHM_HDR_SIZE + 0U, &fake_hdr, sizeof(fake_hdr));
		memcpy(cor_shm + XRING_SHUB_SHM_HDR_SIZE + 96U, &fake_hdr, sizeof(fake_hdr));
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		cmgr.read_pos = 96U;
		cmgr.write_pos = 32U;
		cmgr.write_cnt = 1U;
		cmgr.read_cnt = 0U;
		memcpy(cor_shm, &cmgr, sizeof(cmgr));
		CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == -EFAULT,
		      "double wrap marker returns -EFAULT");
		CHECK(xring_shub_ring_pop(&rcor, cor_out, sizeof(cor_out), &out_len, &out_seq) == -ENODATA,
		      "double wrap marker drained cleanly to -ENODATA");

		/* Corrupt oversized hdr.data_len takes precedence (-EFAULT) over small out_cap (-ENOMEM) */
		memset(cor_shm, 0, sizeof(cor_shm));
		CHECK(xring_shub_ring_init(&rcor, cor_shm, sizeof(cor_shm), true) == 0, "corrupt-len ring init");
		memset(&fake_hdr, 0, sizeof(fake_hdr));
		fake_hdr.magic = XRING_SHUB_PKT_MAGIC;
		fake_hdr.data_len = 0xFFFFU;
		memcpy(cor_shm + XRING_SHUB_SHM_HDR_SIZE, &fake_hdr, sizeof(fake_hdr));
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		cmgr.write_cnt = 1U;
		cmgr.read_cnt = 0U;
		memcpy(cor_shm, &cmgr, sizeof(cmgr));
		CHECK(xring_shub_ring_pop(&rcor, cor_out, 8U, &out_len, &out_seq) == -EFAULT,
		      "corrupt hdr.data_len with small out_cap returns -EFAULT not -ENOMEM");

		/* write_cnt == UINT32_MAX refuses wraparound with -EOVERFLOW */
		memset(cor_shm, 0, sizeof(cor_shm));
		CHECK(xring_shub_ring_init(&rcor, cor_shm, sizeof(cor_shm), true) == 0, "u32max-cnt ring init");
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		cmgr.write_cnt = 0xFFFFFFFFU;
		cmgr.read_cnt = 0xFFFFFFFFU;
		memcpy(cor_shm, &cmgr, sizeof(cmgr));
		CHECK(xring_shub_ring_push(&rcor, p4, 4U, 91U) == -EOVERFLOW,
		      "push at write_cnt == UINT32_MAX returns -EOVERFLOW without wrap");
		memcpy(&cmgr, cor_shm, sizeof(cmgr));
		CHECK(cmgr.write_cnt == 0xFFFFFFFFU, "write_cnt unchanged after -EOVERFLOW");
	}

	/*
	 * Regression test for full-ring tail wrap overwrite bug:
	 * data_cap=280, pkt=80B (32B hdr + 48B payload) -> fits 3 packets (0..240),
	 * leaving 40B (>=32B) tail at 240. Fill ring to capacity, advance rpos to tail
	 * wrap marker (240) while ring is refilled up to 240, and verify next push
	 * returns -ENOSPC instead of wrapping to 0 and overwriting unread packet #4!
	 */
	{
		u8 reg_shm[XRING_SHUB_SHM_HDR_SIZE + 280];
		struct xring_shub_ring rreg;
		u8 p48[48];

		memset(reg_shm, 0, sizeof(reg_shm));
		CHECK(xring_shub_ring_init(&rreg, reg_shm, sizeof(reg_shm), true) == 0, "regression ring init");
		for (u32 s = 1; s <= 3; s++) {
			memset(p48, (int)s, sizeof(p48));
			CHECK(xring_shub_ring_push(&rreg, p48, sizeof(p48), s) == 0, "fill 3 packets to tail 240");
		}
		/* Ring is now full at tail 240 with rpos=0: push #4 must return -ENOSPC without corrupting tail */
		memset(p48, 0x44, sizeof(p48));
		CHECK(xring_shub_ring_push(&rreg, p48, sizeof(p48), 4) == -ENOSPC,
		      "full tail wrap when rpos==0 rejected -ENOSPC");
		u32 tail_magic = 0;
		memcpy(&tail_magic, reg_shm + XRING_SHUB_SHM_HDR_SIZE + 240, sizeof(tail_magic));
		CHECK(tail_magic == 0U, "failed -ENOSPC push must not write orphan wrap marker");

		/* Pop 1 (rpos=80), push #4 (wraps to 0, write_pos=80), pop #2 (rpos=160), push #5 (write_pos=160),
		 * pop #3 (rpos=240 -> points at wrap marker!), push #6 (write_pos=240 == rpos!) */
		CHECK(xring_shub_ring_pop(&rreg, out, sizeof(out), &out_len, &out_seq) == 0 && out_seq == 1, "reg pop 1");
		memset(p48, 4, sizeof(p48));
		CHECK(xring_shub_ring_push(&rreg, p48, sizeof(p48), 4) == 0, "reg push 4 wrap to 0");
		CHECK(xring_shub_ring_pop(&rreg, out, sizeof(out), &out_len, &out_seq) == 0 && out_seq == 2, "reg pop 2");
		memset(p48, 5, sizeof(p48));
		CHECK(xring_shub_ring_push(&rreg, p48, sizeof(p48), 5) == 0, "reg push 5 at 80");
		CHECK(xring_shub_ring_pop(&rreg, out, sizeof(out), &out_len, &out_seq) == 0 && out_seq == 3, "reg pop 3 -> rpos=240");
		memset(p48, 6, sizeof(p48));
		CHECK(xring_shub_ring_push(&rreg, p48, sizeof(p48), 6) == 0, "reg push 6 at 160 -> wpos=240==rpos");
		/* Now wpos==rpos==240 and ring holds unread #4,#5,#6: push #7 MUST return -ENOSPC! */
		memset(p48, 7, sizeof(p48));
		CHECK(xring_shub_ring_push(&rreg, p48, sizeof(p48), 7) == -ENOSPC,
		      "wpos==rpos==tail full ring must reject -ENOSPC (no overwrite of pkt 4)");
		/* Verify #4, #5, #6 all pop intact in order */
		for (u32 exp = 4; exp <= 6; exp++) {
			CHECK(xring_shub_ring_pop(&rreg, out, sizeof(out), &out_len, &out_seq) == 0 &&
			      out_seq == exp && out[0] == (u8)exp, "reg unread pkt intact after full tail rejection");
		}
		CHECK(xring_shub_ring_pop(&rreg, out, sizeof(out), &out_len, &out_seq) == -ENODATA, "reg drained");
	}

	/* High-contention tiny-ring TSan stress (280B cap, 3-packet capacity -> heavy full+wrap collisions) */
	{
		u8 *tiny_shm = (u8 *)calloc(1, XRING_SHUB_SHM_HDR_SIZE + 280);
		CHECK(tiny_shm != NULL, "alloc tiny wrap-stress SHM");
		if (tiny_shm) {
			struct tsan_ring_ctx tctx;
			pthread_t tp, tc;

			memset(&tctx, 0, sizeof(tctx));
			tctx.total_to_send = 1000;
			atomic_init(&tctx.sent, 0);
			atomic_init(&tctx.received, 0);
			atomic_init(&tctx.errors, 0);
			CHECK(xring_shub_ring_init(&tctx.ring, tiny_shm, XRING_SHUB_SHM_HDR_SIZE + 280, true) == 0,
			      "init tiny ring");
			CHECK(pthread_create(&tp, NULL, tsan_producer, &tctx) == 0, "spawn tiny producer");
			CHECK(pthread_create(&tc, NULL, tsan_consumer, &tctx) == 0, "spawn tiny consumer");
			pthread_join(tp, NULL);
			pthread_join(tc, NULL);
			CHECK(atomic_load(&tctx.errors) == 0, "tiny-ring TSan stress zero errors");
			CHECK(atomic_load(&tctx.sent) == 1000 && atomic_load(&tctx.received) == 1000,
			      "tiny-ring TSan stress 1000/1000 frames delivered in order");
			free(tiny_shm);
		}
	}

	/* Multi-threaded TSan stress across 32 KiB real-size SensorHub ring */
	u8 *shm32k = (u8 *)calloc(1, XRING_SHUB_SHM_SIZE);
	CHECK(shm32k != NULL, "alloc 32 KiB SHM");
	if (shm32k) {
		struct tsan_ring_ctx ctx;
		pthread_t tp, tc;

		memset(&ctx, 0, sizeof(ctx));
		ctx.total_to_send = 2000;
		atomic_init(&ctx.sent, 0);
		atomic_init(&ctx.received, 0);
		atomic_init(&ctx.errors, 0);
		CHECK(xring_shub_ring_init(&ctx.ring, shm32k, XRING_SHUB_SHM_SIZE, true) == 0, "init 32K ring");
		CHECK(pthread_create(&tp, NULL, tsan_producer, &ctx) == 0, "spawn producer");
		CHECK(pthread_create(&tc, NULL, tsan_consumer, &ctx) == 0, "spawn consumer");
		pthread_join(tp, NULL);
		pthread_join(tc, NULL);
		CHECK(atomic_load(&ctx.errors) == 0, "TSan ring stress zero errors");
		CHECK(atomic_load(&ctx.sent) == 2000 && atomic_load(&ctx.received) == 2000,
		      "TSan ring stress 2000/2000 frames delivered in order");
		free(shm32k);
	}
}

static u64 l1_test_count2ns(u64 cnt)
{
	return cnt * 500ULL; /* 2 MHz mock counter -> 0.5 us/tick */
}

struct mpam_mock_msc_ctx {
	pthread_mutex_t cpuidle_mtx;
	pthread_mutex_t part_sel_mtx;
	bool cpuidle_locked;
	bool config_lock;
	u32 regs[0x4000 / 4];
	u32 part_cpbm[16];
	u32 part_mbw[16];
	_Atomic int violations;
	_Atomic int ops;
};

static int mpam_mock_write(struct mpam_mock_msc_ctx *m, u32 reg, u32 val)
{
	if (!m->cpuidle_locked)
		return -EPERM;
	if (!xring_mpam_dsu120_reg_write_allowed(reg))
		return -EOPNOTSUPP;
	if (reg + 4U > sizeof(m->regs))
		return -ERANGE;
	if (!m->config_lock)
		m->regs[reg / 4U] = val;
	return 0;
}

static void *tsan_mpam_worker(void *arg)
{
	struct mpam_mock_msc_ctx *m = (struct mpam_mock_msc_ctx *)arg;
	static const u32 cpbms[4] = { 0xFFU, 0xFFU, 0x3FU, 0x03U };
	static const u32 mbws[4]  = { 3U, 0U, 1U, 63U }; /* STRIDEM1: 0=max BW, 63=min BW */

	for (int iter = 0; iter < 500; iter++) {
		u16 pid = (u16)(iter & 3);
		u32 enc_c = 0U, enc_m = 0U;

		if (xring_mpam_encode_cpbm(cpbms[pid], 8U, &enc_c) != 0 ||
		    xring_mpam_encode_mbw_prop(mbws[pid], true, 6U, &enc_m) != 0) {
			atomic_fetch_add(&m->violations, 1);
			continue;
		}
		pthread_mutex_lock(&m->cpuidle_mtx);
		m->cpuidle_locked = true;
		pthread_mutex_lock(&m->part_sel_mtx);
		if (mpam_mock_write(m, XRING_MPAMCFG_PART_SEL, pid) != 0 ||
		    mpam_mock_write(m, XRING_MPAMCFG_CPBM, enc_c) != 0 ||
		    mpam_mock_write(m, XRING_MPAMCFG_MBW_PROP, enc_m) != 0 ||
		    mpam_mock_write(m, XRING_MPAMCFG_MBW_MAX_FORBIDDEN, 1U) != -EOPNOTSUPP ||
		    mpam_mock_write(m, XRING_MPAMCFG_PRI_FORBIDDEN, 1U) != -EOPNOTSUPP ||
		    mpam_mock_write(m, XRING_MSMON_CFG_MON_SEL_FORBIDDEN, 0U) != -EOPNOTSUPP) {
			atomic_fetch_add(&m->violations, 1);
		}
		m->part_cpbm[pid] = m->regs[XRING_MPAMCFG_CPBM / 4U];
		m->part_mbw[pid] = m->regs[XRING_MPAMCFG_MBW_PROP / 4U];
		if (m->part_cpbm[pid] != enc_c || m->part_mbw[pid] != enc_m)
			atomic_fetch_add(&m->violations, 1);
		pthread_mutex_unlock(&m->part_sel_mtx);
		m->cpuidle_locked = false;
		pthread_mutex_unlock(&m->cpuidle_mtx);
		atomic_fetch_add(&m->ops, 1);
	}
	return NULL;
}

static void test_k3_four_driver_cores(void)
{
	/* 1. xring_sys_pm 10-segment formatter, 5 coprocessors, vote bits, PL031 RTC */
	{
		u8 shm[XRING_SYS_PM_SHM_SIZE];
		struct xring_sys_pm_shm_layout lay;
		char fmt_buf[8192];
		char tiny_buf[16];
		size_t written = 0U;
		u8 voters[XRING_SYS_PM_VOTER_BITS];
		u32 vcnt = 0U;
		u32 mr = 0U, ctrl = 0U;
		struct xring_pm_subsys_lp ovf_lp = { 10ULL, 5ULL, ~0ULL - 5ULL, 1ULL };

		memset(shm, 0, sizeof(shm));
		memset(&lay, 0, sizeof(lay));
		lay.stage_ts[0].start_cnt = 100ULL;
		lay.stage_ts[0].end_cnt = 500ULL; /* 400 * 500ns = 200us */
		lay.stage_ts[13].start_cnt = 500ULL;
		lay.stage_ts[13].end_cnt = 400ULL; /* end < start ignored */
		/* All 5 coprocessors */
		for (u32 s = 0U; s < XRING_SYS_PM_SUBSYS_LP_CNT; s++) {
			lay.subsys_lp[s].last_entry = 1000ULL + s * 100ULL;
			lay.subsys_lp[s].last_exit = (s == 0U || s == 4U) ? 500ULL : 2000ULL;
			lay.subsys_lp[s].total_duration = 5000ULL * (s + 1U);
			lay.subsys_lp[s].count = s + 1U;
		}
		lay.crit_ts[0] = 123456ULL;
		lay.crit_ts[10] = 654321ULL;
		lay.sys_st_vote_bit[0] = 0x7FU; /* all 7 voters 0..6 */
		lay.sys_st_vote_bit[5] = 0x80U; /* bit 7 ignored in 0..6 voter decode */
		for (u32 s = 0U; s < XRING_SYS_PM_VOTE_ST_CNT; s++)
			lay.enter_cnt[s] = (s + 1U) * 10U;
		lay.sw_wksrc_cnt[0] = 3;
		lay.sw_wksrc_cnt[1] = -2; /* negative ignored */
		lay.sw_wksrc_cnt[2] = 7;
		for (u32 w = 0U; w < XRING_SYS_PM_WKSRC_SUBSYS; w++) {
			lay.wksrc_stat[w].cur_wksrc = w + 1U;
			lay.wksrc_stat[w].entries[w + 1U].cnt = (s32)(w + 10U);
			lay.wksrc_stat[w].entries[37].cnt = 2;
		}
		lay.last_wakeup.last_ipc_subsys = 1U; /* shub */
		lay.last_wakeup.last_ipc_id = 46U;
		lay.last_wakeup.last_gpio_subsys = 3U; /* lpcore */
		lay.last_wakeup.last_gpio_id = 80U;
		lay.ipc_wakeup_cnt[0] = 1;
		lay.ipc_wakeup_cnt[46] = 9;
		lay.gpio_wakeup_cnt[0] = 2;
		lay.gpio_wakeup_cnt[80] = 15;
		memcpy(shm, &lay, sizeof(lay));

		CHECK(xring_sys_pm_format_shm(shm, sizeof(shm), 3000ULL, l1_test_count2ns,
					      fmt_buf, sizeof(fmt_buf), &written) == 0,
		      "k3 sys_pm 10KB 10-seg format succeeds");
		CHECK(written > 200U && written < sizeof(fmt_buf), "k3 sys_pm formatted length sane");
		CHECK(strstr(fmt_buf, "0 took 200 us\n") != NULL, "k3 sys_pm seg1 stage0 duration");
		CHECK(strstr(fmt_buf, "13 took") == NULL, "k3 sys_pm seg1 reversed stage skipped");
		CHECK(strstr(fmt_buf, "[subsys 0:xctrl_cpu] count=1 entry=1000 exit=500 total=7000\n") != NULL,
		      "k3 sys_pm seg2 xctrl_cpu live residency");
		CHECK(strstr(fmt_buf, "[subsys 1:shub]") != NULL, "k3 sys_pm seg2 shub present");
		CHECK(strstr(fmt_buf, "[subsys 2:adsp]") != NULL, "k3 sys_pm seg2 adsp present");
		CHECK(strstr(fmt_buf, "[subsys 3:lpcore]") != NULL, "k3 sys_pm seg2 lpcore present");
		CHECK(strstr(fmt_buf, "[subsys 4:xrse] count=5 entry=1400 exit=500 total=26600\n") != NULL,
		      "k3 sys_pm seg2 xrse live residency");
		CHECK(strstr(fmt_buf, "0 at 123456\n") != NULL && strstr(fmt_buf, "10 at 654321\n") != NULL,
		      "k3 sys_pm seg3 crit_ts endpoints");
		CHECK(strstr(fmt_buf, "sys_st: 0, vote bit: 0x7f\n") != NULL &&
		      strstr(fmt_buf, " -(bit6) voter:6\n") != NULL,
		      "k3 sys_pm seg4 vote bits 0..6");
		CHECK(strstr(fmt_buf, "5 enter cnt: 60\n") != NULL, "k3 sys_pm seg5 enter_cnt");
		CHECK(strstr(fmt_buf, "sw_wksrc:2 wakeup normal 7 times\n") != NULL,
		      "k3 sys_pm seg6 sw_wksrc_cnt");
		CHECK(strstr(fmt_buf, "wksrc_subsys:lpcore\n") != NULL &&
		      strstr(fmt_buf, "cur wksrc:[4](13)\n") != NULL &&
		      strstr(fmt_buf, "wksrc:37(2)\n") != NULL,
		      "k3 sys_pm seg7 wksrc_stat[0..3] entries[1..37]");
		CHECK(strstr(fmt_buf, "[ipc46] wakeup shub\n") != NULL &&
		      strstr(fmt_buf, "[gpio80] wakeup lpcore\n") != NULL,
		      "k3 sys_pm seg8 last_wakeup");
		CHECK(strstr(fmt_buf, "ipc46(9)\n") != NULL && strstr(fmt_buf, "gpio80(15)\n") != NULL,
		      "k3 sys_pm seg9/10 ipc46 & gpio80");

		/* Tiny buffer clamping (no overflow, NUL-terminated) */
		CHECK(xring_sys_pm_format_shm(shm, sizeof(shm), 3000ULL, NULL,
					      tiny_buf, sizeof(tiny_buf), &written) == 0 &&
		      written == sizeof(tiny_buf) - 1U && tiny_buf[sizeof(tiny_buf) - 1U] == '\0',
		      "k3 sys_pm tiny output buffer safely clamped");
		/* NULL / 0-cap / 1-byte-short truncation rejected */
		CHECK(xring_sys_pm_format_shm(NULL, sizeof(shm), 0ULL, NULL, fmt_buf, sizeof(fmt_buf), NULL) == -EINVAL,
		      "k3 sys_pm NULL buf -> -EINVAL");
		CHECK(xring_sys_pm_format_shm(shm, 0xDC3U, 0ULL, NULL, fmt_buf, sizeof(fmt_buf), NULL) == -EINVAL,
		      "k3 sys_pm 0xDC3 (1B short) -> -EINVAL");
		CHECK(xring_sys_pm_format_shm(shm, sizeof(shm), 0ULL, NULL, fmt_buf, 0U, NULL) == -EINVAL,
		      "k3 sys_pm 0 out_cap -> -EINVAL");
		/* Saturating u64 residency addition prevents wraparound */
		CHECK(xring_sys_pm_subsys_effective_dur(&ovf_lp, 100ULL) == ~0ULL,
		      "k3 sys_pm u64 residency saturates without overflow");
		/* Invalid cur_wksrc >= 38 triggers -EPROTO and zeroes output buffer */
		lay.wksrc_stat[2].cur_wksrc = 38U;
		memcpy(shm, &lay, sizeof(lay));
		memset(fmt_buf, 0x5A, sizeof(fmt_buf));
		CHECK(xring_sys_pm_format_shm(shm, sizeof(shm), 3000ULL, NULL,
					      fmt_buf, sizeof(fmt_buf), &written) == -EPROTO &&
		      fmt_buf[0] == '\0' && fmt_buf[128] == '\0' && written == 0U,
		      "k3 sys_pm cur_wksrc=38 -> -EPROTO zeroed");
		lay.wksrc_stat[2].cur_wksrc = 3U;
		lay.last_wakeup.last_gpio_subsys = 4U;
		memcpy(shm, &lay, sizeof(lay));
		CHECK(xring_sys_pm_format_shm(shm, sizeof(shm), 3000ULL, NULL,
					      fmt_buf, sizeof(fmt_buf), &written) == -EPROTO,
		      "k3 sys_pm gpio_subsys=4 -> -EPROTO");

		/* Voter decode & names */
		CHECK(xring_sys_pm_decode_vote_bits(0xFFU, voters, &vcnt) == 0 && vcnt == 7U,
		      "k3 sys_pm voter decode caps at 7 bits (0..6)");
		CHECK(xring_sys_pm_decode_vote_bits(0x00U, NULL, &vcnt) == -EINVAL,
		      "k3 sys_pm voter decode NULL rejected");
		CHECK(xring_sys_pm_subsys_name(5U) == NULL && xring_sys_pm_wksrc_subsys_name(4U) == NULL,
		      "k3 sys_pm OOB subsys names return NULL");

		/* PL031 LMS RTC alarm exact calculation & edge cases */
		CHECK(xring_sys_pm_rtc_calc_alarm(0x100U, 60U, 0xAAU, &mr, &ctrl) == 0 &&
		      mr == 0x13CU && ctrl == 0xA9U,
		      "k3 sys_pm RTC alarm sets MR and (CR & ~3) | 1");
		CHECK(xring_sys_pm_rtc_calc_alarm(0xFFFFFFFFU, 5U, 0x03U, &mr, &ctrl) == 0 &&
		      mr == 4U && ctrl == 0x01U,
		      "k3 sys_pm RTC alarm u32 wraparound");
		CHECK(xring_sys_pm_rtc_calc_alarm(10U, 0U, 0U, &mr, &ctrl) == -EINVAL,
		      "k3 sys_pm RTC delay==0 rejected");
		CHECK(xring_sys_pm_rtc_calc_alarm(10U, 1U, 0U, NULL, &ctrl) == -EINVAL,
		      "k3 sys_pm RTC NULL out rejected");
	}

	/* 2. xr_cpuidle TEO + walt arrival truncation + domain_idle_gov */
	{
		static const struct xring_teo_state_desc states[4] = {
			{ 1U, 1U, false },
			{ 150U, 50U, false },
			{ 1200U, 300U, false },
			{ 5000U, 1000U, false },
		};
		struct xring_teo_cpu tc;
		struct xring_domain_idle_hist dh;
		bool stop_tick = false;
		bool trunc = false;
		enum xring_idle_reason rsn = XRING_IDLE_ORIGIN;

		xring_teo_cpu_reset(&tc);
		CHECK(xring_teo_truncate_sleep_us(-500LL, 1000LL, 2000LL, &trunc) == 0ULL && !trunc,
		      "k3 teo negative sleep clamped to 0");
		CHECK(xring_teo_truncate_sleep_us(8000000LL, 1000000LL, 1000000LL, &trunc) == 8000ULL && !trunc,
		      "k3 teo no future walt arrival keeps timer sleep");
		CHECK(xring_teo_truncate_sleep_us(8000000LL, 1000000LL, 1400000LL, &trunc) == 400ULL && trunc,
		      "k3 teo future walt arrival truncates 8ms -> 400us");
		CHECK(xring_teo_truncate_sleep_us(500000LL, 1000000LL, 9000000LL, &trunc) == 500ULL && !trunc,
		      "k3 teo distant walt arrival does not extend sleep");
		CHECK(xring_teo_truncate_sleep_us(5000000LL, 1000000LL, INT64_MAX, &trunc) == 5000ULL && !trunc,
		      "k3 teo KTIME_MAX walt arrival keeps timer sleep without overflow");
		CHECK(xring_teo_truncate_sleep_us(5000000LL, 1000000LL, 500000LL, &trunc) == 5000ULL && !trunc,
		      "k3 teo past walt arrival ignored");

		CHECK(xring_teo_select(&tc, states, 4U, 10000000LL, 0LL, 0LL, 5000U, 4U,
				       4000ULL, false, false, &stop_tick, &rsn) == 3 && stop_tick,
		      "k3 teo selects deepest state 3 for 10ms sleep");
		CHECK(xring_teo_select(&tc, states, 4U, 10000000LL, 1000000LL, 1500000LL, 5000U, 4U,
				       4000ULL, false, false, &stop_tick, &rsn) == 1 && rsn == XRING_IDLE_PREDICT,
		      "k3 teo walt arrival 500us drops state 3 -> 1");
		CHECK(xring_teo_select(&tc, states, 4U, 10000000LL, 0LL, 0LL, 200U, 4U,
				       4000ULL, false, false, &stop_tick, &rsn) == 1 && rsn == XRING_IDLE_LATENCY,
		      "k3 teo latency constraint 200us caps at state 1");
		CHECK(xring_teo_select(&tc, states, 4U, 10000000LL, 0LL, 0LL, 5000U, 2U,
				       4000ULL, false, false, &stop_tick, &rsn) == 1 && rsn == XRING_IDLE_LIMITED,
		      "k3 teo allowed_depth=2 caps at state 1");
		/* Short sleep (300us < state[2].residency=1200us): constraint did NOT truncate choice */
		CHECK(xring_teo_select(&tc, states, 4U, 300000LL, 0LL, 0LL, 5000U, 2U,
				       4000ULL, false, false, &stop_tick, &rsn) == 1 && rsn == XRING_IDLE_ORIGIN,
		      "k3 teo short sleep under allowed_depth=2 keeps ORIGIN for learning");
		CHECK(xring_teo_select(&tc, states, 4U, 300000LL, 0LL, 0LL, 200U, 4U,
				       4000ULL, false, false, &stop_tick, &rsn) == 1 && rsn == XRING_IDLE_ORIGIN,
		      "k3 teo short sleep under latency=200us keeps ORIGIN for learning");
		CHECK(xring_teo_select(&tc, states, 4U, 10000000LL, 0LL, 0LL, 5000U, 4U,
				       4000ULL, true, false, &stop_tick, &rsn) == 0 && !stop_tick && rsn == XRING_IDLE_IPI,
		      "k3 teo ipi_pending forces WFI state 0");
		{
			struct xring_teo_state_desc s_dis[2] = {
				{ 1U, 1U, true },
				{ 150U, 50U, false },
			};
			CHECK(xring_teo_select(&tc, s_dis, 2U, 10000000LL, 0LL, 0LL, 5000U, 2U,
					       4000ULL, true, false, &stop_tick, &rsn) == 1 && rsn == XRING_IDLE_IPI,
			      "k3 teo ipi_pending skips disabled state 0");
		}
		CHECK(xring_teo_select(&tc, states, 4U, 10000LL, 0LL, 0LL, 10U, 4U,
				       4000ULL, false, true, &stop_tick, &rsn) == 3 && rsn == XRING_IDLE_HALTED,
		      "k3 teo cpu_halted enters deepest allowed state 3");
		CHECK(xring_teo_select(&tc, states, 0U, 10000LL, 0LL, 0LL, 5000U, 4U,
				       4000ULL, false, false, &stop_tick, &rsn) == 0,
		      "k3 teo state_count=0 safely returns 0");

		/* Intercept training */
		xring_teo_cpu_reset(&tc);
		for (int i = 0; i < 10; i++) {
			tc.last_sleep_us = 10000ULL;
			xring_teo_update(&tc, states, 4U, 250ULL, 4000ULL);
		}
		CHECK(xring_teo_select(&tc, states, 4U, 10000000LL, 0LL, 0LL, 5000U, 4U,
				       4000ULL, false, false, &stop_tick, &rsn) == 1 &&
		      !stop_tick && rsn == XRING_IDLE_PREDICT,
		      "k3 teo repeated 250us intercepts pick state 1 and keep tick");

		/* domain_idle_gov admission & ring wraparound */
		xring_domain_idle_init(&dh, true, true);
		CHECK(xring_domain_idle_power_down_ok(NULL, 0ULL, 5000U), "k3 domain NULL allows");
		CHECK(!xring_domain_idle_power_down_ok(&dh, 999ULL, 1000U), "k3 domain short timer denied");
		CHECK(xring_domain_idle_power_down_ok(&dh, 5000ULL, 1000U), "k3 domain warmup allowed");
		for (int i = 0; i < 6; i++)
			xring_domain_idle_record(&dh, 300U);
		/* History vetoes XRING_DOMAIN_MAX_CONSEC_DENIES times, then allows 1 probe escape */
		{
			bool all_denied = true;
			for (u32 k = 0U; k < XRING_DOMAIN_MAX_CONSEC_DENIES; k++) {
				if (xring_domain_idle_power_down_ok(&dh, 20000ULL, 1000U))
					all_denied = false;
			}
			CHECK(all_denied, "k3 domain short history vetoes up to max_consec_denies");
			CHECK(xring_domain_idle_power_down_ok(&dh, 20000ULL, 1000U) && dh.probe_escapes == 1ULL,
			      "k3 domain probe escape prevents permanent cluster lockout");
			/* Short timer ALWAYS denied regardless of consecutive count */
			bool timer_always_denied = true;
			for (u32 k = 0U; k < XRING_DOMAIN_MAX_CONSEC_DENIES + 4U; k++) {
				if (xring_domain_idle_power_down_ok(&dh, 500ULL, 1000U))
					timer_always_denied = false;
			}
			CHECK(timer_always_denied, "k3 domain short timer never bypassed by probe escape");
		}
		for (int i = 0; i < 8; i++)
			xring_domain_idle_record(&dh, 4000U);
		CHECK(xring_domain_idle_power_down_ok(&dh, 20000ULL, 1000U), "k3 domain long history recovers");
		dh.enabled = false;
		CHECK(xring_domain_idle_power_down_ok(&dh, 10ULL, 5000U), "k3 domain disabled allows");
	}

	/* 3. xring_mpam DSU-120 TRM 102547 whitelist, encoding, telemetry & TSan concurrency */
	{
		u32 enc = 0U, bg_c = 0U, bg_m = 0U;
		struct xring_mpam_tier_cfg tcfg;
		static const u32 forbidden[] = {
			0x0108U, 0x0200U, 0x0208U, 0x0220U, 0x0400U, 0x0600U,
			0x0800U, 0x0810U, 0x0818U, 0x0820U, 0x0828U, 0x0840U,
			0x0860U, 0x0880U, 0x2000U,
		};
		for (size_t i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); i++) {
			CHECK(!xring_mpam_dsu120_reg_write_allowed(forbidden[i]),
			      "k3 mpam TRM forbidden offset blocked");
		}
		CHECK(xring_mpam_dsu120_reg_write_allowed(XRING_MPAMF_ECR_OFF) &&
		      xring_mpam_dsu120_reg_write_allowed(XRING_MPAMF_ESR_OFF) &&
		      xring_mpam_dsu120_reg_write_allowed(XRING_MPAMCFG_PART_SEL) &&
		      xring_mpam_dsu120_reg_write_allowed(XRING_MPAMCFG_CPBM) &&
		      xring_mpam_dsu120_reg_write_allowed(XRING_MPAMCFG_MBW_PROP),
		      "k3 mpam TRM allowed offsets permitted");
		CHECK(xring_mpam_encode_cpbm(0x01U, 8U, &enc) == 0 && enc == 0x01U, "k3 mpam cpbm 0x01");
		CHECK(xring_mpam_encode_cpbm(0xFFU, 8U, &enc) == 0 && enc == 0xFFU, "k3 mpam cpbm 0xff");
		CHECK(xring_mpam_encode_cpbm(0x00U, 8U, &enc) == -EINVAL, "k3 mpam cpbm 0 rejected");
		CHECK(xring_mpam_encode_cpbm(0x10U, 4U, &enc) == -EINVAL, "k3 mpam cpbm > width rejected");
		CHECK(xring_mpam_encode_cpbm(0x01U, 0U, &enc) == -EINVAL, "k3 mpam cpbm width 0 rejected");
		CHECK(xring_mpam_encode_cpbm(0x01U, 9U, &enc) == -EINVAL, "k3 mpam cpbm width > 8 rejected");
		CHECK(xring_mpam_encode_mbw_prop(0U, true, 6U, &enc) == 0 && enc == XRING_MPAMCFG_MBW_PROP_EN,
		      "k3 mpam mbw_prop 0 enabled");
		CHECK(xring_mpam_encode_mbw_prop(63U, false, 6U, &enc) == 0 && enc == 63U,
		      "k3 mpam mbw_prop 63 disabled");
		CHECK(xring_mpam_encode_mbw_prop(64U, true, 6U, &enc) == -EINVAL, "k3 mpam mbw_prop 64 rejected");
		CHECK(xring_mpam_encode_mbw_prop(1U, true, 0U, &enc) == -EINVAL, "k3 mpam bwa_wd 0 rejected");
		CHECK(xring_mpam_encode_mbw_prop(1U, true, 7U, &enc) == -EINVAL, "k3 mpam bwa_wd > 6 rejected");
		/* ARM MPAM STRIDEM1 = stride - 1: smaller value = higher relative BW share */
		{
			struct xring_mpam_tier_cfg tfg, tint, tdef, tbg;
			CHECK(xring_mpam_get_tier_cfg(XRING_MPAM_TIER_FOREGROUND, &tfg) == 0 &&
			      tfg.cpbm == 0xFFU && tfg.mbw_prop == 0U,
			      "k3 mpam foreground tier 8 ways / STRIDEM1=0 (stride 1, max BW)");
			CHECK(xring_mpam_get_tier_cfg(XRING_MPAM_TIER_INTERACTIVE, &tint) == 0 &&
			      tint.cpbm == 0x3FU && tint.mbw_prop == 1U,
			      "k3 mpam interactive tier 6 ways / STRIDEM1=1 (stride 2, 1/2 BW)");
			CHECK(xring_mpam_get_tier_cfg(XRING_MPAM_TIER_DEFAULT, &tdef) == 0 &&
			      tdef.cpbm == 0xFFU && tdef.mbw_prop == 3U,
			      "k3 mpam default tier 8 ways / STRIDEM1=3 (stride 4, 1/4 BW)");
			CHECK(xring_mpam_get_tier_cfg(XRING_MPAM_TIER_BACKGROUND, &tbg) == 0 &&
			      tbg.cpbm == 0x03U && tbg.mbw_prop == 63U,
			      "k3 mpam background tier 2 ways / STRIDEM1=63 (stride 64, 1:64 BW)");
			CHECK(tfg.mbw_prop < tint.mbw_prop && tint.mbw_prop < tdef.mbw_prop &&
			      tdef.mbw_prop < tbg.mbw_prop,
			      "k3 mpam STRIDEM1 strictly monotonic (fg < interactive < default < bg)");
		}
		CHECK(xring_mpam_get_tier_cfg(XRING_MPAM_TIER_MAX, &tcfg) == -EINVAL,
		      "k3 mpam invalid tier rejected");
		CHECK(xring_mpam_dsu_telemetry_adjust(1000ULL, 200ULL, 1000ULL, 400ULL, &bg_c, &bg_m) == 0 &&
		      bg_c == 0x03U && bg_m == 63U, "k3 mpam telemetry heavy contention STRIDEM1=63 (1:64)");
		CHECK(xring_mpam_dsu_telemetry_adjust(1000ULL, 100ULL, 1000ULL, 900ULL, &bg_c, &bg_m) == 0 &&
		      bg_c == 0x07U && bg_m == 31U, "k3 mpam telemetry moderate contention STRIDEM1=31 (1:32)");
		CHECK(xring_mpam_dsu_telemetry_adjust(1000ULL, 10ULL, 1000ULL, 1400ULL, &bg_c, &bg_m) == 0 &&
		      bg_c == 0x0FU && bg_m == 7U, "k3 mpam telemetry low contention STRIDEM1=7 (1:8)");
		CHECK(xring_mpam_dsu_telemetry_adjust(100ULL, 101ULL, 100ULL, 100ULL, &bg_c, &bg_m) == -EINVAL,
		      "k3 mpam telemetry refill > access rejected");

		/* 4-thread TSan concurrency test on mock MSC atomic PART_SEL + CPBM/MBW_PROP */
		struct mpam_mock_msc_ctx *mctx = (struct mpam_mock_msc_ctx *)calloc(1, sizeof(*mctx));
		CHECK(mctx != NULL, "alloc mock MPAM MSC");
		if (mctx) {
			pthread_t th[4];

			pthread_mutex_init(&mctx->cpuidle_mtx, NULL);
			pthread_mutex_init(&mctx->part_sel_mtx, NULL);
			atomic_init(&mctx->violations, 0);
			atomic_init(&mctx->ops, 0);
			CHECK(mpam_mock_write(mctx, XRING_MPAMCFG_CPBM, 0xFFU) == -EPERM,
			      "k3 mpam unlocked MMIO write rejected -EPERM");
			for (int t = 0; t < 4; t++)
				CHECK(pthread_create(&th[t], NULL, tsan_mpam_worker, mctx) == 0,
				      "spawn mpam tsan worker");
			for (int t = 0; t < 4; t++)
				pthread_join(th[t], NULL);
			CHECK(atomic_load(&mctx->violations) == 0 && atomic_load(&mctx->ops) == 2000,
			      "k3 mpam 4-thread TSan 2000 ops zero violations");
			pthread_mutex_destroy(&mctx->part_sel_mtx);
			pthread_mutex_destroy(&mctx->cpuidle_mtx);
			free(mctx);
		}
	}

	/* 4. MT6639 gen4m regulatory country-code policy */
	{
		bool allow = false;
		u16 bw = 0U;
		u8 ch = 0U, rules = 0U;
		u32 fl = XRING_CHAN_FLAG_ALL_6G_LIM;
		s32 mrp = -1, mp = 0;

		CHECK(xring_mt6639_regdom_policy('U', 'S', false, &allow, &bw, &ch, &rules) == 0 &&
		      allow && bw == 320U && ch == 60U && rules == 5U,
		      "k3 gen4m US default keeps 6GHz 320MHz");
		CHECK(xring_mt6639_regdom_policy('u', 's', true, &allow, &bw, &ch, &rules) == 0 &&
		      allow && bw == 320U && ch == 60U,
		      "k3 gen4m US with cn_6ghz_ext=1 untouched");
		CHECK(xring_mt6639_regdom_policy('C', 'N', false, &allow, &bw, &ch, &rules) == 0 &&
		      !allow && bw == 0U && ch == 0U && rules == 4U,
		      "k3 gen4m CN default (cn_6ghz_ext=0) compliant 4 rules");
		CHECK(xring_mt6639_regdom_policy('C', 'N', true, &allow, &bw, &ch, &rules) == 0 &&
		      allow && bw == 320U && ch == 60U && rules == 5U,
		      "k3 gen4m CN opt-in (cn_6ghz_ext=1) 60ch 320MHz");
		CHECK(xring_mt6639_regdom_policy('M', 'V', true, &allow, &bw, &ch, &rules) == 0 && !allow,
		      "k3 gen4m Group5 MV untouched by cn_6ghz_ext");
		CHECK(xring_mt6639_regdom_policy('1', '2', false, &allow, &bw, &ch, &rules) == -EINVAL,
		      "k3 gen4m invalid alpha2 rejected");

		xring_mt6639_apply_cn_6g_restore('C', 'N', false, &fl, &mrp, &mp, 0);
		CHECK(fl == XRING_CHAN_FLAG_ALL_6G_LIM && mrp == -1 && mp == 0,
		      "k3 gen4m restore no-op when cn_6ghz_ext=0");
		xring_mt6639_apply_cn_6g_restore('C', 'N', true, &fl, &mrp, &mp, 0);
		CHECK(fl == 0U && mrp == 30 && mp == 30,
		      "k3 gen4m restore clears flags & applies 30dBm floor when cn_6ghz_ext=1");
	}

	/* 5. K-6.5a MT6639 v4.1 full tri-band CN, FW domain A/B map & f1_kalBoostCpu */
	{
		bool allow6 = false;
		u8 ch2 = 0U, ch5 = 0U, ch6 = 0U, rules = 0U, pwr = 0U;
		struct xring_f1_boost_plan bp;

		CHECK(xring_mt6639_v41_regdom_policy('C', 'N', true, &allow6, &ch2, &ch5, &ch6, &rules, &pwr) == 0 &&
		      allow6 && ch2 == 13U && ch5 == 28U && ch6 == 60U && rules == 6U && pwr == 63U,
		      "k3 v4.1 CN full tri-band 13/28/60 ch, 6 rules, 31.5 dBm");
		CHECK(xring_mt6639_v41_regdom_policy('C', 'N', false, &allow6, &ch2, &ch5, &ch6, &rules, &pwr) == 0 &&
		      !allow6 && ch2 == 13U && ch5 == 13U && ch6 == 0U && rules == 4U,
		      "k3 v4.1 CN ext=0 safe compliant fallback 4 rules");
		CHECK(xring_mt6639_v41_regdom_policy('B', 'H', true, &allow6, &ch2, &ch5, &ch6, &rules, &pwr) == 0 &&
		      !allow6 && ch6 == 0U,
		      "k3 v4.1 non-CN Group5 BH never force-enabled");
		CHECK(xring_mt6639_v41_regdom_policy('0', '0', true, &allow6, &ch2, &ch5, &ch6, &rules, &pwr) == -EINVAL &&
		      xring_mt6639_v41_regdom_policy('C', 'N', true, NULL, &ch2, &ch5, &ch6, &rules, &pwr) == -EINVAL,
		      "k3 v4.1 invalid alpha2 / NULL out rejected");

		CHECK(xring_mt6639_is_cn_u2(0x434EU) &&
		      xring_mt6639_is_cn_u2(0x4E43U) &&
		      !xring_mt6639_is_cn_u2(0x5553U),
		      "k3 v4.1 CN u2 detector matches both BE 0x434E and LE 0x4E43");
		CHECK(xring_mt6639_fw_country_map_u2(0x434EU, false) == 0x434EU &&
		      xring_mt6639_fw_country_map_u2(0x434EU, true) == 0x5553U &&
		      xring_mt6639_fw_country_map_u2(0x4E43U, false) == 0x4E43U &&
		      xring_mt6639_fw_country_map_u2(0x4E43U, true) == 0x5355U &&
		      xring_mt6639_fw_country_map_u2(0x4A50U, true) == 0x4A50U,
		      "k3 v4.1 FW V1 u2CountryCode BE/LE CN->US A/B mapping & JP passthrough");
		CHECK(xring_mt6639_fw_country_map_u4(0x00004E43U, false) == 0x00004E43U &&
		      xring_mt6639_fw_country_map_u4(0x00004E43U, true) == 0x00005355U &&
		      xring_mt6639_fw_country_map_u4(0x0000434EU, true) == 0x00005553U &&
		      xring_mt6639_fw_country_map_u4(0x0000504AU, true) == 0x0000504AU,
		      "k3 v4.1 FW V2 u4CountryCode LE/BE CN->US mapping & JP passthrough");

		CHECK(xring_f1_boost_cpu_plan(0, &bp) == 0 &&
		      bp.boost_lv == 0U && bp.little_freq_k == 0 && bp.big_freq_k == 0 &&
		      bp.cpu_mask == XRING_F1_CPU_MASK_NO_LIT && bp.util_min_uclamp == -1 &&
		      !bp.keep_pcie_wakeup && bp.wfdma_th == 0U,
		      "k3 f1_kalBoostCpu perfLv0 -> LV0 releases freq, mask=0x3FC, uclamp=-1");
		CHECK(xring_f1_boost_cpu_plan(5, &bp) == 0 &&
		      bp.boost_lv == 1U && bp.little_freq_k == 1000000 && bp.big_freq_k == 1000000 &&
		      bp.cpu_mask == XRING_F1_CPU_MASK_BIG && bp.util_min_uclamp == -1,
		      "k3 f1_kalBoostCpu perfLv5 -> LV1 1.0/1.0 GHz big mask 0x0F0");
		CHECK(xring_f1_boost_cpu_plan(8, &bp) == 0 &&
		      bp.boost_lv == 2U && bp.little_freq_k == 1400000 && bp.big_freq_k == 2000000 &&
		      bp.cpu_mask == XRING_F1_CPU_MASK_BIG && bp.util_min_uclamp == 819 &&
		      bp.keep_pcie_wakeup && bp.wfdma_th == 1U,
		      "k3 f1_kalBoostCpu perfLv8 -> LV2 1.4/2.0 GHz uclamp=819 pcie_keep=1");
		CHECK(xring_f1_boost_cpu_plan(9, &bp) == 0 &&
		      bp.boost_lv == 3U && bp.little_freq_k == 1600000 && bp.big_freq_k == 2800000 &&
		      bp.cpu_mask == XRING_F1_CPU_MASK_BIG_PRIME && bp.util_min_uclamp == 819 &&
		      bp.wfdma_th == 2U,
		      "k3 f1_kalBoostCpu perfLv9 -> LV3 1.6/2.8 GHz big+prime mask 0x3F0");
		CHECK(xring_f1_boost_cpu_plan(99, &bp) == 0 && bp.boost_lv == 3U && bp.big_freq_k == 2800000 &&
		      xring_f1_boost_cpu_plan(-5, &bp) == 0 && bp.boost_lv == 0U &&
		      xring_f1_boost_cpu_plan(0, NULL) == -EINVAL,
		      "k3 f1_kalBoostCpu clamps OOB perf levels and rejects NULL out");
		CHECK(xring_f1_util_min_pct_to_uclamp(0U) == -1 &&
		      xring_f1_util_min_pct_to_uclamp(100U) == 819 &&
		      xring_f1_util_min_pct_to_uclamp(999999U) == 819,
		      "k3 f1_kalSetTaskUtilMinPct clamps >100% safely without u32 shift overflow");
		CHECK(xring_f1_boost_margin_in_window(950ULL, 1000ULL) &&
		      xring_f1_boost_margin_in_window(1099ULL, 1000ULL) &&
		      !xring_f1_boost_margin_in_window(900ULL, 1000ULL) &&
		      !xring_f1_boost_margin_in_window(1100ULL, 1000ULL) &&
		      !xring_f1_boost_margin_in_window(0ULL, 0ULL),
		      "k3 f1_kalCheckBoostCpuMargin strict +-10% stable throughput window");
	}
}

struct k4_secmem_tsan_ctx {
	pthread_mutex_t lock;
	struct xring_k4_secmem_table tbl;
	_Atomic int ops;
	_Atomic int violations;
};

static void *k4_secmem_worker(void *arg)
{
	struct k4_secmem_tsan_ctx *ctx = (struct k4_secmem_tsan_ctx *)arg;
	u64 tid = (u64)(uintptr_t)pthread_self();

	for (u32 iter = 0; iter < 400; iter++) {
		u64 base = ((tid & 0xFFFFULL) << 20) | (u64)(iter + 1U);
		bool is_tui = (iter & 1U) == 0U;
		u32 heap_id = is_tui ? XRING_K4_SECMEM_HEAP_TUI : XRING_K4_SECMEM_HEAP_SYSTEM;
		u64 sfd = is_tui ? (XRING_K4_SECMEM_TUI_SFD_MASK | base) : (0x100000000ULL | base);
		u32 sz = 4096U * ((iter % 8U) + 1U);
		struct xring_k4_secmem_entry rel;
		bool freed = false;
		int rc;

		pthread_mutex_lock(&ctx->lock);
		rc = xring_k4_secmem_table_insert(&ctx->tbl, sfd, heap_id, sz, !is_tui);
		if (rc == 0) {
			if (xring_k4_secmem_table_get(&ctx->tbl, sfd) != 0)
				atomic_fetch_add(&ctx->violations, 1);
			if (xring_k4_secmem_table_remove(&ctx->tbl, sfd, &rel) != -EBUSY)
				atomic_fetch_add(&ctx->violations, 1);
			if (xring_k4_secmem_table_put(&ctx->tbl, sfd, &rel, &freed) != 0 || freed)
				atomic_fetch_add(&ctx->violations, 1);
			if (xring_k4_secmem_table_put(&ctx->tbl, sfd, &rel, &freed) != 0 ||
			    !freed || rel.sfd != sfd || rel.size != sz)
				atomic_fetch_add(&ctx->violations, 1);
		} else if (rc != -ENOSPC && rc != -EEXIST) {
			atomic_fetch_add(&ctx->violations, 1);
		}
		pthread_mutex_unlock(&ctx->lock);
		atomic_fetch_add(&ctx->ops, 1);
	}
	return NULL;
}

static void test_k4_secmem_mitee_ufs_fiemap(void)
{
	/* 1. mitee_dynamic_secmem table, 0x7<<60 mask, refcount, overflow & LIFO drain */
	{
		struct xring_k4_secmem_table tbl;
		struct xring_k4_secmem_entry out;
		u32 hid = 0U, sz = 0U;
		bool freed = false;
		u64 packed = xring_k4_secmem_encode_arg(XRING_K4_SECMEM_HEAP_SYSTEM, 0x200000U);

		xring_k4_secmem_decode_arg(packed, &hid, &sz);
		CHECK(hid == XRING_K4_SECMEM_HEAP_SYSTEM && sz == 0x200000U,
		      "k4 secmem encode/decode arg2 roundtrip");
		CHECK(strcmp(xring_k4_secmem_heap_name(XRING_K4_SECMEM_HEAP_TUI),
			     "xring_tui_display_tee") == 0,
		      "k4 secmem heap 0x1 -> xring_tui_display_tee");
		CHECK(strcmp(xring_k4_secmem_heap_name(XRING_K4_SECMEM_HEAP_SYSTEM), "system") == 0,
		      "k4 secmem heap 0x100 -> system");
		CHECK(xring_k4_secmem_heap_name(0x2U) == NULL,
		      "k4 secmem unknown heap rejected");
		CHECK(!xring_k4_secmem_size_valid(0U) &&
		      xring_k4_secmem_size_valid(4096U) &&
		      xring_k4_secmem_size_valid(XRING_K4_SECMEM_MAX_ALLOC_SIZE) &&
		      !xring_k4_secmem_size_valid(XRING_K4_SECMEM_MAX_ALLOC_SIZE + 1U),
		      "k4 secmem size bounds 1..1GiB");

		/* Disasm bics xzr, #0x7000000000000000, x0 requires ALL 3 bits set */
		CHECK(xring_k4_secmem_sfd_valid(XRING_K4_SECMEM_HEAP_TUI, 0x7000000000000001ULL),
		      "k4 secmem TUI sfd with 0x7<<60 accepted");
		CHECK(xring_k4_secmem_sfd_valid(XRING_K4_SECMEM_HEAP_TUI, 0xF000000012345678ULL),
		      "k4 secmem TUI sfd with 0xF<<60 accepted");
		CHECK(!xring_k4_secmem_sfd_valid(XRING_K4_SECMEM_HEAP_TUI, 0x6000000000000001ULL),
		      "k4 secmem TUI sfd missing bit60 rejected");
		CHECK(!xring_k4_secmem_sfd_valid(XRING_K4_SECMEM_HEAP_TUI, 0x5000000000000001ULL),
		      "k4 secmem TUI sfd missing bit61 rejected");
		CHECK(!xring_k4_secmem_sfd_valid(XRING_K4_SECMEM_HEAP_TUI, 0x3000000000000001ULL),
		      "k4 secmem TUI sfd missing bit62 rejected");
		CHECK(!xring_k4_secmem_sfd_valid(XRING_K4_SECMEM_HEAP_SYSTEM, 0ULL) &&
		      xring_k4_secmem_sfd_valid(XRING_K4_SECMEM_HEAP_SYSTEM, 1ULL),
		      "k4 secmem system sfd non-zero check");

		xring_k4_secmem_table_init(&tbl);
		CHECK(xring_k4_secmem_table_insert(&tbl, 0x7000000000000010ULL,
						   XRING_K4_SECMEM_HEAP_TUI, 0x10000U, false) == 0,
		      "k4 secmem insert TUI entry #1");
		CHECK(xring_k4_secmem_table_insert(&tbl, 0x7000000000000010ULL,
						   XRING_K4_SECMEM_HEAP_TUI, 0x10000U, false) == -EEXIST,
		      "k4 secmem duplicate sfd rejected (-EEXIST)");
		CHECK(xring_k4_secmem_table_insert(&tbl, 0x0000000100000020ULL,
						   XRING_K4_SECMEM_HEAP_SYSTEM, 0x20000U, true) == 0,
		      "k4 secmem insert system entry #2");
		CHECK(xring_k4_secmem_table_insert(&tbl, 0x0000000100000030ULL,
						   XRING_K4_SECMEM_HEAP_SYSTEM, 0x30000U, true) == 0,
		      "k4 secmem insert system entry #3");
		CHECK(tbl.active_count == 3U && tbl.total_bytes == 0x60000ULL,
		      "k4 secmem active_count and total_bytes accurate");

		/* Refcount get/busy/put semantics */
		CHECK(xring_k4_secmem_table_get(&tbl, 0x0000000100000020ULL) == 0,
		      "k4 secmem refcount get");
		CHECK(xring_k4_secmem_table_remove(&tbl, 0x0000000100000020ULL, &out) == -EBUSY,
		      "k4 secmem remove while refcount>1 returns -EBUSY");
		CHECK(xring_k4_secmem_table_put(&tbl, 0x0000000100000020ULL, &out, &freed) == 0 && !freed,
		      "k4 secmem first put decrements without freeing");
		CHECK(xring_k4_secmem_table_put(&tbl, 0x9999ULL, &out, &freed) == -ENOENT,
		      "k4 secmem put unknown sfd returns -ENOENT");
		CHECK(xring_k4_secmem_table_put(&tbl, 0ULL, &out, &freed) == -EINVAL,
		      "k4 secmem put zero sfd returns -EINVAL");

		/* LIFO drain must return #3 -> #2 -> #1 */
		CHECK(xring_k4_secmem_table_pop_lifo(&tbl, &out) &&
		      out.sfd == 0x0000000100000030ULL && out.has_attach,
		      "k4 secmem LIFO drain pops #3 first");
		CHECK(xring_k4_secmem_table_pop_lifo(&tbl, &out) &&
		      out.sfd == 0x0000000100000020ULL,
		      "k4 secmem LIFO drain pops #2 second");
		CHECK(xring_k4_secmem_table_pop_lifo(&tbl, &out) &&
		      out.sfd == 0x7000000000000010ULL && !out.has_attach,
		      "k4 secmem LIFO drain pops #1 last");
		CHECK(!xring_k4_secmem_table_pop_lifo(&tbl, &out) &&
		      tbl.active_count == 0U && tbl.total_bytes == 0ULL,
		      "k4 secmem LIFO drain empty state clean");

		/* 4 GiB total_bytes overflow guard */
		for (u32 i = 0; i < 4U; i++) {
			CHECK(xring_k4_secmem_table_insert(&tbl, 0xA000ULL + i,
							   XRING_K4_SECMEM_HEAP_SYSTEM,
							   XRING_K4_SECMEM_MAX_ALLOC_SIZE, true) == 0,
			      "k4 secmem 1GiB fill slot");
		}
		CHECK(xring_k4_secmem_table_insert(&tbl, 0xA099ULL,
						   XRING_K4_SECMEM_HEAP_SYSTEM, 4096U, true) == -EOVERFLOW,
		      "k4 secmem >4GiB pool rejected (-EOVERFLOW)");

		/* 64-entry -ENOSPC boundary */
		xring_k4_secmem_table_init(&tbl);
		for (u32 i = 0; i < XRING_K4_SECMEM_MAX_ENTRIES; i++) {
			(void)xring_k4_secmem_table_insert(&tbl, 0xB000ULL + i,
							   XRING_K4_SECMEM_HEAP_SYSTEM, 4096U, true);
		}
		CHECK(tbl.active_count == XRING_K4_SECMEM_MAX_ENTRIES,
		      "k4 secmem filled all 64 slots");
		CHECK(xring_k4_secmem_table_insert(&tbl, 0xBFFFULL,
						   XRING_K4_SECMEM_HEAP_SYSTEM, 4096U, true) == -ENOSPC,
		      "k4 secmem 65th slot returns -ENOSPC");

		/* 4-thread TSan concurrency stress (1600 lock-protected cycles) */
		struct k4_secmem_tsan_ctx *sctx = calloc(1, sizeof(*sctx));
		CHECK(sctx != NULL, "k4 secmem TSan ctx alloc");
		if (sctx) {
			pthread_t th[4];
			pthread_mutex_init(&sctx->lock, NULL);
			xring_k4_secmem_table_init(&sctx->tbl);
			for (int t = 0; t < 4; t++)
				pthread_create(&th[t], NULL, k4_secmem_worker, sctx);
			for (int t = 0; t < 4; t++)
				pthread_join(th[t], NULL);
			CHECK(atomic_load(&sctx->violations) == 0 &&
			      atomic_load(&sctx->ops) == 1600 &&
			      sctx->tbl.active_count == 0U &&
			      sctx->tbl.total_bytes == 0ULL,
			      "k4 secmem 4-thread TSan 1600 ops zero leaks/violations");
			pthread_mutex_destroy(&sctx->lock);
			free(sctx);
		}
	}

	/* 2. mitee ca_current_hash 16KiB align, metadata wire format, auth & FF-A lend */
	{
		const char *good_hex =
			"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
		const char *upper_hex =
			"0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef";
		const char *ca_path = "/vendor/bin/hw/android.hardware.drm-service.widevine";
		u64 aligned = 0ULL;
		u8 wire[256];
		size_t wlen = 0U, plen = 0U;
		u64 hlen = 0ULL;
		const char *hptr = NULL, *pptr = NULL;
		char long_path[132];
		struct xring_k4_ffa_lend_state lend;

		CHECK(xring_k4_mitee_align_code_size(1ULL, &aligned) == 0 && aligned == 0x4000ULL,
		      "k4 mitee align 1B -> 16KiB");
		CHECK(xring_k4_mitee_align_code_size(0x4000ULL, &aligned) == 0 && aligned == 0x4000ULL,
		      "k4 mitee align exact 16KiB");
		CHECK(xring_k4_mitee_align_code_size(0x4001ULL, &aligned) == 0 && aligned == 0x8000ULL,
		      "k4 mitee align 16KiB+1 -> 32KiB");
		CHECK(xring_k4_mitee_align_code_size(0ULL, &aligned) == -EINVAL &&
		      xring_k4_mitee_align_code_size(0x80000000ULL, &aligned) == -EINVAL,
		      "k4 mitee align rejects 0 and >=2GiB");

		CHECK(xring_k4_mitee_is_hex_digest65(good_hex) &&
		      !xring_k4_mitee_is_hex_digest65(upper_hex) &&
		      !xring_k4_mitee_is_hex_digest65("deadbeef"),
		      "k4 mitee hex digest65 lowercase validation");

		CHECK(xring_k4_mitee_pack_ca_metadata(0U, good_hex, ca_path, strlen(ca_path),
						      wire, sizeof(wire), &wlen) == 0 &&
		      wlen == 8U + 65U + strlen(ca_path),
		      "k4 mitee user CA metadata pack wire length");
		CHECK(xring_k4_mitee_unpack_ca_metadata(wire, wlen, &hlen, &hptr, &pptr, &plen) == 0 &&
		      hlen == 65U && strcmp(hptr, good_hex) == 0 &&
		      plen == strlen(ca_path) && memcmp(pptr, ca_path, plen) == 0,
		      "k4 mitee user CA metadata unpack exact match");

		/* Kernel CA login (0x80000000) skips hash (hash_field_len == 0) */
		CHECK(xring_k4_mitee_pack_ca_metadata(XRING_K4_TEE_LOGIN_REE_KERNEL, good_hex,
						      "kernel_ca", 9U, wire, sizeof(wire), &wlen) == 0 &&
		      wlen == 17U,
		      "k4 mitee kernel CA omits hash_field");
		CHECK(xring_k4_mitee_unpack_ca_metadata(wire, wlen, &hlen, &hptr, &pptr, &plen) == 0 &&
		      hlen == 0U && hptr == NULL && plen == 9U && memcmp(pptr, "kernel_ca", 9U) == 0,
		      "k4 mitee kernel CA metadata unpack");

		memset(long_path, 'a', sizeof(long_path));
		long_path[128] = '\0';
		CHECK(xring_k4_mitee_pack_ca_metadata(0U, good_hex, long_path, 128U,
						      wire, sizeof(wire), &wlen) == -EINVAL,
		      "k4 mitee ca_path == 128 rejected (prevents 1B stack overflow)");
		CHECK(xring_k4_mitee_pack_ca_metadata(0U, upper_hex, ca_path, strlen(ca_path),
						      wire, sizeof(wire), &wlen) == -EINVAL,
		      "k4 mitee uppercase digest rejected");
		CHECK(xring_k4_mitee_pack_ca_metadata(0U, good_hex, ca_path, strlen(ca_path),
						      wire, 20U, &wlen) == -ENOSPC,
		      "k4 mitee short buffer returns -ENOSPC");

		CHECK(xring_k4_mitee_auth_supp_path("/vendor/bin/tee-supplicant") &&
		      !xring_k4_mitee_auth_supp_path("/vendor/bin/tee-supplicant2") &&
		      !xring_k4_mitee_auth_supp_path("/data/local/tmp/tee-supplicant") &&
		      !xring_k4_mitee_auth_supp_path(NULL),
		      "k4 mitee auth_d_path exact match");
		CHECK(xring_k4_mitee_rpc_is_secmem(6U, 0U) &&
		      xring_k4_mitee_rpc_is_secmem(7U, 0U) &&
		      !xring_k4_mitee_rpc_is_secmem(6U, 1U) &&
		      !xring_k4_mitee_rpc_is_secmem(5U, 0U),
		      "k4 mitee RPC cmd 6/7 module_id==0 filter");
		CHECK(xring_k4_mitee_ldm_flags_valid(0x42U) &&
		      !xring_k4_mitee_ldm_flags_valid(0x40U) &&
		      !xring_k4_mitee_ldm_flags_valid(0x02U) &&
		      !xring_k4_mitee_ldm_flags_valid(0x43U),
		      "k4 mitee tee_ldm_register only allows flags==0x42");

		xring_k4_ffa_lend_init(&lend);
		CHECK(xring_k4_ffa_lend_add(&lend, 0x1122334455667788ULL, 8192U) == 0 &&
		      xring_k4_ffa_lend_validate(&lend, 0x1122334455667788ULL) &&
		      xring_k4_ffa_lend_add(&lend, 0x1122334455667788ULL, 8192U) == -EEXIST &&
		      xring_k4_ffa_lend_reclaim(&lend, 0ULL) == 0 &&
		      xring_k4_ffa_lend_reclaim(&lend, 0xDEADULL) == -EINVAL &&
		      xring_k4_ffa_lend_reclaim(&lend, 0x1122334455667788ULL) == 0 &&
		      !xring_k4_ffa_lend_validate(&lend, 0x1122334455667788ULL) &&
		      lend.count == 0U,
		      "k4 mitee FF-A lend add/dup/validate/reclaim/zero-noop");
	}

	/* 3. xr_mem_s1 64B UAPI, 0xc0405800..07, u64 sfd split/join & 5-point TEE pkt */
	{
		u32 lo = 0U, hi = 0U;
		struct xring_k4_tee_exec_pkt pkt;
		const u64 sfds[4] = {
			0ULL, 0x0000000100000000ULL,
			0x70000000DEADBEEFULL, 0xFFFFFFFFFFFFFFFFULL,
		};
		u64 out_sfd = 0ULL;

		CHECK(sizeof(struct xr_dmabuf_helper_args_os4) == 64U &&
		      offsetof(struct xr_dmabuf_helper_args_os4, sfd) == 0x08U &&
		      offsetof(struct xr_dmabuf_helper_args_os4, reserved) == 0x38U,
		      "k4 xr_mem_s1 64B args layout");
		CHECK(xring_k4_dmabuf_ioctl_copy_size(0xC0405800U) == 64U &&
		      xring_k4_dmabuf_ioctl_copy_size(0xC0405801U) == 64U &&
		      xring_k4_dmabuf_ioctl_copy_size(0xC0405802U) == 64U &&
		      xring_k4_dmabuf_ioctl_copy_size(0xC0405803U) == 64U &&
		      xring_k4_dmabuf_ioctl_copy_size(0xC0405804U) == 16U &&
		      xring_k4_dmabuf_ioctl_copy_size(0xC0405805U) == 16U &&
		      xring_k4_dmabuf_ioctl_copy_size(0xC0405806U) == 64U &&
		      xring_k4_dmabuf_ioctl_copy_size(0xC0405807U) == 64U &&
		      xring_k4_dmabuf_ioctl_copy_size(0xC0405808U) == 0U &&
		      xring_k4_dmabuf_ioctl_copy_size(0xC0305800U) == 0U,
		      "k4 xr_mem_s1 ioctl 0xc0405800..07 copy sizes (0xcf bitmask)");

		for (int i = 0; i < 4; i++) {
			xring_k4_sfd_split(sfds[i], &lo, &hi);
			CHECK(xring_k4_sfd_join(lo, hi) == sfds[i],
			      "k4 xr_mem_s1 u64 sfd split/join lossless wraparound");
		}
		xring_k4_sfd_split(0x7000000189ABCDEFULL, &lo, &hi);
		CHECK(lo == 0x89ABCDEFU && hi == 0x70000001U,
		      "k4 xr_mem_s1 u64 sfd low/high word order");

		CHECK(xring_k4_secmem_tee_pack_cmd(XRING_K4_SEC_CMD_ALLOC, 0ULL, 4U, 0x3U,
						   65536U, &pkt) == 0 &&
		      pkt.clnt_login == XRING_K4_TEE_LOGIN_REE_KERNEL &&
		      pkt.p1_b == 0x3U && pkt.p2_attr == 1U && pkt.p2_a == 1ULL,
		      "k4 xr_mem_s1 ALLOC TEE packet (login/type/param2.a=1)");
		xring_k4_secmem_tee_extract_sfd(XRING_K4_SEC_CMD_ALLOC, 0x70000002CAFEBABEULL, &out_sfd);
		CHECK(out_sfd == 0x70000002CAFEBABEULL,
		      "k4 xr_mem_s1 extract full 64-bit sfd from param[3].b");
		CHECK(xring_k4_secmem_tee_pack_cmd(XRING_K4_SEC_CMD_FREE, 0x70000002CAFEBABEULL,
						   0U, 0U, 0U, &pkt) == 0 &&
		      pkt.p0_a == 0xCAFEBABEU && pkt.p0_b == 0x70000002U && pkt.p2_a == 1ULL,
		      "k4 xr_mem_s1 FREE TEE packet splits lo/hi 32-bit");
		CHECK(xring_k4_secmem_tee_pack_cmd(XRING_K4_SEC_CMD_ALLOC, 0ULL, 1U, 1U, 0U, &pkt) == -EINVAL &&
		      xring_k4_secmem_tee_pack_cmd(0x999U, 0ULL, 1U, 1U, 4096U, &pkt) == -EINVAL,
		      "k4 xr_mem_s1 invalid TEE cmd/size rejected");
	}

	/* 4. UFS 4.0/3.1 FBO/FBS CDB 0x3B/0x3C, DESC 0x0A, hex parsing & fastdiscard */
	{
		bool is31 = false;
		u8 desc[18] = {
			0x12,
			0x01, 0x02,             /* +0x01 fbo_version = 0x0102 */
			0x00, 0x00, 0x04, 0x00, /* +0x03 rec_lrs = 1024 */
			0x00, 0x00, 0x20, 0x00, /* +0x07 max_lrs = 8192 */
			0x00, 0x00, 0x00, 0x10, /* +0x0b min_lrs = 16 */
			0x40,                   /* +0x0f max_lrc = 64 */
			0x00, 0x08              /* +0x10 lra = 8 */
		};
		struct xring_k4_ufs_fbo_desc fd;
		u8 cdb[10];
		u8 buf[4096];
		u32 out_len = 0U, rcnt = 0U;
		struct xring_k4_ufs_lba_range lr[8];
		struct xring_k4_ufs_fd_stats stats;

		CHECK(xring_k4_ufs_check_fbo_support(0x0400U, 0U, 1U << 17, &is31) && !is31,
		      "k4 ufs 4.0 FBO bit17 supported");
		CHECK(!xring_k4_ufs_check_fbo_support(0x0400U, 0U, 1U << 10, &is31),
		      "k4 ufs 4.0 ignores 3.1 bit10");
		CHECK(xring_k4_ufs_check_fbo_support(0x0310U, 0U, 1U << 10, &is31) && is31,
		      "k4 ufs 3.1 vendor0 bit10 supported");
		CHECK(xring_k4_ufs_check_fbo_support(0x0310U, 1U, 1U << 30, &is31) && is31,
		      "k4 ufs 3.1 vendor1 bit30 supported");
		CHECK(!xring_k4_ufs_check_fbo_support(0x0300U, 0U, 0xFFFFFFFFU, &is31),
		      "k4 ufs 3.0 unsupported");

		CHECK(xring_k4_ufs_parse_fbo_desc_os4(desc, sizeof(desc), &fd) == 0 &&
		      fd.fbo_version == 0x0102U && fd.rec_lrs == 1024U &&
		      fd.max_lrs == 8192U && fd.min_lrs == 16U &&
		      fd.max_lrc == 64U && fd.lra == 8U,
		      "k4 ufs OS4 DESC 0x0A exact offset parse");
		CHECK(xring_k4_ufs_parse_fbo_desc_os4(desc, 17U, &fd) == -EINVAL,
		      "k4 ufs DESC 0x0A truncated 17B rejected");

		CHECK(xring_k4_ufs_fbo_exe_level_attr(false) == 0x32U &&
		      xring_k4_ufs_fbo_exe_level_attr(true) == 0x38U &&
		      xring_k4_ufs_fbs_flc_flag(0U) == 0x13U &&
		      xring_k4_ufs_fbs_flc_flag(1U) == 0x14U &&
		      xring_k4_ufs_fbs_defrag_flag(0U) == 0x14U &&
		      xring_k4_ufs_fbs_defrag_flag(1U) == 0x15U &&
		      xring_k4_ufs_fbo_op_ctrl_valid(0U, 5U) &&
		      !xring_k4_ufs_fbo_op_ctrl_valid(4U, 5U) &&
		      !xring_k4_ufs_fbo_op_ctrl_valid(0U, 0x10U) &&
		      xring_k4_ufs_fbo_prog_state_valid(0xFFU) &&
		      !xring_k4_ufs_fbo_prog_state_valid(0x11U),
		      "k4 ufs ATTR/FLAG/state validation");

		CHECK(xring_k4_ufs_fbo_build_cdb(true, true, 0x001000U, cdb) == 0 &&
		      cdb[0] == 0x3BU && cdb[1] == 0x1DU && cdb[2] == 0x00U &&
		      cdb[6] == 0x00U && cdb[7] == 0x10U && cdb[8] == 0x00U,
		      "k4 ufs CDB 0x3B Mode 0x1D (UFS 3.1)");
		CHECK(xring_k4_ufs_fbo_build_cdb(false, false, 0x000200U, cdb) == 0 &&
		      cdb[0] == 0x3CU && cdb[1] == 0x02U && cdb[2] == 0x02U &&
		      cdb[7] == 0x02U && cdb[8] == 0x00U,
		      "k4 ufs CDB 0x3C Mode 0x02 buf_id=2 (UFS 4.0)");
		CHECK(xring_k4_ufs_fbo_build_cdb(true, false, 0U, cdb) == -EINVAL &&
		      xring_k4_ufs_fbo_build_cdb(true, false, 4097U, cdb) == -EINVAL,
		      "k4 ufs CDB rejects 0 and >4096 transfer_len");

		CHECK(xring_k4_ufs_fbo_parse_hex_ranges("10,1f,100,100\r\n", lr, 8U, &rcnt) == 0 &&
		      rcnt == 2U && lr[0].start_lba == 0x10U && lr[0].length_blocks == 0x10U &&
		      lr[1].start_lba == 0x100U && lr[1].length_blocks == 1U,
		      "k4 ufs parse hex closed intervals");
		CHECK(xring_k4_ufs_fbo_parse_hex_ranges("20,10", lr, 8U, &rcnt) == -EINVAL &&
		      xring_k4_ufs_fbo_parse_hex_ranges("10", lr, 8U, &rcnt) == -EINVAL &&
		      xring_k4_ufs_fbo_parse_hex_ranges("10,1f,", lr, 8U, &rcnt) == -EINVAL &&
		      xring_k4_ufs_fbo_parse_hex_ranges("0,1000000", lr, 8U, &rcnt) == -ERANGE &&
		      xring_k4_ufs_fbo_parse_hex_ranges("", lr, 8U, &rcnt) == -EINVAL,
		      "k4 ufs parse hex rejects inverted/odd/trailing/oversize/empty");

		CHECK(xring_k4_ufs_fbo_encode_lba_buf(lr, 2U, false, 1U, false,
						      buf, sizeof(buf), &out_len) == 0 &&
		      out_len == 12U + 16U && buf[5] == 2U && buf[6] == 1U &&
		      xring_k4_get_be32(buf + 12U) == 0x10U && buf[18] == 0x10U,
		      "k4 ufs 4.0 encode LBA buffer header+entry");
		CHECK(xring_k4_ufs_fbo_encode_lba_buf(lr, 2U, true, 0U, true,
						      buf, sizeof(buf), &out_len) == -EINVAL,
		      "k4 ufs preload rejected on UFS 3.1");
		lr[0].start_lba = 0U;
		lr[0].length_blocks = 0x10001U;
		CHECK(xring_k4_ufs_fbo_encode_lba_buf(lr, 1U, false, 0U, true,
						      buf, sizeof(buf), &out_len) == -E2BIG,
		      "k4 ufs preload >0x10000 blocks rejected (-E2BIG)");

		CHECK(xring_k4_ufs_fastdiscard_match("SAMSUNG ", "KLUFG4NHHB-F0G1  ") &&
		      xring_k4_ufs_fastdiscard_match("MICRON", "MT512GAYAX4U4001") &&
		      xring_k4_ufs_fastdiscard_match("SKhynix", "HN8T171EJKX151") &&
		      xring_k4_ufs_fastdiscard_match("SKhynix", "HN8T281EJKX158") &&
		      xring_k4_ufs_fastdiscard_match("SKhynix", "HN8T381ZJKX159") &&
		      !xring_k4_ufs_fastdiscard_match("SKhynix", "HN8T999UNKNOWN"),
		      "k4 ufs fastdiscard 5-entry whitelist with trim");
		memset(&stats, 0, sizeof(stats));
		stats.multi_unmap_lba = 0xFFFFFFFFFFFFFFF0ULL;
		xring_k4_ufs_fastdiscard_record(&stats, true, 250ULL, 0x100ULL);
		CHECK(stats.multi_unmap_count == 1ULL && stats.multi_unmap_time == 250ULL &&
		      stats.multi_unmap_lba == 0xFFFFFFFFFFFFFFFFULL,
		      "k4 ufs fastdiscard saturating u64 counter");
	}

	/* 5. Cross-OS FIEMAP filtering, inward alignment, coalescing, 24-bit split */
	{
		struct xring_k4_fiemap_raw_ext exts[6] = {
			/* Skipped: DELALLOC */
			{ 0ULL, 0x1000ULL, 0x4000ULL, XRING_K4_FIEMAP_EXTENT_DELALLOC },
			/* Partial sub-block [0x1200, 0x3800) -> inward [0x2000, 0x3000) = LBA 2 len 1 */
			{ 0ULL, 0x1200ULL, 0x2600ULL, 0U },
			/* Contiguous [0x3000, 0x5000) -> LBA 3 len 2 -> merges with LBA 2 -> [2, 5) */
			{ 0ULL, 0x3000ULL, 0x2000ULL, 0U },
			/* Too small inside single block [0x6100, 0x6F00) -> skipped */
			{ 0ULL, 0x6100ULL, 0x0E00ULL, 0U },
			/* Separate big extent requiring split at max_chunk=4: LBA 16 len 10 */
			{ 0ULL, 0x10000ULL, 0xA000ULL, 0U },
			/* Skipped: UNWRITTEN */
			{ 0ULL, 0x20000ULL, 0x4000ULL, XRING_K4_FIEMAP_EXTENT_UNWRITTEN },
		};
		struct xring_k4_ufs_lba_range out_r[8];
		struct xring_k4_ufs_lba_range rt_r[8];
		u32 ocnt = 0U, rt_cnt = 0U;
		bool trunc = false;
		char hex[128];
		size_t hwritten = 0U;

		CHECK(xring_k4_fiemap_coalesce_to_lba(exts, 6U, 4096U, 0x100ULL, 4U,
						      out_r, 8U, &ocnt, &trunc) == 0 &&
		      !trunc && ocnt == 4U &&
		      out_r[0].start_lba == 0x102U && out_r[0].length_blocks == 3U &&
		      out_r[1].start_lba == 0x110U && out_r[1].length_blocks == 4U &&
		      out_r[2].start_lba == 0x114U && out_r[2].length_blocks == 4U &&
		      out_r[3].start_lba == 0x118U && out_r[3].length_blocks == 2U,
		      "k4 fiemap filter/inward-align/coalesce/chunk-split");

		CHECK(xring_k4_fiemap_format_hex_list(out_r, ocnt, hex, sizeof(hex), &hwritten) == 0 &&
		      strcmp(hex, "102,104,110,113,114,117,118,119") == 0,
		      "k4 fiemap format hex list exact output");
		CHECK(xring_k4_ufs_fbo_parse_hex_ranges(hex, rt_r, 8U, &rt_cnt) == 0 &&
		      rt_cnt == ocnt &&
		      memcmp(out_r, rt_r, ocnt * sizeof(out_r[0])) == 0,
		      "k4 fiemap hex format -> kernel parser lossless roundtrip");

		/* Truncation with truncated_out == NULL must stop cleanly at max_out */
		CHECK(xring_k4_fiemap_coalesce_to_lba(exts, 6U, 4096U, 0x100ULL, 4U,
						      out_r, 2U, &ocnt, NULL) == 0 &&
		      ocnt == 2U,
		      "k4 fiemap truncation with NULL truncated_out stops safely");
		CHECK(xring_k4_fiemap_coalesce_to_lba(exts, 6U, 4096U, 0xFFFFFFFFULL, 4U,
						      out_r, 8U, &ocnt, &trunc) == -ERANGE,
		      "k4 fiemap >32-bit LBA rejected (-ERANGE)");
		CHECK(xring_k4_fiemap_coalesce_to_lba(exts, 6U, 3000U, 0ULL, 4U,
						      out_r, 8U, &ocnt, &trunc) == -EINVAL,
		      "k4 fiemap non-pow2 block size rejected");
	}
	/* Review regression checks: UFS vendor IDs, frag_level hex format, 255-pair fit */
	{
		u8 raw40[20];
		u8 raw31[16];
		char fbuf[128];
		size_t fw = 0U;
		bool is31 = false;
		struct xring_k4_ufs_lba_range big[255];
		struct xring_k4_ufs_lba_range parsed[255];
		char sysfs_buf[4096];
		u32 emitted = 0U, pcnt = 0U;
		size_t sw = 0U;
		bool ftrunc = false;
		u32 k;

		CHECK(xring_k4_ufs_classify_vendor(0x01ADU) == 0U && /* SKhynix */
		      xring_k4_ufs_classify_vendor(0x012CU) == 1U && /* Micron */
		      xring_k4_ufs_classify_vendor(0x0145U) == 2U && /* WDC */
		      xring_k4_ufs_classify_vendor(0x0198U) == 3U && /* Kioxia/Toshiba */
		      xring_k4_ufs_classify_vendor(0x01CEU) == 4U && /* Samsung */
		      xring_k4_ufs_classify_vendor(0x9999U) == 5U,   /* Unknown */
		      "k4 ufs classify_vendor matches OS4 ufsfbo_init (0..5)");

		CHECK(xring_k4_ufs_fbs_flc_flag(xring_k4_ufs_classify_vendor(0x01ADU)) == 0x13U &&
		      xring_k4_ufs_fbs_defrag_flag(xring_k4_ufs_classify_vendor(0x01ADU)) == 0x14U &&
		      xring_k4_ufs_fbs_flc_flag(xring_k4_ufs_classify_vendor(0x012CU)) == 0x14U &&
		      xring_k4_ufs_fbs_defrag_flag(xring_k4_ufs_classify_vendor(0x012CU)) == 0x15U &&
		      !xring_k4_ufs_fbo_op_ctrl_valid(xring_k4_ufs_classify_vendor(0x01CEU), 5U) &&
		      xring_k4_ufs_fbo_op_ctrl_valid(xring_k4_ufs_classify_vendor(0x0145U), 5U) &&
		      xring_k4_ufs_fbo_op_ctrl_valid(xring_k4_ufs_classify_vendor(0x0198U), 11U),
		      "k4 ufs vendor->flag and preload op_ctrl end-to-end routing");

		CHECK(xring_k4_ufs_check_fbo_support(0x0310U, xring_k4_ufs_classify_vendor(0x01ADU), 1U << 10, &is31) && is31 &&
		      !xring_k4_ufs_check_fbo_support(0x0310U, xring_k4_ufs_classify_vendor(0x01ADU), 1U << 30, &is31) &&
		      xring_k4_ufs_check_fbo_support(0x0310U, xring_k4_ufs_classify_vendor(0x012CU), 1U << 30, &is31) && is31 &&
		      XRING_K4_UFS_ATTR_FBS_FLC_OPS == 0x39U &&
		      XRING_K4_UFS_ATTR_FBS_DEFRAG_OPS == 0x3AU,
		      "k4 ufs 3.1 vendor feature bit and FBS ops attr 0x39/0x3a");

		for (k = 0U; k < sizeof(raw40); k++)
			raw40[k] = (u8)(0xA0U + k);
		for (k = 0U; k < sizeof(raw31); k++)
			raw31[k] = (u8)k;
		CHECK(xring_k4_ufs_fbo_format_frag_level(raw40, sizeof(raw40), 1U, false,
							 fbuf, sizeof(fbuf), &fw) == 0 &&
		      strcmp(fbuf, "a4 a5 a6 a7 a8 a9 aa ab \nac ad ae af b0 b1 b2 b3 \n") == 0 &&
		      fw == strlen(fbuf),
		      "k4 ufs 4.0 frag_level skips 4B header and formats 8B hex lines");
		CHECK(xring_k4_ufs_fbo_format_frag_level(raw31, sizeof(raw31), 1U, true,
							 fbuf, sizeof(fbuf), &fw) == 0 &&
		      strcmp(fbuf, "00 01 02 03 04 05 06 07 \n08 09 0a 0b 0c 0d 0e 0f \n") == 0,
		      "k4 ufs 3.1 frag_level starts at buf[0] and formats 8B hex lines");
		CHECK(xring_k4_ufs_fbo_format_frag_level(raw40, 19U, 1U, false,
							 fbuf, sizeof(fbuf), &fw) == -EINVAL &&
		      xring_k4_ufs_fbo_format_frag_level(raw40, sizeof(raw40), 0U, false,
							 fbuf, sizeof(fbuf), &fw) == -EINVAL,
		      "k4 ufs frag_level rejects truncated raw_len or zero lr_count");

		for (k = 0U; k < 255U; k++) {
			big[k].start_lba = 0x10000000U + k * 4U;
			big[k].length_blocks = 2U;
		}
		CHECK(xring_k4_fiemap_format_hex_list(big, 255U, sysfs_buf, sizeof(sysfs_buf), &sw) == -ENOSPC,
		      "k4 fiemap strict formatter still reports -ENOSPC on 255 32-bit pairs");
		CHECK(xring_k4_fiemap_format_hex_list_fit(big, 255U, sysfs_buf, sizeof(sysfs_buf),
							  &emitted, &sw, &ftrunc) == 0 &&
		      ftrunc && emitted == 227U && sw > 4000U && sw < 4096U &&
		      xring_k4_ufs_fbo_parse_hex_ranges(sysfs_buf, parsed, 255U, &pcnt) == 0 &&
		      pcnt == emitted &&
		      memcmp(big, parsed, emitted * sizeof(big[0])) == 0,
		      "k4 fiemap fit formatter packs 227/255 32-bit pairs <4096B with lossless roundtrip");
		CHECK(xring_k4_fiemap_format_hex_list_fit(big, 1U, sysfs_buf, 8U,
							  &emitted, &sw, &ftrunc) == -ENOSPC,
		      "k4 fiemap fit formatter returns -ENOSPC if even 1 pair cannot fit");
	}
}

struct k5_tsan_bid_ctx {
	pthread_mutex_t lock;
	struct xring_k5_vdec_bid_state st;
	u32 regbuf[1024]; /* 4 KiB SLOT_SIZE_REGBUF tail slice */
	int errors;
};

static void *k5_tsan_poison_worker(void *arg)
{
	struct k5_tsan_bid_ctx *c = (struct k5_tsan_bid_ctx *)arg;
	u32 base_idx = XRING_K5_VDEC_MAIN_OFF_DEFAULT >> 2;

	for (int i = 0; i < 400; i++) {
		pthread_mutex_lock(&c->lock);
		c->regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] =
			(i & 1) ? 0x0U : 0xDEAD0000U + (u32)i;
		xring_k5_vdec_bid_mark_bus_err(&c->st);
		pthread_mutex_unlock(&c->lock);
	}
	return NULL;
}

static void *k5_tsan_refresh_worker(void *arg)
{
	struct k5_tsan_bid_ctx *c = (struct k5_tsan_bid_ctx *)arg;
	u32 base_idx = XRING_K5_VDEC_MAIN_OFF_DEFAULT >> 2;

	for (int i = 0; i < 400; i++) {
		bool allow_mmio = (i % 3) != 0;
		u32 mmio_bid = (i % 5 == 0) ? 0xffffffffU : XRING_K5_VDEC_HW_BUILD_ID_VC9000D;
		int rc;

		pthread_mutex_lock(&c->lock);
		rc = xring_k5_vdec_bid_check_and_refresh(&c->st, c->regbuf, sizeof(c->regbuf),
							 XRING_K5_VDEC_MAIN_OFF_DEFAULT,
							 allow_mmio, mmio_bid, 0x90010000U);
		if (rc < 0 ||
		    c->regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] !=
		    XRING_K5_VDEC_HW_BUILD_ID_VC9000D)
			c->errors++;
		pthread_mutex_unlock(&c->lock);
	}
	return NULL;
}

static void test_k5_vpu_and_audio_cores(void)
{
	/* 1. VDEC 2MiB tail-page 0x1fc000 + main_off + 0x4d4 hw_build_id guard */
	{
		struct xring_k5_vdec_bid_state st;
		u32 regbuf[1024]; /* 4 KiB slot */
		u32 main_off = XRING_K5_VDEC_MAIN_OFF_DEFAULT; /* 0x800 */
		u32 base_idx = main_off >> 2;

		memset(regbuf, 0, sizeof(regbuf));
		xring_k5_vdec_bid_init(&st);

		CHECK(!xring_k5_vdec_bid_known_valid(0U) &&
		      !xring_k5_vdec_bid_known_valid(0xffffffffU) &&
		      !xring_k5_vdec_bid_known_valid(0xffff2020U) &&
		      xring_k5_vdec_bid_known_valid(0x1fdeU) &&
		      xring_k5_vdec_bid_known_valid(0x00012020U),
		      "k5 vdec bid_known_valid accepts 0x1fde/0x????2020 and rejects bogus");

		/* Bounds & alignment rejection */
		CHECK(!xring_k5_vdec_regbuf_range_ok(4096U, 0x801U) &&
		      !xring_k5_vdec_regbuf_range_ok(4096U, 0x0b2cU + 4U) &&
		      xring_k5_vdec_regbuf_range_ok(4096U, 0x0800U) &&
		      xring_k5_vdec_regbuf_range_ok(4096U, 0x0b28U),
		      "k5 vdec regbuf range check blocks misaligned and OOB main_off");

		/* Negative: unlatched refresh with no MMIO fails closed (-EIO) */
		CHECK(xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
							  main_off, false, 0U, 0U) == -EIO &&
		      st.unrecoverable_count == 1ULL,
		      "k5 vdec unlatched without MMIO returns -EIO fail-closed");

		/* Negative: latch rejects zero / 0xffffffff / unknown without VCD_HW_ID */
		CHECK(xring_k5_vdec_bid_latch(NULL, regbuf, sizeof(regbuf), 0U, main_off) == -EINVAL &&
		      xring_k5_vdec_bid_latch(&st, regbuf, sizeof(regbuf), 2U, main_off) == -EINVAL &&
		      xring_k5_vdec_bid_latch(&st, regbuf, sizeof(regbuf), 0U, main_off) == -EIO,
		      "k5 vdec latch rejects NULL, misaligned vcmd_off, and zero bid");
		regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = 0x1234U;
		regbuf[base_idx + 0U] = 0xDEAD0000U;
		CHECK(xring_k5_vdec_bid_latch(&st, regbuf, sizeof(regbuf), 0U, main_off) == -EIO,
		      "k5 vdec latch rejects unknown bid with invalid VCD HW ID");

		/* Valid VC9000D boot latch */
		regbuf[0] = 0x43421500U;
		regbuf[base_idx + 0U] = 0x90010002U;
		regbuf[base_idx + XRING_K5_VDEC_SWREG_SYNTH0] = 0x50505050U;
		regbuf[base_idx + XRING_K5_VDEC_SWREG_SYNTH1] = 0x54545454U;
		regbuf[base_idx + XRING_K5_VDEC_SWREG_FUSE] = 0x56565656U;
		regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = 0x001fdeU;
		CHECK(xring_k5_vdec_bid_latch(&st, regbuf, sizeof(regbuf), 0U, main_off) == 0 &&
		      st.golden_valid == 1U && st.golden_hw_build_id == 0x1fdeU && st.dirty == 0U,
		      "k5 vdec latch snapshots swreg[0,50,54,56,309]");

		/* Healthy no-op */
		CHECK(xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
							  main_off, false, 0U, 0U) ==
		      XRING_K5_BID_HEALTHY,
		      "k5 vdec healthy tail page stays HEALTHY without extra writes");

		/* Bus error poisons reg309 & fuse56 -> live MMIO unavailable mid-reset -> restores golden & keeps dirty */
		regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = 0x0000DEADU;
		regbuf[base_idx + XRING_K5_VDEC_SWREG_FUSE] = 0x0U;
		xring_k5_vdec_bid_mark_bus_err(&st);
		CHECK(xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
							  main_off, true, 0xffffffffU, 0xffffffffU) ==
		      XRING_K5_BID_RESTORED_GOLDEN &&
		      regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] == 0x1fdeU &&
		      regbuf[base_idx + XRING_K5_VDEC_SWREG_FUSE] == 0x56565656U &&
		      st.last_corrupted_bid == 0x0000DEADU &&
		      st.dirty == 1U && st.recover_count == 1ULL && st.golden_restore_count == 1ULL,
		      "k5 vdec mid-reset bogus MMIO restores golden snapshot and stays dirty");

		/* Powered-on reset with live MMIO clears dirty */
		CHECK(xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
							  main_off, true, 0x1fdeU, 0x90010002U) ==
		      XRING_K5_BID_REFRESHED_MMIO &&
		      st.dirty == 0U && st.mmio_refresh_count == 1ULL,
		      "k5 vdec post-reset live MMIO re-verifies and clears dirty");

		/* IOCTL query path (allow_mmio=false) silently heals clobbered reg309 without touching MMIO */
		regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = 0x0U;
		CHECK(xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
							  main_off, false, 0U, 0U) ==
		      XRING_K5_BID_RESTORED_GOLDEN &&
		      regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] == 0x1fdeU &&
		      st.dirty == 0U && st.recover_count == 2ULL,
		      "k5 vdec allow_mmio=false heals zeroed hw_build_id safely");

		/* First-time self-latch directly from live MMIO when boot latch was missed */
		xring_k5_vdec_bid_init(&st);
		regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = 0x0U;
		CHECK(xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
							  main_off, true, 0x1fdeU, 0x90010002U) ==
		      XRING_K5_BID_REFRESHED_MMIO &&
		      st.golden_valid == 1U &&
		      regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] == 0x1fdeU,
		      "k5 vdec self-latches from valid live MMIO if initial latch missed");

		/* Negative NULL / OOB in check_and_refresh */
		CHECK(xring_k5_vdec_bid_check_and_refresh(NULL, regbuf, sizeof(regbuf),
							  main_off, false, 0U, 0U) == -EINVAL &&
		      xring_k5_vdec_bid_check_and_refresh(&st, NULL, sizeof(regbuf),
							  main_off, false, 0U, 0U) == -EINVAL &&
		      xring_k5_vdec_bid_check_and_refresh(&st, regbuf, 0x400U,
							  main_off, false, 0U, 0U) == -EINVAL,
		      "k5 vdec check_and_refresh rejects NULL and short regbuf");
	}

	/* 2. TSan multi-threaded poison vs refresh stress on hw_build_id guard */
	{
		struct k5_tsan_bid_ctx ctx;
		pthread_t t_p1, t_p2, t_r1, t_r2;
		u32 base_idx = XRING_K5_VDEC_MAIN_OFF_DEFAULT >> 2;

		memset(&ctx, 0, sizeof(ctx));
		pthread_mutex_init(&ctx.lock, NULL);
		xring_k5_vdec_bid_init(&ctx.st);
		ctx.regbuf[0] = 0x43421500U;
		ctx.regbuf[base_idx + 0U] = 0x90010000U;
		ctx.regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = 0x1fdeU;
		CHECK(xring_k5_vdec_bid_latch(&ctx.st, ctx.regbuf, sizeof(ctx.regbuf),
					      0U, XRING_K5_VDEC_MAIN_OFF_DEFAULT) == 0,
		      "k5 tsan initial latch ok");
		pthread_create(&t_p1, NULL, k5_tsan_poison_worker, &ctx);
		pthread_create(&t_p2, NULL, k5_tsan_poison_worker, &ctx);
		pthread_create(&t_r1, NULL, k5_tsan_refresh_worker, &ctx);
		pthread_create(&t_r2, NULL, k5_tsan_refresh_worker, &ctx);
		pthread_join(t_p1, NULL);
		pthread_join(t_p2, NULL);
		pthread_join(t_r1, NULL);
		pthread_join(t_r2, NULL);
		/* Final quiesced refresh must guarantee clean 0x1fde */
		CHECK(xring_k5_vdec_bid_check_and_refresh(&ctx.st, ctx.regbuf, sizeof(ctx.regbuf),
							  XRING_K5_VDEC_MAIN_OFF_DEFAULT,
							  true, 0x1fdeU, 0x90010000U) >= 0 &&
		      ctx.regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] == 0x1fdeU &&
		      ctx.st.bus_err_count == 800ULL && ctx.errors == 0,
		      "k5 tsan 4-thread poison/refresh stress race-free with 0 errors");
		pthread_mutex_destroy(&ctx.lock);
	}

	/* 3. VDEC OS4 64-bucket owner hash & IOCTL 46/47 + DVFS + low-temp clamp */
	{
		struct xring_k5_vdec_owner_mgr om;
		struct xring_k5_vpu_dvfs_cfg dcfg;
		u32 rate = 0U;
		bool en = false;
		u32 b0 = xring_k5_vdec_owner_hash_os4(0x0000007f12345678ULL);
		u32 b1 = xring_k5_vdec_owner_hash_os4(0x0000007f00000001ULL);

		CHECK(b0 < 64U && b1 < 64U &&
		      xring_k5_vdec_owner_hash_os4(0x1111111112345678ULL) == b0 &&
		      xring_k5_vdec_owner_hash64(0x12345678ULL) < 64U,
		      "k5 vdec OS4 64-bucket hash uses lower 32 bits * 0x80b583eb * 0x61c8864680b583eb >> 58");

		xring_k5_vdec_owner_mgr_init(&om);
		CHECK(xring_k5_vdec_owner_remove(&om, 0x1000ULL) == -EINVAL &&
		      xring_k5_vdec_owner_upsert(&om, 0ULL, 100ULL, 0U, 0U, false) == -EINVAL &&
		      xring_k5_vdec_owner_upsert(&om, 0x1000ULL, 100ULL, 0U, 8U, false) == -EINVAL,
		      "k5 vdec owner_mgr rejects absent/zero/bad-fmt");
		CHECK(xring_k5_vdec_owner_upsert(&om, 0x1000ULL, 1000000ULL, 50U, 3U, true) == 0 &&
		      om.active_count == 1U && om.sec_count == 1U &&
		      xring_k5_vdec_owner_upsert(&om, 0x1000ULL, 2000000ULL, 60U, 3U, false) == 0 &&
		      om.active_count == 1U && om.sec_count == 0U &&
		      xring_k5_vdec_owner_remove(&om, 0x1000ULL) == 0 &&
		      om.active_count == 0U &&
		      xring_k5_vdec_owner_remove(&om, 0x1000ULL) == -EINVAL,
		      "k5 vdec owner upsert/update/remove transitions sec_count and active_count");
		CHECK(xring_k5_vdec_release_owners(&om) == 0 &&
		      om.released_flag == 1U && om.wake_count == 1U &&
		      xring_k5_vdec_release_owners(NULL) == -EINVAL,
		      "k5 vdec release_owners (0xc008762e) marks released & wakes waiters");

		/* Fill to capacity 32 -> 33rd returns -ENOMEM */
		for (u64 k = 1ULL; k <= XRING_K5_VDEC_MAX_OWNERS; k++)
			CHECK(xring_k5_vdec_owner_upsert(&om, 0x2000ULL + k, k, 0U, 0U, false) == 0,
			      "k5 vdec owner fill");
		CHECK(xring_k5_vdec_owner_upsert(&om, 0x9999ULL, 1ULL, 0U, 0U, false) == -ENOMEM,
		      "k5 vdec owner capacity overflow returns -ENOMEM");

		CHECK(xring_k5_parse_enable_str("enable", &en) == 0 && en &&
		      xring_k5_parse_enable_str("disable", &en) == 0 && !en &&
		      xring_k5_parse_enable_str("yes", &en) == -EINVAL &&
		      xring_k5_parse_enable_str(NULL, &en) == -EINVAL,
		      "k5 parse_enable_str strict match");

		xring_k5_vdec_dvfs_defaults(&dcfg);
		CHECK(xring_k5_vpu_dvfs_select_rate(&dcfg, 0ULL, 0U, 0U, false, false, &rate) == 0 &&
		      rate == XRING_K5_VDEC_DEFAULT_RATE_HZ,
		      "k5 vdec dvfs idle selects default_rate");
		CHECK(xring_k5_vpu_dvfs_select_rate(&dcfg, 0x13c68000ULL, 10U, 3U, false, false, &rate) == 0 &&
		      rate == XRING_K5_VDEC_CLK_MIN_HZ,
		      "k5 vdec dvfs low pixels selects min clk");
		CHECK(xring_k5_vpu_dvfs_select_rate(&dcfg, 0x1da9c000ULL, 10U, 3U, false, false, &rate) == 0 &&
		      rate == XRING_K5_VDEC_CLK_MID_HZ,
		      "k5 vdec dvfs mid pixels selects mid clk");
		CHECK(xring_k5_vpu_dvfs_select_rate(&dcfg, 0x1e285000ULL, 10U, 3U, false, false, &rate) == 0 &&
		      rate == XRING_K5_VDEC_CLK_MAX_HZ,
		      "k5 vdec dvfs high pixels selects max clk");
		CHECK(xring_k5_vpu_dvfs_select_rate(&dcfg, 0x1e285000ULL, 10U, 3U, false, true, &rate) == 0 &&
		      rate == XRING_K5_VDEC_LOW_TEMP_RATE_HZ,
		      "k5 vdec dvfs low_temp clamps max clk to 417.792MHz");
		CHECK(xring_k5_vpu_dvfs_select_rate(&dcfg, 0x0a000000ULL, 10U, 3U, true, false, &rate) == 0 &&
		      rate == XRING_K5_VDEC_CLK_MID_HZ,
		      "k5 vdec dvfs secure threshold uses sec_pixel_level");
		CHECK(xring_k5_vpu_dvfs_select_rate(&dcfg, 1000ULL, 0x0c0U, 3U, true, false, &rate) == 0 &&
		      rate == XRING_K5_VDEC_CLK_MAX_HZ,
		      "k5 vdec dvfs secure bitrate boost selects max clk");
		dcfg.clk_rate[1] = dcfg.clk_rate[0] - 1U;
		CHECK(xring_k5_vpu_dvfs_select_rate(&dcfg, 1000ULL, 0U, 0U, false, false, &rate) == -EINVAL,
		      "k5 vdec dvfs rejects non-monotonic clk_rate table");
	}

	/* 4. VENC IOCTL 0x40086b36 80B validation, mask 0x0c5f, submod map & wraparound */
	{
		static const u32 expect_sub[12] = { 1, 1, 1, 5, 3, 0, 6, 0, 0, 0, 8, 0 };
		struct xring_k5_vcmd_reg_wr_cfg cfg;
		struct xring_k5_vpu_dvfs_cfg ecfg;
		u32 sub = 99U, rate = 0U;

		for (u32 t = 0U; t < 12U; t++) {
			int rc = xring_k5_venc_type_to_submod(t, &sub);
			if ((XRING_K5_VENC_CORE_TYPE_MASK >> t) & 1U)
				CHECK(rc == 0 && sub == expect_sub[t], "k5 venc valid core_type maps exact submod");
			else
				CHECK(rc == -EINVAL, "k5 venc masked core_type (5,7,8,9) rejected");
		}
		CHECK(xring_k5_venc_type_to_submod(12U, &sub) == -EINVAL,
		      "k5 venc core_type=12 rejected");

		memset(&cfg, 0, sizeof(cfg));
		cfg.id = 0U; cfg.type = 10U; cfg.reg_num = 15U; cfg.reg_id = 1U;
		CHECK(xring_k5_venc_validate_reg_wr(&cfg, 64U, &sub) == 0 && sub == 8U,
		      "k5 venc exact boundary reg_id=1 + reg_num=15 == 64>>2 passes (UFBC=8)");
		cfg.reg_num = 16U; /* OS4 cmp w4, #0x10; b.hs rejects 16 */
		CHECK(xring_k5_venc_validate_reg_wr(&cfg, 256U, &sub) == -EINVAL,
		      "k5 venc reg_num=16 rejected per OS4 disassembly");
		cfg.reg_num = 4U; cfg.id = 4U;
		CHECK(xring_k5_venc_validate_reg_wr(&cfg, 256U, &sub) == -EINVAL,
		      "k5 venc core id=4 rejected");
		cfg.id = 0U; cfg.reg_id = 0xfffffffdU; cfg.reg_num = 4U; /* u32 wraparound! */
		CHECK(xring_k5_venc_validate_reg_wr(&cfg, 256U, &sub) == -ERANGE,
		      "k5 venc reg_id u32 wraparound rejected with -ERANGE");
		cfg.reg_id = 100U; cfg.reg_num = 0U;
		CHECK(xring_k5_venc_validate_reg_wr(&cfg, 64U, &sub) == 0,
		      "k5 venc reg_num=0 no-op allowed");

		xring_k5_venc_dvfs_defaults(&ecfg);
		CHECK(xring_k5_vpu_dvfs_select_rate(&ecfg, 0x2f760000ULL, 0U, 0U, false, false, &rate) == 0 &&
		      rate == XRING_K5_VENC_CLK_MAX_HZ &&
		      xring_k5_vpu_dvfs_select_rate(&ecfg, 0x2f760000ULL, 0U, 0U, false, true, &rate) == 0 &&
		      rate == XRING_K5_VENC_LOW_TEMP_RATE_HZ,
		      "k5 venc dvfs max 960MHz clamped to 600MHz in low_temp");
	}

	/* 5. Audio /dev/xring_audio_cal 0xc00843df/e4, 39B wire msg, CS47L92 BCLK & CS35L43 */
	{
		struct xring_k5_aud_cal_ctx ctx;
		struct xring_k5_aud_scene_content sc;
		struct xring_k5_aud_pipeline_ctx pl;
		struct xring_k5_aud_cal_param_info info;
		struct xring_k5_aud_cal_msg_39 msg;
		struct xring_k5_cs35l43_cal_params cp;
		u32 eff_calr = 0U;

		memset(&ctx, 0, sizeof(ctx));
		ctx.size = 32; ctx.version = 1; ctx.cal_type = 0; ctx.data_size = 48; ctx.data_ptr = 0x10000ULL;
		CHECK(xring_k5_aud_cal_validate_ctx(&ctx) == 0, "k5 aud cal ctx PIPE valid");
		ctx.cal_type = 1;
		CHECK(xring_k5_aud_cal_validate_ctx(&ctx) == 0, "k5 aud cal ctx AUDIF valid");
		ctx.cal_type = 6;
		CHECK(xring_k5_aud_cal_validate_ctx(&ctx) == 0, "k5 aud cal ctx DYN valid");
		ctx.cal_type = 2;
		CHECK(xring_k5_aud_cal_validate_ctx(&ctx) == -EINVAL, "k5 aud cal ctx type=2 rejected");
		ctx.cal_type = -1;
		CHECK(xring_k5_aud_cal_validate_ctx(&ctx) == -EINVAL, "k5 aud cal ctx type=-1 rejected");
		ctx.cal_type = 7;
		CHECK(xring_k5_aud_cal_validate_ctx(&ctx) == -EINVAL, "k5 aud cal ctx type=7 rejected");
		ctx.cal_type = 0; ctx.size = 31;
		CHECK(xring_k5_aud_cal_validate_ctx(&ctx) == -EINVAL, "k5 aud cal ctx bad size rejected");
		ctx.size = 32; ctx.data_size = 47;
		CHECK(xring_k5_aud_cal_validate_ctx(&ctx) == -EFAULT, "k5 aud cal ctx bad data_size rejected");
		ctx.data_size = 48; ctx.data_ptr = 0ULL;
		CHECK(xring_k5_aud_cal_validate_ctx(&ctx) == -EFAULT, "k5 aud cal ctx NULL ptr rejected");

		memset(&sc, 0, sizeof(sc));
		sc.pipeline_addr = 0x20000ULL;
		sc.param.stream = 0U;
		CHECK(xring_k5_aud_cal_validate_scene(&sc) == 0, "k5 aud scene stream=0 valid");
		sc.param.stream = 7U;
		CHECK(xring_k5_aud_cal_validate_scene(&sc) == -EFAULT, "k5 aud scene stream=7 excluded");
		sc.param.stream = 9U;
		CHECK(xring_k5_aud_cal_validate_scene(&sc) == -EFAULT, "k5 aud scene stream=9 excluded");
		sc.param.stream = 15U;
		CHECK(xring_k5_aud_cal_validate_scene(&sc) == 0, "k5 aud scene stream=15 valid");
		sc.param.stream = 16U;
		CHECK(xring_k5_aud_cal_validate_scene(&sc) == -EFAULT, "k5 aud scene stream=16 OOB");

		memset(&pl, 0, sizeof(pl));
		pl.data_ptr[0] = 0x30000ULL; pl.data_len[0] = 0x1000U;
		CHECK(xring_k5_aud_cal_validate_pipeline(&pl) == 0, "k5 aud pipeline valid");
		pl.data_len[0] = 0x0fffffU;
		CHECK(xring_k5_aud_cal_validate_pipeline(&pl) == -ERANGE, "k5 aud pipeline >0xffffe rejected");
		pl.data_len[0] = 0x080000U;
		pl.data_ptr[1] = 0x40000ULL; pl.data_len[1] = 0x080001U;
		CHECK(xring_k5_aud_cal_validate_pipeline(&pl) == -ENOMEM, "k5 aud pipeline sum >1MiB rejected");
		pl.data_ptr[1] = 0ULL; pl.data_len[1] = 16U;
		CHECK(xring_k5_aud_cal_validate_pipeline(&pl) == -EFAULT, "k5 aud pipeline non-zero len NULL ptr");

		memset(&info, 0, sizeof(info));
		info.param.stream = 2U; info.param.port = 1U; info.size = 512U;
		info.phy_addr = XRING_K5_AUD_SHM_CAL_PHYS;
		CHECK(xring_k5_aud_encode_cal_msg39(1U, 0U, 0, &info, false, &msg) == 0 &&
		      msg.hdr.cmd_id == 0x05U && msg.hdr.func_id == 0x61U && msg.hdr.len == 39U,
		      "k5 aud 39B msg audio_algo 0x6105");
		CHECK(xring_k5_aud_encode_cal_msg39(1U, 0U, 0, &info, true, &msg) == 0 &&
		      msg.hdr.cmd_id == 0x05U && msg.hdr.func_id == 0x60U,
		      "k5 aud 39B msg voice_algo 0x60");
		CHECK(xring_k5_aud_encode_cal_msg39(1U, 0U, 1, &info, false, &msg) == 0 &&
		      msg.hdr.cmd_id == 0x06U && msg.hdr.func_id == 0x80U,
		      "k5 aud 39B msg audif 0x8006");
		CHECK(xring_k5_aud_encode_cal_msg39(1U, 0U, 3, &info, false, &msg) == -EINVAL,
		      "k5 aud 39B msg invalid cal_type rejected");

		CHECK(XRING_K5_CS47L92_BCLK_FREF_HZ == 3072000U &&
		      XRING_K5_CS47L92_SYSCLK_FOUT_HZ == 98304000U &&
		      XRING_K5_CS47L92_REG_CLOCK_32K_1 == 0x100U &&
		      XRING_K5_CS47L92_REG_32K_MASK == 0x43U &&
		      XRING_K5_CS47L92_REG_32K_VAL == 0x42U,
		      "k5 cs47l92 BCLK FLL1 constants match OS4 disassembly");

		memset(&cp, 0, sizeof(cp));
		cp.cal_r = 0U; cp.ambient_temp_c = 25; cp.cal_status = 0U; cp.vbst_pct = 64U; cp.ch_bal = 0x800000U;
		CHECK(xring_k5_cs35l43_validate_cal(&cp, &eff_calr) == 0 &&
		      eff_calr == XRING_K5_CS35L43_DEFAULT_CALR,
		      "k5 cs35l43 cal_r=0 falls back to DEFAULT_CALR=9790");
		cp.cal_r = 10500U; cp.cal_status = 1U;
		CHECK(xring_k5_cs35l43_validate_cal(&cp, &eff_calr) == 0 && eff_calr == 10500U,
		      "k5 cs35l43 in-range cal_r accepted");
		cp.vbst_pct = 65U;
		CHECK(xring_k5_cs35l43_validate_cal(&cp, &eff_calr) == -ERANGE,
		      "k5 cs35l43 VBST > 64% hard cap rejected");
		cp.vbst_pct = 50U; cp.cal_r = 1000U;
		CHECK(xring_k5_cs35l43_validate_cal(&cp, &eff_calr) == -ERANGE,
		      "k5 cs35l43 cal_r < 2 Ohm rejected");
		cp.cal_r = 30000U;
		CHECK(xring_k5_cs35l43_validate_cal(&cp, &eff_calr) == -ERANGE,
		      "k5 cs35l43 cal_r > 16 Ohm rejected");
		cp.cal_r = 9790U; cp.ambient_temp_c = 86;
		CHECK(xring_k5_cs35l43_validate_cal(&cp, &eff_calr) == -ERANGE,
		      "k5 cs35l43 ambient_temp > 85C rejected");
		cp.ambient_temp_c = -21;
		CHECK(xring_k5_cs35l43_validate_cal(&cp, &eff_calr) == -ERANGE,
		      "k5 cs35l43 ambient_temp < -20C rejected");
		cp.ambient_temp_c = 25; cp.ch_bal = 0x01000000U;
		CHECK(xring_k5_cs35l43_validate_cal(&cp, &eff_calr) == -ERANGE,
		      "k5 cs35l43 ch_bal > 24-bit rejected");
		cp.ch_bal = 0x100U; cp.cal_status = 2U;
		CHECK(xring_k5_cs35l43_validate_cal(&cp, &eff_calr) == -EINVAL,
		      "k5 cs35l43 cal_status > 1 rejected");
	}

	/* 6. R2 adversarial regression: dirty preservation, OS4 mem_id=11 map, VPU power-level strings */
	{
		struct xring_k5_vdec_bid_state st;
		u32 regbuf[1024];
		u32 main_off = XRING_K5_VDEC_MAIN_OFF_DEFAULT;
		u32 base_idx = main_off >> 2;
		u32 pbit = 0U;
		int leg_id = -1;

		memset(regbuf, 0, sizeof(regbuf));
		regbuf[0] = 0x43421500U;
		regbuf[base_idx + 0U] = 0x90010002U;
		regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = XRING_K5_VDEC_HW_BUILD_ID_VC9000D;
		xring_k5_vdec_bid_init(&st);
		CHECK(xring_k5_vdec_bid_latch(&st, regbuf, sizeof(regbuf), 0U, main_off) == 0,
		      "k5 r2 dirty-preserve initial latch");
		regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] = 0U;
		xring_k5_vdec_bid_mark_bus_err(&st);
		CHECK(xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
							  main_off, false, 0U, 0U) ==
		      XRING_K5_BID_RESTORED_GOLDEN &&
		      regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG] == 0x1fdeU &&
		      st.dirty == 1U,
		      "k5 r2 allow_mmio=false restores golden while preserving pre-existing dirty=1");
		CHECK(xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
							  main_off, true, 0x1fdeU, 0x90010002U) ==
		      XRING_K5_BID_REFRESHED_MMIO &&
		      st.dirty == 0U,
		      "k5 r2 subsequent live MMIO verification clears preserved dirty=1");

		CHECK(xring_k5_vdec_parse_power_level("vdec_core", &pbit) == 0 && pbit == XRING_K5_VDEC_PWR_BIT_CORE,
		      "k5 r2 vdec power-level vdec_core");
		CHECK(xring_k5_vdec_parse_power_level("vdec_subsys", &pbit) == 0 && pbit == XRING_K5_VDEC_PWR_BIT_SUBSYS,
		      "k5 r2 vdec power-level vdec_subsys");
		CHECK(xring_k5_vdec_parse_power_level("media1_subsys", &pbit) == 0 && pbit == XRING_K5_VDEC_PWR_BIT_MEDIA1,
		      "k5 r2 vdec power-level media1_subsys");
		CHECK(xring_k5_vdec_parse_power_level("media2_subsys", &pbit) == -EINVAL &&
		      xring_k5_vdec_parse_power_level(NULL, &pbit) == -EINVAL &&
		      xring_k5_vdec_parse_power_level("vdec_core", NULL) == -EINVAL,
		      "k5 r2 vdec power-level rejects unknown/NULL");

		CHECK(xring_k5_venc_parse_power_level("venc_core", &pbit) == 0 && pbit == XRING_K5_VENC_PWR_BIT_CORE,
		      "k5 r2 venc power-level venc_core");
		CHECK(xring_k5_venc_parse_power_level("venc_subsys", &pbit) == 0 && pbit == XRING_K5_VENC_PWR_BIT_SUBSYS,
		      "k5 r2 venc power-level venc_subsys");
		CHECK(xring_k5_venc_parse_power_level("media2_subsys", &pbit) == 0 && pbit == XRING_K5_VENC_PWR_BIT_MEDIA2,
		      "k5 r2 venc power-level media2_subsys");
		CHECK(xring_k5_venc_parse_power_level("vdec_core", &pbit) == -EINVAL &&
		      xring_k5_venc_parse_power_level(NULL, &pbit) == -EINVAL,
		      "k5 r2 venc power-level rejects unknown/NULL");

		for (int id = -1; id <= 20; id++) {
			int rc = xring_k5_aud_mem_id_to_static(id, &leg_id);
			if (id >= 0 && id <= 4)
				CHECK(rc == 0 && leg_id == id, "k5 r2 aud static mem_id 0..4 identity");
			else if (id == 11)
				CHECK(rc == 0 && leg_id == 5, "k5 r2 aud OS4 mem_id=11 maps to legacy MMAP_OFFSET=5");
			else
				CHECK(rc == -EINVAL, "k5 r2 aud non-static/OOB mem_id rejected");
		}
		CHECK(xring_k5_aud_mem_id_to_static(11, NULL) == -EINVAL,
		      "k5 r2 aud mem_id_to_static rejects NULL out");
	}

	/* 7. K-6.5a audio hw_soc 7-symbol ownership & xr-audif -EEXIST unload guard */
	{
		bool reg = false;
		bool do_unreg = false;

		CHECK(xring_k5_aud_is_hwsoc_owned_log_sym("aud_log_info") &&
		      xring_k5_aud_is_hwsoc_owned_log_sym("aud_log_init") &&
		      xring_k5_aud_is_hwsoc_owned_log_sym("aud_dbg_trace") &&
		      xring_k5_aud_is_hwsoc_owned_log_sym("aud_log_dev_err") &&
		      !xring_k5_aud_is_hwsoc_owned_log_sym("xr_audio_memory_alloc") &&
		      !xring_k5_aud_is_hwsoc_owned_log_sym(NULL),
		      "k5 audio hwsoc-owned 7 log symbols strictly separated from asoc");
		CHECK(xring_k5_audif_drv_transition(&reg, -EBUSY, true, &do_unreg) == 0 && !reg,
		      "k5 xr-audif -EBUSY (driver_register duplicate) treated non-fatal without marking registered");
		CHECK(xring_k5_audif_drv_transition(&reg, -EEXIST, true, &do_unreg) == 0 && !reg,
		      "k5 xr-audif -EEXIST treated non-fatal without marking registered");
		CHECK(xring_k5_audif_drv_transition(&reg, 0, false, &do_unreg) == 0 && !do_unreg,
		      "k5 xr-audif skips platform_driver_unregister when not registered");
		CHECK(xring_k5_audif_drv_transition(&reg, 0, true, &do_unreg) == 0 && reg,
		      "k5 xr-audif marks registered on success");
		CHECK(xring_k5_audif_drv_transition(&reg, 0, false, &do_unreg) == 0 && do_unreg && !reg,
		      "k5 xr-audif unregisters once and clears flag");
		CHECK(xring_k5_audif_drv_transition(&reg, -ENOMEM, true, &do_unreg) == -ENOMEM &&
		      xring_k5_audif_drv_transition(NULL, 0, true, &do_unreg) == -EINVAL,
		      "k5 xr-audif propagates real errors and rejects NULL");
	}
}

struct k6_tsan_shub_ctx {
	struct xring_shub_ring ring;
	u8 shm[0x8000]; /* full 32 KiB 0x45478000 SHM ring */
	_Atomic int stop;
	_Atomic int pushed;
	_Atomic int popped;
	_Atomic int errors;
};

static void *k6_shub_producer_fn(void *arg)
{
	struct k6_tsan_shub_ctx *ctx = (struct k6_tsan_shub_ctx *)arg;
	u8 payload[48];
	int i;

	for (i = 0; i < 600; i++) {
		u32 plen = (u32)(16 + (i % 33));
		int rc;

		memset(payload, (u8)(i & 0xFF), plen);
		rc = xring_shub_ring_push(&ctx->ring, payload, plen, (u32)(i + 1));
		if (rc == 0) {
			atomic_fetch_add(&ctx->pushed, 1);
		} else if (rc != -EBUSY && rc != -ENOSPC) {
			atomic_fetch_add(&ctx->errors, 1);
		}
	}
	return NULL;
}

static void *k6_shub_consumer_fn(void *arg)
{
	struct k6_tsan_shub_ctx *ctx = (struct k6_tsan_shub_ctx *)arg;
	u8 out[64];
	int idle = 0;

	while (!atomic_load(&ctx->stop) || idle < 200) {
		u32 olen = 0U, oseq = 0U;
		int rc = xring_shub_ring_pop(&ctx->ring, out, sizeof(out), &olen, &oseq);

		if (rc == 0) {
			idle = 0;
			if (olen < 16U || olen > 48U || oseq == 0U ||
			    out[0] != (u8)((oseq - 1U) & 0xFFU))
				atomic_fetch_add(&ctx->errors, 1);
			atomic_fetch_add(&ctx->popped, 1);
		} else if (rc == -ENODATA || rc == -EBUSY) {
			if (atomic_load(&ctx->stop))
				idle++;
		} else {
			atomic_fetch_add(&ctx->errors, 1);
			break;
		}
	}
	return NULL;
}

static void test_k6_display_shub_usb_tail_cores(void)
{
	/* 1. xring-drm Display ABI: plane_ext_state (16B), crtc_ext_state (72B), IOCTLs 0x44..0x49, DT */
	{
		struct xring_plane_ext_state pext = { 0 };
		struct xring_crtc_ext_state cext = { 0 };
		struct xring_dpu_debug_ctrl dbg = { 0 };
		struct xring_dpu_hw_cap_entry caps[3];
		struct xring_dpu_hw_blk_info binfo = { 0 };
		struct xring_mi_disp_dp_in_req dpin = { 0 };
		u32 copy_cnt = 0U;

		pext.layer_side = 1U;
		pext.extender_mode = 2U;
		pext.axi_id = 3U; /* RDMA_AXI_DEFAULT */
		pext.stripe_count = 8U;
		pext.source_split_en = 1U;
		pext.protected_en = 0U;
		CHECK(xring_k6_drm_validate_plane_ext(&pext) == 0,
		      "k6 drm valid plane_ext_state including axi_id=3 accepted");
		CHECK(xring_k6_drm_validate_plane_ext(NULL) == -EINVAL,
		      "k6 drm NULL plane_ext_state rejected");
		pext.layer_side = 3U;
		CHECK(xring_k6_drm_validate_plane_ext(&pext) == -EINVAL,
		      "k6 drm plane_ext_state layer_side>2 rejected");
		pext.layer_side = 0U;
		pext.extender_mode = 4U;
		CHECK(xring_k6_drm_validate_plane_ext(&pext) == -EINVAL,
		      "k6 drm plane_ext_state extender_mode>3 rejected");
		pext.extender_mode = 0U;
		pext.axi_id = 4U;
		CHECK(xring_k6_drm_validate_plane_ext(&pext) == -EINVAL,
		      "k6 drm plane_ext_state axi_id>3 rejected");
		pext.axi_id = 0U;
		pext.stripe_count = 17U;
		CHECK(xring_k6_drm_validate_plane_ext(&pext) == -ERANGE,
		      "k6 drm plane_ext_state stripe_count>16 rejected (-ERANGE)");
		pext.stripe_count = 4U;
		pext.source_split_en = 2U;
		CHECK(xring_k6_drm_validate_plane_ext(&pext) == -EINVAL,
		      "k6 drm plane_ext_state source_split_en>1 rejected");
		pext.source_split_en = 0U;
		pext.protected_en = 2U;
		CHECK(xring_k6_drm_validate_plane_ext(&pext) == -EINVAL,
		      "k6 drm plane_ext_state protected_en>1 rejected");

		cext.mixer_type = 1U;
		cext.keep_power_on = 1U;
		cext.lm_width = 1440U;
		cext.lm_height = 3200U;
		CHECK(xring_k6_drm_validate_crtc_ext(&cext) == 0,
		      "k6 drm valid crtc_ext_state 1440x3200 accepted");
		CHECK(xring_k6_drm_validate_crtc_ext(NULL) == -EINVAL,
		      "k6 drm NULL crtc_ext_state rejected");
		cext.mixer_type = 4U;
		CHECK(xring_k6_drm_validate_crtc_ext(&cext) == -EINVAL,
		      "k6 drm crtc_ext_state mixer_type>3 rejected");
		cext.mixer_type = 2U;
		cext.keep_power_on = 2U;
		CHECK(xring_k6_drm_validate_crtc_ext(&cext) == -EINVAL,
		      "k6 drm crtc_ext_state keep_power_on>1 rejected");
		cext.keep_power_on = 0U;
		cext.lm_width = 7681U;
		CHECK(xring_k6_drm_validate_crtc_ext(&cext) == -ERANGE,
		      "k6 drm crtc_ext_state lm_width>7680 rejected (-ERANGE)");
		cext.lm_width = 3840U;
		cext.lm_height = 4321U;
		CHECK(xring_k6_drm_validate_crtc_ext(&cext) == -ERANGE,
		      "k6 drm crtc_ext_state lm_height>4320 rejected (-ERANGE)");

		dbg.type = 0x10U;
		CHECK(xring_k6_drm_validate_debug_ctrl(&dbg) == 0,
		      "k6 drm debug_ctrl type=0x10 accepted");
		dbg.type = 0x11U;
		CHECK(xring_k6_drm_validate_debug_ctrl(&dbg) == -EINVAL &&
		      xring_k6_drm_validate_debug_ctrl(NULL) == -EINVAL,
		      "k6 drm debug_ctrl type>=0x11 / NULL rejected");

		memset(caps, 0, sizeof(caps));
		caps[0].blk_count = XRING_DPU_RCH_MAX;
		caps[1].blk_count = XRING_DPU_MIXER_MAX;
		caps[2].blk_count = XRING_DPU_WB_MAX;
		CHECK(xring_k6_drm_sum_hw_blk_num(caps, 3U) == 15U &&
		      xring_k6_drm_sum_hw_blk_num(NULL, 3U) == 0U &&
		      xring_k6_drm_sum_hw_blk_num(caps, 33U) == 0U,
		      "k6 drm hw_blk_num sum & bounds");
		caps[1].blk_count = 0xFFFFFFFFU;
		CHECK(xring_k6_drm_sum_hw_blk_num(caps, 2U) == 0xFFFFFFFFU,
		      "k6 drm hw_blk_num saturates without u32 wrap");

		binfo.count = 8U;
		binfo.user_ptr = 0x12340000ULL;
		CHECK(xring_k6_drm_validate_hw_blk_info(&binfo, 3U, &copy_cnt) == 0 && copy_cnt == 3U,
		      "k6 drm hw_blk_info clamps copy_cnt to avail");
		binfo.count = 0U;
		CHECK(xring_k6_drm_validate_hw_blk_info(&binfo, 3U, &copy_cnt) == -EINVAL,
		      "k6 drm hw_blk_info count==0 rejected");
		binfo.count = 129U;
		CHECK(xring_k6_drm_validate_hw_blk_info(&binfo, 3U, &copy_cnt) == -ERANGE,
		      "k6 drm hw_blk_info count>128 rejected (-ERANGE)");
		binfo.count = 2U;
		binfo.user_ptr = 0ULL;
		CHECK(xring_k6_drm_validate_hw_blk_info(&binfo, 3U, &copy_cnt) == -EINVAL,
		      "k6 drm hw_blk_info NULL user_ptr rejected");

		dpin.version = 1U;
		dpin.disp_id = 0U;
		dpin.state = 2U;
		CHECK(xring_k6_drm_validate_dp_in_req(&dpin, false) == -ENODEV &&
		      xring_k6_drm_validate_dp_in_req(&dpin, true) == 0,
		      "k6 mi_disp dp_in fail-closed -ENODEV when LT2204 absent on o2s");
		dpin.disp_id = 2U;
		CHECK(xring_k6_drm_validate_dp_in_req(&dpin, true) == -EINVAL,
		      "k6 mi_disp dp_in disp_id>=2 rejected");
		dpin.disp_id = 1U;
		dpin.state = 4U;
		CHECK(xring_k6_drm_validate_dp_in_req(&dpin, true) == -EINVAL &&
		      xring_k6_drm_validate_dp_in_req(NULL, true) == -EINVAL,
		      "k6 mi_disp dp_in state>3 / NULL rejected");

		CHECK(xring_k6_drm_parse_esd_mode("err_int") == XRING_DSI_ESD_ERR_INT &&
		      xring_k6_drm_parse_esd_mode("err_int_and_reg_read") == XRING_DSI_ESD_ERR_INT_AND_READ &&
		      xring_k6_drm_parse_esd_mode("reg_read") == XRING_DSI_ESD_REG_RD &&
		      xring_k6_drm_parse_esd_mode("te_signal") == XRING_DSI_ESD_TE_IRQ &&
		      xring_k6_drm_parse_esd_mode("none") == XRING_DSI_ESD_NONE &&
		      xring_k6_drm_parse_esd_mode("") == -EINVAL &&
		      xring_k6_drm_parse_esd_mode("invalid") == -EINVAL &&
		      xring_k6_drm_parse_esd_mode(NULL) == -EINVAL,
		      "k6 drm dsi-panel-esd-mode string parser matches o2s DTBO");
		CHECK(xring_k6_drm_validate_frame_power(0x03U, 120U, 60U) == 0 &&
		      xring_k6_drm_validate_frame_power(0x100U, 120U, 60U) == -EINVAL &&
		      xring_k6_drm_validate_frame_power(0x01U, 241U, 60U) == -ERANGE &&
		      xring_k6_drm_validate_frame_power(0x01U, 120U, 241U) == -ERANGE,
		      "k6 drm frame_power & ulps max fps validation");
	}

	/* 2. SensorHub (shub_boot_prepare / xr_firq / 32 KiB 0x45478000 ring boundary + TSan) */
	{
		CHECK(xring_k6_shub_parse_chip_name("xring_o1") == XRING_SHUB_CHIP_O1 &&
		      xring_k6_shub_parse_chip_name("xring_o1_asic") == XRING_SHUB_CHIP_O1 &&
		      xring_k6_shub_parse_chip_name("xring_o3") == XRING_SHUB_CHIP_O3 &&
		      xring_k6_shub_parse_chip_name("xring") == XRING_SHUB_CHIP_UNKNOWN &&
		      xring_k6_shub_parse_chip_name(NULL) == XRING_SHUB_CHIP_UNKNOWN,
		      "k6 shub chip_name parser");
		CHECK(xring_k6_firq_validate_chan(0, 16) == 0 &&
		      xring_k6_firq_validate_chan(15, 16) == 0 &&
		      xring_k6_firq_validate_chan(16, 16) == -ERANGE &&
		      xring_k6_firq_validate_chan(-1, 16) == -ERANGE &&
		      xring_k6_firq_validate_chan(0, 0) == -ENODEV &&
		      xring_k6_firq_validate_chan(0, 17) == -ENODEV,
		      "k6 firq channel bounds validation");
		CHECK(xring_k6_firq_clear_mask(0) == (1U << 16) &&
		      xring_k6_firq_clear_mask(15) == (1U << 31) &&
		      xring_k6_firq_clear_mask(-1) == 0U &&
		      xring_k6_firq_clear_mask(16) == 0U,
		      "k6 firq unsigned clear mask avoids UB at chan=15");

		/* Edge cases on SHM ring: -ENOMEM preserves read_pos, overflow len -> -EFAULT */
		u8 raw[0x40 + 128];
		struct xring_shub_ring r;
		u8 p_in[24];
		u8 p_out[32];
		u32 olen = 0U, oseq = 0U;
		struct xring_shub_shm_manager mgr;
		struct xring_shub_shm_pkt_hdr ph;

		memset(raw, 0, sizeof(raw));
		memset(p_in, 0x5A, sizeof(p_in));
		CHECK(xring_shub_ring_init(&r, raw, sizeof(raw), true) == 0,
		      "k6 shub ring init 64+128B");
		CHECK(xring_shub_ring_pop(&r, p_out, sizeof(p_out), &olen, &oseq) == -ENODATA,
		      "k6 shub empty ring returns -ENODATA");
		CHECK(xring_shub_ring_push(&r, p_in, 24U, 77U) == 0,
		      "k6 shub push 24B packet");
		CHECK(xring_shub_ring_pop(&r, p_out, 8U, &olen, &oseq) == -ENOMEM,
		      "k6 shub short output buffer returns -ENOMEM");
		memcpy(&mgr, raw, sizeof(mgr));
		CHECK(mgr.read_pos == 0U && mgr.read_cnt == 0U,
		      "k6 shub -ENOMEM must NOT advance read_pos/read_cnt");
		CHECK(xring_shub_ring_pop(&r, p_out, sizeof(p_out), &olen, &oseq) == 0 &&
		      olen == 24U && oseq == 77U && memcmp(p_out, p_in, 24U) == 0,
		      "k6 shub retry pop after -ENOMEM recovers full packet");

		/* Inject integer-overflow data_len=0xFFFFFFF0 -> fail-closed drain */
		memset(raw, 0, sizeof(raw));
		CHECK(xring_shub_ring_init(&r, raw, sizeof(raw), true) == 0,
		      "k6 shub reinit for overflow injection");
		memset(&ph, 0, sizeof(ph));
		ph.magic = XRING_SHUB_PKT_MAGIC;
		ph.data_len = 0xFFFFFFF0U;
		ph.seq_or_type = 99U;
		memcpy(raw + 0x40, &ph, sizeof(ph));
		memcpy(&mgr, raw, sizeof(mgr));
		mgr.write_pos = 64U;
		mgr.write_cnt = 1U;
		memcpy(raw, &mgr, sizeof(mgr));
		CHECK(xring_shub_ring_pop(&r, p_out, sizeof(p_out), &olen, &oseq) < 0,
		      "k6 shub integer-overflow data_len rejected fail-closed");
		memcpy(&mgr, raw, sizeof(mgr));
		CHECK(mgr.read_pos == mgr.write_pos && mgr.read_cnt == mgr.write_cnt,
		      "k6 shub corrupt packet drains read_pos to write_pos");

		/* Full 32 KiB 4-thread TSan concurrency stress (2 producers + 2 consumers) */
		struct k6_tsan_shub_ctx *tctx = (struct k6_tsan_shub_ctx *)calloc(1, sizeof(*tctx));
		CHECK(tctx != NULL, "k6 shub tsan ctx alloc");
		if (tctx) {
			pthread_t th[4];
			u8 drain_out[64];
			int drain_rc;
			int k;

			CHECK(xring_shub_ring_init(&tctx->ring, tctx->shm, sizeof(tctx->shm), true) == 0,
			      "k6 shub 32 KiB ring init");
			atomic_init(&tctx->stop, 0);
			atomic_init(&tctx->pushed, 0);
			atomic_init(&tctx->popped, 0);
			atomic_init(&tctx->errors, 0);
			pthread_create(&th[0], NULL, k6_shub_producer_fn, tctx);
			pthread_create(&th[1], NULL, k6_shub_producer_fn, tctx);
			pthread_create(&th[2], NULL, k6_shub_consumer_fn, tctx);
			pthread_create(&th[3], NULL, k6_shub_consumer_fn, tctx);
			pthread_join(th[0], NULL);
			pthread_join(th[1], NULL);
			atomic_store(&tctx->stop, 1);
			for (k = 2; k < 4; k++)
				pthread_join(th[k], NULL);
			/* Drain any straggler packets (producer max packet is 48B; match consumer 64B buffer) */
			while ((drain_rc = xring_shub_ring_pop(&tctx->ring, drain_out, sizeof(drain_out), &olen, &oseq)) == 0) {
				if (olen < 16U || olen > 48U || oseq == 0U)
					atomic_fetch_add(&tctx->errors, 1);
				atomic_fetch_add(&tctx->popped, 1);
			}
			CHECK(drain_rc == -ENODATA &&
			      atomic_load(&tctx->errors) == 0 &&
			      atomic_load(&tctx->pushed) > 0 &&
			      atomic_load(&tctx->pushed) == atomic_load(&tctx->popped),
			      "k6 shub 32 KiB 4-thread TSan push==pop zero corruption");
			free(tctx);
		}
	}

	/* 3. USB lpmode / suspend_late / PTN3222 pairs / PS5169 SM / PD DP-connect */
	{
		const u32 good_pairs[4] = { 0x12U, 0x04U, 0x34U, 0x05U };
		const u32 bad_reg[2] = { 0x12U, 0x20U };
		const u32 bad_val[2] = { 0x100U, 0x04U };
		struct xring_ps5169_sm sm = { 0 };
		bool act = false;
		u8 dp_conn = 0U;

		CHECK(xring_k6_usb_suspend_late_check(0U) == 0 &&
		      xring_k6_usb_suspend_late_check(1U) == -EBUSY &&
		      xring_k6_usb_suspend_late_check(0xFFU) == -EBUSY,
		      "k6 usb suspend_late vote_status!=0 -> -EBUSY");
		CHECK(xring_k6_usb_lpmode_plan(XRING_USB_FLAG_GLOBAL_VOTE, 2U) == XRING_USB_LP_ACT_UNVOTE &&
		      xring_k6_usb_lpmode_plan(0U, 0U) == XRING_USB_LP_ACT_MEM_SDDS &&
		      xring_k6_usb_lpmode_plan(0U, 1U) == XRING_USB_LP_ACT_MEM_SDDS &&
		      xring_k6_usb_lpmode_plan(0U, 2U) == XRING_USB_LP_ACT_STANDBY_SDDS &&
		      xring_k6_usb_lpmode_plan(0U, 3U) == -EINVAL,
		      "k6 usb lpmode action routing");

		CHECK(xring_k6_repeater_validate_pairs(NULL, 0, 0x17U) == 0 &&
		      xring_k6_repeater_validate_pairs(good_pairs, 4, 0x17U) == 0 &&
		      xring_k6_repeater_validate_pairs(good_pairs, 3, 0x17U) == -EINVAL &&
		      xring_k6_repeater_validate_pairs(NULL, 2, 0x17U) == -EINVAL &&
		      xring_k6_repeater_validate_pairs(bad_reg, 2, 0x17U) == -ERANGE &&
		      xring_k6_repeater_validate_pairs(bad_val, 2, 0x17U) == -ERANGE,
		      "k6 ptn3222 repeater pair validation rejects odd count / OOB");

		CHECK(xring_k6_ps5169_notify_usb_dev(&sm, 0U) == -ENODEV &&
		      xring_k6_ps5169_gadget_bind(&sm, &act) == -ENODEV &&
		      xring_k6_ps5169_gadget_unbind(&sm, &act) == -ENODEV,
		      "k6 ps5169 unprobed (!present) fail-closed -ENODEV");
		sm.present = true;
		CHECK(xring_k6_ps5169_notify_usb_dev(&sm, 2U) == -EINVAL &&
		      xring_k6_ps5169_notify_usb_dev(&sm, 1U) == 0 &&
		      sm.op_mode == XRING_PS5169_MODE_USB && sm.orientation == 1U && !sm.enabled,
		      "k6 ps5169 notify_usb_dev transitions NONE->USB without enabling hw");
		CHECK(xring_k6_ps5169_gadget_bind(&sm, &act) == 0 && act && sm.enabled,
		      "k6 ps5169 gadget_bind enables USB mode");
		CHECK(xring_k6_ps5169_gadget_unbind(&sm, &act) == 0 && act && !sm.enabled,
		      "k6 ps5169 gadget_unbind disables USB mode");
		sm.op_mode = XRING_PS5169_MODE_DP;
		CHECK(xring_k6_ps5169_gadget_bind(&sm, &act) == 0 && !act &&
		      xring_k6_ps5169_gadget_unbind(&sm, &act) == 0 && !act,
		      "k6 ps5169 gadget bind/unbind ignores DP-only mode");
		sm.op_mode = 99U;
		CHECK(xring_k6_ps5169_notify_usb_dev(&sm, 0U) == -EPROTO &&
		      xring_k6_ps5169_gadget_bind(&sm, &act) == -EPROTO &&
		      xring_k6_ps5169_gadget_unbind(&sm, &act) == -EPROTO,
		      "k6 ps5169 OOB op_mode returns -EPROTO without brk trap");

		CHECK(xring_k6_pd_dp_connect_event(0x0BU, 1, &dp_conn) == 0 && dp_conn == 1U &&
		      xring_k6_pd_dp_connect_event(0x0AU, 0, &dp_conn) == 0 && dp_conn == 1U &&
		      xring_k6_pd_dp_connect_event(0x0BU, 0, &dp_conn) == 0 && dp_conn == 0U &&
		      xring_k6_pd_dp_connect_event(0x0BU, 1, NULL) == -EINVAL,
		      "k6 pd mca_dp_connect_process_event evt=0x0b semantics");
	}

	/* 4. Tail Drivers: NPU Freq SMC/SHM (2730375), HPC NPU status, Thermal ipa_cdev_limits */
	{
		struct xring_npu_profile_info pinfo = { 0 };
		struct xring_npu_usage_shm ushm;
		u32 cnt = 0U, freqs[XRING_NPU_USAGE_MAX_OPPS] = { 0 };
		u64 ms[XRING_NPU_USAGE_MAX_OPPS] = { 0 };
		struct xring_ipa_cdev_limits lim = { 0 };

		CHECK(xring_k6_npu_decode_profile(0ULL, 3ULL, 0ULL, 7ULL, 0x15ULL, &pinfo) == 0 &&
		      pinfo.cur_profile == 3U && pinfo.min_profile == 0U &&
		      pinfo.max_profile == 7U && pinfo.vote_mask == 0x15U &&
		      xring_k6_npu_decode_profile(1ULL, 0, 0, 0, 0, &pinfo) == -ECOMM &&
		      xring_k6_npu_decode_profile(0ULL, 0, 0, 0, 0, NULL) == -EINVAL,
		      "k6 npu profile info decode (SMC 0xc3002501)");

		CHECK(xring_k6_npu_ticks_to_ms(0ULL) == 0ULL &&
		      xring_k6_npu_ticks_to_ms(2730375ULL) == 1000ULL &&
		      xring_k6_npu_ticks_to_ms(27303750ULL) == 10000ULL &&
		      xring_k6_npu_ticks_to_ms(0xFFFFFFFFFFFFFFFFULL) > 0ULL,
		      "k6 npu ticks_to_ms exact divisor 2730375 and overflow-safe");

		memset(&ushm, 0, sizeof(ushm));
		ushm.count = 2U;
		ushm.freqs[0] = 400000U;
		ushm.freqs[1] = 1200000U;
		ushm.ticks[0] = 2730375ULL * 5ULL;
		ushm.ticks[1] = 2730375ULL / 2ULL;
		CHECK(xring_k6_npu_parse_usage_shm((const u8 *)&ushm, sizeof(ushm),
						   &cnt, freqs, ms) == 0 &&
		      cnt == 2U && freqs[0] == 400000U && ms[0] == 5000ULL &&
		      freqs[1] == 1200000U && ms[1] == 499ULL,
		      "k6 npu usage SHM 0x80 parse");
		ushm.count = 9U;
		CHECK(xring_k6_npu_parse_usage_shm((const u8 *)&ushm, sizeof(ushm),
						   &cnt, freqs, ms) == -EIO &&
		      xring_k6_npu_parse_usage_shm((const u8 *)&ushm, 0x7FU,
						   &cnt, freqs, ms) == -EIO,
		      "k6 npu usage SHM rejects count>8 and len<0x80");

		CHECK(xring_k6_hpc_extract_npu_status(0x0U) == 0U &&
		      xring_k6_hpc_can_powerup(0x0U) &&
		      xring_k6_hpc_can_powerup(0x4U) &&
		      !xring_k6_hpc_can_powerup(0x8U) &&
		      !xring_k6_hpc_can_powerdown(0x0U) &&
		      xring_k6_hpc_can_powerdown(0x4U) &&
		      !xring_k6_hpc_can_powerdown(0xCU) &&
		      xring_k6_hpc_encode_npu_status(2U) == 0x000C0008U,
		      "k6 hpc NPU status [3:2] & write-enable 0xc0000");

		CHECK(xring_k6_thermal_parse_ipa_limits(
			"cpu0:1800000 cpu2:2400000 cpu4:2800000 cpu8:3400000 gpu:1100000\n", &lim) == 0 &&
		      lim.cpu0 == 1800000U && lim.cpu2 == 2400000U &&
		      lim.cpu4 == 2800000U && lim.cpu8 == 3400000U && lim.gpu == 1100000U,
		      "k6 thermal ipa_cdev_limits valid parse");
		CHECK(xring_k6_thermal_parse_ipa_limits("cpu0:1 cpu2:2", &lim) == -EINVAL &&
		      xring_k6_thermal_parse_ipa_limits("cpu0:99999999999 cpu2:0 cpu4:0 cpu8:0 gpu:0", &lim) == -ERANGE &&
		      xring_k6_thermal_parse_ipa_limits("cpu0:1 cpu2:2 cpu4:3 cpu8:4 gpu:5 extra", &lim) == -EINVAL &&
		      xring_k6_thermal_parse_ipa_limits(NULL, &lim) == -EINVAL,
		      "k6 thermal ipa_cdev_limits rejects truncated/overflow/trailing/NULL");
	}
	/* 7. K-6 adversarial regression checks (16B blk entry, panel_te, shub u32 wrap) */
	{
		struct xring_dpu_hw_blk_info binfo = { 0 };
		u32 to_copy = 0U;
		size_t copy_bytes = 0U;

		binfo.count = 3U;
		binfo.user_ptr = 0x1000ULL;
		CHECK(sizeof(struct xring_dpu_hw_blk_entry) == 16U &&
		      xring_k6_drm_validate_hw_blk_info_bytes(&binfo, 79U, &to_copy, &copy_bytes) == 0 &&
		      to_copy == 3U && copy_bytes == 48U,
		      "k6 drm hw_blk_info uses 16B per-instance record (no 56B overflow)");
		binfo.count = 128U;
		CHECK(xring_k6_drm_validate_hw_blk_info_bytes(&binfo, 79U, &to_copy, &copy_bytes) == 0 &&
		      to_copy == 79U && copy_bytes == 79U * 16U,
		      "k6 drm hw_blk_info clamps oversized request to available instances");
		binfo.count = 0U;
		CHECK(xring_k6_drm_validate_hw_blk_info_bytes(&binfo, 79U, &to_copy, &copy_bytes) == -EINVAL &&
		      xring_k6_drm_validate_hw_blk_info_bytes(NULL, 79U, &to_copy, &copy_bytes) == -EINVAL,
		      "k6 drm hw_blk_info rejects zero count and NULL");
		binfo.count = 4U;
		binfo.user_ptr = 0ULL;
		CHECK(xring_k6_drm_validate_hw_blk_info_bytes(&binfo, 79U, &to_copy, &copy_bytes) == -EINVAL,
		      "k6 drm hw_blk_info rejects NULL user_ptr");
		CHECK(xring_k6_drm_parse_esd_mode("panel_te") == XRING_DSI_ESD_TE_IRQ &&
		      xring_k6_drm_parse_esd_mode("te_signal") == XRING_DSI_ESD_TE_IRQ,
		      "k6 drm esd_mode accepts both panel_te (dsi_panel.c) and te_signal");
		CHECK(xring_k6_shub_ring_has_pending(0U, 0xFFFFFFFFU) &&
		      xring_k6_shub_ring_has_pending(5U, 0xFFFFFFFEU) &&
		      !xring_k6_shub_ring_has_pending(0xFFFFFFFFU, 0xFFFFFFFFU),
		      "k6 shub ring handles 32-bit write_cnt wraparound");
	}

	/* 8. K-6.5a OS4 xring,dpu-cmdlist DT validation & 2-channel WFD TLB contracts */
	{
		u32 align = 0U;
		u32 cursor = 0U;
		u32 tlb_words[4] = { 0 };
		int idx0 = -1, idx1 = -1, idx2 = -1, idx3 = -1;

		CHECK(xring_k6_cmdlist_validate_dt("dpu", 0xE7000000ULL, 0x5A000U, 13U, 0U, &align) == 0 &&
		      align == 16U,
		      "k6 dpu-cmdlist OS4 dpu DT defaults omitted cmdlist-mem-align to 16");
		CHECK(xring_k6_cmdlist_validate_offsets(0x5A000U, 0x500U, 0x3C0U) == 0 &&
		      xring_k6_cmdlist_validate_offsets(0x4000U, 0x300U, 0x1C0U) == 0 &&
		      xring_k6_cmdlist_validate_offsets(0x5A000U, 0x5A000U, 0x3C0U) == -EINVAL &&
		      xring_k6_cmdlist_validate_offsets(0x5A000U, 0x500U, 0x60000U) == -EINVAL &&
		      xring_k6_cmdlist_validate_offsets(0U, 0U, 0U) == -EINVAL,
		      "k6 dpu-cmdlist validates OS4 dpu/veu register offsets inside reg_len");
		CHECK(xring_k6_cmdlist_validate_dt("veu", 0xE7200000ULL, 0x4000U, 1U, 32U, &align) == 0 &&
		      align == 32U,
		      "k6 dpu-cmdlist OS4 veu DT accepts explicit align=32");
		CHECK(xring_k6_cmdlist_validate_dt("xupe", 0xE7000000ULL, 0x1000U, 1U, 0U, &align) == -EINVAL &&
		      xring_k6_cmdlist_validate_dt("dpu", 0ULL, 0x5A000U, 13U, 0U, &align) == -EINVAL &&
		      xring_k6_cmdlist_validate_dt("dpu", 0xE7000000ULL, 0U, 13U, 0U, &align) == -EINVAL &&
		      xring_k6_cmdlist_validate_dt("dpu", 0xE7000000ULL, 0x5A000U, 0U, 0U, &align) == -EINVAL &&
		      xring_k6_cmdlist_validate_dt("dpu", 0xE7000000ULL, 0x5A000U, 33U, 0U, &align) == -EINVAL &&
		      xring_k6_cmdlist_validate_dt("dpu", 0xE7000000ULL, 0x5A000U, 13U, 0U, NULL) == -EINVAL,
		      "k6 dpu-cmdlist rejects invalid prefix, zero addr/len, OOB ch_cnt, NULL");

		CHECK(xring_k6_wfd_event_slot(true) == 0U &&
		      xring_k6_wfd_event_slot(false) == 1U &&
		      xring_k6_wfd_event_dispatch_slot(XRING_K6_XPLAYER_EVENT_VSYNC) == 1U &&
		      xring_k6_wfd_event_dispatch_slot(XRING_K6_XPLAYER_EVENT_FRM_BEGIN) == 0U &&
		      xring_k6_wfd_event_dispatch_slot(XRING_K6_XPLAYER_EVENT_FRM_DONE) == 0U,
		      "k6 OS4 2-channel dpu_wfd_event routes VSYNC->sink(1) and FRAME_*->source(0)");
		CHECK(xring_k6_wfd_tlb_word0() == ((0xC104U >> 2) | (0xFFFU << 19)),
		      "k6 WFD TLB cmdlist word0 encodes reg 0xC104 with full strobe 0xFFF");
		CHECK(xring_k6_wfd_encode_tlb_words(0x0000000812345000ULL, tlb_words) == 0 &&
		      tlb_words[0] == ((0xC104U >> 2) | (0xFFFU << 19)) &&
		      tlb_words[1] == 0x12345000U &&
		      tlb_words[2] == 0x00000008U &&
		      tlb_words[3] == 0x12345000U &&
		      xring_k6_wfd_encode_tlb_words(0ULL, NULL) == -EINVAL,
		      "k6 WFD TLB cmdlist preserves 64-bit upper_32_bits(tlb_pa) for >4GiB DRAM");
		CHECK(xring_k6_wfd_next_tlb_index(&cursor, &idx0) == 0 && idx0 == 0 &&
		      xring_k6_wfd_next_tlb_index(&cursor, &idx1) == 0 && idx1 == 1 &&
		      xring_k6_wfd_next_tlb_index(&cursor, &idx2) == 0 && idx2 == 2 &&
		      xring_k6_wfd_next_tlb_index(&cursor, &idx3) == 0 && idx3 == 0 &&
		      xring_k6_wfd_next_tlb_index(NULL, &idx0) == -EINVAL,
		      "k6 WFD TLB round-robin wraps across 3 IOVA domains & rejects NULL");
	}

	/* 9. K-6.5a xring-ade xplayer dma_buf refcount, deinit drain & remove order */
	{
		struct xring_k6_xplayer_fifo_model fifo;
		struct xring_k6_xplayer_dmabuf_ref bufs[XRING_K6_XPLAYER_MAX_ENTRIES + 2];
		struct xring_k6_xplayer_fifo_entry ent;
		u32 i;

		memset(&fifo, 0, sizeof(fifo));
		xring_k6_xplayer_buf_init(&bufs[0]);
		CHECK(xring_k6_xplayer_enqueue_slice(&fifo, &bufs[0]) == -EINVAL &&
		      bufs[0].refcnt == 1 && !bufs[0].freed && !bufs[0].uaf,
		      "k6 xplayer uninit enqueue releases acquired dma_buf ref cleanly");

		xring_k6_xplayer_fifo_init(&fifo);
		/* Enqueue holds ref so producer dma_buf_put cannot trigger UAF before read() */
		CHECK(xring_k6_xplayer_enqueue_slice(&fifo, &bufs[0]) == 0 &&
		      bufs[0].refcnt == 2,
		      "k6 xplayer enqueue acquires dma_buf ref immediately");
		xring_k6_xplayer_buf_put(&bufs[0]); /* venc drops producer ref */
		CHECK(bufs[0].refcnt == 1 && !bufs[0].freed && !bufs[0].uaf,
		      "k6 xplayer producer put keeps queued dma_buf alive (no UAF)");
		CHECK(xring_k6_xplayer_read_consume(&fifo, true, &ent) == 1 &&
		      ent.buf == &bufs[0] && bufs[0].refcnt == 1 && !bufs[0].freed,
		      "k6 xplayer read consumes enqueued ref 1:1 into dma_buf_fd (no double-get)");
		xring_k6_xplayer_buf_put(&bufs[0]); /* userspace close(fd) */
		CHECK(bufs[0].refcnt == 0 && bufs[0].freed && !bufs[0].uaf,
		      "k6 xplayer close(fd) releases dma_buf ref cleanly to 0");

		/* dma_buf_fd failure path drops enqueued ref cleanly */
		xring_k6_xplayer_buf_init(&bufs[1]);
		CHECK(xring_k6_xplayer_enqueue_slice(&fifo, &bufs[1]) == 0,
		      "k6 xplayer enqueue slice for fd-fail check");
		xring_k6_xplayer_buf_put(&bufs[1]);
		CHECK(xring_k6_xplayer_read_consume(&fifo, false, &ent) == -EMFILE &&
		      bufs[1].refcnt == 0 && bufs[1].freed && !bufs[1].uaf,
		      "k6 xplayer read dma_buf_fd failure puts ref cleanly (no leak)");

		/* Fill 24 slices + 1 event = 1000B/1024B (24B tail < 40B) -> 26th rejected & put */
		for (i = 0; i < XRING_K6_XPLAYER_MAX_ENTRIES - 1U; i++) {
			xring_k6_xplayer_buf_init(&bufs[i]);
			CHECK(xring_k6_xplayer_enqueue_slice(&fifo, &bufs[i]) == 0,
			      "k6 xplayer fill slice entry");
			xring_k6_xplayer_buf_put(&bufs[i]);
		}
		CHECK(xring_k6_xplayer_enqueue_event(&fifo, XRING_K6_XPLAYER_EVENT_FRM_DONE) == 0 &&
		      fifo.used_bytes == 1000U,
		      "k6 xplayer 25 entries occupy 1000/1024 bytes leaving 24B tail");
		xring_k6_xplayer_buf_init(&bufs[XRING_K6_XPLAYER_MAX_ENTRIES]);
		CHECK(xring_k6_xplayer_enqueue_slice(&fifo, &bufs[XRING_K6_XPLAYER_MAX_ENTRIES]) == -ENOSPC &&
		      bufs[XRING_K6_XPLAYER_MAX_ENTRIES].refcnt == 1 &&
		      !bufs[XRING_K6_XPLAYER_MAX_ENTRIES].freed &&
		      xring_k6_xplayer_enqueue_event(&fifo, XRING_K6_XPLAYER_EVENT_VSYNC) == -ENOSPC,
		      "k6 xplayer rejects 26th entry on 24B tail and puts dma_buf ref");

		/* deinit drains all 24 residual slices, skips event, and is idempotent */
		CHECK(xring_k6_xplayer_deinit_drain(&fifo) == XRING_K6_XPLAYER_MAX_ENTRIES - 1U &&
		      fifo.count == 0U && fifo.used_bytes == 0U && !fifo.kfifo_inited &&
		      xring_k6_xplayer_deinit_drain(&fifo) == 0U,
		      "k6 xplayer deinit drains all residual slice dma_bufs and is idempotent");
		{
			bool all_freed = true;
			for (i = 0; i < XRING_K6_XPLAYER_MAX_ENTRIES - 1U; i++) {
				if (bufs[i].refcnt != 0 || !bufs[i].freed || bufs[i].uaf)
					all_freed = false;
			}
			CHECK(all_freed, "k6 xplayer deinit freed 100% of drained slice dma_bufs");
		}

		/* remove order: chrdev_unregister before slice_deinit closes concurrent reopen race */
		xring_k6_xplayer_fifo_init(&fifo);
		CHECK(xring_k6_xplayer_remove_order(&fifo, true, true) == 0 &&
		      !fifo.chrdev_registered && !fifo.kfifo_inited && fifo.removing,
		      "k6 xplayer remove chrdev-first + removing barrier closes concurrent reinit window");
		xring_k6_xplayer_fifo_init(&fifo);
		CHECK(xring_k6_xplayer_remove_order(&fifo, false, true) == -EBUSY,
		      "k6 xplayer remove deinit-first exposes concurrent open/reinit leak");

		/* Cross-session stale ENC_SLICE rejected in EVENT-only session */
		xring_k6_xplayer_fifo_init(&fifo);
		(void)xring_k6_xplayer_deinit_drain(&fifo);
		CHECK(xring_k6_xplayer_slice_init_flags(&fifo, XRING_K6_XPLAYER_FLAG_EVENT) == 0,
		      "k6 xplayer re-init EVENT-only session succeeds");
		xring_k6_xplayer_buf_init(&bufs[0]);
		CHECK(xring_k6_xplayer_enqueue_slice(&fifo, &bufs[0]) == -EINVAL &&
		      bufs[0].refcnt == 1 && !bufs[0].freed && fifo.count == 0U,
		      "k6 xplayer EVENT-only session rejects stale ENC_SLICE and puts ref");

		/* Blocking reader retries (-EAGAIN internal loop) instead of spurious EOF */
		xring_k6_xplayer_fifo_init(&fifo);
		CHECK(xring_k6_xplayer_read_blocking_step(&fifo, false, true, &ent) == -EAGAIN &&
		      xring_k6_xplayer_read_blocking_step(&fifo, true, true, &ent) == 0,
		      "k6 xplayer blocking empty read loops instead of spurious EOF while NONBLOCK returns 0");

		/* Unbind with active blocking reader: kref prevents UAF; non-kref triggers UAF */
		xring_k6_xplayer_fifo_init(&fifo);
		CHECK(xring_k6_xplayer_unbind_with_open_reader(&fifo, true) == 0 &&
		      fifo.priv_freed && !fifo.priv_uaf,
		      "k6 xplayer kref keeps priv alive across unbind until open fd closes (no UAF)");
		xring_k6_xplayer_fifo_init(&fifo);
		CHECK(xring_k6_xplayer_unbind_with_open_reader(&fifo, false) == -EFAULT &&
		      fifo.priv_uaf,
		      "k6 xplayer non-kref devm_kzalloc model detects slab UAF on unbind with open reader");
	}
}

struct k65b_tsan_doze_ctx {
	pthread_mutex_t lock;
	struct xring_k65b_doze_state st;
	u32 iters;
};

static void *k65b_tsan_doze_worker(void *arg)
{
	struct k65b_tsan_doze_ctx *ctx = (struct k65b_tsan_doze_ctx *)arg;
	u32 i;

	for (i = 0U; i < ctx->iters; i++) {
		pthread_mutex_lock(&ctx->lock);
		(void)xring_k65b_doze_unvote(&ctx->st, i % 4U);
		(void)xring_k65b_doze_vote(&ctx->st, (i + 1U) % 4U);
		if (i == ctx->iters / 2U)
			xring_k65b_doze_unbind(&ctx->st);
		pthread_mutex_unlock(&ctx->lock);
	}
	return NULL;
}

static void test_k65b_b1_gpu_conn_isp_cores(void)
{
	/* 1. GPU freq usage sysfs BL31 prof_num bounds & scnprintf advance */
	{
		u32 eff_prof = 0U, eff_opp = 0U;
		size_t pos = 0U;

		CHECK(xring_k65b_gpufreq_usage_plan(12U, XR_K65B_GPU_MAX_PROF, 12U, &eff_prof, &eff_opp) == 0 &&
		      eff_prof == 12U && eff_opp == 12U,
		      "k65b gpufreq valid prof_num == opp_cnt");
		CHECK(xring_k65b_gpufreq_usage_plan(8U, XR_K65B_GPU_MAX_PROF, 16U, &eff_prof, &eff_opp) == 0 &&
		      eff_prof == 8U && eff_opp == 8U,
		      "k65b gpufreq clamps opp_cnt > prof_num");
		CHECK(xring_k65b_gpufreq_usage_plan(8U, XR_K65B_GPU_MAX_PROF, 0U, &eff_prof, &eff_opp) == 0 &&
		      eff_prof == 8U && eff_opp == 0U,
		      "k65b gpufreq accepts opp_cnt == 0 without underflow");
		CHECK(xring_k65b_gpufreq_usage_plan(0U, XR_K65B_GPU_MAX_PROF, 4U, &eff_prof, &eff_opp) == -ERANGE,
		      "k65b gpufreq rejects prof_num == 0");
		CHECK(xring_k65b_gpufreq_usage_plan(XR_K65B_GPU_MAX_PROF + 1U, XR_K65B_GPU_MAX_PROF, 4U, &eff_prof, &eff_opp) == -ERANGE,
		      "k65b gpufreq rejects prof_num > max_prof (BL31 OOB guard)");
		CHECK(xring_k65b_gpufreq_usage_plan(UINT32_MAX, XR_K65B_GPU_MAX_PROF, 4U, &eff_prof, &eff_opp) == -ERANGE,
		      "k65b gpufreq rejects UINT32_MAX prof_num");
		CHECK(xring_k65b_gpufreq_usage_plan(4U, 0U, 4U, &eff_prof, &eff_opp) == -EINVAL &&
		      xring_k65b_gpufreq_usage_plan(4U, 8U, 4U, NULL, &eff_opp) == -EINVAL &&
		      xring_k65b_gpufreq_usage_plan(4U, 8U, 4U, &eff_prof, NULL) == -EINVAL,
		      "k65b gpufreq rejects invalid NULL / max_prof==0 args");

		pos = xring_k65b_scnprintf_advance(0U, 16U, 10U);
		CHECK(pos == 10U, "k65b scnprintf normal advance");
		pos = xring_k65b_scnprintf_advance(pos, 16U, 100U);
		CHECK(pos == 15U, "k65b scnprintf saturates at cap-1 (preserves NUL)");
		CHECK(xring_k65b_scnprintf_advance(pos, 16U, 5U) == 15U &&
		      xring_k65b_scnprintf_advance(0U, 0U, 5U) == 0U &&
		      xring_k65b_scnprintf_advance(0U, 1U, 5U) == 0U,
		      "k65b scnprintf boundary cap=0/1/full never overflows");
	}

	/* 2. xr_doze ERR_PTR ioremap guard, voter aggregation, & post-unbind MMIO fail-closed */
	{
		struct xring_k65b_doze_state dst;
		u32 v;

		CHECK(xring_k65b_doze_check_ioremap(0) == -EINVAL,
		      "k65b doze rejects NULL ioremap");
		CHECK(xring_k65b_doze_check_ioremap(-ENOMEM) == -ENOMEM &&
		      xring_k65b_doze_check_ioremap(-EBUSY) == -EBUSY &&
		      xring_k65b_doze_check_ioremap(-4095) == -4095,
		      "k65b doze rejects Linux IS_ERR range from devm_platform_get_and_ioremap_resource");
		CHECK(xring_k65b_doze_check_ioremap((intptr_t)0x100000) == 0,
		      "k65b doze accepts valid non-ERR MMIO pointer");

		xring_k65b_doze_init(&dst, 4U, true);
		CHECK(xring_k65b_doze_unvote(&dst, 4U) == -EINVAL &&
		      xring_k65b_doze_vote(&dst, 99U) == -EINVAL &&
		      xring_k65b_doze_unvote(NULL, 0U) == -EINVAL,
		      "k65b doze rejects out-of-range voter and NULL state");
		for (v = 0U; v < 3U; v++) {
			CHECK(xring_k65b_doze_unvote(&dst, v) == 0 && !dst.ap_vote && dst.mmio_write_cnt == 0U,
			      "k65b doze holds off AP doze MMIO write until all voters unvote");
		}
		CHECK(xring_k65b_doze_unvote(&dst, 3U) == 0 && dst.ap_vote && dst.mmio_write_cnt == 1U &&
		      dst.last_mmio_val == ((1U << 16) | 1U),
		      "k65b doze writes AP set bit when last voter unvotes");
		CHECK(xring_k65b_doze_unvote(&dst, 2U) == 0 && dst.mmio_write_cnt == 1U,
		      "k65b doze duplicate unvote is idempotent");
		CHECK(xring_k65b_doze_vote(&dst, 1U) == 0 && !dst.ap_vote && dst.mmio_write_cnt == 2U &&
		      dst.last_mmio_val == (1U << 16),
		      "k65b doze clears AP vote when any voter wakes");

		/* Unbind clears g_vote_usec under spinlock -> zero MMIO writes afterward */
		xring_k65b_doze_unbind(&dst);
		CHECK(xring_k65b_doze_unvote(&dst, 1U) == 0 && dst.mmio_write_cnt == 2U && !dst.ap_vote,
		      "k65b doze unbind prevents post-remove MMIO UAF write");
	}

	/* 2b. TSan multi-threaded concurrent doze vote/unvote + mid-flight unbind */
	{
		struct k65b_tsan_doze_ctx tctx;
		pthread_t th[4];
		int i;

		pthread_mutex_init(&tctx.lock, NULL);
		xring_k65b_doze_init(&tctx.st, 4U, true);
		tctx.iters = 500U;
		for (i = 0; i < 4; i++)
			CHECK(pthread_create(&th[i], NULL, k65b_tsan_doze_worker, &tctx) == 0,
			      "k65b tsan doze thread created");
		for (i = 0; i < 4; i++)
			pthread_join(th[i], NULL);
		CHECK(!tctx.st.mmio_mapped, "k65b tsan doze completed unbind without data race");
		pthread_mutex_destroy(&tctx.lock);
	}

	/* 3. connfem SKU op[] bounded append & atomic rollback */
	{
		struct xring_k65b_connfem_cat cat;
		const u32 ok_vals[4] = { 1U, 2U, 3U, 4U };
		const u32 ovf_vals[3] = { 9U, 10U, 11U };

		memset(&cat, 0, sizeof(cat));
		CHECK(xring_k65b_connfem_append_ops(&cat, ok_vals, 4U, 6U) == 0 &&
		      cat.op_count == 4U && cat.op[3] == 4U,
		      "k65b connfem appends within CONNFEM_FEM_LOGIC_COUNT");
		CHECK(xring_k65b_connfem_append_ops(&cat, ovf_vals, 3U, 6U) == -EINVAL &&
		      cat.op_count == 4U,
		      "k65b connfem rejects overflow and rolls back op_count to bk_cnt");
		CHECK(xring_k65b_connfem_append_ops(&cat, ovf_vals, 2U, 6U) == 0 &&
		      cat.op_count == 6U && cat.op[5] == 10U,
		      "k65b connfem accepts exact boundary op_count == max_ops");
		CHECK(xring_k65b_connfem_append_ops(&cat, ok_vals, 1U, 6U) == -EINVAL &&
		      cat.op_count == 6U,
		      "k65b connfem rejects append when already full");
		CHECK(xring_k65b_connfem_append_ops(NULL, ok_vals, 1U, 6U) == -EINVAL &&
		      xring_k65b_connfem_append_ops(&cat, NULL, 1U, 6U) == -EINVAL &&
		      xring_k65b_connfem_append_ops(&cat, ok_vals, 0U, 6U) == 0,
		      "k65b connfem validates NULL/empty arguments");
	}

	/* 4. VI5301 sysfs bin_attribute offset/count clamping */
	{
		size_t out_off = 99U, out_len = 99U;

		CHECK(xring_k65b_bin_read_window(0, 128U, 32U, &out_off, &out_len) == 0 &&
		      out_off == 0U && out_len == 32U,
		      "k65b vi5301 clamps count > max_len at off=0");
		CHECK(xring_k65b_bin_read_window(20, 64U, 32U, &out_off, &out_len) == 0 &&
		      out_off == 20U && out_len == 12U,
		      "k65b vi5301 reads exact tail from mid offset");
		CHECK(xring_k65b_bin_read_window(32, 64U, 32U, &out_off, &out_len) == 0 &&
		      out_len == 0U,
		      "k65b vi5301 returns EOF (0) at off == max_len (fixes infinite cat loop)");
		CHECK(xring_k65b_bin_read_window(999999999999LL, 64U, 32U, &out_off, &out_len) == 0 &&
		      out_len == 0U,
		      "k65b vi5301 handles 64-bit large offset without truncation");
		CHECK(xring_k65b_bin_read_window(-1, 64U, 32U, &out_off, &out_len) == 0 &&
		      out_len == 0U,
		      "k65b vi5301 handles negative loff_t safely");
		CHECK(xring_k65b_bin_read_window(0, 10U, 32U, NULL, &out_len) == -EINVAL &&
		      xring_k65b_bin_read_window(0, 10U, 32U, &out_off, NULL) == -EINVAL,
		      "k65b vi5301 rejects NULL output pointers");
	}

	/* 5. Camera sensor GPIO batch request/free with LIFO rollback */
	{
		struct xring_k65b_gpio_mock_bus bus;
		const u32 pins[4] = { 2U, 7U, 11U, 19U };
		const u32 dup_pins[3] = { 4U, 9U, 4U };

		memset(&bus, 0, sizeof(bus));
		bus.fail_at_idx = XR_K65B_GPIO_MAX_BATCH;
		CHECK(xring_k65b_gpio_request_batch(&bus, pins, 4U) == 0 &&
		      bus.requested_mask == ((1U << 2) | (1U << 7) | (1U << 11) | (1U << 19)),
		      "k65b gpio batch requests all 4 pins");
		xring_k65b_gpio_free_batch(&bus, pins, 4U);
		CHECK(bus.requested_mask == 0U && bus.free_count == 4U &&
		      bus.free_order[0] == 19U && bus.free_order[3] == 2U,
		      "k65b gpio batch frees in strict LIFO order");

		/* Mid-batch failure at idx=2 rolls back pins[1]=7, pins[0]=2 with zero leak */
		memset(&bus, 0, sizeof(bus));
		bus.fail_at_idx = 2U;
		CHECK(xring_k65b_gpio_request_batch(&bus, pins, 4U) == -EBUSY &&
		      bus.requested_mask == 0U && bus.free_count == 2U &&
		      bus.free_order[0] == 7U && bus.free_order[1] == 2U,
		      "k65b gpio batch mid-fail rolls back acquired pins in LIFO with zero leak");

		/* Failure at idx=0 leaves zero free calls and zero leak */
		memset(&bus, 0, sizeof(bus));
		bus.fail_at_idx = 0U;
		CHECK(xring_k65b_gpio_request_batch(&bus, pins, 4U) == -EBUSY &&
		      bus.requested_mask == 0U && bus.free_count == 0U,
		      "k65b gpio batch fail at idx=0 has no underflow");

		/* Duplicate GPIO pin rejected and rolled back cleanly */
		memset(&bus, 0, sizeof(bus));
		bus.fail_at_idx = XR_K65B_GPIO_MAX_BATCH;
		CHECK(xring_k65b_gpio_request_batch(&bus, dup_pins, 3U) == -EBUSY &&
		      bus.requested_mask == 0U && bus.free_count == 2U,
		      "k65b gpio batch duplicate pin fails closed with rollback");
	}

	/* 6. Linux 6.11+ rproc virtqueue_info sparse mapping + error cleanup */
	{
		const struct xring_k65b_vq_info vqs[4] = {
			{ "rx", false },
			{ NULL, false },
			{ "tx", true },
			{ "ctrl", false },
		};
		s32 qidx[4] = { 0 };
		u32 created = 0U;

		CHECK(xring_k65b_map_virtqueues(vqs, 4U, -1, qidx, &created) == 0 &&
		      created == 3U && qidx[0] == 0 && qidx[1] == -1 && qidx[2] == 1 && qidx[3] == 2,
		      "k65b rproc virtio packs sparse non-NULL queue names sequentially");
		CHECK(xring_k65b_map_virtqueues(vqs, 4U, 2, qidx, &created) == -ENOMEM &&
		      created == 0U && qidx[0] == -1 && qidx[1] == -1 && qidx[2] == -1,
		      "k65b rproc virtio cleans up already-created vqs on allocation error");
		CHECK(xring_k65b_map_virtqueues(NULL, 0U, -1, qidx, &created) == 0 && created == 0U,
		      "k65b rproc virtio handles nvqs==0");
		CHECK(xring_k65b_map_virtqueues(NULL, 2U, -1, qidx, &created) == -EINVAL,
		      "k65b rproc virtio rejects NULL info when nvqs>0");
	}

	/* 7. Camera DT gpio-req-tab-idx validator (no false-success return 0) */
	{
		const u32 good[3] = { 0U, 2U, 3U };
		const u32 bad[3] = { 0U, 4U, 1U };

		CHECK(xring_k65b_validate_gpio_req_indices(good, 3U, 4U) == 0,
		      "k65b cam gpio-req-tab-idx accepts valid indices < array_size");
		CHECK(xring_k65b_validate_gpio_req_indices(bad, 3U, 4U) == -EINVAL,
		      "k65b cam gpio-req-tab-idx returns -EINVAL (not 0) on idx >= array_size");
		CHECK(xring_k65b_validate_gpio_req_indices(NULL, 1U, 4U) == -EINVAL &&
		      xring_k65b_validate_gpio_req_indices(NULL, 0U, 0U) == 0,
		      "k65b cam gpio-req-tab-idx handles NULL and empty tables");
	}

	/* 8. OS4 o2s distinct_hwid string list matching (xrcam_sensor0/2 CCI swap fix) */
	{
		const char *const o2s_hwids[3] = { "1.1.2", "1.2.0", "1.9.0" };

		CHECK(xring_k65b_distinct_hwid_match("1.1.2", o2s_hwids, 3U) &&
		      xring_k65b_distinct_hwid_match("1.2.0", o2s_hwids, 3U) &&
		      xring_k65b_distinct_hwid_match("1.9.0", o2s_hwids, 3U),
		      "k65b cam distinct_hwid selects cci_1 for OS4 o2s matching hw_version strings");
		CHECK(!xring_k65b_distinct_hwid_match("2.0.0", o2s_hwids, 3U) &&
		      !xring_k65b_distinct_hwid_match("1.1.20", o2s_hwids, 3U) &&
		      !xring_k65b_distinct_hwid_match(NULL, o2s_hwids, 3U) &&
		      !xring_k65b_distinct_hwid_match("1.2.0", NULL, 3U) &&
		      !xring_k65b_distinct_hwid_match("1.2.0", o2s_hwids, 0U),
		      "k65b cam distinct_hwid keeps cci_0 on non-matching/NULL/empty inputs");
	}

	/* 9. rproc_get_shm_region 64-bit mul overflow & non-positive vring_len guard */
	{
		u64 out_len = 0U;

		CHECK(xring_k65b_rproc_shm_bounds(256, 512ULL, 0x41000ULL, 0x1000ULL, &out_len) &&
		      out_len == 262144ULL,
		      "k65b rproc shm accepts valid 256*512*2=256KiB region");
		/* 0x00400000 * 512 * 2 == 0x100000000 wrapped to 0 in buggy 32-bit int math! */
		CHECK(!xring_k65b_rproc_shm_bounds(0x00400000, 512ULL, 0x2000ULL, 0x1000ULL, &out_len) &&
		      out_len == 0U,
		      "k65b rproc shm rejects 0x400000 32-bit int wraparound against small carveout");
		CHECK(!xring_k65b_rproc_shm_bounds(0, 512ULL, 0x10000ULL, 0x1000ULL, &out_len) &&
		      !xring_k65b_rproc_shm_bounds(-1, 512ULL, 0x10000ULL, 0x1000ULL, &out_len) &&
		      !xring_k65b_rproc_shm_bounds(16, 512ULL, 0x800ULL, 0x1000ULL, &out_len),
		      "k65b rproc shm rejects zero/negative vring_len and mem_len < rsc_size underflow");
	}

	/* 10. connfem pread offset floor & thermal cdev signed count validation */
	{
		size_t eff_off = 0U, eff_len = 0U;
		u32 cnt = 0U;

		CHECK(xring_k65b_connfem_read_offset(-1, 64U, 256U, 32U, &eff_off, &eff_len) == -EINVAL,
		      "k65b connfem read rejects negative pread offset");
		CHECK(xring_k65b_connfem_read_offset(8, 64U, 256U, 32U, &eff_off, &eff_len) == 0 &&
		      eff_off == 64U && eff_len == 32U,
		      "k65b connfem read clamps 0<off<sizeof(ops) to prevent kernel fn ptr leak");
		CHECK(xring_k65b_connfem_read_offset(240, 64U, 256U, 64U, &eff_off, &eff_len) == 0 &&
		      eff_off == 240U && eff_len == 16U,
		      "k65b connfem read clamps tail length at total_size");
		CHECK(xring_k65b_positive_count_to_u32(-EINVAL, &cnt) == -EINVAL &&
		      xring_k65b_positive_count_to_u32(0, &cnt) == -EINVAL &&
		      xring_k65b_positive_count_to_u32(12, &cnt) == 0 && cnt == 12U,
		      "k65b gpu cdev rejects negative/zero DT or OPP counts before kcalloc");
	}
}

struct b2_gps_tsan_ctx {
	pthread_mutex_t mtx;
	struct xring_b2_gps_ring ring;
	int pushed;
	int popped;
	int failed;
};

static void *b2_gps_producer(void *arg)
{
	struct b2_gps_tsan_ctx *c = (struct b2_gps_tsan_ctx *)arg;
	u8 msg[12];
	int i;

	for (i = 0; i < 400; i++) {
		memset(msg, (u8)(i & 0xFF), sizeof(msg));
		pthread_mutex_lock(&c->mtx);
		if (xring_b2_gps_ring_push(&c->ring, (u32)i, msg, (u32)sizeof(msg)) == (int)sizeof(msg))
			c->pushed++;
		else
			c->failed++;
		pthread_mutex_unlock(&c->mtx);
	}
	return NULL;
}

static void *b2_gps_consumer(void *arg)
{
	struct b2_gps_tsan_ctx *c = (struct b2_gps_tsan_ctx *)arg;
	u8 out[16];
	int i, rc;

	for (i = 0; i < 400; i++) {
		pthread_mutex_lock(&c->mtx);
		rc = xring_b2_gps_ring_pop(&c->ring, out, sizeof(out), false);
		if (rc > 0)
			c->popped++;
		else if (rc < 0)
			c->failed++;
		if ((i % 97) == 0)
			memset(&c->ring, 0, sizeof(c->ring)); /* mirrors locked gps2scp_close */
		pthread_mutex_unlock(&c->mtx);
	}
	return NULL;
}

static void test_k65b_b2_modem_periph_soc_cores(void)
{
	/* 1. OS4 36B struct shub_conn_to_ap_msg layout & gps2scp ring/write/module guards */
	{
		struct xring_b2_gps_ring ring;
		u8 big[128];
		u8 out[64];
		u8 canary_buf[16];
		u32 copy_sz = 0U;

		CHECK(sizeof(struct xring_os4_shub_conn_to_ap_msg) == XR_K65B_B2_SHUB_MSG_OS4_BYTES &&
		      offsetof(struct xring_os4_shub_conn_to_ap_msg, len) == 0x20U &&
		      offsetof(struct xring_os4_shub_conn_to_ap_msg, module) == XR_K65B_B2_SHUB_OS4_MOD_OFF &&
		      offsetof(struct xring_os4_shub_conn_to_ap_msg, request_cmd) == XR_K65B_B2_SHUB_OS4_CMD_OFF,
		      "k65b-b2 OS4 36B shub_conn_to_ap_msg layout matches gps_scp.ko disasm offsets");

		CHECK(xring_b2_gps_validate_module(0U, 0U) == 0 &&
		      xring_b2_gps_validate_module(2U, 0U) == -ENOENT &&
		      xring_b2_gps_validate_module(4U, 0U) == -ERANGE &&
		      xring_b2_gps_validate_module(0xFFFFFFFFU, 0U) == -ERANGE,
		      "k65b-b2 gps2scp rejects out-of-range SHUB module index");

		memset(&ring, 0, sizeof(ring));
		memset(big, 0x5A, sizeof(big));
		CHECK(xring_b2_gps_ring_push(NULL, 1U, big, 12U) == -EINVAL &&
		      xring_b2_gps_ring_push(&ring, 1U, NULL, 12U) == -EINVAL,
		      "k65b-b2 gps2scp push rejects NULL ring/buf");
		CHECK(xring_b2_gps_ring_push(&ring, 1U, big, (u32)sizeof(big)) == 63 &&
		      ring.slots[0].size == 63,
		      "k65b-b2 gps2scp push clamps oversize payload AND stores clamped size");
		CHECK(xring_b2_gps_ring_pop(&ring, out, 0U, false) == 0 &&
		      ring.msg_read == 0,
		      "k65b-b2 gps2scp zero-len read is non-destructive");
		CHECK(xring_b2_gps_ring_pop(&ring, out, 16U, true) == -EFAULT &&
		      ring.msg_read == 0,
		      "k65b-b2 gps2scp faulted read returns -EFAULT without dropping slot");

		memset(canary_buf, 0xCC, sizeof(canary_buf));
		CHECK(xring_b2_gps_ring_pop(&ring, canary_buf, 8U, false) == 8 &&
		      canary_buf[0] == 0x5A && canary_buf[7] == 0x5A && canary_buf[8] == 0xCC &&
		      ring.msg_read == 1,
		      "k65b-b2 gps2scp short read returns actual clamped byte count with no overflow");
		CHECK(xring_b2_gps_ring_pop(&ring, out, sizeof(out), false) == 0,
		      "k65b-b2 gps2scp empty ring read returns 0");

		CHECK(xring_b2_gps_write_validate(0U, &copy_sz) == -EINVAL &&
		      xring_b2_gps_write_validate(4U, &copy_sz) == -EINVAL &&
		      xring_b2_gps_write_validate(5U, &copy_sz) == 0 && copy_sz == 5U &&
		      xring_b2_gps_write_validate(4096U, &copy_sz) == 0 && copy_sz == XR_K65B_B2_GPS2SCP_BUF_SIZE,
		      "k65b-b2 gps2scp write rejects count<5 and clamps >=1024");
	}

	/* 1b. Concurrent locked gps2scp ring push/pop/close stress (verified under TSan) */
	{
		struct b2_gps_tsan_ctx ctx;
		pthread_t tp, tc;

		memset(&ctx, 0, sizeof(ctx));
		pthread_mutex_init(&ctx.mtx, NULL);
		pthread_create(&tp, NULL, b2_gps_producer, &ctx);
		pthread_create(&tc, NULL, b2_gps_consumer, &ctx);
		pthread_join(tp, NULL);
		pthread_join(tc, NULL);
		pthread_mutex_destroy(&ctx.mtx);
		CHECK(ctx.pushed == 400 && ctx.failed == 0,
		      "k65b-b2 gps2scp concurrent push/pop/close under ring_buf_mtx is race-free");
	}

	/* 2. uwb_sr200 copy_from_queue user buffer limit & non-mutating -EFAULT */
	{
		size_t plen = 0U, olen = 0U;
		bool drop = false, consumed = false;

		/* Valid UCI packet: 4B hdr + 1B dir + 10B payload => rx_count=15, out_len=14 */
		CHECK(xring_b2_sr200_plan_dequeue(15, 4, 1, 0U, 64U, 4096U, false,
						  &plen, &olen, &drop, &consumed) == 14 &&
		      plen == 10U && olen == 14U && !drop && consumed,
		      "k65b-b2 sr200 normal UCI packet strips 1B direction byte");
		/* Undersized user buffer on first packet returns -EMSGSIZE without overflow */
		CHECK(xring_b2_sr200_plan_dequeue(15, 4, 1, 0U, 8U, 4096U, false,
						  &plen, &olen, &drop, &consumed) == -EMSGSIZE &&
		      !consumed && !drop,
		      "k65b-b2 sr200 rejects first packet exceeding user count with -EMSGSIZE");
		/* Second packet that does not fit returns 0 (stops batch cleanly) */
		CHECK(xring_b2_sr200_plan_dequeue(15, 4, 1, 14U, 20U, 4096U, false,
						  &plen, &olen, &drop, &consumed) == 0 &&
		      !consumed && !drop,
		      "k65b-b2 sr200 stops batch when next packet exceeds remaining user buffer");
		/* copy_to_user fault preserves packet unconsumed */
		CHECK(xring_b2_sr200_plan_dequeue(15, 4, 1, 0U, 64U, 4096U, true,
						  &plen, &olen, &drop, &consumed) == -EFAULT &&
		      !consumed,
		      "k65b-b2 sr200 payload -EFAULT leaves node unconsumed without mutating rx_count");
		/* Corrupt short packet < hdr_len dropped safely (no signed underflow) */
		CHECK(xring_b2_sr200_plan_dequeue(2, 4, 1, 0U, 64U, 4096U, false,
						  &plen, &olen, &drop, &consumed) == 0 &&
		      drop && !consumed,
		      "k65b-b2 sr200 drops corrupt node with rx_count < hdr_len");
		/* Zero-length user read */
		CHECK(xring_b2_sr200_plan_dequeue(15, 4, 1, 0U, 0U, 4096U, false,
						  &plen, &olen, &drop, &consumed) == 0 &&
		      !consumed,
		      "k65b-b2 sr200 zero-length read returns 0");
	}

	/* 3. nfc-mi O_NONBLOCK read clamp & print_rw_buffer DL cap */
	{
		CHECK(xring_b2_nfc_clamp_read(0U) == 0U &&
		      xring_b2_nfc_clamp_read(128U) == 128U &&
		      xring_b2_nfc_clamp_read(288U) == 288U &&
		      xring_b2_nfc_clamp_read(4096U) == XR_K65B_B2_NFC_MAX_NCI_BUF,
		      "k65b-b2 nfc-mi clamps O_NONBLOCK read to MAX_NCI_BUFFER_SIZE");
		CHECK(xring_b2_nfc_clamp_log_len(64U) == 64U &&
		      xring_b2_nfc_clamp_log_len(2048U) == XR_K65B_B2_NFC_MAX_DL_BUF,
		      "k65b-b2 nfc-mi clamps print_rw_buffer to MAX_DL_BUFFER_SIZE");
	}

	/* 4. xiaomi_touch_dijun nl_data_ready netlink bounds */
	{
		u8 pkt[160];
		char out[XR_K65B_B2_TOUCH_NL_STR_CAP];
		size_t copied = 0U;

		memset(pkt, 'T', sizeof(pkt));
		CHECK(xring_b2_touch_nl_copy(pkt, 12U, 16U, out, sizeof(out), &copied) == -EINVAL &&
		      xring_b2_touch_nl_copy(pkt, 32U, 8U, out, sizeof(out), &copied) == -EINVAL &&
		      xring_b2_touch_nl_copy(pkt, 32U, 64U, out, sizeof(out), &copied) == -EINVAL,
		      "k65b-b2 xiaomi_touch rejects truncated skb and invalid nlmsg_len");
		CHECK(xring_b2_touch_nl_copy(pkt, 20U, 20U, out, sizeof(out), &copied) == 0 &&
		      copied == 4U && out[3] == 'T' && out[4] == '\0',
		      "k65b-b2 xiaomi_touch copies exact 4B short netlink payload without slab OOB");
		CHECK(xring_b2_touch_nl_copy(pkt, 160U, 160U, out, sizeof(out), &copied) == 0 &&
		      copied == 99U && out[99] == '\0',
		      "k65b-b2 xiaomi_touch clamps oversize netlink payload to sizeof(str)-1");
	}

	/* 5. wwan_gpio_pwrctl para_set & mtk_pcie_wwan dltput/sock_release */
	{
		const u8 ok_cmd[2] = { 1U, 0U };
		const u8 panic_cmd[2] = { 17U, 1U };
		s32 refs = 2;

		CHECK(xring_b2_modem_para_validate(NULL, 2U) == -EINVAL &&
		      xring_b2_modem_para_validate(ok_cmd, 0U) == -EINVAL &&
		      xring_b2_modem_para_validate(ok_cmd, 1U) == -EINVAL &&
		      xring_b2_modem_para_validate(ok_cmd, 101U) == -EINVAL,
		      "k65b-b2 wwan_gpio_pwrctl rejects count<2 or count>100");
		CHECK(xring_b2_modem_para_validate(panic_cmd, 2U) == -EPERM &&
		      xring_b2_modem_para_validate(ok_cmd, 2U) == 0,
		      "k65b-b2 wwan_gpio_pwrctl blocks deliberate para[0]==17 NULL-deref panic");
		CHECK(xring_b2_dltput_mbps(1000000ULL, 0) == 0ULL &&
		      xring_b2_dltput_mbps(1000000ULL, -5) == 0ULL &&
		      xring_b2_dltput_mbps(1000000ULL, 8) == 1000ULL,
		      "k65b-b2 mtk_pcie_wwan guards elapsed_ms<=0 divide-by-zero");
		CHECK(xring_b2_sock_release_plan(true, &refs) == 0 && refs == 1 &&
		      xring_b2_sock_release_plan(true, &refs) == 1 && refs == 0,
		      "k65b-b2 mtk_pcie_wwan releases full socket refcount cleanly");
		refs = 2;
		CHECK(xring_b2_sock_release_plan(false, &refs) == 0 && refs == 1 &&
		      xring_b2_sock_release_plan(false, &refs) == -EAGAIN && refs == 1,
		      "k65b-b2 mtk_pcie_wwan decrements non-full sock iff refs>1 without calling unexported sock_gen_put");
	}

	/* 6. pcie_xring port bounds & of_property_read_string polarity */
	{
		CHECK(!xring_b2_pcie_port_valid(-1) &&
		      !xring_b2_pcie_port_valid(INT32_MIN) &&
		      xring_b2_pcie_port_valid(0) &&
		      xring_b2_pcie_port_valid(1) &&
		      !xring_b2_pcie_port_valid(2),
		      "k65b-b2 pcie_xring validates signed port range [0, XRING_PCIE_MAX_PORT)");
		CHECK(xring_b2_pcie_ep_name_match(0, "modem", "modem") &&
		      !xring_b2_pcie_ep_name_match(-EINVAL, "modem", "modem") &&
		      !xring_b2_pcie_ep_name_match(0, NULL, "modem") &&
		      !xring_b2_pcie_ep_name_match(0, "wifi", "modem"),
		      "k65b-b2 pcie_xring checks of_property_read_string()==0 polarity");
	}

	/* 7. xr_hwspinlock DT overflow validator */
	{
		const u32 good_ips[2] = { 16U, 16U };
		const u32 ovf_ips[2] = { 40U, 40U };
		const u32 zero_ips[1] = { 0U };
		u32 total = 0U;
		size_t alloc_sz = 0U;

		CHECK(xring_b2_hwlock_validate_dt(2U, good_ips, 64U, 32U, &total, &alloc_sz) == 0 &&
		      total == 32U && alloc_sz == 64U + 32U * 32U,
		      "k65b-b2 xr_hwspinlock accepts valid multi-IP DT bank");
		CHECK(xring_b2_hwlock_validate_dt(0U, good_ips, 64U, 32U, &total, &alloc_sz) == -EINVAL &&
		      xring_b2_hwlock_validate_dt(65U, good_ips, 64U, 32U, &total, &alloc_sz) == -EINVAL &&
		      xring_b2_hwlock_validate_dt(2U, ovf_ips, 64U, 32U, &total, &alloc_sz) == -EINVAL &&
		      xring_b2_hwlock_validate_dt(1U, zero_ips, 64U, 32U, &total, &alloc_sz) == -EINVAL &&
		      xring_b2_hwlock_validate_dt(2U, good_ips, 64U, SIZE_MAX / 4U, &total, &alloc_sz) == -EOVERFLOW,
		      "k65b-b2 xr_hwspinlock rejects zero/excess/overflowing DT hwlock counts");
	}

	/* 8. walt_thermal partial sysctl write, peri_dvs NUL-termination & connfem SKU pread */
	{
		u32 temps[2] = { 95000U, 90000U };
		const s32 one_ok[1] = { 98000 };
		const s32 one_bad[1] = { 500 };
		char dvs_buf[10];
		size_t eoff = 0U, elen = 0U;

		CHECK(xring_b2_walt_temp_update(temps, one_ok, 1U) == 0 &&
		      temps[0] == 98000U && temps[1] == 90000U,
		      "k65b-b2 walt_thermal preserves second element on 1-value write (no uninit stack)");
		CHECK(xring_b2_walt_temp_update(temps, one_bad, 1U) == -EINVAL &&
		      temps[0] == 98000U && temps[1] == 90000U,
		      "k65b-b2 walt_thermal rejects temp < 1000mC without partial update");
		CHECK(xring_b2_peri_dvs_copy_str("123456789", 9U, dvs_buf) == 9 &&
		      dvs_buf[9] == '\0' && strcmp(dvs_buf, "123456789") == 0 &&
		      xring_b2_peri_dvs_copy_str("1234567890", 10U, dvs_buf) == -ENOMEM,
		      "k65b-b2 peri_dvs_summary_write enforces sizeof(inputstr)-1 NUL terminator");

		CHECK(xring_b2_connfem_sku_pread_plan(-1, 16U, &eoff, &elen) == -EINVAL &&
		      xring_b2_connfem_sku_pread_plan(-8, 16U, &eoff, &elen) == -EINVAL,
		      "k65b-b1/tail connfem SKU pread rejects negative offsets -1 and -8");
		CHECK(xring_b2_connfem_sku_pread_plan(0, 16U, &eoff, &elen) == 0 && eoff == 56U && elen == 16U &&
		      xring_b2_connfem_sku_pread_plan(8, 16U, &eoff, &elen) == 0 && eoff == 56U && elen == 16U &&
		      xring_b2_connfem_sku_pread_plan(24, 16U, &eoff, &elen) == 0 && eoff == 56U && elen == 16U &&
		      xring_b2_connfem_sku_pread_plan(55, 16U, &eoff, &elen) == 0 && eoff == 56U && elen == 16U &&
		      xring_b2_connfem_sku_pread_plan(21352, 16U, &eoff, &elen) == 0 && elen == 0U,
		      "k65b-b1/tail connfem SKU pread clamps offsets 0/8/24/55 to 56 and EOF at 21352");
	}

	/* 9. Adversarial review additions: xr_nv cross-page bio order */
	{
		u32 oip = 0U, ord = 0U;

		CHECK(xring_b2_nv_bio_order(4032, 128U, 12U, 4096U, 10U, &oip, &ord) == 0 &&
		      oip == 4032U && ord == 1U,
		      "k65b-b2 xr_nv cross-page offset=4032 len=128 allocates order=1 (8192B >= 4160B)");
		CHECK(xring_b2_nv_bio_order(128, 4096U, 12U, 4096U, 10U, &oip, &ord) == 0 &&
		      oip == 128U && ord == 1U,
		      "k65b-b2 xr_nv unaligned 4K read at offset=128 allocates order=1");
		CHECK(xring_b2_nv_bio_order(3968, 128U, 12U, 4096U, 10U, &oip, &ord) == 0 &&
		      oip == 3968U && ord == 0U,
		      "k65b-b2 xr_nv page-fitting offset=3968 len=128 stays order=0");
		CHECK(xring_b2_nv_bio_order(-1, 128U, 12U, 4096U, 10U, &oip, &ord) == -EINVAL &&
		      xring_b2_nv_bio_order(0, 0U, 12U, 4096U, 10U, &oip, &ord) == -EINVAL &&
		      xring_b2_nv_bio_order(64, SIZE_MAX - 16U, 12U, 4096U, 10U, &oip, &ord) == -EINVAL &&
		      xring_b2_nv_bio_order(0, 128U, 8U, 4096U, 10U, &oip, &ord) == -EINVAL &&
		      xring_b2_nv_bio_order(0, 16U * 1024U * 1024U, 12U, 4096U, 10U, &oip, &ord) == -EINVAL,
		      "k65b-b2 xr_nv rejects negative offset, zero len, overflow, bad blkbits, >max_order");
	}

	/* 10. Adversarial review additions: xiaomi_touch mmap physical range bounds */
	{
		u64 pfn = 0ULL;

		CHECK(xring_b2_touch_mmap_validate(0x80000000ULL, 0ULL, 4096ULL, 45ULL * 4096ULL, 12U, &pfn) == 0 &&
		      pfn == 0x80000ULL,
		      "k65b-b2 xiaomi_touch mmap allows valid in-bounds offset 0");
		CHECK(xring_b2_touch_mmap_validate(0x80000000ULL, 44ULL, 4096ULL, 45ULL * 4096ULL, 12U, &pfn) == 0 &&
		      pfn == 0x8002CULL,
		      "k65b-b2 xiaomi_touch mmap allows exact final page");
		CHECK(xring_b2_touch_mmap_validate(0x80000000ULL, 45ULL, 4096ULL, 45ULL * 4096ULL, 12U, &pfn) == -EINVAL &&
		      xring_b2_touch_mmap_validate(0x80000000ULL, 1ULL, 45ULL * 4096ULL, 45ULL * 4096ULL, 12U, &pfn) == -EINVAL &&
		      xring_b2_touch_mmap_validate(0x80000000ULL, (UINT64_MAX >> 12) + 1ULL, 4096ULL, 45ULL * 4096ULL, 12U, &pfn) == -EINVAL &&
		      xring_b2_touch_mmap_validate(0x80000000ULL, 0ULL, 0ULL, 4096ULL, 12U, &pfn) == -EINVAL &&
		      xring_b2_touch_mmap_validate(UINT64_MAX - 2048ULL, 1ULL, 4096ULL, 8192ULL, 12U, &pfn) == -EINVAL,
		      "k65b-b2 xiaomi_touch mmap blocks OOB size, OOB pgoff, shift overflow, and phys wrap");
	}

	/* 11. Adversarial review additions: walt_thermal sub-zero signed cmp & avs SMC bounds */
	{
		CHECK(xring_b2_walt_temp_classify(-5000, 95000U, 90000U) == -1 &&
		      xring_b2_walt_temp_classify(-40000, 95000U, 90000U) == -1,
		      "k65b-b2 walt_thermal sub-zero temperature clears flag instead of unsigned-wrap trip");
		CHECK(xring_b2_walt_temp_classify(92000, 95000U, 90000U) == 0 &&
		      xring_b2_walt_temp_classify(95000, 95000U, 90000U) == 1 &&
		      xring_b2_walt_temp_classify(90000, 95000U, 90000U) == -1,
		      "k65b-b2 walt_thermal hysteresis band classifies hold/trip/clear accurately");
		CHECK(xring_b2_avs_size_valid(0U, 116U) == -EINVAL &&
		      xring_b2_avs_size_valid(4U, 116U) == -EINVAL &&
		      xring_b2_avs_size_valid(7U, 116U) == -EINVAL &&
		      xring_b2_avs_size_valid(8U, 116U) == 0 &&
		      xring_b2_avs_size_valid(116U, 116U) == 0 &&
		      xring_b2_avs_size_valid(117U, 116U) == -EINVAL,
		      "k65b-b2 xring_avs rejects SMC size <8 (underflow) and >116 (stack OOB)");
	}

	/* 12. Adversarial review additions: ir_spi resize state machine (no UAF/leak) */
	{
		u32 nl = 0U, nc = 0U;
		const u32 maxb = 4U * 1024U * 1024U;

		CHECK(xring_b2_ir_spi_resize_plan(100U, 150000U, 200000U, maxb, true, &nl, &nc) == 0 &&
		      nl == 200000U && nc == 200000U,
		      "k65b-b2 ir_spi krealloc growth updates both len and cap");
		CHECK(xring_b2_ir_spi_resize_plan(100U, 150000U, 200000U, maxb, false, &nl, &nc) == -ENOMEM &&
		      nl == 100U && nc == 150000U,
		      "k65b-b2 ir_spi preserves len/cap on krealloc OOM without freeing old buffer");
		CHECK(xring_b2_ir_spi_resize_plan(100U, 150000U, 0U, maxb, true, &nl, &nc) == 0 &&
		      nl == 0U && nc == 0U,
		      "k65b-b2 ir_spi resets len and cap on p==0 free");
		CHECK(xring_b2_ir_spi_resize_plan(0U, 150000U, 64000U, maxb, false, &nl, &nc) == 0 &&
		      nl == 64000U && nc == 150000U,
		      "k65b-b2 ir_spi reuses preallocated probe buffer when new_len <= cap");
		CHECK(xring_b2_ir_spi_resize_plan(0U, 150000U, maxb + 1U, maxb, true, &nl, &nc) == -EINVAL,
		      "k65b-b2 ir_spi rejects oversized ioctl buffer length > 4 MiB");
	}
}

static void test_k65b_b3a_touch_power_soc_cores(void)
{
	/* 1. dump_display saturating append (no unsigned size underflow) */
	{
		char buf[12];
		size_t pos = 0U;

		memset(buf, 0x5A, sizeof(buf));
		CHECK(xring_b3a_dump_append(buf, sizeof(buf), &pos, "BOOT:", 5U) == 5U &&
		      pos == 5U && strcmp(buf, "BOOT:") == 0,
		      "k65b-b3a dump_display appends first segment with cursor advance");
		CHECK(xring_b3a_dump_append(buf, sizeof(buf), &pos, "1234567890", 10U) == 6U &&
		      pos == 11U && strcmp(buf, "BOOT:123456") == 0,
		      "k65b-b3a dump_display clamps append to cap-1 without underflow");
		CHECK(xring_b3a_dump_append(buf, sizeof(buf), &pos, "X", 1U) == 0U &&
		      pos == 11U && buf[11] == '\0',
		      "k65b-b3a dump_display full buffer returns 0 safely");
		CHECK(xring_b3a_dump_append(buf, 0U, &pos, "X", 1U) == 0U,
		      "k65b-b3a dump_display cap=0 rejected");
		CHECK(xring_b3a_dump_append(NULL, 8U, &pos, "X", 1U) == 0U,
		      "k65b-b3a dump_display NULL buf rejected");
	}

	/* 2. dmd_core client registry: slot-0 hole duplicate scan, buff_size < 2, exit guard */
	{
		struct xring_b3a_dmd_reg reg;
		u32 s0 = 99U, t0 = 0U, s1 = 99U, t1 = 0U, s2 = 99U, t2 = 0U;
		size_t avail = 0U;

		memset(&reg, 0, sizeof(reg));
		CHECK(xring_b3a_dmd_register(&reg, NULL, 64U, &s0, &t0) == -EINVAL,
		      "k65b-b3a dmd rejects NULL client name");
		CHECK(xring_b3a_dmd_register(&reg, "", 64U, &s0, &t0) == -EINVAL,
		      "k65b-b3a dmd rejects empty client name");
		CHECK(xring_b3a_dmd_register(&reg, "noc", 1U, &s0, &t0) == -EINVAL,
		      "k65b-b3a dmd rejects buff_size < 2 (prevents avail underflow)");
		CHECK(xring_b3a_dmd_register(&reg, "noc", 64U, &s0, &t0) == 0 && s0 == 0U,
		      "k65b-b3a dmd registers first client in slot 0");
		CHECK(xring_b3a_dmd_register(&reg, "lpctrl", 32U, &s1, &t1) == 0 && s1 == 1U,
		      "k65b-b3a dmd registers second client in slot 1");
		CHECK(xring_b3a_dmd_unregister(&reg, s0, t0 + 1U) == -ENOENT,
		      "k65b-b3a dmd unregister rejects mismatched client pointer/token");
		CHECK(xring_b3a_dmd_unregister(&reg, s0, t0) == 0,
		      "k65b-b3a dmd frees slot 0 creating hole before slot 1");
		CHECK(xring_b3a_dmd_register(&reg, "lpctrl", 32U, &s2, &t2) == -EEXIST,
		      "k65b-b3a dmd detects duplicate in slot 1 despite free slot 0");
		CHECK(xring_b3a_dmd_register(&reg, "wdt", 16U, &s2, &t2) == 0 && s2 == 0U,
		      "k65b-b3a dmd reuses free slot 0 for unique client");
		CHECK(xring_b3a_dmd_record_len(&reg, s2, -1, &avail) == -E2BIG && avail == 15U,
		      "k65b-b3a dmd rejects negative formatted record length");
		CHECK(xring_b3a_dmd_record_len(&reg, s2, 16, &avail) == -E2BIG,
		      "k65b-b3a dmd rejects formatted length >= buff_size");
		CHECK(xring_b3a_dmd_record_len(&reg, s2, 15, &avail) == 0,
		      "k65b-b3a dmd accepts formatted length == buff_size - 1");
		reg.exiting = true;
		CHECK(xring_b3a_dmd_register(&reg, "new", 16U, &s0, &t0) == -EINVAL,
		      "k65b-b3a dmd blocks register while g_dmd_exiting is set");
		CHECK(xring_b3a_dmd_record_len(&reg, s2, 4, &avail) == -EINVAL,
		      "k65b-b3a dmd blocks record while g_dmd_exiting is set");
	}

	/* 3. xm_power safe division & overflow guard */
	{
		CHECK(xring_b3a_xm_power_safe_rate(1000U, 0U, 100U) == 0U,
		      "k65b-b3a xm_power delta_time=0 returns 0 without trap");
		CHECK(xring_b3a_xm_power_safe_rate(1000U, 50U, 0U) == 0U,
		      "k65b-b3a xm_power scale=0 returns 0 without trap");
		CHECK(xring_b3a_xm_power_safe_rate(250U, 1000U, 100U) == 25U,
		      "k65b-b3a xm_power computes exact integer percent rate");
		CHECK(xring_b3a_xm_power_safe_rate(UINT64_MAX - 10U, 1000U, 100U) > 0U,
		      "k65b-b3a xm_power avoids u64 multiplication overflow");
	}

	/* 4. xring_ocm lock-balance model across all error exits */
	{
		int depth = 0;

		CHECK(xring_b3a_ocm_free_locked(false, false, &depth) == -ENODEV && depth == 0,
		      "k65b-b3a xring_ocm unlocks boot_lock on !pool_ready");
		CHECK(xring_b3a_ocm_free_locked(true, false, &depth) == -ENOENT && depth == 0,
		      "k65b-b3a xring_ocm unlocks boot_lock on !id_found");
		CHECK(xring_b3a_ocm_free_locked(true, true, &depth) == 0 && depth == 0,
		      "k65b-b3a xring_ocm unlocks boot_lock on success");
	}

	/* 5. gic_routing & xrsp_driver PTR_ERR(NULL) errno normalization */
	{
		CHECK(xring_b3a_ptr_or_errno(true, false, 0, -ENOMEM) == -ENOMEM,
		      "k65b-b3a gic_routing NULL kobj returns -ENOMEM (not 0)");
		CHECK(xring_b3a_ptr_or_errno(true, false, 0, -ENODEV) == -ENODEV,
		      "k65b-b3a xrsp_driver NULL ffa dev returns -ENODEV (not 0)");
		CHECK(xring_b3a_ptr_or_errno(false, true, -EBUSY, -ENODEV) == -EBUSY,
		      "k65b-b3a ERR_PTR preserves negative errno");
		CHECK(xring_b3a_ptr_or_errno(false, false, 0, -ENOMEM) == 0,
		      "k65b-b3a valid pointer returns 0");
	}

	/* 6. synaptics_tcm2 PT85/PT86 rawdiff dispatch */
	{
		u32 sel = 123U;

		CHECK(xring_b3a_syna_select_rawdiff(XR_B3A_SYNA_TEST_PT85, true, false, &sel) == 0 &&
		      sel == XR_B3A_SYNA_TEST_PT85,
		      "k65b-b3a synaptics_tcm2 selects PT85 rawdiff");
		CHECK(xring_b3a_syna_select_rawdiff(XR_B3A_SYNA_TEST_PT86, false, true, &sel) == 0 &&
		      sel == XR_B3A_SYNA_TEST_PT86,
		      "k65b-b3a synaptics_tcm2 selects PT86 rawdiff");
		CHECK(xring_b3a_syna_select_rawdiff(99U, true, true, &sel) == -EINVAL && sel == 0U,
		      "k65b-b3a synaptics_tcm2 rejects unknown test_item without uninit rawdiff");
	}

	/* 7. fts_touch_spi printHex_data bounds */
	{
		size_t out_b = 0U;

		CHECK(xring_b3a_fts_hex_format_len(-1, 64U, &out_b) == -EINVAL,
		      "k65b-b3a fts printHex_data rejects negative count");
		CHECK(xring_b3a_fts_hex_format_len(22, 64U, &out_b) == -EOVERFLOW,
		      "k65b-b3a fts printHex_data rejects overflowing count (22*3 >= 64)");
		CHECK(xring_b3a_fts_hex_format_len(21, 64U, &out_b) == 0 && out_b == 63U,
		      "k65b-b3a fts printHex_data accepts max fitting count");
		CHECK(xring_b3a_fts_hex_format_len(0, 1U, &out_b) == 0 && out_b == 0U,
		      "k65b-b3a fts printHex_data accepts zero count with 1B NUL cap");
	}

	/* 8. Teardown ordering, RNDIS IDA, and 6.18 SPI DMA mapped helper */
	{
		const u8 good_td[] = {
			XR_B3A_TD_DEREGISTER_DEV,
			XR_B3A_TD_STOP_TIMER_OR_WORK,
			XR_B3A_TD_STOP_KTHREAD,
			XR_B3A_TD_PUT_TASK,
			XR_B3A_TD_DESTROY_RESOURCES,
		};
		const u8 bad_td[] = {
			XR_B3A_TD_DESTROY_RESOURCES,
			XR_B3A_TD_DEREGISTER_DEV,
		};

		CHECK(xring_b3a_teardown_order_valid(good_td, sizeof(good_td)),
		      "k65b-b3a teardown validates deregister->stop->put->destroy order");
		CHECK(!xring_b3a_teardown_order_valid(bad_td, sizeof(bad_td)),
		      "k65b-b3a teardown rejects destroy-before-deregister order");
		CHECK(xring_b3a_rndis_ida_valid(0) == 0 && xring_b3a_rndis_ida_valid(999) == 0 &&
		      xring_b3a_rndis_ida_valid(1000) == -ENOSPC && xring_b3a_rndis_ida_valid(-1) == -ENOSPC,
		      "k65b-b3a xring_usb_rndis enforces IDA range 0..999");
		CHECK(!xring_b3a_spi_xfer_dma_mapped(false, false) &&
		      xring_b3a_spi_xfer_dma_mapped(true, false) &&
		      xring_b3a_spi_xfer_dma_mapped(false, true),
		      "k65b-b3a xr_spi_mmio matches 6.18 tx_sg_mapped || rx_sg_mapped");
	}

	/* 9. baseline review: mitee-tui TUI_IO_ACK 4060B .bss overflow & font slice */
	{
		size_t cp = 0U;
		bool done = false;

		CHECK(xring_b3a_tui_ack_len_valid(XR_B3A_TUI_RSP_SIZE, XR_B3A_TUI_RSP_SIZE) == 0,
		      "k65b-b3a tui accepts TUI_IO_ACK len == sizeof(g_user_rsp)");
		CHECK(xring_b3a_tui_ack_len_valid(XR_B3A_TUI_RSP_SIZE + 1U, XR_B3A_TUI_RSP_SIZE) == -EINVAL,
		      "k65b-b3a tui rejects TUI_IO_ACK len == sizeof(g_user_rsp)+1");
		CHECK(xring_b3a_tui_ack_len_valid(4096U, XR_B3A_TUI_RSP_SIZE) == -EINVAL,
		      "k65b-b3a tui blocks legacy 4096B TUI_IO_ACK .bss overflow");
		CHECK(xring_b3a_tui_font_slice(-1, 65536U, 0U, 4096U, &cp, &done) == -EINVAL,
		      "k65b-b3a tui rejects negative signed shm_size (no u64 sign-extend)");
		CHECK(xring_b3a_tui_font_slice(70000, 65536U, 0U, 4096U, &cp, &done) == -EINVAL,
		      "k65b-b3a tui rejects font shm_size > allocated vmalloc size");
		CHECK(xring_b3a_tui_font_slice(4096, 65536U, 4096U, 128U, &cp, &done) == -EINVAL,
		      "k65b-b3a tui rejects offset >= font_size (no underflow)");
		CHECK(xring_b3a_tui_font_slice(4096, 65536U, 3000U, 4096U, &cp, &done) == 0 &&
		      cp == 1096U && done,
		      "k65b-b3a tui clamps tail font chunk safely without overflow");
		CHECK(xring_b3a_tui_font_slice(4096, 65536U, 0U, (size_t)-1, &cp, &done) == 0 &&
		      cp == 4096U && done,
		      "k65b-b3a tui handles SIZE_MAX req_size without offset+size wrap");
	}

	/* 10. baseline review: overflow-safe mmap page checks (tui_shm & xrp_mdr) */
	{
		CHECK(xring_b3a_mmap_pages_valid(0x80000000ULL, true, 65536U, 0U, 16U, 12U) == 0,
		      "k65b-b3a mmap accepts exact full-buffer mapping");
		CHECK(xring_b3a_mmap_pages_valid(0ULL, true, 65536U, 0U, 1U, 12U) == -EINVAL,
		      "k65b-b3a xrp_mdr mmap rejects zero log_addr");
		CHECK(xring_b3a_mmap_pages_valid(0x80000000ULL, true, 65536U, 0U, 0U, 12U) == -EINVAL,
		      "k65b-b3a mmap rejects zero-page mapping");
		CHECK(xring_b3a_mmap_pages_valid(0ULL, false, 65536U, UINT64_MAX - 2ULL, 4U, 12U) == -EINVAL,
		      "k65b-b3a tui_shm mmap rejects pgoff+vma_pages u64 wraparound");
		CHECK(xring_b3a_mmap_pages_valid(0ULL, false, 65536U, 12U, 5U, 12U) == -EINVAL,
		      "k65b-b3a tui_shm mmap rejects mapping past end");
	}

	/* 11. baseline review: refcount lifecycle (xrp_task queue_node & tui_shm fd/idr) */
	{
		struct xring_b3a_ref_node n;

		xring_b3a_ref_init(&n, true);
		CHECK(xring_b3a_ref_get(&n) && n.refcnt == 2U,
		      "k65b-b3a ref_node waiter/fd takes extra reference");
		CHECK(!xring_b3a_ref_unlink_once(&n) && !n.freed && n.refcnt == 1U,
		      "k65b-b3a concurrent unlink/free keeps node alive while waiter/fd holds ref");
		CHECK(!xring_b3a_ref_unlink_once(&n) && !n.freed && n.refcnt == 1U,
		      "k65b-b3a duplicate unlink/free is idempotent (no double-free)");
		CHECK(xring_b3a_ref_put(&n) && n.freed && n.refcnt == 0U,
		      "k65b-b3a final put frees node exactly once");
		CHECK(!xring_b3a_ref_get(&n),
		      "k65b-b3a ref_get refuses freed node");
	}

	/* 12. baseline review: fts_proc, ab_slot, hardwareinfo, hpc_rpmsg bounds */
	{
		size_t out_c = 99U;

		CHECK(xring_b3a_fts_proc_slice(-1, 100, 64U, 1024U, true, &out_c) == -EINVAL,
		      "k65b-b3a fts_proc rejects negative *pos");
		CHECK(xring_b3a_fts_proc_slice(10, 100, 8U, 1024U, true, &out_c) == 0 && out_c == 8U,
		      "k65b-b3a fts_proc clamps chunk to caller user_count");
		CHECK(xring_b3a_fts_proc_slice(10, 100, 64U, 1024U, false, &out_c) == 0 && out_c == 0U,
		      "k65b-b3a fts_proc returns 0 safely when driver_test_buff is NULL");
		CHECK(xring_b3a_ab_slot_validate_write(0U, 32U, 0U, 1U) == -EINVAL,
		      "k65b-b3a ab_slot rejects count == 0");
		CHECK(xring_b3a_ab_slot_validate_write(32U, 32U, 0U, 1U) == -EINVAL,
		      "k65b-b3a ab_slot rejects count == MAX_ARGS_LEN (missing NUL)");
		CHECK(xring_b3a_ab_slot_validate_write(3U, 32U, 99U, 1U) == -EINVAL,
		      "k65b-b3a ab_slot rejects slot > 1 (e.g. '099')");
		CHECK(xring_b3a_ab_slot_validate_write(3U, 32U, 1U, 0U) == 0,
		      "k65b-b3a ab_slot accepts valid slot/bootable pair");
		CHECK(xring_b3a_hwinfo_can_append(4094U, 1U, 4096U) == -ENOSPC,
		      "k65b-b3a hardwareinfo reserves newline+NUL inside 4096B PAGE_SIZE");
		CHECK(xring_b3a_hwinfo_can_append(4090U, 4U, 4096U) == 0,
		      "k65b-b3a hardwareinfo permits append fitting with newline+NUL");
		CHECK(xring_b3a_rpmsg_write_len_valid(0U) == -EINVAL &&
		      xring_b3a_rpmsg_write_len_valid(65537U) == -EINVAL &&
		      xring_b3a_rpmsg_write_len_valid(65536U) == 0,
		      "k65b-b3a hpc_rpmsg write enforces 1..65536B payload window");
	}

	/* 13. Independent review2: tcpc safe byte peek, fastbootlog underflow, mdr_read slice, trng fail-closed, tui bounds */
	{
		const u8 one[1] = { 0xABU };
		const u8 two[2] = { 0x34U, 0x12U };
		u32 s1 = 0U, s2 = 0U;
		size_t n1 = 0U, n2 = 0U, cp = 0U;
		bool done = false;
		u64 fb_bytes = 0ULL;

		CHECK(xring_b3a_tcpc_peek_log_val(NULL, 1) == 0U &&
		      xring_b3a_tcpc_peek_log_val(one, 0) == 0U &&
		      xring_b3a_tcpc_peek_log_val(one, 1) == 0x00ABU &&
		      xring_b3a_tcpc_peek_log_val(two, 2) == 0x1234U,
		      "k65b-b3a tcpc safe byte peek avoids 1B *(u16*) OOB read and UBSAN trap");
		CHECK(xring_b3a_fastbootlog_range_valid(0x3FFF0U, 0x10U, 0x40000U, 20U, &s1, &s2) == -EINVAL,
		      "k65b-b3a fastbootlog rejects start > total-hdr (prevents u32 underflow to 4GiB)");
		CHECK(xring_b3a_fastbootlog_range_valid(0x3FFE0U, 0x10U, 0x40000U, 20U, &s1, &s2) == 0 &&
		      s1 == 0x0CU && s2 == 0x10U,
		      "k65b-b3a fastbootlog computes wrapped ring segments accurately");
		CHECK(xring_b3a_fastbootlog_range_valid(0x10U, 0x50U, 0x40000U, 20U, &s1, &s2) == 0 &&
		      s1 == 0x40U && s2 == 0U,
		      "k65b-b3a fastbootlog computes linear segment accurately");
		CHECK(xring_b3a_fastbootlog_range_valid(0x20U, 0x20U, 0x40000U, 20U, &s1, &s2) == 0 &&
		      s1 == 0U && s2 == 0U,
		      "k65b-b3a fastbootlog treats start==end as empty");
		CHECK(xring_b3a_mdr_dump_slice(-1, 64U, 4096U, 2048U, &n1, &n2) == -EINVAL,
		      "k65b-b3a mdr_read rejects negative *ppos");
		CHECK(xring_b3a_mdr_dump_slice(0, 16U, 10485760U, 2097152U, &n1, &n2) == 0 &&
		      n1 == 16U && n2 == 0U,
		      "k65b-b3a mdr_read caps copy to tiny caller buffer instead of 12MiB overflow");
		CHECK(xring_b3a_mdr_dump_slice(4090, 16U, 4096U, 2048U, &n1, &n2) == 0 &&
		      n1 == 6U && n2 == 10U,
		      "k65b-b3a mdr_read splits read cleanly across reservedmem and logbuf boundary");
		CHECK(xring_b3a_mdr_dump_slice(6144, 64U, 4096U, 2048U, &n1, &n2) == 0 &&
		      n1 == 0U && n2 == 0U,
		      "k65b-b3a mdr_read returns EOF (0,0) at end of combined dump");
		CHECK(xring_b3a_tui_font_slice_bounded(4096, 8192U, 0U, 4096U, 256U, &cp, &done) == 0 &&
		      cp == 256U && !done,
		      "k65b-b3a tui font copy clamps to destination size_in and defers free");
		CHECK(xring_b3a_tui_font_slice_bounded(4096, 8192U, 3840U, 1024U, 256U, &cp, &done) == 0 &&
		      cp == 256U && done,
		      "k65b-b3a tui font final bounded chunk marks done cleanly");
		CHECK(xring_b3a_tui_display_buf_size(1440ULL, 3200ULL, &fb_bytes) == 0 &&
		      fb_bytes == 18432000ULL,
		      "k65b-b3a tui display accepts 1440x3200 RGBA size");
		CHECK(xring_b3a_tui_display_buf_size(0ULL, 3200ULL, &fb_bytes) == -EINVAL &&
		      xring_b3a_tui_display_buf_size(0x100000001ULL, 0x100000001ULL, &fb_bytes) == -EOVERFLOW &&
		      xring_b3a_tui_display_buf_size(0x4000000000000001ULL, 1ULL, &fb_bytes) == -EOVERFLOW,
		      "k65b-b3a tui display rejects zero and u64 overflow resolution");
		CHECK(xring_b3a_trng_validate_msg(false, 0, 0ULL, 1ULL, 2ULL, 3ULL, 4ULL) == -ENODEV,
		      "k65b-b3a xring_trng fails closed (-ENODEV) when CONFIG_XRING_RSP disabled");
		CHECK(xring_b3a_trng_validate_msg(true, -EAGAIN, 0ULL, 1ULL, 2ULL, 3ULL, 4ULL) == -EAGAIN,
		      "k65b-b3a xring_trng propagates FF-A transport error (-EAGAIN)");
		CHECK(xring_b3a_trng_validate_msg(true, 0, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL) == -EIO,
		      "k65b-b3a xring_trng rejects all-zero entropy block");
		CHECK(xring_b3a_trng_validate_msg(true, 0, 0ULL, 0x11ULL, 0ULL, 0ULL, 0ULL) == 0,
		      "k65b-b3a xring_trng accepts non-zero FF-A entropy response");
	}
}

static void test_k65b_b3b_mm_millet_net_mca_cores(void)
{
	/* 1. synaptics_tcm2 CRC-6 nibble table == bitwise ref over all 256 byte values */
	{
		u8 all_bytes[256];
		int mismatch = 0;
		for (int i = 0; i < 256; i++) {
			u8 b = (u8)i;
			all_bytes[i] = b;
			if (xring_b3b_syna_crc6(&b, 1) != xring_b3b_syna_crc6_bitwise(&b, 1))
				mismatch++;
		}
		CHECK(mismatch == 0, "k65b-b3b syna_tcm_crc6 matches bitwise ref for all 256 single bytes");
		CHECK(xring_b3b_syna_crc6(all_bytes, sizeof(all_bytes)) ==
		      xring_b3b_syna_crc6_bitwise(all_bytes, sizeof(all_bytes)),
		      "k65b-b3b syna_tcm_crc6 matches bitwise ref on 256-byte stream");
		CHECK(xring_b3b_syna_crc6(all_bytes, 0) == 0x3f &&
		      xring_b3b_syna_crc6(NULL, 4) == 0,
		      "k65b-b3b syna_tcm_crc6 handles empty and NULL buffers safely");
	}

	/* 2. miev write_kbuf bounds & kfifo_out_peek short-read guard */
	{
		CHECK(xring_b3b_miev_check_write_range(0, 1, XRING_B3B_MIEV_BUF_MAX) == 0 &&
		      xring_b3b_miev_check_write_range(1024, 1024, XRING_B3B_MIEV_BUF_MAX) == 0,
		      "k65b-b3b miev accepts in-range write_kbuf spans");
		CHECK(xring_b3b_miev_check_write_range(-1, 4, XRING_B3B_MIEV_BUF_MAX) == -EINVAL &&
		      xring_b3b_miev_check_write_range(0, 0, XRING_B3B_MIEV_BUF_MAX) == -EINVAL &&
		      xring_b3b_miev_check_write_range(0, -8, XRING_B3B_MIEV_BUF_MAX) == -EINVAL &&
		      xring_b3b_miev_check_write_range(2049, 1, XRING_B3B_MIEV_BUF_MAX) == -EINVAL &&
		      xring_b3b_miev_check_write_range(2040, 16, XRING_B3B_MIEV_BUF_MAX) == -EINVAL &&
		      xring_b3b_miev_check_write_range(INT_MAX, 1, XRING_B3B_MIEV_BUF_MAX) == -EINVAL,
		      "k65b-b3b miev rejects negative, zero, and overflowing write_kbuf spans");
		CHECK(xring_b3b_miev_check_peek_read(64, 64, XRING_B3B_MIEV_BUF_MAX) == 64 &&
		      xring_b3b_miev_check_peek_read(64, 128, XRING_B3B_MIEV_BUF_MAX) == 64 &&
		      xring_b3b_miev_check_peek_read(64, 0, XRING_B3B_MIEV_BUF_MAX) == 0,
		      "k65b-b3b miev peek read allows exact/larger and zero-size reads");
		CHECK(xring_b3b_miev_check_peek_read(64, 32, XRING_B3B_MIEV_BUF_MAX) == -EINVAL &&
		      xring_b3b_miev_check_peek_read(0, 64, XRING_B3B_MIEV_BUF_MAX) == -EIO &&
		      xring_b3b_miev_check_peek_read(-4, 64, XRING_B3B_MIEV_BUF_MAX) == -EIO &&
		      xring_b3b_miev_check_peek_read(4096, 8192, XRING_B3B_MIEV_BUF_MAX) == -EIO,
		      "k65b-b3b miev peek read rejects short user buffer and corrupt kfifo framing");
	}

	/* 3. millet recv_handler netlink length & cached owner validation */
	{
		CHECK(xring_b3b_millet_validate_nl(128, 128, 96, 1) == 0 &&
		      xring_b3b_millet_validate_nl(256, 128, 96, 6) == 0,
		      "k65b-b3b millet accepts valid netlink frame and owner");
		CHECK(xring_b3b_millet_validate_nl(64, 128, 96, 1) == -EINVAL &&
		      xring_b3b_millet_validate_nl(128, 64, 96, 1) == -EINVAL &&
		      xring_b3b_millet_validate_nl(120, 128, 96, 1) == -EINVAL,
		      "k65b-b3b millet rejects truncated skb or spoofed nlmsg_len");
		CHECK(xring_b3b_millet_validate_nl(128, 128, 96, 0) == -ERANGE &&
		      xring_b3b_millet_validate_nl(128, 128, 96, 7) == -ERANGE &&
		      xring_b3b_millet_validate_nl(128, 128, 96, 0xffffffffU) == -ERANGE,
		      "k65b-b3b millet rejects out-of-range owner preventing UBSAN brk #0x551e");
	}

	/* 4. minet_set_app nla_len & u32 array overflow validation */
	{
		CHECK(xring_b3b_minet_validate_set_app(8, 1, 3, 0) == 0 &&
		      xring_b3b_minet_validate_set_app(16, 1, 1, 2) == 0 &&
		      xring_b3b_minet_validate_set_app(12, 1, 2, 1) == 0,
		      "k65b-b3b minet accepts valid clear/add/del netlink payloads");
		CHECK(xring_b3b_minet_validate_set_app(0, 1, 1, 0) == -EINVAL &&
		      xring_b3b_minet_validate_set_app(7, 1, 3, 0) == -EINVAL &&
		      xring_b3b_minet_validate_set_app(16, 2, 1, 1) == -EINVAL &&
		      xring_b3b_minet_validate_set_app(16, 1, 1, 3) == -EINVAL &&
		      xring_b3b_minet_validate_set_app(16, 1, 2, 0x40000001U) == -EINVAL &&
		      xring_b3b_minet_validate_set_app(16, 1, 9, 0) == -EINVAL,
		      "k65b-b3b minet rejects short nla_len, bad type/opt, and forged cnt");
	}

	/* 5. miicmpfilter strict interface match & ICMP/inner IPv4/UDP offset check */
	{
		u32 uoff = 0;
		CHECK(xring_b3b_miicmp_iface_match("wlan0") &&
		      xring_b3b_miicmp_iface_match("wlan1"),
		      "k65b-b3b miicmpfilter accepts exact wlan0 and wlan1");
		CHECK(!xring_b3b_miicmp_iface_match("") &&
		      !xring_b3b_miicmp_iface_match("w") &&
		      !xring_b3b_miicmp_iface_match("wlan") &&
		      !xring_b3b_miicmp_iface_match("wlan00") &&
		      !xring_b3b_miicmp_iface_match("rmnet0") &&
		      !xring_b3b_miicmp_iface_match(NULL),
		      "k65b-b3b miicmpfilter rejects empty, prefix, and non-wlan names");
		CHECK(xring_b3b_miicmp_udp_offset(56, 0, 5, 5, 17, &uoff) == 0 && uoff == 48,
		      "k65b-b3b miicmpfilter computes exact UDP offset for standard 20B headers");
		CHECK(xring_b3b_miicmp_udp_offset(72, 0, 6, 8, 17, &uoff) == 0 && uoff == 64,
		      "k65b-b3b miicmpfilter honors variable outer and inner IPv4 ihl options");
		CHECK(xring_b3b_miicmp_udp_offset(55, 0, 5, 5, 17, &uoff) == -EMSGSIZE &&
		      xring_b3b_miicmp_udp_offset(40, 0, 5, 5, 17, &uoff) == -EMSGSIZE &&
		      xring_b3b_miicmp_udp_offset(64, 0, 4, 5, 17, &uoff) == -EINVAL &&
		      xring_b3b_miicmp_udp_offset(64, 0, 5, 3, 17, &uoff) == -EINVAL &&
		      xring_b3b_miicmp_udp_offset(64, 0, 5, 5, 6, &uoff) == -EPROTONOSUPPORT,
		      "k65b-b3b miicmpfilter rejects truncated skb, bad ihl, and non-UDP inner pkt");
	}

	/* 6. sla config_file_write bounds & spinlock-free proc_remove teardown */
	{
		CHECK(xring_b3b_sla_validate_cmd_len(1, 256) == 0 &&
		      xring_b3b_sla_validate_cmd_len(255, 256) == 0 &&
		      xring_b3b_sla_validate_cmd_len(0, 256) == -EINVAL &&
		      xring_b3b_sla_validate_cmd_len(256, 256) == -EINVAL &&
		      xring_b3b_sla_validate_cmd_len(4096, 256) == -EINVAL,
		      "k65b-b3b sla config write rejects count==0 underflow and >=CONFIG_CMD_MAX");
		CHECK(xring_b3b_sla_check_teardown_order(false, true) == 0 &&
		      xring_b3b_sla_check_teardown_order(true, true) == -EDEADLK &&
		      xring_b3b_sla_check_teardown_order(false, false) == -EPERM,
		      "k65b-b3b sla enforces unlock-before-proc_remove and proc-first exit");
	}

	/* 7. xr_rpmb ioctl bounds & response zero-leak policy */
	{
		CHECK(xring_b3b_rpmb_validate_reqresp(512, 512, 0x1000, 0x2000) == 0 &&
		      xring_b3b_rpmb_validate_reqresp(32768, 32768, 0x1000, 0x2000) == 0 &&
		      xring_b3b_rpmb_validate_reqresp(0, 512, 0x1000, 0x2000) == -EINVAL &&
		      xring_b3b_rpmb_validate_reqresp(512, 0, 0x1000, 0x2000) == -EINVAL &&
		      xring_b3b_rpmb_validate_reqresp(32769, 512, 0x1000, 0x2000) == -EINVAL &&
		      xring_b3b_rpmb_validate_reqresp(512, 32769, 0x1000, 0x2000) == -EINVAL &&
		      xring_b3b_rpmb_validate_reqresp(512, 512, 0, 0x2000) == -EINVAL &&
		      xring_b3b_rpmb_validate_reqresp(512, 512, 0x1000, 0) == -EINVAL,
		      "k65b-b3b xr_rpmb validates req/resp pointers and <=32KiB bounds");
		CHECK(xring_b3b_rpmb_should_copy_resp(0) &&
		      !xring_b3b_rpmb_should_copy_resp(-EFAULT) &&
		      !xring_b3b_rpmb_should_copy_resp(-EIO),
		      "k65b-b3b xr_rpmb suppresses copy_to_user(resp) on failure paths");
	}

	/* 8. xring_smmu debugfs write & param bounds */
	{
		CHECK(xring_b3b_smmu_validate_debug_write(10, 64, 2, 16, 4) == 0 &&
		      xring_b3b_smmu_validate_debug_write(0, 64, 2, 16, 1) == -EINVAL &&
		      xring_b3b_smmu_validate_debug_write(64, 64, 2, 16, 1) == -EINVAL &&
		      xring_b3b_smmu_validate_debug_write(10, 64, 0, 16, 1) == -ENAVAIL &&
		      xring_b3b_smmu_validate_debug_write(10, 64, 17, 16, 1) == -ENAVAIL &&
		      xring_b3b_smmu_validate_debug_write(10, 64, 2, 16, 17) == -EINVAL,
		      "k65b-b3b xring_smmu debugfs enforces NUL room, info_num, and param cap");
	}

	/* 9. mca_parse_dts col==0 div-zero & overflow guard */
	{
		u32 rows = 0;
		CHECK(xring_b3b_mca_dts_array_shape(12, 3, 10, &rows) == 0 && rows == 4,
		      "k65b-b3b mca_parse_dts accepts exact row*col matrix");
		CHECK(xring_b3b_mca_dts_array_shape(12, 0, 10, &rows) == -EINVAL &&
		      xring_b3b_mca_dts_array_shape(0, 3, 10, &rows) == -EINVAL &&
		      xring_b3b_mca_dts_array_shape(13, 3, 10, &rows) == -EINVAL &&
		      xring_b3b_mca_dts_array_shape(33, 3, 10, &rows) == -EOVERFLOW &&
		      xring_b3b_mca_dts_array_shape(12, 3, 10, NULL) == -EINVAL,
		      "k65b-b3b mca_parse_dts rejects col==0, non-multiple, and row overflow");
	}

	/* 10. mca_voter 4-mode election (MIN/MAX/OR/AND) + negative mode rejection */
	{
		struct xring_b3b_vote_slot s[3] = {
			{ true, 3000 },
			{ false, 500 },
			{ true, 1500 },
		};
		struct xring_b3b_vote_slot b_all1[2] = { { true, 1 }, { true, 1 } };
		struct xring_b3b_vote_slot b_mix[2]  = { { true, 1 }, { true, 0 } };
		struct xring_b3b_vote_slot b_none[2] = { { false, 1 }, { false, 0 } };
		int out = 0;

		CHECK(xring_b3b_mca_elect(XRING_B3B_VOTE_MIN, s, 3, 5000, &out) == 0 && out == 1500,
		      "k65b-b3b mca_voter MIN ignores disabled client and picks 1500");
		CHECK(xring_b3b_mca_elect(XRING_B3B_VOTE_MAX, s, 3, 0, &out) == 0 && out == 3000,
		      "k65b-b3b mca_voter MAX picks 3000");
		CHECK(xring_b3b_mca_elect(XRING_B3B_VOTE_OR, b_mix, 2, 0, &out) == 0 && out == 1,
		      "k65b-b3b mca_voter OR short-circuits to 1");
		CHECK(xring_b3b_mca_elect(XRING_B3B_VOTE_AND, b_mix, 2, 1, &out) == 0 && out == 0 &&
		      xring_b3b_mca_elect(XRING_B3B_VOTE_AND, b_all1, 2, 0, &out) == 0 && out == 1,
		      "k65b-b3b mca_voter AND evaluates 0 when any client votes 0 else 1");
		CHECK(xring_b3b_mca_elect(XRING_B3B_VOTE_MIN, b_none, 2, 4200, &out) == 0 && out == 4200,
		      "k65b-b3b mca_voter falls back to default_value when no client active");
		CHECK(xring_b3b_mca_elect(-1, s, 3, 0, &out) == -EINVAL &&
		      xring_b3b_mca_elect(XRING_B3B_VOTE_NUM, s, 3, 0, &out) == -EINVAL &&
		      xring_b3b_mca_elect(XRING_B3B_VOTE_MIN, NULL, 1, 0, &out) == -EINVAL,
		      "k65b-b3b mca_voter rejects negative/invalid votable_type and NULL slots");
	}

	/* 11. mca_charge_interface / mca_log / loadsw / hwid / xm_usb_pri_interface */
	{
		int lnum = -1;
		CHECK(xring_b3b_mca_cif_last_state_char("buck 1\n") == '1' &&
		      xring_b3b_mca_cif_last_state_char("buck 0\n") == '0' &&
		      xring_b3b_mca_cif_last_state_char("\n") == '0' &&
		      xring_b3b_mca_cif_last_state_char("") == '0' &&
		      xring_b3b_mca_cif_last_state_char(NULL) == '0',
		      "k65b-b3b mca_charge_interface avoids strlen()-2 underflow on short strings");
		CHECK(xring_b3b_mca_cif_validate_store_len(253, 256) == 0 &&
		      xring_b3b_mca_cif_validate_store_len(254, 256) == -EINVAL &&
		      xring_b3b_mca_cif_validate_store_len(4096, 256) == -EINVAL,
		      "k65b-b3b mca_charge_interface blocks shipmode/store stack overflow");
		CHECK(xring_b3b_mca_log_validate_index(0, 64) == 0 &&
		      xring_b3b_mca_log_validate_index(63, 64) == 0 &&
		      xring_b3b_mca_log_validate_index(64, 64) == -EINVAL &&
		      xring_b3b_mca_log_validate_index(-1, 64) == -EINVAL,
		      "k65b-b3b mca_log enforces strict index < MCA_LOG_BUFF_COUNT");
		CHECK(xring_b3b_loadsw_validate_count(2, 2, 2, &lnum) == 0 && lnum == 2 &&
		      xring_b3b_loadsw_validate_count(1, 5, 2, &lnum) == 0 && lnum == 1 &&
		      xring_b3b_loadsw_validate_count(3, 2, 2, &lnum) == -EINVAL &&
		      xring_b3b_loadsw_validate_count(-1, 1, 2, &lnum) == -EINVAL,
		      "k65b-b3b loadsw_class clamps loadsw_num and rejects out-of-range dt_count");
		u64 mp_pages = 0;
		CHECK(xring_b3b_hwid_country(0x12345678U) == 0x123U &&
		      xring_b3b_hwid_major(0x12345678U) == 0x1234U &&
		      xring_b3b_hwid_minor(0x12345678U) == 0x5678U &&
		      xring_b3b_hwid_build(0x12345678U) == 0x4U,
		      "k65b-b3b hwid extracts exact hwid.h country/major/minor/build bitfields");
		CHECK(xring_b3b_mempool_mb_to_pages(4096U, &mp_pages) == 0 && mp_pages == 1048576ULL &&
		      xring_b3b_mempool_mb_to_pages(65536U, &mp_pages) == 0 && mp_pages == 16777216ULL &&
		      xring_b3b_mempool_mb_to_pages(65537U, &mp_pages) == -EINVAL &&
		      xring_b3b_mempool_mb_to_pages(1U, NULL) == -EINVAL,
		      "k65b-b3b mi_mempool converts MB to 4KiB pages without signed 32-bit overflow");
		CHECK(xring_b3b_xm_usb_can_cancel_sync(false, true, false, false) &&
		      !xring_b3b_xm_usb_can_cancel_sync(true, true, false, false) &&
		      !xring_b3b_xm_usb_can_cancel_sync(false, false, false, false) &&
		      !xring_b3b_xm_usb_can_cancel_sync(false, true, true, false) &&
		      !xring_b3b_xm_usb_can_cancel_sync(false, true, false, true),
		      "k65b-b3b xm_usb_pri_interface forbids cancel_work_sync under spinlock/atomic ctx");
	}

	/* 12. Review-R2 regressions: exact syna_tcm_crc6 table, sla mmap/iface/deinit, ftun, xm_usb EP0 */
	{
		static const u8 vec_a[6] = { 0x00, 0xff, 0xa5, 0x5a, 0x12, 0x34 };
		static const u8 vec_b[4] = { 0xde, 0xad, 0xbe, 0xef };
		bool all_match = true;

		for (unsigned int bits = 0; bits <= 48; bits++) {
			if (xring_b3b_syna_crc6_real(vec_a, bits) !=
			    xring_b3b_syna_crc6_real_bitwise(vec_a, bits)) {
				all_match = false;
				break;
			}
		}
		CHECK(all_match &&
		      xring_b3b_syna_crc6_real(vec_b, 32) == xring_b3b_syna_crc6_real_bitwise(vec_b, 32) &&
		      xring_b3b_syna_crc6_real(NULL, 16) == 0,
		      "k65b-b3b real syna_tcm_crc6 table matches bitwise reference for 0..48 bits");

		CHECK(xring_b3b_sla_validate_mmap(0, 4096, 20480, false, false, false) == 0 &&
		      xring_b3b_sla_validate_mmap(0, 20480, 20480, true, false, true) == 0 &&
		      xring_b3b_sla_validate_mmap(0, 0, 20480, false, false, false) == -EINVAL &&
		      xring_b3b_sla_validate_mmap(0, 65536, 20480, false, false, false) == -EINVAL &&
		      xring_b3b_sla_validate_mmap(1, 4096, 20480, false, false, false) == -EINVAL &&
		      xring_b3b_sla_validate_mmap(0, 4096, 20480, true, false, false) == -EPERM &&
		      xring_b3b_sla_validate_mmap(0, 4096, 20480, false, true, true) == -EPERM,
		      "k65b-b3b sla mmap rejects oversize, non-zero pgoff, EXEC, and ro-fd WRITE");

		CHECK(xring_b3b_sla_valid_iface("wlan0", 16) &&
		      xring_b3b_sla_valid_iface("rmnet_data0", 16) &&
		      !xring_b3b_sla_valid_iface(NULL, 16) &&
		      !xring_b3b_sla_valid_iface("", 16) &&
		      !xring_b3b_sla_valid_iface(".", 16) &&
		      !xring_b3b_sla_valid_iface("..", 16) &&
		      !xring_b3b_sla_valid_iface("../bad", 16) &&
		      !xring_b3b_sla_valid_iface("a/b", 16) &&
		      !xring_b3b_sla_valid_iface("wl 0", 16) &&
		      !xring_b3b_sla_valid_iface("0123456789abcdef", 16),
		      "k65b-b3b sla iface filter rejects traversal, slash, whitespace, and >=IFNAMSIZ");

		CHECK(xring_b3b_sla_check_deinit_order(true, true, true) == 0 &&
		      xring_b3b_sla_check_deinit_order(false, true, true) == -EINVAL &&
		      xring_b3b_sla_check_deinit_order(true, false, true) == -EINVAL &&
		      xring_b3b_sla_check_deinit_order(true, true, false) == -EINVAL,
		      "k65b-b3b sla deinit enforces config_file -> nf_unreg -> drain -> proc_remove(sla_dir)");

		CHECK(xring_b3b_ftun_validate_getsockopt_len(64, 32) == 0 &&
		      xring_b3b_ftun_validate_getsockopt_len(32, 32) == 0 &&
		      xring_b3b_ftun_validate_getsockopt_len(31, 32) == -EINVAL &&
		      xring_b3b_ftun_validate_getsockopt_len(-1, 32) == -EINVAL &&
		      xring_b3b_ftun_validate_getsockopt_len(INT_MIN, 32) == -EINVAL,
		      "k65b-b3b ftun getsockopt blocks negative optlen unsigned promotion bypass");

		CHECK(xring_b3b_xm_usb_validate_ep0_len(0, XRING_B3B_XM_USB_EP0_BUFSIZ) == 0 &&
		      xring_b3b_xm_usb_validate_ep0_len(4096, XRING_B3B_XM_USB_EP0_BUFSIZ) == 0 &&
		      xring_b3b_xm_usb_validate_ep0_len(4097, XRING_B3B_XM_USB_EP0_BUFSIZ) == -EINVAL &&
		      xring_b3b_xm_usb_validate_ep0_len(0xffffU, XRING_B3B_XM_USB_EP0_BUFSIZ) == -EINVAL,
		      "k65b-b3b xm_usb EP0 setup rejects wLength > USB_COMP_EP0_BUFSIZ");
	}
}

struct b3c_voter_tsan_ctx {
	pthread_mutex_t lock;
	uint8_t enabled[4];
	int values[4];
	int invalid_rejects;
	int valid_votes;
};

static void *b3c_voter_tsan_worker(void *arg)
{
	struct b3c_voter_tsan_ctx *ctx = (struct b3c_voter_tsan_ctx *)arg;
	int iter;

	for (iter = 0; iter < 500; iter++) {
		int res = 0, eid = -1;
		int slot = iter & 3;
		int type = (iter % 11 == 0) ? -1 : ((iter % 13 == 0) ? 9 : (iter % 3));
		int rc;

		pthread_mutex_lock(&ctx->lock);
		ctx->enabled[slot] = (uint8_t)((iter & 1) ? 1 : 0);
		ctx->values[slot] = 1000 + (iter % 500);
		rc = xring_b3c_battmngr_vote_eval(type, ctx->enabled, ctx->values, 4, slot, &res, &eid);
		if (rc == -EINVAL)
			ctx->invalid_rejects++;
		else if (rc == 0)
			ctx->valid_votes++;
		pthread_mutex_unlock(&ctx->lock);
	}
	return NULL;
}

static void test_k65b_b3c_mca_and_dfx_cores(void)
{
	/* 1. mca_charge_mievent 63-entry table bounds, string check, wraparound, time window */
	CHECK(xring_b3c_mievent_validate_index(0) == 0 &&
	      xring_b3c_mievent_validate_index(62) == 0 &&
	      xring_b3c_mievent_validate_index(-1) == -EINVAL &&
	      xring_b3c_mievent_validate_index(63) == -EINVAL &&
	      (XRING_B3C_MIEVENT_TABLE_COUNT * XRING_B3C_MIEVENT_ENTRY_SIZE) == 35280U &&
	      (XRING_B3C_MIEVENT_PLUG_COUNT + XRING_B3C_MIEVENT_TIME_COUNT) == 63,
	      "k65b-b3c mievent 63-entry OS4 table bounds and dimensions");

	{
		char over[16];

		memset(over, 'A', sizeof(over));
		CHECK(xring_b3c_mievent_check_string("pd_ok", 16) == 5 &&
		      xring_b3c_mievent_check_string("", 16) == 0 &&
		      xring_b3c_mievent_check_string(NULL, 16) == -EINVAL &&
		      xring_b3c_mievent_check_string("ok", 0) == -EINVAL &&
		      xring_b3c_mievent_check_string(over, sizeof(over)) == -E2BIG,
		      "k65b-b3c mievent bounded strnlen rejects NULL and unterminated buffers");
	}

	CHECK(xring_b3c_mievent_safe_inc(-5) == 0 &&
	      xring_b3c_mievent_safe_inc(0) == 1 &&
	      xring_b3c_mievent_safe_inc(INT_MAX - 1) == INT_MAX &&
	      xring_b3c_mievent_safe_inc(INT_MAX) == INT_MAX,
	      "k65b-b3c mievent counter saturates at INT_MAX without signed overflow");

	CHECK(xring_b3c_mievent_should_upload_time(100, 0, 60) &&
	      !xring_b3c_mievent_should_upload_time(120, 100, 60) &&
	      xring_b3c_mievent_should_upload_time(160, 100, 60) &&
	      !xring_b3c_mievent_should_upload_time(90, 100, 60) &&
	      !xring_b3c_mievent_should_upload_time(200, 100, 0),
	      "k65b-b3c mievent time rate-limiter handles first upload, backoff, and backward clock jump");

	/* 2. mca_platform_{cp,wireless}_class sysfs device matching bounds */
	CHECK(xring_b3c_sysfs_match_index(0, 3) == 0 &&
	      xring_b3c_sysfs_match_index(2, 3) == 2 &&
	      xring_b3c_sysfs_match_index(3, 3) == -ENODEV &&
	      xring_b3c_sysfs_match_index(-1, 3) == -ENODEV &&
	      xring_b3c_sysfs_match_index(0, 0) == -EINVAL,
	      "k65b-b3c platform class sysfs index prevents OOB read on unmatched device");

	/* 3. battmngr_voter negative type guard & multi-threaded TSan lock balance */
	CHECK(xring_b3c_battmngr_voter_type_valid(XRING_B3C_VOTE_MIN) == 0 &&
	      xring_b3c_battmngr_voter_type_valid(XRING_B3C_VOTE_SET_ANY) == 0 &&
	      xring_b3c_battmngr_voter_type_valid(-1) == -EINVAL &&
	      xring_b3c_battmngr_voter_type_valid(3) == -EINVAL,
	      "k65b-b3c battmngr_voter rejects negative and out-of-range voter types");

	{
		const uint8_t en[3] = {1, 0, 1};
		const int vals[3] = {3000, 500, 1800};
		const uint8_t none[3] = {0, 0, 0};
		int res = 0, eid = -1;

		CHECK(xring_b3c_battmngr_vote_eval(XRING_B3C_VOTE_MIN, en, vals, 3, 2, &res, &eid) == 0 &&
		      res == 1800 && eid == 2,
		      "k65b-b3c battmngr_voter VOTE_MIN ignores disabled client");
		CHECK(xring_b3c_battmngr_vote_eval(XRING_B3C_VOTE_MAX, en, vals, 3, 2, &res, &eid) == 0 &&
		      res == 3000 && eid == 0,
		      "k65b-b3c battmngr_voter VOTE_MAX selects max enabled client");
		CHECK(xring_b3c_battmngr_vote_eval(XRING_B3C_VOTE_MIN, none, vals, 3, 0, &res, &eid) == 0 &&
		      res == -EINVAL && eid == -EINVAL,
		      "k65b-b3c battmngr_voter returns -EINVAL when no clients enabled");
		CHECK(xring_b3c_battmngr_vote_eval(XRING_B3C_VOTE_SET_ANY, en, vals, 3, 1, &res, &eid) == 0 &&
		      res == 1 && eid == 1,
		      "k65b-b3c battmngr_voter VOTE_SET_ANY reports logical OR");
		CHECK(xring_b3c_battmngr_vote_eval(99, en, vals, 3, 0, &res, &eid) == -EINVAL,
		      "k65b-b3c battmngr_voter invalid default branch returns -EINVAL");
	}

	{
		struct b3c_voter_tsan_ctx ctx;
		pthread_t th[4];
		int i;

		memset(&ctx, 0, sizeof(ctx));
		pthread_mutex_init(&ctx.lock, NULL);
		for (i = 0; i < 4; i++)
			pthread_create(&th[i], NULL, b3c_voter_tsan_worker, &ctx);
		for (i = 0; i < 4; i++)
			pthread_join(th[i], NULL);
		pthread_mutex_destroy(&ctx.lock);
		CHECK(ctx.invalid_rejects > 0 && ctx.valid_votes > 0 &&
		      (ctx.invalid_rejects + ctx.valid_votes) == 2000,
		      "k65b-b3c battmngr_voter 4-thread TSan stress unlocks on invalid default branch");
	}

	/* 4. mca_smart_charge mmap, basp_header, and step_size offset guards */
	CHECK(xring_b3c_smartchg_validate_mmap(0, 4096, 4096) == 0 &&
	      xring_b3c_smartchg_validate_mmap(0, 128, 4096) == 0 &&
	      xring_b3c_smartchg_validate_mmap(1, 4096, 4096) == -EINVAL &&
	      xring_b3c_smartchg_validate_mmap(0, 0, 4096) == -EINVAL &&
	      xring_b3c_smartchg_validate_mmap(0, 4097, 4096) == -EINVAL,
	      "k65b-b3c smart_charge mmap enforces vm_pgoff==0 and 1..PAGE_SIZE");

	CHECK(xring_b3c_smartchg_validate_basp_header(64, 4096, 36, true) == 0 &&
	      xring_b3c_smartchg_validate_basp_header(36, 35, 36, true) == -EINVAL &&
	      xring_b3c_smartchg_validate_basp_header(20, 4096, 36, true) == -EINVAL &&
	      xring_b3c_smartchg_validate_basp_header(5000, 4096, 36, true) == -EINVAL,
	      "k65b-b3c smart_charge basp_header rejects short buffer and oversize total_len");

	{
		size_t next = 0;

		CHECK(xring_b3c_smartchg_validate_step_size(0, XRING_B3C_SMARTCHG_MAX_VOLT_STEPS) == 0 &&
		      xring_b3c_smartchg_validate_step_size(8, XRING_B3C_SMARTCHG_MAX_VOLT_STEPS) == 0 &&
		      xring_b3c_smartchg_validate_step_size(-1, XRING_B3C_SMARTCHG_MAX_VOLT_STEPS) == -EINVAL &&
		      xring_b3c_smartchg_validate_step_size(9, XRING_B3C_SMARTCHG_MAX_VOLT_STEPS) == -EINVAL,
		      "k65b-b3c quickchg/quick_wireless step_size prevents stack curve[8] overflow");
		CHECK(xring_b3c_smartchg_advance_spec_offset(36, 4096, 24, 32, 4, 12, &next) == 0 &&
		      next == (36 + 24 + 48) &&
		      xring_b3c_smartchg_advance_spec_offset(4080, 4096, 24, 32, 0, 12, &next) == -EINVAL &&
		      xring_b3c_smartchg_advance_spec_offset(36, 4096, 24, 32, INT_MAX, 12, &next) == -EINVAL &&
		      xring_b3c_smartchg_advance_spec_offset(36, 4096, 24, 32, -2, 12, &next) == -EINVAL,
		      "k65b-b3c smart_charge spec offset traversal prevents mmap OOB and int overflow");
	}

	/* 5. mca_path_control bitmask, nanosic reg_len clamp, charger_partition, adapter_power_cap */
	{
		uint32_t m = 0;

		CHECK(xring_b3c_path_control_update_mask(0, XRING_B3C_PATH_CTRL_USB, true, &m) == 0 && m == 0x1U &&
		      xring_b3c_path_control_update_mask(m, XRING_B3C_PATH_CTRL_VDD, true, &m) == 0 && m == 0x11U &&
		      xring_b3c_path_control_update_mask(m, XRING_B3C_PATH_CTRL_USB, false, &m) == 0 && m == 0x10U &&
		      xring_b3c_path_control_update_mask(m, 0x3U, true, &m) == -EINVAL &&
		      xring_b3c_path_control_update_mask(m, 0x20U, true, &m) == -EINVAL,
		      "k65b-b3c path_control validates OS4 BIT(0..4) CONTROL_SRC and rejects invalid src");
	}

	CHECK(xring_b3c_nanosic_clamp_reg_len(4, 8) == 4 &&
	      xring_b3c_nanosic_clamp_reg_len(8, 8) == 8 &&
	      xring_b3c_nanosic_clamp_reg_len(255, 8) == 8,
	      "k65b-b3c nanosic reg_len clamp blocks stack memcpy overflow");

	CHECK(xring_b3c_charger_partition_validate(0x20240725U, 4U, 0U) == 0 &&
	      xring_b3c_charger_partition_validate(0x20240725U, 7U, 10U) == 0 &&
	      xring_b3c_charger_partition_validate(0xdeadbeefU, 4U, 0U) == -EINVAL &&
	      xring_b3c_charger_partition_validate(0x20240725U, 8U, 0U) == -ERANGE &&
	      xring_b3c_charger_partition_validate(0x20240725U, 4U, 11U) == -ERANGE,
	      "k65b-b3c charger_partition magic/host/info_type bounds");

	CHECK(xring_b3c_adapter_cap_idx_valid(0) == 0 &&
	      xring_b3c_adapter_cap_idx_valid(6) == 0 &&
	      xring_b3c_adapter_cap_idx_valid(7) == -ERANGE &&
	      xring_b3c_adapter_cap_idx_valid(-1) == -ERANGE &&
	      XRING_B3C_ADAPTER_POWER_CAP_SIZE == 208U,
	      "k65b-b3c ADAPTER_CAP_MAX_NR=7 prevents stack OOB over pdos[7]");

	/* 6. xr_kdump / xr_minidump checksum32 exact-size heap ASan test (trailing 1/2/3 bytes) */
	{
		static const uint32_t lens[] = {0, 1, 2, 3, 4, 5, 6, 7, 11};
		size_t k;
		bool ok = true;

		for (k = 0; k < sizeof(lens) / sizeof(lens[0]); k++) {
			uint32_t n = lens[k];
			uint8_t *p = (n > 0) ? (uint8_t *)malloc(n) : NULL;
			uint32_t j, c1, c2;

			for (j = 0; j < n; j++)
				p[j] = (uint8_t)(0x11U * (j + 1U));
			c1 = xring_b3c_checksum32(p, n);
			c2 = xring_b3c_checksum32(p, n);
			if (c1 != c2)
				ok = false;
			free(p);
		}
		CHECK(ok && xring_b3c_checksum32(NULL, 0) == 0xffffffffU &&
		      xring_b3c_checksum32(NULL, 4) == 0U,
		      "k65b-b3c kdump/minidump checksum32 has zero 1-byte trailing OOB under ASan");
	}

	CHECK(xring_b3c_kprobe_percpu_range_valid(0xffff800081000000ULL, 0xffff800081040000ULL) == 0 &&
	      xring_b3c_kprobe_percpu_range_valid(0, 0x1000ULL) == -ENOENT &&
	      xring_b3c_kprobe_percpu_range_valid(0x2000ULL, 0x2000ULL) == -ENOENT &&
	      xring_b3c_kprobe_percpu_range_valid(0x3000ULL, 0x2000ULL) == -ENOENT,
	      "k65b-b3c xr_minidump percpu start/end kprobe lookup fail-closed bounds");

	/* 7. R2 adversarial review regressions (UBSAN bounds, sscanf/hex, reserved-memory wrap, VM_EXEC, non-mmap BASP) */
	{
		size_t hex_out = 0;

		CHECK(xring_b3c_nanosic_temp_hold_check(2, 1, 4) == 1 &&
		      xring_b3c_nanosic_temp_hold_check(0, 255, 4) == 0 &&
		      xring_b3c_nanosic_temp_hold_check(3, 4, 4) == 0 &&
		      xring_b3c_nanosic_temp_hold_check(2, 2, 4) == 0,
		      "k65b-b3c R2 nanosic prev_idx < 4 prevents UBSAN brk #0x551e OOB");
		CHECK(xring_b3c_pd_auth_hex_needed(80, 40, &hex_out) == 0 && hex_out == 40 &&
		      xring_b3c_pd_auth_hex_needed(79, 40, &hex_out) == 0 && hex_out == 40 &&
		      xring_b3c_pd_auth_hex_needed(81, 40, &hex_out) == -EOVERFLOW &&
		      xring_b3c_pd_auth_hex_needed(4, 0, &hex_out) == -EINVAL,
		      "k65b-b3c R2 mca_pd_auth string2hex enforces out_cap=40");
		CHECK(xring_b3c_wls_debug_args_check(2, 50, true) == 0 &&
		      xring_b3c_wls_debug_args_check(50, 50, false) == 0 &&
		      xring_b3c_wls_debug_args_check(0, 50, false) == -EINVAL &&
		      xring_b3c_wls_debug_args_check(1, 50, true) == -EINVAL &&
		      xring_b3c_wls_debug_args_check(51, 50, false) == -EINVAL,
		      "k65b-b3c R2 mca_basic_wireless args[50] upper and arg1 lower bounds");
		CHECK(xring_b3c_reserved_mem_contains(0x40000000ULL, 0x400fffffULL, 0x40000000ULL, 0x100000ULL) &&
		      !xring_b3c_reserved_mem_contains(0x40000000ULL, 0x400fffffULL, 0x40000000ULL, 0x100001ULL) &&
		      !xring_b3c_reserved_mem_contains(0x40000000ULL, 0xffffffffffffffffULL, 0xfffffffffffffff0ULL, 0x20ULL) &&
		      !xring_b3c_reserved_mem_contains(0x40000000ULL, 0x400fffffULL, 0x40000000ULL, 0ULL),
		      "k65b-b3c R2 xr_kdump/xr_minidump overflow-safe reserved-memory check");
		CHECK(xring_b3c_smartchg_validate_mmap_v2(0, 4096, 4096, false) == 0 &&
		      xring_b3c_smartchg_validate_mmap_v2(0, 4096, 4096, true) == -EPERM &&
		      xring_b3c_smartchg_validate_mmap_v2(1, 4096, 4096, false) == -EINVAL &&
		      xring_b3c_smartchg_validate_basp_strict(64, 4096, 36, 4096) == 0 &&
		      xring_b3c_smartchg_validate_basp_strict(8192, 4096, 36, 4096) == -EINVAL &&
		      xring_b3c_smartchg_validate_basp_strict(4097, 8192, 36, 4096) == -EINVAL,
		      "k65b-b3c R2 mca_smart_charge VM_EXEC->-EPERM & non-mmap BASP strict upper bound");
	}

	/* 8. R3 adversarial review regressions (full BASP snapshot bounds, kdump cap doubling, cp debugfs clamp, odd hex nibble) */
	{
		uint8_t buf[256];
		struct xring_b3c_basp_hdr_model hdr;
		size_t woff = 0, wlsoff = 0;
		int next_max = 0;
		int32_t step;

		memset(buf, 0, sizeof(buf));
		memset(&hdr, 0, sizeof(hdr));
		hdr.total_len = (int32_t)(sizeof(hdr) + 20U + 24U + 12U + 24U);
		hdr.jeita_ffc_term_size = 1;
		hdr.wired_ffc_size = 1;
		hdr.wls_normal_size = 1;
		memcpy(buf, &hdr, sizeof(hdr));
		step = 1;
		memcpy(buf + sizeof(hdr) + 20U + 20U, &step, sizeof(step));
		step = 0;
		memcpy(buf + sizeof(hdr) + 20U + 24U + 12U + 20U, &step, sizeof(step));
		CHECK(xring_b3c_smartchg_validate_basp_full(buf, (size_t)hdr.total_len, 4096U, &woff, &wlsoff) == 0 &&
		      woff == sizeof(hdr) + 20U && wlsoff == sizeof(hdr) + 20U + 36U,
		      "k65b-b3c R3 full BASP validator accepts valid jeita+wired+wls (incl. trailing step_size=0)");
		CHECK(xring_b3c_smartchg_validate_basp_full(buf, (size_t)hdr.total_len - 1U, 4096U, &woff, &wlsoff) == -EINVAL,
		      "k65b-b3c R3 full BASP validator rejects 1-byte truncated wls spec");

		hdr.jeita_ffc_term_size = 0x100000;
		memcpy(buf, &hdr, sizeof(hdr));
		CHECK(xring_b3c_smartchg_validate_basp_full(buf, sizeof(hdr), 4096U, &woff, &wlsoff) == -EINVAL,
		      "k65b-b3c R3 full BASP validator rejects jeita_ffc_term_size integer overflow");

		hdr.jeita_ffc_term_size = -1;
		memcpy(buf, &hdr, sizeof(hdr));
		CHECK(xring_b3c_smartchg_validate_basp_full(buf, 128U, 4096U, &woff, &wlsoff) == -EINVAL,
		      "k65b-b3c R3 full BASP validator rejects negative jeita count");

		memset(&hdr, 0, sizeof(hdr));
		hdr.wired_normal_size = 1;
		memcpy(buf, &hdr, sizeof(hdr));
		step = -2;
		memcpy(buf + sizeof(hdr) + 20U, &step, sizeof(step));
		CHECK(xring_b3c_smartchg_validate_basp_full(buf, 128U, 4096U, &woff, &wlsoff) == -EINVAL,
		      "k65b-b3c R3 full BASP validator rejects negative step_size");

		CHECK(xring_b3c_kdump_next_cap(16, 16U, &next_max) == 0 && next_max == 32 &&
		      xring_b3c_kdump_next_cap(0, 16U, &next_max) == -EOVERFLOW &&
		      xring_b3c_kdump_next_cap(-4, 16U, &next_max) == -EOVERFLOW &&
		      xring_b3c_kdump_next_cap(INT_MAX, 16U, &next_max) == -EOVERFLOW,
		      "k65b-b3c R3 xr_kdump mem_insert_region capacity doubling overflow guard");

		CHECK(xring_b3c_cp_debugfs_clamp_count(-5, 0x42) == 1 &&
		      xring_b3c_cp_debugfs_clamp_count(0, 0x42) == 1 &&
		      xring_b3c_cp_debugfs_clamp_count(1, 0x42) == 1 &&
		      xring_b3c_cp_debugfs_clamp_count(0x50, 0x42) == 0x42 &&
		      xring_b3c_pd_auth_odd_nibble('a') == 0x0a &&
		      xring_b3c_pd_auth_odd_nibble('f') == 0x0f &&
		      xring_b3c_pd_auth_odd_nibble('A') == 0x0a &&
		      xring_b3c_pd_auth_odd_nibble('9') == 0x09,
		      "k65b-b3c R3 sc8577/sc8581 val<1 clamp & mca_pd_auth odd lowercase hex mask");
	}
}

static void test_k3_mt6639_wfdma_7fixes(void)
{
	static const u32 ch5g_all[28] = {
		36, 40, 44, 48, 52, 56, 60, 64,
		100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144,
		149, 153, 157, 161, 165, 169, 173, 177,
	};
	static const u32 ch5g_unii34_ctr[4] = { 163, 167, 171, 175 };
	bool ch_ok = true;
	u32 i;

	/* W-P0-1: WFDMA TX ring backup/restore preserves HW DIDX/CIDX 0x9e */
	CHECK(xring_mt6639_wfdma_wakeup_tx_cidx(0x9eU, true) == 0x9eU &&
	      xring_mt6639_wfdma_wakeup_tx_cidx(0x9eU, false) == 0U &&
	      !xring_mt6639_wfdma_allow_fw_own(1U, true) &&
	      xring_mt6639_wfdma_allow_fw_own(0U, true) &&
	      xring_mt6639_wfdma_allow_fw_own(5U, false),
	      "k3 mt6639 W-P0-1 WFDMA tx_ring_bk_rs preserves TxCpuIdx & blocks FW own when non-empty");

	/* W-P0-2: wlan_chip_power_down_notify(0) early exit avoids 10s deadlock */
	CHECK(xring_mt6639_pwrdn_notify_action(0U, 2U, 0U, 0U) == XRING_PWRDN_SKIP &&
	      xring_mt6639_pwrdn_notify_action(0U, 0U, 0U, 2U) == XRING_PWRDN_SKIP &&
	      xring_mt6639_pwrdn_notify_action(1U, 2U, 0U, 0U) == XRING_PWRDN_WAIT_OFF &&
	      xring_mt6639_pwrdn_notify_action(1U, 0U, 0U, 0U) == XRING_PWRDN_NOTIFY_PCIE &&
	      xring_mt6639_pwrdn_notify_action(1U, 1U, 1U, 2U) == XRING_PWRDN_NOTIFY_PCIE &&
	      xring_mt6639_pwrdn_notify_action(1U, 0U, 1U, 0U) == XRING_PWRDN_NOOP,
	      "k3 mt6639 W-P0-2 power_down_notify(0) skips wait even when proc_status==2");

	/* W-P1-1: Full 2.4G (13) + 5G (28 incl ch177 + centers) + 6G (60) roundtrip */
	for (i = 1U; i <= 13U; i++) {
		u32 fq = xring_mt6639_ch_to_freq_khz(i, false);
		if (xring_mt6639_freq_khz_to_ch(fq) != i)
			ch_ok = false;
	}
	for (i = 0U; i < 28U; i++) {
		u32 fq = xring_mt6639_ch_to_freq_khz(ch5g_all[i], false);
		if (xring_mt6639_freq_khz_to_ch(fq) != ch5g_all[i])
			ch_ok = false;
	}
	for (i = 0U; i < 4U; i++) {
		u32 fq = xring_mt6639_ch_to_freq_khz(ch5g_unii34_ctr[i], false);
		if (xring_mt6639_freq_khz_to_ch(fq) != ch5g_unii34_ctr[i])
			ch_ok = false;
	}
	if (xring_mt6639_ch_to_freq_khz(2U, true) != 5935000U ||
	    xring_mt6639_freq_khz_to_ch(5935000U) != 2U)
		ch_ok = false;
	for (i = 1U; i <= 233U; i += 4U) {
		u32 fq = xring_mt6639_ch_to_freq_khz(i, true);
		if (xring_mt6639_freq_khz_to_ch(fq) != i)
			ch_ok = false;
	}
	CHECK(ch_ok &&
	      xring_mt6639_freq_khz_to_ch(5885000U) == 177U &&
	      xring_mt6639_ch_to_freq_khz(177U, false) == 5885000U &&
	      xring_mt6639_freq_khz_to_ch(5895000U) == 0U &&
	      xring_mt6639_freq_khz_to_ch(0U) == 0U &&
	      xring_mt6639_5g_unii34_opclass(5865U, 5865U, 20U) == 125U &&
	      xring_mt6639_5g_unii34_opclass(5885U, 5885U, 20U) == 125U &&
	      xring_mt6639_5g_unii34_opclass(5815U, 5745U, 160U) == 129U &&
	      xring_mt6639_5g_unii34_opclass(5855U, 5885U, 80U) == 128U,
	      "k3 mt6639 W-P1-1 101-channel 2G/5G(ch177+centers)/6G freq roundtrip & UNII-4 opclass");

	/* W-P1-2: CFG_SUPPORT_DYNA_TX_PWR_CTRL_11AC_V2_SETTING=1 bitmask & tags */
	CHECK(xring_mt6639_txpwr_v2_count_valid(1U) &&
	      xring_mt6639_txpwr_v2_count_valid(12U) &&
	      xring_mt6639_txpwr_v2_count_valid(13U) &&
	      xring_mt6639_txpwr_v2_count_valid(18U) &&
	      xring_mt6639_txpwr_v2_count_valid(21U) &&
	      xring_mt6639_txpwr_v2_count_valid(22U) &&
	      xring_mt6639_txpwr_v2_count_valid(37U) &&
	      xring_mt6639_txpwr_v2_count_valid(49U) &&
	      !xring_mt6639_txpwr_v2_count_valid(9U) &&
	      !xring_mt6639_txpwr_v2_count_valid(10U) &&
	      !xring_mt6639_txpwr_v2_count_valid(50U) &&
	      xring_mt6639_txpwr_v2_match_tag("LEGACY", 13U) == XRING_TXPWR_TAG_LEGACY &&
	      xring_mt6639_txpwr_v2_match_tag("LEGACY6G", 13U) == XRING_TXPWR_TAG_LEGACY6G &&
	      xring_mt6639_txpwr_v2_match_tag("HE", 22U) == XRING_TXPWR_TAG_HE &&
	      xring_mt6639_txpwr_v2_match_tag("HE6G", 22U) == XRING_TXPWR_TAG_HE6G &&
	      xring_mt6639_txpwr_v2_match_tag("EHT", 37U) == XRING_TXPWR_TAG_EHT &&
	      xring_mt6639_txpwr_v2_match_tag("EHT6G", 49U) == XRING_TXPWR_TAG_EHT6G &&
	      xring_mt6639_txpwr_v2_match_tag("EHT", 49U) == XRING_TXPWR_TAG_MISS &&
	      xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_LEGACY, 11U) &&
	      !xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_LEGACY, 12U) &&
	      xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 35U) &&
	      !xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 45U),
	      "k3 mt6639 W-P1-2 txpowerctrl 11AC_V2=1 count mask, rate tags & bounds");

	/* W-P1-3: EMI statistics layout 0/120/156/1268 */
	CHECK(xring_mt6639_emi_offsets_match(0U, 120U, 156U, 1268U) &&
	      !xring_mt6639_emi_offsets_match(0U, 120U, 156U, 1256U),
	      "k3 mt6639 W-P1-3 EMI stats offsets match OS4 FW 0/120/156/1268");

	/* W-P1-4: Reset-state ignore-pending-interrupt ratelimit collapses 614,008 -> <=8 */
	{
		struct xring_mt6639_rl_state rs = { 0U, 1000U, 2U, 0U, 0U, false };
		u32 emitted = 0U, sup_reported = 0U, sup = 0U;

		for (i = 0U; i < 614008U; i++) {
			u64 t_ms = ((u64)i * 3000ULL) / 614008ULL;
			if (xring_mt6639_rl_allow(&rs, t_ms, &sup)) {
				emitted++;
				sup_reported += sup;
			}
		}
		CHECK(emitted == 6U &&
		      (emitted + sup_reported + rs.suppressed) == 614008U,
		      "k3 mt6639 W-P1-4 614008 reset interrupts collapsed to 6 lines with exact count");
	}

	/* W-P1-7: Clamped scnprintf prevents negative size on 512B show-mld 255 */
	{
		char buf[18];
		int written = 0;

		memset(buf, 0x5A, sizeof(buf));
		CHECK(xring_mt6639_scnprintf_append(buf, 0, &written, "abc") == 0 &&
		      xring_mt6639_scnprintf_append(buf, -12, &written, "abc") == 0 &&
		      xring_mt6639_scnprintf_append(NULL, 16, &written, "abc") == 0 &&
		      buf[0] == 0x5A,
		      "k3 mt6639 W-P1-7 rejects NULL/zero/negative lengths untouched");
		xring_mt6639_scnprintf_append(buf, 1, &written, "hello");
		CHECK(written == 0 && buf[0] == '\0' && buf[1] == 0x5A,
		      "k3 mt6639 W-P1-7 1-byte buffer writes only NUL");
		buf[16] = (char)0xA5;
		buf[17] = (char)0x5A;
		written = 0;
		for (i = 0U; i < 10U; i++)
			xring_mt6639_scnprintf_append(buf, 16, &written, "LINK_%u=", i);
		CHECK(written == 15 && buf[15] == '\0' &&
		      (unsigned char)buf[16] == 0xA5U &&
		      (unsigned char)buf[17] == 0x5AU,
		      "k3 mt6639 W-P1-7 repeated overflow clamped to total_len-1 with intact canary");
		written = 10;
		CHECK(xring_mt6639_clamp_sub_added(16, &written, 999) == 5 &&
		      written == 15 &&
		      xring_mt6639_clamp_sub_added(16, &written, 10) == 0,
		      "k3 mt6639 W-P1-7 sub-helper return clamping never exceeds total_len-1");
	}

	/* Linux 6.18.32 ratelimit RATELIMIT_INITIALIZED, ch50 160MHz, EHT u8 wrap, NAPI, SSID32 */
	{
		struct xring_mt6639_rl618_state good_rs, bad_rs;
		u32 k, good_emit = 0U, good_sup = 0U, bad_emit = 0U;
		int np = -1;
		bool nd = true;

		xring_mt6639_rl618_init_flags(&good_rs, 1000U, 2U,
					      XRING_MT6639_RL_MSG_ON_RELEASE);
		xring_mt6639_rl618_init_flags(&bad_rs, 1000U, 2U, 0U);
		for (k = 0U; k < 1000U; k++) {
			u64 t = 1000ULL + (u64)k;

			if (xring_mt6639_rl618_allow(&good_rs, t)) {
				good_emit++;
				good_sup += xring_mt6639_rl618_reset_miss(&good_rs);
			}
			/* Negative control: per-call ratelimit_set_flags overwrites BIT(1) */
			bad_rs.flags = XRING_MT6639_RL_MSG_ON_RELEASE;
			if (xring_mt6639_rl618_allow(&bad_rs, t))
				bad_emit++;
		}
		good_sup += xring_mt6639_rl618_reset_miss(&good_rs);
		CHECK(good_emit == 2U && good_sup == 998U &&
		      (good_rs.flags & XRING_MT6639_RL_INITIALIZED) != 0U &&
		      bad_emit == 1000U,
		      "k3 mt6639 W-P1-4 static init flags preserves BIT(1) vs broken set_flags");

		CHECK(xring_mt6639_5g_ch50_opclass(5250U, 160U) == 129U &&
		      xring_mt6639_5g_ch50_opclass(5250U, 80U) == 0U &&
		      xring_mt6639_5g_ch50_opclass(5240U, 160U) == 0U,
		      "k3 mt6639 W-P1-1 ch50 5250MHz 160MHz returns opclass 129");

		CHECK(!xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 253U) &&
		      !xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 254U) &&
		      !xring_mt6639_txpwr_v2_slot_ok(XRING_TXPWR_TAG_EHT, 255U),
		      "k3 mt6639 W-P1-2 EHT ofset 253..255 rejected without u8 wrap");

		xring_mt6639_napi_reset_result(0, &np, &nd);
		CHECK(np == 0 && !nd, "k3 mt6639 W-P1-4 NAPI reset budget=0 returns 0 not done");
		xring_mt6639_napi_reset_result(1, &np, &nd);
		CHECK(np == 0 && nd, "k3 mt6639 W-P1-4 NAPI reset budget=1 returns 0 (<budget) done");

		CHECK(xring_mt6639_ssid_print_len(0U) == 0 &&
		      xring_mt6639_ssid_print_len(12U) == 12 &&
		      xring_mt6639_ssid_print_len(32U) == 32 &&
		      xring_mt6639_ssid_print_len(255U) == 32,
		      "k3 mt6639 W-P1-7 SSID print precision clamped to 32 bytes");

		CHECK(xring_mt6639_txpwr_elem_alloc_size(0xd0U, 0x2fcU, 0U) == 0U &&
		      xring_mt6639_txpwr_elem_alloc_size(0xd0U, 0x2fcU, 1U) == 0x3ccU &&
		      xring_mt6639_txpwr_elem_alloc_size(0xd0U, 0x2fcU, 2U) == 0x6c8U &&
		      xring_mt6639_txpwr_elem_alloc_size(0xd0U, 0x2fcU, 27U) == 20836U &&
		      xring_mt6639_txpwr_elem_alloc_size(0xd0U, 0x2fcU, 255U) == 195028U &&
		      xring_mt6639_txpwr_elem_alloc_size(0xd0U, 0x2fcU, 256U) == 0U,
		      "k3 mt6639 W-P1-2b flexible TX_PWR_CTRL_ELEMENT size & >255 guard");
	}
}

struct b3d_tsan_ctx {
	pthread_mutex_t mu;
	struct xr_b3d_plat_table ptbl;
	struct xr_b3d_fault_dedup dedup;
	struct xr_b3d_rss_rate_limiter rl;
	int dummy[4];
	int ok_ops;
};

static void *b3d_tsan_worker(void *arg)
{
	struct b3d_tsan_ctx *ctx = (struct b3d_tsan_ctx *)arg;
	unsigned int i;
	int local_ok = 0;

	for (i = 0; i < 400U; i++) {
		uint32_t slot = (i % 12U) + 1U;
		uint32_t tag = slot | ((i & 3U) << 8);
		char fn[24];

		snprintf(fn, sizeof(fn), "f2fs_site_%u", i % 20U);
		pthread_mutex_lock(&ctx->mu);
		if (xr_b3d_plat_register(&ctx->ptbl, tag, &ctx->dummy[i & 3U]) == 0 &&
		    xr_b3d_plat_unregister(&ctx->ptbl, tag) == 0)
			local_ok++;
		(void)xr_b3d_fault_dedup_allow(&ctx->dedup, fn, (int32_t)(i % 20U),
					       i % 3U, 100000ULL + (uint64_t)(i * 1000U));
		(void)xr_b3d_rss_rate_allow(&ctx->rl, 500ULL + (uint64_t)(i / 20U));
		pthread_mutex_unlock(&ctx->mu);
	}
	pthread_mutex_lock(&ctx->mu);
	ctx->ok_ops += local_ok;
	pthread_mutex_unlock(&ctx->mu);
	return NULL;
}

struct k7_dma_tsan_ctx {
	pthread_mutex_t mu;
	struct xring_k7_dma_mgr mgr;
	struct xring_k7_dma_dev devs[16];
	bool removed[16];
	int ok_ops;
};

struct k7_dma_worker_arg {
	struct k7_dma_tsan_ctx *ctx;
	int tid;
};

static void *k7_dma_tsan_worker(void *arg)
{
	struct k7_dma_worker_arg *wa = (struct k7_dma_worker_arg *)arg;
	struct k7_dma_tsan_ctx *c = wa->ctx;
	int local_ok = 0;
	int iter;

	for (iter = 0; iter < 400; iter++) {
		int idx = (wa->tid * 4 + iter) & 15;
		struct xring_k7_dma_dev *dev = &c->devs[idx];

		pthread_mutex_lock(&c->mu);
		c->removed[idx] = false;
		dev->domain_type = (iter % 5 == 0) ? XRING_K7_DOM_IDENTITY : XRING_K7_DOM_DMA;
		/* Simulate Linux iommu_setup_dma_ops(dev): dev->dma_iommu = iommu_is_dma_domain(domain) */
		dev->dma_iommu = (dev->domain_type == XRING_K7_DOM_DMA);
		if (xring_k7_dma_bus_notify(&c->mgr, XRING_K7_BUS_BIND_DRIVER, dev) == 0 &&
		    xring_k7_dma_bus_notify(&c->mgr, XRING_K7_BUS_BOUND_DRIVER, dev) == 0) {
			if (dev->domain_type == XRING_K7_DOM_DMA) {
				if (dev->dma_ops_tag == XRING_K7_DMA_OPS_XRING && !dev->dma_iommu)
					local_ok++;
			} else {
				/* Non-DMA (IDENTITY) domain MUST keep dma_iommu == false! */
				if (dev->dma_ops_tag == XRING_K7_DMA_OPS_DEFAULT && !dev->dma_iommu)
					local_ok++;
			}
		}
		if ((iter & 7) == 7) {
			xring_k7_dma_bus_notify(&c->mgr, XRING_K7_BUS_DEL_DEVICE, dev);
			c->removed[idx] = true;
		}
		pthread_mutex_unlock(&c->mu);
	}
	pthread_mutex_lock(&c->mu);
	c->ok_ops += local_ok;
	pthread_mutex_unlock(&c->mu);
	return NULL;
}

struct k7_dksm_tsan_ctx {
	pthread_mutex_t mu;
	struct xring_k7_dksm_ctx ctx;
	int stop;
	int map_ok;
	int rel_ok;
	int work_reclaimed;
};

struct k7_dksm_worker_arg {
	struct k7_dksm_tsan_ctx *c;
	int tid;
};

static void *k7_dksm_map_release_worker(void *arg)
{
	struct k7_dksm_worker_arg *wa = (struct k7_dksm_worker_arg *)arg;
	struct k7_dksm_tsan_ctx *kc = wa->c;
	int iter, local_map = 0, local_rel = 0;

	for (iter = 0; iter < 300; iter++) {
		struct xring_k7_dksm_dmabuf db;
		uint64_t iova = 0;

		db.addr_key = 0xBEEF0000ULL + (uint64_t)((wa->tid * 8 + (iter & 7)) * 0x100);
		db.file_id = (uint64_t)(iter + 1 + wa->tid * 1000);
		db.ino = (uint64_t)(iter + 1 + wa->tid * 10000);
		db.ops_id = 1ULL;
		db.size = 4096U * (uint64_t)((iter & 3) + 1);

		pthread_mutex_lock(&kc->mu);
		if (xring_k7_dksm_map(&kc->ctx, &db, &iova) == 0 && iova != 0ULL)
			local_map++;
		if ((iter & 1) == 0) {
			if (xring_k7_dksm_kprobe_release_pre(&kc->ctx, db.addr_key))
				local_rel++;
		} else {
			xring_k7_dksm_unmap(&kc->ctx, db.addr_key);
			local_rel++;
		}
		pthread_mutex_unlock(&kc->mu);
	}
	pthread_mutex_lock(&kc->mu);
	kc->map_ok += local_map;
	kc->rel_ok += local_rel;
	pthread_mutex_unlock(&kc->mu);
	return NULL;
}

static void *k7_dksm_reclaim_bg_worker(void *arg)
{
	struct k7_dksm_tsan_ctx *kc = (struct k7_dksm_tsan_ctx *)arg;
	int total = 0;

	for (;;) {
		int done;

		pthread_mutex_lock(&kc->mu);
		total += (int)xring_k7_dksm_reclaim_worker(&kc->ctx);
		done = kc->stop;
		pthread_mutex_unlock(&kc->mu);
		if (done)
			break;
	}
	pthread_mutex_lock(&kc->mu);
	total += (int)xring_k7_dksm_reclaim_worker(&kc->ctx);
	kc->work_reclaimed += total;
	pthread_mutex_unlock(&kc->mu);
	return NULL;
}

int main(void)
{
	test_bbml2_midr_and_linear_map();
	test_vpu_and_secmem_codecs();
	test_sys_pm_and_mpam_and_ufs();
	test_shub_ring_and_tsan_concurrency();
	test_k3_four_driver_cores();
	test_k4_secmem_mitee_ufs_fiemap();
	test_k5_vpu_and_audio_cores();
	test_k6_display_shub_usb_tail_cores();
	test_k65b_b1_gpu_conn_isp_cores();
	test_k65b_b2_modem_periph_soc_cores();
	test_k65b_b3a_touch_power_soc_cores();
	test_k65b_b3b_mm_millet_net_mca_cores();
	test_k65b_b3c_mca_and_dfx_cores();
	test_k3_mt6639_wfdma_7fixes();

	/* K-6.5b-Batch3D (13 tail modules: plat_common / freq_trace / fault_report /
	 * mem_fault_events / mtdoops / mi_rss_monitor / sched-penalty / wq_prio) */
	{
		struct xr_b3d_plat_table ptbl;
		struct xr_b3d_freq_shm_payload fpay;
		struct xr_b3d_fault_dedup dedup;
		struct xr_b3d_mtdoops_header mhdr;
		struct xr_b3d_rss_rate_limiter rl;
		int dummy_a = 1, dummy_b = 2;
		unsigned int i;

		memset(&ptbl, 0, sizeof(ptbl));
		CHECK(xr_b3d_plat_register(&ptbl, 1U, &dummy_a) == 0 &&
		      ptbl.slots[1].fn == &dummy_a && ptbl.slots[1].id == 1U,
		      "b3d plat_common register slot 1");
		CHECK(xr_b3d_plat_register(&ptbl, 0x101U, &dummy_b) == 0 &&
		      ptbl.slots[1].id == 0x101U &&
		      xr_b3d_plat_unregister(&ptbl, 1U) == -22 &&
		      xr_b3d_plat_unregister(&ptbl, 0x101U) == 0 &&
		      ptbl.slots[1].fn == NULL,
		      "b3d plat_common id-tagged unregister conflict & exact match");
		CHECK(xr_b3d_plat_register(&ptbl, 13U, &dummy_a) == -22 &&
		      xr_b3d_plat_register(&ptbl, 1U, NULL) == -22 &&
		      xr_b3d_plat_unregister(&ptbl, 13U) == -22,
		      "b3d plat_common rejects out-of-range slot and NULL fn");
		CHECK(xr_b3d_plat_is_relaxed_rt(1U, 96U, 90, true, 7, 7) &&
		      !xr_b3d_plat_is_relaxed_rt(0U, 96U, 90, true, 7, 7) &&
		      !xr_b3d_plat_is_relaxed_rt(1U, 96U, 97, true, 7, 7) &&
		      !xr_b3d_plat_is_relaxed_rt(1U, 96U, 100, true, 7, 7) &&
		      !xr_b3d_plat_is_relaxed_rt(1U, 96U, 90, false, 7, 7) &&
		      !xr_b3d_plat_is_relaxed_rt(1U, 96U, 90, true, -1, -1),
		      "b3d plat_common relaxed_rt predicate boundaries");

		memset(&fpay, 0, sizeof(fpay));
		fpay.vals[XR_B3D_FREQ_IDX_BCL] = 0x5U; /* npu(bit0)=1, gpu(bit1)=0, cpum(bit2)=1, cpub(bit3)=0 */
		fpay.vals[XR_B3D_FREQ_IDX_CLUSTER0_CUR] = 0x2a0000U; /* ensure [16] is cluster0, not BCL */
		CHECK(xr_b3d_freq_validate_period(20ULL) == 0 &&
		      xr_b3d_freq_validate_period(0ULL) == -22 &&
		      xr_b3d_freq_validate_period(60001ULL) == -22 &&
		      xr_b3d_freq_bcl_bit(&fpay, 0) == 1U &&
		      xr_b3d_freq_bcl_bit(&fpay, 1) == 0U &&
		      xr_b3d_freq_bcl_bit(&fpay, 2) == 1U &&
		      xr_b3d_freq_bcl_bit(&fpay, 3) == 0U &&
		      xr_b3d_freq_bcl_bit(&fpay, 4) == 0U,
		      "b3d xr_ip_freq_trace period validation & OS4 offset[0] BCL bit decoding");

		memset(&dedup, 0, sizeof(dedup));
		CHECK(xr_b3d_fault_err_to_miev(0U) == 910021002U &&
		      xr_b3d_fault_err_to_miev(1U) == 910021003U &&
		      xr_b3d_fault_err_to_miev(2U) == 910021004U &&
		      xr_b3d_fault_err_to_miev(3U) == 0U,
		      "b3d fault_report err_code->miev mapping");
		CHECK(xr_b3d_fault_dedup_allow(&dedup, "f2fs_submit", 42, 0U, 1000ULL) &&
		      !xr_b3d_fault_dedup_allow(&dedup, "f2fs_submit", 42, 0U, 1000ULL + 43199ULL) &&
		      xr_b3d_fault_dedup_allow(&dedup, "f2fs_submit", 42, 0U, 1000ULL + 43200ULL),
		      "b3d fault_report 12h dedup window");
		/* >=64-char function name must still deduplicate after 63-char strscpy truncation */
		{
			const char *long_fn = "f2fs_very_long_function_name_exceeding_sixty_four_bytes_for_dedup_test";

			CHECK(xr_b3d_fault_dedup_allow(&dedup, long_fn, 99, 1U, 2000ULL) &&
			      !xr_b3d_fault_dedup_allow(&dedup, long_fn, 99, 1U, 2010ULL),
			      "b3d fault_report >=64-char truncated func name dedup");
		}
		for (i = 0; i < 20U; i++) {
			char fn[32];
			snprintf(fn, sizeof(fn), "fn_%u", i);
			CHECK(xr_b3d_fault_dedup_allow(&dedup, fn, (int32_t)i, i % 3U, 50000ULL),
			      "b3d fault_report 16-slot ring wraparound");
		}

		CHECK(xr_b3d_mem_fault_norm_timeout(-1) == 30 &&
		      xr_b3d_mem_fault_norm_timeout(0) == 0 &&
		      xr_b3d_mem_fault_norm_timeout(3600) == 3600 &&
		      xr_b3d_mem_fault_norm_timeout(-2) == -22 &&
		      xr_b3d_mem_fault_norm_timeout(3601) == -22,
		      "b3d mem_fault_events timeout validation [-1..3600]");

		mhdr.magic = XR_B3D_MTDOOPS_MAGIC;
		mhdr.flags = 0U;
		mhdr.record_seq = 1U;
		CHECK(xr_b3d_mtdoops_hdr_valid(&mhdr), "b3d mtdoops magic valid");
		mhdr.magic ^= 1ULL;
		CHECK(!xr_b3d_mtdoops_hdr_valid(&mhdr), "b3d mtdoops corrupted magic rejected");
		CHECK(xr_b3d_mtdoops_clamp_write_len(8ULL, 16ULL, 4096ULL) == 0ULL &&
		      xr_b3d_mtdoops_clamp_write_len(4096ULL, 16ULL, 8192ULL) == 4080ULL &&
		      xr_b3d_mtdoops_clamp_write_len(32ULL * 1024ULL * 1024ULL, 16ULL, 262144ULL) == 262144ULL,
		      "b3d mtdoops small/normal bdev partition write length clamp");

		CHECK(xr_b3d_rss_comm_filtered("dumpsys") &&
		      xr_b3d_rss_comm_filtered("sh") &&
		      !xr_b3d_rss_comm_filtered("render_service") &&
		      xr_b3d_rss_pages_to_bytes(-5) == 0ULL &&
		      xr_b3d_rss_pages_to_bytes(768) == (768ULL << 12),
		      "b3d mi_rss_monitor comm filter & negative-safe pages->bytes");
		rl.window_sec = 100ULL;
		rl.count = 0U;
		rl.limit = 10U;
		for (i = 0; i < 10U; i++)
			CHECK(xr_b3d_rss_rate_allow(&rl, 100ULL), "b3d rss rate allow within limit");
		CHECK(!xr_b3d_rss_rate_allow(&rl, 100ULL) &&
		      xr_b3d_rss_rate_allow(&rl, 101ULL),
		      "b3d rss rate limit drop & next-second window reset");

		CHECK(xr_b3d_penalty_clamp_sleep(50000ULL, 100000ULL, 1000ULL, 5000000ULL) == 200000ULL &&
		      xr_b3d_penalty_clamp_sleep(9000000ULL, 100000ULL, 1000ULL, 5000000ULL) == 2000000ULL &&
		      xr_b3d_penalty_clamp_sleep(500000ULL, 100000ULL, 4900000ULL, 5000000ULL) == 100000ULL &&
		      xr_b3d_penalty_clamp_sleep(500000ULL, 100000ULL, 6000000ULL, 5000000ULL) == 0ULL &&
		      xr_b3d_penalty_gap_to_sleep((1ULL << 32) + 100ULL) == 1000000ULL,
		      "b3d sched-penalty sleep clamp, deadline saturation & 64-bit >4.295s gap");

		CHECK(xr_b3d_wq_name_matches_vip("kverityd0") &&
		      xr_b3d_wq_name_matches_vip("loop12") &&
		      !xr_b3d_wq_name_matches_vip("kworker/u16:0") &&
		      !xr_b3d_wq_name_matches_vip(NULL) &&
		      xr_b3d_wq_vip_flags_for_name("kverityd0") == 0x401aU &&
		      xr_b3d_wq_vip_flags_for_name("loop12") == 0x4006U &&
		      xr_b3d_wq_vip_flags_for_name("kblockd") == 0U,
		      "b3d mi_wq_dynamic_priority kverityd/loop VIP matcher & OS4 flags");

		/* 64-bit boundary + 4-thread TSan concurrency stress */
		{
			struct b3d_tsan_ctx tctx;
			pthread_t tids[4];
			int ti;

			CHECK(xr_b3d_rss_pages_to_bytes(INT32_MIN) == 0ULL &&
			      xr_b3d_rss_pages_to_bytes(INT32_MAX) == ((uint64_t)INT32_MAX << 12),
			      "b3d mi_rss_monitor INT32_MIN/INT32_MAX 64-bit safe conversion");
			memset(&tctx, 0, sizeof(tctx));
			pthread_mutex_init(&tctx.mu, NULL);
			tctx.rl.window_sec = 500ULL;
			tctx.rl.limit = 10U;
			for (ti = 0; ti < 4; ti++)
				CHECK(pthread_create(&tids[ti], NULL, b3d_tsan_worker, &tctx) == 0,
				      "b3d tsan pthread_create");
			for (ti = 0; ti < 4; ti++)
				pthread_join(tids[ti], NULL);
			pthread_mutex_destroy(&tctx.mu);
			CHECK(tctx.ok_ops == 1600, "b3d 4-thread TSan stress 1600/1600 ops");
		}
	}

	/* K7-4: Native non-GKI Linux 7.x IOMMU alternatives (xring_iommu_dma + dksm_iommu)
	 *       and os_cpu_vip_sched arbitration + 4-thread TSan/ASan/LSan stress + fd_delta=0 */
	{
		int fd_before = -1, fd_after = -1;
		DIR *d = opendir("/proc/self/fd");

		if (d) {
			struct dirent *de;
			fd_before = 0;
			while ((de = readdir(d)) != NULL) {
				if (de->d_name[0] != '.')
					fd_before++;
			}
			closedir(d);
		}

		/* 1. xring_iommu_dma native 7.x lifecycle, ownership, domain switch & rollback */
		{
			struct xring_k7_dma_mgr mgr;
			struct xring_k7_dma_dev d_xring, d_foreign, d_ident;

			xring_k7_dma_mgr_reset(&mgr);
			/* Partial init rollback: PCI notifier fails -> platform notifier must unwind */
			CHECK(xring_k7_dma_mgr_init(&mgr, true, false) == -12 &&
			      !mgr.platform_nb_registered && mgr.init_refcnt == 0U,
			      "k7-4 smmu init platform failure leaves clean state");
			CHECK(xring_k7_dma_mgr_init(&mgr, false, true) == -12 &&
			      !mgr.platform_nb_registered && !mgr.pci_nb_registered && mgr.init_refcnt == 0U,
			      "k7-4 smmu init pci failure rolls back platform notifier");
			/* Nested refcounted init */
			CHECK(xring_k7_dma_mgr_init(&mgr, false, false) == 0 &&
			      xring_k7_dma_mgr_init(&mgr, false, false) == 0 &&
			      mgr.init_refcnt == 2U && mgr.platform_nb_registered && mgr.pci_nb_registered,
			      "k7-4 smmu nested init increments refcnt cleanly");

			memset(&d_xring, 0, sizeof(d_xring));
			d_xring.dev_id = 1ULL;
			d_xring.iommu_owner_id = XRING_K7_DMA_OWNER_XRING;
			d_xring.has_iommu_priv = true;
			d_xring.domain_type = XRING_K7_DOM_DMA;
			d_xring.dma_ops_tag = XRING_K7_DMA_OPS_DEFAULT;
			d_xring.dma_iommu = true;

			memset(&d_foreign, 0, sizeof(d_foreign));
			d_foreign.dev_id = 2ULL;
			d_foreign.iommu_owner_id = XRING_K7_DMA_OWNER_FOREIGN;
			d_foreign.has_iommu_priv = true;
			d_foreign.domain_type = XRING_K7_DOM_DMA;
			d_foreign.dma_ops_tag = XRING_K7_DMA_OPS_DEFAULT;
			d_foreign.dma_iommu = true;

			memset(&d_ident, 0, sizeof(d_ident));
			d_ident.dev_id = 3ULL;
			d_ident.iommu_owner_id = XRING_K7_DMA_OWNER_XRING;
			d_ident.has_iommu_priv = true;
			d_ident.domain_type = XRING_K7_DOM_IDENTITY;
			d_ident.dma_ops_tag = XRING_K7_DMA_OPS_DEFAULT;
			d_ident.dma_iommu = false;

			/* Foreign IOMMU & IDENTITY domain must NOT be hijacked */
			CHECK(xring_k7_dma_attach_dev(&mgr, &d_foreign) == 0 &&
			      d_foreign.dma_ops_tag == XRING_K7_DMA_OPS_DEFAULT &&
			      d_foreign.dma_iommu && mgr.tracked_count == 0U,
			      "k7-4 smmu foreign IOMMU device untouched");
			CHECK(xring_k7_dma_attach_dev(&mgr, &d_ident) == 0 &&
			      d_ident.dma_ops_tag == XRING_K7_DMA_OPS_DEFAULT &&
			      mgr.tracked_count == 0U,
			      "k7-4 smmu IDENTITY domain device untouched");

			/* probe_finalize attaches XRING DMA ops and clears dma_iommu=false */
			CHECK(xring_k7_dma_attach_dev(&mgr, &d_xring) == 0 &&
			      d_xring.dma_ops_tag == XRING_K7_DMA_OPS_XRING &&
			      !d_xring.dma_iommu && mgr.tracked_count == 1U &&
			      mgr.attach_new_count == 1U,
			      "k7-4 smmu probe_finalize sets xring dma_ops & clears dma_iommu");

			/* Duplicate BUS_NOTIFY_BIND/BOUND re-asserts without duplicate tracking or clobbering saved ops */
			d_xring.dma_iommu = true; /* simulate kernel re-setting dma_iommu */
			CHECK(xring_k7_dma_bus_notify(&mgr, XRING_K7_BUS_BIND_DRIVER, &d_xring) == 0 &&
			      xring_k7_dma_bus_notify(&mgr, XRING_K7_BUS_BOUND_DRIVER, &d_xring) == 0 &&
			      d_xring.dma_ops_tag == XRING_K7_DMA_OPS_XRING &&
			      !d_xring.dma_iommu && mgr.tracked_count == 1U &&
			      mgr.reassert_count == 2U,
			      "k7-4 smmu duplicate bus_notify re-asserts idempotently");

			/* Late domain switch DMA -> IDENTITY restores dma_ops AND keeps dma_iommu=false! */
			d_xring.domain_type = XRING_K7_DOM_IDENTITY;
			CHECK(xring_k7_dma_bus_notify(&mgr, XRING_K7_BUS_BIND_DRIVER, &d_xring) == 0 &&
			      d_xring.dma_ops_tag == XRING_K7_DMA_OPS_DEFAULT &&
			      !d_xring.dma_iommu && mgr.tracked_count == 0U,
			      "k7-4 smmu DMA->IDENTITY restores dma_ops & clears dma_iommu=false");

			/* Re-attach under DMA_FQ (kernel iommu_setup_dma_ops sets dma_iommu=true first),
			 * then first exit keeps refcnt=1, final exit restores dma_iommu=true on live DMA_FQ */
			d_xring.domain_type = XRING_K7_DOM_DMA_FQ;
			d_xring.dma_iommu = true;
			CHECK(xring_k7_dma_attach_dev(&mgr, &d_xring) == 0 &&
			      d_xring.dma_ops_tag == XRING_K7_DMA_OPS_XRING && !d_xring.dma_iommu,
			      "k7-4 smmu DMA_FQ re-attach succeeds");
			xring_k7_dma_mgr_exit(&mgr);
			CHECK(mgr.init_refcnt == 1U && mgr.tracked_count == 1U &&
			      d_xring.dma_ops_tag == XRING_K7_DMA_OPS_XRING,
			      "k7-4 smmu nested exit preserves active tracking until refcnt==0");
			xring_k7_dma_mgr_exit(&mgr);
			CHECK(mgr.init_refcnt == 0U && !mgr.active && !mgr.platform_nb_registered &&
			      !mgr.pci_nb_registered && mgr.tracked_count == 0U &&
			      d_xring.dma_ops_tag == XRING_K7_DMA_OPS_DEFAULT && d_xring.dma_iommu,
			      "k7-4 smmu final exit unregisters notifiers & restores live DMA_FQ device");
			/* Post-exit attach attempt must be rejected cleanly with zero leak */
			CHECK(xring_k7_dma_attach_dev(&mgr, &d_xring) == 0 &&
			      mgr.tracked_count == 0U &&
			      d_xring.dma_ops_tag == XRING_K7_DMA_OPS_DEFAULT,
			      "k7-4 smmu post-exit attach ignored with zero leak");
		}

		/* 2. dksm_iommu native 7.x kprobe sync-unlink, deferred work, 4-tuple ABA & leak-free deinit */
		{
			struct xring_k7_dksm_ctx dctx;
			struct xring_k7_dksm_dmabuf db1 = { 0xABCD0001ULL, 100ULL, 1001ULL, 1ULL, 4096U };
			struct xring_k7_dksm_dmabuf db1_aba = { 0xABCD0001ULL, 200ULL, 1002ULL, 1ULL, 8192U };
			/* Double-LIFO SLUB reuse: identical addr_key, file_id, ops_id, size, differing ONLY in monotonic ino! */
			struct xring_k7_dksm_dmabuf db1_lifo = { 0xABCD0001ULL, 200ULL, 1003ULL, 1ULL, 8192U };
			struct xring_k7_dksm_dmabuf db2 = { 0xABCD0002ULL, 101ULL, 1004ULL, 1ULL, 16384U };
			uint64_t iova1 = 0, iova1_dup = 0, iova1_new = 0, iova1_lifo = 0, iova2 = 0;

			/* Mode A: kprobe armed */
			xring_k7_dksm_init(&dctx, true);
			CHECK(xring_k7_dksm_map(&dctx, &db1, &iova1) == 0 &&
			      xring_k7_dksm_map(&dctx, &db1, &iova1_dup) == 0 &&
			      iova1 == iova1_dup && dctx.tree_count == 1U && dctx.live_allocs == 1U,
			      "k7-4 dksm map + cache hit preserves iova");
			CHECK(xring_k7_dksm_map(&dctx, &db2, &iova2) == 0 && dctx.tree_count == 2U,
			      "k7-4 dksm map second dmabuf");
			/* kprobe pre_handler synchronously unlinks db1 BEFORE kfree, defers destroy */
			CHECK(xring_k7_dksm_kprobe_release_pre(&dctx, db1.addr_key) &&
			      dctx.tree_count == 1U && dctx.reclaim_pending == 1U &&
			      dctx.live_allocs == 2U && dctx.kprobe_reclaims == 1ULL,
			      "k7-4 dksm kprobe pre_handler sync-unlinks & queues deferred reclaim");
			/* Same address recycled immediately BEFORE worker runs -> ZERO ABA collision! */
			CHECK(xring_k7_dksm_map(&dctx, &db1_aba, &iova1_new) == 0 &&
			      iova1_new != iova1 && dctx.tree_count == 2U && dctx.aba_evictions == 0ULL,
			      "k7-4 dksm recycled address immediately after kprobe unlink has zero ABA window");
			CHECK(xring_k7_dksm_reclaim_worker(&dctx) == 1U &&
			      dctx.reclaim_pending == 0U && dctx.live_allocs == 2U,
			      "k7-4 dksm deferred reclaim worker frees unlinked entry");
			/* Deinit drains remaining active tree entries with zero leaks & rejects late map with -ENODEV */
			xring_k7_dksm_deinit(&dctx);
			CHECK(!dctx.inited && !dctx.active && dctx.tree_count == 0U &&
			      dctx.reclaim_pending == 0U && dctx.live_allocs == 0U &&
			      !xring_k7_dksm_kprobe_release_pre(&dctx, db2.addr_key) &&
			      xring_k7_dksm_map(&dctx, &db2, &iova2) == -19,
			      "k7-4 dksm deinit drains all entries, blocks late kprobe & rejects late map -ENODEV");

			/* Mode B: !CONFIG_KPROBES 4-tuple ABA fallback (incl. double-LIFO same file/ops/size, diff ino) */
			xring_k7_dksm_init(&dctx, false);
			CHECK(xring_k7_dksm_map(&dctx, &db1, &iova1) == 0 &&
			      !xring_k7_dksm_kprobe_release_pre(&dctx, db1.addr_key) &&
			      dctx.tree_count == 1U,
			      "k7-4 dksm fallback mode ignores kprobe hook cleanly");
			CHECK(xring_k7_dksm_map(&dctx, &db1_aba, &iova1_new) == 0 &&
			      iova1_new != iova1 && dctx.aba_evictions == 1ULL &&
			      dctx.tree_count == 1U && dctx.live_allocs == 1U,
			      "k7-4 dksm fallback mode detects ABA (file/size mismatch), evicts & remaps");
			CHECK(xring_k7_dksm_map(&dctx, &db1_lifo, &iova1_lifo) == 0 &&
			      iova1_lifo != iova1_new && dctx.aba_evictions == 2ULL &&
			      dctx.tree_count == 1U && dctx.live_allocs == 1U,
			      "k7-4 dksm fallback mode catches double-LIFO SLUB reuse via monotonic inode i_ino");
			xring_k7_dksm_unmap(&dctx, db1_lifo.addr_key);
			xring_k7_dksm_unmap(&dctx, db1_lifo.addr_key); /* idempotent double-unmap */
			CHECK(dctx.tree_count == 0U && dctx.live_allocs == 0U,
			      "k7-4 dksm double-unmap idempotent");
			xring_k7_dksm_deinit(&dctx);
		}

		/* 3. os_cpu_vip_sched OS4-exact anti-starvation, optimistic_wait(256) & preempt-cpu arbitration */
		{
			uint32_t preempt_st[10] = { 0, 1, 2, 0, 1, 0, 0, 0, 0, 0 };

			CHECK(xring_vip_find_preempt_cpu(0x3FFU, preempt_st, 10) == 1 &&
			      xring_vip_find_preempt_cpu(0x004U, preempt_st, 10) == 2 &&
			      xring_vip_find_preempt_cpu(0x009U, preempt_st, 10) == -1,
			      "k7-4 os_cpu_vip_sched find_vip_preempt_cpu matches OS4 (any != VIP_PREEMPT_NONE incl. VIP)");
			CHECK(xring_vip_calc_wait_ns(100000000ULL, 40000000ULL, 45000000ULL, false, 0ULL) == 55000000ULL &&
			      xring_vip_calc_wait_ns(100000000ULL, 40000000ULL, 45000000ULL, true, 90000000ULL) == 0ULL &&
			      xring_vip_calc_wait_ns(100000000ULL, 40000000ULL, 45000000ULL, true, 99500000ULL) == 55000000ULL,
			      "k7-4 os_cpu_vip_sched wait_time & 1ms starve grace boundary");
			CHECK(xring_vip_should_yield_starved(50000001ULL, 2999999ULL,
							     XRING_VIP_DEFAULT_WAIT_THRES_NS,
							     XRING_VIP_DEFAULT_VIP_WAIT_THRES_NS) &&
			      !xring_vip_should_yield_starved(50000000ULL, 2999999ULL,
							      XRING_VIP_DEFAULT_WAIT_THRES_NS,
							      XRING_VIP_DEFAULT_VIP_WAIT_THRES_NS) &&
			      !xring_vip_should_yield_starved(60000000ULL, 3000000ULL,
							      XRING_VIP_DEFAULT_WAIT_THRES_NS,
							      XRING_VIP_DEFAULT_VIP_WAIT_THRES_NS),
			      "k7-4 os_cpu_vip_sched 50ms/3ms anti-starvation threshold boundaries");
			CHECK(xring_vip_optimistic_wait(255ULL, XRING_VIP_OPT_WAIT_UTIL_THRES) &&
			      !xring_vip_optimistic_wait(256ULL, XRING_VIP_OPT_WAIT_UTIL_THRES),
			      "k7-4 os_cpu_vip_sched optimistic_wait OS4 util<256 (<=255) boundary");
		}

		/* 4. 4-thread TSan + ASan/LSan concurrency stress for BOTH xring_iommu_dma & dksm_iommu */
		{
			struct k7_dma_tsan_ctx *dmac = (struct k7_dma_tsan_ctx *)calloc(1, sizeof(*dmac));
			struct k7_dksm_tsan_ctx *dkc = (struct k7_dksm_tsan_ctx *)calloc(1, sizeof(*dkc));
			struct k7_dma_worker_arg dwa[4];
			struct k7_dksm_worker_arg kwa[3];
			pthread_t dma_tids[4], dk_tids[3], dk_reclaim_tid;
			int ti;

			CHECK(dmac != NULL && dkc != NULL, "k7-4 tsan ctx alloc");
			if (dmac && dkc) {
				pthread_mutex_init(&dmac->mu, NULL);
				xring_k7_dma_mgr_reset(&dmac->mgr);
				CHECK(xring_k7_dma_mgr_init(&dmac->mgr, false, false) == 0, "k7-4 tsan dma init");
				for (ti = 0; ti < 16; ti++) {
					dmac->devs[ti].dev_id = (uint64_t)(ti + 1);
					dmac->devs[ti].iommu_owner_id = XRING_K7_DMA_OWNER_XRING;
					dmac->devs[ti].has_iommu_priv = true;
					dmac->devs[ti].domain_type = XRING_K7_DOM_DMA;
					dmac->devs[ti].dma_ops_tag = XRING_K7_DMA_OPS_DEFAULT;
					dmac->devs[ti].dma_iommu = true;
				}
				for (ti = 0; ti < 4; ti++) {
					dwa[ti].ctx = dmac;
					dwa[ti].tid = ti;
					CHECK(pthread_create(&dma_tids[ti], NULL, k7_dma_tsan_worker, &dwa[ti]) == 0,
					      "k7-4 dma tsan pthread_create");
				}
				for (ti = 0; ti < 4; ti++)
					pthread_join(dma_tids[ti], NULL);
				xring_k7_dma_mgr_exit(&dmac->mgr);
				CHECK(dmac->ok_ops == 1600 && dmac->mgr.tracked_count == 0U,
				      "k7-4 dma 4-thread TSan 1600/1600 ops & exit tracked==0");
				for (ti = 0; ti < 16; ti++) {
					bool expect_iommu = !dmac->removed[ti] &&
							    (dmac->devs[ti].domain_type == XRING_K7_DOM_DMA ||
							     dmac->devs[ti].domain_type == XRING_K7_DOM_DMA_FQ);
					CHECK(dmac->devs[ti].dma_ops_tag == XRING_K7_DMA_OPS_DEFAULT &&
					      dmac->devs[ti].dma_iommu == expect_iommu,
					      "k7-4 dma exit restored device dma_ops & domain-consistent dma_iommu");
				}
				pthread_mutex_destroy(&dmac->mu);

				/* dksm_iommu 3 map/release producers + 1 async reclaim worker under TSan */
				pthread_mutex_init(&dkc->mu, NULL);
				xring_k7_dksm_init(&dkc->ctx, true);
				CHECK(pthread_create(&dk_reclaim_tid, NULL, k7_dksm_reclaim_bg_worker, dkc) == 0,
				      "k7-4 dksm reclaim worker create");
				for (ti = 0; ti < 3; ti++) {
					kwa[ti].c = dkc;
					kwa[ti].tid = ti;
					CHECK(pthread_create(&dk_tids[ti], NULL, k7_dksm_map_release_worker, &kwa[ti]) == 0,
					      "k7-4 dksm producer create");
				}
				for (ti = 0; ti < 3; ti++)
					pthread_join(dk_tids[ti], NULL);
				pthread_mutex_lock(&dkc->mu);
				dkc->stop = 1;
				pthread_mutex_unlock(&dkc->mu);
				pthread_join(dk_reclaim_tid, NULL);
				xring_k7_dksm_deinit(&dkc->ctx);
				CHECK(dkc->map_ok == 900 && dkc->rel_ok == 900 &&
				      dkc->ctx.live_allocs == 0U && dkc->ctx.tree_count == 0U &&
				      dkc->ctx.reclaim_pending == 0U,
				      "k7-4 dksm 4-thread TSan 900/900 map+release & zero-leak deinit");
				pthread_mutex_destroy(&dkc->mu);
			}
			free(dmac);
			free(dkc);
		}

		d = opendir("/proc/self/fd");
		if (d) {
			struct dirent *de;
			fd_after = 0;
			while ((de = readdir(d)) != NULL) {
				if (de->d_name[0] != '.')
					fd_after++;
			}
			closedir(d);
		}
		CHECK(fd_before >= 0 && fd_after == fd_before,
		      "k7-4 host suite fd_delta == 0");
	}

	printf("L1_HOST_SUITE_SUMMARY passed=%d failed=%d\n", g_passed, g_failed);
	return (g_failed == 0) ? 0 : 1;
}
