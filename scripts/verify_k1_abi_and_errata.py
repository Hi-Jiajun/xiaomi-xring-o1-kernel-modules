#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Verify K-1 Linux 6.18.32-4k zero-KMI-drift, pahole struct layout parity,
and BBML2 / rodata_full disassembly invariants.
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True


def load_symvers(path: Path) -> dict[str, tuple[str, str, str]]:
    out: dict[str, tuple[str, str, str]] = {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        cols = line.split("\t")
        if len(cols) >= 3 and cols[0].startswith("0x"):
            crc = cols[0].lower()
            sym = cols[1]
            owner = cols[2].strip()
            exp_type = cols[3].strip() if len(cols) >= 4 else ""
            out[sym] = (crc, owner, exp_type)
    return out


def compare_symvers(label: str, ref_path: Path, k1_syms: dict[str, tuple[str, str, str]]) -> dict:
    ref = load_symvers(ref_path)
    missing = []
    crc_mismatch = []
    for sym, (rcrc, rowner, _rtype) in ref.items():
        if sym not in k1_syms:
            missing.append(sym)
        elif k1_syms[sym][0] != rcrc:
            crc_mismatch.append({"symbol": sym, "ref_crc": rcrc, "k1_crc": k1_syms[sym][0], "owner": rowner})
    return {
        "label": label,
        "ref_count": len(ref),
        "matched": len(ref) - len(missing) - len(crc_mismatch),
        "missing_count": len(missing),
        "crc_mismatch_count": len(crc_mismatch),
        "missing_sample": missing[:20],
        "crc_mismatch_sample": crc_mismatch[:20],
        "passed": len(missing) == 0 and len(crc_mismatch) == 0,
    }


def extract_pahole_summary(vmlinux: Path, struct_name: str) -> dict:
    proc = subprocess.run(["pahole", "-C", struct_name, str(vmlinux)], capture_output=True, text=True, check=True)
    txt = proc.stdout
    m_sz = re.search(r"/\*\s*size:\s*(\d+),", txt)
    size = int(m_sz.group(1)) if m_sz else -1
    fields = {}
    for ln in txt.splitlines():
        m = re.search(r"(\w+)(?:\[[^\]]*\])?;\s*/\*\s*(\d+)\s+(\d+)\s*\*/", ln)
        if m:
            fields[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    return {"struct": struct_name, "size": size, "field_count": len(fields), "fields": fields, "raw_head": txt.splitlines()[:12]}


def compare_pahole_structs(ref_vmlinux: Path, k1_vmlinux: Path, struct_names: list[str]) -> list[dict]:
    results = []
    for s in struct_names:
        r = extract_pahole_summary(ref_vmlinux, s)
        k = extract_pahole_summary(k1_vmlinux, s)
        diffs = []
        if r["size"] != k["size"]:
            diffs.append(f"size {r['size']} -> {k['size']}")
        for fname, (roff, rsz) in r["fields"].items():
            if fname.startswith(("android_kabi_reserved", "__kabi_reserved")):
                continue
            if fname not in k["fields"]:
                diffs.append(f"{fname}: MISSING in K-1 (was {roff}/{rsz})")
            elif k["fields"][fname] != (roff, rsz):
                diffs.append(f"{fname}: {roff}/{rsz} -> {k['fields'][fname][0]}/{k['fields'][fname][1]}")
        results.append({
            "struct": s,
            "ref_size": r["size"],
            "k1_size": k["size"],
            "diffs": diffs,
            "passed": len(diffs) == 0 and r["size"] > 0,
        })
    return results


def check_rodata_full_init_zero(llvm_objdump: Path, pageattr_o: Path) -> tuple[bool, str]:
    """Verify rodata_full symbol exists in pageattr.o and its compiled initial byte is 0x00."""
    out_sym = subprocess.check_output([str(llvm_objdump), "-t", str(pageattr_o)], text=True)
    sym_sec = ""
    sym_off = -1
    for ln in out_sym.splitlines():
        parts = ln.split()
        if parts and parts[-1] == "rodata_full":
            sym_off = int(parts[0], 16)
            for tok in parts[1:-1]:
                if tok.startswith("."):
                    sym_sec = tok
                    break
            break
    if not sym_sec or sym_off < 0:
        return False, "symbol_missing"
    if sym_sec == ".bss":
        return True, f"section={sym_sec} off=0x{sym_off:x} val=0x00"

    out_sec = subprocess.check_output(
        [str(llvm_objdump), "-s", "-j", sym_sec, str(pageattr_o)], text=True
    )
    # Parse hex dump lines: " 0000 00000000 ..."
    data = bytearray()
    for ln in out_sec.splitlines():
        m = re.match(r"^\s*([0-9a-fA-F]+)\s+((?:[0-9a-fA-F]{2,8}\s+)+)", ln)
        if not m:
            continue
        base = int(m.group(1), 16)
        hex_chunks = m.group(2).split()
        raw_bytes = bytes.fromhex("".join(hex_chunks))
        if len(data) < base:
            data.extend(b"\x00" * (base - len(data)))
        data[base : base + len(raw_bytes)] = raw_bytes
    if sym_off >= len(data):
        return False, f"section={sym_sec} off=0x{sym_off:x} out_of_range(len={len(data)})"
    val = data[sym_off]
    return (val == 0), f"section={sym_sec} off=0x{sym_off:x} val=0x{val:02x}"


def audit_bbml2_disasm(llvm_objdump: Path, k1_bld: Path, expect_uts: str = "6.18.32-4k") -> dict:
    cpufeat_o = k1_bld / "arch/arm64/kernel/cpufeature.o"
    pageattr_o = k1_bld / "arch/arm64/mm/pageattr.o"
    mmu_o = k1_bld / "arch/arm64/mm/mmu.o"
    uts_h = k1_bld / "include/generated/utsrelease.h"

    uts_val = ""
    if uts_h.is_file():
        m = re.search(r'UTS_RELEASE\s+"([^"]+)"', uts_h.read_text(encoding="utf-8", errors="replace"))
        if m:
            uts_val = m.group(1)
    uts_exact = (uts_val == expect_uts)

    out_cpu = subprocess.check_output(
        [str(llvm_objdump), "-d", "--disassemble-symbols=cpu_supports_bbml2_noabort", str(cpufeat_o)],
        text=True,
    )
    # Expect MRS reading ID_AA64MMFR2_EL1 (s3_0_c0_c7_2 or id_aa64mmfr2_el1)
    has_mmfr2_read = ("id_aa64mmfr2_el1" in out_cpu.lower()) or ("s3_0_c0_c7_2" in out_cpu.lower())

    rodata_zero, rodata_detail = check_rodata_full_init_zero(llvm_objdump, pageattr_o)
    out_mmu = subprocess.check_output(
        [str(llvm_objdump), "-d", "--disassemble-symbols=map_mem", str(mmu_o)], text=True
    )

    return {
        "uts_release": uts_val,
        "uts_exact_match": uts_exact,
        "cpufeature_reads_id_aa64mmfr2_el1": has_mmfr2_read,
        "pageattr_rodata_full_init_zero": rodata_zero,
        "pageattr_rodata_full_detail": rodata_detail,
        "cpufeature_insn_count": len([l for l in out_cpu.splitlines() if re.match(r"^\s*[0-9a-f]+:", l)]),
        "mmu_map_mem_insn_count": len([l for l in out_mmu.splitlines() if re.match(r"^\s*[0-9a-f]+:", l)]),
        "passed": uts_exact and has_mmfr2_read and rodata_zero,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify K-1 KMI zero-drift, pahole parity, and BBML2 disasm.")
    ap.add_argument("--k1-bld", required=True, help="K-1 Pass-1 build directory.")
    ap.add_argument("--ref-vmlinux", required=True, help="Baseline DWARF vmlinux for pahole layout diff.")
    ap.add_argument("--llvm-objdump", default="llvm-objdump", help="Path to llvm-objdump.")
    ap.add_argument("--baseline", action="append", required=True, help="<label>=<symvers_path> (repeatable).")
    ap.add_argument("--out-json", required=True, help="Output JSON report path.")
    ap.add_argument("--out-md", required=True, help="Output Markdown report path.")
    args = ap.parse_args()

    k1_bld = Path(args.k1_bld).resolve()
    k1_symvers_path = k1_bld / "Module.symvers"
    k1_vmlinux = k1_bld / "vmlinux"
    k1_syms = load_symvers(k1_symvers_path)

    sym_checks = []
    for spec in args.baseline:
        label, path_s = spec.split("=", 1)
        sym_checks.append(compare_symvers(label, Path(path_s).resolve(), k1_syms))

    pahole_checks = compare_pahole_structs(
        Path(args.ref_vmlinux).resolve(),
        k1_vmlinux,
        ["sk_buff", "skb_ext", "task_struct", "net", "netns_nf"],
    )
    disasm_check = audit_bbml2_disasm(Path(args.llvm_objdump), k1_bld)

    all_pass = (
        all(c["passed"] for c in sym_checks)
        and all(c["passed"] for c in pahole_checks)
        and disasm_check["passed"]
    )

    report = {
        "passed": all_pass,
        "k1_total_exports": len(k1_syms),
        "symvers_comparisons": sym_checks,
        "pahole_struct_parity": pahole_checks,
        "bbml2_disasm_audit": disasm_check,
    }
    Path(args.out_json).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out_json).write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    md = ["# K-1 Zero-KMI-Drift, Struct Layout & BBML2 Disassembly Verification Report\n"]
    md.append(f"- K-1 `Module.symvers` total exported symbols: **{len(k1_syms)}**")
    md.append("\n## 1. KMI Symbol Table Zero-Drift Comparison\n")
    md.append("| Baseline | Ref Symbols | Matched | Missing | CRC Mismatch | Status |")
    md.append("| :--- | ---: | ---: | ---: | ---: | :---: |")
    for c in sym_checks:
        md.append(
            f"| `{c['label']}` | {c['ref_count']} | {c['matched']} | {c['missing_count']} | "
            f"{c['crc_mismatch_count']} | **{'PASS' if c['passed'] else 'FAIL'}** |"
        )
    md.append("\n## 2. DWARF `pahole` Critical Struct Layout Parity\n")
    md.append("| Struct | Baseline Size | K-1 Size | Non-Reserved Offset Diffs | Status |")
    md.append("| :--- | ---: | ---: | :--- | :---: |")
    for p in pahole_checks:
        diff_str = "none (0 bytes)" if not p["diffs"] else "; ".join(p["diffs"][:5])
        md.append(
            f"| `struct {p['struct']}` | {p['ref_size']} B | {p['k1_size']} B | {diff_str} | "
            f"**{'PASS' if p['passed'] else 'FAIL'}** |"
        )
    md.append("\n## 3. BBML2 / `rodata_full` & UTS_RELEASE Disassembly Verification\n")
    md.append(f"- Kernel `UTS_RELEASE`: `{disasm_check['uts_release']}` (exact `6.18.32-4k` match, zero `+`/`-dirty`: **{disasm_check['uts_exact_match']}**)")
    md.append(f"- `cpu_supports_bbml2_noabort` reads `ID_AA64MMFR2_EL1` (BBML3 fast-path): **{disasm_check['cpufeature_reads_id_aa64mmfr2_el1']}** ({disasm_check['cpufeature_insn_count']} insns)")
    md.append(f"- `pageattr.o` `rodata_full` compiled initial byte == `0x00`: **{disasm_check['pageattr_rodata_full_init_zero']}** (`{disasm_check['pageattr_rodata_full_detail']}`)")
    md.append(f"- `mmu.o::map_mem` compiled instructions: **{disasm_check['mmu_map_mem_insn_count']}**")
    md.append(f"\n**OVERALL_VERDICT: {'PASS' if all_pass else 'FAIL'}**\n")
    Path(args.out_md).write_text("\n".join(md), encoding="utf-8")

    print(f"K1_VERIFY_SUMMARY exports={len(k1_syms)} passed={all_pass}")
    return 0 if all_pass else 1


if __name__ == "__main__":
    raise SystemExit(main())
