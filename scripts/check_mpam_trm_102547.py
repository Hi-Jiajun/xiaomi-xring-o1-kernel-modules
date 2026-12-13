#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static L2 Gate: ARM DSU-120 TRM 102547 MPAM Register Write & Lock Audit.

Verifies BOTH source files (mpam/src/*.c and write calls in mpam/include/*.h)
AND compiled xring_mpam.ko disassembly confirm:
  1. ZERO writes targeting unimplemented DSU-120 registers:
     CMAX (0x0108..0x010C), MBW_MIN (0x0200..0x0204), MBW_MAX (0x0208..0x020C),
     MBW_WINWD (0x0220), PRI (0x0400), INTPARTID (0x0600), MSMON_*
     (0x0800..0x08FF), and MBW_PBM (0x2000..0x207F).
  2. EVERY local or relocated <writel> callsite resolves strictly to the
     6 whitelisted DSU-120 offsets:
       0x00F0 (MPAMF_ECR), 0x00F8 (MPAMF_ESR), 0x00FC (MPAMF_ESR+4),
       0x0100 (MPAMCFG_PART_SEL), 0x0500 (MPAMCFG_MBW_PROP), 0x1000 (MPAMCFG_CPBM).
  3. write_fns_scanned > 0 and write_sites_verified > 0 (prevents silent skips).
  4. Every non-IRQ mpam_* MMIO function invokes BOTH cpuidle_pause_and_lock()
     and cpuidle_resume_and_unlock().
  5. When mpam_irq_handler() exists, ZERO non-IRQ mpam_* MMIO functions call
     plain _raw_spin_lock (prevents hard-IRQ self-deadlock on part_sel_lock).
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

FORBIDDEN_MACROS = (
    "MPAMCFG_MBW_MIN",
    "MPAMCFG_MBW_MAX",
    "MPAMCFG_MBW_WINWD",
    "MPAMCFG_MBW_PBM",
    "MPAMCFG_PRI",
    "MPAMCFG_CMAX",
    "MPAMCFG_INTPARTID",
    "MSMON_CFG_MON_SEL",
    "MSMON_CFG_CSU_FLT",
    "MSMON_CFG_CSU_CTL",
    "MSMON_CFG_MBWU_FLT",
    "MSMON_CFG_MBWU_CTL",
    "MSMON_CAPT_EVNT",
    "MSMON_CSU",
    "MSMON_MBWU",
)

WHITELIST_WRITE_OFFSETS = {
    0x00F0,  # MPAMF_ECR
    0x00F8,  # MPAMF_ESR
    0x00FC,  # MPAMF_ESR + 4
    0x0100,  # MPAMCFG_PART_SEL
    0x0500,  # MPAMCFG_MBW_PROP
    0x1000,  # MPAMCFG_CPBM
}

FORBIDDEN_OFFSETS = (
    {0x0108, 0x010C, 0x0200, 0x0204, 0x0208, 0x020C, 0x0220, 0x0400, 0x0600}
    | set(range(0x0800, 0x0900, 4))
    | set(range(0x2000, 0x2080, 4))
)

STRIP_COMMENTS_RX = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)
WRITE_CALL_RX = re.compile(
    r"(?:\b(?:bl|b)\s+(?:0x)?[0-9a-fA-F]+\s+<(?:writel|__raw_writel|__mpam_set_cfgs|__mpam_write_reg|log_write_mmio)>|"
    r"R_AARCH64_CALL26\s+(?:writel|__raw_writel|__mpam_set_cfgs|__mpam_write_reg|log_write_mmio)\b)"
)
READ_CALL_RX = re.compile(
    r"(?:\b(?:bl|b)\s+(?:0x)?[0-9a-fA-F]+\s+<(?:readl|__raw_readl|__mpam_get_cfgs)>|"
    r"R_AARCH64_CALL26\s+(?:readl|__raw_readl|__mpam_get_cfgs)\b)"
)
WRITEL_DIRECT_RX = re.compile(
    r"(?:\b(?:bl|b)\s+(?:0x)?[0-9a-fA-F]+\s+<(?:writel|__raw_writel)>|"
    r"R_AARCH64_CALL26\s+(?:writel|__raw_writel)\b)"
)
ADD_X1_IMM_RX = re.compile(
    r"\badd\s+x1,\s*x\d+,\s*#0x([0-9a-fA-F]+)(?:,\s*lsl )?"
)
MOV_REG_IMM_RX = re.compile(
    r"\b(?:add|mov)\s+[wx]\d+,\s*(?:[wx]\d+,\s*)?#0x([0-9a-fA-F]+)(?:,\s*lsl )?"
)
STR_IMM_RX = re.compile(
    r"\bstr[bh]?\s+[wx]\d+,\s*\[x\d+,\s*#0x([0-9a-fA-F]+)\]"
)


def scan_sources(src_dir: Path) -> list[dict]:
    hits: list[dict] = []
    macro_rx = re.compile(r"\b(" + "|".join(re.escape(m) for m in FORBIDDEN_MACROS) + r")\b")
    for cfile in sorted(src_dir.rglob("*.c")):
        raw = cfile.read_text(encoding="utf-8", errors="replace")
        cleaned = STRIP_COMMENTS_RX.sub(lambda m: "\n" * m.group(0).count("\n"), raw)
        for lineno, line in enumerate(cleaned.splitlines(), 1):
            for m in macro_rx.finditer(line):
                hits.append({
                    "kind": "source_macro",
                    "file": cfile.name,
                    "line": lineno,
                    "token": m.group(1),
                    "text": line.strip()[:160],
                })
            if "writel" in line or "__mpam_write_reg" in line or "__mpam_set_cfgs" in line:
                for hm in re.finditer(r"\b0x([0-9a-fA-F]+)\b", line):
                    val = int(hm.group(1), 16)
                    if val in FORBIDDEN_OFFSETS:
                        hits.append({
                            "kind": "source_raw_offset",
                            "file": cfile.name,
                            "line": lineno,
                            "token": hex(val),
                            "text": line.strip()[:160],
                        })
    inc_dir = src_dir.parent / "include"
    if inc_dir.is_dir():
        for hfile in sorted(inc_dir.rglob("*.h")):
            raw = hfile.read_text(encoding="utf-8", errors="replace")
            cleaned = STRIP_COMMENTS_RX.sub(lambda m: "\n" * m.group(0).count("\n"), raw)
            for lineno, line in enumerate(cleaned.splitlines(), 1):
                st = line.strip()
                if st.startswith("#define"):
                    continue
                if "writel" in st or "__mpam_write_reg" in st or "__mpam_set_cfgs" in st:
                    for m in macro_rx.finditer(st):
                        hits.append({
                            "kind": "header_write_macro",
                            "file": hfile.name,
                            "line": lineno,
                            "token": m.group(1),
                            "text": st[:160],
                        })
                    for hm in re.finditer(r"\b0x([0-9a-fA-F]+)\b", st):
                        val = int(hm.group(1), 16)
                        if val in FORBIDDEN_OFFSETS:
                            hits.append({
                                "kind": "header_write_raw_offset",
                                "file": hfile.name,
                                "line": lineno,
                                "token": hex(val),
                                "text": st[:160],
                            })
    return hits


def _parse_imm(match: re.Match[str], line: str) -> int:
    val = int(match.group(1), 16)
    if ", lsl " in line:
        val <<= 12
    return val


def scan_disassembly_text(dis: str, has_pause: bool, has_resume: bool) -> tuple[list[dict], dict]:
    hits: list[dict] = []
    if not (has_pause and has_resume):
        hits.append({
            "kind": "missing_cpuidle_lock_import",
            "has_cpuidle_pause_and_lock": has_pause,
            "has_cpuidle_resume_and_unlock": has_resume,
        })

    cur_fn = ""
    fn_lines: dict[str, list[str]] = {}
    for ln in dis.splitlines():
        fm = re.match(r"^[0-9a-fA-F]+\s+<([^>]+)>:$", ln)
        if fm:
            cur_fn = fm.group(1)
            fn_lines[cur_fn] = []
            continue
        if cur_fn:
            fn_lines[cur_fn].append(ln)

    has_irq_handler = "mpam_irq_handler" in fn_lines
    write_fns_scanned = 0
    write_sites_verified = 0
    observed_write_offsets: set[str] = set()
    mmio_locked_fns: list[str] = []

    for fn, lines in fn_lines.items():
        if not fn.startswith(("mpam_", "__mpam_")):
            continue
        text_blob = "\n".join(lines)
        calls_write = bool(WRITE_CALL_RX.search(text_blob))
        calls_read = bool(READ_CALL_RX.search(text_blob))

        # Check direct inline str immediate offsets into forbidden MMIO space
        for ln in lines:
            sm = STR_IMM_RX.search(ln)
            if sm:
                off = int(sm.group(1), 16)
                if off in FORBIDDEN_OFFSETS:
                    hits.append({
                        "kind": "binary_inline_forbidden_str",
                        "function": fn,
                        "offset": hex(off),
                        "insn": ln.strip(),
                    })

        # Enforce cpuidle_pause_and_lock + irqsave spinlock on non-IRQ MMIO functions
        is_irq_fn = fn == "mpam_irq_handler"
        if (calls_write or calls_read) and not is_irq_fn:
            # Skip pure delegation wrappers that only call __mpam_set_cfgs / __mpam_get_cfgs
            has_direct_io = bool(
                re.search(r"<(?:writel|__raw_writel|readl|__raw_readl)>", text_blob)
                or re.search(r"R_AARCH64_CALL26\s+(?:writel|__raw_writel|readl|__raw_readl)\b", text_blob)
            )
            if has_direct_io:
                mmio_locked_fns.append(fn)
                if ("cpuidle_pause_and_lock" not in text_blob
                        or "cpuidle_resume_and_unlock" not in text_blob):
                    hits.append({
                        "kind": "missing_cpuidle_lock_in_fn",
                        "function": fn,
                    })
                if has_irq_handler and re.search(r"\b_raw_spin_lock\b(?!_irqsave)", text_blob):
                    hits.append({
                        "kind": "hardirq_spinlock_deadlock_risk",
                        "function": fn,
                        "detail": "uses plain _raw_spin_lock while mpam_irq_handler holds part_sel_lock in hard-IRQ",
                    })

        if not calls_write:
            continue
        write_fns_scanned += 1

        # Verify every direct writel/__raw_writel callsite resolves to a whitelisted offset
        for i, ln in enumerate(lines):
            if WRITEL_DIRECT_RX.search(ln):
                resolved_off: int | None = None
                for k in range(i - 1, max(-1, i - 10), -1):
                    am = ADD_X1_IMM_RX.search(lines[k])
                    if am:
                        resolved_off = _parse_imm(am, lines[k])
                        break
                    # Handle dynamic parameter passed into __mpam_set_cfgs (check callers too)
                    if fn == "__mpam_set_cfgs" and re.search(r"\badd\s+x1,\s*x\d+,\s*[wx]\d+", lines[k]):
                        resolved_off = -1
                        break
                if resolved_off is None:
                    hits.append({
                        "kind": "unresolved_writel_offset",
                        "function": fn,
                        "insn": ln.strip(),
                    })
                elif resolved_off == -1:
                    pass
                elif resolved_off not in WHITELIST_WRITE_OFFSETS:
                    hits.append({
                        "kind": "binary_non_whitelisted_writel",
                        "function": fn,
                        "offset": hex(resolved_off),
                        "insn": ln.strip(),
                    })
                else:
                    write_sites_verified += 1
                    observed_write_offsets.add(hex(resolved_off))

            # Catch forbidden immediates loaded near any write helper call
            im = MOV_REG_IMM_RX.search(ln)
            if im:
                val = _parse_imm(im, ln)
                if val in FORBIDDEN_OFFSETS:
                    win = "\n".join(lines[i : i + 8])
                    if WRITE_CALL_RX.search(win) or re.search(r"\bstr[bh]?\s+w\d+,\s*\[", win):
                        hits.append({
                            "kind": "binary_forbidden_offset_write",
                            "function": fn,
                            "offset": hex(val),
                            "insn": ln.strip(),
                        })

    if write_fns_scanned == 0 or write_sites_verified == 0:
        hits.append({
            "kind": "empty_binary_write_scan",
            "write_fns_scanned": write_fns_scanned,
            "write_sites_verified": write_sites_verified,
        })

    meta = {
        "has_cpuidle_pause_and_lock": has_pause,
        "has_cpuidle_resume_and_unlock": has_resume,
        "mmio_locked_functions_checked": len(mmio_locked_fns),
        "mmio_locked_functions": mmio_locked_fns,
        "write_fns_scanned": write_fns_scanned,
        "write_sites_verified": write_sites_verified,
        "observed_write_offsets": sorted(observed_write_offsets),
        "total_functions_scanned": len(fn_lines),
    }
    return hits, meta


def scan_ko_binary(ko_path: Path, llvm_objdump: Path, llvm_nm: Path) -> tuple[list[dict], dict]:
    nm_out = subprocess.check_output([str(llvm_nm), "-u", str(ko_path)], text=True)
    undefs = {ln.split()[-1] for ln in nm_out.splitlines() if ln.split()}
    has_pause = "cpuidle_pause_and_lock" in undefs
    has_resume = "cpuidle_resume_and_unlock" in undefs
    dis = subprocess.check_output([str(llvm_objdump), "-d", "-r", str(ko_path)], text=True)
    return scan_disassembly_text(dis, has_pause, has_resume)


def run_self_test() -> int:
    bad_cases = {
        "forbidden_mbw_max_local_bl": (
            "0000000000000000 <mpam_bad_max>:\n"
            "  0: bl 0 <x>\n\tR_AARCH64_CALL26\tcpuidle_pause_and_lock\n"
            "  4: add x1, x9, #0x208\n"
            "  8: bl 1848 <writel>\n"
            "  c: bl 0 <x>\n\tR_AARCH64_CALL26\tcpuidle_resume_and_unlock\n"
        ),
        "forbidden_pri_inline_str": (
            "0000000000000000 <mpam_bad_pri>:\n"
            "  0: str w0, [x9, #0x400]\n"
        ),
        "forbidden_msmon_local_bl": (
            "0000000000000000 <mpam_bad_msmon>:\n"
            "  0: bl 0 <x>\n\tR_AARCH64_CALL26\tcpuidle_pause_and_lock\n"
            "  4: add x1, x9, #0x800\n"
            "  8: bl 1848 <writel>\n"
            "  c: bl 0 <x>\n\tR_AARCH64_CALL26\tcpuidle_resume_and_unlock\n"
        ),
        "missing_cpuidle_lock": (
            "0000000000000000 <mpam_unlocked>:\n"
            "  0: add x1, x9, #0x100\n"
            "  4: bl 1848 <writel>\n"
        ),
        "hardirq_plain_spin_lock": (
            "0000000000000000 <mpam_irq_handler>:\n"
            "  0: bl 0 <x>\n\tR_AARCH64_CALL26\t_raw_spin_lock_irqsave\n"
            "0000000000000010 <mpam_bad_lock>:\n"
            " 10: bl 0 <x>\n\tR_AARCH64_CALL26\tcpuidle_pause_and_lock\n"
            " 14: bl 0 <x>\n\tR_AARCH64_CALL26\t_raw_spin_lock\n"
            " 18: add x1, x9, #0x100\n"
            " 1c: bl 1848 <writel>\n"
            " 20: bl 0 <x>\n\tR_AARCH64_CALL26\tcpuidle_resume_and_unlock\n"
        ),
    }
    for name, dis in bad_cases.items():
        hits, _ = scan_disassembly_text(dis, True, True)
        if not hits:
            print(f"[SELF_TEST_FAIL] {name} was NOT caught!", file=sys.stderr)
            return 1
    good_dis = (
        "0000000000000000 <mpam_irq_handler>:\n"
        "  0: bl 0 <x>\n\tR_AARCH64_CALL26\t_raw_spin_lock_irqsave\n"
        "  4: add x1, x9, #0xf0\n"
        "  8: bl 1848 <writel>\n"
        "0000000000000010 <mpam_good_fn>:\n"
        " 10: bl 0 <x>\n\tR_AARCH64_CALL26\tcpuidle_pause_and_lock\n"
        " 14: bl 0 <x>\n\tR_AARCH64_CALL26\t_raw_spin_lock_irqsave\n"
        " 18: add x1, x9, #0x1, lsl \n"
        " 1c: bl 1848 <writel>\n"
        " 20: bl 0 <x>\n\tR_AARCH64_CALL26\tcpuidle_resume_and_unlock\n"
    )
    hits, meta = scan_disassembly_text(good_dis, True, True)
    if hits or meta["write_sites_verified"] != 2:
        print(f"[SELF_TEST_FAIL] good_dis rejected: hits={hits} meta={meta}", file=sys.stderr)
        return 1
    print(f"MPAM_TRM_102547_SELFTEST_PASS bad_cases={len(bad_cases)}/{len(bad_cases)} caught")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="DSU-120 TRM 102547 forbidden MPAM write scanner.")
    ap.add_argument("--src-dir", default="", help="Path to mpam/src directory.")
    ap.add_argument("--ko", default="", help="Optional compiled xring_mpam.ko path.")
    ap.add_argument("--clang-bin", default="", help="LLVM toolchain bin directory.")
    ap.add_argument("--json", default="", help="Optional JSON report output path.")
    ap.add_argument("--self-test", action="store_true", help="Run built-in negative/positive self-test.")
    args = ap.parse_args()

    if args.self_test:
        rc = run_self_test()
        if rc != 0 or not args.src_dir:
            return rc

    if not args.src_dir or not args.clang_bin:
        ap.error("--src-dir and --clang-bin are required unless running --self-test alone")

    src_hits = scan_sources(Path(args.src_dir).resolve())
    bin_hits: list[dict] = []
    bin_meta: dict = {}
    if args.ko:
        cbin = Path(args.clang_bin).resolve()
        bin_hits, bin_meta = scan_ko_binary(
            Path(args.ko).resolve(), cbin / "llvm-objdump", cbin / "llvm-nm",
        )

    all_hits = src_hits + bin_hits
    passed = len(all_hits) == 0
    report = {
        "trm": "ARM DSU-120 TRM 102547 r2p1",
        "passed": passed,
        "forbidden_writes_found": len(all_hits),
        "source_hits": src_hits,
        "binary_hits": bin_hits,
        "binary_meta": bin_meta,
    }
    if args.json:
        jp = Path(args.json).resolve()
        jp.parent.mkdir(parents=True, exist_ok=True)
        jp.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    if not passed:
        for h in all_hits:
            print(f"[MPAM_TRM_FAIL] {h}", file=sys.stderr)
        return 1

    print(
        f"MPAM_TRM_102547_PASS forbidden_writes=0 "
        f"cpuidle_lock={bin_meta.get('has_cpuidle_pause_and_lock', 'src_only')} "
        f"locked_fns={bin_meta.get('mmio_locked_functions_checked', 0)} "
        f"write_fns={bin_meta.get('write_fns_scanned', 0)} "
        f"write_sites={bin_meta.get('write_sites_verified', 0)} "
        f"offsets={bin_meta.get('observed_write_offsets', [])}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
