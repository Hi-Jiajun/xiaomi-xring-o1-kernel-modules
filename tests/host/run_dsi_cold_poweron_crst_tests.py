#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode host C regression runner + strict negative mutation check
for cold power-on CRST root cause, idle-exit symmetry, and normal OS screen-off/on:
  - dsi_panel_create() & dsi_panel_mode_update() cold-boot mode pointer init
  - display_frame_timeout_get(), dsi_display_finish(), and cold-boot NULL guards
  - dsi_power_up() stock clock->rate->power_up order, rollback, backup IPI
    clk_dpu_pll_enabled tracking, 6-bit divider max guard, cold-boot init error
    unwind, and mutex-protected dsi_power_put() count==0 check
  - dsi_hw_sctrl_phy_reset() / dsi_hw_ctrl_deinit() / dsi_ctrl_hw_deinit() /
    dsi_display_ctrl_deinit() / dsi_display_ctrl_reinit() / dsi_display_ctrl_enable()
  - __dsi_display_enable() TMG-before-DSI-deinit HW constraint & error path
  - dpu_cmd_idle_enter() / dpu_cmd_idle_exit() IDLE_DSI_POWER_OFF symmetry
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
from pathlib import Path

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
os.environ["LC_ALL"] = "C"

TESTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TESTS_DIR.parents[1]

CONT_H_REL = Path("xring-modules/drivers/display/dpu/dpu_cont_display.h")
CONT_C_REL = Path("xring-modules/drivers/display/dpu/dpu_cont_display.c")
PANEL_C_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_panel.c")
MI_PANEL_C_REL = Path("xring-modules/drivers/display/dpu/mi_disp/mi_dsi_panel.c")
DISPLAY_H_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_display.h")
DISPLAY_C_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_display.c")
CTRL_C_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_ctrl.c")
POWER_H_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_power.h")
POWER_C_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_power.c")
IDLE_H_REL = Path("xring-modules/drivers/display/dpu/idle_ctrl/dpu_idle_core.h")
IDLE_CMD_C_REL = Path("xring-modules/drivers/display/dpu/idle_ctrl/dpu_idle_cmd.c")
HW_POWER_OPS_H_REL = Path("graphics/dpu_hw/dpu/dpu_hw_power_ops.h")
SCTRL_REG_H_REL = Path("graphics/dpu_hw/dsi/dsi_sctrl_reg.h")
SCTRL_OPS_C_REL = Path("graphics/dpu_hw/dsi/dsi_hw_sctrl_ops.c")
CTRL_OPS_C_REL = Path("graphics/dpu_hw/dsi/dsi_hw_ctrl_ops.c")


def _resolve_tmp_parent(explicit: str) -> Path:
    candidates = [explicit, os.environ.get("TMPDIR", "")]
    for raw in candidates:
        raw = raw.strip()
        if not raw:
            continue
        p = Path(raw).expanduser().resolve()
        ps = p.as_posix()
        if ps in ("/tmp", "/dev/shm") or ps.startswith(("/tmp/", "/dev/shm/")):
            raise SystemExit(f"Refusing to use RAM disk for scratch dir: {ps}")
        p.mkdir(parents=True, exist_ok=True)
        return p
    fallback = Path.home().resolve() / ".cache/paeonia-tmp"
    fallback.mkdir(parents=True, exist_ok=True)
    return fallback


def _extract_brace_block(src: str, start: int, brace_open: int, label: str) -> str:
    i = brace_open
    depth = 0
    in_str = False
    in_chr = False
    in_line_cmt = False
    in_blk_cmt = False
    n = len(src)
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if in_line_cmt:
            if c == "\n":
                in_line_cmt = False
            i += 1
            continue
        if in_blk_cmt:
            if c == "*" and nxt == "/":
                in_blk_cmt = False
                i += 2
                continue
            i += 1
            continue
        if in_str:
            if c == "\\" and i + 1 < n:
                i += 2
                continue
            if c == '"':
                in_str = False
            i += 1
            continue
        if in_chr:
            if c == "\\" and i + 1 < n:
                i += 2
                continue
            if c == "'":
                in_chr = False
            i += 1
            continue
        if c == "/" and nxt == "/":
            in_line_cmt = True
            i += 2
            continue
        if c == "/" and nxt == "*":
            in_blk_cmt = True
            i += 2
            continue
        if c == '"':
            in_str = True
            i += 1
            continue
        if c == "'":
            in_chr = True
            i += 1
            continue
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                end = i + 1
                if end < n and src[end] == ";":
                    end += 1
                return src[start:end]
        i += 1
    raise RuntimeError(f"Unterminated block for {label}")


