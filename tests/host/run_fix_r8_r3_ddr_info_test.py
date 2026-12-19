#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run host normal + ASan/UBSan unit tests for ddr_info.c."""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

MOCK_HEADERS = (
    "linux/module.h",
    "linux/init.h",
    "linux/platform_device.h",
    "linux/of.h",
    "linux/of_address.h",
    "linux/kobject.h",
    "linux/slab.h",
    "linux/units.h",
    "linux/sysfs.h",
)


def main() -> int:
    ap = argparse.ArgumentParser(description="Compile and run ddr_info host tests (normal + ASan/UBSan)")
    ap.add_argument("--repo", required=True)
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--cc", default="clang")
    ap.add_argument("--json-out", default="")
    args = ap.parse_args()

    repo = Path(args.repo).resolve()
    work = Path(args.work_dir).resolve()
    if work.exists():
        shutil.rmtree(work)
    inc = work / "mock_inc"
    for rel in MOCK_HEADERS:
        hp = inc / rel
        hp.parent.mkdir(parents=True, exist_ok=True)
        hp.write_text("#ifndef MOCK_LINUX_HEADERS_DEFINED\n#error include via test\n#endif\n", encoding="utf-8")

    src = repo / "tests/host/test_fix_r8_r3_ddr_info.c"
    modes = [
        ("normal", ["-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"]),
        (
            "asan_ubsan",
            [
                "-O1", "-g", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
                "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
            ],
        ),
    ]
    results = []
    all_ok = True
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1:halt_on_error=1"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"

    for name, flags in modes:
        bin_p = work / f"test_ddr_info_{name}"
        cmd = [args.cc, *flags, f"-I{inc}", str(src), "-o", str(bin_p)]
        cr = subprocess.run(cmd, capture_output=True, text=True)
        if cr.returncode != 0:
            all_ok = False
            results.append({"mode": name, "compiled": False, "rc": cr.returncode, "stderr": cr.stderr})
            print(f"[FAIL] {name} compile rc={cr.returncode}:\n{cr.stderr}")
            continue
        rr = subprocess.run([str(bin_p)], env=env, capture_output=True, text=True)
        ok = rr.returncode == 0
        if not ok:
            all_ok = False
        results.append({
            "mode": name,
            "compiled": True,
            "passed": ok,
            "rc": rr.returncode,
            "stdout": rr.stdout.strip(),
            "stderr": rr.stderr.strip(),
        })
        print(f"[{'PASS' if ok else 'FAIL'}] {name}: {rr.stdout.strip()}")
        if rr.stderr.strip():
            print(rr.stderr.strip())

    rep = {"passed": all_ok, "modes": results}
    if args.json_out:
        op = Path(args.json_out)
        op.parent.mkdir(parents=True, exist_ok=True)
        op.write_text(json.dumps(rep, indent=2) + "\n", encoding="utf-8")
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
