#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""3-mode real-source host test & R8-r5 negative mutation runner for R8-r6 ISP/SHUB fixes."""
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


def extract_fn(src: str, name: str, required: bool = True) -> str | None:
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
        in_str = False
        in_chr = False
        in_sl = False
        in_ml = False
        while k < len(src):
            ch = src[k]
            nxt = src[k + 1] if k + 1 < len(src) else ""
            if in_sl:
                if ch == "\n":
                    in_sl = False
            elif in_ml:
                if ch == "*" and nxt == "/":
                    in_ml = False
                    k += 1
            elif in_str:
                if ch == "\\":
                    k += 1
                elif ch == '"':
                    in_str = False
            elif in_chr:
                if ch == "\\":
                    k += 1
                elif ch == "'":
                    in_chr = False
            else:
                if ch == "/" and nxt == "/":
                    in_sl = True
                    k += 1
                elif ch == "/" and nxt == "*":
                    in_ml = True
                    k += 1
                elif ch == '"':
                    in_str = True
                elif ch == "'":
                    in_chr = True
                elif ch == "{":
                    b += 1
                elif ch == "}":
                    b -= 1
                    if b == 0:
                        return src[pos : k + 1]
            k += 1
    if required:
        raise RuntimeError(f"missing function {name}")
    return None


def make_static(fn_txt: str) -> str:
    stripped = fn_txt.lstrip()
    if stripped.startswith("static "):
        return fn_txt
    return "static " + stripped


def gen_inc(repo: Path, ref: str | None) -> str:
    ev_c = load_src(repo, "xring-modules/drivers/camera/camera_edr/cam_event/xrisp_event.c", ref)
    mdr_c = load_src(repo, "xring-modules/drivers/camera/camera_edr/cam_mdr/xrisp_mdr.c", ref)
    ram_c = load_src(repo, "xring-modules/drivers/camera/camera_edr/cam_ramlog/xrisp_ramlog.c", ref)
    ipcm_c = load_src(repo, "xring-modules/drivers/camera/cam_ctrl/xrisp_camctrl_ipcm.c", ref)
    boot_c = load_src(repo, "xring-modules/drivers/sensorhub/boot/shub_boot_drv.c", ref)
    ts_c = load_src(repo, "xring-modules/drivers/sensorhub/boot/shub_time_sync.c", ref)

    parts = ["/* Auto-extracted verbatim from R8-r6 ISP/SHUB sources */"]

    for ln in ev_c.splitlines():
        if re.match(r"^#define\s+EDR_EVENT_QUEUE_MAX\b", ln):
            parts.append(ln)
    if "EDR_EVENT_QUEUE_MAX" not in "\n".join(parts):
        parts.append("#define EDR_EVENT_QUEUE_MAX 256U")

    parts.append(make_static(extract_fn(mdr_c, "xrisp_exception_to_mdr")))

    enq = extract_fn(ev_c, "edr_enqueue_locked", required=False)
    if enq:
        parts.append("#define R8R6_HAS_ENQUEUE_LOCKED 1")
        parts.append(make_static(enq))
    att = extract_fn(ev_c, "xrisp_edr_attach_logpath", required=False)
    if att:
        parts.append("#define R8R6_HAS_ATTACH_LOGPATH 1")
        parts.append(make_static(att))

    for fn in ("edr_read", "submit_api", "submit_api_sync"):
        parts.append(make_static(extract_fn(ev_c, fn)))
    parts.append(make_static(extract_fn(mdr_c, "mdr_isp_dump")))

    for fn in ("do_xrisp_ramlog", "xring_edr_ramlog_start", "xring_edr_ramlog_stop"):
        parts.append(make_static(extract_fn(ram_c, fn)))

    for fn in ("xrisp_rpmsg_recv_handle", "xrisp_msg_send_core"):
        parts.append(make_static(extract_fn(ipcm_c, fn)))

    for fn in (
        "sh_timesync_from_kernel",
        "shub_timesync_ipc_complete",
        "shub_timesync_schedule",
        "shub_timesync_init",
        "shub_timesync_start",
        "sh_timesync_cancel",
    ):
        parts.append(make_static(extract_fn(ts_c, fn)))

    for fn in (
        "aoc_power_sync_reg_reset",
        "shub_wdt_sw_init",
        "notifier_blank_unblank_callcack",
        "shub_boot_atomic_firq_cb",
        "shub_boot_probe",
        "shub_boot_remove",
        "shub_boot_suspend",
        "shub_boot_resume",
    ):
        parts.append(make_static(extract_fn(boot_c, fn)))

    return "\n\n".join(parts) + "\n"


MODES = [
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-pthread"], {}),
    (
        "clang_asan_ubsan_lsan",
        [
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=address,undefined,leak",
            "-fno-sanitize-recover=all",
            "-pthread",
        ],
        {
            "ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1:abort_on_error=0",
            "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1",
        },
    ),
    (
        "clang_tsan",
        [
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=thread",
            "-fno-sanitize-recover=all",
            "-pthread",
        ],
        {"TSAN_OPTIONS": "halt_on_error=1:second_deadlock_stack=1"},
    ),
]

