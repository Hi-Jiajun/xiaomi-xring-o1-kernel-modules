#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode host test + mutation runner for P0-8 DP link status (Linux 6.18)."""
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
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-pthread"]),
    ("clang_asan_ubsan_lsan", ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-pthread"]),
    ("clang_tsan", ["-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-pthread"]),
]

KVER_TARGETS: list[tuple[str, str]] = [
    ("6.18.67", "-DLINUX_VERSION_CODE=KERNEL_VERSION(6,18,67)"),
    ("6.6.0", "-DLINUX_VERSION_CODE=KERNEL_VERSION(6,6,0)"),
]

DP_LINK_REL = "xring-modules/drivers/display/dpu/dp/dp_link.c"
DP_CTRL_REL = "xring-modules/drivers/display/dpu/dp/dp_ctrl.c"


def extract_function(src: str, name: str) -> str:
    pat = re.compile(rf"^[a-zA-Z_][^\n;]*\b{re.escape(name)}\s*\(", re.M)
    for m in pat.finditer(src):
        pos = m.start()
        paren = 0
        i = m.end() - 1
        while i < len(src):
            if src[i] == "(":
                paren += 1
            elif src[i] == ")":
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


def prepare(dp_link_src: str, dp_ctrl_src: str, inc: Path) -> None:
    inc.mkdir(parents=True, exist_ok=True)
    fns = [
        "dp_link_update_link_status",
        "dp_link_check_link_status",
        "dp_link_get_adjusted_vswing_preemp",
        "dp_link_reduce_link_rate",
        "dp_link_reduce_lane_count",
        "dp_link_training_cr",
        "dp_link_training_eq",
    ]
    (inc / "dp_link_status.inc").write_text(
        "\n".join(extract_function(dp_link_src, fn) for fn in fns),
        encoding="utf-8",
    )
    (inc / "dp_ctrl_lt.inc").write_text(
        extract_function(dp_ctrl_src, "dp_ctrl_start_link_training"),
        encoding="utf-8",
    )


