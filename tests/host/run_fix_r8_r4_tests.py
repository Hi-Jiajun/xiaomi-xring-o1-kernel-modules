#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Host unit tests (normal + ASan+UBSan+LSan) and negative mutation checks for R8-r4 0023/0024."""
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

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"


def extract_c_function(src: str, signature_prefix: str) -> str:
    idx = src.find(signature_prefix)
    if idx < 0:
        raise ValueError(f"Function signature not found: {signature_prefix!r}")
    brace_start = src.find("{", idx)
    if brace_start < 0:
        raise ValueError(f"Opening brace not found for: {signature_prefix!r}")
    depth = 0
    in_str = False
    in_chr = False
    in_line_cmt = False
    in_blk_cmt = False
    i = brace_start
    n = len(src)
    while i < n:
        ch = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if in_line_cmt:
            if ch == "\n":
                in_line_cmt = False
        elif in_blk_cmt:
            if ch == "*" and nxt == "/":
                in_blk_cmt = False
                i += 1
        elif in_str:
            if ch == "\\":
                i += 1
            elif ch == '"':
                in_str = False
        elif in_chr:
            if ch == "\\":
                i += 1
            elif ch == "'":
                in_chr = False
        else:
            if ch == "/" and nxt == "/":
                in_line_cmt = True
                i += 1
            elif ch == "/" and nxt == "*":
                in_blk_cmt = True
                i += 1
            elif ch == '"':
                in_str = True
            elif ch == "'":
                in_chr = True
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return src[idx : i + 1] + "\n"
        i += 1
    raise ValueError(f"Unbalanced braces for: {signature_prefix!r}")


def compile_and_run(
    cc: str,
    c_file: Path,
    inc_dir: Path,
    exe: Path,
    extra_flags: list[str],
) -> tuple[int, str]:
    cmd = [
        cc, "-std=gnu11", "-O2", "-g", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-sign-compare",
        f"-I{inc_dir}",
        *extra_flags,
        str(c_file), "-o", str(exe),
    ]
    c_res = subprocess.run(cmd, capture_output=True, text=True)
    if c_res.returncode != 0:
        raise RuntimeError(f"Compile failed ({exe.name}):\n{c_res.stdout}\n{c_res.stderr}")
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=1:halt_on_error=1:abort_on_error=1"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1:abort_on_error=1"
    r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
    return r.returncode, (r.stdout + r.stderr).strip()


