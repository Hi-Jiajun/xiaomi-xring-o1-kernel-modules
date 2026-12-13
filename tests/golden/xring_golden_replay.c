/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * L3 Deterministic Binary Golden-Vector Replay CLI
 *
 * Consumes binary golden fixtures (PM SHM 10 KB, SensorHub 32 KiB ring,
 * VPU 0x1fc000+0x4d4 bus-fault pool, UFS 4.0 FBO DESC 0x0A) and emits
 * canonical JSON summaries for 0-byte-drift verification.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xring_o1_abi_contracts.h"
#include "xring_protocol_codecs.h"
#include "xring_k3_logic.h"
#include "xring_k4_logic.h"
#include "xring_k5_logic.h"
#include "xring_k6_logic.h"

static u8 *read_file_all(const char *path, size_t *out_len)
{
	FILE *fp = fopen(path, "rb");
	long sz;
	u8 *buf;

	if (!fp)
		return NULL;
	if (fseek(fp, 0, SEEK_END) != 0) {
		fclose(fp);
		return NULL;
	}
	sz = ftell(fp);
	if (sz < 0 || fseek(fp, 0, SEEK_SET) != 0) {
		fclose(fp);
		return NULL;
	}
	buf = (u8 *)malloc((size_t)sz + 1);
	if (!buf) {
		fclose(fp);
		return NULL;
	}
	if (sz > 0 && fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
		free(buf);
		fclose(fp);
		return NULL;
	}
	fclose(fp);
	*out_len = (size_t)sz;
	return buf;
}

static int cmd_pm_shm(const char *path, u64 now_cnt)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_pm_shm_summary sum;
	int rc;

	if (!buf)
		return 2;
	memset(&sum, 0, sizeof(sum));
	rc = xring_sys_pm_parse_shm(buf, len, now_cnt, &sum);
	free(buf);
	printf("{\"rc\":%d,\"active_stages\":%u,\"subsys0_dur\":%llu,\"subsys1_dur\":%llu,"
	       "\"pending_votes\":%u,\"enter_cnt\":%u,\"sw_wksrc\":%u,\"wksrc0_cur\":%u,\"wksrc0_cnt\":%u,"
	       "\"ipc_wk\":%u,\"gpio_wk\":%u,"
	       "\"last_ipc_subsys\":%u,\"last_ipc_id\":%u,\"last_gpio_subsys\":%u,\"last_gpio_id\":%u}\n",
	       rc, sum.active_stages,
	       (unsigned long long)sum.subsys_total_dur[0],
	       (unsigned long long)sum.subsys_total_dur[1],
	       sum.pending_vote_states, sum.total_enter_cnt,
	       sum.total_sw_wksrc, sum.wksrc_cur[0], sum.wksrc_total_cnt[0],
	       sum.total_ipc_wakeups, sum.total_gpio_wakeups,
	       sum.last_ipc_subsys, sum.last_ipc_id,
	       sum.last_gpio_subsys, sum.last_gpio_id);
	return 0;
}

static int cmd_shub_ring(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_shub_ring ring;
	u8 pkt[256];
	u32 plen = 0, pseq = 0;
	int count = 0;
	int last_rc = 0;
	u32 xor_acc = 0;

	if (!buf)
		return 2;
	if (xring_shub_ring_init(&ring, buf, len, false) != 0) {
		free(buf);
		return 3;
	}
	for (int iter = 0; iter < 64; iter++) {
		last_rc = xring_shub_ring_pop(&ring, pkt, sizeof(pkt), &plen, &pseq);
		if (last_rc == 0) {
			count++;
			xor_acc ^= pseq;
			for (u32 i = 0; i < plen; i++)
				xor_acc = (xor_acc * 33U) ^ pkt[i];
		} else {
			break;
		}
	}
	free(buf);
	printf("{\"popped\":%d,\"last_rc\":%d,\"checksum\":\"0x%08x\"}\n", count, last_rc, xor_acc);
	return 0;
}

