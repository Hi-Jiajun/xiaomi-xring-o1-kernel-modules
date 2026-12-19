#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Extract real driver bodies and run 3-mode host unit tests for R8-r6 Group B (r2).

Covers:
  - mtk_pcie_wwan + wwan_gpio_pwrctl (P0-1, P0-2, P1-4, P1-5, P1-6, P1-7, P2-7)
  - vi5301 (v4 firmware, iovdd-supply, checksum flag=3, v4 measure/calib offsets P1-2)
  - xring-ade (0014 xplayer ioctl, MAX_VIDEO_TLB_COUNT=20 alignment P1-1, uninit -1)
  - pcie_xring (R8-r4 0023 33/33 regression + 0019 rebase + P1-3 insr/link_up gates)
  - Optional targeted negative mutation check + W5-B v1 baseline regression check
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
sys.dont_write_bytecode = True


def extract_function(src: str, name: str) -> str:
    """Extract a top-level C function definition by matching braces."""
    pat = re.compile(
        rf"^(?:(?:static|inline|__maybe_unused|noinline|const|unsigned|signed|struct\s+\w+|enum\s+\w+|void|int|long|bool|ssize_t|irqreturn_t|u\d+|uint\d+_t|int\d+_t)\s+)+\*?\s*{re.escape(name)}\s*\(",
        re.MULTILINE,
    )
    for m in pat.finditer(src):
        pos = m.end() - 1
        pdepth = 0
        n = len(src)
        while pos < n:
            ch = src[pos]
            if ch == "(":
                pdepth += 1
            elif ch == ")":
                pdepth -= 1
                if pdepth == 0:
                    pos += 1
                    break
            pos += 1
        while pos < n and src[pos] in " \t\r\n":
            pos += 1
        if pos >= n or src[pos] != "{":
            continue
        bdepth = 0
        i = pos
        in_str = ""
        in_line_cmt = False
        in_blk_cmt = False
        while i < n:
            ch = src[i]
            nxt = src[i + 1] if i + 1 < n else ""
            if in_line_cmt:
                if ch == "\n":
                    in_line_cmt = False
                i += 1
                continue
            if in_blk_cmt:
                if ch == "*" and nxt == "/":
                    in_blk_cmt = False
                    i += 2
                    continue
                i += 1
                continue
            if in_str:
                if ch == "\\":
                    i += 2
                    continue
                if ch == in_str:
                    in_str = ""
                i += 1
                continue
            if ch == "/" and nxt == "/":
                in_line_cmt = True
                i += 2
                continue
            if ch == "/" and nxt == "*":
                in_blk_cmt = True
                i += 2
                continue
            if ch in ("'", '"'):
                in_str = ch
                i += 1
                continue
            if ch == "{":
                bdepth += 1
            elif ch == "}":
                bdepth -= 1
                if bdepth == 0:
                    return src[m.start() : i + 1] + "\n"
            i += 1
    raise RuntimeError(f"Failed to extract function '{name}'")


def extract_function_opt(src: str, name: str) -> str:
    try:
        return extract_function(src, name)
    except RuntimeError:
        return ""


def extract_define_lines(src: str, names: list[str], optional: bool = False) -> str:
    out: list[str] = []
    for name in names:
        m = re.search(rf"^#define\s+{re.escape(name)}\b.*$", src, re.MULTILINE)
        if not m:
            if optional:
                continue
            raise RuntimeError(f"Failed to extract #define '{name}'")
        out.append(m.group(0))
    return "\n".join(out) + ("\n" if out else "")


def extract_mtk_debug_macros(src: str) -> str:
    m_start = re.search(r"^#define\s+MTK_BUG_ON\(\)", src, re.MULTILINE)
    m_end = re.search(r"^#define\s+MTK_DBG_RATELIMITED\(", src, re.MULTILINE)
    if not m_start or not m_end or m_end.start() <= m_start.start():
        raise RuntimeError("Failed to locate MTK_BUG_ON..MTK_BUG block in mtk_debug.h")
    block = src[m_start.start() : m_end.start()]
    if re.search(r"^\s*#\s*define\s+MTK_DBG_ASSERT\b", src, re.MULTILINE):
        block = "#define MTK_DBG_ASSERT\n" + block
    return block + "\n"