EXPECTED_MUT_TAGS = [
    "R8R6_P0_5_SUBMIT_NO_UAF",
    "R8R6_P1_03_MDR_LOGPATH_LINKED",
    "R8R6_P2_EDR_QUEUE_BOUNDED",
    "R8R6_P2_EDR_PADDING_ZEROED",
    "R8R6_P1_01_RAMLOG_TIMEOUT_FAIL",
    "R8R6_P1_01_RAMLOG_RPROC_STOP_NO_LEAK_TASK",
    "R8R6_P2_IPCM_RPMSG_TRACE_OFFSET",
    "R8R6_P2_IPCM_RECV_NO_UNDERFLOW",
    "R8R6_P1_7_SHUB_PM_UNPROBED_NOOP",
    "R8R6_P1_7_SHUB_AOC_DYNAMIC_DT",
    "R8R6_P1_7_SHUB_TIMESYNC_CANCEL_UNINIT_SAFE",
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--tmp-dir", type=Path, required=True)
    ap.add_argument("--unpatched-git-ref", default=None)
    ap.add_argument("--clang", default=shutil.which("clang") or "clang")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    ts = str(args.tmp_dir.resolve())
    if ts.startswith(("/tmp/", "/dev/shm/")) or ts in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing RAM disk tmp dir")

    repo = args.repo_root.resolve()
    c_src = repo / "tests/host/test_fix_r8_r6_isp_shub.c"
    work = args.tmp_dir.resolve()
    work.mkdir(parents=True, exist_ok=True)
    rep = {"runs": [], "mutation": None, "overall": "PENDING"}
    ok_all = True

    pos_dir = work / "pos"
    pos_dir.mkdir(exist_ok=True)
    (pos_dir / "r8_r6_isp_shub_extracted.inc").write_text(gen_inc(repo, None), encoding="utf-8")

    for mname, flags, eenv in MODES:
        exe = pos_dir / mname
        t0 = time.monotonic()
        cc = subprocess.run(
            [args.clang, "-std=gnu11", f"-I{pos_dir}", str(c_src), "-o", str(exe), *flags],
            capture_output=True,
            text=True,
        )
        if cc.returncode != 0:
            print(f"[POS] {mname} COMPILE FAIL:\n{cc.stderr}", file=sys.stderr)
            ok_all = False
            rep["runs"].append({"mode": mname, "status": "FAIL", "rc": 1000 + cc.returncode})
            continue
        env = dict(os.environ)
        env.update(eenv)
        pr = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=60)
        dt = round(time.monotonic() - t0, 3)
        ok = pr.returncode == 0 and "R8_R6_ISP_SHUB_SUITE_PASS fd_delta=0" in pr.stdout
        print(f"[POS] r8_r6_isp_shub {mname:22s} -> {'PASS' if ok else 'FAIL'} (rc={pr.returncode}, {dt:.2f}s)")
        if not ok:
            if pr.stdout:
                print(pr.stdout[-2000:], file=sys.stderr)
            if pr.stderr:
                print(pr.stderr[-4000:], file=sys.stderr)
            ok_all = False
        rep["runs"].append({"mode": mname, "status": "PASS" if ok else "FAIL", "rc": pr.returncode, "dur": dt})

    if args.unpatched_git_ref:
        mut_dir = work / "mut"
        mut_dir.mkdir(exist_ok=True)
        (mut_dir / "r8_r6_isp_shub_extracted.inc").write_text(
            gen_inc(repo, args.unpatched_git_ref), encoding="utf-8"
        )
        mexe = mut_dir / "mut"
        cc = subprocess.run(
            [
                args.clang,
                "-std=gnu11",
                "-DR8R6_MUTATION_UNPATCHED=1",
                f"-I{mut_dir}",
                str(c_src),
                "-o",
                str(mexe),
                "-O1",
                "-g",
                "-pthread",
            ],
            capture_output=True,
            text=True,
        )
        if cc.returncode != 0:
            print(f"[MUT] COMPILE FAIL:\n{cc.stderr}", file=sys.stderr)
            ok_all = False
            rep["mutation"] = {"status": "FAIL", "rc": 1000 + cc.returncode}
        else:
            pr = subprocess.run([str(mexe)], capture_output=True, text=True, timeout=60)
            hits = sorted(set(re.findall(r"^\[FAIL\]\s+([A-Z0-9_]+):", pr.stderr, re.M)))
            missing = [t for t in EXPECTED_MUT_TAGS if t not in hits]
            mok = (
                pr.returncode == EXPECTED_MUT_RC
                and "R8_R6_ISP_SHUB_SUITE_FAILED failures=" in pr.stderr
                and not missing
            )
            print(
                f"[MUT] r8_r6_isp_shub vs {args.unpatched_git_ref[:10]} -> "
                f"{'PASS' if mok else 'FAIL'} (rc={pr.returncode}/42, hits={len(hits)}, missing={len(missing)})"
            )
            if not mok:
                print(f"  missing={missing}\n{pr.stderr[-4000:]}", file=sys.stderr)
                ok_all = False
            rep["mutation"] = {
                "status": "PASS" if mok else "FAIL",
                "rc": pr.returncode,
                "hits": hits,
                "missing": missing,
            }

    rep["overall"] = "PASS" if ok_all else "FAIL"
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(rep, indent=2) + "\n", encoding="utf-8")
    print(f"OVERALL={rep['overall']}")
    return 0 if ok_all else 1


if __name__ == "__main__":
    raise SystemExit(main())
