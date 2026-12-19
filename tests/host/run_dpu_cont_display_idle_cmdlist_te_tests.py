#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode host C regression runner + strict negative mutation check
for:
  - Stale continuous-display LDO validation & cold-start handoff reset
    (dpu_cont_display.{h,c}, dsi_panel.c, dsi_power.c, dsi_display.c)
  - OS4 enum idle_mode alignment & OS3 normalization
    (dpu_idle_core.{h,c}, dpu_idle_cmd.c, dpu_idle_utils.c)
  - CMDList channel register RMW preservation (dpu_hw_cmdlist_ops.c)
  - TE IRQ request_irq/free_irq & pinctrl rollback symmetry (dsi_display.c)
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
POWER_C_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_power.c")
DISPLAY_C_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_display.c")
ENCODER_C_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_encoder.c")
MI_PANEL_C_REL = Path("xring-modules/drivers/display/dpu/mi_disp/mi_dsi_panel.c")
IDLE_H_REL = Path("xring-modules/drivers/display/dpu/idle_ctrl/dpu_idle_core.h")
IDLE_CMD_C_REL = Path("xring-modules/drivers/display/dpu/idle_ctrl/dpu_idle_cmd.c")
IDLE_CORE_C_REL = Path("xring-modules/drivers/display/dpu/idle_ctrl/dpu_idle_core.c")
IDLE_UTILS_C_REL = Path("xring-modules/drivers/display/dpu/idle_ctrl/dpu_idle_utils.c")
CMDLIST_REG_H_REL = Path("xring-modules/drivers/display/dpu/cmdlist/hw/hw_reg/dpu_hw_cmdlist_reg.h")
CMDLIST_OPS_C_REL = Path("xring-modules/drivers/display/dpu/cmdlist/hw/dpu_hw_cmdlist_ops.c")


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
        rf"^(?:static\s+)?(?:inline\s+|noinline\s+)*(?:int|void|bool|u32)\s+{re.escape(fn_name)}\s*\(",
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

    # 1. dpu_cont_display.h macros + dpu_cont_display.c
    cont_h = files["cont_h"]
    cont_c = files["cont_c"]
    has_cont_inv = "dpu_cont_display_invalidate" in cont_c
    if has_cont_inv:
        chunks.append("#define HAVE_CONT_DISPLAY_INVALIDATE 1\n")
        for m in re.finditer(
            r"^#define\s+DPU_CONT_DISPLAY_RESET_\w+(?:[^\n]*\\\n)*[^\n]*$",
            cont_h,
            re.MULTILINE,
        ):
            chunks.append(m.group(0) + "\n")
    for pat in (
        r"^static\s+u32\s+g_cont_display_ctrl\s*=\s*1;",
        r"^static\s+u32\s+g_cont_display_hw_handoff_mask;",
        r"^static\s+DEFINE_SPINLOCK\(g_cont_display_lock\);",
    ):
        m = re.search(pat, cont_c, re.MULTILINE)
        if m:
            chunks.append(m.group(0) + "\n")
    for fn in (
        "dpu_cont_display_status_get",
        "is_cont_display_enabled",
        "dpu_cont_display_disable",
    ):
        chunks.append(extract_c_function(cont_c, fn) + "\n\n")
    for fn in ("dpu_cont_display_invalidate", "dpu_cont_display_consume_hw_reset"):
        body = extract_c_function(cont_c, fn, required=False)
        if body:
            chunks.append(body + "\n\n")
    chunks.append(extract_c_function(cont_c, "release_logo_buffer") + "\n\n")

    # 2. dsi_panel.c supply validation + GPIO degradation reset
    panel_c = files["panel_c"]
    has_validate_is_primary = False
    for fn in (
        "dsi_panel_validate_cont_display_supplies",
        "dsi_panel_reset_degraded_cont_display_gpios",
    ):
        body = extract_c_function(panel_c, fn, required=False)
        if body:
            if fn == "dsi_panel_validate_cont_display_supplies" and "bool is_primary" in body.splitlines()[0] + (body.splitlines()[1] if len(body.splitlines()) > 1 else ""):
                has_validate_is_primary = True
                chunks.append("#define HAVE_VALIDATE_IS_PRIMARY 1\n")
            chunks.append(body + "\n\n")

    # 3. dsi_power.c
    chunks.append(extract_c_function(files["power_c"], "dsi_power_up") + "\n\n")

    # 4. dsi_display.c (TE IRQ, pinctrl helper, TMG init, bind)
    disp_c = files["display_c"]
    te_pinctrl_helper = extract_c_function(disp_c, "dsi_display_te_pinctrl_select", required=False)
    has_te_pinctrl_guard = bool(te_pinctrl_helper)
    if te_pinctrl_helper:
        chunks.append("#define HAVE_TE_PINCTRL_SELECT_GUARD 1\n")
        chunks.append(te_pinctrl_helper + "\n\n")
    for fn in (
        "dsi_display_te_irq_register",
        "dsi_display_te_irq_unregister",
        "dsi_display_te_irq_ctrl",
        "dsi_display_te_check_timeout",
        "dsi_display_tmg_init",
        "__dsi_display_enable",
        "dsi_display_bind",
    ):
        chunks.append(extract_c_function(disp_c, fn) + "\n\n")

    # 4b. mi_dsi_panel.c + dsi_encoder.c (cold-start panel infos & build_id guard)
    mi_panel_c = files["mi_panel_c"]
    enc_c = files["encoder_c"]
    chunks.append("#define MI_DISPLAY_MODIFY 1\n")
    chunks.append(extract_c_function(mi_panel_c, "mi_dsi_panel_enable") + "\n\n")
    chunks.append(extract_c_function(enc_c, "dsi_encoder_enable") + "\n\n")

    # 5. Idle control: dpu_idle_core.h, dpu_idle_cmd.c, dpu_idle_core.c, dpu_idle_utils.c
    idle_h = files["idle_h"]
    idle_cmd_c = files["idle_cmd_c"]
    idle_core_c = files["idle_core_c"]
    idle_utils_c = files["idle_utils_c"]
    chunks.append(extract_c_decl_block(idle_h, r"^enum\s+idle_mode\b", "enum idle_mode") + "\n\n")
    has_idle_norm = "dpu_idle_normalize_policy" in idle_h
    if has_idle_norm:
        chunks.append("#define HAVE_IDLE_NORMALIZE 1\n")
        for m in re.finditer(r"^#define\s+IDLE_POLICY_OS3_\w+\s+.+$", idle_h, re.MULTILINE):
            chunks.append(m.group(0) + "\n")
        chunks.append(extract_c_function(idle_h, "dpu_idle_normalize_policy") + "\n\n")
    chunks.append(extract_c_decl_block(idle_h, r"^enum\s+idle_restore_policy\b", "enum idle_restore_policy") + "\n\n")
    m_basic = re.search(r"^#define\s+BASIC_POLICY\s+.+$", idle_cmd_c, re.MULTILINE)
    if not m_basic:
        raise RuntimeError("BASIC_POLICY not found in dpu_idle_cmd.c")
    chunks.append(m_basic.group(0) + "\n")
    chunks.append(
        extract_c_decl_block(idle_cmd_c, r"^static\s+u32\s+g_avail_idle_policy\[\]\s*=", "g_avail_idle_policy")
        + "\n\n"
    )
    for fn in ("dpu_idle_power_disable", "dpu_idle_power_enable"):
        chunks.append(extract_c_function(idle_utils_c, fn) + "\n\n")
    for fn in (
        "dpu_cmd_idle_check_idle_policy",
        "dpu_cmd_idle_get_basic_policy",
        "need_cfg_work",
        "need_disable_tmg_first",
        "need_unmount_scene_ctrl",
        "dpu_cmd_idle_enter",
        "dpu_cmd_idle_exit",
    ):
        chunks.append(extract_c_function(idle_cmd_c, fn) + "\n\n")
    for fn in ("update_restore_mode", "dpu_idle_set_idle_policy"):
        chunks.append(extract_c_function(idle_core_c, fn) + "\n\n")

    # 6. CMDList reg defines + ops
    cmd_reg_h = files["cmdlist_reg_h"]
    cmd_ops_c = files["cmdlist_ops_c"]
    for macro in (
        "CMDLIST_CH_ARCACHE_OFFSET",
        "CMDLIST_CH_ARCACHE_SHIFT",
        "CMDLIST_CH_ARCACHE_LENGTH",
        "CMDLIST_CH_ARQOS_SHIFT",
        "CMDLIST_CH_ARQOS_LENGTH",
        "CMDLIST_CH_ARREGION_SHIFT",
        "CMDLIST_CH_ARREGION_LENGTH",
        "CMDLIST_CH_Y_FIRST_SHIFT",
        "CMDLIST_CH_Y_FIRST_LENGTH",
        "CMDLIST_CH_OSD_DEP_SHIFT",
        "CMDLIST_CH_OSD_DEP_LENGTH",
    ):
        m = re.search(rf"^#define\s+{macro}\s+.+$", cmd_reg_h, re.MULTILINE)
        if not m:
            raise RuntimeError(f"Macro {macro} not found in dpu_hw_cmdlist_reg.h")
        chunks.append(m.group(0) + "\n")
    for fn in ("merge_bits", "cmdlist_outp32", "cmdlist_first_layer_y_setup", "cmdlist_qos_config"):
        chunks.append(extract_c_function(cmd_ops_c, fn) + "\n\n")

    dst_inc.write_text("\n".join(chunks), encoding="utf-8")
    return {
        "has_cont_display_invalidate": has_cont_inv,
        "has_validate_is_primary": has_validate_is_primary,
        "has_te_pinctrl_guard": has_te_pinctrl_guard,
        "has_idle_normalize": has_idle_norm,
    }


