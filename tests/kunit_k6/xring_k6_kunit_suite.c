// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux KUnit Test Suite for XRING O1 K-6 Batch Drivers
 * (Display, SensorHub, USB/DP/Redriver, Tail & Thermal).
 *
 * Emits standard KTAP v1 results (pass:5 fail:0 skip:0 total:5) inside
 * 4-core SMP QEMU Linux 6.18.32-4k with synchronous MTE KASAN + KCFI.
 */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "xring_o1_abi_contracts.h"
#include "xring_protocol_codecs.h"
#include "xring_k6_logic.h"

static void xring_k6_kunit_drm_abi_test(struct kunit *test)
{
	struct xring_plane_ext_state pst = { 0 };
	struct xring_crtc_ext_state cst = { 0 };
	struct xring_dpu_cmdlist_decoded dec;
	struct xring_dpu_debug_ctrl dctrl = { 0 };
	struct xring_dpu_hw_cap_entry caps[3];
	struct xring_dpu_hw_blk_info binfo = { 0 };
	struct xring_mi_disp_dp_in_req dpin = { 0 };
	u32 copy_cnt = 0;

	KUNIT_EXPECT_EQ(test, sizeof(struct xring_plane_ext_state), (size_t)16);
	KUNIT_EXPECT_EQ(test, sizeof(struct xring_crtc_ext_state), (size_t)72);
	KUNIT_EXPECT_EQ(test, sizeof(struct xring_dpu_source_split), (size_t)24);
	KUNIT_EXPECT_EQ(test, sizeof(struct xring_dpu_hw_cap_entry), (size_t)56);
	KUNIT_EXPECT_EQ(test, sizeof(struct xring_dpu_fence_create_arg), (size_t)32);
	KUNIT_EXPECT_EQ(test, sizeof(struct xring_dpu_fence_signal_arg), (size_t)24);
	KUNIT_EXPECT_EQ(test, sizeof(struct xring_mi_disp_dp_in_req), (size_t)16);

	pst.layer_side = 2U;
	pst.extender_mode = 3U;
	pst.axi_id = 3U; /* RDMA_AXI_DEFAULT */
	pst.stripe_count = 8U;
	pst.source_split_en = 1U;
	pst.protected_en = 0U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_plane_ext(&pst), 0);
	pst.axi_id = 4U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_plane_ext(&pst), -EINVAL);
	pst.axi_id = 0U;
	pst.stripe_count = 17U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_plane_ext(&pst), -ERANGE);

	cst.mixer_type = 2U;
	cst.keep_power_on = 1U;
	cst.lm_width = 1440U;
	cst.lm_height = 3200U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_crtc_ext(&cst), 0);
	cst.lm_width = 8000U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_crtc_ext(&cst), -ERANGE);

	KUNIT_EXPECT_EQ(test, xring_k6_drm_decode_cmdlist_node(0x7B01000012345678ULL, &dec), 0);
	KUNIT_EXPECT_TRUE(test, dec.is_user_handle);
	KUNIT_EXPECT_EQ(test, xring_k6_drm_decode_cmdlist_node(0x0000000700000001ULL, &dec), 0);
	KUNIT_EXPECT_FALSE(test, dec.is_user_handle);
	KUNIT_EXPECT_EQ(test, dec.rch_id, (u8)7U);
	KUNIT_EXPECT_EQ(test, xring_k6_drm_decode_cmdlist_node(0x0000000A00000001ULL, &dec), -ERANGE);

	dctrl.type = 0x10U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_debug_ctrl(&dctrl), 0);
	dctrl.type = 0x11U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_debug_ctrl(&dctrl), -EINVAL);

	memset(caps, 0, sizeof(caps));
	caps[0].blk_count = 10U;
	caps[1].blk_count = 3U;
	caps[2].blk_count = 2U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_sum_hw_blk_num(caps, 3U), 15U);

	binfo.count = 8U;
	binfo.user_ptr = 0x10000ULL;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_hw_blk_info(&binfo, 5U, &copy_cnt), 0);
	KUNIT_EXPECT_EQ(test, copy_cnt, 5U);
	binfo.count = 129U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_hw_blk_info(&binfo, 5U, &copy_cnt), -ERANGE);

	dpin.disp_id = 0U;
	dpin.state = 1U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_dp_in_req(&dpin, false), -ENODEV);
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_dp_in_req(&dpin, true), 0);
	dpin.disp_id = 2U;
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_dp_in_req(&dpin, true), -EINVAL);

	KUNIT_EXPECT_EQ(test, xring_k6_drm_parse_esd_mode("err_int"), (int)XRING_DSI_ESD_ERR_INT);
	KUNIT_EXPECT_EQ(test, xring_k6_drm_parse_esd_mode("err_int_and_reg_read"),
			(int)XRING_DSI_ESD_ERR_INT_AND_READ);
	KUNIT_EXPECT_EQ(test, xring_k6_drm_parse_esd_mode("bogus"), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_frame_power(0x3U, 120U, 120U), 0);
	KUNIT_EXPECT_EQ(test, xring_k6_drm_validate_frame_power(0x100U, 120U, 120U), -EINVAL);
}

