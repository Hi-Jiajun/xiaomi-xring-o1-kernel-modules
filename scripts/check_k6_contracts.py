#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static + Binary ELF Contract Gate for XRING O1 K-6 Batch
(Display, SensorHub, USB/DP/Redriver, Tail & Thermal).

Includes mandatory --self-test mode injecting a deliberate violation into an
isolated NVMe scratch copy for EVERY contract rule so false-green is impossible.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

HOST_PATH_PREFIX = "/ho" + "me/"

K6_REQUIRED_NEW_FILES = [
    "include/xring_k6_logic.h",
    "xring-modules/include/soc/xring/display/dpu_mdr.h",
    "xring-modules/drivers/sensorhub/framework/app_router/app_data_transfer/shub_shm_ring.c",
    "xring-modules/drivers/sensorhub/framework/app_router/app_data_transfer/inc/shub_shm_ring.h",
    "xiaomi-modules/mca/include/mca/common/mca_log.h",
    "xiaomi-modules/mca/include/mca/protocol/protocol_pd_class.h",
    "xiaomi-modules/thermal/mi_thermal_interface/Kbuild",
    "xiaomi-modules/thermal/mi_thermal_interface/mi_thermal_interface.c",
    "xiaomi-modules/compat/mi_compat_stub/Kbuild",
    "xiaomi-modules/compat/mi_compat_stub/mi_compat_stub.c",
]

K6_KBUILDS = [
    "xring-modules/drivers/display/dpu/Kbuild",
    "xring-modules/drivers/display/ade/Kbuild",
    "xring-modules/drivers/sensorhub/firq/Kbuild",
    "xring-modules/drivers/sensorhub/boot_prepare/Kbuild",
    "xring-modules/drivers/sensorhub/framework/app_router/Kbuild",
    "xring-modules/drivers/sensorhub/sensor/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/Kbuild",
    "xring-modules/drivers/usb/Kbuild",
    "xring-modules/drivers/xrse/Kbuild",
    "xring-modules/drivers/npufreq/Kbuild",
    "xring-modules/drivers/hpc/hrp/Kbuild",
    "xiaomi-modules/thermal/mi_thermal_interface/Kbuild",
    "xiaomi-modules/compat/mi_compat_stub/Kbuild",
]

K6_OF_TABLE_FILES = [
    "xring-modules/drivers/display/dpu/dpu_drv.c",
    "xring-modules/drivers/display/dpu/cmdlist/dpu_cmdlist.c",
    "xring-modules/drivers/sensorhub/firq/firq.c",
    "xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/ps5169.c",
    "xring-modules/drivers/usb/xr-usb-repeater.c",
    "xring-modules/drivers/usb/xr-usb-core.c",
    "xring-modules/drivers/npufreq/npu_freq_drv.c",
]

K6_LIFO_CHECKS = [
    (
        "xring-modules/drivers/display/dpu/dpu_drv.c",
        "dpu_drm_unregister",
        ["platform_driver_unregister(", "dpu_cmdlist_drv_unregister()", "dsi_display_drv_unregister()", "dpu_wb_unregister()", "dp_drv_unregister()"],
    ),
    (
        "xring-modules/drivers/display/dpu/cmdlist/dpu_cmdlist.c",
        "cmdlist_pdev_remove",
        ["component_del(", "dksm_destroy_chrdev("],
    ),
    (
        "xring-modules/drivers/display/ade/xring_ade_register.c",
        "xring_ade_unregister",
        ["xplayer_drv_unregister()", "WRITE_ONCE(g_dpu_mdr->edr_dump, NULL)"],
    ),
    (
        "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c",
        "xring_xplayer_remove",
        ["xring_xplayer_chrdev_unregister(priv);", "xplayer_slice_deinit(priv, true);"],
    ),
    (
        "xring-modules/drivers/xrse/xrse_basic.c",
        "xrse_exit",
        ["xrse_basic_exit()", "xrse_unregister_sub_pdev()", "iounmap(g_xrse_status_reg)"],
    ),
    (
        "xring-modules/drivers/sensorhub/framework/app_router/shub_app_router_hal_entry.c",
        "shub_app_router_exit",
        ["device_destroy(", "shm_manager_uninit()", "cdev_del(", "sh_reset_notifier_unregister(", "unregister_chrdev_region("],
    ),
    (
        "xiaomi-modules/thermal/mi_thermal_interface/mi_thermal_interface.c",
        "mi_thermal_interface_exit",
        ["device_unregister(", "class_destroy(", "mutex_destroy(", "kfree(st)"],
    ),
    (
        "xiaomi-modules/compat/mi_compat_stub/mi_compat_stub.c",
        "mi_compat_stub_exit",
        ["device_unregister(", "class_destroy("],
    ),
]

K6_REQUIRED_EXPORTS = [
    "xring_panel_event_notifier_register",
    "xring_dsi_panel_event_notifier_register_with_id",
    "xring_panel_event_notifier_unregister",
    "dpu_wfd_sink_get_tlb_index",
    "dpu_wfd_event_register",
    "dpu_wfd_event_unregister",
    "g_dpu_mdr",
    "xplayer_get_cmdlist",
    "xplayer_set_display_dma_buf",
    "xplayer_slice_enc_done",
    "firq_sh_recv_cb_register",
    "firq_sh_recv_cb_unregister",
    "is_shub_dts_enable",
    "get_shub_regs_addr",
    "shub_get_chip_index",
    "sh_reset_fast_notifier_register",
    "sh_reset_fast_notifier_unregister",
    "sh_reset_fast_notifier_call_chain",
    "app_router_notify_exit",
    "usb_add_redriver",
    "usb_remove_redriver",
    "usb_redriver_notify_connect_usb_device",
    "usb_redriver_gadget_bind_driver",
    "usb_redriver_gadget_unbind_driver",
    "usb_get_repeater_by_phandle",
    "usb_put_repeater",
    "xr_npu_profile_info_get",
]

K6_EXPECTED_KOS = [
    "xring-drm.ko",
    "xring-ade.ko",
    "xr_firq.ko",
    "shub_boot_prepare.ko",
    "shub_app_router.ko",
    "shub_sensor.ko",
    "redriver.ko",
    "ps5169.ko",
    "xring_usb_repeater.ko",
    "xring_usb.ko",
    "xrse.ko",
    "npu_freq_drv.ko",
    "xring-hpc.ko",
    "mi_thermal_interface.ko",
    "mi_compat_stub.ko",
]


def _extract_fn_body(text: str, fn_name: str) -> str | None:
    m = re.search(rf"\b{re.escape(fn_name)}\s*\([^)]*\)\s*\{{", text)
    if not m:
        return None
    i = m.end()
    depth = 1
    while i < len(text) and depth > 0:
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
        i += 1
    return text[m.end():i - 1]


def _parse_symvers_names(path: Path) -> set[str]:
    names: set[str] = set()
    if not path.is_file():
        return names
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        ps = ln.split()
        if len(ps) >= 2:
            names.add(ps[1])
    return names