def load_worktree_files() -> dict[str, str]:
    rel_map = {
        "cont_h": CONT_H_REL,
        "cont_c": CONT_C_REL,
        "panel_c": PANEL_C_REL,
        "power_c": POWER_C_REL,
        "display_c": DISPLAY_C_REL,
        "encoder_c": ENCODER_C_REL,
        "mi_panel_c": MI_PANEL_C_REL,
        "idle_h": IDLE_H_REL,
        "idle_cmd_c": IDLE_CMD_C_REL,
        "idle_core_c": IDLE_CORE_C_REL,
        "idle_utils_c": IDLE_UTILS_C_REL,
        "cmdlist_reg_h": CMDLIST_REG_H_REL,
        "cmdlist_ops_c": CMDLIST_OPS_C_REL,
    }
    return {k: (REPO_ROOT / v).read_text(encoding="utf-8") for k, v in rel_map.items()}


def load_git_files(ref: str) -> dict[str, str]:
    rel_map = {
        "cont_h": CONT_H_REL,
        "cont_c": CONT_C_REL,
        "panel_c": PANEL_C_REL,
        "power_c": POWER_C_REL,
        "display_c": DISPLAY_C_REL,
        "encoder_c": ENCODER_C_REL,
        "mi_panel_c": MI_PANEL_C_REL,
        "idle_h": IDLE_H_REL,
        "idle_cmd_c": IDLE_CMD_C_REL,
        "idle_core_c": IDLE_CORE_C_REL,
        "idle_utils_c": IDLE_UTILS_C_REL,
        "cmdlist_reg_h": CMDLIST_REG_H_REL,
        "cmdlist_ops_c": CMDLIST_OPS_C_REL,
    }
    out: dict[str, str] = {}
    for k, rel in rel_map.items():
        out[k] = subprocess.check_output(
            ["git", "-C", str(REPO_ROOT), "show", f"{ref}:{rel.as_posix()}"],
            text=True,
        )
    return out


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Run 3-mode host C regression tests for cont-display/idle/cmdlist/TE fixes."
    )
    ap.add_argument("--unpatched-git-ref", default="", help="Optional git ref for negative mutation check")
    ap.add_argument("--tmp-dir", default="", help="NVMe scratch parent directory")
    ap.add_argument("--json-out", default="", help="Optional JSON report output path")
    args = ap.parse_args()

    tmp_parent = _resolve_tmp_parent(args.tmp_dir)
    stage = Path(tempfile.mkdtemp(prefix="dpu_cont_idle_cmdlist_te_ut_", dir=str(tmp_parent)))
    try:
        patched_inc_dir = stage / "patched_inc"
        patched_inc_dir.mkdir(parents=True)
        meta = build_extracted_inc(
            load_worktree_files(),
            patched_inc_dir / "dpu_cont_idle_cmdlist_te_extracted.inc",
        )
        assert meta["has_cont_display_invalidate"], "Expected dpu_cont_display_invalidate() in patched source"
        assert meta["has_validate_is_primary"], "Expected primary-only cont-display supply guard in patched source"
        assert meta["has_te_pinctrl_guard"], "Expected dsi_display_te_pinctrl_select() in patched source"
        assert meta["has_idle_normalize"], "Expected dpu_idle_normalize_policy() in patched source"

        src_c = TESTS_DIR / "test_dpu_cont_display_idle_cmdlist_te.c"
        pmap = [
            f"-ffile-prefix-map={Path.home().resolve()}=/host",
            f"-ffile-prefix-map={REPO_ROOT}=/src",
            f"-ffile-prefix-map={stage}=/stage",
        ]
        modes = [
            (
                "clang_normal",
                ["clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", *pmap],
            ),
            (
                "clang_asan_ubsan_lsan",
                [
                    "clang", "-std=gnu11", "-O1", "-g",
                    "-fsanitize=address,undefined,leak",
                    "-fno-sanitize-recover=all",
                    "-fno-omit-frame-pointer",
                    "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", *pmap,
                ],
            ),
            (
                "gcc_fortify3_boundary",
                [
                    "gcc", "-std=gnu11", "-O2",
                    "-D_FORTIFY_SOURCE=3", "-fstack-protector-strong",
                    "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", *pmap,
                ],
            ),
        ]

        mode_results: dict[str, dict[str, object]] = {}
        for name, cc_cmd in modes:
            bin_path = stage / f"test_dpu_te_irq_{name}"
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
            build_extracted_inc(
                load_git_files(args.unpatched_git_ref),
                unpatched_inc_dir / "dpu_cont_idle_cmdlist_te_extracted.inc",
            )
            neg_bin = stage / "test_dpu_te_irq_negative_unpatched"
            subprocess.run(
                [
                    "clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-parameter", *pmap,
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
            # Every root-cause class (including OS4 BIT(4) IDLE_DSI_POWER_OFF, cold-start
            # panel_infos & build_id guard, and TE pinctrl/negative-IRQ safety) must fail
            # explicitly on the unpatched baseline.
            expected_markers = (
                "TESTS_FAILED ",
                "condition false: !is_cont_display_enabled()",
                "condition false: ev_clk >= 0 && ev_rate > ev_clk && ev_up > ev_rate",
                "g_dsi_ctrl_deinit_calls == 0 (expected 1)",
                "g_tmg_disable_calls == 0 (expected 1)",
                "NULL device_node dereferenced",
                "dpu_cmd_idle_get_basic_policy() == 0x6 (expected 0x4)",
                "(u32)IDLE_DSI_POWER_OFF == 0x400 (expected 0x10)",
                "g_dsi_power_put_calls == 0 (expected 1)",
                "condition false: dpu_cmd_idle_check_idle_policy(0xecU)",
                "(got >> CMDLIST_CH_OSD_DEP_SHIFT) & 0xfU == 0x0 (expected 0x4)",
                "g_devm_request_irq_calls == 1 (expected 0)",
                "g_irq_clear_unlazy_calls == 0 (expected 1)",
                "g_free_irq_calls == 1 (expected 0)",
                "invalid pinctrl/state passed to pinctrl_select_state",
                "g_read_panel_infos_calls == 0 (expected 1)",
                "g_csc_temper_comp_calls == 1 (expected 0)",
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
            for ln in stderr_lines[:12]:
                print("  " + ln)
            neg_result = {
                "executed": True,
                "status": "PASS",
                "unpatched_ref": args.unpatched_git_ref,
                "expected_failure_observed": True,
                "returncode": neg_run.returncode,
                "matched_expected_markers": list(expected_markers),
                "failure_lines_count": len(stderr_lines),
                "first_failures": stderr_lines[:12],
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
            print("ALL_3_MODES_AND_NEGATIVE_MUTATION_PASS dpu_cont_display_idle_cmdlist_te")
        else:
            print("ALL_3_MODES_PASS_NEGATIVE_MUTATION_SKIP dpu_cont_display_idle_cmdlist_te")
        return 0
    finally:
        shutil.rmtree(stage, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
