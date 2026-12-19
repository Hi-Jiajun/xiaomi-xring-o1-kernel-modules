#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Unified 3-mode host real-source test & strict negative-mutation runner for:
  FIX-61867-R7-MALI-DMAC-CDM-20261216

Extracts verbatim C functions from the working tree (and from an unpatched
baseline git ref for strict negative mutation), compiles and executes all 3 R7
suites under:
  1. clang_normal          (-O2 -g -Wall -Wextra -Werror -pthread)
  2. clang_asan_ubsan_lsan (-O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined,leak -fno-sanitize-recover=all -pthread)
  3. clang_tsan            (-O1 -g -Wall -Wextra -Werror -fsanitize=thread -fno-sanitize-recover=all -pthread)

Additional positive-only matrix checks:
  - r7_mali_mdr strict link-time zero-symbol proof (-DTEST_STRICT_NO_EDR_DEF=1 + llvm-nm -u)
  - r7_mali_mdr CONFIG_MALI_XR_GPU_DEBUG=1 preservation proof
  - r7_mali_mdr CONFIG_MALI_XR_EDR_SYNC=1 opt-in parity proof

Negative mutation asserts:
  - exact exit code 42 (TEST_FAIL_EXIT_CODE)
  - exact <SUITE>_FAILED failures=<N> summary
  - every expected [FAIL] <TAG> assertion hit (zero missed tags)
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


def generate_r7_mali_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    src = load_source(
        repo_root,
        "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/platform/xring/mali_kbase_xr_mdr.c",
        git_ref,
    )
    fn = extract_function(src, "kbase_xr_mdr_gpu_dump")
    return "/* Auto-extracted verbatim from mali_kbase_xr_mdr.c */\n\n" + fn + "\n"


def generate_r7_dmac_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    src = load_source(repo_root, "xring-modules/drivers/dma/xring_axi_dmac.c", git_ref)
    parts = ["/* Auto-extracted verbatim from xring_axi_dmac.c */"]
    for fn_name in (
        "write_desc_sar",
        "write_desc_dar",
        "set_desc_src_master",
        "dw_axi_dma_set_hw_desc",
        "xr_axi_dma_set_single_hw_desc",
    ):
        parts.append(extract_function(src, fn_name))
    return "\n\n".join(parts) + "\n"


def generate_r7_cdm_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    src = load_source(repo_root, "xring-modules/drivers/camera/cam_cdm/xrisp_cdm.c", git_ref)
    parts = ["/* Auto-extracted verbatim from xrisp_cdm.c */"]
    parts.append(extract_function(src, "xrisp_cdm_open"))
    parts.append(extract_function(src, "xrisp_cdm_close"))
    return "\n\n".join(parts) + "\n"