static int cmd_vpu_heal(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	bool healed = false;
	u32 after = 0;
	int rc;

	if (!buf)
		return 2;
	rc = xring_vdec_heal_hw_build_id(buf, len, 0, XRING_VDEC_HW_BUILD_ID_VC9000D, &healed);
	if (rc == 0)
		memcpy(&after, buf + XRING_VDEC_STATUS_HW_BUILD_ID_OFF, sizeof(after));
	free(buf);
	printf("{\"rc\":%d,\"healed\":%s,\"after\":\"0x%04x\"}\n",
	       rc, healed ? "true" : "false", after);
	return 0;
}

static int cmd_ufs_fbo(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_ufs_fbo_desc d;
	u8 cdb_w[10], cdb_r[10];
	int rc;

	if (!buf)
		return 2;
	memset(&d, 0, sizeof(d));
	rc = xring_ufs_fbo_parse_desc(buf, len, &d);
	free(buf);
	if (rc == 0) {
		xring_ufs_fbo_build_cdb(XRING_UFS_SCSI_WRITE_BUFFER, 1, 4096, cdb_w);
		xring_ufs_fbo_build_cdb(XRING_UFS_SCSI_READ_BUFFER, 2, 512, cdb_r);
	}
	printf("{\"rc\":%d,\"version\":\"0x%04x\",\"lra\":%u,\"min_lrs\":%u,\"max_lrs\":%u,"
	       "\"rec_lrs\":%u,\"max_lrc\":%u,\"cdb_w0\":\"0x%02x\",\"cdb_r0\":\"0x%02x\"}\n",
	       rc, d.version, d.lra, d.min_lrs, d.max_lrs, d.rec_lrs, d.max_lrc,
	       rc == 0 ? cdb_w[0] : 0, rc == 0 ? cdb_r[0] : 0);
	return 0;
}

static int cmd_pm_shm_fmt(const char *path, u64 now_cnt)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	char *text;
	size_t written = 0U;
	int rc;

	if (!buf)
		return 2;
	text = (char *)malloc(16384U);
	if (!text) {
		free(buf);
		return 3;
	}
	memset(text, 0xA5, 16384U);
	rc = xring_sys_pm_format_shm(buf, len, now_cnt, NULL, text, 16384U, &written);
	free(buf);
	if (rc == 0) {
		int has_all_5 = (strstr(text, "[subsys 0:xctrl_cpu]") != NULL &&
				 strstr(text, "[subsys 1:shub]") != NULL &&
				 strstr(text, "[subsys 2:adsp]") != NULL &&
				 strstr(text, "[subsys 3:lpcore]") != NULL &&
				 strstr(text, "[subsys 4:xrse]") != NULL);
		int has_voters = (strstr(text, "sys_st: 2, vote bit: 0x15") != NULL &&
				  strstr(text, " -(bit0) voter:0") != NULL &&
				  strstr(text, " -(bit2) voter:2") != NULL &&
				  strstr(text, " -(bit4) voter:4") != NULL);
		int has_wksrc = (strstr(text, "cur wksrc:[7](14)") != NULL &&
				 strstr(text, "[ipc19] wakeup adsp") != NULL &&
				 strstr(text, "[gpio55] wakeup shub") != NULL &&
				 strstr(text, "ipc19(11)") != NULL &&
				 strstr(text, "gpio55(23)") != NULL);
		u32 fnv = 2166136261U;
		for (size_t i = 0; i < written; i++) {
			fnv ^= (u8)text[i];
			fnv *= 16777619U;
		}
		printf("{\"rc\":0,\"written\":%zu,\"all5_subsys\":%s,\"voters_ok\":%s,\"wksrc_ok\":%s,\"fnv1a\":\"0x%08x\"}\n",
		       written,
		       has_all_5 ? "true" : "false",
		       has_voters ? "true" : "false",
		       has_wksrc ? "true" : "false",
		       fnv);
	} else {
		int zeroed = (written == 0U && text[0] == '\0');
		printf("{\"rc\":%d,\"written\":%zu,\"zeroed\":%s}\n",
		       rc, written, zeroed ? "true" : "false");
	}
	free(text);
	return 0;
}