def run_suite(
    label: str,
    cc: str,
    c_file: Path,
    inc_name: str,
    inc_body: str,
    stage: Path,
    expect_pass: bool,
    extra_defs: list[str] | None = None,
) -> dict[str, Any]:
    stage.mkdir(parents=True, exist_ok=True)
    (stage / inc_name).write_text(inc_body, encoding="utf-8")
    defs = extra_defs or []
    modes = [
        ("normal", [*defs]),
        ("asan_ubsan_lsan", ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer", *defs]),
    ]
    mode_res = {}
    ok = True
    for mname, mflags in modes:
        t0 = time.monotonic()
        rc, out = compile_and_run(cc, c_file, stage, stage / f"{label}_{mname}", mflags)
        dt = round(time.monotonic() - t0, 3)
        passed = (rc == 0) if expect_pass else (rc == 42)
        if not passed:
            ok = False
        mode_res[mname] = {"rc": rc, "expected_rc": 0 if expect_pass else 42, "passed": passed, "elapsed_sec": dt, "output": out}
    return {"label": label, "expect_pass": expect_pass, "passed": ok, "modes": mode_res}


def main() -> int:
    ap = argparse.ArgumentParser(description="Run R8-r4 0023/0024 host unit tests")
    ap.add_argument("--repo", required=True)
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--cc", default="clang")
    ap.add_argument("--baseline-commit", default="f86eb4d4dc26604df5b0f7a9e6fc17444d3b685f")
    ap.add_argument("--json-out", default="")
    args = ap.parse_args()

    repo = Path(args.repo).resolve()
    wdir = Path(args.work_dir).resolve()
    if wdir.exists():
        shutil.rmtree(wdir)
    wdir.mkdir(parents=True)

    pcie_xring_rel = "xring-modules/drivers/pci/pcie-xring.c"
    gen4m_pcie_rel = "xring-modules/drivers/connectivity/wlan/core/gen4m/os/linux/hif/pcie/pcie.c"

    cur_px = (repo / pcie_xring_rel).read_text(encoding="utf-8")
    cur_gp = (repo / gen4m_pcie_rel).read_text(encoding="utf-8")

    # Static source checks
    assert "#include <linux/irqdesc.h>" in cur_px, "Missing #include <linux/irqdesc.h> in pcie-xring.c"
    assert "generic_handle_domain_irq(" not in cur_px, "Legacy generic_handle_domain_irq still in pcie-xring.c"
    assert cur_px.count("generic_handle_demux_domain_irq(") == 1, "Expected 1 generic_handle_demux_domain_irq in pcie-xring.c"
    assert re.search(r"generic_handle_demux_domain_irq\(", cur_gp) is None

    cur_px_inc = (
        extract_c_function(cur_px, "static irqreturn_t xring_pcie_sys_irq_handler(")
        + "\n"
        + extract_c_function(cur_px, "static irqreturn_t xring_handle_msi_irq(")
    )
    cur_gp_inc = (
        extract_c_function(cur_gp, "irqreturn_t pcie_fw_log_top_handler(")
        + "\n"
        + extract_c_function(cur_gp, "irqreturn_t pcie_fw_log_thread_handler(")
    )
    assert re.search(r"\bDBGLOG\s*\(", cur_gp_inc) is None, "Unratelimited DBGLOG left in pcie_fw_log handlers"
    assert cur_gp_inc.count("DBGLOG_LIMITED(") == 3, "Expected 3 DBGLOG_LIMITED calls in pcie_fw_log_thread_handler"
    assert "mtk_pci_msi_disable_irq" not in cur_gp_inc, "Must not call MMIO mtk_pci_msi_disable_irq in halt path"

    c_px = repo / "tests/host/test_fix_r8_r4_pcie_xring.c"
    c_gp = repo / "tests/host/test_fix_r8_r4_mt6639_fwlog.c"

    runs = [
        run_suite("pos_pcie_xring", args.cc, c_px, "extracted_pcie_xring_funcs.inc", cur_px_inc, wdir / "pos_px", True),
        run_suite("pos_mt6639_fwlog", args.cc, c_gp, "extracted_mt6639_fwlog_funcs.inc", cur_gp_inc, wdir / "pos_gp", True),
    ]

    if args.baseline_commit:
        base_px = subprocess.check_output(["git", "-C", str(repo), "show", f"{args.baseline_commit}:{pcie_xring_rel}"], text=True)
        base_gp = subprocess.check_output(["git", "-C", str(repo), "show", f"{args.baseline_commit}:{gen4m_pcie_rel}"], text=True)
        base_px_inc = (
            extract_c_function(base_px, "static irqreturn_t xring_pcie_sys_irq_handler(")
            + "\n"
            + extract_c_function(base_px, "static irqreturn_t xring_handle_msi_irq(")
        )
        base_gp_inc = (
            extract_c_function(base_gp, "irqreturn_t pcie_fw_log_top_handler(")
            + "\n"
            + extract_c_function(base_gp, "irqreturn_t pcie_fw_log_thread_handler(")
        )
        runs.append(run_suite("neg_pcie_xring_base", args.cc, c_px, "extracted_pcie_xring_funcs.inc", base_px_inc, wdir / "neg_px", False))
        runs.append(run_suite("neg_mt6639_fwlog_base", args.cc, c_gp, "extracted_mt6639_fwlog_funcs.inc", base_gp_inc, wdir / "neg_gp", False, extra_defs=["-DTEST_SKIP_NULL_GLUE"]))

    cc_ver = subprocess.check_output([args.cc, "--version"], text=True).splitlines()[0]
    overall = all(r["passed"] for r in runs)
    summary = {
        "schema_version": "dijun-r8-r4-host-tests/v1",
        "status": "PASS" if overall else "FAIL",
        "cc": cc_ver,
        "static_checks": {
            "pcie_xring_has_irqdesc_include": True,
            "pcie_xring_legacy_domain_irq_count": 0,
            "pcie_xring_demux_domain_irq_count": 1,
        },
        "runs": runs,
    }
    for r in runs:
        for mn, mv in r["modes"].items():
            tag = "PASS" if mv["passed"] else "FAIL"
            print(f"[{tag}] {r['label']} ({mn}): rc={mv['rc']}/{mv['expected_rc']} {mv['output']}")
    print(f"=== R8-r4 HOST TESTS: {summary['status']} ===")
    if args.json_out:
        out_p = Path(args.json_out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0 if overall else 1


if __name__ == "__main__":
    raise SystemExit(main())
