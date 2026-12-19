#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""3-mode real-source host test & negative mutation runner for R8-r5 SensorHub RC-S1/RC-S3."""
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

sys.dont_write_bytecode = True
EXPECTED_MUT_RC = 42


def load_src(repo: Path, rel: str, ref: str | None) -> str:
    if ref is None:
        return (repo / rel).read_text(encoding="utf-8", errors="replace")
    return subprocess.check_output(["git", "-C", str(repo), "show", f"{ref}:{rel}"], text=True)


def extract_fn(src: str, name: str) -> str:
    pat = re.compile(
        rf"^[ \t]*(?:static[ \t]+|inline[ \t]+)*"
        rf"(?:[A-Za-z_][A-Za-z0-9_*\s]*?[ \t*])?{re.escape(name)}[ \t]*\(",
        re.MULTILINE,
    )
    for m in pat.finditer(src):
        pos = m.start()
        i = src.find("(", m.end() - 1)
        depth = 0
        while i < len(src):
            if src[i] == "(":
                depth += 1
            elif src[i] == ")":
                depth -= 1
                if depth == 0:
                    i += 1
                    break
            i += 1
        while i < len(src) and src[i] in " \t\r\n":
            i += 1
        if i >= len(src) or src[i] != "{":
            continue
        b = 0
        k = i
        while k < len(src):
            if src[k] == "{":
                b += 1
            elif src[k] == "}":
                b -= 1
                if b == 0:
                    return src[pos : k + 1]
            k += 1
    raise RuntimeError(f"missing function {name}")


def gen_inc(repo: Path, ref: str | None) -> str:
    boot_c = load_src(repo, "xring-modules/drivers/sensorhub/boot_prepare/shub_boot_core.c", ref)
    ddr_h = load_src(repo, "platform/O1/sensorhub_ddr_layout.h", ref)
    dfx_h = load_src(repo, "platform/O1/sensorhub_dfx.h", ref)
    sdc_c = load_src(repo, "xring-modules/drivers/sensorhub/framework/direct_channel/shub_direct_channel_dev.c", ref)
    log_c = load_src(repo, "xring-modules/drivers/sensorhub/dfx/shub_log.c", ref)
    conn_c = load_src(repo, "xring-modules/drivers/sensorhub/connectivity/shub_conn_ipc_if.c", ref)

    parts = ["/* Auto-extracted verbatim from R8-r5 SensorHub sources */"]
    for src in (ddr_h, dfx_h, boot_c):
        for ln in src.splitlines():
            if re.match(
                r"^#define\s+(SH_BOOT_DONE_STATE|SHUB_NS_DDR_LOG_BUFFER_ADDR|SHUB_NS_DDR_LOG_BUFFER_SIZE|"
                r"SHUB_NS_DDR_DUMP_ADDR|SHUB_NS_DDR_DUMP_SIZE|SHUB_NS_DDR_SHM_DTS_ADDR|"
                r"SHUB_NS_DDR_SHM_DTS_SIZE|SHUB_NS_DDR_SHM_IPC_ADDR|SHUB_NS_DDR_SHM_IPC_SIZE|"
                r"SHUB_NS_DDR_SDC_MEM_ADDR|SHUB_NS_DDR_SDC_MEM_SIZE|SH_DFX_MAP_MAX_SIZE|"
                r"SH_DFX_MSG_MAX_LEN)\b",
                ln,
            ):
                parts.append(ln)
    parts.append(extract_fn(boot_c, "is_shub_boot_done"))
    parts.append(extract_fn(sdc_c, "direct_channel_mmap"))
    parts.append(extract_fn(log_c, "sh_dfx_ddr_mmap"))
    parts.append(extract_fn(log_c, "sh_dfx_drv_msg_recv"))
    parts.append(extract_fn(conn_c, "shub_conn_notify_state"))
    return "\n\n".join(parts) + "\n"


MODES = [
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-pthread"], {}),
    (
        "clang_asan_ubsan_lsan",
        ["-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined,leak", "-fno-sanitize-recover=all", "-pthread"],
        {"ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1:abort_on_error=0", "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"},
    ),
    (
        "clang_tsan",
        ["-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=thread", "-fno-sanitize-recover=all", "-pthread"],
        {"TSAN_OPTIONS": "halt_on_error=1:second_deadlock_stack=1"},
    ),
]