static void xring_k6_kunit_shub_firq_test(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, sizeof(struct xring_shub_shm_manager), (size_t)64);
	KUNIT_EXPECT_EQ(test, sizeof(struct xring_shub_shm_pkt_hdr), (size_t)32);

	KUNIT_EXPECT_EQ(test, xring_k6_shub_parse_chip_name("xring_o1"), (int)XRING_SHUB_CHIP_O1);
	KUNIT_EXPECT_EQ(test, xring_k6_shub_parse_chip_name("xring_o3"), (int)XRING_SHUB_CHIP_O3);
	KUNIT_EXPECT_EQ(test, xring_k6_shub_parse_chip_name("xring"), (int)XRING_SHUB_CHIP_UNKNOWN);
	KUNIT_EXPECT_EQ(test, xring_k6_shub_parse_chip_name(NULL), (int)XRING_SHUB_CHIP_UNKNOWN);

	KUNIT_EXPECT_EQ(test, xring_k6_firq_validate_chan(0, 8), 0);
	KUNIT_EXPECT_EQ(test, xring_k6_firq_validate_chan(15, 16), 0);
	KUNIT_EXPECT_EQ(test, xring_k6_firq_validate_chan(8, 8), -ERANGE);
	KUNIT_EXPECT_EQ(test, xring_k6_firq_validate_chan(-1, 8), -ERANGE);
	KUNIT_EXPECT_EQ(test, xring_k6_firq_validate_chan(0, 0), -ENODEV);
	KUNIT_EXPECT_EQ(test, xring_k6_firq_validate_chan(0, 17), -ENODEV);

	KUNIT_EXPECT_EQ(test, xring_k6_firq_clear_mask(0), 0x00010000U);
	KUNIT_EXPECT_EQ(test, xring_k6_firq_clear_mask(15), 0x80000000U);
	KUNIT_EXPECT_EQ(test, xring_k6_firq_clear_mask(16), 0U);
	KUNIT_EXPECT_EQ(test, xring_k6_firq_clear_mask(-1), 0U);
}