static int cmd_k4_mitee_meta(const char *path)
{
	size_t len = 0, plen = 0;
	u8 *buf = read_file_all(path, &len);
	u64 hlen = 0ULL;
	const char *hptr = NULL, *pptr = NULL;
	int rc;

	if (!buf)
		return 2;
	rc = xring_k4_mitee_unpack_ca_metadata(buf, len, &hlen, &hptr, &pptr, &plen);
	printf("{\"rc\":%d,\"hash_len\":%llu,\"has_hash\":%s,\"path_len\":%zu}\n",
	       rc, (unsigned long long)hlen, hptr ? "true" : "false", plen);
	free(buf);
	return 0;
}

static int cmd_k4_xrmem_args(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xr_dmabuf_helper_args_os4 a;
	u32 lo = 0U, hi = 0U;

	if (!buf)
		return 2;
	if (len != sizeof(a)) {
		free(buf);
		printf("{\"rc\":-22}\n");
		return 0;
	}
	memcpy(&a, buf, sizeof(a));
	free(buf);
	xring_k4_sfd_split(a.sfd, &lo, &hi);
	printf("{\"rc\":0,\"dmabuf_fd\":%d,\"sfd_lo\":\"0x%08x\",\"sfd_hi\":\"0x%08x\","
	       "\"header_size\":%lld,\"scene\":%u,\"action\":%u,\"size\":%u,\"file_fd\":%d,"
	       "\"offset\":%lld,\"ppos\":%lld,\"reserved\":\"0x%llx\"}\n",
	       a.dmabuf_fd, lo, hi, a.header_size, a.scene, a.action, a.size, a.file_fd,
	       a.offset, a.ppos, (unsigned long long)a.reserved);
	return 0;
}

static int cmd_k4_ufs_os4(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_k4_ufs_fbo_desc d;
	u8 cdb31[10] = { 0 }, cdb40[10] = { 0 };
	int rc;

	if (!buf)
		return 2;
	rc = xring_k4_ufs_parse_fbo_desc_os4(buf, len, &d);
	free(buf);
	if (rc == 0) {
		xring_k4_ufs_fbo_build_cdb(true, true, 0x001000U, cdb31);
		xring_k4_ufs_fbo_build_cdb(false, false, 0x000400U, cdb40);
	}
	printf("{\"rc\":%d,\"fbo_version\":\"0x%04x\",\"rec_lrs\":%u,\"max_lrs\":%u,"
	       "\"min_lrs\":%u,\"max_lrc\":%u,\"lra\":%u,\"m31\":\"0x%02x\",\"m40\":\"0x%02x\"}\n",
	       rc, d.fbo_version, d.rec_lrs, d.max_lrs, d.min_lrs, d.max_lrc, d.lra,
	       cdb31[1], cdb40[1]);
	return 0;
}

static int cmd_k4_fiemap(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_k4_fiemap_raw_ext exts[16];
	struct xring_k4_ufs_lba_range out[16];
	char hex[256] = { 0 };
	u32 n = 0U, ocnt = 0U;
	bool trunc = false;
	size_t hw = 0U;
	int rc;

	if (!buf)
		return 2;
	if (len == 0 || (len % 24U) != 0U || (len / 24U) > 16U) {
		free(buf);
		printf("{\"rc\":-22}\n");
		return 0;
	}
	n = (u32)(len / 24U);
	for (u32 i = 0U; i < n; i++) {
		u64 phys = 0ULL, elen = 0ULL, flags64 = 0ULL;
		memcpy(&phys, buf + i * 24U, 8U);
		memcpy(&elen, buf + i * 24U + 8U, 8U);
		memcpy(&flags64, buf + i * 24U + 16U, 8U);
		exts[i].logical = 0ULL;
		exts[i].physical = phys;
		exts[i].length = elen;
		exts[i].flags = (u32)flags64;
	}
	free(buf);
	rc = xring_k4_fiemap_coalesce_to_lba(exts, n, 4096U, 0x200ULL, 8U,
					     out, 16U, &ocnt, &trunc);
	if (rc == 0 && ocnt > 0U)
		rc = xring_k4_fiemap_format_hex_list(out, ocnt, hex, sizeof(hex), &hw);
	printf("{\"rc\":%d,\"ranges\":%u,\"truncated\":%s,\"hex\":\"%s\"}\n",
	       rc, ocnt, trunc ? "true" : "false", hex);
	return 0;
}