EXPECTED_MUT_TAGS = [
    "R8R5_SHUB_BOOT_DONE_STATE_1",
    "R8R5_SDC_UPPER_0X45478000",
    "R8R5_DFX_UPPER_0X45478000",
    "R8R5_SDC_MMAP_UNALIGNED_REJECT",
    "R8R5_SDC_MMAP_OVERSIZE_REJECT",
    "R8R5_DFX_MMAP_OVERSIZE_REJECT",
    "R8R5_DFX_MSG_RECV_BOUNDED",
    "R8R6_DFX_MSG_RECV_SHORT_SKB_REJECT",
    "R8R6_DFX_MSG_RECV_NONLINEAR_REJECT",
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--tmp-dir", type=Path, required=True)
    ap.add_argument("--unpatched-git-ref", default="f86eb4d")
    ap.add_argument("--clang", default=shutil.which("clang") or "clang")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    ts = str(args.tmp_dir.resolve())
    if ts.startswith(("/tmp/", "/dev/shm/")) or ts in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing RAM disk tmp dir")

    repo = args.repo_root.resolve()
    c_src = repo / "tests/host/test_fix_r8_r5_shub_boot_and_bounds.c"
    work = args.tmp_dir.resolve()
    work.mkdir(parents=True, exist_ok=True)
    rep = {"runs": [], "mutation": None, "overall": "PENDING"}
    ok_all = True

    pos_dir = work / "pos"
    pos_dir.mkdir(exist_ok=True)
    (pos_dir / "r8_r5_shub_extracted.inc").write_text(gen_inc(repo, None), encoding="utf-8")
    for mname, flags, eenv in MODES:
        exe = pos_dir / mname
        t0 = time.monotonic()
        cc = subprocess.run([args.clang, "-std=gnu11", f"-I{pos_dir}", str(c_src), "-o", str(exe), *flags],
                            capture_output=True, text=True)
        if cc.returncode != 0:
            print(f"[POS] {mname} COMPILE FAIL:\n{cc.stderr}", file=sys.stderr)
            ok_all = False
            rep["runs"].append({"mode": mname, "status": "FAIL", "rc": 1000 + cc.returncode})
            continue
        env = dict(os.environ)
        env.update(eenv)
        pr = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=30)
        dt = round(time.monotonic() - t0, 3)
        ok = pr.returncode == 0 and "R8_R5_SHUB_SUITE_PASS fd_delta=0" in pr.stdout
        print(f"[POS] r8_r5_shub {mname:22s} -> {'PASS' if ok else 'FAIL'} (rc={pr.returncode}, {dt:.2f}s)")
        if not ok:
            print(pr.stderr, file=sys.stderr)
            ok_all = False
        rep["runs"].append({"mode": mname, "status": "PASS" if ok else "FAIL", "rc": pr.returncode, "dur": dt})

    mut_dir = work / "mut"
    mut_dir.mkdir(exist_ok=True)
    (mut_dir / "r8_r5_shub_extracted.inc").write_text(gen_inc(repo, args.unpatched_git_ref), encoding="utf-8")
    mexe = mut_dir / "mut"
    cc = subprocess.run([args.clang, "-std=gnu11", "-DR8R5_MUTATION_UNPATCHED=1", f"-I{mut_dir}", str(c_src), "-o", str(mexe), "-O1", "-g", "-pthread"],
                        capture_output=True, text=True)
    if cc.returncode != 0:
        print(f"[MUT] COMPILE FAIL:\n{cc.stderr}", file=sys.stderr)
        ok_all = False
    else:
        pr = subprocess.run([str(mexe)], capture_output=True, text=True, timeout=30)
        hits = sorted(set(re.findall(r"^\[FAIL\]\s+([A-Z0-9_]+):", pr.stderr, re.M)))
        missing = [t for t in EXPECTED_MUT_TAGS if t not in hits]
        mok = pr.returncode == EXPECTED_MUT_RC and "R8_R5_SHUB_SUITE_FAILED failures=" in pr.stderr and not missing
        print(f"[MUT] r8_r5_shub vs {args.unpatched_git_ref[:10]} -> {'PASS' if mok else 'FAIL'} (rc={pr.returncode}/42, hits={len(hits)}, missing={len(missing)})")
        if not mok:
            print(f"  missing={missing}\n{pr.stderr}", file=sys.stderr)
            ok_all = False
        rep["mutation"] = {"status": "PASS" if mok else "FAIL", "rc": pr.returncode, "hits": hits, "missing": missing}

    rep["overall"] = "PASS" if ok_all else "FAIL"
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(rep, indent=2) + "\n", encoding="utf-8")
    print(f"OVERALL={rep['overall']}")
    return 0 if ok_all else 1


if __name__ == "__main__":
    raise SystemExit(main())
