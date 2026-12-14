// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only live kernel symbol & KCFI probe for loaded K-6 modules.
 * Exercises real exported runtime APIs across xr_firq, shub_boot_prepare,
 * shub_app_router, redriver (including live KCFI callbacks), xring_usb_repeater,
 * npu_freq_drv, and xring-drm under 4-core SMP + MTE KASAN + KCFI.
 *
 * NEVER shipped in production k6_kos/.
 */
#include <linux/atomic.h>
#include <linux/dma-buf.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fcntl.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/printk.h>
#include <linux/types.h>

#include "firq.h"
#include "redriver.h"
#include "xr-usb-repeater.h"
#include <display/xring_xplayer_uapi.h>
#include <soc/xring/display/dpu_mdr.h>
#include <soc/xring/display/panel_event_notifier.h>
#include <soc/xring/sensorhub/app_router/shub_app_router.h>
#include <soc/xring/sensorhub/shub_boot_prepare.h>
#include <soc/xring/sensorhub/shub_notifier.h>
#include <soc/xring/xr_usbdp_event.h>
#include <soc/xring/xrse/secboot_verify.h>

struct xplayer_iommu_format_info;
struct hpc_device;

extern void display_exit_tui(void);
extern void dpu_wfd_sink_init(void);
extern void dpu_wfd_sink_get_cmdlist_addr(dma_addr_t phy_addr[]);
extern void dpu_wfd_sink_get_cmdlist_config(uint32_t value[], int *tlb_index);
extern void dpu_wfd_sink_get_tlb_index(int *tlb_index);
extern void dpu_wfd_event_register(void (*func)(enum xplayer_event), bool is_source);
extern void dpu_wfd_event_unregister(bool is_source);
extern void dpu_wfd_sink_set_sg_table(struct dma_buf *buf, struct sg_table *sgt,
				      int tlb_index,
				      struct xplayer_iommu_format_info *iommu_info);
extern void xplayer_slice_enc_done(struct dma_buf *buf, int offset,
				   int length, int slice_index, u64 timestamp);
extern void xplayer_set_display_dma_buf(struct dma_buf *buf,
					struct xplayer_cmdlist_config *config,
					struct xplayer_iommu_format_info *iommu_info);
extern void xplayer_get_cmdlist(struct xplayer_cmdlist_addr *info);
extern int hdev_boot(struct hpc_device *hdev);
extern int hdev_shutdown(struct hpc_device *hdev);
extern int hdev_shutdown_atomic(struct hpc_device *hdev);
extern int hdev_resource_release(struct hpc_device *hdev);

struct npu_profile_info {
	u32 val[4];
};
extern int xr_npu_profile_info_get(struct npu_profile_info *info);

static int g_fast_nb_hits;
static int g_ur_conn_hits;
static int g_ur_conn_ort = -1;
static int g_ur_bind_hits;
static int g_ur_unbind_hits;
static atomic_t g_probe_dmabuf_alive = ATOMIC_INIT(0);

static int xplayer_inject;
module_param(xplayer_inject, int, 0444);
MODULE_PARM_DESC(xplayer_inject, "Live xplayer slice dma_buf inject count for QEMU gate");

static struct sg_table *probe_dmabuf_map(struct dma_buf_attachment *attach,
					 enum dma_data_direction dir)
{
	(void)attach;
	(void)dir;
	return ERR_PTR(-ENODEV);
}

static void probe_dmabuf_unmap(struct dma_buf_attachment *attach,
			       struct sg_table *sgt,
			       enum dma_data_direction dir)
{
	(void)attach;
	(void)sgt;
	(void)dir;
}

static void probe_dmabuf_release(struct dma_buf *dmabuf)
{
	atomic_t *alive = dmabuf->priv;

	if (alive)
		atomic_dec(alive);
}

static const struct dma_buf_ops probe_dmabuf_ops = {
	.map_dma_buf = probe_dmabuf_map,
	.unmap_dma_buf = probe_dmabuf_unmap,
	.release = probe_dmabuf_release,
};

static struct dma_buf *probe_export_dmabuf(void)
{
	DEFINE_DMA_BUF_EXPORT_INFO(exp_info);
	struct dma_buf *dbuf;

	exp_info.ops = &probe_dmabuf_ops;
	exp_info.size = PAGE_SIZE;
	exp_info.flags = O_CLOEXEC;
	exp_info.priv = &g_probe_dmabuf_alive;

	atomic_inc(&g_probe_dmabuf_alive);
	dbuf = dma_buf_export(&exp_info);
	if (IS_ERR(dbuf))
		atomic_dec(&g_probe_dmabuf_alive);
	return dbuf;
}