SUITES = [
    {
        "id": "r7_mali_mdr",
        "c_file": "tests/host/test_fix_r7_mali_mdr.c",
        "inc_name": "r7_mali_mdr_extracted.inc",
        "gen": generate_r7_mali_inc,
        "pass_sentinel": "R7_MALI_MDR_SUITE_PASS fd_delta=0",
        "fail_prefix": "R7_MALI_MDR_SUITE_FAILED failures=",
        "expected_mutation_tags": [
            "R7_MALI_NO_EDR_SYNC_CALL",
            "R7_MALI_FALLBACK_DEV_WARN_STRUCTURED",
        ],
    },
    {
        "id": "r7_axi_dmac",
        "c_file": "tests/host/test_fix_r7_axi_dmac.c",
        "inc_name": "r7_axi_dmac_extracted.inc",
        "gen": generate_r7_dmac_inc,
        "pass_sentinel": "R7_AXI_DMAC_SUITE_PASS fd_delta=0",
        "fail_prefix": "R7_AXI_DMAC_SUITE_FAILED failures=",
        "expected_mutation_tags": [
            "R7_DMAC_MEM2DEV_UNALIGNED_OFFSETS_ACCEPTED",
            "R7_DMAC_OFFSET2_LEN16_2BYTE_WIDTH",
            "R7_DMAC_ODD_OFFSET_LEN7_1BYTE_WIDTH",
            "R7_DMAC_DEV2MEM_UNALIGNED_OFFSETS_ACCEPTED",
            "R7_DMAC_DESC_ALLOC_ENOMEM",
            "R7_DMAC_TSAN_UNALIGNED_STRESS",
        ],
    },
    {
        "id": "r7_xrisp_cdm",
        "c_file": "tests/host/test_fix_r7_xrisp_cdm.c",
        "inc_name": "r7_xrisp_cdm_extracted.inc",
        "gen": generate_r7_cdm_inc,
        "pass_sentinel": "R7_XRISP_CDM_SUITE_PASS fd_delta=0",
        "fail_prefix": "R7_XRISP_CDM_SUITE_FAILED failures=",
        "expected_mutation_tags": [
            "R7_CDM_DUP_OPEN_RETURNS_EBUSY",
            "R7_CDM_DUP_OPEN_PRESERVES_USER_TASK",
            "R7_CDM_DUP_OPEN_NO_MISLEADING_LOG",
            "R7_CDM_V4L2_FH_FAIL_ROLLBACK",
            "R7_CDM_CONCURRENT_RACE_EXACTLY_ONE_WINNER",
        ],
    },
]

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
    ap = argparse.ArgumentParser(description="Run R7 3-mode real-source tests & strict negative mutations")
    ap.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--tmp-dir", type=Path, required=True, help="NVMe scratch directory (never /tmp or /dev/shm)")
    ap.add_argument("--clang", default=shutil.which("clang") or "clang")
    ap.add_argument("--llvm-nm", default=shutil.which("llvm-nm") or "llvm-nm")
    ap.add_argument("--unpatched-git-ref", required=True, help="Pre-R7 baseline git ref for strict negative mutation")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    tmp_str = str(args.tmp_dir.resolve())
    if tmp_str.startswith(("/tmp/", "/dev/shm/")) or tmp_str in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to write scratch files to RAM disk (/tmp or /dev/shm).")

    repo_root = args.repo_root.resolve()
    work_dir = (args.tmp_dir / "host_r7_3mode_work").resolve()
    if work_dir.exists():
        shutil.rmtree(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)

    summary = {
        "runner": "run_fix_61867_r7_tests.py",
        "unpatched_git_ref": args.unpatched_git_ref,
        "positive_runs": [],
        "extra_matrix_runs": [],
        "negative_mutations": [],
        "counts": {"pass": 0, "fail": 0, "skip": 0},
        "overall": "PENDING",
    }
    all_ok = True

    # 1. Positive 3-mode runs on patched working tree
    pos_dir = work_dir / "patched"
    pos_dir.mkdir(parents=True, exist_ok=True)
    for suite in SUITES:
        inc_code = suite["gen"](repo_root, None)
        (pos_dir / suite["inc_name"]).write_text(inc_code, encoding="utf-8")
        c_src = repo_root / suite["c_file"]
        for mode_name, cflags, extra_env in MODES:
            bin_path = pos_dir / f"{suite['id']}_{mode_name}"
            rc, out, err, dur = compile_and_run(args.clang, c_src, pos_dir, bin_path, cflags, extra_env)
            passed = (rc == 0) and (suite["pass_sentinel"] in out)
            rec = {
                "suite": suite["id"],
                "mode": mode_name,
                "status": "PASS" if passed else "FAIL",
                "returncode": rc,
                "duration_sec": round(dur, 3),
                "stdout_line": out.strip().splitlines()[-1] if out.strip() else "",
                "stderr_tail": err.strip().splitlines()[-8:] if err.strip() else [],
            }
            summary["positive_runs"].append(rec)
            summary["counts"]["pass" if passed else "fail"] += 1
            print(f"[POS] {suite['id']:14s} {mode_name:22s} -> {rec['status']} (rc={rc}, {dur:.2f}s) {rec['stdout_line']}")
            if not passed:
                all_ok = False
                if err:
                    print(err, file=sys.stderr)

    # 2. Extra positive matrix checks for r7_mali_mdr:
    #    (a) strict link-time absence of edr_drv_submit_api_sync + llvm-nm -u == 0
    #    (b) CONFIG_MALI_XR_GPU_DEBUG=1 preservation
    #    (c) CONFIG_MALI_XR_EDR_SYNC=1 opt-in parity
    mali_c = repo_root / "tests/host/test_fix_r7_mali_mdr.c"
    extra_specs = [
        ("r7_mali_strict_no_edr_def", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-pthread", "-DTEST_STRICT_NO_EDR_DEF=1"], True),
        ("r7_mali_gpu_debug_preserved", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-pthread", "-DTEST_STRICT_NO_EDR_DEF=1", "-DCONFIG_MALI_XR_GPU_DEBUG=1"], True),
        ("r7_mali_optin_edr_sync", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-pthread", "-DCONFIG_MALI_XR_EDR_SYNC=1"], False),
    ]
    for tag, cflags, check_nm_zero in extra_specs:
        bin_path = pos_dir / tag
        obj_path = pos_dir / f"{tag}.o"
        edr_undef_hits = None
        if check_nm_zero:
            cc_obj = subprocess.run(
                [args.clang, "-std=gnu11", "-c", f"-I{pos_dir}", str(mali_c), "-o", str(obj_path)] + cflags,
                capture_output=True, text=True,
            )
            if cc_obj.returncode != 0:
                all_ok = False
                summary["counts"]["fail"] += 1
                summary["extra_matrix_runs"].append({"check": tag, "status": "FAIL", "error": cc_obj.stderr})
                print(f"[EXTRA] {tag:28s} -> FAIL (compile obj rc={cc_obj.returncode})")
                continue
            nm_out = subprocess.check_output([args.llvm_nm, "-u", str(obj_path)], text=True, errors="replace")
            edr_undef_hits = sum(1 for ln in nm_out.splitlines() if "edr_drv_submit_api_sync" in ln)
        rc, out, err, dur = compile_and_run(args.clang, mali_c, pos_dir, bin_path, cflags, {})
        passed = (
            rc == 0
            and "R7_MALI_MDR_SUITE_PASS fd_delta=0" in out
            and (not check_nm_zero or edr_undef_hits == 0)
        )
        rec = {
            "check": tag,
            "status": "PASS" if passed else "FAIL",
            "returncode": rc,
            "edr_undef_hits": edr_undef_hits,
            "duration_sec": round(dur, 3),
            "stdout_line": out.strip().splitlines()[-1] if out.strip() else "",
        }
        summary["extra_matrix_runs"].append(rec)
        summary["counts"]["pass" if passed else "fail"] += 1
        print(f"[EXTRA] {tag:28s} -> {rec['status']} (rc={rc}, edr_undef={edr_undef_hits}, {dur:.2f}s)")
        if not passed:
            all_ok = False
            if err:
                print(err, file=sys.stderr)

    # 3. Strict negative mutations against unpatched baseline git ref
    mut_dir = work_dir / "unpatched_mutation"
    mut_dir.mkdir(parents=True, exist_ok=True)
    mut_cflags = ["-O1", "-g", "-Wall", "-Wextra", "-pthread"]
    for suite in SUITES:
        inc_code = suite["gen"](repo_root, args.unpatched_git_ref)
        (mut_dir / suite["inc_name"]).write_text(inc_code, encoding="utf-8")
        c_src = repo_root / suite["c_file"]
        bin_path = mut_dir / f"{suite['id']}_mut"
        rc, out, err, dur = compile_and_run(args.clang, c_src, mut_dir, bin_path, mut_cflags, {})
        hit_tags = sorted(set(re.findall(r"^\[FAIL\]\s+([A-Z0-9_]+):", err, flags=re.MULTILINE)))
        expected_tags = suite["expected_mutation_tags"]
        missing_tags = [t for t in expected_tags if t not in hit_tags]
        has_fail_summary = suite["fail_prefix"] in out
        passed = (rc == EXPECTED_MUTATION_RC) and has_fail_summary and (len(missing_tags) == 0)
        rec = {
            "suite": suite["id"],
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
            f"[MUT] {suite['id']:14s} vs {args.unpatched_git_ref[:10]} -> {rec['status']} "
            f"(rc={rc}/42, hits={len(hit_tags)}, missing={len(missing_tags)}, {dur:.2f}s)"
        )
        if not passed:
            all_ok = False
            print(f"  missing_tags={missing_tags}\n  out={out}\n  err={err}", file=sys.stderr)

    # Also verify negative mutation link-time failure for r7_mali_mdr when TEST_STRICT_NO_EDR_DEF=1
    mali_mut_link = subprocess.run(
        [
            args.clang, "-std=gnu11", f"-I{mut_dir}", str(mali_c),
            "-o", str(mut_dir / "r7_mali_strict_mut_should_fail"),
            "-O1", "-pthread", "-DTEST_STRICT_NO_EDR_DEF=1",
        ],
        capture_output=True, text=True,
    )
    link_mut_passed = (
        mali_mut_link.returncode != 0
        and "edr_drv_submit_api_sync" in (mali_mut_link.stderr + mali_mut_link.stdout)
    )
    summary["negative_mutations"].append({
        "suite": "r7_mali_mdr_link_undef_proof",
        "baseline_ref": args.unpatched_git_ref,
        "status": "PASS" if link_mut_passed else "FAIL",
        "link_rc": mali_mut_link.returncode,
        "mentions_edr_drv_submit_api_sync": "edr_drv_submit_api_sync" in (mali_mut_link.stderr + mali_mut_link.stdout),
    })
    summary["counts"]["pass" if link_mut_passed else "fail"] += 1
    print(f"[MUT] r7_mali_link   vs {args.unpatched_git_ref[:10]} -> {'PASS' if link_mut_passed else 'FAIL'} (link_rc={mali_mut_link.returncode}, undef=edr_drv_submit_api_sync)")
    if not link_mut_passed:
        all_ok = False

    summary["overall"] = "PASS" if all_ok else "FAIL"
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    print(
        f"=== R7 HOST 3-MODE SUMMARY: overall={summary['overall']} "
        f"pass={summary['counts']['pass']} fail={summary['counts']['fail']} skip={summary['counts']['skip']} ==="
    )
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