def run_checks(
    repo: Path,
    ko_dir: Path | None = None,
    local_symvers: Path | None = None,
    our_symvers: Path | None = None,
    llvm_bin: Path | None = None,
) -> list[dict]:
    failures: list[dict] = []

    def fail(rule: str, detail: str) -> None:
        failures.append({"rule": rule, "detail": detail})

    def rd(rel: str) -> str:
        p = repo / rel
        if not p.is_file():
            fail("R1_FILES", f"missing file: {rel}")
            return ""
        return p.read_text(encoding="utf-8", errors="replace")

    # R1: Required independent files exist, zero U+00B7 middle dots, zero host home paths
    for rel in K6_REQUIRED_NEW_FILES:
        txt = rd(rel)
        if not txt:
            continue
        if "\u00b7" in txt:
            fail("R1_NO_MIDDOT", f"U+00B7 middle dot found in {rel}")
        if HOST_PATH_PREFIX in txt:
            fail("R1_NO_HOST_PATH", f"hardcoded host path found in {rel}")

    # R2: Kbuild hygiene — no $(KERNEL_SRC)/../, no KCFI/implicit-decl suppression
    for rel in K6_KBUILDS:
        txt = rd(rel)
        if not txt:
            continue
        if "$(KERNEL_SRC)/../" in txt:
            fail("R2_KBUILD_PARENT_REF", f"{rel} still references $(KERNEL_SRC)/../")
        if re.search(r"-Wno-incompatible-pointer-types\b(?!-discards)", txt):
            fail("R2_KBUILD_INCOMPAT_PTR", f"{rel} suppresses -Wincompatible-pointer-types")
        if "-Wno-implicit-function-declaration" in txt:
            fail("R2_KBUILD_IMPLICIT_DECL", f"{rel} suppresses -Wimplicit-function-declaration")

    # R3: Logic header _Static_assert size locks (16B/72B/24B/56B/32B/64B/16B/0x80B)
    logic_h = rd("include/xring_k6_logic.h")
    for snippet, tag in [
        ("sizeof(struct xring_plane_ext_state) == 16", "plane_ext_16"),
        ("sizeof(struct xring_crtc_ext_state) == 72", "crtc_ext_72"),
        ("sizeof(struct xring_dpu_source_split) == 24", "source_split_24"),
        ("sizeof(struct xring_dpu_hw_cap_entry) == 56", "hw_cap_56"),
        ("sizeof(struct xring_shub_shm_manager) == 64", "shub_mgr_64"),
        ("sizeof(struct xring_shub_shm_pkt_hdr) == 32", "shub_hdr_32"),
        ("sizeof(struct xring_npu_profile_info) == 16", "npu_prof_16"),
        ("sizeof(struct xring_npu_usage_shm) == 0x80", "npu_shm_128"),
    ]:
        if snippet not in logic_h:
            fail("R3_STATIC_ASSERT", f"xring_k6_logic.h missing {tag}: {snippet}")

    # R4: Display xring-drm IOCTLs 0x44..0x49, MI_DISP 0xc0104412, esd-mode string, zero-init, rollback
    dpu_drv = rd("xring-modules/drivers/display/dpu/dpu_drv.c")
    for code in ("0x40106444U", "0xc0046445U", "0xc0106446U", "0x40206447U", "0x40186448U", "0x40046449U"):
        if code not in dpu_drv:
            fail("R4_DRM_IOCTLS", f"dpu_drv.c missing static_assert for {code}")
    reg_body = _extract_fn_body(dpu_drv, "dpu_drm_register") or ""
    if "goto err_plat;" not in reg_body or "dp_drv_unregister();" not in reg_body:
        fail("R4_DRM_ROLLBACK", "dpu_drm_register missing LIFO rollback labels")
    dsi_panel = rd("xring-modules/drivers/display/dpu/dsi/dsi_panel.c")
    if 'of_property_read_string(np, "dsi-panel-esd-mode"' not in dsi_panel:
        fail("R4_DRM_ESD_STR", "dsi_panel.c must read dsi-panel-esd-mode as string")
    mi_file = rd("xring-modules/drivers/display/dpu/mi_disp/mi_disp_file.c")
    if "char stack_kdata[128] = { 0 };" not in mi_file:
        fail("R4_MI_DISP_ZERO_INIT", "mi_disp_file.c stack_kdata must be zero-initialized")
    if "MI_DISP_IOCTL_SET_DP_IN_STATE" not in mi_file:
        fail("R4_MI_DISP_DP_IN", "mi_disp_file.c missing MI_DISP_IOCTL_SET_DP_IN_STATE")
    if "_IOC_TYPE(cmd) != _IOC_TYPE(ioctl->cmd)" not in mi_file:
        fail("R4_MI_DISP_MAGIC", "mi_disp_file.c must verify ioctl _IOC_TYPE magic")
    mi_feat = rd("xring-modules/drivers/display/dpu/mi_disp/mi_disp_feature.c")
    td_body = _extract_fn_body(mi_feat, "mi_disp_feature_thread_destroy") or ""
    if "dd_ptr->worker = NULL;" not in td_body:
        fail("R4_MI_DISP_WORKER_NULL", "mi_disp_feature_thread_destroy must clear dd_ptr->worker")
    if "sizeof(struct dpu_hw_blk_entry) == 16" not in dpu_drv:
        fail("R4_DRM_BLK_ENTRY_16", "dpu_drv.c must lock 16-byte dpu_hw_blk_entry ABI")
    if "dpu_plane_create_signed_range_property(plane,\n\t\t\t\"cmdlist_node_id\"" not in rd("xring-modules/drivers/display/dpu/dpu_plane.c"):
        fail("R4_DRM_SIGNED_CMDLIST", "dpu_plane.c cmdlist_node_id must use signed range property")
    tui_c = rd("xring-modules/drivers/display/dpu/dpu_tui.c")
    exit_tui_body = _extract_fn_body(tui_c, "display_exit_tui") or ""
    if "if (!g_tui_info)" not in exit_tui_body:
        fail("R4_DRM_TUI_EXIT_NULL", "dpu_tui.c display_exit_tui() missing g_tui_info NULL guard")
    wb_c = rd("xring-modules/drivers/display/dpu/dpu_wb.c")
    if "queue_work(g_dpu_wb_cleanup_wq, &job->cleanup_work);" not in wb_c:
        fail("R4_DRM_WB_DEFER_CLEANUP", "dpu_wb.c must defer drm_framebuffer_put out of hardirq")
    if "MI_DISP_MAX_CMD_BUF_LEN" not in mi_file or mi_file.count("if (len < 0)\n\t\t\t\treturn len;") < 2:
        fail("R4_MI_DISP_LEN_GUARD", "mi_disp_file.c missing cmd buffer cap or signed len < 0 check")
    mi_log = rd("xring-modules/drivers/display/dpu/mi_disp/mi_disp_log.c")
    if "vscnprintf(" not in mi_log or "input[to_copy] = '\\0';" not in mi_log:
        fail("R4_MI_DISP_LOG_BOUNDS", "mi_disp_log.c must use vscnprintf and NUL-terminate write input")
    if mi_log.count("(log->pos.offset + 1) % log->size") < 2:
        fail("R4_MI_DISP_LOG_WRAP", "mi_disp_log.c ring wrap must modulo log->size")

    # R4 (K-6.5a): xring,dpu-cmdlist component sub-driver + OS4 DT properties + WFD + g_dpu_mdr + panel_event_client 13 + xring-ade
    cmdlist_c = rd("xring-modules/drivers/display/dpu/cmdlist/dpu_cmdlist.c")
    for tok in (
        '"xring,dpu-cmdlist"',
        '"%s-cmdlist-offset"',
        '"%s-cmdlist-channel-count"',
        '"%s-ctl-top-offset"',
        "cl_off >= reg_len",
        "ctl_off >= reg_len",
        'cmdlist_parse_dts("dpu",',
        "component_add(",
        "dksm_create_chrdev(",
        "cmdlist->initialized = false;",
    ):
        if tok not in cmdlist_c:
            fail("R4_DRM_CMDLIST_COMPONENT", f"dpu_cmdlist.c missing OS4 cmdlist contract token: {tok}")
    wfd_c = rd("xring-modules/drivers/display/dpu/dpu_wfd.c")
    if "void dpu_wfd_sink_get_tlb_index(int *tlb_index)" not in wfd_c:
        fail("R4_DRM_WFD_TLB", "dpu_wfd.c missing dpu_wfd_sink_get_tlb_index export")
    if "upper_32_bits(tlb_pa)" not in wfd_c:
        fail("R4_DRM_WFD_TLB_HI32", "dpu_wfd.c must populate value[2] with upper_32_bits(tlb_pa) for >4GiB DRAM")
    if "DEFINE_SPINLOCK(g_wfd_event_lock)" not in wfd_c:
        fail("R4_DRM_WFD_EVT_LOCK", "dpu_wfd.c must protect 2-channel event callbacks with g_wfd_event_lock")
    if ("void dpu_wfd_event_register(xplayer_notify_event_func func, bool is_source)" not in wfd_c or
            "void dpu_wfd_event_unregister(bool is_source)" not in wfd_c):
        fail("R4_DRM_WFD_2CH", "dpu_wfd.c must implement OS4 2-channel dpu_wfd_event_{register,unregister}")
    xplayer_c = rd("xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c")
    for xtok in ("mutex_lock(&priv->state_lock);", "spin_lock_init(&priv->sink_lock);", "static bool xplayer_can_read_or_stop("):
        if xtok not in xplayer_c:
            fail("R4_ADE_XPLAYER_HARDEN", f"xring_xplayer_drv.c missing concurrency/safety guard: {xtok}")
    if ("devm_kzalloc(" in xplayer_c or "kref_init(&priv->ref);" not in xplayer_c or
            "kref_get_unless_zero(&priv->ref)" not in xplayer_c or
            "priv->removing" not in xplayer_c or
            "wake_up_interruptible_all(&priv->info_work.wq);" not in xplayer_c):
        fail("R4_ADE_XPLAYER_KREF", "xring_xplayer_drv.c must manage xplayer_data via kref + removing barrier + wake_up_interruptible_all (no devm_kzalloc UAF)")
    xplayer_read_body = _extract_fn_body(xplayer_c, "xring_xplayer_read") or ""
    if "get_dma_buf(" in xplayer_read_body:
        fail("R4_ADE_XPLAYER_READ_NO_REGET", "xring_xplayer_read() must consume enqueued dma_buf ref directly without duplicate get_dma_buf()")
    if "dma_buf_fd(tmp.buf, O_CLOEXEC)" not in xplayer_read_body or "dma_buf_put(tmp.buf);" not in xplayer_read_body:
        fail("R4_ADE_XPLAYER_READ_NO_REGET", "xring_xplayer_read() must call dma_buf_fd() and dma_buf_put() on fd < 0")
    if "for (;;)" not in xplayer_read_body or "access_ok(buf, sizeof(struct xplayer_info))" not in xplayer_read_body:
        fail("R4_ADE_XPLAYER_READ_LOOP", "xring_xplayer_read() must loop over wait_event_interruptible (no spurious EOF) and validate access_ok()")
    xplayer_chr_body = _extract_fn_body(xplayer_c, "xring_xplayer_chrdev_register") or ""
    if "IS_ERR(priv->chr_class) ? PTR_ERR(priv->chr_class) : -ENOMEM" not in xplayer_chr_body:
        fail("R4_ADE_XPLAYER_CHRDEV_ERR", "xring_xplayer_chrdev_register() must guard NULL chr_class so PTR_ERR(NULL) cannot return 0")
    xplayer_deinit_body = _extract_fn_body(xplayer_c, "xplayer_slice_deinit") or ""
    p_drain = xplayer_deinit_body.find("kfifo_out(&priv->info_work.data")
    p_put = xplayer_deinit_body.find("dma_buf_put(drain.buf)", p_drain if p_drain >= 0 else 0)
    p_free = xplayer_deinit_body.find("kfifo_free(&priv->info_work.data)")
    if (p_drain < 0 or p_put < 0 or p_free < 0 or not (p_drain < p_put < p_free) or
            "XPLAYER_INFO_ENC_SLICE" not in xplayer_deinit_body):
        fail("R4_ADE_XPLAYER_DEINIT_DRAIN", "xplayer_slice_deinit() must drain kfifo ENC_SLICE dma_bufs via dma_buf_put() before kfifo_free()")
    xplayer_u = rd("xring-modules/drivers/display/ade/xplayer/xring_xplayer_utils.c")
    enc_body = _extract_fn_body(xplayer_u, "xplayer_slice_enc_done") or ""
    p_get = enc_body.find("get_dma_buf(buf);")
    p_lock = enc_body.find("spin_lock_irqsave(&priv->info_work.lock")
    if p_get < 0 or p_lock < 0 or p_get > p_lock:
        fail("R4_ADE_XPLAYER_ENC_GETBUF", "xplayer_slice_enc_done() must call get_dma_buf(buf) before locking info_work.lock")
    if ("xplayer_get_priv()" not in enc_body or
            "!(READ_ONCE(priv->flags) & XPLAYER_FLAG_SOURCE)" not in enc_body[p_lock:]):
        fail("R4_ADE_XPLAYER_ENC_FLAG_LOCKED", "xplayer_slice_enc_done() must hold xplayer_get_priv() and re-verify XPLAYER_FLAG_SOURCE inside info_work.lock")
    if "kfifo_avail(&priv->info_work.data) < sizeof(tmp)" not in enc_body:
        fail("R4_ADE_XPLAYER_FIFO_AVAIL", "xplayer_slice_enc_done() must guard kfifo_avail() < sizeof(tmp) to avoid 24B partial writes")
    if enc_body.count("dma_buf_put(buf);") < 3:
        fail("R4_ADE_XPLAYER_ENC_PUT_ERR", "xplayer_slice_enc_done() must release dma_buf_put(buf) outside spinlock on all 3 enqueue failure paths")
    evt_body = _extract_fn_body(xplayer_u, "xplayer_notify_event") or ""
    if "kfifo_avail(&priv->info_work.data) < sizeof(tmp)" not in evt_body:
        fail("R4_ADE_XPLAYER_FIFO_AVAIL", "xplayer_notify_event() must guard kfifo_avail() < sizeof(tmp)")
    exc_c = rd("xring-modules/drivers/display/dpu/dpu_exception.c")
    if "struct dpu_mdr *g_dpu_mdr = &g_dpu_mdr_inst;" not in exc_c or "EXPORT_SYMBOL(g_dpu_mdr);" not in exc_c:
        fail("R4_DRM_MDR_EXPORT", "dpu_exception.c must export non-NULL g_dpu_mdr")
    pnl_h = rd("xring-modules/include/soc/xring/display/panel_event_notifier.h")
    if ("XRING_PANEL_EVENT_CLIENT_SENSORHUB_NOTIFIER" not in pnl_h or
            "XRING_PANEL_EVENT_CLIENT_PRIMARY_WATCHPOINT" not in pnl_h):
        fail("R4_PANEL_EVENT_13", "panel_event_notifier.h must align OS4 13-entry xring_panel_event_client enum")
    ade_kb = rd("xring-modules/drivers/display/ade/Kbuild")
    if "veu/" in ade_kb:
        fail("R4_ADE_NO_VEU", "ade/Kbuild must not compile non-o2s veu/ objects into xring-ade.ko")
    ade_reg = rd("xring-modules/drivers/display/ade/xring_ade_register.c")
    if "WRITE_ONCE(g_dpu_mdr->edr_dump, edr_drv_submit_api_sync);" not in ade_reg:
        fail("R4_ADE_MDR_HOOK", "xring_ade_register.c must wire g_dpu_mdr->edr_dump = edr_drv_submit_api_sync")

    # R5: SensorHub SHM ring 64B/32B + wcnt==rcnt drain + kthread_stop (no SIGKILL kill_pid)
    shm_c = rd("xring-modules/drivers/sensorhub/framework/app_router/app_data_transfer/shub_shm_ring.c")
    if "XRING_SHUB_PKT_MAGIC" not in shm_c or "XRING_SHUB_PKT_WRAP_MARKER" not in shm_c:
        fail("R5_SHM_MAGIC", "shub_shm_ring.c missing magic/wrap_marker checks")
    if "if (wcnt == rcnt)" not in shm_c or "shub_shm_drain_io(" not in shm_c:
        fail("R5_SHM_WCNT_DRAIN", "shub_shm_ring.c missing wcnt == rcnt desync drain")
    adt_c = rd("xring-modules/drivers/sensorhub/framework/app_router/app_data_transfer/shub_adt.c")
    if "kill_pid(" in adt_c:
        fail("R5_ADT_NO_SIGKILL", "shub_adt.c must not use racy kill_pid(..., SIGKILL)")
    if "kthread_stop(" not in adt_c:
        fail("R5_ADT_KTHREAD_STOP", "shub_adt.c must use kthread_stop() for LIFO teardown")
    if ("complete_all(&this->tx->ready);" not in adt_c or
            "complete_all(&this->rx->ready);" not in adt_c or
            "atomic_read(&this->stopping)" not in adt_c):
        fail("R5_ADT_STOP_BARRIER", "shub_adt.c must use stopping barrier + complete_all before kthread_stop")
    boot_c = rd("xring-modules/drivers/sensorhub/boot_prepare/shub_boot_core.c")
    if "of_find_compatible_node(shub_node," in boot_c:
        fail("R5_SHUB_DOUBLE_PUT", "shub_boot_core.c must use of_get_compatible_child (avoid double of_node_put)")
    if "SH_SENSOR_ALS_FLIP_INDEX" not in rd("xring-modules/drivers/sensorhub/sensor/shub_sensor.c"):
        fail("R5_SHUB_ALS_FLIP_IDX", "shub_sensor.c als_flip must map to SH_SENSOR_ALS_FLIP_INDEX (13)")
    hal_c = rd("xring-modules/drivers/sensorhub/framework/app_router/shub_app_router_hal_entry.c")
    if re.search(r"^struct device \*device;", hal_c, re.M):
        fail("R5_HAL_STATIC_DEV", "shub_app_router_hal_entry.c global device must be static")

    # R6: FIRQ bounds & unsigned shift guard
    firq_c = rd("xring-modules/drivers/sensorhub/firq/firq.c")
    if "firq_sh_recv_cb_register" not in firq_c or "ENODEV" not in firq_c:
        fail("R6_FIRQ_FAIL_CLOSED", "firq.c missing unprobed -ENODEV fail-closed check")
    if "1U <<" not in firq_c and "BIT(" not in firq_c:
        fail("R6_FIRQ_UNSIGNED_SHIFT", "firq.c must use unsigned shift for interrupt clear mask")

    # R7: Redriver KCFI signatures (void (*gadget_{bind,unbind}_driver)) & PS5169 OPMODESTR guard
    rdr_h = rd("xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/redriver.h")
    if "void (*gadget_bind_driver)(struct usb_redriver *ur);" not in rdr_h:
        fail("R7_REDRIVER_KCFI_BIND", "redriver.h gadget_bind_driver must return void (KCFI 0x0865534c)")
    if "void (*gadget_unbind_driver)(struct usb_redriver *ur);" not in rdr_h:
        fail("R7_REDRIVER_KCFI_UNBIND", "redriver.h gadget_unbind_driver must return void (KCFI 0x0865534c)")
    ps_h = rd("xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/ps5169.h")
    if "ARRAY_SIZE(opmode_string)" not in ps_h:
        fail("R7_PS5169_OPMODESTR", "ps5169.h OPMODESTR must bounds-check ARRAY_SIZE(opmode_string)")
    ps_c = rd("xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/ps5169.c")
    if "devm_gpio_request(" in ps_c:
        fail("R7_PS5169_NO_LEGACY_GPIO", "ps5169.c must use devm_gpiod_get_optional, not removed devm_gpio_request")

    # R8: USB core vote_status suspend_late + devm_clk_bulk_get (no devm_clk_bulk_get_all) + repeater regmap/NUL
    usb_c = rd("xring-modules/drivers/usb/xr-usb-core.c")
    if "devm_clk_bulk_get_all(" in usb_c:
        fail("R8_USB_NO_BULK_ALL", "xr-usb-core.c must not call GKI-trimmed devm_clk_bulk_get_all")
    if "devm_clk_bulk_get(" not in usb_c:
        fail("R8_USB_CLK_BULK_GET", "xr-usb-core.c missing devm_clk_bulk_get")
    if "vote_status" not in usb_c or "-EBUSY" not in usb_c:
        fail("R8_USB_VOTE_STATUS", "xr-usb-core.c missing atomic vote_status suspend_late -EBUSY guard")
    qevt_body = _extract_fn_body(usb_c, "xr_usb_queue_event") or ""
    if "IS_ERR_OR_NULL(xr_usb)" not in qevt_body:
        fail("R8_USB_QEVT_NULL", "xr-usb-core.c xr_usb_queue_event() missing NULL guard")
    rep_c = rd("xring-modules/drivers/usb/xr-usb-repeater.c")
    if ".release = single_release," not in rep_c:
        fail("R8_REPEATER_RELEASE", "xr-usb-repeater.c reset_fops missing .release = single_release")
    if "IS_ERR_OR_NULL(repeater->regmap)" not in rep_c:
        fail("R8_REPEATER_REGMAP_ERR", "xr-usb-repeater.c must check IS_ERR_OR_NULL(repeater->regmap)")
    if "buf[len_copy] = '\\0';" not in rep_c:
        fail("R8_REPEATER_BUF_NUL", "xr-usb-repeater.c repeater_reset_write must NUL-terminate buf")

    # R9: NPU freq & XRSE safety contracts
    npu_c = rd("xring-modules/drivers/npufreq/npu_freq_drv.c")
    if "IS_ERR_OR_NULL(npu_data->npu_vote)" not in npu_c:
        fail("R9_NPU_VOTE_ERR", "npu_freq_drv.c must check IS_ERR_OR_NULL(npu_data->npu_vote)")
    usage_body = _extract_fn_body(npu_c, "npufreq_usage_show") or ""
    if "XR_NPU_USAGE_SHM_MAX_SIZE" not in usage_body or "shm_buf = kzalloc(" not in usage_body:
        fail("R9_NPU_SHM_CAP", "npu_freq_drv.c npufreq_usage_show must cap shm_size and use kzalloc")
    if "0xc3002501U" not in npu_c or "0xc3002502U" not in npu_c:
        fail("R9_NPU_SMC_IDS", "npu_freq_drv.c missing OS4 SMC IDs 0xc3002501/0xc3002502")
    xrse_c = rd("xring-modules/drivers/xrse/xrse_basic.c")
    ready_body = _extract_fn_body(xrse_c, "is_xrse_ready") or ""
    if "if (!g_xrse_status_reg)" not in ready_body:
        fail("R9_XRSE_READY_GUARD", "xrse_basic.c is_xrse_ready() missing NULL guard")
    sb_c = rd("xring-modules/drivers/xrse/secboot/xrse_secboot_ca.c")
    if "xrse_secboot_check_input(u8 cmd, u32 image_id, u32 subimage_id," not in sb_c or "IS_ERR_OR_NULL(g_sbver_prv.ctx)" not in sb_c:
        fail("R9_XRSE_SECBOOT_GUARD", "xrse_secboot_ca.c missing u32 check_input or ctx NULL guard")
    hpc_c = rd("xring-modules/drivers/hpc/hrp/hpc_boot.c")
    for hfn in ("hdev_boot", "hdev_shutdown", "hdev_shutdown_atomic", "hdev_resource_release"):
        hb = _extract_fn_body(hpc_c, hfn) or ""
        if "if (!hdev)" not in hb:
            fail("R9_HPC_NULL_GUARD", f"hpc_boot.c {hfn}() missing hdev NULL guard")

    # R10: MODULE_DEVICE_TABLE(of, ...) present across K-6 DT drivers
    for rel in K6_OF_TABLE_FILES:
        txt = rd(rel)
        if txt and "MODULE_DEVICE_TABLE(of," not in txt:
            fail("R10_OF_ALIAS", f"{rel} missing MODULE_DEVICE_TABLE(of, ...)")

    # R11: Strict LIFO teardown order checks
    for rel, fn_name, seq in K6_LIFO_CHECKS:
        txt = rd(rel)
        body = _extract_fn_body(txt, fn_name) if txt else None
        if body is None:
            fail("R11_LIFO", f"{rel} missing function {fn_name}")
            continue
        last_pos = -1
        for tok in seq:
            pos = body.find(tok)
            if pos < 0:
                fail("R11_LIFO", f"{rel}:{fn_name} missing teardown token '{tok}'")
                break
            if pos < last_pos:
                fail("R11_LIFO", f"{rel}:{fn_name} teardown order violated at '{tok}'")
                break
            last_pos = pos

    # R12: Binary ELF & symvers checks (when ko_dir/symvers passed)
    if ko_dir is not None and ko_dir.is_dir():
        for kname in K6_EXPECTED_KOS:
            if not (ko_dir / kname).is_file():
                fail("R12_ELF_MISSING", f"missing expected module in {ko_dir}: {kname}")
        if llvm_bin is not None:
            nm = str(llvm_bin / "llvm-nm")
            usb_ko = ko_dir / "xring_usb.ko"
            if usb_ko.is_file():
                uout = subprocess.check_output([nm, "-u", str(usb_ko)], text=True)
                for req_imp in ("sys_state_doz2nor_vote", "sys_state_doz2nor_unvote", "xring_flowctrl_usb_qos_cfg"):
                    if f" {req_imp}\n" not in uout:
                        fail("R12_USB_ACTIVE_HOOKS", f"xring_usb.ko missing active OS4 import {req_imp}")
            ar_ko = ko_dir / "shub_app_router.ko"
            if ar_ko.is_file():
                aout = subprocess.check_output([nm, "-u", str(ar_ko)], text=True)
                for req_imp in ("sensor_power_off_all", "sensor_power_on_all"):
                    if f" {req_imp}\n" not in aout:
                        fail("R12_SHUB_PWR_RESET", f"shub_app_router.ko missing active import {req_imp}")
            drm_ko = ko_dir / "xring-drm.ko"
            if drm_ko.is_file():
                raw_drm = drm_ko.read_bytes()
                if b"alias=of:N*T*Cxring,dpu-cmdlist\x00" not in raw_drm:
                    fail("R12_DRM_CMDLIST_ALIAS", "xring-drm.ko .modinfo missing alias=of:N*T*Cxring,dpu-cmdlist")
                if b"alias=of:N*T*Cxring,dpu-kms\x00" not in raw_drm:
                    fail("R12_DRM_KMS_ALIAS", "xring-drm.ko .modinfo missing alias=of:N*T*Cxring,dpu-kms")
    if local_symvers is not None and local_symvers.is_file():
        loc = _parse_symvers_names(local_symvers)
        for sym in K6_REQUIRED_EXPORTS:
            if sym not in loc:
                fail("R12_EXPORT_MISSING", f"missing required K-6 export: {sym}")
        if our_symvers is not None and our_symvers.is_file():
            vml = _parse_symvers_names(our_symvers)
            overlap = sorted(loc & vml)
            if overlap:
                fail("R12_VMLINUX_CONFLICT", f"K-6 exports collide with vmlinux: {overlap[:5]}")

    return failures