def strip_c_comments(src: str) -> str:
    """Strip C/C++ comments while preserving string literals and line count."""
    def _repl(m: re.Match[str]) -> str:
        s = m.group(0)
        if s.startswith(("\"", "'")):
            return s
        return "\n" * s.count("\n")
    return re.sub(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*[\s\S]*?\*/', _repl, src)


def check_source_invariants(repo: Path) -> list[dict[str, Any]]:
    checks: list[dict[str, Any]] = []

    def rec(name: str, ok: bool, detail: str) -> None:
        checks.append({"name": name, "ok": ok, "detail": detail})

    dbg = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_debug.h").read_text(encoding="utf-8")
    rec("wwan_no_mtk_dbg_assert_def", not re.search(r"^\s*#\s*define\s+MTK_DBG_ASSERT\b", dbg, re.M), "MTK_DBG_ASSERT disabled")
    rec("wwan_no_null_store", "*str = 1" not in dbg, "No *NULL = 1 store in mtk_debug.h")
    rec("wwan_warn_on_once", dbg.count("WARN_ON_ONCE(1)") >= 2, f"WARN_ON_ONCE count={dbg.count('WARN_ON_ONCE(1)')}")
    rec("wwan_mtk_bug_null_guard", "if (_mdev && _mdev->dev)" in dbg, "MTK_BUG guards _mdev and _mdev->dev")

    dpmaif = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c").read_text(encoding="utf-8")
    dpmaif_nc = strip_c_comments(dpmaif)
    rec("p0_1_no_wq_freezable", "WQ_FREEZABLE" not in dpmaif_nc, "Zero WQ_FREEZABLE flags in mtk_dpmaif.c")
    db_fn = strip_c_comments(extract_function(dpmaif, "mtk_dpmaif_doorbell_work"))
    rec(
        "p0_1_doorbell_no_blocking_rpm",
        "pm_runtime_get_if_active(" in db_fn
        and "pm_runtime_get_sync(" not in db_fn
        and "pm_runtime_put_sync(" not in db_fn,
        "mtk_dpmaif_doorbell_work uses pm_runtime_get_if_active + async pm_runtime_put",
    )
    rec(
        "new_p1_1_dpmaif_req_ret_zero_retry",
        "req_ret == 0" in db_fn and "req_ret == 0 ? 10 : 1" in db_fn and "READ_ONCE(dcb->dpmaif_pm_ready)" in db_fn,
        "mtk_dpmaif_doorbell_work retries req_ret==0 with 10 ms backoff while dpmaif_pm_ready",
    )
    dp_susp = strip_c_comments(extract_function(dpmaif, "mtk_dpmaif_suspend"))
    dp_exit = strip_c_comments(extract_function(dpmaif, "mtk_dpmaif_doorbell_task_exit"))
    rec(
        "p2_a_dpmaif_suspend_double_hrtimer_cancel",
        0 <= dp_susp.find("hrtimer_cancel(") < dp_susp.find("cancel_work_sync(") < dp_susp.rfind("hrtimer_cancel("),
        "mtk_dpmaif_suspend cancels hrtimer both before and after cancel_work_sync",
    )
    rec(
        "p2_a_dpmaif_exit_double_hrtimer_cancel",
        0 <= dp_exit.find("hrtimer_cancel(") < dp_exit.find("flush_workqueue(") < dp_exit.rfind("hrtimer_cancel("),
        "mtk_dpmaif_doorbell_task_exit cancels hrtimer both before and after flush_workqueue",
    )
    tx_db_fn = strip_c_comments(extract_function(dpmaif, "mtk_dpmaif_tx_doorbell"))
    rec(
        "p0_1_tx_doorbell_no_blocking_rpm",
        "pm_runtime_get_if_active(" in tx_db_fn
        and "pm_runtime_get_sync(" not in tx_db_fn
        and "pm_runtime_put_sync(" not in tx_db_fn,
        "mtk_dpmaif_tx_doorbell uses pm_runtime_get_if_active + async pm_runtime_put",
    )

    cldma_t800 = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/t800/mtk_cldma_drv_t800.c").read_text(encoding="utf-8")
    rec("wwan_cldma_atomic_fetch_inc_wake", "atomic_fetch_inc(&txq->req_budget) == 0" in cldma_t800 and "trb_waitq" in cldma_t800, "CLDMA TX done 0->1 wake_up present")
    tx_done = extract_function(cldma_t800, "mtk_cldma_tx_done_work")
    rec("p0_2_cldma_mtk_bug_breaks", bool(re.search(r"MTK_BUG\(mdev\);\s*(?:skb_missing\s*=\s*true;\s*)?break;", tx_done)), "mtk_cldma_tx_done_work breaks on !req->skb")

    port_c = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_port.c").read_text(encoding="utf-8")
    tx_cmp = extract_function(port_c, "mtk_port_tx_complete")
    rec("p0_2_port_mtk_bug_returns", bool(re.search(r"MTK_BUG\([^)]*\);\s*return\s+0;", tx_cmp)), "mtk_port_tx_complete returns 0 on kref==0")
    vq_en = extract_function(port_c, "mtk_port_vq_enable")
    vq_dis = extract_function(port_c, "mtk_port_vq_disable")
    rec("p1_4_port_vq_eshutdown", "-ESHUTDOWN" in vq_en and "-ESHUTDOWN" in vq_dis and "READ_ONCE(trb->status)" in vq_en and "READ_ONCE(trb->status)" in vq_dis, "mtk_port_vq_{enable,disable} return -ESHUTDOWN with READ_ONCE")

    cp = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_ctrl_plane.c").read_text(encoding="utf-8")
    rec("wwan_ctrl_trans_null_no_deref", "MTK_ERR(trans->mdev" not in cp, "mtk_ctrl_trb_process does not deref NULL trans")
    rec("p2_7_ctrl_vqs_empty_le_zero", "get_tx_budget(trans->dev[idx], vq) <= 0" in cp, "mtk_ctrl_vqs_is_empty skips budget <= 0")
    srv_exit = extract_function(cp, "mtk_ctrl_trb_srv_exit")
    rec("p2_7_ctrl_srv_exit_null_before_free", 0 <= srv_exit.find("trans->trb_srv[i], NULL") < srv_exit.find("devm_kfree("), "mtk_ctrl_trb_srv_exit clears slot before kfree")

    pwr_c = (repo / "xring-modules/drivers/modem/mediatek/wwan/pwrctl/device/mtk_pwrctl_device.c").read_text(encoding="utf-8")
    mdee_fn = extract_function(pwr_c, "mtk_pwrctl_trigger_MDEE")
    rec("p1_5_mdee_async_no_mdelay", "schedule_work(" in mdee_fn and "mdelay(" not in mdee_fn and "spin_lock_irqsave(" in mdee_fn, "mtk_pwrctl_trigger_MDEE schedules async work under spinlock without mdelay")
    rec("p1_5_mdee_cancel_work_sync", "cancel_work_sync(&dm->mdee_work)" in pwr_c, "mtk_pwrctl_dev_uninit cancels mdee_work")

    wwan_c = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_wwan_legacy.c").read_text(encoding="utf-8")
    recv_fn = extract_function(wwan_c, "mtk_wwan_data_recv")
    rec("p1_6_wwan_pskb_may_pull", "pskb_may_pull(skb, 1)" in recv_fn and "pskb_may_pull(skb, sizeof(struct iphdr))" in recv_fn and "pskb_may_pull(skb, sizeof(struct ipv6hdr))" in recv_fn, "mtk_wwan_data_recv uses pskb_may_pull for 1/iphdr/ipv6hdr")

    fsm_c = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_fsm.c").read_text(encoding="utf-8")
    fsm_sub = extract_function(fsm_c, "mtk_fsm_evt_submit")
    fsm_pause = extract_function(fsm_c, "mtk_fsm_pause")
    rec("p1_7_fsm_submit_etimedout", "-ETIMEDOUT" in fsm_sub and "READ_ONCE(event->status)" in fsm_sub, "mtk_fsm_evt_submit returns -ETIMEDOUT on timeout")
    rec("p1_7_fsm_pause_bounded", "wait_for_completion_timeout(" in fsm_pause and "wait_for_completion(" not in fsm_pause, "mtk_fsm_pause uses wait_for_completion_timeout")
    clr_pos = fsm_pause.find("clear_bit(EVT_TF_PAUSE")
    rec(
        "new_p1_3_fsm_pause_timeout_wake",
        clr_pos >= 0 and fsm_pause.find("wake_up_process(fsm->fsm_handler)", clr_pos) > clr_pos,
        "mtk_fsm_pause calls wake_up_process after clear_bit(EVT_TF_PAUSE) on timeout",
    )
    pm_c = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_pm.c").read_text(encoding="utf-8")
    pm_susp = strip_c_comments(extract_function(pm_c, "mtk_pm_suspend_device"))
    rec(
        "new_p1_3_pm_suspend_checks_fsm_pause",
        "ret = mtk_fsm_pause(mdev);" in pm_susp
        and "-ETIMEDOUT ? -EBUSY : ret" in pm_susp
        and pm_susp.find("ret = mtk_fsm_pause(mdev);") < pm_susp.find("mtk_pm_entity_suspend("),
        "mtk_pm_suspend_device checks mtk_fsm_pause and maps -ETIMEDOUT to -EBUSY",
    )

    dpu_h = (repo / "graphics/dpu_hw/dpu/dpu_hw_common.h").read_text(encoding="utf-8")
    xp_h = (repo / "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.h").read_text(encoding="utf-8")
    m_dpu = re.search(r"^#define\s+MAX_VIDEO_TLB_COUNT\s+(\d+)", dpu_h, re.M)
    m_xp = re.search(r"^#define\s+XPLAYER_WFD_TLB_MAX\s+(\d+)", xp_h, re.M)
    rec("p1_1_ade_tlb_matches_dpu", bool(m_dpu and m_xp and int(m_dpu.group(1)) == int(m_xp.group(1)) == 20), f"MAX_VIDEO_TLB_COUNT={m_dpu.group(1) if m_dpu else None} XPLAYER_WFD_TLB_MAX={m_xp.group(1) if m_xp else None}")

    tof_h = (repo / "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.h").read_text(encoding="utf-8")
    tof_api = (repo / "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof_api.c").read_text(encoding="utf-8")
    rec("vi5301_v4_fw_name", "com.xring.cam_tof.vi5301_v4_20250523.bin" in tof_api and "vi5301_v3_20241108" not in tof_api, "v4 firmware name only")
    rec("p1_2_vi5301_reftof_reg", "#define XRISP_TOF_REG_REFTOF_BIN 0x09" in tof_h, "XRISP_TOF_REG_REFTOF_BIN=0x09 defined")
    meas_fn = extract_function(tof_api, "xrisp_tof_get_measure_data")
    rec(
        "p1_2_vi5301_v4_measure_offsets",
        "XRISP_TOF_REG_REFTOF_BIN" in meas_fn
        and "buf[5]" in meas_fn
        and "buf[7]" in meas_fn
        and "buf[6]" in meas_fn
        and "buf[16] <= 50" in meas_fn
        and "<< 11" in meas_fn
        and "<< 3" in meas_fn
        and "if (peak == 0)" in meas_fn,
        "xrisp_tof_get_measure_data uses v4 offsets and peak==0 guard",
    )
    cal_fn = extract_function(tof_api, "xrisp_tof_offset_calibration")
    rec("p1_2_vi5301_v4_calib_tof2", "buf[7]" in cal_fn and "buf[6]" in cal_fn and "buf[1]" not in cal_fn and "buf[2]" not in cal_fn, "xrisp_tof_offset_calibration uses buf[6..7]")
    start_fn = extract_function(tof_api, "xrisp_tof_start_continuous_measure")
    stop_fn = extract_function(tof_api, "xrisp_tof_stop_continuous_measure")
    rec("p2_8_vi5301_checksum_flag3", "flag = 3;" in start_fn and "flag = 3;" in stop_fn, "start/stop continuous set flag=3 before check_sum")
    tof_c = (repo / "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.c").read_text(encoding="utf-8")
    rec("vi5301_two_reg_gets", tof_c.count("devm_regulator_get(") == 2, f"devm_regulator_get count={tof_c.count('devm_regulator_get(')}")

    pcie = (repo / "xring-modules/drivers/pci/pcie-xring.c").read_text(encoding="utf-8")
    rec("pcie_0023_demux_irq", "generic_handle_demux_domain_irq(" in pcie and "generic_handle_domain_irq(" not in pcie, "0023 demux dispatch preserved")
    rec("pcie_h29_excluded_port_lock", "DEFINE_SPINLOCK(xring_pcie_port_lock)" in pcie, "85e98c6 port_lock preserved")
    rec("pcie_h29_excluded_dt_lookup", "for_each_matching_node(np, xring_pcie_of_match)" in pcie, "85e98c6 DT PCI domain lookup preserved")
    rec("pcie_h29_excluded_bound_getter", "xring_pcie_get_bound_pdev_by_port(" in pcie, "85e98c6 bound getter preserved")
    rec("pcie_h29_excluded_remove_clear", "pdev_list[xring_pcie->port_num] = NULL;" in pcie, "remove clears pdev_list")
    rec("pcie_h29_no_early_write_once", "WRITE_ONCE(pdev_list" not in pcie and "compat_by_port" not in pcie, "No H29 WRITE_ONCE(pdev_list) or compat_by_port")
    rec("pcie_0019_complete_cb", ".complete = xring_pcie_resume_complete," in pcie, "dev_pm_ops.complete wired")
    rec("pcie_0019_l1ss_support", "pci->l1ss_support = true;" in pcie, "l1ss_support enabled")
    rn_fn = extract_function(pcie, "xring_pcie_resume_noirq")
    err_pos = rn_fn.find("err_resume:")
    err_tail = rn_fn[err_pos:] if err_pos >= 0 else ""
    rec(
        "p1_3_pcie_err_resume_keeps_insr",
        err_pos >= 0 and "WRITE_ONCE(xring_pcie->insr, false)" not in err_tail and "WRITE_ONCE(xring_pcie->insr, true)" in err_tail,
        "err_resume keeps insr=true",
    )
    pcie_h = (repo / "xring-modules/drivers/pci/pcie-xring.h").read_text(encoding="utf-8")
    rec(
        "new_p1_2_pcie_h_pll_enabled_no_iommu",
        "pll_enabled;" in pcie_h and "linux/iommu.h" not in pcie_h,
        "pcie-xring.h defines pll_enabled without re-adding linux/iommu.h",
    )
    unwind_syms = [
        "xring_pcie_dev_rst_assert(",
        "clk_disable_unprepare(",
        "xring_pcie_diffbuf_shutdown(",
        "xring_pcie_hss2_dbi_rst(",
        "xring_pcie_clk_disable(",
    ]
    unwind_pos = [err_tail.find(s) for s in unwind_syms]
    rec(
        "new_p1_2_pcie_err_resume_reverse_unwind",
        all(p >= 0 for p in unwind_pos) and unwind_pos == sorted(unwind_pos),
        f"err_resume unwinds in reverse order: {dict(zip(unwind_syms, unwind_pos))}",
    )
    sn_fn = strip_c_comments(extract_function(pcie, "xring_pcie_suspend_noirq"))
    save_pos = sn_fn.find("xring_pcie_save_l1ss_ctrl(")
    rec(
        "new_p1_2_pcie_suspend_noirq_short_circuit",
        0 <= sn_fn.find("!xring_pcie->clk_enable && !xring_pcie->pll_enabled") < save_pos
        and "READ_ONCE(xring_pcie->insr)" in sn_fn[:save_pos],
        "xring_pcie_suspend_noirq short-circuits before DBI access when insr && !clk_enable && !pll_enabled",
    )
    re_fn = extract_function(pcie, "xring_pcie_resume_early")
    rc_fn = extract_function(pcie, "xring_pcie_resume_complete")
    rec("p1_3_pcie_early_complete_gated", "dw_pcie_link_up(pci)" in re_fn and "insr" in re_fn and "dw_pcie_link_up(pci)" in rc_fn and "insr" in rc_fn, "resume_early/complete gate on insr and dw_pcie_link_up")

    rm_fn = strip_c_comments(extract_function(pcie, "xring_pcie_remove"))
    p_drpm = rm_fn.find("xring_pcie_disable_rpm(")
    p_ce = rm_fn.find("xring_pcie_clk_enable(")
    p_crg = rm_fn.find("xring_pcie_crg_init(")
    p_sid = rm_fn.find("xring_pcie_sys_int_deinit(")
    p_hd = rm_fn.find("dw_pcie_host_deinit(")
    p_cd_pre = rm_fn.find("xring_pcie_clk_disable(", p_crg, p_sid) if (p_crg >= 0 and p_sid > p_crg) else -1
    rec(
        "new_p1_r3_1_pcie_remove_restores_clk_and_crg",
        0 <= p_drpm < p_ce < p_crg < p_cd_pre < p_sid < p_hd and "!xring_pcie->clk_enable" in rm_fn[p_drpm:p_sid],
        "xring_pcie_remove restores clk+crg before sys_int_deinit/host_deinit and unwinds clk on crg_init failure",
    )
    sid_fn = strip_c_comments(extract_function(pcie, "xring_pcie_sys_int_deinit"))
    rd_own = strip_c_comments(extract_function(pcie, "xring_pcie_rd_own_conf"))
    wr_own = strip_c_comments(extract_function(pcie, "xring_pcie_wr_own_conf"))
    rd_apb = strip_c_comments(extract_function(pcie, "xring_pcie_read_apb32_to_dbi"))
    wr_apb = strip_c_comments(extract_function(pcie, "xring_pcie_write_apb32_to_dbi"))
    rc_rst = strip_c_comments(extract_function(pcie, "xring_pcie_rc_rst_assert"))
    sl_fn = strip_c_comments(extract_function(pcie, "xring_pcie_stop_link"))
    lu_fn = strip_c_comments(extract_function(pcie, "xring_pcie_link_up"))
    rec(
        "new_p1_r3_1_pcie_gated_mmio_helpers",
        all("clk_enable" in fn for fn in (sid_fn, rd_own, wr_own, rd_apb, wr_apb, rc_rst, sl_fn, lu_fn))
        and "~0U" in rd_own
        and "PCIBIOS_DEVICE_NOT_FOUND" in rd_own
        and "PCIBIOS_DEVICE_NOT_FOUND" in wr_own,
        "PCIe sys_int_deinit, own_conf, apb32 DBI, rc_rst_assert, stop_link, and link_up guard MMIO on clk_enable",
    )
    add_fn = strip_c_comments(extract_function(pcie, "xring_add_pcie_port"))
    rr_fn = strip_c_comments(extract_function(pcie, "xring_pcie_runtime_resume"))
    rec(
        "p2_1_pcie_sys_irq_requested_tracked",
        "sys_irq_requested;" in pcie_h
        and "linux/iommu.h" not in pcie_h
        and "sys_irq_requested = true;" in add_fn
        and "sys_irq_requested = true;" in rr_fn
        and "xring_pcie->sys_irq_requested" in sid_fn
        and "sys_irq_requested = false;" in sid_fn,
        "sys_irq_requested tracked across add_port/runtime_resume/sys_int_deinit without linux/iommu.h",
    )

    return checks


def generate_includes(repo: Path, inc_dir: Path, for_v1_compat: bool = False) -> None:
    if inc_dir.exists():
        shutil.rmtree(inc_dir)
    inc_dir.mkdir(parents=True, exist_ok=True)

    # 1. WWAN (ctrl/port/pwrctl)
    dbg_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_debug.h").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_debug_macros.inc").write_text(extract_mtk_debug_macros(dbg_src), encoding="utf-8")

    cldma_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_cldma.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_cldma_get_tx_budget.inc").write_text(
        extract_function(cldma_src, "mtk_cldma_get_tx_budget"), encoding="utf-8"
    )

    ctrl_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_ctrl_plane.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_ctrl_vqs_is_empty.inc").write_text(
        "\n".join(
            extract_function(ctrl_src, fn)
            for fn in ("mtk_ctrl_vqs_is_empty", "mtk_ctrl_vqs_flush", "mtk_ctrl_trb_srv_exit")
        ),
        encoding="utf-8",
    )

    port_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_port.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_port_vq.inc").write_text(
        extract_function(port_src, "mtk_port_kthread_stopping")
        + "\n"
        + extract_function(port_src, "mtk_port_vq_enable")
        + "\n"
        + extract_function(port_src, "mtk_port_vq_disable"),
        encoding="utf-8",
    )

    pwr_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/pwrctl/device/mtk_pwrctl_device.c").read_text(encoding="utf-8")
    pwr_parts = [extract_function(pwr_src, "mtk_pwrctl_fldr_remove_rescan")]
    for fn in ("mtk_pwrctl_pulse_modem_dump", "mtk_pwrctl_mdee_work"):
        body = extract_function_opt(pwr_src, fn)
        if body:
            pwr_parts.append(body)
        elif not for_v1_compat:
            raise RuntimeError(f"Missing required pwrctl helper '{fn}'")
    for fn in ("mtk_pwrctl_trigger_exception", "mtk_pwrctl_trigger_MDEE", "mtk_pwrctl_dev_param_init", "mtk_pwrctl_dev_param_uninit", "mtk_pwrctl_dev_init", "mtk_pwrctl_dev_uninit"):
        pwr_parts.append(extract_function(pwr_src, fn))
    (inc_dir / "extracted_mtk_pwrctl.inc").write_text("\n".join(pwr_parts), encoding="utf-8")

    # 1b. WWAN (dpmaif/cldma_t800/port_tx_complete/wwan_recv/fsm/dev/bm/pci)
    dp_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_dpmaif.inc").write_text(
        "\n".join(
            extract_function(dp_src, fn)
            for fn in (
                "mtk_dpmaif_doorbell_task_init",
                "mtk_dpmaif_doorbell_task_exit",
                "mtk_dpmaif_doorbell_work",
                "mtk_dpmaif_sw_wait_tx_stop",
                "mtk_dpmaif_suspend",
                "mtk_dpmaif_resume",
                "mtk_dpmaif_suspend_late",
            )
        ),
        encoding="utf-8",
    )
    cldma_t800_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/t800/mtk_cldma_drv_t800.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_cldma_tx_done.inc").write_text(
        extract_function(cldma_t800_src, "mtk_cldma_tx_done_work"), encoding="utf-8"
    )
    (inc_dir / "extracted_mtk_port_tx_complete.inc").write_text(
        extract_function(port_src, "mtk_port_tx_complete"), encoding="utf-8"
    )
    wwan_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_wwan_legacy.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_wwan_recv.inc").write_text(
        extract_function(wwan_src, "mtk_wwan_set_skb") + "\n" + extract_function(wwan_src, "mtk_wwan_data_recv"),
        encoding="utf-8",
    )
    fsm_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_fsm.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_fsm.inc").write_text(
        extract_define_lines(fsm_src, ["BLOCKING_EVT_TIMEOUT"])
        + "\n"
        + "\n".join(extract_function(fsm_src, fn) for fn in ("mtk_fsm_evt_finish", "mtk_fsm_pause", "mtk_fsm_evt_submit")),
        encoding="utf-8",
    )
    dev_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dev.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_dev_exit.inc").write_text(extract_function(dev_src, "mtk_dev_exit"), encoding="utf-8")
    pm_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_pm.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_pm_suspend.inc").write_text(extract_function(pm_src, "mtk_pm_suspend_device"), encoding="utf-8")
    bm_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_bm.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_bm_exit.inc").write_text(extract_function(bm_src, "mtk_bm_exit"), encoding="utf-8")
    mpci_src = (repo / "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_pci.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_mtk_pci_irq.inc").write_text(extract_function(mpci_src, "mtk_pci_irq_handler"), encoding="utf-8")

    # 2. VI5301
    tof_h = (repo / "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.h").read_text(encoding="utf-8")
    reftof_def = extract_define_lines(tof_h, ["XRISP_TOF_REG_REFTOF_BIN"], optional=for_v1_compat)
    if not reftof_def:
        reftof_def = "#define XRISP_TOF_REG_REFTOF_BIN 0x09\n"
    tof_c = (repo / "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_vi5301_core.inc").write_text(
        reftof_def
        + extract_define_lines(tof_c, ["XRISP_TOF_AVDD_UV", "XRISP_TOF_IOVDD_UV"])
        + "\n"
        + "\n".join(extract_function(tof_c, fn) for fn in ("tof_regulator_power", "__power_on", "__power_off", "tof_parse_dt")),
        encoding="utf-8",
    )

    tof_api = (repo / "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof_api.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_vi5301_api.inc").write_text(
        extract_define_lines(tof_api, ["XRISP_TOF_FIRMWARE_NUM", "XRISP_TOF_FIRMWARE_NAME"])
        + "\n"
        + "\n".join(
            extract_function(tof_api, fn)
            for fn in (
                "load_firmware",
                "debug_dump_reg",
                "wait_for_cpu_ready",
                "init_firmware",
                "calculate_pileup_bias",
                "calculate_confidence",
                "check_sum",
                "xrisp_tof_single_measure",
                "xrisp_tof_start_continuous_measure",
                "xrisp_tof_stop_continuous_measure",
                "xrisp_tof_get_measure_data",
                "xrisp_tof_offset_calibration",
            )
        ),
        encoding="utf-8",
    )

    # 3. xring-ade
    dpu_h = (repo / "graphics/dpu_hw/dpu/dpu_hw_common.h").read_text(encoding="utf-8")
    xp_h = (repo / "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.h").read_text(encoding="utf-8")
    (inc_dir / "extracted_xplayer_defs.inc").write_text(
        extract_define_lines(dpu_h, ["MAX_VIDEO_TLB_COUNT"])
        + extract_define_lines(xp_h, ["XPLAYER_WFD_TLB_MAX"]),
        encoding="utf-8",
    )
    xp_utils = (repo / "xring-modules/drivers/display/ade/xplayer/xring_xplayer_utils.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_xplayer_utils.inc").write_text(
        extract_function(xp_utils, "xplayer_sink_enqueue_buf")
        + "\n"
        + extract_function(xp_utils, "xplayer_set_display_dma_buf"),
        encoding="utf-8",
    )
    xp_drv = (repo / "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_xplayer_drv.inc").write_text(
        "\n".join(
            extract_function(xp_drv, fn)
            for fn in (
                "xplayer_sink_work",
                "xplayer_can_read_or_stop",
                "xplayer_slice_init",
                "xplayer_test_buf_fd",
                "xring_xplayer_ioctl",
                "xring_xplayer_read",
                "xplayer_drv_register",
                "xplayer_drv_unregister",
                "xplayer_get_device",
            )
        ),
        encoding="utf-8",
    )

    # 4. pcie_xring (0023 + 0019 + real xring_pcie_set_speed)
    pcie_src = (repo / "xring-modules/drivers/pci/pcie-xring.c").read_text(encoding="utf-8")
    (inc_dir / "extracted_pcie_xring_funcs.inc").write_text(
        extract_function(pcie_src, "xring_pcie_sys_irq_handler")
        + "\n"
        + extract_function(pcie_src, "xring_handle_msi_irq"),
        encoding="utf-8",
    )
    (inc_dir / "extracted_pcie_0019.inc").write_text(
        "\n".join(
            extract_function(pcie_src, fn)
            for fn in (
                "xring_pcie_status_update",
                "xring_pcie_read_apb32_to_dbi",
                "xring_pcie_write_apb32_to_dbi",
                "xring_pcie_rd_own_conf",
                "xring_pcie_wr_own_conf",
                "xring_pcie_rc_rst_assert",
                "xring_pcie_rc_deinit",
                "xring_pcie_stop_link",
                "xring_pcie_link_up",
                "enable_sys_int_store",
                "xring_pcie_mem_shutdown",
                "xring_pcie_mask_sys_int",
                "xring_pcie_sys_int_deinit",
                "xring_add_pcie_port",
                "xring_pcie_hss2_top_doze_unmask",
                "xring_pcie_irq_save_restore",
                "xring_pcie_set_target_speed",
                "xring_pcie_xfer_pending",
                "xring_pcie_set_speed",
                "xring_pcie_clk_enable",
                "xring_pcie_clk_disable",
                "xring_pcie_suspend_noirq",
                "xring_pcie_resume_noirq",
                "xring_pcie_resume_early",
                "xring_pcie_resume_complete",
                "xring_pcie_runtime_suspend",
                "xring_pcie_runtime_resume",
                "xring_pcie_remove",
                "xring_pcie_disable_ordering",
                "xring_pcie_disable_data_trans",
            )
        ),
        encoding="utf-8",
    )


