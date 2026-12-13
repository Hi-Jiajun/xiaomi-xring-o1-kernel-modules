#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compile and execute verbatim rlm_domain.h / rlm_domain.c txpowerctrl slices
under 4 host modes (Normal, ASan+UBSan+LSan+array-bounds+local-bounds, TSan,
FORTIFY=3) plus kernel-equivalent -fsanitize-trap=undefined and -O0/-O2.
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True


def find_line(lines: list[str], prefix: str, start_from: int = 1) -> int:
    for idx in range(start_from - 1, len(lines)):
        if lines[idx].startswith(prefix):
            return idx + 1
    raise SystemExit(f"Cannot locate prefix {prefix!r} from line {start_from}")


def find_fn_def(lines: list[str], prefix: str) -> int:
    for idx, ln in enumerate(lines):
        if ln.startswith(prefix):
            for k in range(idx, min(idx + 12, len(lines))):
                if ";" in lines[k]:
                    break
                if "{" in lines[k]:
                    return idx + 1
    raise SystemExit(f"Cannot locate function definition for {prefix!r}")


def find_block_end(lines: list[str], start_line: int) -> int:
    seen = False
    for idx in range(start_line - 1, len(lines)):
        ln = lines[idx]
        if "{" in ln:
            seen = True
        if seen and ln.startswith("}"):
            return idx + 1
    raise SystemExit(f"Cannot locate closing brace for block starting at line {start_line}")


def slice_inc(lines: list[str], start_line: int, end_line: int, rel_name: str) -> str:
    return f'#line {start_line} "{rel_name}"\n' + "\n".join(lines[start_line - 1:end_line]) + "\n"


def generate_slices(repo: Path, gen_dir: Path) -> None:
    gen4m = repo / "xring-modules/drivers/connectivity/wlan/core/gen4m"
    h_lines = (gen4m / "include/mgmt/rlm_domain.h").read_text(encoding="latin1").splitlines()
    c_lines = (gen4m / "mgmt/rlm_domain.c").read_text(encoding="latin1").splitlines()

    # rlm_domain.h: TX power control macros/enums + TX_PWR_CTRL_CHANNEL_SETTING + TX_PWR_CTRL_ELEMENT
    h_s1 = find_line(h_lines, "#define MAX_TX_PWR_CTRL_ELEMENT_NAME_SIZE")
    h_el = find_line(h_lines, "struct TX_PWR_CTRL_ELEMENT {", h_s1)
    h_e1 = find_block_end(h_lines, h_el)
    h_s2 = find_line(h_lines, "enum ENUM_PWR_CFG_RATE_TAG {", h_e1)
    h_e2 = find_block_end(h_lines, h_s2)

    hdr_inc = (
        slice_inc(h_lines, h_s1, h_e1, "include/mgmt/rlm_domain.h")
        + slice_inc(h_lines, h_s2, h_e2, "include/mgmt/rlm_domain.h")
    )

    # rlm_domain.c: verbatim default table & parser/applier/lifecycle functions
    def fn_slice(prefix: str) -> str:
        s = find_fn_def(c_lines, prefix)
        e = find_block_end(c_lines, s)
        return slice_inc(c_lines, s, e, "mgmt/rlm_domain.c")

    c_def_s = find_line(c_lines, "char *g_au1TxPwrDefaultSetting[] = {")
    c_def_e = find_block_end(c_lines, c_def_s)

    c_inc = (
        slice_inc(c_lines, c_def_s, c_def_e, "mgmt/rlm_domain.c")
        + fn_slice("char *txPwrGetString(")
        + fn_slice("uint32_t txPwrParseNumber(")
        + fn_slice("int32_t txPwrOnPreParseAppendTag(")
        + fn_slice("int32_t txPwrParseAppendTag(")
        + fn_slice("void txPwrOperate(")
        + fn_slice("uint32_t txPwrArbitrator(")
        + fn_slice("uint32_t txPwrApplyOneSetting(")
        + fn_slice("uint32_t txPwrCfgParsingRateTag(")
        + fn_slice("static void txPwrCtrlSetAllRatePwrLimit(")
        + fn_slice("static void txPwrCtrlSetSingleRatePwrLimit(")
        + fn_slice("struct TX_PWR_CTRL_ELEMENT *txPwrCtrlStringToStruct(")
        + fn_slice("int txPwrCtrlListSize(")
        + fn_slice("void txPwrCtrlShowList(")
        + fn_slice("void _txPwrCtrlDeleteElement(")
        + fn_slice("void txPwrCtrlDeleteElement(")
        + fn_slice("struct TX_PWR_CTRL_ELEMENT *_txPwrCtrlFindElement(")
        + fn_slice("struct TX_PWR_CTRL_ELEMENT *txPwrCtrlFindElement(")
        + fn_slice("void txPwrCtrlAddElement(")
        + fn_slice("void txPwrCtrlFileBufToList(")
        + fn_slice("void txPwrCtrlGlobalVariableToList(")
        + fn_slice("void txPwrCtrlCfgFileToList(")
        + fn_slice("void txPwrCtrlUninit(")
    )

    gen_dir.mkdir(parents=True, exist_ok=True)
    (gen_dir / "real_rlm_hdr.inc").write_text(hdr_inc, encoding="latin1")
    (gen_dir / "real_rlm_funcs.inc").write_text(c_inc, encoding="latin1")