def extract_c_function(src: str, fn_name: str, *, required: bool = True) -> str:
    pat = re.compile(
        rf"^(?:static\s+)?(?:inline\s+|noinline\s+)*(?:(?:struct\s+\w+\s*\*)|(?:int|void|bool|u32)\s+){re.escape(fn_name)}\s*\(",
        re.MULTILINE,
    )
    m = pat.search(src)
    if not m:
        if not required:
            return ""
        raise RuntimeError(f"Function {fn_name} not found")
    brace_open = src.find("{", m.end())
    if brace_open < 0:
        raise RuntimeError(f"Missing opening brace for {fn_name}")
    return _extract_brace_block(src, m.start(), brace_open, fn_name)


def extract_c_decl_block(src: str, header_regex: str, label: str, *, required: bool = True) -> str:
    m = re.search(header_regex, src, re.MULTILINE)
    if not m:
        if not required:
            return ""
        raise RuntimeError(f"Block {label} not found")
    brace_open = src.find("{", m.start())
    if brace_open < 0:
        raise RuntimeError(f"Missing opening brace for {label}")
    return _extract_brace_block(src, m.start(), brace_open, label)


def build_extracted_inc(files: dict[str, str], dst_inc: Path) -> dict[str, bool]:
    chunks: list[str] = [
        "/* Auto-extracted verbatim from real XRING O1 display driver sources */\n"
    ]

    # 1. Macros from headers / sources
    for src_key, macros in (
        ("panel_c", ("PREFERRED_MODE_INDEX",)),
        ("power_h", ("F1_CLK_DSI_SYS_208_M_9",)),
        ("hw_power_ops_h", ("DPU_PLL_MIN", "DPU_PLL_MAX")),
        (
            "sctrl_reg_h",
            (
                "PHY_IF_CFG0",
                "PHY_IF_CFG0_CFG_PHY_SHUTDOWN_N_SHIFT",
                "PHY_IF_CFG0_CFG_PHY_SHUTDOWN_N_MASK",
                "DSI_CLKGATE_W1C",
                "DSI_SRESET_W1C",
            ),
        ),
        ("sctrl_ops_c", ("FRAME_UPDATE_DELAY_US",)),
    ):
        for macro in macros:
            m = re.search(rf"^#define\s+{macro}\s+.+$", files[src_key], re.MULTILINE)
            if not m:
                raise RuntimeError(f"Macro {macro} not found in {src_key}")
            chunks.append(m.group(0) + "\n")

    for m in re.finditer(
        r"^#define\s+DPU_CONT_DISPLAY_RESET_\w+(?:[^\n]*\\\n)*[^\n]*$",
        files["cont_h"],
        re.MULTILINE,
    ):
        chunks.append(m.group(0) + "\n")

    m_div_max = re.search(r"^#define\s+DSI_BACKUP_IPI_DIV_MAX\s+.+$", files["power_c"], re.MULTILINE)
    has_div_max_guard = m_div_max is not None
    if m_div_max:
        chunks.append("#define HAVE_BACKUP_IPI_DIV_MAX_GUARD 1\n")
        chunks.append(m_div_max.group(0) + "\n")

    # 2. dpu_cont_display.c
    cont_c = files["cont_c"]
    for pat in (
        r"^static\s+u32\s+g_cont_display_ctrl\s*=\s*1;",
        r"^static\s+u32\s+g_cont_display_hw_handoff_mask;",
        r"^static\s+DEFINE_SPINLOCK\(g_cont_display_lock\);",
    ):
        m = re.search(pat, cont_c, re.MULTILINE)
        if not m:
            raise RuntimeError(f"Missing global matching {pat} in dpu_cont_display.c")
        chunks.append(m.group(0) + "\n")
    for fn in (
        "is_cont_display_enabled",
        "dpu_cont_display_disable",
        "dpu_cont_display_invalidate",
        "dpu_cont_display_consume_hw_reset",
    ):
        chunks.append(extract_c_function(cont_c, fn) + "\n\n")

    # 3. dsi_panel.c: dsi_panel_mode_update + dsi_panel_create
    panel_c = files["panel_c"]
    panel_mode_fn = extract_c_function(panel_c, "dsi_panel_mode_update")
    has_old_mode_init = "old_mode = new_mode" in panel_mode_fn
    chunks.append(panel_mode_fn + "\n\n")

    panel_create_fn = extract_c_function(panel_c, "dsi_panel_create")
    has_cold_panel_create_mode_init = "!panel->panel_info.modes" in panel_create_fn
    chunks.append(panel_create_fn + "\n\n")

    # 4. dsi_display.h: display_frame_timeout_get
    disp_h = files["display_h"]
    m_def_to = re.search(r"^#define\s+DSI_DEFAULT_FRAME_TIMEOUT_MS\s+.+$", disp_h, re.MULTILINE)
    has_frame_timeout_guard = m_def_to is not None
    if m_def_to:
        chunks.append("#define HAVE_FRAME_TIMEOUT_NULL_GUARD 1\n")
        chunks.append(m_def_to.group(0) + "\n")
    chunks.append(extract_c_function(disp_h, "display_frame_timeout_get") + "\n\n")

    # 5. graphics/dpu_hw/dsi: dsi_hw_sctrl_phy_shutdown, dsi_hw_sctrl_phy_reset, dsi_hw_ctrl_deinit
    sctrl_c = files["sctrl_ops_c"]
    chunks.append(extract_c_function(sctrl_c, "dsi_hw_sctrl_phy_shutdown") + "\n\n")
    phy_reset_fn = extract_c_function(sctrl_c, "dsi_hw_sctrl_phy_reset")
    has_stock_sctrl_reset = ("DSI_CLKGATE_W1C" in phy_reset_fn) and ("DSI_SRESET_W1C" in phy_reset_fn)
    chunks.append(phy_reset_fn + "\n\n")

    ctrl_deinit_hw_fn = extract_c_function(files["ctrl_ops_c"], "dsi_hw_ctrl_deinit")
    has_hw_ctrl_deinit_sctrl = "dsi_hw_sctrl_phy_reset" in ctrl_deinit_hw_fn
    chunks.append(ctrl_deinit_hw_fn + "\n\n")

    # 6. dsi_ctrl.c: dsi_ctrl_hw_deinit
    ctrl_hw_deinit_fn = extract_c_function(files["ctrl_c"], "dsi_ctrl_hw_deinit", required=False)
    has_ctrl_hw_deinit = bool(ctrl_hw_deinit_fn)
    if ctrl_hw_deinit_fn:
        chunks.append("#define HAVE_DSI_CTRL_HW_DEINIT 1\n")
        chunks.append(ctrl_hw_deinit_fn + "\n\n")

    # 7. dsi_display.c
    disp_c = files["display_c"]
    finish_fn = extract_c_function(disp_c, "dsi_display_finish")
    has_finish_guard = "!display || !display->panel" in finish_fn
    if has_finish_guard:
        chunks.append("#define HAVE_DISPLAY_FINISH_NULL_GUARD 1\n")
    chunks.append(finish_fn + "\n\n")

    obuf_fn = extract_c_function(disp_c, "dsi_display_get_obuf_depth_info")
    has_obuf_null_guard = "!display->panel->panel_info.current_mode" in obuf_fn
    if has_obuf_null_guard:
        chunks.append("#define HAVE_OBUF_NULL_GUARD 1\n")
    chunks.append(obuf_fn + "\n\n")

    flush_fn = extract_c_function(disp_c, "dsi_display_cmd_flush")
    has_cmd_flush_null_guard = "!display->panel->panel_info.current_mode" in flush_fn
    if has_cmd_flush_null_guard:
        chunks.append("#define HAVE_CMD_FLUSH_NULL_GUARD 1\n")
    chunks.append(flush_fn + "\n\n")

    dmg_fn = extract_c_function(disp_c, "dsi_display_damage_area_update")
    has_damage_null_guard = "!display->panel->panel_info.current_mode" in dmg_fn
    if has_damage_null_guard:
        chunks.append("#define HAVE_DAMAGE_NULL_GUARD 1\n")
    chunks.append(dmg_fn + "\n\n")

    disp_ctrl_deinit_fn = extract_c_function(disp_c, "dsi_display_ctrl_deinit", required=False)
    has_disp_ctrl_deinit = bool(disp_ctrl_deinit_fn)
    if disp_ctrl_deinit_fn:
        chunks.append("#define HAVE_DSI_DISPLAY_CTRL_DEINIT 1\n")
        chunks.append(disp_ctrl_deinit_fn + "\n\n")

    disp_ctrl_reinit_fn = extract_c_function(disp_c, "dsi_display_ctrl_reinit", required=False)
    has_disp_ctrl_reinit = bool(disp_ctrl_reinit_fn)
    if disp_ctrl_reinit_fn:
        chunks.append("#define HAVE_DSI_DISPLAY_CTRL_REINIT 1\n")
        chunks.append(disp_ctrl_reinit_fn + "\n\n")

    disp_ctrl_en_fn = extract_c_function(disp_c, "dsi_display_ctrl_enable")
    has_ctrl_enable_wait_ready = "dsi_ctrl_hw_wait_ready" in disp_ctrl_en_fn
    chunks.append(disp_ctrl_en_fn + "\n\n")

    tmg_init_fn = extract_c_function(disp_c, "dsi_display_tmg_init")
    chunks.append(tmg_init_fn + "\n\n")

    disp_en_fn = extract_c_function(disp_c, "__dsi_display_enable")
    has_tmg_before_dsi_deinit = (
        "DPU_CONT_DISPLAY_RESET_TMG_HW" in disp_en_fn
        and "DPU_CONT_DISPLAY_RESET_DSI_HW" in disp_en_fn
        and disp_en_fn.index("DPU_CONT_DISPLAY_RESET_TMG_HW")
        < disp_en_fn.index("DPU_CONT_DISPLAY_RESET_DSI_HW")
    )
    chunks.append(disp_en_fn + "\n\n")

    # 7b. mi_dsi_panel.c: mi_dsi_panel_timing_switch
    mi_ts_fn = extract_c_function(files["mi_panel_c"], "mi_dsi_panel_timing_switch")
    has_mi_ts_null_guard = "if (!current_mode" in mi_ts_fn
    if has_mi_ts_null_guard:
        chunks.append("#define HAVE_MI_TIMING_SWITCH_NULL_GUARD 1\n")
    chunks.append(mi_ts_fn + "\n\n")

    # 8. dsi_power.c: globals + power/clock functions
    power_c = files["power_c"]
    m_pmgr = re.search(r"^static\s+struct\s+dsi_power_mgr\s+\*g_dsi_power_mgr;", power_c, re.MULTILINE)
    if not m_pmgr:
        raise RuntimeError("g_dsi_power_mgr not found in dsi_power.c")
    chunks.append(m_pmgr.group(0) + "\n")
    chunks.append(extract_c_function(power_c, "set_clk_dsi_sys_rate") + "\n\n")

    backup_ipi_fn = extract_c_function(power_c, "dsi_backup_ipi_clk_set_rate")
    has_zero_rate_guard = "if (!base_rate)" in backup_ipi_fn
    if has_zero_rate_guard:
        chunks.append("#define HAVE_BACKUP_IPI_ZERO_RATE_GUARD 1\n")
    chunks.append(backup_ipi_fn + "\n\n")

    pdown_fn = extract_c_function(power_c, "dsi_power_down")
    has_pll_enabled_tracking = "clk_dpu_pll_enabled" in pdown_fn
    if has_pll_enabled_tracking:
        chunks.append("#define HAVE_CLK_DPU_PLL_TRACKING 1\n")
    chunks.append(pdown_fn + "\n\n")

    chunks.append(extract_c_function(power_c, "dsi_ipi_clk_mode_get") + "\n\n")

    pup_fn = extract_c_function(power_c, "dsi_power_up")
    has_power_up_rollback = pup_fn.lstrip().startswith("static int dsi_power_up")
    chunks.append(pup_fn + "\n\n")

    pget_internal_fn = extract_c_function(power_c, "dsi_power_get_internal", required=False)
    has_power_get_and_reinit = bool(pget_internal_fn)
    if pget_internal_fn:
        chunks.append(pget_internal_fn + "\n\n")

    chunks.append(extract_c_function(power_c, "dsi_power_get") + "\n\n")

    pget_reinit_fn = extract_c_function(power_c, "dsi_power_get_and_reinit", required=False)
    if pget_reinit_fn:
        chunks.append(pget_reinit_fn + "\n\n")

    pput_fn = extract_c_function(power_c, "dsi_power_put")
    has_pput_mutex_check = (
        "mutex_lock(&power_mgr->lock);" in pput_fn
        and "WARN_ON(power_mgr->count == 0)" in pput_fn
        and pput_fn.index("mutex_lock(&power_mgr->lock);")
        < pput_fn.index("WARN_ON(power_mgr->count == 0)")
    )
    chunks.append(pput_fn + "\n\n")

    chunks.append(extract_c_function(power_c, "is_dsi_powered_on") + "\n\n")

    pmgr_init_fn = extract_c_function(power_c, "dsi_power_mgr_init")
    has_pmgr_init_clk_guard = "clk_dsi_sys_enabled" in pmgr_init_fn
    chunks.append(pmgr_init_fn + "\n\n")

    # 8b. dsi_display.c command power prepare/unprepare & transfer (depend on dsi_power_*)
    cmd_prep_fn = extract_c_function(disp_c, "dsi_display_cmd_power_prepare_locked")
    has_cmd_power_prepare_guard = "is_dsi_powered_on()" in cmd_prep_fn
    chunks.append(cmd_prep_fn + "\n\n")
    chunks.append(extract_c_function(disp_c, "dsi_display_cmd_power_unprepare_locked") + "\n\n")
    chunks.append(extract_c_function(disp_c, "dsi_display_cmd_transfer_locked") + "\n\n")

    # 9. idle_ctrl: enum idle_mode + dpu_cmd_idle_enter / dpu_cmd_idle_exit
    idle_h = files["idle_h"]
    idle_cmd_c = files["idle_cmd_c"]
    chunks.append(extract_c_decl_block(idle_h, r"^enum\s+idle_mode\b", "enum idle_mode") + "\n\n")
    chunks.append(extract_c_function(idle_cmd_c, "need_disable_tmg_first") + "\n\n")
    idle_enter_fn = extract_c_function(idle_cmd_c, "dpu_cmd_idle_enter")
    chunks.append(idle_enter_fn + "\n\n")
    idle_exit_fn = extract_c_function(idle_cmd_c, "dpu_cmd_idle_exit")
    strip_cmt = lambda s: re.sub(r"/\*.*?\*/|//[^\n]*", "", s, flags=re.S)
    has_idle_exit_reinit = (
        ("dsi_power_get_and_reinit" in strip_cmt(idle_exit_fn))
        and ("dsi_display_lock" not in strip_cmt(idle_enter_fn))
        and ("dsi_display_lock" not in strip_cmt(idle_exit_fn))
    )
    chunks.append(idle_exit_fn + "\n\n")

    dst_inc.write_text("\n".join(chunks), encoding="utf-8")
    return {
        "has_old_mode_init": has_old_mode_init,
        "has_cold_panel_create_mode_init": has_cold_panel_create_mode_init,
        "has_frame_timeout_guard": has_frame_timeout_guard,
        "has_finish_guard": has_finish_guard,
        "has_obuf_null_guard": has_obuf_null_guard,
        "has_cmd_flush_null_guard": has_cmd_flush_null_guard,
        "has_damage_null_guard": has_damage_null_guard,
        "has_mi_ts_null_guard": has_mi_ts_null_guard,
        "has_zero_rate_guard": has_zero_rate_guard,
        "has_div_max_guard": has_div_max_guard,
        "has_stock_sctrl_reset": has_stock_sctrl_reset,
        "has_hw_ctrl_deinit_sctrl": has_hw_ctrl_deinit_sctrl,
        "has_ctrl_hw_deinit": has_ctrl_hw_deinit,
        "has_disp_ctrl_deinit": has_disp_ctrl_deinit,
        "has_disp_ctrl_reinit": has_disp_ctrl_reinit,
        "has_ctrl_enable_wait_ready": has_ctrl_enable_wait_ready,
        "has_tmg_before_dsi_deinit": has_tmg_before_dsi_deinit,
        "has_pll_enabled_tracking": has_pll_enabled_tracking,
        "has_power_up_rollback": has_power_up_rollback,
        "has_power_get_and_reinit": has_power_get_and_reinit,
        "has_pput_mutex_check": has_pput_mutex_check,
        "has_pmgr_init_clk_guard": has_pmgr_init_clk_guard,
        "has_cmd_power_prepare_guard": has_cmd_power_prepare_guard,
        "has_idle_exit_reinit": has_idle_exit_reinit,
    }