def sanitize_text(text: str, replacements: list[tuple[str, str]]) -> str:
    for old, new in replacements:
        if old:
            text = text.replace(old, new)
    return text


def run_suite(
    cc: str,
    mode: str,
    flags: list[str],
    env_extra: dict[str, str],
    src: Path,
    inc_dir: Path,
    bin_path: Path,
    timeout_sec: int = 30,
) -> dict[str, Any]:
    t0 = time.monotonic()
    cmd = [cc, "-std=gnu11", *flags, "-I", str(inc_dir), str(src), "-o", str(bin_path)]
    cp = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
    if cp.returncode != 0:
        return {
            "suite": src.stem,
            "mode": mode,
            "ok": False,
            "stage": "compile",
            "rc": cp.returncode,
            "output": cp.stdout,
            "elapsed_sec": round(time.monotonic() - t0, 3),
        }
    env = dict(os.environ)
    env.update(env_extra)
    rc_cmd = [str(bin_path)]
    used_setarch = False
    try:
        rp = subprocess.run(rc_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=timeout_sec)
        if rp.returncode != 0 and mode == "tsan" and "unexpected memory mapping" in rp.stdout and shutil.which("setarch"):
            rc_cmd = ["setarch", os.uname().machine, "-R", str(bin_path)]
            rp = subprocess.run(rc_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=timeout_sec)
            used_setarch = True
    except subprocess.TimeoutExpired as exc:
        out = (exc.stdout or "") if isinstance(exc.stdout, str) else ""
        return {
            "suite": src.stem,
            "mode": mode,
            "ok": False,
            "stage": "timeout",
            "rc": 124,
            "checks": 0,
            "setarch_no_aslr": used_setarch,
            "output": f"TIMEOUT after {timeout_sec}s\n{out}",
            "elapsed_sec": round(time.monotonic() - t0, 3),
        }
    m = re.search(r"checks=(\d+)", rp.stdout)
    return {
        "suite": src.stem,
        "mode": mode,
        "ok": rp.returncode == 0,
        "stage": "run",
        "rc": rp.returncode,
        "checks": int(m.group(1)) if m else 0,
        "setarch_no_aslr": used_setarch,
        "output": rp.stdout.strip(),
        "elapsed_sec": round(time.monotonic() - t0, 3),
    }


