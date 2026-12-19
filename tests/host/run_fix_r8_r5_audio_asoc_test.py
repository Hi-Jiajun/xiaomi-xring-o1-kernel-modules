#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""3-mode (Normal / ASan+UBSan+LSan / TSan) host runner for test_fix_r8_r5_audio_asoc.c."""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
sys.dont_write_bytecode = True


def extract_c_function(src_path: Path, sig_regex: str) -> str:
    lines = src_path.read_text(encoding="utf-8").splitlines()
    start = None
    for i, ln in enumerate(lines):
        if re.match(sig_regex, ln):
            start = i
            break
    if start is None:
        raise RuntimeError(f"Function matching {sig_regex!r} not found in {src_path}")
    depth = 0
    seen_open = False
    out = [f'#line {start + 1} "{src_path.name}"']
    for j in range(start, len(lines)):
        ln = lines[j]
        out.append(ln)
        for ch in ln:
            if ch == "{":
                depth += 1
                seen_open = True
            elif ch == "}":
                depth -= 1
        if seen_open and depth == 0:
            return "\n".join(out) + "\n"
    raise RuntimeError(f"Unclosed brace for {sig_regex!r} in {src_path}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True)
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--cc", default="clang")
    args = ap.parse_args()

    repo = Path(args.repo).resolve()
    work = Path(args.work_dir).resolve()
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)

    pcm_c = repo / "xring-modules/drivers/audio/asoc/fk-pcm.c"
    mbx_c = repo / "xring-modules/drivers/audio/common/fk-audio-mailbox.c"
    acore_c = repo / "xring-modules/drivers/audio/acore/fk-acore.c"
    acore_api_c = repo / "xring-modules/drivers/audio/acore/fk-acore-api.c"
    test_c = repo / "tests/host/test_fix_r8_r5_audio_asoc.c"

    ev_src = extract_c_function(pcm_c, r"^static void event_handler\(")
    empty_src = extract_c_function(mbx_c, r"^bool fk_mbx_msg_is_empty\(")
    get_src = extract_c_function(mbx_c, r"^int fk_mbx_msg_get\(")
    (work / "extracted_event_handler.inc").write_text(ev_src, encoding="utf-8")
    (work / "extracted_mbx_empty.inc").write_text(empty_src, encoding="utf-8")
    (work / "extracted_mbx_get.inc").write_text(get_src, encoding="utf-8")

    acore_lines = acore_c.read_text(encoding="utf-8").splitlines()
    tok_start = next(i for i, ln in enumerate(acore_lines) if ln.startswith("struct fk_acore_cb_token {"))
    drain_src = extract_c_function(acore_c, r"^static bool fk_acore_cb_drained_or_self\(")
    drain_start = next(i for i, ln in enumerate(acore_lines) if re.match(r"^static bool fk_acore_cb_drained_or_self\(", ln))
    acore_hdr_inc = f'#line {tok_start + 1} "fk-acore.c"\n' + "\n".join(acore_lines[tok_start:drain_start]) + "\n" + drain_src
    (work / "extracted_acore_helpers.inc").write_text(acore_hdr_inc, encoding="utf-8")

    acore_fns = "\n".join([
        extract_c_function(acore_c, r"^void fk_acore_msg_handle\("),
        extract_c_function(acore_c, r"^struct acore_stream \*fk_acore_stream_get\("),
        extract_c_function(acore_c, r"^struct acore_stream \*fk_acore_stream_alloc\("),
        extract_c_function(acore_c, r"^int fk_acore_stream_prepare\("),
        extract_c_function(acore_c, r"^int fk_acore_stream_prepare_cb\("),
        extract_c_function(acore_c, r"^void fk_acore_stream_idle\("),
        extract_c_function(acore_c, r"^static void fk_acore_stream_free_deferred\("),
        extract_c_function(acore_c, r"^int fk_acore_stream_free\("),
        extract_c_function(acore_c, r"^void fk_acore_stream_free_all\("),
        extract_c_function(acore_c, r"^void fk_acore_post_ssr\("),
    ])
    (work / "extracted_acore_fns.inc").write_text(acore_fns, encoding="utf-8")
    (work / "extracted_acore_api_fns.inc").write_text(
        extract_c_function(acore_api_c, r"^int fk_acore_register\("),
        encoding="utf-8",
    )

    modes = [
        ("normal", ["-O2", "-g"], {}),
        (
            "asan_ubsan_lsan",
            ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"],
            {"ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1", "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"},
        ),
        (
            "tsan",
            ["-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer"],
            {"TSAN_OPTIONS": "halt_on_error=1:second_deadlock_stack=1"},
        ),
    ]
    for name, flags, extra_env in modes:
        bin_p = work / f"test_{name}"
        cmd = [
            args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-parameter", "-Wno-address-of-packed-member",
            "-pthread", f"-I{work}", *flags, str(test_c), "-o", str(bin_p),
        ]
        cp = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if cp.returncode != 0:
            print(f"[{name}] COMPILE FAIL:\n{cp.stdout}")
            return 1
        env = dict(os.environ)
        env.update(extra_env)
        rp = subprocess.run([str(bin_p)], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)
        print(f"[{name}] rc={rp.returncode} {rp.stdout.strip()}")
        if rp.returncode != 0:
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
