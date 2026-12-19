#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode host C regression runner + negative mutation check for
DPU-relative DSI hardware block offset normalization in dsi_common.h,
dsi_tmg_hw.c, dsi_ctrl_hw.c, and dpu_reg_ops.c.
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

DSI_COMMON_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_common.h")
DSI_TMG_HW_REL = Path("xring-modules/drivers/display/dpu/dsi/hw/dsi_tmg_hw.c")
DSI_TMG_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_tmg.c")
DSI_CTRL_HW_REL = Path("xring-modules/drivers/display/dpu/dsi/hw/dsi_ctrl_hw.c")
DSI_CTRL_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_ctrl.c")
DSI_DISPLAY_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_display.c")
DPU_REG_OPS_REL = Path("xring-modules/drivers/display/dpu/dpu_reg_ops.c")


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


def extract_c_function(src: str, fn_name: str, *, required: bool = True) -> str:
    pat = re.compile(
        rf"^(?:static\s+)?(?:inline\s+|noinline\s+)*(?:int|void|u32)\s+{re.escape(fn_name)}\s*\(",
        re.MULTILINE,
    )
    m = pat.search(src)
    if not m:
        if not required:
            return ""
        raise RuntimeError(f"Function {fn_name} not found")
    start = m.start()
    brace_open = src.find("{", m.end())
    if brace_open < 0:
        raise RuntimeError(f"Missing opening brace for {fn_name}")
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
                return src[start : i + 1]
        i += 1
    raise RuntimeError(f"Unterminated function body for {fn_name}")


def build_extracted_inc(
    common_txt: str,
    tmg_hw_txt: str,
    tmg_txt: str,
    ctrl_hw_txt: str,
    ctrl_txt: str,
    display_txt: str,
    reg_ops_txt: str,
    dst_inc: Path,
) -> bool:
    chunks: list[str] = [
        "/* Auto-extracted verbatim from dsi_common.h, dsi_tmg_hw.c, dsi_tmg.c, "
        "dsi_ctrl_hw.c, dsi_ctrl.c, dsi_display.c, dpu_reg_ops.c */\n"
    ]
    for macro in ("MEM_DPU_BASE_ADDR", "MEM_DPU_MAX_WINDOW_SIZE"):
        m = re.search(rf"^#define\s+{macro}\s+.+$", common_txt, re.MULTILINE)
        if m:
            chunks.append(m.group(0) + "\n")

    helper = extract_c_function(common_txt, "dsi_resolve_dpu_blk_offset", required=False)
    has_helper = bool(helper)
    if has_helper:
        chunks.append("#define HAVE_DSI_RESOLVE_HELPER 1\n")
        chunks.append(helper + "\n\n")

    range_helper = extract_c_function(common_txt, "dsi_validate_dpu_blk_range", required=False)
    if range_helper:
        chunks.append("#define HAVE_DSI_VALIDATE_RANGE_HELPER 1\n")
        chunks.append(range_helper + "\n\n")

    for fn in ("dpu_reg_hw_info_dump", "cpu_write", "dpu_reg_read"):
        chunks.append(extract_c_function(reg_ops_txt, fn) + "\n\n")
    for fn in ("dsi_tmg_hw_parse_hw_blk", "dsi_tmg_hw_parse"):
        chunks.append(extract_c_function(tmg_hw_txt, fn) + "\n\n")

    tmg_destroy = extract_c_function(tmg_txt, "dsi_tmg_destroy")
    tmg_destroy = re.sub(r"^inline\s+void\s+dsi_tmg_destroy", "static void dsi_tmg_destroy", tmg_destroy)
    chunks.append(tmg_destroy + "\n\n")

    chunks.append(extract_c_function(ctrl_hw_txt, "dsi_ctrl_hw_blk_parse_sub") + "\n\n")
    unmap_fn = extract_c_function(ctrl_hw_txt, "dsi_ctrl_hw_blk_unmap", required=False)
    if unmap_fn:
        chunks.append("#define HAVE_DSI_CTRL_HW_BLK_UNMAP 1\n")
        chunks.append(unmap_fn + "\n\n")
    for fn in ("dsi_ctrl_hw_blk_parse", "dsi_ctrl_hw_parse"):
        chunks.append(extract_c_function(ctrl_hw_txt, fn) + "\n\n")

    for fn in ("dsi_ctrl_obj_init", "dsi_ctrl_obj_deinit"):
        chunks.append(extract_c_function(ctrl_txt, fn) + "\n\n")

    post_init_fn = extract_c_function(display_txt, "dsi_display_post_init")
    if "struct dpu_iomem" in post_init_fn:
        chunks.append("#define HAVE_DPU_IOMEM_POST_INIT 1\n")
    chunks.append(post_init_fn + "\n\n")

    dst_inc.write_text("\n".join(chunks), encoding="utf-8")
    return has_helper