def compile_and_run(clang: str, src: Path, inc: Path, bin_p: Path, flags: list[str], kver_flag: str) -> tuple[int, str, float]:
    t0 = time.monotonic()
    cp = subprocess.run(
        [clang, "-std=gnu11", kver_flag, *flags, f"-I{inc}", str(src), "-o", str(bin_p)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    if cp.returncode != 0:
        return 100 + cp.returncode, cp.stdout, time.monotonic() - t0
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1:halt_on_error=1"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    env["TSAN_OPTIONS"] = "halt_on_error=1:second_deadlock_stack=1"
    rp = subprocess.run([str(bin_p)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env, timeout=60)
    return rp.returncode, rp.stdout, time.monotonic() - t0


MUTATIONS: list[tuple[str, str, str, str]] = [
    ("M01_update_revert_lt_6", "6.18.67",
     "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)\n\tif (ret < 0) {\n\t\tDP_WARN(\"failed to read link status, ret %d\\n\", ret);\n\t\treturn ret;\n\t}",
     "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)\n\tif (ret < DP_LINK_STATUS_SIZE) {\n\t\tDP_WARN(\"failed to read link status, ret %d\\n\", ret);\n\t\treturn -EPROTO;\n\t}"),
    ("M02_check_revert_lt_6", "6.18.67",
     "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)\n\tif (ret < 0) {\n\t\tDP_WARN(\"failed to read link status, ret %d\\n\", ret);\n\t\treturn false;\n\t}",
     "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)\n\tif (ret < DP_LINK_STATUS_SIZE) {\n\t\tDP_WARN(\"failed to read link status, ret %d\\n\", ret);\n\t\treturn false;\n\t}"),
    ("M03_update_drop_warn_log", "6.18.67",
     "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)\n\tif (ret < 0) {\n\t\tDP_WARN(\"failed to read link status, ret %d\\n\", ret);\n\t\treturn ret;\n\t}",
     "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)\n\tif (ret < 0) {\n\t\tDP_DEBUG(\"failed to read link status\\n\");\n\t\treturn ret;\n\t}"),
    ("M04_update_swallow_errno", "6.18.67",
     "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)\n\tif (ret < 0) {\n\t\tDP_WARN(\"failed to read link status, ret %d\\n\", ret);\n\t\treturn ret;\n\t}",
     "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)\n\tif (ret < 0) {\n\t\tDP_WARN(\"failed to read link status, ret %d\\n\", ret);\n\t\treturn -EPROTO;\n\t}"),
    ("M05_eq_skip_cr_lost_break", "6.18.67",
     "if (!drm_dp_clock_recovery_ok(link->link_status, phy_status->lane_count))\n\t\t\tbreak;",
     "if (0 && !drm_dp_clock_recovery_ok(link->link_status, phy_status->lane_count))\n\t\t\tbreak;"),
    ("M06_cr_skip_rate_reduce", "6.18.67",
     "DP_WARN(\"CR failed: lanes=%d rate=%s retry=%u not_upd=%u st=%02x %02x %02x\\n\",\n\t\t\tphy_status->lane_count, to_link_rate_str(phy_status->link_rate),\n\t\t\tretry, not_updated, link->link_status[0],\n\t\t\tlink->link_status[1], link->link_status[2]);\n\n\tret = dp_link_reduce_link_rate(link);",
     "DP_WARN(\"CR failed: lanes=%d rate=%s retry=%u not_upd=%u st=%02x %02x %02x\\n\",\n\t\t\tphy_status->lane_count, to_link_rate_str(phy_status->link_rate),\n\t\t\tretry, not_updated, link->link_status[0],\n\t\t\tlink->link_status[1], link->link_status[2]);\n\n\tret = -EINVAL;"),
    ("M07_legacy_66_wrong_lt_0", "6.6.0",
     "if (ret < DP_LINK_STATUS_SIZE) {\n\t\tDP_WARN(\"failed to read link status, ret %d\\n\", ret);\n\t\treturn (ret < 0) ? ret : -EPROTO;\n\t}",
     "if (ret < 0) {\n\t\tDP_WARN(\"failed to read link status, ret %d\\n\", ret);\n\t\treturn ret;\n\t}"),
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
    if str(tmp).startswith(("/tmp/", "/dev/shm/")) or str(tmp) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to use /tmp or /dev/shm")
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)

    cpath = repo / "tests/host/test_dp_link_status_618.c"
    dp_link_src = (repo / DP_LINK_REL).read_text(encoding="utf-8")
    dp_ctrl_src = (repo / DP_CTRL_REL).read_text(encoding="utf-8")
    inc = tmp / "inc"
    prepare(dp_link_src, dp_ctrl_src, inc)

    runs: list[dict[str, Any]] = []
    ok = True
    for kname, kflag in KVER_TARGETS:
        for mname, flags in MODES:
            rc, out, dt = compile_and_run(
                args.clang, cpath, inc, tmp / f"dp_ls_{kname}_{mname}", flags, kflag
            )
            passed = (rc == 0)
            ok = ok and passed
            last = out.strip().splitlines()[-1] if out.strip() else ""
            print(f"[POS] {kname:7s} {mname:22s} -> {'PASS' if passed else 'FAIL'} (rc={rc}, {dt:.2f}s) {last}")
            if not passed:
                print(out)
            runs.append({"kver": kname, "mode": mname, "rc": rc, "elapsed_s": round(dt, 3), "pass": passed, "summary": first_line(last)})

    muts: list[dict[str, Any]] = []
    if args.mutation_check:
        kflag_map = dict(KVER_TARGETS)
        for mid, kname, old, new in MUTATIONS:
            cnt = dp_link_src.count(old)
            if cnt != 1:
                raise RuntimeError(f"Mutation {mid} matched {cnt} times")
            msrc = dp_link_src.replace(old, new, 1)
            minc = tmp / "mut" / mid
            prepare(msrc, dp_ctrl_src, minc)
            rc, out, dt = compile_and_run(
                args.clang, cpath, minc, tmp / f"mut_{mid}", MODES[0][1], kflag_map[kname]
            )
            killed = (rc == 42)
            ok = ok and killed
            print(f"[MUT] {mid:28s} ({kname:7s}) -> {'KILLED' if killed else 'SURVIVED'} (rc={rc}, {dt:.2f}s)")
            if not killed:
                print(out)
            muts.append({"id": mid, "kver": kname, "rc": rc, "killed": killed})

    summary = {
        "schema": "dijun-p0-8-dp-link-status-618-tests/v1",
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


def first_line(s: str) -> str:
    return s.splitlines()[0] if s else ""


if __name__ == "__main__":
    raise SystemExit(main())
