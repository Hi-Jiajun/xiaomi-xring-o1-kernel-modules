#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode host C regression runner + negative mutation check for
dsi_panel_supply_seq_parse() GPIO suffix resolution in dsi_panel.c.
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
DSI_PANEL_REL = Path("xring-modules/drivers/display/dpu/dsi/dsi_panel.c")

REQUIRED_FUNCTIONS = (
    "dsi_panel_power_state_parse",
    "dsi_panel_supply_seq_parse",
    "dsi_panel_supply_state_parse",
    "dsi_panel_power_supply_parse",
)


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


def extract_c_function(src: str, fn_name: str) -> str:
    pat = re.compile(
        rf"^static\s+(?:noinline\s+)?int\s+{re.escape(fn_name)}\s*\(",
        re.MULTILINE,
    )
    m = pat.search(src)
    if not m:
        raise RuntimeError(f"Function {fn_name} not found in dsi_panel.c")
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


def build_extracted_inc(dsi_panel_text: str, dst_inc: Path) -> None:
    chunks: list[str] = ["/* Auto-extracted verbatim from dsi_panel.c */\n"]
    for m in re.finditer(r"^#define\s+DSI_PANEL_GPIO_PROP_MAX\s+\d+.*$", dsi_panel_text, re.MULTILINE):
        chunks.append(m.group(0) + "\n")
    for fn in REQUIRED_FUNCTIONS:
        chunks.append(extract_c_function(dsi_panel_text, fn) + "\n\n")
    dst_inc.write_text("\n".join(chunks), encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 3-mode host C regression tests for dsi_panel_supply_seq_parse().")
    ap.add_argument("--dsi-panel", default="", help="Path to patched dsi_panel.c (default: repo working copy)")
    ap.add_argument("--unpatched-git-ref", default="", help="Optional git ref for negative mutation check (e.g. HEAD~1)")
    ap.add_argument("--tmp-dir", default="", help="NVMe scratch parent directory")
    ap.add_argument("--json-out", default="", help="Optional sanitized JSON report output path")
    args = ap.parse_args()

    dsi_panel_path = Path(args.dsi_panel).resolve() if args.dsi_panel else (REPO_ROOT / DSI_PANEL_REL).resolve()
    if not dsi_panel_path.is_file():
        raise SystemExit(f"Missing dsi_panel.c: {dsi_panel_path}")

    tmp_parent = _resolve_tmp_parent(args.tmp_dir)
    stage = Path(tempfile.mkdtemp(prefix="dsi_panel_gpio_ut_", dir=str(tmp_parent)))
    try:
        patched_inc_dir = stage / "patched_inc"
        patched_inc_dir.mkdir(parents=True)
        build_extracted_inc(dsi_panel_path.read_text(encoding="utf-8"), patched_inc_dir / "dsi_panel_supply_extracted.inc")

        src_c = TESTS_DIR / "test_dsi_panel_supply_gpio_suffix.c"
        pmap = [
            f"-ffile-prefix-map={Path.home().resolve()}=/host",
            f"-ffile-prefix-map={REPO_ROOT}=/src",
            f"-ffile-prefix-map={stage}=/stage",
        ]
        modes = [
            (
                "clang_normal",
                ["clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", *pmap],
            ),
            (
                "clang_asan_ubsan_lsan",
                [
                    "clang", "-std=gnu11", "-O1", "-g",
                    "-fsanitize=address,undefined,leak",
                    "-fno-sanitize-recover=all",
                    "-fno-omit-frame-pointer",
                    "-Wall", "-Wextra", "-Werror", *pmap,
                ],
            ),
            (
                "gcc_fortify3_boundary",
                [
                    "gcc", "-std=gnu11", "-O2",
                    "-D_FORTIFY_SOURCE=3", "-fstack-protector-strong",
                    "-Wall", "-Wextra", "-Werror", *pmap,
                ],
            ),
        ]

        mode_results: dict[str, dict[str, object]] = {}
        for name, cc_cmd in modes:
            bin_path = stage / f"test_dsi_panel_{name}"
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

        neg_result: dict[str, object] = {"executed": False}
        if args.unpatched_git_ref:
            unpatched_txt = subprocess.check_output(
                ["git", "-C", str(REPO_ROOT), "show", f"{args.unpatched_git_ref}:{DSI_PANEL_REL.as_posix()}"],
                text=True,
            )
            unpatched_inc_dir = stage / "unpatched_inc"
            unpatched_inc_dir.mkdir(parents=True)
            build_extracted_inc(unpatched_txt, unpatched_inc_dir / "dsi_panel_supply_extracted.inc")
            neg_bin = stage / "test_dsi_panel_negative_unpatched"
            subprocess.run(
                ["clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", *pmap, f"-I{unpatched_inc_dir}", str(src_c), "-o", str(neg_bin)],
                check=True,
            )
            neg_run = subprocess.run([str(neg_bin)], capture_output=True, text=True)
            if neg_run.returncode == 0:
                raise SystemExit("FALSE-GREEN DETECTED: unpatched dsi_panel.c unexpectedly passed regression test!")
            print("=== NEGATIVE_MUTATION (unpatched baseline) ===")
            print(f"Expected failure observed rc={neg_run.returncode}: {neg_run.stderr.strip()}")
            neg_result = {
                "executed": True,
                "unpatched_ref": args.unpatched_git_ref,
                "expected_failure_observed": True,
                "returncode": neg_run.returncode,
                "stderr_first_line": neg_run.stderr.strip().splitlines()[0] if neg_run.stderr.strip() else "",
            }

        report = {
            "passed": True,
            "modes": mode_results,
            "negative_mutation": neg_result,
        }
        if args.json_out:
            jp = Path(args.json_out)
            jp.parent.mkdir(parents=True, exist_ok=True)
            jp.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

        print("ALL_3_MODES_AND_NEGATIVE_MUTATION_PASS dsi_panel_supply_gpio_suffix")
        return 0
    finally:
        shutil.rmtree(stage, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