static int cmd_k5_vdec_tail(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_k5_vdec_bid_state st;
	u32 regbuf[1024];
	u32 main_off = XRING_K5_VDEC_MAIN_OFF_DEFAULT;
	u32 base_idx = main_off >> 2;
	int rc1, rc2;

	if (!buf)
		return 2;
	if (len != sizeof(regbuf)) {
		free(buf);
		printf("{\"rc\":-22}\n");
		return 0;
	}
	memcpy(regbuf, buf, sizeof(regbuf));
	free(buf);

	xring_k5_vdec_bid_init(&st);
	/* Simulate golden latch prior to bus fault */
	st.golden_hw_build_id = XRING_K5_VDEC_HW_BUILD_ID_VC9000D;
	st.golden_vcd_hwid = 0x90010002U;
	st.golden_valid = 1U;
	xring_k5_vdec_bid_mark_bus_err(&st);
	rc1 = xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
						  main_off, true, 0xffffffffU, 0xffffffffU);
	rc2 = xring_k5_vdec_bid_check_and_refresh(&st, regbuf, sizeof(regbuf),
						  main_off, true, 0x1fdeU, 0x90010002U);
	printf("{\"rc1\":%d,\"rc2\":%d,\"bad\":\"0x%x\",\"after\":\"0x%x\",\"dirty\":%u,\"recovers\":%llu}\n",
	       rc1, rc2, st.last_corrupted_bid,
	       regbuf[base_idx + XRING_K5_VDEC_HW_BUILD_ID_SWREG],
	       (unsigned)st.dirty, (unsigned long long)st.recover_count);
	return 0;
}

static int cmd_k5_venc_regwr(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_k5_vcmd_reg_wr_cfg cfg = { 0 };
	u32 sub = 0U;
	int rc;

	if (!buf)
		return 2;
	if (len != sizeof(cfg)) {
		free(buf);
		printf("{\"rc\":-22}\n");
		return 0;
	}
	memcpy(&cfg, buf, sizeof(cfg));
	free(buf);
	rc = xring_k5_venc_validate_reg_wr(&cfg, 256U, &sub);
	printf("{\"rc\":%d,\"submod\":%u,\"id\":%u,\"type\":%u,\"reg_num\":%u,\"reg_id\":%u}\n",
	       rc, sub, cfg.id, cfg.type, cfg.reg_num, cfg.reg_id);
	return 0;
}

static int cmd_k5_aud_cal39(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_k5_aud_cal_msg_39 msg = { 0 };
	struct xring_k5_aud_cal_msg_39 reenc = { 0 };
	int drift = 0;
	int rc;

	if (!buf)
		return 2;
	if (len != XRING_K5_AUD_MSG_CAL_LEN) {
		free(buf);
		printf("{\"rc\":-22}\n");
		return 0;
	}
	memcpy(&msg, buf, sizeof(msg));
	free(buf);
	s32 ct = (msg.hdr.cmd_id == 0x06U) ? 1 : 0;
	bool is_voice = (msg.hdr.func_id == 0x60U);
	rc = xring_k5_aud_encode_cal_msg39(msg.hdr.scene_id, msg.hdr.ins_id,
					   ct, &msg.info, is_voice, &reenc);
	if (rc == 0) {
		const u8 *a = (const u8 *)&msg;
		const u8 *b = (const u8 *)&reenc;
		for (size_t i = 0; i < sizeof(msg); i++)
			if (a[i] != b[i])
				drift++;
	}
	printf("{\"rc\":%d,\"len\":%u,\"cmd\":\"0x%02x\",\"func\":\"0x%02x\",\"drift\":%d}\n",
	       rc, (unsigned)msg.hdr.len, (unsigned)msg.hdr.cmd_id,
	       (unsigned)msg.hdr.func_id, drift);
	return 0;
}