def make_mutation_specs() -> list[tuple[str, str, str, str, str]]:
    """(name, suite_stem, rel_file, old_text, new_text)"""
    return [
        (
            "P0_1a_readd_wq_freezable",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c",
            "WQ_HIGHPRI | WQ_UNBOUND | WQ_MEM_RECLAIM,",
            "WQ_HIGHPRI | WQ_FREEZABLE | WQ_UNBOUND | WQ_MEM_RECLAIM,",
        ),
        (
            "P0_1b_readd_pm_runtime_get_sync",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c",
            "rpm_ret = pm_runtime_get_if_active(DCB_TO_DEV(dcb));",
            "rpm_ret = pm_runtime_get_sync(DCB_TO_DEV(dcb));",
        ),
        (
            "P0_1c_readd_pm_runtime_put_sync",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c",
            "if (rpm_ret > 0)\n\t\tpm_runtime_put(DCB_TO_DEV(dcb));",
            "if (rpm_ret > 0)\n\t\tpm_runtime_put_sync(DCB_TO_DEV(dcb));",
        ),
        (
            "P0_2a_cldma_mtk_bug_fallthrough",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/t800/mtk_cldma_drv_t800.c",
            "MTK_BUG(mdev);\n\t\t\tskb_missing = true;\n\t\t\tbreak;",
            "MTK_BUG(mdev);\n\t\t\t/* mutated fallthrough */",
        ),
        (
            "P0_2b_port_mtk_bug_fallthrough",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_port.c",
            "MTK_BUG(port->port_mngr->ctrl_blk->mdev);\n\t\treturn 0;",
            "MTK_BUG(port->port_mngr->ctrl_blk->mdev);\n\t\t/* mutated fallthrough */",
        ),
        (
            "P1_1_ade_tlb_max_4",
            "test_fix_r8_r6_xring_ade",
            "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.h",
            "#define XPLAYER_WFD_TLB_MAX 20",
            "#define XPLAYER_WFD_TLB_MAX 4",
        ),
        (
            "P1_2a_vi5301_v3_measure_offsets",
            "test_fix_r8_r6_vi5301",
            "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof_api.c",
            "tof2 = (int16_t)(((uint16_t)buf[7] << 8) | (uint16_t)buf[6]);",
            "tof2 = (int16_t)(((uint16_t)buf[2] << 8) | (uint16_t)buf[1]);",
        ),
        (
            "P1_2b_vi5301_v3_conf_buf3",
            "test_fix_r8_r6_vi5301",
            "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof_api.c",
            "if (noise > 90000 && buf[16] <= 50 && ratio < 850)",
            "if (noise > 90000 && buf[3] <= 50 && ratio < 850)",
        ),
        (
            "P1_2c_vi5301_no_peak_zero_guard",
            "test_fix_r8_r6_vi5301",
            "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof_api.c",
            "if (peak == 0) {\n\t\tconfidence = 0;\n\t} else {",
            "if (0) {\n\t\tconfidence = 0;\n\t} else {",
        ),
        (
            "P1_3a_pcie_err_resume_clears_insr",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (clk_on)\n\t\txring_pcie_clk_disable(xring_pcie);\n\tWRITE_ONCE(xring_pcie->insr, true);",
            "\tif (clk_on)\n\t\txring_pcie_clk_disable(xring_pcie);\n\tWRITE_ONCE(xring_pcie->insr, false);",
        ),
        (
            "P1_3b_pcie_resume_early_ungated",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "if (READ_ONCE(xring_pcie->insr) || !dw_pcie_link_up(pci)) {\n\t\tdev_warn(dev, \"%s: skip resume early",
            "if (0) {\n\t\tdev_warn(dev, \"%s: skip resume early",
        ),
        (
            "P1_4_port_vq_returns_pos1",
            "test_fix_r8_r6_wwan_tmi_pwrctl",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_port.c",
            "else\n\t\t\tret = -ESHUTDOWN;",
            "else\n\t\t\tret = status;",
        ),
        (
            "P1_5_pwrctl_mdee_mdelay_in_irq",
            "test_fix_r8_r6_wwan_tmi_pwrctl",
            "xring-modules/drivers/modem/mediatek/wwan/pwrctl/device/mtk_pwrctl_device.c",
            "if (!schedule_work(&dm->mdee_work)) {",
            "mdelay(15);\n\tif (!schedule_work(&dm->mdee_work)) {",
        ),
        (
            "P1_6_wwan_recv_no_pskb_pull_iph",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_wwan_legacy.c",
            "pskb_may_pull(skb, sizeof(struct iphdr))",
            "skb->len >= sizeof(struct iphdr)",
        ),
        (
            "P1_7_fsm_submit_returns_zero_on_timeout",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_fsm.c",
            "ret = -ETIMEDOUT;\n\t\t} else {",
            "ret = status;\n\t\t} else {",
        ),
        (
            "P2_7_ctrl_vqs_empty_eq_zero",
            "test_fix_r8_r6_wwan_tmi_pwrctl",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_ctrl_plane.c",
            "get_tx_budget(trans->dev[idx], vq) <= 0",
            "get_tx_budget(trans->dev[idx], vq) == 0",
        ),
        (
            "NEW_P1_1a_dpmaif_drop_req_ret_zero",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c",
            "if ((req_ret == -EINPROGRESS || req_ret == 1 ||\n\t\t\t     req_ret == 0) &&",
            "if ((req_ret == -EINPROGRESS || req_ret == 1) &&",
        ),
        (
            "NEW_P1_1b_dpmaif_req_ret_zero_1ms",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c",
            "req_ret == 0 ? 10 : 1",
            "1",
        ),
        (
            "P2_A_dpmaif_suspend_no_2nd_hrtimer_cancel",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c",
            "\t\tif (cancel_work_sync(&dcb->doorbell_work))\n\t\t\tatomic_set(&dcb->doorbell_pending, 1);\n\t\tif (hrtimer_cancel(&dcb->doorbell_timer))\n\t\t\tatomic_set(&dcb->doorbell_pending, 1);",
            "\t\tif (cancel_work_sync(&dcb->doorbell_work))\n\t\t\tatomic_set(&dcb->doorbell_pending, 1);",
        ),
        (
            "NEW_P1_2a_pcie_err_resume_skip_pll",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "if (pll_on && xring_pcie->pll_enabled) {",
            "if (0) {",
        ),
        (
            "NEW_P1_2b_pcie_err_resume_skip_clk",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (clk_on)\n\t\txring_pcie_clk_disable(xring_pcie);",
            "\tif (0)\n\t\txring_pcie_clk_disable(xring_pcie);",
        ),
        (
            "NEW_P1_2c_pcie_suspend_no_short_circuit",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "if (READ_ONCE(xring_pcie->insr) &&\n\t    !xring_pcie->clk_enable && !xring_pcie->pll_enabled) {",
            "if (0) {",
        ),
        (
            "NEW_P1_3a_pm_ignore_fsm_pause_timeout",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_pm.c",
            "\tret = mtk_fsm_pause(mdev);\n\tif (ret) {\n\t\tMTK_ERR(mdev, \"Failed to pause fsm when suspend, ret = %d\\n\", ret);\n\t\treturn ret == -ETIMEDOUT ? -EBUSY : ret;\n\t}",
            "\tmtk_fsm_pause(mdev);",
        ),
        (
            "NEW_P1_3b_fsm_pause_timeout_no_wake",
            "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
            "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_fsm.c",
            "\t\tclear_bit(EVT_TF_PAUSE, &fsm->t_flag);\n\t\tif (fsm->fsm_handler)\n\t\t\twake_up_process(fsm->fsm_handler);",
            "\t\tclear_bit(EVT_TF_PAUSE, &fsm->t_flag);",
        ),
        (
            "NEW_P1_R3_1a_pcie_remove_skip_clk_restore",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\txring_pcie_remove_sysfs(dev);\n\tif (!xring_pcie->clk_enable) {",
            "\txring_pcie_remove_sysfs(dev);\n\tif (0) {",
        ),
        (
            "NEW_P1_R3_1b_pcie_remove_skip_crg_init",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\t\t\tret = xring_pcie_crg_init(pdev);\n\t\t\tif (ret) {\n\t\t\t\tdev_warn(dev, \"failed to init crg for remove: %d\\n\", ret);",
            "\t\t\tret = 0;\n\t\t\tif (ret) {\n\t\t\t\tdev_warn(dev, \"failed to init crg for remove: %d\\n\", ret);",
        ),
        (
            "NEW_P1_R3_1c_pcie_remove_skip_crg_fail_unwind",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\t\t\t\tdev_warn(dev, \"failed to init crg for remove: %d\\n\", ret);\n\t\t\t\txring_pcie_clk_disable(xring_pcie);",
            "\t\t\t\tdev_warn(dev, \"failed to init crg for remove: %d\\n\", ret);",
        ),
        (
            "NEW_P1_R3_1d_pcie_sys_int_deinit_ungated_mask",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (xring_pcie->clk_enable)\n\t\txring_pcie_mask_sys_int(xring_pcie);",
            "\txring_pcie_mask_sys_int(xring_pcie);",
        ),
        (
            "NEW_P1_R3_1e_pcie_rd_own_conf_ungated",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (PCI_SLOT(devfn) || !xring_pcie->clk_enable) {\n\t\t*val = ~0U;",
            "\tif (PCI_SLOT(devfn)) {\n\t\t*val = ~0U;",
        ),
        (
            "NEW_P1_R3_1f_pcie_wr_own_conf_ungated",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (PCI_SLOT(devfn) || !xring_pcie->clk_enable)\n\t\treturn PCIBIOS_DEVICE_NOT_FOUND;",
            "\tif (PCI_SLOT(devfn))\n\t\treturn PCIBIOS_DEVICE_NOT_FOUND;",
        ),
        (
            "NEW_P1_R3_1g_pcie_apb32_read_ungated",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (!xring_pcie->clk_enable)\n\t\treturn size >= 4 ? ~0U : (1U << (size * 8)) - 1;",
            "\tif (0)\n\t\treturn size >= 4 ? ~0U : (1U << (size * 8)) - 1;",
        ),
        (
            "NEW_P1_R3_1h_pcie_apb32_write_ungated",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tu32 value;\n\n\tif (!xring_pcie->clk_enable)\n\t\treturn;",
            "\tu32 value;",
        ),
        (
            "NEW_P1_R3_1i_pcie_rc_rst_assert_ungated",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (!xring_pcie->clk_enable)\n\t\treturn;\n\n\treg = readl(xring_pcie->pci_ctrl + PCIE_CTRL_PERST_N_OVERRIDE);",
            "\treg = readl(xring_pcie->pci_ctrl + PCIE_CTRL_PERST_N_OVERRIDE);",
        ),
        (
            "NEW_P1_R3_1j_pcie_stop_link_ungated",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (!xring_pcie->clk_enable)\n\t\treturn;\n\n\treg = readl(xring_pcie->pci_ctrl + PCIE_CTRL_SII_GENERAL_CORE_CTRL);",
            "\treg = readl(xring_pcie->pci_ctrl + PCIE_CTRL_SII_GENERAL_CORE_CTRL);",
        ),
        (
            "NEW_P1_R3_1k_pcie_link_up_ungated",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (!xring_pcie->clk_enable)\n\t\treturn false;\n\n\tdebug_info_0 = readl(xring_pcie->pci_ctrl + PCIE_CTRL_SII_DEBUG_INFO_0);",
            "\tdebug_info_0 = readl(xring_pcie->pci_ctrl + PCIE_CTRL_SII_DEBUG_INFO_0);",
        ),
        (
            "P2_1_pcie_sys_irq_double_free",
            "test_fix_r8_r6_pcie_xring_0019",
            "xring-modules/drivers/pci/pcie-xring.c",
            "\tif (xring_pcie->sys_irq_requested) {\n\t\tdevm_free_irq(",
            "\tif (1) {\n\t\tdevm_free_irq(",
        ),
    ]


def copy_driver_subset(repo: Path, dst: Path) -> None:
    rels = [
        "graphics/dpu_hw/dpu/dpu_hw_common.h",
        "xring-uapi/display/xring_xplayer_uapi.h",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_debug.h",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_cldma.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_ctrl_plane.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_port.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_pm.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_wwan_legacy.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_fsm.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dev.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_bm.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_pci.c",
        "xring-modules/drivers/modem/mediatek/wwan/tmi/t800/mtk_cldma_drv_t800.c",
        "xring-modules/drivers/modem/mediatek/wwan/pwrctl/device/mtk_pwrctl_device.c",
        "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.h",
        "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.c",
        "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof_api.c",
        "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.h",
        "xring-modules/drivers/display/ade/xplayer/xring_xplayer_drv.c",
        "xring-modules/drivers/display/ade/xplayer/xring_xplayer_utils.c",
        "xring-modules/drivers/pci/pcie-xring.c",
        "xring-modules/drivers/pci/pcie-xring.h",
    ]
    for rel in rels:
        sp = repo / rel
        dp = dst / rel
        dp.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(sp, dp)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", default=str(Path(__file__).resolve().parents[2]))
    ap.add_argument("--cc", default="clang" if shutil.which("clang") else "gcc")
    ap.add_argument("--tmp-base", default="")
    ap.add_argument("--mutation-check", action="store_true")
    ap.add_argument("--v1-repo", default="", help="Optional exported W5-B v1 repo root to confirm new tests FAIL on v1")
    ap.add_argument("--v2-repo", default="", help="Optional exported W5-B2 repo root to confirm r3 WWAN/PCIe tests FAIL on r2")
    ap.add_argument("--v3-repo", default="", help="Optional exported W5-B3 repo root to confirm r4 PCIe tests FAIL on r3")
    ap.add_argument("--json-out", default="")
    args = ap.parse_args(argv)

    repo = Path(args.repo_root).resolve()
    host_dir = repo / "tests/host"
    suites = [
        host_dir / "test_fix_r8_r6_wwan_tmi_pwrctl.c",
        host_dir / "test_fix_r8_r6_wwan_dpmaif_fsm_rx.c",
        host_dir / "test_fix_r8_r6_vi5301.c",
        host_dir / "test_fix_r8_r6_xring_ade.c",
        host_dir / "test_fix_r8_r4_pcie_xring.c",
        host_dir / "test_fix_r8_r6_pcie_xring_0019.c",
    ]
    suite_map = {s.stem: s for s in suites}
    warn_flags = [
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wno-unused-parameter",
        "-Wno-unused-but-set-variable",
        "-Wno-sign-compare",
        "-Wno-gnu-statement-expression",
        "-Wno-unused-function",
    ]
    modes = [
        ("normal", ["-O2", *warn_flags, "-pthread"], {}),
        (
            "asan_ubsan_lsan",
            ["-O1", "-g", "-fno-omit-frame-pointer", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", *warn_flags, "-pthread"],
            {"ASAN_OPTIONS": "detect_leaks=1:abort_on_error=1", "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1"},
        ),
        (
            "tsan",
            ["-O1", "-g", "-fno-omit-frame-pointer", "-fsanitize=thread", *warn_flags, "-pthread"],
            {"TSAN_OPTIONS": "halt_on_error=1:second_deadlock_stack=1"},
        ),
    ]

    invariants = check_source_invariants(repo)
    inv_fail = [c for c in invariants if not c["ok"]]
    print(f"[INVARIANTS] passed={len(invariants) - len(inv_fail)}/{len(invariants)}")
    for c in inv_fail:
        print(f"  FAIL {c['name']}: {c['detail']}")

    tmp_parent: str | None = None
    if args.tmp_base:
        tp = Path(args.tmp_base).resolve()
        tp.mkdir(parents=True, exist_ok=True)
        tmp_parent = str(tp)

    results: list[dict[str, Any]] = []
    mutation_results: list[dict[str, Any]] = []
    v1_results: list[dict[str, Any]] = []
    v1_inv_failed = 0

    san_map = [
        (str(repo), "<REPO>"),
        (str(Path(args.tmp_base).resolve()) if args.tmp_base else "", "<TMP>"),
        (str(Path(args.v1_repo).resolve()) if args.v1_repo else "", "<V1_REPO>"),
        (str(Path(args.v2_repo).resolve()) if args.v2_repo else "", "<V2_REPO>"),
        (str(Path(args.v3_repo).resolve()) if args.v3_repo else "", "<V3_REPO>"),
        (str(Path.home()), "<HOME>"),
    ]
    san_map = sorted([p for p in san_map if p[0]], key=lambda x: len(x[0]), reverse=True)

    with tempfile.TemporaryDirectory(prefix="r8r6_host_", dir=tmp_parent) as td:
        tdir = Path(td)
        san_td = [(str(tdir), "<TD>"), *san_map]
        inc_dir = tdir / "inc"
        generate_includes(repo, inc_dir)
        for src in suites:
            for mode, flags, env_extra in modes:
                bin_path = tdir / f"{src.stem}_{mode}"
                res = run_suite(args.cc, mode, flags, env_extra, src, inc_dir, bin_path)
                res["output"] = sanitize_text(res["output"], san_td)
                results.append(res)
                status = "PASS" if res["ok"] else "FAIL"
                print(f"[{status}] {src.stem} ({mode}) checks={res.get('checks', 0)} ({res['elapsed_sec']}s)")
                if not res["ok"]:
                    print(res["output"])

        if args.mutation_check:
            mut_mode_name, mut_flags, mut_env = modes[1]  # ASan+UBSan+LSan catches OOB/NULL/div0/asserts
            mut_flags = [*mut_flags, "-Wno-unused-variable"]
            print(f"[MUTATIONS] running {len(make_mutation_specs())} targeted negative mutations ({mut_mode_name})...")
            for mname, stem, rel, old, new in make_mutation_specs():
                mrepo = tdir / f"mut_{mname}"
                copy_driver_subset(repo, mrepo)
                fp = mrepo / rel
                txt = fp.read_text(encoding="utf-8")
                if old not in txt:
                    mutation_results.append({"name": mname, "killed": False, "reason": "pattern_not_found"})
                    print(f"  [MISS] {mname}: pattern_not_found in {rel}")
                    continue
                fp.write_text(txt.replace(old, new, 1), encoding="utf-8")
                minc = tdir / f"minc_{mname}"
                try:
                    generate_includes(mrepo, minc, for_v1_compat=True)
                    mbin = tdir / f"mbin_{mname}"
                    mr = run_suite(args.cc, mut_mode_name, mut_flags, mut_env, suite_map[stem], minc, mbin, timeout_sec=10)
                    killed = not mr["ok"]
                    reason = f"{mr['stage']}_rc={mr['rc']}"
                except Exception as exc:
                    killed = False
                    reason = f"extract_err:{type(exc).__name__}"
                mutation_results.append({"name": mname, "suite": stem, "killed": killed, "reason": reason})
                print(f"  [{'KILLED' if killed else 'SURVIVED'}] {mname} ({stem}): {reason}")

        if args.v1_repo:
            v1p = Path(args.v1_repo).resolve()
            v1_inv = check_source_invariants(v1p)
            v1_inv_failed = sum(1 for c in v1_inv if not c["ok"])
            print(f"[V1-NEG] W5-B v1 invariants failed={v1_inv_failed}/{len(v1_inv)}")
            v1_inc = tdir / "v1_inc"
            generate_includes(v1p, v1_inc, for_v1_compat=True)
            v1_mode_name, v1_flags, v1_env = modes[1]
            v1_flags = [*v1_flags, "-Wno-unused-variable"]
            v1_targets = [
                "test_fix_r8_r6_wwan_tmi_pwrctl",
                "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
                "test_fix_r8_r6_vi5301",
                "test_fix_r8_r6_xring_ade",
                "test_fix_r8_r6_pcie_xring_0019",
            ]
            for stem in v1_targets:
                vbin = tdir / f"v1_{stem}"
                vr = run_suite(args.cc, v1_mode_name, v1_flags, v1_env, suite_map[stem], v1_inc, vbin, timeout_sec=10)
                caught = not vr["ok"]
                first_err = ""
                for ln in sanitize_text(vr["output"], san_td).splitlines():
                    if any(k in ln for k in ("FAIL:", "error:", "ERROR:", "runtime error:", "TIMEOUT", "static_assert")):
                        first_err = ln[:200]
                        break
                v1_results.append({"suite": stem, "caught": caught, "stage": vr["stage"], "rc": vr["rc"], "detail": first_err})
                print(f"  [{'CAUGHT' if caught else 'MISSED'}] v1 {stem}: {vr['stage']} rc={vr['rc']} {first_err}")

        v2_results: list[dict[str, Any]] = []
        v2_inv_failed = 0
        if args.v2_repo:
            v2p = Path(args.v2_repo).resolve()
            v2_inv = check_source_invariants(v2p)
            v2_inv_failed = sum(1 for c in v2_inv if not c["ok"])
            print(f"[V2-NEG] W5-B2 invariants failed={v2_inv_failed}/{len(v2_inv)}")
            v2_inc = tdir / "v2_inc"
            generate_includes(v2p, v2_inc, for_v1_compat=True)
            v2_mode_name, v2_flags, v2_env = modes[1]
            v2_flags = [*v2_flags, "-Wno-unused-variable"]
            v2_targets = [
                "test_fix_r8_r6_wwan_dpmaif_fsm_rx",
                "test_fix_r8_r6_pcie_xring_0019",
            ]
            for stem in v2_targets:
                vbin = tdir / f"v2_{stem}"
                vr = run_suite(args.cc, v2_mode_name, v2_flags, v2_env, suite_map[stem], v2_inc, vbin, timeout_sec=10)
                caught = not vr["ok"]
                first_err = ""
                for ln in sanitize_text(vr["output"], san_td).splitlines():
                    if any(k in ln for k in ("FAIL:", "error:", "ERROR:", "runtime error:", "TIMEOUT", "static_assert")):
                        first_err = ln[:200]
                        break
                v2_results.append({"suite": stem, "caught": caught, "stage": vr["stage"], "rc": vr["rc"], "detail": first_err})
                print(f"  [{'CAUGHT' if caught else 'MISSED'}] v2 {stem}: {vr['stage']} rc={vr['rc']} {first_err}")

        v3_results: list[dict[str, Any]] = []
        v3_inv_failed = 0
        if args.v3_repo:
            v3p = Path(args.v3_repo).resolve()
            v3_inv = check_source_invariants(v3p)
            v3_inv_failed = sum(1 for c in v3_inv if not c["ok"])
            print(f"[V3-NEG] W5-B3 invariants failed={v3_inv_failed}/{len(v3_inv)}")
            v3_inc = tdir / "v3_inc"
            generate_includes(v3p, v3_inc, for_v1_compat=True)
            v3_mode_name, v3_flags, v3_env = modes[1]
            v3_flags = [*v3_flags, "-Wno-unused-variable"]
            v3_targets = [
                "test_fix_r8_r6_pcie_xring_0019",
            ]
            for stem in v3_targets:
                vbin = tdir / f"v3_{stem}"
                vr = run_suite(args.cc, v3_mode_name, v3_flags, v3_env, suite_map[stem], v3_inc, vbin, timeout_sec=10)
                caught = not vr["ok"]
                first_err = ""
                for ln in sanitize_text(vr["output"], san_td).splitlines():
                    if any(k in ln for k in ("FAIL:", "error:", "ERROR:", "runtime error:", "TIMEOUT", "static_assert")):
                        first_err = ln[:200]
                        break
                v3_results.append({"suite": stem, "caught": caught, "stage": vr["stage"], "rc": vr["rc"], "detail": first_err})
                print(f"  [{'CAUGHT' if caught else 'MISSED'}] v3 {stem}: {vr['stage']} rc={vr['rc']} {first_err}")

    passed = sum(1 for r in results if r["ok"])
    total = len(results)
    mut_killed = sum(1 for m in mutation_results if m["killed"])
    mut_ok = (not args.mutation_check) or (mut_killed == len(mutation_results))
    v1_caught = sum(1 for v in v1_results if v["caught"])
    v1_ok = (not args.v1_repo) or (v1_caught == len(v1_results) and v1_inv_failed > 0)
    v2_caught = sum(1 for v in v2_results if v["caught"])
    v2_ok = (not args.v2_repo) or (v2_caught == len(v2_results) and v2_inv_failed > 0)
    v3_caught = sum(1 for v in v3_results if v["caught"])
    v3_ok = (not args.v3_repo) or (v3_caught == len(v3_results) and v3_inv_failed > 0)
    all_ok = (not inv_fail) and (passed == total) and mut_ok and v1_ok and v2_ok and v3_ok
    summary = {
        "cc": args.cc,
        "all_ok": all_ok,
        "invariants_passed": len(invariants) - len(inv_fail),
        "invariants_total": len(invariants),
        "runs_passed": passed,
        "runs_total": total,
        "mutations_killed": mut_killed,
        "mutations_total": len(mutation_results),
        "v1_neg_invariants_failed": v1_inv_failed,
        "v1_neg_suites_caught": v1_caught,
        "v1_neg_suites_total": len(v1_results),
        "v2_neg_invariants_failed": v2_inv_failed,
        "v2_neg_suites_caught": v2_caught,
        "v2_neg_suites_total": len(v2_results),
        "v3_neg_invariants_failed": v3_inv_failed,
        "v3_neg_suites_caught": v3_caught,
        "v3_neg_suites_total": len(v3_results),
        "invariants": invariants,
        "runs": results,
        "mutations": mutation_results,
        "v1_neg": v1_results,
        "v2_neg": v2_results,
        "v3_neg": v3_results,
    }
    if args.json_out:
        out_p = Path(args.json_out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(
        f"SUMMARY all_ok={all_ok} invariants={len(invariants)-len(inv_fail)}/{len(invariants)} "
        f"runs={passed}/{total} mutations={mut_killed}/{len(mutation_results)} "
        f"v1_caught={v1_caught}/{len(v1_results)} v1_inv_fail={v1_inv_failed} "
        f"v2_caught={v2_caught}/{len(v2_results)} v2_inv_fail={v2_inv_failed} "
        f"v3_caught={v3_caught}/{len(v3_results)} v3_inv_fail={v3_inv_failed}"
    )
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