def main() -> int:
    ap = argparse.ArgumentParser(description="Run real-source MT6639 txpowerctrl 4-mode + trap tests.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--work-dir", required=True, help="Scratch dir on NVMe (never /tmp or /dev/shm).")
    ap.add_argument("--cc", default=shutil.which("clang") or "clang")
    ap.add_argument("--txpwr-cfg", action="append", default=[], help="Real txpowerctrl.cfg path(s).")
    args = ap.parse_args()

    work = Path(args.work_dir).resolve()
    if str(work).startswith(("/tmp/", "/dev/shm/")) or str(work) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to write scratch files to /tmp or /dev/shm.")

    repo = Path(args.repo_root).resolve()
    gen_dir = work / "gen_inc"
    bin_dir = work / "bin"
    bin_dir.mkdir(parents=True, exist_ok=True)
    generate_slices(repo, gen_dir)

    harness = repo / "tests/host/test_mt6639_real_txpwr_ubsan.c"
    common = [
        "-std=gnu11", "-funsigned-char", "-fstrict-flex-arrays=3",
        "-Wall", "-Wextra", "-Wno-pointer-sign", "-Wno-format",
        "-Wno-unused-function", "-Wno-unused-parameter",
        f"-I{gen_dir}", "-pthread",
    ]
    modes = [
        ("t_norm_o2", ["-O2"]),
        ("t_asan_ubsan_o2", ["-O2", "-g", "-fsanitize=address,undefined,array-bounds,local-bounds", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]),
        ("t_asan_ubsan_o0", ["-O0", "-g", "-fsanitize=address,undefined,array-bounds,local-bounds", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]),
        ("t_ubsan_trap_o2", ["-O2", "-g", "-fsanitize=array-bounds,local-bounds", "-fsanitize-trap=undefined"]),
        ("t_tsan", ["-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer"]),
        ("t_fortify3", ["-O2", "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=3"]),
    ]

    cfgs = args.txpwr_cfg if args.txpwr_cfg else [""]
    all_ok = True
    for mname, flags in modes:
        exe = bin_dir / mname
        comp = subprocess.run(
            [args.cc, *common, *flags, str(harness), "-o", str(exe)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        if comp.returncode != 0:
            print(f"[FAIL] compile {mname} rc={comp.returncode}\n{comp.stdout}", file=sys.stderr)
            return 1
        for cfg in cfgs:
            rcmd = [str(exe)]
            label = "synthetic"
            if cfg:
                rcmd.extend(["--txpwr-cfg", str(Path(cfg).resolve())])
                label = Path(cfg).name
            proc = subprocess.run(rcmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)
            ok = (proc.returncode == 0) and ("failed=0" in proc.stdout)
            all_ok &= ok
            print(f"[{'PASS' if ok else 'FAIL'}][{mname}][{label}] rc={proc.returncode} {proc.stdout.strip()}")
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
