#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0-only
"""Run 4-mode real-source host C unit tests for patch 0051 (media-dvfs.ko)."""
from __future__ import annotations

import argparse
import json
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
PATCH_0051 = (
    REPO_ROOT
    / "kernel-patches/step-ka2/0051-clk-dvfs-media-propagate-devm-clk-get-error-and-bounds.patch"
)

SHIM_HEADERS = [
    "linux/bitops.h",
    "linux/clk-provider.h",
    "linux/clk.h",
    "linux/debugfs.h",
    "linux/delay.h",
    "linux/device.h",
    "linux/err.h",
    "linux/hwspinlock.h",
    "linux/interrupt.h",
    "linux/io.h",
    "linux/kernel.h",
    "linux/module.h",
    "linux/of.h",
    "linux/of_address.h",
    "linux/of_device.h",
    "linux/of_irq.h",
    "linux/platform_device.h",
    "linux/seq_file.h",
    "linux/slab.h",
    "linux/spinlock.h",
    "linux/types.h",
    "linux/irqreturn.h",
]


def _resolve_scratch_parent() -> Path:
    for env_key in ("MEDIA_DVFS_TEST_TMP", "TMPDIR"):
        raw = os.environ.get(env_key, "").strip()
        if raw:
            cand = Path(raw).expanduser().resolve()
            s = cand.as_posix()
            if s not in ("/tmp", "/dev/shm") and not s.startswith(("/tmp/", "/dev/shm/")):
                cand.mkdir(parents=True, exist_ok=True)
                return cand
    fallback = Path.home().resolve() / ".cache/uniohos-tmp"
    fallback.mkdir(parents=True, exist_ok=True)
    return fallback


def _git_env() -> dict[str, str]:
    env = os.environ.copy()
    for k in (
        "GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE",
        "GIT_OBJECT_DIRECTORY", "GIT_ALTERNATE_OBJECT_DIRECTORIES",
    ):
        env.pop(k, None)
    env.update({
        "LC_ALL": "C",
        "LANG": "C",
        "GIT_CONFIG_NOSYSTEM": "1",
        "GIT_CONFIG_GLOBAL": "/dev/null",
        "GIT_TERMINAL_PROMPT": "0",
    })
    return env


