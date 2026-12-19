#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode host test runner for R8-r7 DP, PCIe P2-B4-1, and MCA denoising."""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
sys.dont_write_bytecode = True

MODES: list[tuple[str, list[str]]] = [
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-pthread"]),
    ("clang_asan_ubsan_lsan", ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Wno-unused-function", "-pthread"]),
    ("clang_tsan", ["-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Wno-unused-function", "-pthread"]),
]


def extract_function(src: str, name: str) -> str:
    pat = re.compile(rf"^[a-zA-Z_][^\n;]*\b{re.escape(name)}\s*\(", re.M)
    for m in pat.finditer(src):
        pos = m.start()
        # Skip single-line forward declarations
        paren = 0
        i = m.end() - 1
        while i < len(src):
            ch = src[i]
            if ch == "(":
                paren += 1
            elif ch == ")":
                paren -= 1
                if paren == 0:
                    break
            i += 1
        j = i + 1
        while j < len(src) and src[j] in " \t\r\n":
            j += 1
        if j >= len(src) or src[j] != "{":
            continue
        depth = 0
        k = j
        in_str = ""
        in_lc = False
        in_bc = False
        while k < len(src):
            c = src[k]
            nxt = src[k + 1] if k + 1 < len(src) else ""
            if in_lc:
                if c == "\n":
                    in_lc = False
                k += 1
                continue
            if in_bc:
                if c == "*" and nxt == "/":
                    in_bc = False
                    k += 2
                    continue
                k += 1
                continue
            if in_str:
                if c == "\\":
                    k += 2
                    continue
                if c == in_str:
                    in_str = ""
                k += 1
                continue
            if c == "/" and nxt == "/":
                in_lc = True
                k += 2
                continue
            if c == "/" and nxt == "*":
                in_bc = True
                k += 2
                continue
            if c in ('"', "'"):
                in_str = c
                k += 1
                continue
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    return src[pos : k + 1] + "\n"
            k += 1
    raise RuntimeError(f"Function {name} not found")


def load_files(repo: Path, mut: tuple[str, str, str] | None = None) -> dict[str, str]:
    cache: dict[str, str] = {}
    rels = [
        "graphics/dpu_hw/dp/dp_hw_sctrl_ops.c",
        "graphics/dpu_hw/dp/dp_hw_ctrl_ops.c",
        "xring-modules/drivers/display/dpu/dp/hw/dp_hw_ctrl.c",
        "xring-modules/drivers/display/dpu/dp/hw/dp_hw_hss1.c",
        "xring-modules/drivers/display/dpu/dp/hw/dp_hw_msgbus.c",
        "xring-modules/drivers/display/dpu/dp/dp_power.c",
        "xring-modules/drivers/display/dpu/dp/dp_display.c",
        "xring-modules/drivers/display/dpu/dp/dp_drm.c",
        "xring-modules/drivers/display/dpu/dp/dp_panel.c",
        "xring-modules/drivers/display/dpu/dp/dp_hpd.c",
        "xring-modules/drivers/display/dpu/dp/dp_aux.c",
        "xring-modules/drivers/display/dpu/dp/dp_link.c",
        "xring-modules/drivers/pci/pcie-xring.c",
        "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/ex_pd_protocol.c",
        "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
    ]
    for r in rels:
        cache[r] = (repo / r).read_text(encoding="utf-8")
    if mut is not None:
        mrel, old, new = mut
        cnt = cache[mrel].count(old)
        if cnt != 1:
            raise RuntimeError(f"Mutation target in {mrel} matched {cnt} times")
        cache[mrel] = cache[mrel].replace(old, new, 1)
    return cache


def prepare_dp(files: dict[str, str], inc: Path) -> None:
    inc.mkdir(parents=True, exist_ok=True)
    specs = {
        "dp_sctrl_ops.inc": ("graphics/dpu_hw/dp/dp_hw_sctrl_ops.c", ["_dp_hw_sctrl_reset_module", "_dp_hw_sctrl_set_ipi_src", "dp_hw_sctrl_aux_enable"]),
        "dp_ctrl_ops.inc": ("graphics/dpu_hw/dp/dp_hw_ctrl_ops.c", ["dp_hw_ctrl_enable_enhance_framing"]),
        "dp_hw_ctrl.inc": ("xring-modules/drivers/display/dpu/dp/hw/dp_hw_ctrl.c", ["dp_hw_ctrl_prepare_combo_mode", "dp_hw_ctrl_reset_module"]),
        "dp_hw_hss1.inc": ("xring-modules/drivers/display/dpu/dp/hw/dp_hw_hss1.c", ["dp_hw_hss1_init", "dp_hw_hss1_deinit"]),
        "dp_hw_msgbus.inc": ("xring-modules/drivers/display/dpu/dp/hw/dp_hw_msgbus.c", ["dp_hw_msgbus_init", "dp_hw_msgbus_deinit"]),
        "dp_power.inc": ("xring-modules/drivers/display/dpu/dp/dp_power.c", ["dp_power_on", "dp_power_off", "dp_power_init", "dp_power_deinit"]),
        "dp_display.inc": ("xring-modules/drivers/display/dpu/dp/dp_display.c", ["dp_handle_hpd_event", "dp_manage_power", "dp_display_video_stream_on", "dp_display_video_stream_off", "dp_display_lp_exit"]),
        "dp_drm.inc": ("xring-modules/drivers/display/dpu/dp/dp_drm.c", ["dp_encoder_enable"]),
        "dp_panel.inc": ("xring-modules/drivers/display/dpu/dp/dp_panel.c", ["dp_panel_get_edid", "dp_panel_get_dpcd_caps", "dp_panel_refresh_edid", "dp_panel_deinit"]),
        "dp_hpd.inc": ("xring-modules/drivers/display/dpu/dp/dp_hpd.c", ["dp_hpd_hardware_prepare", "dp_hpd_hardware_release", "dp_hpd_reset_monitor", "dp_hpd_link_on", "dp_hpd_handle_plug_in"]),
        "dp_aux.inc": ("xring-modules/drivers/display/dpu/dp/dp_aux.c", ["_dp_aux_rw"]),
        "dp_link.inc": ("xring-modules/drivers/display/dpu/dp/dp_link.c", ["dp_link_training_init", "dp_link_get_adjusted_vswing_preemp"]),
    }
    for out_name, (rel, fns) in specs.items():
        body = "\n".join(extract_function(files[rel], fn) for fn in fns)
        (inc / out_name).write_text(body, encoding="utf-8")


def prepare_pcie(files: dict[str, str], inc: Path) -> None:
    inc.mkdir(parents=True, exist_ok=True)
    rel = "xring-modules/drivers/pci/pcie-xring.c"
    fns = [
        "xring_pcie_clear_sys_int",
        "xring_pcie_unmask_sys_int",
        "xring_pcie_sys_irq_handler",
        "enable_sys_int_store",
        "xring_pcie_mask_sys_int",
        "xring_pcie_clk_enable",
        "xring_pcie_clk_disable",
        "xring_pcie_suspend_noirq",
        "xring_pcie_resume_noirq",
    ]
    (inc / "pcie_r8r7.inc").write_text("\n".join(extract_function(files[rel], fn) for fn in fns), encoding="utf-8")


def prepare_mca(files: dict[str, str], inc: Path) -> None:
    inc.mkdir(parents=True, exist_ok=True)
    buck_fn = extract_function(files["xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c"], "subpmic_chg_buck_alert_handler")
    parts = [
        extract_function(files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/ex_pd_protocol.c"], "pd_get_pd_active"),
        extract_function(files["xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c"], "subpmic_chg_get_online"),
        extract_function(files["xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c"], "subpmic_power_irq_workfunc"),
        buck_fn,
    ]
    (inc / "mca_r8r7.inc").write_text("\n".join(parts), encoding="utf-8")
    sat_fn = (
        buck_fn.replace("subpmic_chg_buck_alert_handler(", "subpmic_chg_buck_alert_handler_sat(", 1)
        .replace("static u32 last_buck_flt;", "static u32 last_buck_flt = 0x10;", 1)
        .replace("static u32 buck_flt_suppressed;", "static u32 buck_flt_suppressed = UINT_MAX - 1U;", 1)
        .replace("static unsigned long last_buck_log_jiffies;", "static unsigned long last_buck_log_jiffies = 10000UL;", 1)
    )
    (inc / "mca_r8r7_sat.inc").write_text(sat_fn, encoding="utf-8")


def compile_and_run(clang: str, src: Path, inc: Path, bin_p: Path, flags: list[str]) -> tuple[int, str, float]:
    t0 = time.monotonic()
    cmd = [clang, "-std=gnu11", *flags, f"-I{inc}", str(src), "-o", str(bin_p)]
    cp = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if cp.returncode != 0:
        return 100 + cp.returncode, cp.stdout, time.monotonic() - t0
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1:halt_on_error=1"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    env["TSAN_OPTIONS"] = "halt_on_error=1:second_deadlock_stack=1"
    rp = subprocess.run([str(bin_p)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env, timeout=60)
    return rp.returncode, rp.stdout, time.monotonic() - t0


MUTATIONS: list[tuple[str, str, str, str, str]] = [
    ("M01_dp_aux_hys_0x1", "dp", "graphics/dpu_hw/dp/dp_hw_sctrl_ops.c",
     "DP_BIT_WRITE(hw, DPTX_AUX_CFG_OFFSET, 0x2,\n\t\t\tDP_AUX_HYS_TUNE_SHIFT",
     "DP_BIT_WRITE(hw, DPTX_AUX_CFG_OFFSET, 0x1,\n\t\t\tDP_AUX_HYS_TUNE_SHIFT"),
    ("M02_dp_skip_sctrl_reset", "dp", "xring-modules/drivers/display/dpu/dp/hw/dp_hw_ctrl.c",
     "_dp_hw_sctrl_reset_module(sctrl_hw);",
     "(void)sctrl_hw;"),
    ("M03_dp_skip_ipi_src", "dp", "xring-modules/drivers/display/dpu/dp/hw/dp_hw_ctrl.c",
     "_dp_hw_sctrl_set_ipi_src(sctrl_hw);",
     "(void)sctrl_hw;"),
    ("M04_dp_smc_fail_leak_reg", "dp", "xring-modules/drivers/display/dpu/dp/dp_power.c",
     "regulator_disable(power->media1_supply);\n\t\treturn -EBUSY;",
     "return -EBUSY;"),
    ("M05_dp_skip_enhance_framing", "dp", "xring-modules/drivers/display/dpu/dp/dp_link.c",
     "hw_ctrl->ops->enable_enhance_framing(&hw_ctrl->hw, phy_param->enhance_frame_en);",
     "(void)phy_param->enhance_frame_en;"),
    ("M06_dp_swing_cmp_bug", "dp", "xring-modules/drivers/display/dpu/dp/dp_link.c",
     "if (swing_level[i] != phy_status->swing_level[i] ||",
     "if (preemp_level[i] != phy_status->swing_level[i] ||"),
    ("M07_dp_aux_no_timeout_rst", "dp", "xring-modules/drivers/display/dpu/dp/dp_aux.c",
     "ctrl->ops->reset_module(&ctrl->hw, sctrl_hw, DPTX_MODULE_AUX);",
     "(void)sctrl_hw;"),
    ("M08_dp_no_base_edid_fb", "dp", "xring-modules/drivers/display/dpu/dp/dp_panel.c",
     "drm_edid = drm_edid_read_base_block(&aux->ddc);",
     "drm_edid = NULL;"),
    ("M09_dp_stream_on_leak_pwr", "dp", "xring-modules/drivers/display/dpu/dp/dp_display.c",
     "dpu_power_put_helper(BIT(DPU_PARTITION_0));\n\t\treturn ret;",
     "return ret;"),
    ("M16_dp_stream_off_no_guard", "dp", "xring-modules/drivers/display/dpu/dp/dp_display.c",
     "if (!was_on)\n\t\treturn;",
     "(void)was_on;"),
    ("M17_dp_stream_on_reentry_leak", "dp", "xring-modules/drivers/display/dpu/dp/dp_display.c",
     "if (display->status.is_video_stream_on) {\n\t\tspin_unlock_irqrestore(&display->lock, flags);\n\t\tDP_INFO(\"dp video stream is already on\\n\");\n\t\treturn 0;\n\t}",
     "if (0) { (void)display; }"),
    ("M18_dp_encoder_ignore_stream_err", "dp", "xring-modules/drivers/display/dpu/dp/dp_drm.c",
     "if (ret) {\n\t\t\tDP_ERROR(\"failed to enable dp video stream, ret %d\\n\", ret);\n\t\t\tdp_display_clear_video_info(display);\n\t\t\treturn;\n\t\t}",
     "(void)ret;"),
    ("M19_dp_lp_exit_no_lpm_rollback", "dp", "xring-modules/drivers/display/dpu/dp/dp_display.c",
     "power->funcs->lpm_enable(power);\n\t\treturn ret;",
     "return ret;"),
    ("M29_dp_encoder_ignore_lp_err", "dp", "xring-modules/drivers/display/dpu/dp/dp_drm.c",
     "ret = dp_display_lp_exit(display);\n\tif (ret) {\n\t\tDP_ERROR(\"failed to exit dp lp mode, ret %d\\n\", ret);\n\t\treturn;\n\t}",
     "(void)dp_display_lp_exit(display);"),
    ("M10_pcie_isr_no_guard", "pcie", "xring-modules/drivers/pci/pcie-xring.c",
     "if (!READ_ONCE(xring_pcie->clk_enable) ||\n\t    READ_ONCE(xring_pcie->sysint_mask_flag))\n\t\treturn IRQ_NONE;",
     "if (0) return IRQ_NONE;"),
    ("M11_pcie_err_resume_no_mask", "pcie", "xring-modules/drivers/pci/pcie-xring.c",
     "err_resume:\n\tif (crg_on && xring_pcie->clk_enable) {\n\t\tif (rc_inited || !READ_ONCE(xring_pcie->sysint_mask_flag)) {\n\t\t\txring_pcie_mask_sys_int(xring_pcie);",
     "err_resume:\n\tif (0) {\n\t\tif (0) {\n\t\t\txring_pcie_mask_sys_int(xring_pcie);"),
    ("M12_pcie_suspend_no_sync", "pcie", "xring-modules/drivers/pci/pcie-xring.c",
     "if (xring_pcie->sys_irq_requested)\n\t\tsynchronize_irq(xring_pcie->sys_intr);\n#endif\n\txring_pcie_hss2_dbi_rst(pdev);",
     "if (0)\n\t\tsynchronize_irq(xring_pcie->sys_intr);\n#endif\n\txring_pcie_hss2_dbi_rst(pdev);"),
    ("M13_mca_pd_active_err", "mca", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/ex_pd_protocol.c",
     'mca_log_debug("[%s] get pd active vaule = %d\\n"',
     'mca_log_err("[%s] get pd active vaule = %d\\n"'),
    ("M14_mca_get_online_err", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     'mca_log_debug("buck vbus online = %d',
     'mca_log_err("buck vbus online = %d'),
    ("M15_mca_buck_no_ratelimit", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     "} else if (time_after_eq(now, last_buck_log_jiffies + 10 * HZ)) {",
     "} else if (1) {"),
    ("M20_pcie_mask_flag_before_mmio", "pcie", "xring-modules/drivers/pci/pcie-xring.c",
     "\tfor (i = 0; i < SYS_INT_SET_NUM; i++)\n\t\twritel(0xffffffff, xring_pcie->pci_ctrl +\n\t\t\tPCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE);\n\n\t(void)readl(xring_pcie->pci_ctrl +\n\t\tPCIE_CTRL_SYS_INT0_IRQ_INT_MASK +\n\t\t(SYS_INT_SET_NUM - 1) * SYS_INT_BLOCK_SIZE);\n#if defined(__KERNEL__) || defined(XRING_PCIE_R8R7_HOST_TEST)\n\tsmp_wmb();\n#endif\n\tWRITE_ONCE(xring_pcie->sysint_mask_flag, true);",
     "\tWRITE_ONCE(xring_pcie->sysint_mask_flag, true);\n\tfor (i = 0; i < SYS_INT_SET_NUM; i++)\n\t\twritel(0xffffffff, xring_pcie->pci_ctrl +\n\t\t\tPCIE_CTRL_SYS_INT0_IRQ_INT_MASK + i * SYS_INT_BLOCK_SIZE);"),
    ("M21_pcie_mask_drop_readl_flush", "pcie", "xring-modules/drivers/pci/pcie-xring.c",
     "\t(void)readl(xring_pcie->pci_ctrl +\n\t\tPCIE_CTRL_SYS_INT0_IRQ_INT_MASK +\n\t\t(SYS_INT_SET_NUM - 1) * SYS_INT_BLOCK_SIZE);",
     "\t/* readl flush removed */"),
    ("M22_pcie_mask_drop_smp_wmb", "pcie", "xring-modules/drivers/pci/pcie-xring.c",
     "\tsmp_wmb();\n#endif\n\tWRITE_ONCE(xring_pcie->sysint_mask_flag, true);",
     "#endif\n\tWRITE_ONCE(xring_pcie->sysint_mask_flag, true);"),
    ("M23_pcie_unmask_flag_after_mmio", "pcie", "xring-modules/drivers/pci/pcie-xring.c",
     "\tWRITE_ONCE(xring_pcie->sysint_mask_flag, false);\n#if defined(__KERNEL__) || defined(XRING_PCIE_R8R7_HOST_TEST)\n\tsmp_wmb();\n#endif\n\tfor (i = 0; i < SYS_INT_SET_NUM; i++)\n\t\twritel(xring_pcie->sys_int_mask[i],\n\t\t\txring_pcie->pci_ctrl +\n\t\t\tPCIE_CTRL_SYS_INT0_IRQ_INT_MASK +\n\t\t\ti * SYS_INT_BLOCK_SIZE);",
     "\tfor (i = 0; i < SYS_INT_SET_NUM; i++)\n\t\twritel(xring_pcie->sys_int_mask[i],\n\t\t\txring_pcie->pci_ctrl +\n\t\t\tPCIE_CTRL_SYS_INT0_IRQ_INT_MASK +\n\t\t\ti * SYS_INT_BLOCK_SIZE);\n#if defined(__KERNEL__) || defined(XRING_PCIE_R8R7_HOST_TEST)\n\tsmp_wmb();\n#endif\n\tWRITE_ONCE(xring_pcie->sysint_mask_flag, false);"),
    ("M24_pcie_unmask_drop_smp_wmb", "pcie", "xring-modules/drivers/pci/pcie-xring.c",
     "\tWRITE_ONCE(xring_pcie->sysint_mask_flag, false);\n#if defined(__KERNEL__) || defined(XRING_PCIE_R8R7_HOST_TEST)\n\tsmp_wmb();\n#endif\n\tfor (i = 0; i < SYS_INT_SET_NUM; i++)",
     "\tWRITE_ONCE(xring_pcie->sysint_mask_flag, false);\n#if defined(__KERNEL__) || defined(XRING_PCIE_R8R7_HOST_TEST)\n#endif\n\tfor (i = 0; i < SYS_INT_SET_NUM; i++)"),
    ("M25_pcie_sysfs_no_flag_sync", "pcie", "xring-modules/drivers/pci/pcie-xring.c",
     "\tWRITE_ONCE(xring_pcie->sysint_mask_flag, false);\n#if defined(__KERNEL__) || defined(XRING_PCIE_R8R7_HOST_TEST)\n\tsmp_wmb();\n#endif\n\twritel(reg, xring_pcie->pci_ctrl + offs);",
     "\twritel(reg, xring_pcie->pci_ctrl + offs);"),
    ("M26_mca_buck_no_clear_supp", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     "\t\tif (last_buck_flt != 0 &&\n\t\t    time_after_eq(now, last_buck_log_jiffies + 10 * HZ)) {\n\t\t\tif (buck_flt_suppressed > 0) {\n\t\t\t\tflush_flt = last_buck_flt;\n\t\t\t\tflush_suppressed = buck_flt_suppressed;\n\t\t\t}\n\t\t\tlast_buck_flt = 0;\n\t\t\tbuck_flt_suppressed = 0;\n\t\t}",
     "\t\tif (last_buck_flt != 0 &&\n\t\t    time_after_eq(now, last_buck_log_jiffies + 10 * HZ)) {\n\t\t\tlast_buck_flt = 0;\n\t\t}"),
    ("M27_mca_buck_misattr_change", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     "\t\t\tif (last_buck_flt != 0 && buck_flt_suppressed > 0) {\n\t\t\t\tflush_flt = last_buck_flt;\n\t\t\t\tflush_suppressed = buck_flt_suppressed;\n\t\t\t}",
     "\t\t\tsuppressed = buck_flt_suppressed;"),
    ("M28_mca_buck_no_uint_sat", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     "\t\t} else if (buck_flt_suppressed < UINT_MAX) {",
     "\t\t} else {"),
    ("M30_mca_buck_clear_in_window", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     "\t\tif (last_buck_flt != 0 &&\n\t\t    time_after_eq(now, last_buck_log_jiffies + 10 * HZ)) {",
     "\t\tif (last_buck_flt != 0) {"),
    ("M31_mca_buck_no_stat_read", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     "\t\t\tint stat_ret = subpmic_chg_bulk_read(sc, SUBPMIC_REG_CHG_FLT_STAT,\n\t\t\t\t\t\t\t     stat_val, 2);",
     "\t\t\tint stat_ret = 0; (void)stat_val;"),
    ("M32_mca_buck_flg_err_neg_ret", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     "\tret = subpmic_chg_bulk_read(sc, SUBPMIC_REG_CHG_FLT_FLG, val, 2);\n\tif (ret < 0)\n\t\treturn IRQ_NONE;",
     "\tret = subpmic_chg_bulk_read(sc, SUBPMIC_REG_CHG_FLT_FLG, val, 2);\n\tif (ret < 0)\n\t\treturn ret;"),
    ("M33_mca_buck_state_err_ret", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     "\tif (state_ret < 0)\n\t\treturn IRQ_NONE;",
     "\tif (state_ret < 0)\n\t\treturn IRQ_HANDLED;"),
    ("M34_mca_buck_skip_expire_flush", "mca", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
     "\t\t\tif (buck_flt_suppressed > 0) {\n\t\t\t\tflush_flt = last_buck_flt;\n\t\t\t\tflush_suppressed = buck_flt_suppressed;\n\t\t\t}",
     "\t\t\t/* expire flush dropped */"),
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--tmp-dir", type=Path, required=True)
    ap.add_argument("--clang", default=shutil.which("clang") or "clang")
    ap.add_argument("--mutation-check", action="store_true")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    repo = args.repo.resolve()
    tmp = args.tmp_dir.resolve()
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)

    suites = {
        "dp": (repo / "tests/host/test_r8r7_dp.c", prepare_dp),
        "pcie": (repo / "tests/host/test_r8r7_pcie.c", prepare_pcie),
        "mca": (repo / "tests/host/test_r8r7_mca.c", prepare_mca),
    }
    files = load_files(repo)
    runs: list[dict[str, Any]] = []
    ok = True
    for sname, (cpath, prep) in suites.items():
        inc = tmp / "inc" / sname
        prep(files, inc)
        for mname, flags in MODES:
            rc, out, dt = compile_and_run(args.clang, cpath, inc, tmp / f"{sname}_{mname}", flags)
            passed = (rc == 0)
            ok = ok and passed
            first = out.strip().splitlines()[-1] if out.strip() else ""
            print(f"[POS] {sname:5s} {mname:22s} -> {'PASS' if passed else 'FAIL'} (rc={rc}, {dt:.2f}s) {first}")
            if not passed:
                print(out)
            runs.append({"suite": sname, "mode": mname, "rc": rc, "elapsed_s": round(dt, 3), "pass": passed, "summary": first})

    muts: list[dict[str, Any]] = []
    if args.mutation_check:
        for mid, sname, rel, old, new in MUTATIONS:
            mfiles = load_files(repo, (rel, old, new))
            cpath, prep = suites[sname]
            inc = tmp / "mut" / mid
            prep(mfiles, inc)
            rc, out, dt = compile_and_run(args.clang, cpath, inc, tmp / f"mut_{mid}", MODES[0][1])
            killed = (rc == 42)
            ok = ok and killed
            print(f"[MUT] {mid:28s} -> {'KILLED' if killed else 'SURVIVED'} (rc={rc}, {dt:.2f}s)")
            if not killed:
                print(out)
            muts.append({"id": mid, "suite": sname, "rc": rc, "killed": killed})

    summary = {
        "schema": "dijun-r8-r7-host-tests/v1",
        "overall": "PASS" if ok else "FAIL",
        "runs_passed": sum(1 for r in runs if r["pass"]),
        "runs_total": len(runs),
        "mutations_killed": sum(1 for m in muts if m["killed"]),
        "mutations_total": len(muts),
        "runs": runs,
        "mutations": muts,
    }
    print(f"OVERALL={summary['overall']} runs={summary['runs_passed']}/{summary['runs_total']} mutations={summary['mutations_killed']}/{summary['mutations_total']}")
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