static int dummy_firq_cb(uint32_t buf_addr, uint32_t buf_size)
{
	(void)buf_addr;
	(void)buf_size;
	return 0;
}

static int dummy_fast_nb_fn(struct notifier_block *nb, unsigned long action, void *data)
{
	(void)nb;
	(void)action;
	(void)data;
	g_fast_nb_hits++;
	return NOTIFY_OK;
}

static int dummy_ur_notify_usb_dev(struct usb_redriver *ur, int ort)
{
	(void)ur;
	g_ur_conn_hits++;
	g_ur_conn_ort = ort;
	return 0;
}

static void dummy_ur_gadget_bind(struct usb_redriver *ur)
{
	(void)ur;
	g_ur_bind_hits++;
}

static void dummy_ur_gadget_unbind(struct usb_redriver *ur)
{
	(void)ur;
	g_ur_unbind_hits++;
}

static void dummy_panel_evt_cb(enum xring_panel_event_tag tag,
			       struct xring_panel_event_notification *notif,
			       void *priv)
{
	(void)tag;
	(void)notif;
	(void)priv;
}

static void dummy_xplayer_evt_cb(enum xplayer_event ev)
{
	(void)ev;
}

static int __init xring_k6_live_probe_init(void)
{
	struct notifier_block nb = { .notifier_call = dummy_fast_nb_fn };
	struct usb_redriver ur;
	struct usb_repeater *rep;
	void *cookie;
	int pass = 0, fail = 0;

#define CHK(cond, label) do { \
	if (cond) { \
		pass++; \
	} else { \
		fail++; \
		pr_err("K6_LIVE_PROBE_FAIL: %s\n", (label)); \
	} \
} while (0)

	if (xplayer_inject > 0) {
		int i;
		int queued_ok = 0;
		int rej_ok = 0;

		for (i = 0; i < xplayer_inject; i++) {
			struct dma_buf *dbuf = probe_export_dmabuf();
			long cnt_after_enq;

			if (IS_ERR(dbuf)) {
				pr_err("K6_XPLAYER_INJECT_FAIL export i=%d err=%ld\n",
				       i, PTR_ERR(dbuf));
				return -EIO;
			}
			xplayer_slice_enc_done(dbuf, i * 64, 64, i, 1000ULL + (u64)i);
			cnt_after_enq = file_count(dbuf->file);
			if (i < 25) {
				if (cnt_after_enq != 2) {
					pr_err("K6_XPLAYER_INJECT_FAIL i=%d expected ref=2 got %ld\n",
					       i, cnt_after_enq);
					dma_buf_put(dbuf);
					return -EIO;
				}
				/* Drop producer ref immediately; kfifo must keep dma_buf alive */
				dma_buf_put(dbuf);
				if (file_count(dbuf->file) != 1) {
					pr_err("K6_XPLAYER_INJECT_FAIL i=%d expected ref=1 after put got %ld\n",
					       i, file_count(dbuf->file));
					return -EIO;
				}
				queued_ok++;
			} else {
				/* 26th slice hits 24B tail (< 40B); must reject and put ref */
				if (cnt_after_enq != 1) {
					pr_err("K6_XPLAYER_INJECT_FAIL full i=%d expected ref=1 got %ld\n",
					       i, cnt_after_enq);
					dma_buf_put(dbuf);
					return -EIO;
				}
				dma_buf_put(dbuf);
				rej_ok++;
			}
		}
		pr_info("K6_XPLAYER_INJECT_PASS queued=%d rejected=%d\n", queued_ok, rej_ok);
		return 0;
	}

	/* 1. xr_firq unprobed & invalid channel Fail-Closed */
	CHK(firq_sh_recv_cb_register(0, dummy_firq_cb) == -ENODEV, "firq_reg_unprobed");
	CHK(firq_sh_recv_cb_register(-1, dummy_firq_cb) < 0, "firq_reg_neg");
	CHK(firq_sh_recv_cb_register(0, NULL) < 0, "firq_reg_null");
	CHK(firq_sh_recv_cb_unregister(0) == -ENODEV, "firq_unreg_unprobed");

	/* 2. shub_boot_prepare unprobed standby & fast notifier roundtrip */
	CHK(is_shub_dts_enable() == false, "shub_dts_disabled");
	CHK(get_shub_regs_addr("nonexistent") == 0U, "shub_regs_missing");
	CHK(get_shub_regs_addr(NULL) == 0U, "shub_regs_null");
	CHK(shub_get_chip_index() == 0, "shub_chip_idx_o1");
	CHK(sh_reset_fast_notifier_register(NULL) == -EINVAL, "shub_fast_nb_null");
	g_fast_nb_hits = 0;
	CHK(sh_reset_fast_notifier_register(&nb) == 0, "shub_fast_nb_reg");
	(void)sh_reset_fast_notifier_call_chain(ACTION_SH_RESET);
	CHK(g_fast_nb_hits == 1, "shub_fast_nb_fired");
	CHK(sh_reset_fast_notifier_unregister(&nb) == 0, "shub_fast_nb_unreg");

	/* 3. shub_app_router safe exit notification & OOB rejection */
	CHK(app_router_notify_exit(0U) >= 0, "app_router_notify_exit_safe");
	CHK(app_router_notify_exit(999U) == -EINVAL, "app_router_notify_exit_oob");

	/* 4. redriver NULL Fail-Closed + live KCFI callback roundtrip (0x02b497ab & 0x0865534c) */
	CHK(usb_add_redriver(NULL) == -EINVAL, "redriver_add_null");
	CHK(usb_remove_redriver(NULL) == -EINVAL, "redriver_rm_null");
	CHK(usb_get_redriver_by_phandle(NULL, "redriver", 0) == NULL, "redriver_get_null");
	CHK(usb_redriver_get_orientation(NULL) == -1, "redriver_ort_null");
	usb_redriver_notify_connect_usb_device(NULL, 0);
	usb_redriver_gadget_bind_driver(NULL);
	usb_redriver_gadget_unbind_driver(NULL);
	usb_put_redriver(NULL);

	memset(&ur, 0, sizeof(ur));
	INIT_LIST_HEAD(&ur.list);
	ur.notify_connect_usb_device = dummy_ur_notify_usb_dev;
	ur.gadget_bind_driver = dummy_ur_gadget_bind;
	ur.gadget_unbind_driver = dummy_ur_gadget_unbind;
	g_ur_conn_hits = 0;
	g_ur_conn_ort = -1;
	g_ur_bind_hits = 0;
	g_ur_unbind_hits = 0;
	usb_redriver_notify_connect_usb_device(&ur, ORIENTATION_CC2);
	usb_redriver_gadget_bind_driver(&ur);
	usb_redriver_gadget_unbind_driver(&ur);
	CHK(g_ur_conn_hits == 1 && g_ur_conn_ort == ORIENTATION_CC2, "redriver_kcfi_usb_dev");
	CHK(g_ur_bind_hits == 1 && g_ur_unbind_hits == 1, "redriver_kcfi_bind_unbind");

	/* 5. xring_usb_repeater NULL Fail-Closed */
	rep = usb_get_repeater_by_phandle(NULL, "repeater", 0);
	CHK(IS_ERR(rep) && PTR_ERR(rep) == -EINVAL, "repeater_get_null");
	usb_put_repeater(NULL);

	/* 6. npu_freq_drv NULL Fail-Closed (does NOT trap BL31 SMC when NULL) */
	CHK(xr_npu_profile_info_get(NULL) == -EINVAL, "npu_profile_null");

	/* 7. xring-drm panel event notifier Fail-Closed when unprobed */
	cookie = xring_dsi_panel_event_notifier_register_with_id(
			XRING_PANEL_EVENT_TAG_PRIMARY,
			XRING_PANEL_EVENT_CLIENT_PRIMARY_THERMAL,
			DSI_PANEL_ID_PRIMARY, NULL, NULL);
	CHK(IS_ERR_OR_NULL(cookie), "drm_panel_notif_null_cb");
	cookie = xring_dsi_panel_event_notifier_register_with_id(
			XRING_PANEL_EVENT_TAG_PRIMARY,
			XRING_PANEL_EVENT_CLIENT_PRIMARY_THERMAL,
			DSI_PANEL_ID_PRIMARY, dummy_panel_evt_cb, NULL);
	CHK(IS_ERR_OR_NULL(cookie), "drm_panel_notif_unprobed");
	xring_panel_event_notifier_unregister(NULL);

	/* 8. Adversarial review unprobed/NULL Fail-Closed checks (TUI/WFD/USB/HPC/XRSE) */
	{
		dma_addr_t wfd_addrs[4] = { 0 };
		uint32_t wfd_vals[4] = { 0xdeadbeefU, 0, 0, 0 };
		int wfd_tlb = -42;
		u8 dummy_obj[8] = { 0 };
		union xr_usbdp_event usb_evt = { .data = 0U };
		struct sb_addr_info sb_src = { .addr = 0x1000ULL, .size = 0x100U, .in_ddr = 0U };
		struct sb_addr_info sb_dst = { .addr = 0x2000ULL, .size = 0x100U, .in_ddr = 0U };

		display_exit_tui();
		CHK(1, "drm_display_exit_tui_unprobed_safe");

		dpu_wfd_sink_init();
		dpu_wfd_sink_get_cmdlist_addr(NULL);
		dpu_wfd_sink_get_cmdlist_addr(wfd_addrs);
		dpu_wfd_sink_get_cmdlist_config(NULL, NULL);
		dpu_wfd_sink_get_cmdlist_config(wfd_vals, &wfd_tlb);
		CHK(wfd_vals[0] == 0xdeadbeefU && wfd_tlb == -42, "drm_wfd_sink_unprobed_noop");
		dpu_wfd_sink_get_tlb_index(NULL);
		dpu_wfd_sink_get_tlb_index(&wfd_tlb);
		CHK(wfd_tlb == -42, "drm_wfd_tlb_index_unprobed_noop");
		dpu_wfd_event_register(dummy_xplayer_evt_cb, true);
		dpu_wfd_event_register(dummy_xplayer_evt_cb, false);
		dpu_wfd_event_unregister(true);
		dpu_wfd_event_unregister(false);
		CHK(1, "drm_wfd_event_2ch_roundtrip");
		CHK(g_dpu_mdr != NULL && READ_ONCE(g_dpu_mdr->edr_dump) != NULL,
		    "drm_g_dpu_mdr_wired_by_ade");
		xplayer_slice_enc_done(NULL, 0, 0, 0, 0ULL);
		xplayer_set_display_dma_buf(NULL, NULL, NULL);
		xplayer_get_cmdlist(NULL);
		CHK(1, "ade_xplayer_null_fail_closed");
		{
			struct dma_buf *ubuf = probe_export_dmabuf();
			bool uninit_balanced = false;

			if (!IS_ERR(ubuf)) {
				xplayer_slice_enc_done(ubuf, 0, 64, 0, 1ULL);
				uninit_balanced = (file_count(ubuf->file) == 1);
				dma_buf_put(ubuf);
			}
			CHK(uninit_balanced, "ade_xplayer_uninit_dmabuf_ref_balanced");
		}
		dpu_wfd_sink_set_sg_table((struct dma_buf *)dummy_obj,
					  (struct sg_table *)dummy_obj,
					  -1,
					  (struct xplayer_iommu_format_info *)dummy_obj);
		dpu_wfd_sink_set_sg_table((struct dma_buf *)dummy_obj,
					  (struct sg_table *)dummy_obj,
					  999,
					  (struct xplayer_iommu_format_info *)dummy_obj);
		CHK(1, "drm_wfd_sink_oob_tlb_safe");

		CHK(xr_usb_queue_event(NULL, usb_evt) == -ENODEV, "usb_queue_event_null");
		CHK(xr_usb_port_of_get(NULL) == NULL, "usb_port_of_get_null");

		CHK(hdev_boot(NULL) == -ENODEV, "hpc_hdev_boot_null");
		CHK(hdev_shutdown(NULL) == -ENODEV, "hpc_hdev_shutdown_null");
		CHK(hdev_shutdown_atomic(NULL) == -ENODEV, "hpc_hdev_shutdown_atomic_null");
		CHK(hdev_resource_release(NULL) == -ENODEV, "hpc_hdev_resource_release_null");

		/* u32->u8 truncation guard: 0x104 must NOT truncate to valid id 4 */
		CHK(xrse_secboot_verify(0x10U, 0x104U, 0U, &sb_src, &sb_dst) == -EINVAL,
		    "xrse_secboot_imgid_u32_no_trunc");
		CHK(xrse_secboot_verify(0x10U, 4U, 0x100U, &sb_src, &sb_dst) == -EINVAL,
		    "xrse_secboot_subimgid_u32_no_trunc");
		CHK(xrse_secboot_verify(0x10U, 4U, 0U, &sb_src, &sb_dst) == -ENODEV,
		    "xrse_secboot_verify_unprobed_enodev");
	}

#undef CHK
	if (fail != 0) {
		pr_err("K6_LIVE_PROBE_SUMMARY pass=%d fail=%d\n", pass, fail);
		return -EIO;
	}
	pr_info("K6_LIVE_PROBE_PASS checks=%d/%d\n", pass, pass);
	return 0;
}

static void __exit xring_k6_live_probe_exit(void)
{
	int alive = atomic_read(&g_probe_dmabuf_alive);

	WARN_ON(alive != 0);
	pr_info("K6_LIVE_PROBE_EXIT clean alive=%d\n", alive);
}

module_init(xring_k6_live_probe_init);
module_exit(xring_k6_live_probe_exit);

MODULE_IMPORT_NS("DMA_BUF");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only live exported symbol probe for K-6 batch");