static int cmd_k5_aud_frame(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_k5_aud_msg_hdr hdr = { 0 };

	if (!buf)
		return 2;
	if (len < sizeof(hdr)) {
		free(buf);
		printf("{\"rc\":-22}\n");
		return 0;
	}
	memcpy(&hdr, buf, sizeof(hdr));
	free(buf);
	int rc = (hdr.len == (u16)len) ? 0 : -22;
	printf("{\"rc\":%d,\"scene\":\"0x%02x\",\"cmd\":\"0x%02x\",\"func\":\"0x%02x\",\"len\":%u}\n",
	       rc, (unsigned)hdr.scene_id, (unsigned)hdr.cmd_id,
	       (unsigned)hdr.func_id, (unsigned)hdr.len);
	return 0;
}

static int cmd_k6_plane_ext(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_plane_ext_state st = { 0 };
	int rc;

	if (!buf)
		return 2;
	if (len != sizeof(st)) {
		free(buf);
		printf("{\"rc\":-22,\"len\":%zu}\n", len);
		return 0;
	}
	memcpy(&st, buf, sizeof(st));
	free(buf);
	rc = xring_k6_drm_validate_plane_ext(&st);
	printf("{\"rc\":%d,\"side\":%u,\"ext\":%u,\"axi\":%u,\"stripes\":%u,\"split\":%u,\"prot\":%u}\n",
	       rc, (unsigned)st.layer_side, (unsigned)st.extender_mode,
	       (unsigned)st.axi_id, (unsigned)st.stripe_count,
	       (unsigned)st.source_split_en, (unsigned)st.protected_en);
	return 0;
}

static int cmd_k6_crtc_ext(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_crtc_ext_state st = { 0 };
	int rc;

	if (!buf)
		return 2;
	if (len != sizeof(st)) {
		free(buf);
		printf("{\"rc\":-22,\"len\":%zu}\n", len);
		return 0;
	}
	memcpy(&st, buf, sizeof(st));
	free(buf);
	rc = xring_k6_drm_validate_crtc_ext(&st);
	printf("{\"rc\":%d,\"mixer\":%u,\"kpo\":%u,\"w\":%u,\"h\":%u}\n",
	       rc, (unsigned)st.mixer_type, (unsigned)st.keep_power_on,
	       (unsigned)st.lm_width, (unsigned)st.lm_height);
	return 0;
}

static int cmd_k6_npu_usage(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	u32 cnt = 0U, freqs[XRING_NPU_USAGE_MAX_OPPS] = { 0 };
	u64 ms[XRING_NPU_USAGE_MAX_OPPS] = { 0 };
	int rc;

	if (!buf)
		return 2;
	rc = xring_k6_npu_parse_usage_shm(buf, len, &cnt, freqs, ms);
	free(buf);
	printf("{\"rc\":%d,\"cnt\":%u,\"f0\":%u,\"ms0\":%llu,\"f1\":%u,\"ms1\":%llu}\n",
	       rc, (unsigned)cnt, (unsigned)freqs[0], (unsigned long long)ms[0],
	       (unsigned)freqs[1], (unsigned long long)ms[1]);
	return 0;
}

static int cmd_k6_shub_edge(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_shub_ring r;
	u8 small[4] = { 0 };
	u8 big[128] = { 0 };
	u32 olen = 0U, oseq = 0U;
	int rc_small, rc_big;

	if (!buf)
		return 2;
	if (xring_shub_ring_init(&r, buf, len, false) != 0) {
		free(buf);
		printf("{\"rc_small\":-22,\"rc_big\":-22}\n");
		return 0;
	}
	rc_small = xring_shub_ring_pop(&r, small, sizeof(small), &olen, &oseq);
	rc_big = xring_shub_ring_pop(&r, big, sizeof(big), &olen, &oseq);
	free(buf);
	printf("{\"rc_small\":%d,\"rc_big\":%d,\"len\":%u,\"seq\":%u}\n",
	       rc_small, rc_big, (unsigned)olen, (unsigned)oseq);
	return 0;
}