static void xring_k6_kunit_shub_shm_ring_test(struct kunit *test)
{
	struct xring_shub_ring ring;
	struct xring_shub_shm_pkt_hdr bad_hdr;
	struct xring_shub_shm_manager *mgr;
	u8 *shm;
	u8 *tx;
	u8 *rx;
	u32 out_len = 0, out_seq = 0;
	int i;

	shm = kunit_kzalloc(test, XRING_SHUB_SHM_SIZE, GFP_KERNEL);
	tx = kunit_kzalloc(test, 1024U, GFP_KERNEL);
	rx = kunit_kzalloc(test, 1024U, GFP_KERNEL);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, shm);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, tx);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, rx);
	KUNIT_ASSERT_EQ(test, xring_shub_ring_init(&ring, shm, XRING_SHUB_SHM_SIZE, true), 0);

	/* Push & pop 40 packets of 1000 bytes to force multiple 0xFF1234EE wraps */
	for (i = 0; i < 40; i++) {
		memset(tx, (u8)(0x30 + (i & 0x3f)), 1000);
		KUNIT_ASSERT_EQ(test, xring_shub_ring_push(&ring, tx, 1000U, (u32)(100 + i)), 0);
		KUNIT_ASSERT_EQ(test, xring_shub_ring_pop(&ring, rx, 1024U, &out_len, &out_seq), 0);
		KUNIT_EXPECT_EQ(test, out_len, 1000U);
		KUNIT_EXPECT_EQ(test, out_seq, (u32)(100 + i));
		KUNIT_EXPECT_EQ(test, memcmp(tx, rx, 1000), 0);
	}

	/* Small output buffer -> -ENOMEM without dropping packet */
	memset(tx, 0xA5, 64);
	KUNIT_ASSERT_EQ(test, xring_shub_ring_push(&ring, tx, 64U, 999U), 0);
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, rx, 32U, &out_len, &out_seq), -ENOMEM);
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, rx, 64U, &out_len, &out_seq), 0);
	KUNIT_EXPECT_EQ(test, out_seq, 999U);

	/* Bad magic packet must be drained cleanly and leave ring empty */
	KUNIT_ASSERT_EQ(test, xring_shub_ring_push(&ring, tx, 16U, 1U), 0);
	mgr = (struct xring_shub_shm_manager *)shm;
	memset(&bad_hdr, 0, sizeof(bad_hdr));
	bad_hdr.magic = 0xDEADBEEFU;
	bad_hdr.data_len = 16U;
	memcpy(shm + XRING_SHUB_SHM_HDR_SIZE + mgr->read_pos, &bad_hdr, sizeof(bad_hdr));
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, rx, 1024U, &out_len, &out_seq), -EIO);
	KUNIT_EXPECT_EQ(test, xring_shub_ring_pop(&ring, rx, 1024U, &out_len, &out_seq), -ENODATA);

	/* Oversized payload rejected with -ENOMEM */
	KUNIT_EXPECT_EQ(test, xring_shub_ring_push(&ring, tx, XRING_SHUB_SHM_DATA_CAP, 2U), -ENOMEM);
}