def prepare_patched_clk_tree(stage: Path) -> tuple[Path, Path, Path]:
    if not PATCH_0051.is_file():
        raise FileNotFoundError(f"Missing patch 0051: {PATCH_0051}")
    clk_src = REPO_ROOT / "xring-modules/drivers/clk"
    if not clk_src.is_dir():
        raise FileNotFoundError(f"Missing clk source tree: {clk_src}")

    repo = stage / "repo"
    shutil.copytree(clk_src, repo / "xring-modules/drivers/clk", symlinks=True)
    genv = _git_env()
    subprocess.run(["git", "-C", str(repo), "init", "-q"], env=genv, check=True, capture_output=True)
    # Verify patch 0051 reverses cleanly from repo source and reapplies cleanly without whitespace issues
    subprocess.run(
        ["git", "-C", str(repo), "apply", "-R", "--whitespace=error", str(PATCH_0051)],
        env=genv, check=True, capture_output=True, text=True,
    )
    subprocess.run(
        ["git", "-C", str(repo), "apply", "--whitespace=error", str(PATCH_0051)],
        env=genv, check=True, capture_output=True, text=True,
    )
    subprocess.run(
        ["git", "-C", str(repo), "apply", "-R", "--check", "--whitespace=error", str(PATCH_0051)],
        env=genv, check=True, capture_output=True, text=True,
    )

    mock_inc = stage / "mock_inc"
    for rel in SHIM_HEADERS:
        p = mock_inc / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text('#include "media_dvfs_host_shim.h"\n', encoding="utf-8")

    (mock_inc / "dt-bindings/xring").mkdir(parents=True)
    (mock_inc / "dt-bindings/xring/xr-clk-vote.h").symlink_to(
        REPO_ROOT / "xring-modules/include/dt-bindings/xring/xr-clk-vote.h"
    )
    (mock_inc / "dt-bindings/xring/xr-clock-base.h").symlink_to(
        REPO_ROOT / "xring-modules/include/dt-bindings/xring/xr-clock-base.h"
    )
    (mock_inc / "dt-bindings/xring/platform-specific").symlink_to(REPO_ROOT / "platform/O1")
    (mock_inc / "soc/xring").mkdir(parents=True)
    (mock_inc / "soc/xring/xr-clk-provider.h").symlink_to(
        REPO_ROOT / "xring-modules/include/soc/xring/xr-clk-provider.h"
    )

    return repo / "xring-modules/drivers/clk", repo / "xring-modules/drivers/clk/dvfs", mock_inc


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Run 4-mode real-source host C unit tests for patch 0051.")
    ap.add_argument("--log-out", type=Path, default=None, help="Optional output log path")
    ap.add_argument("--json-out", type=Path, default=None, help="Optional output JSON report path")
    return ap.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    scratch_parent = _resolve_scratch_parent()

    clang_bin = (
        os.environ.get("CLANG")
        or shutil.which("clang")
        or str(Path.home() / "uniohos-toolchains/llvm/bin/clang")
    )
    gcc_bin = os.environ.get("GCC") or shutil.which("gcc")
    if not clang_bin or not Path(clang_bin).is_file():
        raise RuntimeError(f"clang missing on host: {clang_bin}")
    if not gcc_bin or not Path(gcc_bin).is_file():
        raise RuntimeError("gcc missing on host")

    with tempfile.TemporaryDirectory(prefix="media_dvfs_4mode_", dir=str(scratch_parent)) as td:
        stage = Path(td)
        clk_dir, dvfs_dir, mock_inc = prepare_patched_clk_tree(stage)
        bin_dir = stage / "bins"
        bin_dir.mkdir(parents=True, exist_ok=True)

        common_flags = [
            "-std=gnu11",
            "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-function", "-Wno-unused-parameter",
            "-Wno-sign-compare",
            f"-I{TESTS_DIR}",
            f"-I{mock_inc}",
            f"-I{clk_dir.parent}",
            f"-I{clk_dir}",
            f"-I{dvfs_dir}",
        ]
        clang_extra = [
            "-Wno-int-to-void-pointer-cast",
            "-Wno-tautological-constant-out-of-range-compare",
            "-Wno-void-pointer-to-enum-cast",
        ]
        modes = [
            ("normal_clang", clang_bin, ["-O2", *clang_extra], {}),
            (
                "asan_ubsan_lsan_clang",
                clang_bin,
                ["-O1", "-g", "-fsanitize=address,undefined,leak", "-fno-omit-frame-pointer", *clang_extra],
                {"ASAN_OPTIONS": "detect_leaks=1:abort_on_error=1", "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1"},
            ),
            ("fortify3_clang", clang_bin, ["-O2", "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=3", *clang_extra], {}),
            ("fortify3_gcc", gcc_bin, ["-O2", "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=3", "-Wno-int-conversion", "-Wno-pointer-to-int-cast", "-Wno-type-limits"], {}),
        ]

        results = []
        log_lines = []
        for name, cc, extra, run_env in modes:
            out_bin = bin_dir / f"test_media_dvfs_{name}"
            cmd = [cc, *common_flags, *extra, str(TESTS_DIR / "test_media_dvfs_probe_defer.c"), "-o", str(out_bin)]
            c_res = subprocess.run(cmd, capture_output=True, text=True)
            if c_res.returncode != 0:
                raise RuntimeError(f"Compile failed for {name}:\n{c_res.stdout}\n{c_res.stderr}")
            env = dict(os.environ)
            env.update(run_env)
            r_res = subprocess.run([str(out_bin)], env=env, capture_output=True, text=True)
            if r_res.returncode != 0:
                raise RuntimeError(f"Run failed for {name} (rc={r_res.returncode}):\n{r_res.stdout}\n{r_res.stderr}")
            out_line = r_res.stdout.strip()
            assert "MEDIA_DVFS_0051_HOST_TESTS_PASS" in out_line, out_line
            results.append({"mode": name, "compiler": Path(cc).name, "flags": extra, "rc": 0, "output": out_line})
            log_lines.append(f"[PASS] {name:24s} ({Path(cc).name}): {out_line}")
            print(log_lines[-1], flush=True)

        if args.log_out is not None:
            args.log_out.parent.mkdir(parents=True, exist_ok=True)
            args.log_out.write_text("\n".join(log_lines) + "\n", encoding="utf-8")
        if args.json_out is not None:
            args.json_out.parent.mkdir(parents=True, exist_ok=True)
            args.json_out.write_text(
                json.dumps({"passed": True, "modes_run": len(results), "results": results}, indent=2) + "\n",
                encoding="utf-8",
            )
        print(f"MEDIA_DVFS_4MODE_TESTS_ALL_PASS={len(results)}/{len(results)}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