static int cmd_k6_ipa_limits(const char *path)
{
	size_t len = 0;
	u8 *buf = read_file_all(path, &len);
	struct xring_ipa_cdev_limits lim = { 0 };
	char *txt;
	int rc;

	if (!buf)
		return 2;
	txt = (char *)malloc(len + 1);
	if (!txt) {
		free(buf);
		return 2;
	}
	memcpy(txt, buf, len);
	txt[len] = '\0';
	free(buf);
	rc = xring_k6_thermal_parse_ipa_limits(txt, &lim);
	free(txt);
	printf("{\"rc\":%d,\"cpu0\":%u,\"cpu2\":%u,\"cpu4\":%u,\"cpu8\":%u,\"gpu\":%u}\n",
	       rc, (unsigned)lim.cpu0, (unsigned)lim.cpu2,
	       (unsigned)lim.cpu4, (unsigned)lim.cpu8, (unsigned)lim.gpu);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "Usage: %s <pm-shm|pm-shm-fmt|shub-ring|vpu-heal|ufs-fbo|k4-mitee-meta|k4-xrmem-args|k4-ufs-os4|k4-fiemap|k5-vdec-tail|k5-venc-regwr|k5-aud-cal39|k5-aud-frame> <bin-file> [now_cnt]\n", argv[0]);
		return 1;
	}
	if (strcmp(argv[1], "pm-shm") == 0) {
		u64 now_cnt = (argc >= 4) ? strtoull(argv[3], NULL, 0) : 0ULL;
		return cmd_pm_shm(argv[2], now_cnt);
	}
	if (strcmp(argv[1], "pm-shm-fmt") == 0) {
		u64 now_cnt = (argc >= 4) ? strtoull(argv[3], NULL, 0) : 0ULL;
		return cmd_pm_shm_fmt(argv[2], now_cnt);
	}
	if (strcmp(argv[1], "shub-ring") == 0)
		return cmd_shub_ring(argv[2]);
	if (strcmp(argv[1], "vpu-heal") == 0)
		return cmd_vpu_heal(argv[2]);
	if (strcmp(argv[1], "ufs-fbo") == 0)
		return cmd_ufs_fbo(argv[2]);
	if (strcmp(argv[1], "k4-mitee-meta") == 0)
		return cmd_k4_mitee_meta(argv[2]);
	if (strcmp(argv[1], "k4-xrmem-args") == 0)
		return cmd_k4_xrmem_args(argv[2]);
	if (strcmp(argv[1], "k4-ufs-os4") == 0)
		return cmd_k4_ufs_os4(argv[2]);
	if (strcmp(argv[1], "k4-fiemap") == 0)
		return cmd_k4_fiemap(argv[2]);
	if (strcmp(argv[1], "k5-vdec-tail") == 0)
		return cmd_k5_vdec_tail(argv[2]);
	if (strcmp(argv[1], "k5-venc-regwr") == 0)
		return cmd_k5_venc_regwr(argv[2]);
	if (strcmp(argv[1], "k5-aud-cal39") == 0)
		return cmd_k5_aud_cal39(argv[2]);
	if (strcmp(argv[1], "k5-aud-frame") == 0)
		return cmd_k5_aud_frame(argv[2]);
	if (strcmp(argv[1], "k6-plane-ext") == 0)
		return cmd_k6_plane_ext(argv[2]);
	if (strcmp(argv[1], "k6-crtc-ext") == 0)
		return cmd_k6_crtc_ext(argv[2]);
	if (strcmp(argv[1], "k6-npu-usage") == 0)
		return cmd_k6_npu_usage(argv[2]);
	if (strcmp(argv[1], "k6-shub-edge") == 0)
		return cmd_k6_shub_edge(argv[2]);
	if (strcmp(argv[1], "k6-ipa-limits") == 0)
		return cmd_k6_ipa_limits(argv[2]);
	return 1;
}