static void xring_k6_kunit_usb_redriver_pd_test(struct kunit *test)
{
	static const u32 good_pairs[] = { 0x12U, 0x04U, 0x34U, 0x09U };
	static const u32 odd_pairs[] = { 0x12U, 0x04U, 0x34U };
	static const u32 bad_reg[] = { 0x12U, 0x18U };
	struct xring_ps5169_sm sm = { 0 };
	bool flag = false;
	u8 dp_conn = 0;

	KUNIT_EXPECT_EQ(test, xring_k6_usb_suspend_late_check(0U), 0);
	KUNIT_EXPECT_EQ(test, xring_k6_usb_suspend_late_check(1U), -EBUSY);
	KUNIT_EXPECT_EQ(test, xring_k6_usb_lpmode_plan(XRING_USB_FLAG_GLOBAL_VOTE, 0U),
			(int)XRING_USB_LP_ACT_UNVOTE);
	KUNIT_EXPECT_EQ(test, xring_k6_usb_lpmode_plan(0U, XRING_USB_LP_STATE_L1),
			(int)XRING_USB_LP_ACT_MEM_SDDS);
	KUNIT_EXPECT_EQ(test, xring_k6_usb_lpmode_plan(0U, XRING_USB_LP_STATE_STANDBY),
			(int)XRING_USB_LP_ACT_STANDBY_SDDS);
	KUNIT_EXPECT_EQ(test, xring_k6_usb_lpmode_plan(0U, 9U), -EINVAL);

	KUNIT_EXPECT_EQ(test, xring_k6_repeater_validate_pairs(good_pairs, 4, 0x17U), 0);
	KUNIT_EXPECT_EQ(test, xring_k6_repeater_validate_pairs(odd_pairs, 3, 0x17U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k6_repeater_validate_pairs(bad_reg, 2, 0x17U), -ERANGE);

	/* PS5169 Fail-Closed when absent */
	KUNIT_EXPECT_EQ(test, xring_k6_ps5169_notify_usb_dev(&sm, 0U), -ENODEV);
	sm.present = true;
	KUNIT_EXPECT_EQ(test, xring_k6_ps5169_notify_usb_dev(&sm, 1U), 0);
	KUNIT_EXPECT_EQ(test, sm.op_mode, (u32)XRING_PS5169_MODE_USB);
	KUNIT_EXPECT_EQ(test, xring_k6_ps5169_gadget_bind(&sm, &flag), 0);
	KUNIT_EXPECT_TRUE(test, flag);
	KUNIT_EXPECT_TRUE(test, sm.enabled);
	KUNIT_EXPECT_EQ(test, xring_k6_ps5169_gadget_unbind(&sm, &flag), 0);
	KUNIT_EXPECT_TRUE(test, flag);
	KUNIT_EXPECT_FALSE(test, sm.enabled);
	KUNIT_EXPECT_EQ(test, xring_k6_ps5169_notify_usb_dev(&sm, 2U), -EINVAL);

	/* PD DP connect event 0x0b filter */
	KUNIT_EXPECT_EQ(test, xring_k6_pd_dp_connect_event(0x0AU, 1, &dp_conn), 0);
	KUNIT_EXPECT_EQ(test, dp_conn, (u8)0U);
	KUNIT_EXPECT_EQ(test, xring_k6_pd_dp_connect_event(0x0BU, 1, &dp_conn), 0);
	KUNIT_EXPECT_EQ(test, dp_conn, (u8)1U);
	KUNIT_EXPECT_EQ(test, xring_k6_pd_dp_connect_event(0x0BU, 0, &dp_conn), 0);
	KUNIT_EXPECT_EQ(test, dp_conn, (u8)0U);
}

static void xring_k6_kunit_tail_npu_hpc_thermal_test(struct kunit *test)
{
	struct xring_npu_profile_info pi = { 0 };
	struct xring_npu_usage_shm shm = { 0 };
	struct xring_ipa_cdev_limits lim = { 0 };
	u32 cnt = 0, freqs[XRING_NPU_USAGE_MAX_OPPS] = { 0 };
	u64 ms[XRING_NPU_USAGE_MAX_OPPS] = { 0 };

	KUNIT_EXPECT_EQ(test, xring_k6_npu_decode_profile(0, 3, 1, 7, 0x15, &pi), 0);
	KUNIT_EXPECT_EQ(test, pi.cur_profile, 3U);
	KUNIT_EXPECT_EQ(test, pi.vote_mask, 0x15U);
	KUNIT_EXPECT_EQ(test, xring_k6_npu_decode_profile(1, 0, 0, 0, 0, &pi), -ECOMM);

	/* Exact overflow-safe remainder check on ticks > U64_MAX/1000 */
	KUNIT_EXPECT_EQ(test, xring_k6_npu_ticks_to_ms(2730375ULL * 5ULL), 5000ULL);
	KUNIT_EXPECT_GT(test, xring_k6_npu_ticks_to_ms(0xFFFFFFFFFFFFFFFFULL), 0ULL);

	shm.count = 2U;
	shm.freqs[0] = 400000U;
	shm.freqs[1] = 960000U;
	shm.ticks[0] = 2730375ULL;
	shm.ticks[1] = 5460750ULL;
	KUNIT_EXPECT_EQ(test, xring_k6_npu_parse_usage_shm((const u8 *)&shm, sizeof(shm),
							   &cnt, freqs, ms), 0);
	KUNIT_EXPECT_EQ(test, cnt, 2U);
	KUNIT_EXPECT_EQ(test, freqs[1], 960000U);
	KUNIT_EXPECT_EQ(test, ms[1], 2000ULL);
	shm.count = 9U;
	KUNIT_EXPECT_EQ(test, xring_k6_npu_parse_usage_shm((const u8 *)&shm, sizeof(shm),
							   &cnt, freqs, ms), -EIO);

	KUNIT_EXPECT_EQ(test, xring_k6_hpc_encode_npu_status(2U), 0x000C0008U);
	KUNIT_EXPECT_TRUE(test, xring_k6_hpc_can_powerup(0x0U));
	KUNIT_EXPECT_TRUE(test, xring_k6_hpc_can_powerdown(0x4U));
	KUNIT_EXPECT_FALSE(test, xring_k6_hpc_can_powerup(0x8U));

	KUNIT_EXPECT_EQ(test, xring_k6_thermal_parse_ipa_limits(
			"cpu0:1800 cpu2:2400 cpu4:2900 cpu8:3900 gpu:1400\n", &lim), 0);
	KUNIT_EXPECT_EQ(test, lim.cpu8, 3900U);
	KUNIT_EXPECT_EQ(test, lim.gpu, 1400U);
	KUNIT_EXPECT_EQ(test, xring_k6_thermal_parse_ipa_limits("cpu0:1 trailing", &lim), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k6_thermal_parse_ipa_limits(
			"cpu0:4294967296 cpu2:0 cpu4:0 cpu8:0 gpu:0", &lim), -ERANGE);
}

static void xring_k6_kunit_cmdlist_wfd_test(struct kunit *test)
{
	u32 align = 0U;
	u32 cursor = 0U;
	u32 tlb_words[4] = { 0 };
	int idx = -1;

	KUNIT_EXPECT_EQ(test, xring_k6_cmdlist_validate_dt("dpu", 0xE7000000ULL, 0x5A000U, 13U, 0U, &align), 0);
	KUNIT_EXPECT_EQ(test, align, 16U);
	KUNIT_EXPECT_EQ(test, xring_k6_cmdlist_validate_offsets(0x5A000U, 0x500U, 0x3C0U), 0);
	KUNIT_EXPECT_EQ(test, xring_k6_cmdlist_validate_offsets(0x5A000U, 0x5A000U, 0x3C0U), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k6_cmdlist_validate_dt("veu", 0xE7200000ULL, 0x4000U, 1U, 32U, &align), 0);
	KUNIT_EXPECT_EQ(test, align, 32U);
	KUNIT_EXPECT_EQ(test, xring_k6_cmdlist_validate_dt("bad", 0xE7000000ULL, 0x1000U, 1U, 0U, &align), -EINVAL);
	KUNIT_EXPECT_EQ(test, xring_k6_cmdlist_validate_dt("dpu", 0xE7000000ULL, 0x5A000U, 0U, 0U, &align), -EINVAL);

	KUNIT_EXPECT_EQ(test, xring_k6_wfd_event_slot(true), 0U);
	KUNIT_EXPECT_EQ(test, xring_k6_wfd_event_slot(false), 1U);
	KUNIT_EXPECT_EQ(test, xring_k6_wfd_event_dispatch_slot(XRING_K6_XPLAYER_EVENT_VSYNC), 1U);
	KUNIT_EXPECT_EQ(test, xring_k6_wfd_event_dispatch_slot(XRING_K6_XPLAYER_EVENT_FRM_DONE), 0U);
	KUNIT_EXPECT_EQ(test, xring_k6_wfd_tlb_word0(), ((0xC104U >> 2) | (0xFFFU << 19)));
	KUNIT_EXPECT_EQ(test, xring_k6_wfd_encode_tlb_words(0x0000000812345000ULL, tlb_words), 0);
	KUNIT_EXPECT_EQ(test, tlb_words[1], 0x12345000U);
	KUNIT_EXPECT_EQ(test, tlb_words[2], 0x00000008U);
	KUNIT_EXPECT_EQ(test, tlb_words[3], 0x12345000U);
	KUNIT_EXPECT_EQ(test, xring_k6_wfd_next_tlb_index(&cursor, &idx), 0);
	KUNIT_EXPECT_EQ(test, idx, 0);
	KUNIT_EXPECT_EQ(test, xring_k6_wfd_next_tlb_index(&cursor, &idx), 0);
	KUNIT_EXPECT_EQ(test, idx, 1);
	KUNIT_EXPECT_EQ(test, xring_k6_wfd_next_tlb_index(&cursor, &idx), 0);
	KUNIT_EXPECT_EQ(test, idx, 2);
	KUNIT_EXPECT_EQ(test, xring_k6_wfd_next_tlb_index(&cursor, &idx), 0);
	KUNIT_EXPECT_EQ(test, idx, 0);
}

static void xring_k6_kunit_xplayer_lifecycle_test(struct kunit *test)
{
	struct xring_k6_xplayer_fifo_model fifo;
	struct xring_k6_xplayer_dmabuf_ref bufs[XRING_K6_XPLAYER_MAX_ENTRIES + 1];
	struct xring_k6_xplayer_fifo_entry ent;
	u32 i;

	memset(&fifo, 0, sizeof(fifo));
	xring_k6_xplayer_buf_init(&bufs[0]);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_enqueue_slice(&fifo, &bufs[0]), -EINVAL);
	KUNIT_EXPECT_EQ(test, bufs[0].refcnt, 1);
	KUNIT_EXPECT_FALSE(test, bufs[0].uaf);

	xring_k6_xplayer_fifo_init(&fifo);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_enqueue_slice(&fifo, &bufs[0]), 0);
	KUNIT_EXPECT_EQ(test, bufs[0].refcnt, 2);
	xring_k6_xplayer_buf_put(&bufs[0]);
	KUNIT_EXPECT_EQ(test, bufs[0].refcnt, 1);
	KUNIT_EXPECT_FALSE(test, bufs[0].freed);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_read_consume(&fifo, true, &ent), 1);
	KUNIT_EXPECT_PTR_EQ(test, ent.buf, &bufs[0]);
	KUNIT_EXPECT_EQ(test, bufs[0].refcnt, 1);
	xring_k6_xplayer_buf_put(&bufs[0]);
	KUNIT_EXPECT_TRUE(test, bufs[0].freed);
	KUNIT_EXPECT_FALSE(test, bufs[0].uaf);

	/* fd allocation failure releases enqueued ref cleanly */
	xring_k6_xplayer_buf_init(&bufs[1]);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_enqueue_slice(&fifo, &bufs[1]), 0);
	xring_k6_xplayer_buf_put(&bufs[1]);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_read_consume(&fifo, false, &ent), -EMFILE);
	KUNIT_EXPECT_EQ(test, bufs[1].refcnt, 0);
	KUNIT_EXPECT_TRUE(test, bufs[1].freed);

	/* Fill 24 slices + 1 event = 1000B/1024B -> 26th rejected on 24B tail & ref put */
	for (i = 0; i < XRING_K6_XPLAYER_MAX_ENTRIES - 1U; i++) {
		xring_k6_xplayer_buf_init(&bufs[i]);
		KUNIT_ASSERT_EQ(test, xring_k6_xplayer_enqueue_slice(&fifo, &bufs[i]), 0);
		xring_k6_xplayer_buf_put(&bufs[i]);
	}
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_enqueue_event(&fifo, XRING_K6_XPLAYER_EVENT_FRM_DONE), 0);
	xring_k6_xplayer_buf_init(&bufs[XRING_K6_XPLAYER_MAX_ENTRIES]);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_enqueue_slice(&fifo, &bufs[XRING_K6_XPLAYER_MAX_ENTRIES]), -ENOSPC);
	KUNIT_EXPECT_EQ(test, bufs[XRING_K6_XPLAYER_MAX_ENTRIES].refcnt, 1);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_enqueue_event(&fifo, XRING_K6_XPLAYER_EVENT_VSYNC), -ENOSPC);

	/* deinit drains residual slice entries and skips event entry */
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_deinit_drain(&fifo), XRING_K6_XPLAYER_MAX_ENTRIES - 1U);
	KUNIT_EXPECT_EQ(test, fifo.count, 0U);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_deinit_drain(&fifo), 0U);
	for (i = 0; i < XRING_K6_XPLAYER_MAX_ENTRIES - 1U; i++) {
		KUNIT_EXPECT_EQ(test, bufs[i].refcnt, 0);
		KUNIT_EXPECT_TRUE(test, bufs[i].freed);
		KUNIT_EXPECT_FALSE(test, bufs[i].uaf);
	}

	/* remove teardown order closes concurrent open/reinit race */
	xring_k6_xplayer_fifo_init(&fifo);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_remove_order(&fifo, true, true), 0);
	KUNIT_EXPECT_TRUE(test, fifo.removing);
	xring_k6_xplayer_fifo_init(&fifo);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_remove_order(&fifo, false, true), -EBUSY);

	/* Cross-session stale ENC_SLICE rejected in EVENT-only session */
	xring_k6_xplayer_fifo_init(&fifo);
	(void)xring_k6_xplayer_deinit_drain(&fifo);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_slice_init_flags(&fifo, XRING_K6_XPLAYER_FLAG_EVENT), 0);
	xring_k6_xplayer_buf_init(&bufs[0]);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_enqueue_slice(&fifo, &bufs[0]), -EINVAL);
	KUNIT_EXPECT_EQ(test, bufs[0].refcnt, 1);

	/* Blocking empty read loops (-EAGAIN) instead of returning spurious EOF */
	xring_k6_xplayer_fifo_init(&fifo);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_read_blocking_step(&fifo, false, true, &ent), -EAGAIN);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_read_blocking_step(&fifo, true, true, &ent), 0);

	/* Unbind with active blocking reader: kref prevents UAF; devm_kzalloc triggers UAF */
	xring_k6_xplayer_fifo_init(&fifo);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_unbind_with_open_reader(&fifo, true), 0);
	KUNIT_EXPECT_TRUE(test, fifo.priv_freed);
	KUNIT_EXPECT_FALSE(test, fifo.priv_uaf);
	xring_k6_xplayer_fifo_init(&fifo);
	KUNIT_EXPECT_EQ(test, xring_k6_xplayer_unbind_with_open_reader(&fifo, false), -EFAULT);
	KUNIT_EXPECT_TRUE(test, fifo.priv_uaf);
}

static struct kunit_case xring_k6_kunit_cases[] = {
	KUNIT_CASE(xring_k6_kunit_drm_abi_test),
	KUNIT_CASE(xring_k6_kunit_shub_firq_test),
	KUNIT_CASE(xring_k6_kunit_shub_shm_ring_test),
	KUNIT_CASE(xring_k6_kunit_usb_redriver_pd_test),
	KUNIT_CASE(xring_k6_kunit_tail_npu_hpc_thermal_test),
	KUNIT_CASE(xring_k6_kunit_cmdlist_wfd_test),
	KUNIT_CASE(xring_k6_kunit_xplayer_lifecycle_test),
	{}
};

static struct kunit_suite xring_k6_kunit_suite = {
	.name = "xring_k6_logic",
	.test_cases = xring_k6_kunit_cases,
};

kunit_test_suite(xring_k6_kunit_suite);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Native KUnit suite for XRING O1 K-6 drivers");