def _rel_map() -> dict[str, Path]:
    return {
        "cont_h": CONT_H_REL,
        "cont_c": CONT_C_REL,
        "panel_c": PANEL_C_REL,
        "mi_panel_c": MI_PANEL_C_REL,
        "display_h": DISPLAY_H_REL,
        "display_c": DISPLAY_C_REL,
        "ctrl_c": CTRL_C_REL,
        "power_h": POWER_H_REL,
        "power_c": POWER_C_REL,
        "idle_h": IDLE_H_REL,
        "idle_cmd_c": IDLE_CMD_C_REL,
        "hw_power_ops_h": HW_POWER_OPS_H_REL,
        "sctrl_reg_h": SCTRL_REG_H_REL,
        "sctrl_ops_c": SCTRL_OPS_C_REL,
        "ctrl_ops_c": CTRL_OPS_C_REL,
    }


def load_worktree_files() -> dict[str, str]:
    return {k: (REPO_ROOT / v).read_text(encoding="utf-8") for k, v in _rel_map().items()}


def load_git_files(ref: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for k, rel in _rel_map().items():
        out[k] = subprocess.check_output(
            ["git", "-C", str(REPO_ROOT), "show", f"{ref}:{rel.as_posix()}"],
            text=True,
        )
    return out


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Run 3-mode host C regression tests for DSI cold power-on CRST, idle-exit, and screen-off/on fixes."
    )
    ap.add_argument("--unpatched-git-ref", default="", help="Optional git ref for strict negative mutation check")
    ap.add_argument("--tmp-dir", default="", help="NVMe scratch parent directory")
    ap.add_argument("--json-out", default="", help="Optional JSON report output path")
    args = ap.parse_args()

    tmp_parent = _resolve_tmp_parent(args.tmp_dir)
    stage = Path(tempfile.mkdtemp(prefix="dsi_cold_poweron_crst_ut_", dir=str(tmp_parent)))
    try:
        patched_inc_dir = stage / "patched_inc"
        patched_inc_dir.mkdir(parents=True)
        meta = build_extracted_inc(
            load_worktree_files(),
            patched_inc_dir / "dsi_cold_poweron_crst_extracted.inc",
        )
        for key, present in meta.items():
            assert present, f"Expected feature {key} in patched source"

        src_c = TESTS_DIR / "test_dsi_cold_poweron_crst.c"
        pmap = [
            f"-ffile-prefix-map={Path.home().resolve()}=/host",
            f"-ffile-prefix-map={REPO_ROOT}=/src",
            f"-ffile-prefix-map={stage}=/stage",
        ]
        modes = [
            (
                "clang_normal",
                ["clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                 "-Wno-unused-parameter", "-Wno-unused-but-set-variable", *pmap],
            ),
            (
                "clang_asan_ubsan_lsan",
                [
                    "clang", "-std=gnu11", "-O1", "-g",
                    "-fsanitize=address,undefined,leak",
                    "-fno-sanitize-recover=all",
                    "-fno-omit-frame-pointer",
                    "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-parameter", "-Wno-unused-but-set-variable", *pmap,
                ],
            ),
            (
                "gcc_fortify3_boundary",
                [
                    "gcc", "-std=gnu11", "-O2",
                    "-D_FORTIFY_SOURCE=3", "-fstack-protector-strong",
                    "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-parameter", "-Wno-unused-but-set-variable", *pmap,
                ],
            ),
        ]

        mode_results: dict[str, dict[str, object]] = {}
        for name, cc_cmd in modes:
            bin_path = stage / f"test_dsi_cold_poweron_{name}"
            cmd = [*cc_cmd, f"-I{patched_inc_dir}", str(src_c), "-o", str(bin_path)]
            subprocess.run(cmd, check=True)
            res = subprocess.run([str(bin_path)], capture_output=True, text=True, check=True)
            print(f"=== MODE {name} ===")
            print(res.stdout.rstrip())
            if res.stderr.strip():
                print(res.stderr.rstrip())
            assert "ALL_TESTS_PASS" in res.stdout, f"Missing ALL_TESTS_PASS sentinel in {name}"
            mode_results[name] = {
                "passed": True,
                "returncode": res.returncode,
                "summary": res.stdout.strip().splitlines()[-1],
            }

        neg_result: dict[str, object] = {
            "executed": False,
            "status": "SKIP",
            "reason": "no --unpatched-git-ref provided",
        }
        if args.unpatched_git_ref:
            unpatched_inc_dir = stage / "unpatched_inc"
            unpatched_inc_dir.mkdir(parents=True)
            neg_meta = build_extracted_inc(
                load_git_files(args.unpatched_git_ref),
                unpatched_inc_dir / "dsi_cold_poweron_crst_extracted.inc",
            )
            neg_bin = stage / "test_dsi_cold_poweron_negative_unpatched"
            subprocess.run(
                [
                    "clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-parameter", "-Wno-unused-but-set-variable", *pmap,
                    f"-I{unpatched_inc_dir}", str(src_c), "-o", str(neg_bin),
                ],
                check=True,
            )
            neg_run = subprocess.run([str(neg_bin)], capture_output=True, text=True)
            if neg_run.returncode == 0:
                raise SystemExit("FALSE-GREEN DETECTED: unpatched driver unexpectedly passed regression test!")
            if neg_run.returncode != 1:
                raise SystemExit(
                    f"UNEXPECTED NEGATIVE MUTATION EXIT: expected rc=1, got rc={neg_run.returncode}\n"
                    f"stderr:\n{neg_run.stderr}"
                )
            # R2-specific runtime failure markers (must fire on BOTH R1 e68b9efa and pre-R1 8fe42e6)
            r2_markers = (
                "TESTS_FAILED ",
                "g_dsi_display_lock_calls == 1 (expected 0)",
                "g_dsi_display_lock_while_idle_lock_held == 1 (expected 0)",
                "g_tmg_enable_calls == 1 (expected 0)",
                "g_ulps_exit_calls == 1 (expected 0)",
                "condition false: idle_ctx.ulps_status",
                "condition false: !g_powered_on_seen_during_power_up",
                "g_host_cmd_transfer_calls == 1 (expected 0)",
                "condition false: !disp.initialized",
            )
            if neg_meta["has_disp_ctrl_reinit"]:
                # R1 baseline (e68b9efa): R1 fixes pass, all R2 P0/P1 runtime assertions fail
                expected_markers = r2_markers + (
                    "g_ctrl_reinit_seen_power_lock_depth == 0 (expected 1)",
                )
            else:
                # Pre-R1 baseline (8fe42e6): R1 + R2 runtime assertions all fail (zero #ifdef masks)
                expected_markers = r2_markers + (
                    "condition false: panel.panel_info.old_mode == &mode_120hz",
                    "condition false: created->panel_info.current_mode == &panel_modes[0]",
                    'condition false: 0 && "display_frame_timeout_get lacks NULL guard"',
                    'condition false: 0 && "dsi_display_finish lacks NULL panel/old_mode guard"',
                    "g_dsi_hw_power_down_calls == 1 (expected 0)",
                    "condition false: ev_clk >= 0 && ev_rate > ev_clk && ev_up > ev_rate",
                    'condition false: 0 && "dsi_backup_ipi_clk_set_rate lacks zero-rate guard"',
                    'condition false: 0 && "dsi_backup_ipi_clk_set_rate lacks 6-bit div max guard"',
                    "g_ctrl_pwr_up_writes == 1 (expected 0)",
                    "sctrl_blk0.regs[DSI_CLKGATE_W1C >> 2] == 0x0 (expected 0xffff)",
                    "sctrl_blk0.regs[DSI_SRESET_W1C >> 2] == 0x0 (expected 0xffff)",
                    'condition false: 0 && "dsi_display_ctrl_deinit missing"',
                    "g_panel_enable_observed_timeout == 0x0 (expected 0x19)",
                    "condition false: e_tdis >= 0 && e_cg > e_tdis && e_sreset > e_cg",
                    "condition false: e_ipi > e_sr && e_clkoff > e_ipi && e_pdown > e_clkoff",
                    "g_ctrl_hw_wait_ready_calls == 0 (expected 1)",
                    "pmgr.count == 0x1 (expected 0x0)",
                    "clk_pll.enable_cnt == -1 (expected 0)",
                    "clk_sys.enable_cnt == -1 (expected 0)",
                    "g_warn_seen_mutex_depth == 0 (expected 1)",
                )
            missing_markers = [mk for mk in expected_markers if mk not in neg_run.stderr]
            if missing_markers:
                raise SystemExit(
                    f"NEGATIVE MUTATION ASSERTION MISMATCH: missing expected markers {missing_markers}\n"
                    f"stderr:\n{neg_run.stderr}"
                )
            stderr_lines = [ln for ln in neg_run.stderr.strip().splitlines() if ln.strip()]
            print("=== NEGATIVE_MUTATION (unpatched baseline) ===")
            print(f"Expected failure observed rc={neg_run.returncode}, total_fail_lines={len(stderr_lines)}:")
            for ln in stderr_lines[:18]:
                print("  " + ln)
            neg_result = {
                "executed": True,
                "status": "PASS",
                "unpatched_ref": args.unpatched_git_ref,
                "expected_failure_observed": True,
                "returncode": neg_run.returncode,
                "matched_expected_markers": list(expected_markers),
                "failure_lines_count": len(stderr_lines),
                "first_failures": stderr_lines[:18],
            }
        else:
            print("=== NEGATIVE_MUTATION: SKIP (no --unpatched-git-ref provided) ===")

        report = {
            "passed": True,
            "extracted_features": meta,
            "modes": mode_results,
            "negative_mutation": neg_result,
        }
        if args.json_out:
            jp = Path(args.json_out)
            jp.parent.mkdir(parents=True, exist_ok=True)
            jp.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

        if neg_result["executed"]:
            print("ALL_3_MODES_AND_NEGATIVE_MUTATION_PASS dsi_cold_poweron_crst")
        else:
            print("ALL_3_MODES_PASS_NEGATIVE_MUTATION_SKIP dsi_cold_poweron_crst")
        return 0
    finally:
        shutil.rmtree(stage, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