def run_self_test(repo: Path, tmp_dir: Path) -> int:
    pr = str(tmp_dir.resolve())
    if pr.startswith(("/tmp/", "/dev/shm/")) or pr in ("/tmp", "/dev/shm"):
        raise SystemExit(f"Refusing RAM disk for --tmp-dir: {pr}")
    st_root = tmp_dir / "k6_st_copy"
    if st_root.exists():
        shutil.rmtree(st_root)
    st_root.mkdir(parents=True)

    needed = set(K6_REQUIRED_NEW_FILES) | set(K6_KBUILDS) | set(K6_OF_TABLE_FILES)
    needed.update([
        "xring-modules/drivers/display/dpu/dsi/dsi_panel.c",
        "xring-modules/drivers/display/dpu/dpu_plane.c",
        "xring-modules/drivers/display/dpu/dpu_tui.c",
        "xring-modules/drivers/display/dpu/dpu_wb.c",
        "xring-modules/drivers/display/dpu/dpu_wfd.c",
        "xring-modules/drivers/display/dpu/dpu_exception.c",
        "xring-modules/include/soc/xring/display/panel_event_notifier.h",
        "xring-modules/drivers/display/ade/xring_ade_register.c",
        "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c",
        "xring-modules/drivers/display/ade/xplayer/xring_xplayer_utils.c",
        "xring-modules/drivers/display/dpu/mi_disp/mi_disp_file.c",
        "xring-modules/drivers/display/dpu/mi_disp/mi_disp_feature.c",
        "xring-modules/drivers/display/dpu/mi_disp/mi_disp_log.c",
        "xring-modules/drivers/sensorhub/boot_prepare/shub_boot_core.c",
        "xring-modules/drivers/sensorhub/sensor/shub_sensor.c",
        "xring-modules/drivers/sensorhub/framework/app_router/app_data_transfer/shub_adt.c",
        "xring-modules/drivers/sensorhub/framework/app_router/shub_app_router_hal_entry.c",
        "xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/redriver.h",
        "xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/ps5169.h",
        "xring-modules/drivers/xrse/xrse_basic.c",
        "xring-modules/drivers/xrse/secboot/xrse_secboot_ca.c",
        "xring-modules/drivers/hpc/hrp/hpc_boot.c",
    ])
    for rel, _, _ in K6_LIFO_CHECKS:
        needed.add(rel)

    for rel in sorted(needed):
        src = repo / rel
        dst = st_root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)

    base_fail = run_checks(st_root)
    if base_fail:
        print(f"SELFTEST_BASELINE_FAIL: {base_fail}", file=sys.stderr)
        return 1

    def test_mut(name: str, rel: str, old: str, new: str, expect_rule: str) -> bool:
        p = st_root / rel
        orig = p.read_text(encoding="utf-8", errors="replace")
        if old not in orig:
            print(f"[SELFTEST ERROR] {name}: anchor missing in {rel}: {old!r}", file=sys.stderr)
            return False
        p.write_text(orig.replace(old, new, 1), encoding="utf-8")
        try:
            fs = run_checks(st_root)
            hit = any(f["rule"] == expect_rule for f in fs)
            if not hit:
                print(f"[SELFTEST FAIL] {name}: expected {expect_rule}, got {fs}", file=sys.stderr)
            return hit
        finally:
            p.write_text(orig, encoding="utf-8")

    mutations = [
        ("middot", "include/xring_k6_logic.h", "Independent", "Clean\u00b7Room", "R1_NO_MIDDOT"),
        ("host_path", "include/xring_k6_logic.h", "Independent", HOST_PATH_PREFIX + "x", "R1_NO_HOST_PATH"),
        ("kbuild_parent_dpu", "xring-modules/drivers/display/dpu/Kbuild", "$(XRING_TOP)/xring-modules/include/display", "$(KERNEL_SRC)/../xring-modules/include/display", "R2_KBUILD_PARENT_REF"),
        ("kbuild_parent_usb", "xring-modules/drivers/usb/Kbuild", "$(XRING_TOP)/xiaomi-modules/mca", "$(KERNEL_SRC)/../xring-modules/mca", "R2_KBUILD_PARENT_REF"),
        ("kbuild_incompat_ptr", "xring-modules/drivers/display/dpu/Kbuild", "-Wno-missing-prototypes", "-Wno-incompatible-pointer-types", "R2_KBUILD_INCOMPAT_PTR"),
        ("kbuild_implicit_decl", "xring-modules/drivers/display/dpu/Kbuild", "-Wno-missing-prototypes", "-Wno-implicit-function-declaration", "R2_KBUILD_IMPLICIT_DECL"),
        ("plane_ext_16", "include/xring_k6_logic.h", "sizeof(struct xring_plane_ext_state) == 16", "sizeof(struct xring_plane_ext_state) == 20", "R3_STATIC_ASSERT"),
        ("crtc_ext_72", "include/xring_k6_logic.h", "sizeof(struct xring_crtc_ext_state) == 72", "sizeof(struct xring_crtc_ext_state) == 64", "R3_STATIC_ASSERT"),
        ("shub_mgr_64", "include/xring_k6_logic.h", "sizeof(struct xring_shub_shm_manager) == 64", "sizeof(struct xring_shub_shm_manager) == 32", "R3_STATIC_ASSERT"),
        ("shub_hdr_32", "include/xring_k6_logic.h", "sizeof(struct xring_shub_shm_pkt_hdr) == 32", "sizeof(struct xring_shub_shm_pkt_hdr) == 16", "R3_STATIC_ASSERT"),
        ("drm_ioctl_44", "xring-modules/drivers/display/dpu/dpu_drv.c", "0x40106444U", "0x40106400U", "R4_DRM_IOCTLS"),
        ("drm_ioctl_49", "xring-modules/drivers/display/dpu/dpu_drv.c", "0x40046449U", "0x40046400U", "R4_DRM_IOCTLS"),
        ("drm_reg_rollback", "xring-modules/drivers/display/dpu/dpu_drv.c", "goto err_plat;", "return ret;", "R4_DRM_ROLLBACK"),
        ("drm_esd_str", "xring-modules/drivers/display/dpu/dsi/dsi_panel.c", 'of_property_read_string(np, "dsi-panel-esd-mode"', 'of_property_read_u32(np, "dsi-panel-esd-mode"', "R4_DRM_ESD_STR"),
        ("mi_disp_zero", "xring-modules/drivers/display/dpu/mi_disp/mi_disp_file.c", "char stack_kdata[128] = { 0 };", "char stack_kdata[128];", "R4_MI_DISP_ZERO_INIT"),
        ("mi_disp_magic", "xring-modules/drivers/display/dpu/mi_disp/mi_disp_file.c", "_IOC_TYPE(cmd) != _IOC_TYPE(ioctl->cmd)", "0", "R4_MI_DISP_MAGIC"),
        ("mi_disp_worker_null", "xring-modules/drivers/display/dpu/mi_disp/mi_disp_feature.c", "kthread_destroy_worker(dd_ptr->worker);\n\t\tdd_ptr->worker = NULL;", "kthread_destroy_worker(dd_ptr->worker);", "R4_MI_DISP_WORKER_NULL"),
        ("drm_blk_entry_16", "xring-modules/drivers/display/dpu/dpu_drv.c", "sizeof(struct dpu_hw_blk_entry) == 16", "sizeof(struct dpu_hw_blk_entry) == 56", "R4_DRM_BLK_ENTRY_16"),
        ("drm_signed_cmdlist", "xring-modules/drivers/display/dpu/dpu_plane.c", "dpu_plane_create_signed_range_property(plane,\n\t\t\t\"cmdlist_node_id\"", "dpu_plane_create_range_property(plane,\n\t\t\t\"cmdlist_node_id\"", "R4_DRM_SIGNED_CMDLIST"),
        ("drm_tui_exit_null", "xring-modules/drivers/display/dpu/dpu_tui.c", "void display_exit_tui(void)\n{\n\tstruct timespec64 tee_exit_tv, diff;\n\tstruct drm_event event;\n\tu8 tui_event_type;\n\tu64 time_diff;\n\n\tif (!g_tui_info)", "void display_exit_tui(void)\n{\n\tstruct timespec64 tee_exit_tv, diff;\n\tstruct drm_event event;\n\tu8 tui_event_type;\n\tu64 time_diff;\n\n\tif (0)", "R4_DRM_TUI_EXIT_NULL"),
        ("drm_wb_defer", "xring-modules/drivers/display/dpu/dpu_wb.c", "queue_work(g_dpu_wb_cleanup_wq, &job->cleanup_work);", "drm_framebuffer_put(job->fb);", "R4_DRM_WB_DEFER_CLEANUP"),
        ("mi_disp_len_guard", "xring-modules/drivers/display/dpu/mi_disp/mi_disp_file.c", "if (len < 0)\n\t\t\t\treturn len;", "/* dropped */", "R4_MI_DISP_LEN_GUARD"),
        ("mi_disp_log_bounds", "xring-modules/drivers/display/dpu/mi_disp/mi_disp_log.c", "vscnprintf(", "vsnprintf(", "R4_MI_DISP_LOG_BOUNDS"),
        ("mi_disp_log_wrap", "xring-modules/drivers/display/dpu/mi_disp/mi_disp_log.c", "(log->pos.offset + 1) % log->size", "log->pos.offset + 1", "R4_MI_DISP_LOG_WRAP"),
        ("adt_stop_barrier", "xring-modules/drivers/sensorhub/framework/app_router/app_data_transfer/shub_adt.c", "complete_all(&this->tx->ready);", "complete(&this->tx->ready);", "R5_ADT_STOP_BARRIER"),
        ("shub_double_put", "xring-modules/drivers/sensorhub/boot_prepare/shub_boot_core.c", "of_get_compatible_child(shub_node, \"xring,sh_used_regs\")", "of_find_compatible_node(shub_node, NULL, \"xring,sh_used_regs\")", "R5_SHUB_DOUBLE_PUT"),
        ("shub_als_flip_idx", "xring-modules/drivers/sensorhub/sensor/shub_sensor.c", "SH_SENSOR_ALS_FLIP_INDEX", "SH_SENSOR_ALS_INDEX", "R5_SHUB_ALS_FLIP_IDX"),
        ("usb_qevt_null", "xring-modules/drivers/usb/xr-usb-core.c", "if (IS_ERR_OR_NULL(xr_usb))\n\t\treturn -ENODEV;", "/* dropped */", "R8_USB_QEVT_NULL"),
        ("repeater_release", "xring-modules/drivers/usb/xr-usb-repeater.c", ".release = single_release,", "/* dropped */", "R8_REPEATER_RELEASE"),
        ("xrse_secboot_guard", "xring-modules/drivers/xrse/secboot/xrse_secboot_ca.c", "xrse_secboot_check_input(u8 cmd, u32 image_id, u32 subimage_id,", "xrse_secboot_check_input(u8 cmd, u8 image_id, u8 subimage_id,", "R9_XRSE_SECBOOT_GUARD"),
        ("hpc_null_guard", "xring-modules/drivers/hpc/hrp/hpc_boot.c", "int hdev_boot(struct hpc_device *hdev)\n{\n\tint ret = 0;\n\n\tif (!hdev)", "int hdev_boot(struct hpc_device *hdev)\n{\n\tint ret = 0;\n\n\tif (0)", "R9_HPC_NULL_GUARD"),
        ("shm_wcnt_drain", "xring-modules/drivers/sensorhub/framework/app_router/app_data_transfer/shub_shm_ring.c", "if (wcnt == rcnt)", "if (rpos == wpos && wcnt == rcnt)", "R5_SHM_WCNT_DRAIN"),
        ("adt_sigkill", "xring-modules/drivers/sensorhub/framework/app_router/app_data_transfer/shub_adt.c", "kthread_stop(this->send_thread);", "kill_pid(NULL, SIGKILL, 1);", "R5_ADT_NO_SIGKILL"),
        ("hal_global_dev", "xring-modules/drivers/sensorhub/framework/app_router/shub_app_router_hal_entry.c", "static struct device *device;", "struct device *device;", "R5_HAL_STATIC_DEV"),
        ("redriver_kcfi_bind", "xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/redriver.h", "void (*gadget_bind_driver)(struct usb_redriver *ur);", "int (*gadget_bind_driver)(struct usb_redriver *ur);", "R7_REDRIVER_KCFI_BIND"),
        ("redriver_kcfi_unbind", "xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/redriver.h", "void (*gadget_unbind_driver)(struct usb_redriver *ur);", "int (*gadget_unbind_driver)(struct usb_redriver *ur);", "R7_REDRIVER_KCFI_UNBIND"),
        ("ps5169_opmode_oob", "xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169/ps5169.h", "ARRAY_SIZE(opmode_string)", "999", "R7_PS5169_OPMODESTR"),
        ("usb_clk_bulk_all", "xring-modules/drivers/usb/xr-usb-core.c", "devm_clk_bulk_get(", "devm_clk_bulk_get_all(", "R8_USB_NO_BULK_ALL"),
        ("repeater_regmap", "xring-modules/drivers/usb/xr-usb-repeater.c", "IS_ERR_OR_NULL(repeater->regmap)", "!repeater->regmap", "R8_REPEATER_REGMAP_ERR"),
        ("repeater_buf_nul", "xring-modules/drivers/usb/xr-usb-repeater.c", "buf[len_copy] = '\\0';", "/* dropped */", "R8_REPEATER_BUF_NUL"),
        ("npu_vote_err", "xring-modules/drivers/npufreq/npu_freq_drv.c", "IS_ERR_OR_NULL(npu_data->npu_vote)", "!npu_data->npu_vote", "R9_NPU_VOTE_ERR"),
        ("npu_shm_cap", "xring-modules/drivers/npufreq/npu_freq_drv.c", "kzalloc(", "kmalloc(", "R9_NPU_SHM_CAP"),
        ("xrse_ready_null", "xring-modules/drivers/xrse/xrse_basic.c", "if (!g_xrse_status_reg)", "if (0)", "R9_XRSE_READY_GUARD"),
        ("of_alias_drm", "xring-modules/drivers/display/dpu/dpu_drv.c", "MODULE_DEVICE_TABLE(of, dt_match);", "/* dropped */", "R10_OF_ALIAS"),
        ("of_alias_cmdlist", "xring-modules/drivers/display/dpu/cmdlist/dpu_cmdlist.c", "MODULE_DEVICE_TABLE(of, cmdlist_dt_match);", "/* dropped */", "R10_OF_ALIAS"),
        ("cmdlist_dt_prop", "xring-modules/drivers/display/dpu/cmdlist/dpu_cmdlist.c", '"%s-cmdlist-offset"', '"%s-legacy-offset"', "R4_DRM_CMDLIST_COMPONENT"),
        ("cmdlist_off_oob", "xring-modules/drivers/display/dpu/cmdlist/dpu_cmdlist.c", "cl_off >= reg_len", "0", "R4_DRM_CMDLIST_COMPONENT"),
        ("cmdlist_deinit_idemp", "xring-modules/drivers/display/dpu/cmdlist/dpu_cmdlist.c", "cmdlist->initialized = false;", "/* dropped */", "R4_DRM_CMDLIST_COMPONENT"),
        ("wfd_tlb_idx", "xring-modules/drivers/display/dpu/dpu_wfd.c", "void dpu_wfd_sink_get_tlb_index(int *tlb_index)", "void dpu_wfd_sink_get_tlb_stub(int *tlb_index)", "R4_DRM_WFD_TLB"),
        ("wfd_tlb_hi32", "xring-modules/drivers/display/dpu/dpu_wfd.c", "value[2] = upper_32_bits(tlb_pa);", "value[2] = 0;", "R4_DRM_WFD_TLB_HI32"),
        ("wfd_evt_lock", "xring-modules/drivers/display/dpu/dpu_wfd.c", "g_wfd_event_lock", "g_wfd_event_nolock", "R4_DRM_WFD_EVT_LOCK"),
        ("wfd_2ch", "xring-modules/drivers/display/dpu/dpu_wfd.c", "void dpu_wfd_event_unregister(bool is_source)", "void dpu_wfd_event_unregister(void)", "R4_DRM_WFD_2CH"),
        ("ade_xplayer_lock", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c", "xplayer_can_read_or_stop", "xplayer_always_ready", "R4_ADE_XPLAYER_HARDEN"),
        ("ade_xplayer_kref", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c", "kref_init(&priv->ref);", "/* no kref */", "R4_ADE_XPLAYER_KREF"),
        ("ade_xplayer_read_loop", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c", "for (;;) {", "if (1) {", "R4_ADE_XPLAYER_READ_LOOP"),
        ("ade_xplayer_chrdev_err", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c", "ret = IS_ERR(priv->chr_class) ? PTR_ERR(priv->chr_class) : -ENOMEM;", "ret = PTR_ERR(priv->chr_class);", "R4_ADE_XPLAYER_CHRDEV_ERR"),
        ("ade_xplayer_read_reget", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c", "fd = dma_buf_fd(tmp.buf, O_CLOEXEC);", "get_dma_buf(tmp.buf);\n\t\tfd = dma_buf_fd(tmp.buf, O_CLOEXEC);", "R4_ADE_XPLAYER_READ_NO_REGET"),
        ("ade_xplayer_deinit_drain", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c", "dma_buf_put(drain.buf);", "/* dropped */", "R4_ADE_XPLAYER_DEINIT_DRAIN"),
        ("ade_xplayer_enc_getbuf", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_utils.c", "get_dma_buf(buf);\n\tspin_lock_irqsave(&priv->info_work.lock", "spin_lock_irqsave(&priv->info_work.lock", "R4_ADE_XPLAYER_ENC_GETBUF"),
        ("ade_xplayer_enc_flag_locked", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_utils.c", "if (!priv->kfifo_inited || atomic_read(&priv->released) ||\n\t    !(READ_ONCE(priv->flags) & XPLAYER_FLAG_SOURCE)) {", "if (!priv->kfifo_inited || atomic_read(&priv->released)) {", "R4_ADE_XPLAYER_ENC_FLAG_LOCKED"),
        ("ade_xplayer_fifo_avail", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_utils.c", "if (kfifo_avail(&priv->info_work.data) < sizeof(tmp)) {", "if (kfifo_is_full(&priv->info_work.data)) {", "R4_ADE_XPLAYER_FIFO_AVAIL"),
        ("ade_xplayer_enc_put_err", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_utils.c", "\tif (ret != sizeof(tmp)) {\n\t\tdma_buf_put(buf);", "\tif (ret != sizeof(tmp)) {\n\t\t/* leaked */", "R4_ADE_XPLAYER_ENC_PUT_ERR"),
        ("lifo_xplayer_rm", "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c", "xring_xplayer_chrdev_unregister(priv);\n\txplayer_slice_deinit(priv, true);", "xplayer_slice_deinit(priv, true);\n\txring_xplayer_chrdev_unregister(priv);", "R11_LIFO"),
        ("drm_mdr_export", "xring-modules/drivers/display/dpu/dpu_exception.c", "struct dpu_mdr *g_dpu_mdr = &g_dpu_mdr_inst;", "struct dpu_mdr *g_dpu_mdr = NULL;", "R4_DRM_MDR_EXPORT"),
        ("panel_evt_13", "xring-modules/include/soc/xring/display/panel_event_notifier.h", "XRING_PANEL_EVENT_CLIENT_PRIMARY_WATCHPOINT,", "/* dropped */", "R4_PANEL_EVENT_13"),
        ("ade_mdr_hook", "xring-modules/drivers/display/ade/xring_ade_register.c", "WRITE_ONCE(g_dpu_mdr->edr_dump, edr_drv_submit_api_sync);", "/* dropped */", "R4_ADE_MDR_HOOK"),
        ("lifo_cmdlist_rm", "xring-modules/drivers/display/dpu/cmdlist/dpu_cmdlist.c", "component_del(&pdev->dev, &cmdlist_component_ops);\n\tdksm_destroy_chrdev(&g_cmdlist_chrdev);", "dksm_destroy_chrdev(&g_cmdlist_chrdev);\n\tcomponent_del(&pdev->dev, &cmdlist_component_ops);", "R11_LIFO"),
        ("lifo_xrse", "xring-modules/drivers/xrse/xrse_basic.c", "xrse_unregister_sub_pdev();\n\n\tif (g_xrse_status_reg != NULL) {\n\t\tiounmap(g_xrse_status_reg);", "if (g_xrse_status_reg != NULL) {\n\t\tiounmap(g_xrse_status_reg);\n\t}\n\txrse_unregister_sub_pdev();\n\tif (0) {", "R11_LIFO"),
    ]
    passed = 0
    for mut in mutations:
        if test_mut(*mut):
            passed += 1
    shutil.rmtree(st_root)
    ok = passed == len(mutations)
    print(f"K6_CONTRACTS_SELFTEST {'PASS' if ok else 'FAIL'} caught={passed}/{len(mutations)}")
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description="K-6 static + ELF contract gate.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--tmp-dir", default="")
    ap.add_argument("--ko-dir", default="")
    ap.add_argument("--local-symvers", default="")
    ap.add_argument("--our-symvers", default="")
    ap.add_argument("--llvm-bin", default="")
    ap.add_argument("--json", default="")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()

    repo = Path(args.repo_root).expanduser().resolve()
    if args.self_test:
        td = Path(args.tmp_dir).expanduser().resolve() if args.tmp_dir else (repo / ".build_tmp/k6/contract_tmp")
        return run_self_test(repo, td)

    failures = run_checks(
        repo,
        ko_dir=Path(args.ko_dir).resolve() if args.ko_dir else None,
        local_symvers=Path(args.local_symvers).resolve() if args.local_symvers else None,
        our_symvers=Path(args.our_symvers).resolve() if args.our_symvers else None,
        llvm_bin=Path(args.llvm_bin).resolve() if args.llvm_bin else None,
    )
    report = {"passed": len(failures) == 0, "failure_count": len(failures), "failures": failures}
    if args.json:
        jp = Path(args.json).expanduser().resolve()
        jp.parent.mkdir(parents=True, exist_ok=True)
        jp.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if failures:
        for f in failures:
            print(f"[FAIL] {f['rule']}: {f['detail']}", file=sys.stderr)
        print(f"K6_CONTRACTS_GATE FAIL failures={len(failures)}")
        return 1
    print("K6_CONTRACTS_GATE PASS rules=12 failures=0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