def git_show(repo: Path, ref: str, rel: Path) -> str:
    return subprocess.check_output(
        ["git", "-C", str(repo), "show", f"{ref}:{rel.as_posix()}"],
        text=True,
    )


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 3-mode host C regression tests for DSI DPU-relative block offset parsing.")
    ap.add_argument("--unpatched-git-ref", default="", help="Optional git ref for negative mutation check (e.g. HEAD~1)")
    ap.add_argument("--tmp-dir", default="", help="NVMe scratch parent directory")
    ap.add_argument("--json-out", default="", help="Optional JSON report output path")
    args = ap.parse_args()

    tmp_parent = _resolve_tmp_parent(args.tmp_dir)
    stage = Path(tempfile.mkdtemp(prefix="dsi_dpu_offset_ut_", dir=str(tmp_parent)))
    try:
        patched_inc_dir = stage / "patched_inc"
        patched_inc_dir.mkdir(parents=True)
        has_helper = build_extracted_inc(
            (REPO_ROOT / DSI_COMMON_REL).read_text(encoding="utf-8"),
            (REPO_ROOT / DSI_TMG_HW_REL).read_text(encoding="utf-8"),
            (REPO_ROOT / DSI_TMG_REL).read_text(encoding="utf-8"),
            (REPO_ROOT / DSI_CTRL_HW_REL).read_text(encoding="utf-8"),
            (REPO_ROOT / DSI_CTRL_REL).read_text(encoding="utf-8"),
            (REPO_ROOT / DSI_DISPLAY_REL).read_text(encoding="utf-8"),
            (REPO_ROOT / DPU_REG_OPS_REL).read_text(encoding="utf-8"),
            patched_inc_dir / "dsi_dpu_blk_offset_extracted.inc",
        )
        assert has_helper, "Expected dsi_resolve_dpu_blk_offset() helper in patched dsi_common.h"

        src_c = TESTS_DIR / "test_dsi_dpu_relative_blk_offset.c"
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
            bin_path = stage / f"test_dsi_dpu_offset_{name}"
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
                git_show(REPO_ROOT, args.unpatched_git_ref, DSI_COMMON_REL),
                git_show(REPO_ROOT, args.unpatched_git_ref, DSI_TMG_HW_REL),
                git_show(REPO_ROOT, args.unpatched_git_ref, DSI_TMG_REL),
                git_show(REPO_ROOT, args.unpatched_git_ref, DSI_CTRL_HW_REL),
                git_show(REPO_ROOT, args.unpatched_git_ref, DSI_CTRL_REL),
                git_show(REPO_ROOT, args.unpatched_git_ref, DSI_DISPLAY_REL),
                git_show(REPO_ROOT, args.unpatched_git_ref, DPU_REG_OPS_REL),
                unpatched_inc_dir / "dsi_dpu_blk_offset_extracted.inc",
            )
            neg_bin = stage / "test_dsi_dpu_offset_negative_unpatched"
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
                raise SystemExit("FALSE-GREEN DETECTED: unpatched DSI parser unexpectedly passed regression test!")
            if neg_run.returncode != 1:
                raise SystemExit(
                    f"UNEXPECTED NEGATIVE MUTATION EXIT: expected rc=1 (assertion failure), got rc={neg_run.returncode}\n"
                    f"stderr:\n{neg_run.stderr}"
                )
            expected_markers = (
                "TESTS_FAILED ",
                "tmg0.hw_blk.blk_offset == 0x19051200 (expected 0x51200)",
                "tmg1.hw_blk.blk_offset == 0x19054200 (expected 0x54200)",
                "ctrl0.dctrl_blk.blk_offset == 0x19052400 (expected 0x52400)",
                "ctrl0.dsctrl_blk.blk_offset == 0x19051400 (expected 0x51400)",
                "dsi_display_post_init(",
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
            for ln in stderr_lines[:8]:
                print("  " + ln)
            neg_result = {
                "executed": True,
                "status": "PASS",
                "unpatched_ref": args.unpatched_git_ref,
                "expected_failure_observed": True,
                "returncode": neg_run.returncode,
                "matched_expected_markers": list(expected_markers),
                "failure_lines_count": len(stderr_lines),
                "first_failures": stderr_lines[:8],
            }
        else:
            print("=== NEGATIVE_MUTATION: SKIP (no --unpatched-git-ref provided) ===")

        report = {
            "passed": True,
            "modes": mode_results,
            "negative_mutation": neg_result,
        }
        if args.json_out:
            jp = Path(args.json_out)
            jp.parent.mkdir(parents=True, exist_ok=True)
            jp.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

        if neg_result["executed"]:
            print("ALL_3_MODES_AND_NEGATIVE_MUTATION_PASS dsi_dpu_relative_blk_offset")
        else:
            print("ALL_3_MODES_PASS_NEGATIVE_MUTATION_SKIP dsi_dpu_relative_blk_offset")
        return 0
    finally:
        shutil.rmtree(stage, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
