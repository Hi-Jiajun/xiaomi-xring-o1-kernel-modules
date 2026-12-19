#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0-only
"""Standalone offline non-stub disassembly, modinfo depends, and .rodata gate
for Linux 6.18.67-4k XRING O1 kernel modules.

Reuses build_all_61867_kmi6.check_non_stub_disasm_and_parity() so build-time
and cold-unpacked partition verification enforce the exact same contract.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
import sys
from pathlib import Path

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
os.environ["LC_ALL"] = "C"
os.environ["LANG"] = "C"
os.environ["TZ"] = "UTC"


def _load_builder():
    builder_path = Path(__file__).resolve().parent / "build_all_61867_kmi6.py"
    spec = importlib.util.spec_from_file_location("build_all_61867_kmi6", str(builder_path))
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Verify non-stub disassembly, depends, and zero .rodata fail-closed stubs on 6.18.67 .ko directory."
    )
    ap.add_argument("--ko-dir", required=True, help="Directory containing .ko files to audit")
    ap.add_argument("--clang-bin", required=True, help="Directory containing llvm-objdump and llvm-nm")
    ap.add_argument(
        "--allow-partial",
        action="store_true",
        help="Validate only target modules present in --ko-dir (e.g. single partition subset)",
    )
    ap.add_argument("--json", default="", help="Optional output path for JSON audit report")
    args = ap.parse_args()

    builder = _load_builder()
    report = builder.check_non_stub_disasm_and_parity(
        Path(args.ko_dir).resolve(),
        Path(args.clang_bin).resolve(),
        require_all_targets=not args.allow_partial,
    )
    if args.json:
        out_p = Path(args.json)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    status = "PASS" if report["passed"] else "FAIL"
    print(
        f"[NON-STUB {status}] scanned={report['scanned_ko_count']} "
        f"stub_hits={report['stub_marker_hits_count']} "
        f"dep_checks={len(report['dep_checks'])} "
        f"xrsp_callers={len(report['xrsp_caller_checks'])} "
        f"errors={len(report['errors'])}",
        flush=True,
    )
    for err in report["errors"]:
        print(f"  ERROR: {err}", file=sys.stderr)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
