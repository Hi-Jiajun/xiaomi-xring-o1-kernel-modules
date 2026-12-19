#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0-only
"""Build and run real-source host C regression tests for perf_actuator.c FBT registry."""
from __future__ import annotations

import argparse
import os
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

STUB_HEADERS = (
    "linux/module.h",
    "linux/device.h",
    "linux/miscdevice.h",
    "linux/fs.h",
    "linux/spinlock.h",
    "linux/uaccess.h",
    "linux/types.h",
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
            raise SystemExit(f"Refusing to use RAM disk for test scratch dir: {ps}")
        p.mkdir(parents=True, exist_ok=True)
        return p
    fallback = Path.home().resolve() / ".cache/paeonia-tmp"
    fallback.mkdir(parents=True, exist_ok=True)
    return fallback


def main() -> int:
    ap = argparse.ArgumentParser(description="Run perf_actuator FBT host regression tests.")
    ap.add_argument("--tmp-dir", default="", help="NVMe parent scratch directory.")
    args = ap.parse_args()

    tmp_parent = _resolve_tmp_parent(args.tmp_dir)
    stage = Path(tempfile.mkdtemp(prefix="perf_actuator_fbt_", dir=str(tmp_parent)))
    try:
        shim_inc = stage / "shim_inc"
        for rel in STUB_HEADERS:
            hp = shim_inc / rel
            hp.parent.mkdir(parents=True, exist_ok=True)
            hp.write_text("/* host test shim */\n", encoding="utf-8")

        src_c = TESTS_DIR / "test_perf_actuator_fbt.c"
        perf_dir = REPO_ROOT / "xring-modules/drivers/perf/perf_actuator"
        xring_inc = REPO_ROOT / "xring-modules/include"

        common_inc = [f"-I{shim_inc}", f"-I{perf_dir}", f"-I{xring_inc}"]
        modes = [
            ("clang_normal", ["clang", "-O2", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror"]),
            ("clang_asan_ubsan_lsan", [
                "clang", "-O1", "-g", "-fsanitize=address,undefined,leak",
                "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror",
            ]),
            ("gcc_fortify3", ["gcc", "-O2", "-D_FORTIFY_SOURCE=3", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror"]),
        ]

        for name, cc_cmd in modes:
            bin_path = stage / f"test_perf_actuator_fbt_{name}"
            cmd = [*cc_cmd, *common_inc, str(src_c), "-o", str(bin_path)]
            subprocess.run(cmd, check=True)
            res = subprocess.run([str(bin_path)], capture_output=True, text=True, check=True)
            print(f"=== MODE {name} ===")
            print(res.stdout.rstrip())
            if res.stderr.strip():
                print(res.stderr.rstrip())

        print("ALL_3_MODES_PASS perf_actuator_fbt")
        return 0
    finally:
        shutil.rmtree(stage, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
