#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Unified 3-mode host real-source test & strict negative-mutation runner for:
  FIX-61867-R8-MITEE-VMALLOC-SHM-AND-DISPLAY-AUDIT-20261216

Extracts verbatim C functions from the working tree (and from the pre-R8 R7
baseline git ref for strict negative mutation), compiles and executes under:
  1. clang_normal          (-O2 -g -Wall -Wextra -Werror -pthread)
  2. clang_asan_ubsan_lsan (-O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined,leak -fno-sanitize-recover=all -pthread)
  3. clang_tsan            (-O1 -g -Wall -Wextra -Werror -fsanitize=thread -fno-sanitize-recover=all -pthread)
"""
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
from typing import Dict, List, Optional, Tuple

sys.dont_write_bytecode = True

EXPECTED_MUTATION_RC = 42


def load_source(repo_root: Path, rel_path: str, git_ref: Optional[str]) -> str:
    if git_ref is None:
        return (repo_root / rel_path).read_text(encoding="utf-8", errors="replace")
    proc = subprocess.run(
        ["git", "-C", str(repo_root), "show", f"{git_ref}:{rel_path}"],
        capture_output=True,
        text=True,
        check=True,
    )
    return proc.stdout


def extract_function(src: str, func_name: str, required: bool = True) -> Optional[str]:
    pattern = re.compile(
        rf"^[ \t]*(?:static[ \t]+|inline[ \t]+|__maybe_unused[ \t]+)*"
        rf"(?:[A-Za-z_][A-Za-z0-9_*\s]*?[ \t*])?{re.escape(func_name)}[ \t]*\(",
        re.MULTILINE,
    )
    for m in pattern.finditer(src):
        pos = m.start()
        i = src.find("(", m.end() - 1)
        if i < 0:
            continue
        paren = 0
        in_str = in_chr = in_line_cmt = in_blk_cmt = False
        while i < len(src):
            ch = src[i]
            nxt = src[i + 1] if i + 1 < len(src) else ""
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
                elif ch == "(":
                    paren += 1
                elif ch == ")":
                    paren -= 1
                    if paren == 0:
                        i += 1
                        break
            i += 1
        j = i
        while j < len(src):
            if src[j] in " \t\r\n":
                j += 1
            elif src[j : j + 2] == "/*":
                end_c = src.find("*/", j + 2)
                if end_c < 0:
                    break
                j = end_c + 2
            elif src[j : j + 2] == "//":
                end_c = src.find("\n", j + 2)
                j = len(src) if end_c < 0 else end_c + 1
            else:
                break
        if j >= len(src) or src[j] != "{":
            continue
        brace = 0
        k = j
        in_str = in_chr = in_line_cmt = in_blk_cmt = False
        while k < len(src):
            ch = src[k]
            nxt = src[k + 1] if k + 1 < len(src) else ""
            if in_line_cmt:
                if ch == "\n":
                    in_line_cmt = False
            elif in_blk_cmt:
                if ch == "*" and nxt == "/":
                    in_blk_cmt = False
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
                    in_line_cmt = True
                    k += 1
                elif ch == "/" and nxt == "*":
                    in_blk_cmt = True
                    k += 1
                elif ch == '"':
                    in_str = True
                elif ch == "'":
                    in_chr = True
                elif ch == "{":
                    brace += 1
                elif ch == "}":
                    brace -= 1
                    if brace == 0:
                        return src[pos : k + 1]
            k += 1
    if required:
        raise RuntimeError(f"Failed to extract function '{func_name}'")
    return None


def generate_r8_mitee_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    shm_src = load_source(repo_root, "xring-modules/drivers/tee/mitee/mitee/tee/tee_shm.c", git_ref)
    core_src = load_source(repo_root, "xring-modules/drivers/tee/mitee/mitee/tee/tee_core.c", git_ref)
    call_src = load_source(repo_root, "xring-modules/drivers/tee/mitee/mitee/call.c", git_ref)
    supp_src = load_source(repo_root, "xring-modules/drivers/tee/mitee/mitee/supp.c", git_ref)

    parts = ["/* Auto-extracted verbatim from mitee tee_shm.c / tee_core.c / call.c / supp.c */"]
    for fn_name in ("mitee_shm_vzalloc", "mitee_shm_vfree", "mitee_get_current_ca_path"):
        fn = extract_function(call_src, fn_name, required=False)
        if fn is not None:
            if not fn.lstrip().startswith("static"):
                fn = "static " + fn
            parts.append(fn)
    for fn_name in (
        "shm_put_kernel_pages",
        "shm_get_kernel_pages",
        "release_registered_pages",
        "tee_shm_release",
        "tee_shm_register",
        "tee_shm_fop_mmap",
        "tee_shm_put",
    ):
        fn = extract_function(shm_src, fn_name)
        if fn_name in ("tee_shm_register", "tee_shm_put") and not fn.lstrip().startswith("static"):
            fn = "static " + fn
        parts.append(fn)
    for fn_name in ("tee_ioctl_shm_alloc", "auth_ca_name"):
        parts.append(extract_function(core_src, fn_name))
    fn_chk = extract_function(call_src, "optee_check_mem_type")
    if not fn_chk.lstrip().startswith("static"):
        fn_chk = "static " + fn_chk
    parts.append(fn_chk)
    fn_supp = extract_function(supp_src, "optee_supp_send")
    if not fn_supp.lstrip().startswith("static"):
        fn_supp = "static " + fn_supp
    parts.append(fn_supp)
    return "\n\n".join(parts) + "\n"


MODES = [
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-pthread"], {}),
    (
        "clang_asan_ubsan_lsan",
        [
            "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined,leak", "-fno-sanitize-recover=all", "-pthread",
        ],
        {
            "ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1:abort_on_error=0",
            "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1",
        },
    ),
    (
        "clang_tsan",
        [
            "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=thread", "-fno-sanitize-recover=all", "-pthread",
        ],
        {"TSAN_OPTIONS": "halt_on_error=1:second_deadlock_stack=1"},
    ),
]


def compile_and_run(
    clang_bin: str,
    c_src: Path,
    inc_dir: Path,
    out_bin: Path,
    cflags: List[str],
    extra_env: Dict[str, str],
) -> Tuple[int, str, str, float]:
    cmd = [clang_bin, "-std=gnu11", f"-I{inc_dir}", str(c_src), "-o", str(out_bin)] + cflags
    t0 = time.monotonic()
    cc = subprocess.run(cmd, capture_output=True, text=True)
    if cc.returncode != 0:
        return (1000 + cc.returncode, cc.stdout, f"[COMPILE_ERROR]\n{cc.stderr}", time.monotonic() - t0)
    env = os.environ.copy()
    env.update(extra_env)
    run = subprocess.run([str(out_bin)], capture_output=True, text=True, env=env, timeout=60)
    return (run.returncode, run.stdout, run.stderr, time.monotonic() - t0)


def main() -> int:
    ap = argparse.ArgumentParser(description="Run R8 mitee 3-mode real-source tests & strict negative mutation")
    ap.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--tmp-dir", type=Path, required=True, help="NVMe scratch directory (never /tmp or /dev/shm)")
    ap.add_argument("--clang", default=shutil.which("clang") or "clang")
    ap.add_argument("--unpatched-git-ref", required=True, help="Pre-R8 (R7 HEAD) git ref for strict negative mutation")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    tmp_str = str(args.tmp_dir.resolve())
    if tmp_str.startswith(("/tmp/", "/dev/shm/")) or tmp_str in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to write scratch files to RAM disk (/tmp or /dev/shm).")

    repo_root = args.repo_root.resolve()
    work_dir = (args.tmp_dir / "host_r8_3mode_work").resolve()
    if work_dir.exists():
        shutil.rmtree(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)

    summary = {
        "runner": "run_fix_61867_r8_tests.py",
        "unpatched_git_ref": args.unpatched_git_ref,
        "positive_runs": [],
        "negative_mutations": [],
        "counts": {"pass": 0, "fail": 0, "skip": 0},
        "overall": "PENDING",
    }
    all_ok = True

    c_src = repo_root / "tests/host/test_fix_r8_mitee_vmalloc_shm.c"

    # 1. Positive 3-mode runs on patched working tree
    pos_dir = work_dir / "patched"
    pos_dir.mkdir(parents=True, exist_ok=True)
    (pos_dir / "r8_mitee_extracted.inc").write_text(generate_r8_mitee_inc(repo_root, None), encoding="utf-8")

    for mode_name, cflags, extra_env in MODES:
        bin_path = pos_dir / f"r8_mitee_{mode_name}"
        rc, out, err, dur = compile_and_run(args.clang, c_src, pos_dir, bin_path, cflags, extra_env)
        passed = (rc == 0) and ("R8_MITEE_VMALLOC_SHM_SUITE_PASS fd_delta=0" in out)
        rec = {
            "suite": "r8_mitee_vmalloc_shm",
            "mode": mode_name,
            "status": "PASS" if passed else "FAIL",
            "returncode": rc,
            "duration_sec": round(dur, 3),
            "stdout_line": out.strip().splitlines()[-1] if out.strip() else "",
            "stderr_tail": err.strip().splitlines()[-8:] if err.strip() else [],
        }
        summary["positive_runs"].append(rec)
        summary["counts"]["pass" if passed else "fail"] += 1
        print(f"[POS] r8_mitee_vmalloc_shm {mode_name:22s} -> {rec['status']} (rc={rc}, {dur:.2f}s) {rec['stdout_line']}")
        if not passed:
            all_ok = False
            if err:
                print(err, file=sys.stderr)

    # 2. Strict negative mutation against unpatched R7 baseline
    mut_dir = work_dir / "unpatched_mutation"
    mut_dir.mkdir(parents=True, exist_ok=True)
    (mut_dir / "r8_mitee_extracted.inc").write_text(
        generate_r8_mitee_inc(repo_root, args.unpatched_git_ref), encoding="utf-8"
    )
    mut_cflags = [
        "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-pthread",
        "-DTEST_SKIP_AUTH_NULL_DEREF=1", "-DTEST_SKIP_SUPP_ERRPTR_DEREF=1",
    ]
    bin_path = mut_dir / "r8_mitee_mut"
    rc, out, err, dur = compile_and_run(args.clang, c_src, mut_dir, bin_path, mut_cflags, {})
    hit_tags = sorted(set(re.findall(r"^\[FAIL\]\s+([A-Z0-9_]+):", err, flags=re.MULTILINE)))
    expected_tags = [
        "R8_MITEE_VMALLOC_ALLOC_OK",
        "R8_MITEE_VMALLOC_UNALIGNED_ALLOC",
        "R8_MITEE_VMALLOC_BAD_SIZE_ENOMEM",
        "R8_MITEE_VZALLOC_NULL_ENOMEM",
        "R8_MITEE_REGISTER_FAIL_ROLLBACK_VFREE",
        "R8_MITEE_COPY_TO_USER_FAIL_VFREE",
        "R8_MITEE_GET_FD_FAIL_VFREE",
        "R8_OPTEE_CHECK_MEM_TYPE_VMALLOC_NO_MM",
        "R8_AUTH_CA_WIDEVINE_LAZY_OK",
        "R8_MITEE_CONCURRENT_TSAN_STRESS",
    ]
    missing_tags = [t for t in expected_tags if t not in hit_tags]
    has_fail_summary = "R8_MITEE_VMALLOC_SHM_SUITE_FAILED failures=" in out
    passed = (rc == EXPECTED_MUTATION_RC) and has_fail_summary and (len(missing_tags) == 0)
    rec = {
        "suite": "r8_mitee_vmalloc_shm",
        "baseline_ref": args.unpatched_git_ref,
        "status": "PASS" if passed else "FAIL",
        "returncode": rc,
        "expected_returncode": EXPECTED_MUTATION_RC,
        "has_fail_summary": has_fail_summary,
        "hit_tags": hit_tags,
        "expected_tags": expected_tags,
        "missing_tags": missing_tags,
        "duration_sec": round(dur, 3),
        "stdout_line": out.strip().splitlines()[-1] if out.strip() else "",
    }
    summary["negative_mutations"].append(rec)
    summary["counts"]["pass" if passed else "fail"] += 1
    print(
        f"[MUT] r8_mitee_vmalloc_shm vs {args.unpatched_git_ref[:10]} -> {rec['status']} "
        f"(rc={rc}/42, hits={len(hit_tags)}, missing={len(missing_tags)}, {dur:.2f}s)"
    )
    if not passed:
        all_ok = False
        print(f"  missing_tags={missing_tags}\n  out={out}\n  err={err}", file=sys.stderr)

    summary["overall"] = "PASS" if all_ok else "FAIL"
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    print(
        f"=== R8 HOST 3-MODE SUMMARY: overall={summary['overall']} "
        f"pass={summary['counts']['pass']} fail={summary['counts']['fail']} skip={summary['counts']['skip']} ==="
    )
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
