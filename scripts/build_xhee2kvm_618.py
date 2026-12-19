#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0
"""Reproducible dual-pass (R1 == R2) builder and ELF/ABI/KCFI/CMS gate for
third_party/O1_Xhee2KVM/dijun (xhee2kvm.ko) on Linux 6.18 KMI-5 & KMI-6.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
os.environ["LC_ALL"] = "C"
os.environ["LANG"] = "C"
os.environ["TZ"] = "UTC"

RX_WARN = re.compile(r"(?:^|:\d+:\d+:\s*|\bmodpost:\s*)warning:", re.IGNORECASE | re.MULTILINE)
RX_PEM_PRIV = re.compile(rb"-----BEGIN [A-Z0-9 ]*PRIVATE" + rb" KEY-----")
MODSIG_MARKER = b"~Module signature appended~\n"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def prefix_map_flags(pairs: list[tuple[Path, str]]) -> str:
    """Clang evaluates -f*-prefix-map in LIFO (last-match-wins) order:
    shortest/general prefixes first, longest/specific prefixes last.
    """
    resolved: list[tuple[str, str]] = []
    seen: set[str] = set()
    for p, virt in pairs:
        ps = str(p.resolve())
        if ps not in seen:
            seen.add(ps)
            resolved.append((ps, virt))
    resolved.sort(key=lambda item: (len(item[0]), item[0]))
    flags: list[str] = []
    for ps, virt in resolved:
        flags.append(f"-ffile-prefix-map={ps}={virt}")
        flags.append(f"-fdebug-prefix-map={ps}={virt}")
        flags.append(f"-fmacro-prefix-map={ps}={virt}")
    flags.append("-fno-ident")
    return " ".join(flags)


def parse_symvers(path: Path) -> dict[str, tuple[str, str, str]]:
    out: dict[str, tuple[str, str, str]] = {}
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        cols = ln.split("\t")
        if len(cols) >= 4 and cols[0].startswith("0x"):
            out[cols[1].strip()] = (cols[0].strip().lower(), cols[2].strip(), cols[3].strip())
    return out


def generate_abi_header_from_vmlinux(vmlinux: Path, out_hdr: Path, pahole_bin: str = "pahole") -> dict[str, Any]:
    """Extract struct sizes and key member offsets from target vmlinux BTF/DWARF
    and emit XK_ABI static_assert header for abi-check.c.
    """
    targets: list[tuple[str, list[str]]] = [
        ("task_struct", ["mm", "cpus_ptr", "pid", "tgid"]),
        ("mm_struct", ["mmap_lock"]),
        ("vm_area_struct", ["vm_start", "vm_end", "vm_file"]),
        ("file", ["f_op", "private_data"]),
        ("hrtimer", ["function"]),
        ("miscdevice", ["minor", "name", "fops", "mode"]),
        ("work_struct", ["func"]),
        ("wait_queue_entry", ["func"]),
        ("mutex", ["owner"]),
        ("kref", ["refcount"]),
        ("user_fpsimd_state", ["vregs", "fpsr", "fpcr"]),
    ]

    lines = [
        "/* SPDX-License-Identifier: GPL-2.0 */",
        "/* Auto-generated from target vmlinux BTF/DWARF for abi-check.c */",
        "#ifndef _XK_GENERATED_ABI_H",
        "#define _XK_GENERATED_ABI_H",
        "",
    ]
    recorded: dict[str, Any] = {}
    rx_size = re.compile(r"/\*\s*size:\s*(\d+),")
    rx_member = re.compile(
        r"(?:\(\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)\s*\([^;]*\)"
        r"|\b([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?)"
        r"\s*;\s*/\*\s*(\d+)\s+(\d+)\s*\*/"
    )

    for st_name, wanted_members in targets:
        p = subprocess.run(
            [pahole_bin, "-C", st_name, str(vmlinux)],
            capture_output=True,
            text=True,
            check=True,
        )
        txt = p.stdout
        msz_all = rx_size.findall(txt)
        if not msz_all:
            raise RuntimeError(f"pahole failed to report size for struct {st_name}")
        # pahole prints inner anonymous struct sizes before the outer struct footer;
        # the last /* size: N, ... */ is the target outer struct's true size.
        sz = int(msz_all[-1])
        lines.append(f"XK_ABI_SIZE(struct {st_name}, {sz});")
        entry: dict[str, Any] = {"size": sz, "members": {}}

        found_offsets: dict[str, int] = {}
        for ln in txt.splitlines():
            mm = rx_member.search(ln)
            if mm:
                mkey = mm.group(1) or mm.group(2)
                if mkey and mkey not in found_offsets:
                    found_offsets[mkey] = int(mm.group(3))

        for mname in wanted_members:
            if mname in found_offsets:
                off = found_offsets[mname]
                lines.append(f"XK_ABI_OFF(struct {st_name}, {mname}, {off});")
                entry["members"][mname] = off
        recorded[st_name] = entry

    lines.extend(["", "#endif /* _XK_GENERATED_ABI_H */", ""])
    out_hdr.parent.mkdir(parents=True, exist_ok=True)
    out_hdr.write_text("\n".join(lines), encoding="utf-8")
    return recorded


def parse_ko_elf(ko_path: Path, llvm_nm: Path, llvm_readelf: Path) -> dict[str, Any]:
    blob = ko_path.read_bytes()
    signed = blob.endswith(MODSIG_MARKER)

    # Parse ELF64 section headers directly for .modinfo, __versions, .gnu.linkonce.this_module
    e_shoff = struct.unpack_from("<Q", blob, 40)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", blob, 58)
    shstr_off = struct.unpack_from("<Q", blob, e_shoff + e_shstrndx * e_shentsize + 24)[0]
    shstr_sz = struct.unpack_from("<Q", blob, e_shoff + e_shstrndx * e_shentsize + 32)[0]
    shstr = blob[shstr_off:shstr_off + shstr_sz]

    def get_cstr(buf: bytes, off: int) -> str:
        end = buf.find(b"\x00", off)
        return buf[off:end if end >= 0 else len(buf)].decode("utf-8", errors="replace")

    sections: dict[str, dict[str, int]] = {}
    for idx in range(e_shnum):
        base = e_shoff + idx * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_off, sh_size, sh_link, sh_info, sh_align, sh_entsize = struct.unpack_from(
            "<IIQQQQIIQQ", blob, base
        )
        name = get_cstr(shstr, sh_name)
        sections[name] = {
            "type": sh_type,
            "flags": sh_flags,
            "offset": sh_off,
            "size": sh_size,
            "align": sh_align,
        }

    modinfo: dict[str, list[str]] = {}
    if ".modinfo" in sections:
        sec = sections[".modinfo"]
        raw = blob[sec["offset"]:sec["offset"] + sec["size"]]
        for item in raw.split(b"\x00"):
            if b"=" in item:
                k, v = item.decode("utf-8", errors="replace").split("=", 1)
                modinfo.setdefault(k, []).append(v)

    versions: dict[str, str] = {}
    if "__versions" in sections:
        sec = sections["__versions"]
        raw = blob[sec["offset"]:sec["offset"] + sec["size"]]
        for off in range(0, len(raw), 64):
            if off + 64 > len(raw):
                break
            crc = struct.unpack_from("<Q", raw, off)[0] & 0xFFFFFFFF
            sym = get_cstr(raw, off + 8)
            if sym:
                versions[sym] = f"0x{crc:08x}"

    nm_u = subprocess.check_output([str(llvm_nm), "-u", str(ko_path)], text=True)
    undef_syms: list[str] = []
    for ln in nm_u.splitlines():
        parts = ln.strip().split()
        if parts:
            undef_syms.append(parts[-1])

    # Check stub size via nm on xk_stub_begin / xk_stub_end
    nm_def = subprocess.check_output([str(llvm_nm), "--defined-only", str(ko_path)], text=True)
    stub_syms: dict[str, int] = {}
    for ln in nm_def.splitlines():
        parts = ln.strip().split()
        if len(parts) >= 3 and parts[2] in ("xk_stub_begin", "xk_stub_end"):
            stub_syms[parts[2]] = int(parts[0], 16)

    stub_bytes = (
        stub_syms["xk_stub_end"] - stub_syms["xk_stub_begin"]
        if "xk_stub_begin" in stub_syms and "xk_stub_end" in stub_syms
        else -1
    )

    _ = llvm_readelf  # reserved for extended checks
    this_mod_sz = sections.get(".gnu.linkonce.this_module", {}).get("size", -1)
    max_alloc_align = max((s["align"] for s in sections.values() if s["flags"] & 0x2), default=0)

    return {
        "size_bytes": len(blob),
        "sha256": sha256_file(ko_path),
        "signed_pkcs7": signed,
        "this_module_size": this_mod_sz,
        "this_module_size_hex": f"0x{this_mod_sz:x}" if this_mod_sz >= 0 else "missing",
        "max_alloc_section_align": max_alloc_align,
        "stub_code_bytes": stub_bytes,
        "modinfo": modinfo,
        "versions_count": len(versions),
        "versions": versions,
        "undef_count": len(undef_syms),
        "undef_symbols": sorted(undef_syms),
    }


def verify_cms_and_dual_tamper(ko_signed: Path, cert_x509: Path, work_dir: Path) -> dict[str, Any]:
    """Verify CMS signature appended by scripts/sign-file and prove both
    1-bit payload tamper and 1-bit signature tamper are rejected by openssl cms.
    """
    blob = ko_signed.read_bytes()
    if not blob.endswith(MODSIG_MARKER):
        raise RuntimeError(f"{ko_signed} missing Linux module signature marker")

    # struct module_signature: algo(1), hash(1), id_type(1), signer_len(1),
    # key_id_len(1), __pad(3), sig_len(be32) = 12 bytes immediately before marker.
    meta_off = len(blob) - len(MODSIG_MARKER) - 12
    algo, h_id, id_type, signer_len, key_id_len, sig_len = struct.unpack_from(
        ">BBBBB3xI", blob, meta_off
    )
    if id_type != 2:  # PKEY_ID_PKCS7
        raise RuntimeError(f"Unexpected signature id_type={id_type} (expected PKCS7=2)")
    sig_start = meta_off - sig_len
    payload = blob[:sig_start]
    sig_der = blob[sig_start:meta_off]

    cms_dir = work_dir / "cms_verify"
    if cms_dir.exists():
        shutil.rmtree(cms_dir)
    cms_dir.mkdir(parents=True, exist_ok=True)

    p_file = cms_dir / "payload.bin"
    s_file = cms_dir / "sig.der"
    p_bad = cms_dir / "payload_tampered.bin"
    s_bad = cms_dir / "sig_tampered.der"
    p_file.write_bytes(payload)
    s_file.write_bytes(sig_der)

    bad_payload = bytearray(payload)
    bad_payload[len(bad_payload) // 2] ^= 0x01
    p_bad.write_bytes(bytes(bad_payload))

    bad_sig = bytearray(sig_der)
    bad_sig[-1] ^= 0x01
    s_bad.write_bytes(bytes(bad_sig))

    def run_verify(sig_p: Path, content_p: Path, cert_p: Path) -> int:
        res = subprocess.run(
            [
                "openssl", "cms", "-verify",
                "-binary",
                "-inform", "DER",
                "-in", str(sig_p),
                "-content", str(content_p),
                "-certfile", str(cert_p),
                "-nointern",
                "-noverify",
                "-out", os.devnull,
            ],
            capture_output=True,
            text=True,
        )
        return res.returncode

    # Prefer direct DER -certfile verification when supported by OpenSSL,
    # falling back to PEM conversion for older OpenSSL releases.
    cert_bytes = cert_x509.read_bytes()
    if RX_PEM_PRIV.search(cert_bytes):
        raise RuntimeError(f"Refusing to treat private key material as public cert: {cert_x509}")

    cert_der = cms_dir / "cert.der"
    cert_pem = cms_dir / "cert.pem"
    if b"-----BEGIN CERTIFICATE-----" in cert_bytes:
        cert_pem.write_bytes(cert_bytes)
        subprocess.run(
            ["openssl", "x509", "-inform", "PEM", "-in", str(cert_pem), "-outform", "DER", "-out", str(cert_der)],
            check=True,
            capture_output=True,
        )
    else:
        cert_der.write_bytes(cert_bytes)
        subprocess.run(
            ["openssl", "x509", "-inform", "DER", "-in", str(cert_der), "-out", str(cert_pem)],
            check=True,
            capture_output=True,
        )

    der_direct_ok = run_verify(s_file, p_file, cert_der) == 0
    verify_cert = cert_der if der_direct_ok else cert_pem
    rc_good = run_verify(s_file, p_file, verify_cert)
    rc_tamper_payload = run_verify(s_file, p_bad, verify_cert)
    rc_tamper_sig = run_verify(s_bad, p_file, verify_cert)
    passed = (rc_good == 0) and (rc_tamper_payload != 0) and (rc_tamper_sig != 0)
    return {
        "passed": passed,
        "id_type": id_type,
        "sig_len": sig_len,
        "certfile_der_direct": der_direct_ok,
        "rc_valid": rc_good,
        "rc_tamper_payload": rc_tamper_payload,
        "rc_tamper_sig": rc_tamper_sig,
    }


def build_once(
    mod_src: Path,
    ksrc: Path,
    kout: Path,
    clang_bin: Path,
    stage_dir: Path,
    abi_hdr: Path | None,
    jobs: int,
    log_path: Path,
    source_date_epoch: str,
) -> tuple[Path, list[str], float]:
    if stage_dir.exists():
        shutil.rmtree(stage_dir)
    stage_dir.mkdir(parents=True, exist_ok=True)
    for item in mod_src.iterdir():
        if item.is_file() and not item.name.endswith((".o", ".ko", ".cmd", ".mod", ".mod.c", ".order", ".symvers")):
            shutil.copy2(item, stage_dir / item.name)
    abi_arg: list[str] = []
    if abi_hdr is not None:
        abi_dst = stage_dir / "xk_abi_generated.h"
        shutil.copy2(abi_hdr, abi_dst)
        abi_arg = ["XK_ABI=xk_abi_generated.h"]

    pmap = prefix_map_flags([
        (Path.home(), "/home"),
        (ksrc, "/ksrc"),
        (kout, "/kout"),
        (stage_dir, "."),
    ])
    kcflags = f"-g0 {pmap}"
    aflags = f"{pmap}"

    env = os.environ.copy()
    env["PATH"] = f"{clang_bin}:{env.get('PATH', '')}"
    env["SOURCE_DATE_EPOCH"] = source_date_epoch
    env["KBUILD_BUILD_TIMESTAMP"] = "Thu Jan 01 00:00:00 UTC 1970"
    env["KBUILD_BUILD_USER"] = "builder"
    env["KBUILD_BUILD_HOST"] = "dijun-build"
    env["KBUILD_BUILD_VERSION"] = "1"
    env["KBUILD_GENDWARFKSYMS_STABLE"] = "1"
    env["KBUILD_MODPOST_WARN"] = ""

    cmd = [
        "make",
        "-C", str(ksrc),
        f"O={kout}",
        "ARCH=arm64",
        "LLVM=1",
        "LLVM_IAS=1",
        "LOCALVERSION=",
        "KBUILD_GENDWARFKSYMS_STABLE=1",
        "KBUILD_MODPOST_WARN=",
        f"M={stage_dir}",
        f"KCFLAGS={kcflags}",
        f"KBUILD_AFLAGS_MODULE={aflags}",
        *abi_arg,
        f"-j{jobs}",
        "modules",
    ]
    t0 = time.monotonic()
    res = subprocess.run(cmd, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    dt = round(time.monotonic() - t0, 2)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_path.write_text(res.stdout, encoding="utf-8")
    if res.returncode != 0:
        raise RuntimeError(f"Module build failed (rc={res.returncode}), see {log_path}")
    warns = [
        ln for ln in res.stdout.splitlines()
        if RX_WARN.search(ln) and "Skipping BTF generation" not in ln
    ]
    ko = stage_dir / "xhee2kvm.ko"
    if not ko.is_file():
        raise RuntimeError(f"Missing built artifact {ko}")
    return ko, warns, dt


def main() -> int:
    ap = argparse.ArgumentParser(description="Build & verify minimal xhee2kvm.ko on Linux 6.18 KMI-5/KMI-6")
    ap.add_argument("--repo", required=True, help="xiaomi-xring-o1-kernel-modules repo root")
    ap.add_argument("--mod-rel", default="third_party/O1_Xhee2KVM/dijun", help="Module relative path inside --repo")
    ap.add_argument("--ksrc", required=True, help="Kernel source tree")
    ap.add_argument("--kout", required=True, help="Built kernel output tree (with Module.symvers & vmlinux)")
    ap.add_argument("--clang-bin", required=True, help="Clang toolchain bin directory")
    ap.add_argument("--work-dir", required=True, help="Scratch directory on NVMe")
    ap.add_argument("--out-dir", required=True, help="Output directory for xhee2kvm.ko and summary")
    ap.add_argument("--kcfi-gate", required=True, help="Path to tools/kcfi-ko-gate.py")
    ap.add_argument("--expected-vermagic", required=True)
    ap.add_argument("--expected-layout-crc", required=True)
    ap.add_argument("--jobs", type=int, default=16)
    ap.add_argument("--source-date-epoch", default="1765700000")
    ap.add_argument("--verify-r1-r2", action="store_true", help="Build in two unequal-length paths and enforce R1 == R2")
    ap.add_argument("--sign", action="store_true", help="Sign xhee2kvm.ko via scripts/sign-file sha512 and run kcfi + dual-tamper gates")
    ap.add_argument("--sign-key", default="", help="Optional private key PEM for --sign (default: kout/certs/signing_key.pem)")
    ap.add_argument("--sign-cert", default="", help="Optional public X.509 cert (DER/PEM) for --sign (default: kout/certs/signing_key.x509)")
    ap.add_argument("--export-cert", default="", help="Optional destination path to export public X.509 DER certificate (never private key)")
    args = ap.parse_args()

    repo = Path(args.repo).resolve()
    mod_src = (repo / args.mod_rel).resolve()
    ksrc = Path(args.ksrc).resolve()
    kout = Path(args.kout).resolve()
    clang_bin = Path(args.clang_bin).resolve()
    work_dir = Path(args.work_dir).resolve()
    out_dir = Path(args.out_dir).resolve()
    kcfi_gate = Path(args.kcfi_gate).resolve()
    vmlinux = kout / "vmlinux"
    symvers_path = kout / "Module.symvers"

    for req in (mod_src, ksrc, kout, clang_bin, kcfi_gate, vmlinux, symvers_path):
        if not req.exists():
            raise SystemExit(f"Missing required path: {req}")

    work_dir.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)

    # Ensure protected_module_names_list exists so modpost succeeds cleanly.
    pml = ksrc / "protected_module_names_list"
    if not pml.exists():
        pml.write_text("", encoding="utf-8")

    # Generate mandatory XK_ABI static assertion header from real target vmlinux.
    abi_hdr = work_dir / "xk_abi_generated.h"
    abi_info = generate_abi_header_from_vmlinux(vmlinux, abi_hdr)

    # Pass R1 (short path)
    r1_dir = work_dir / "r1" / "m"
    ko_r1, warns_r1, dt_r1 = build_once(
        mod_src, ksrc, kout, clang_bin, r1_dir, abi_hdr,
        args.jobs, out_dir / "build_r1.log", args.source_date_epoch,
    )
    sha_r1 = sha256_file(ko_r1)

    r2_info: dict[str, Any] = {"enabled": bool(args.verify_r1_r2)}
    if args.verify_r1_r2:
        r2_dir = work_dir / "r2_unequal_length_reproducibility_check_dir" / "mod_build_tree"
        ko_r2, warns_r2, dt_r2 = build_once(
            mod_src, ksrc, kout, clang_bin, r2_dir, abi_hdr,
            args.jobs, out_dir / "build_r2.log", args.source_date_epoch,
        )
        sha_r2 = sha256_file(ko_r2)
        r2_info.update({
            "r1_relpath": str(r1_dir.relative_to(work_dir)),
            "r2_relpath": str(r2_dir.relative_to(work_dir)),
            "r1_len": len(str(r1_dir)),
            "r2_len": len(str(r2_dir)),
            "r1_sha256": sha_r1,
            "r2_sha256": sha_r2,
            "equal": sha_r1 == sha_r2,
            "warnings_r2": warns_r2,
            "elapsed_sec_r2": dt_r2,
        })
        if sha_r1 != sha_r2:
            raise SystemExit(f"R1 != R2 mismatch: {sha_r1} != {sha_r2}")

    final_unsigned = out_dir / "xhee2kvm.ko"
    shutil.copy2(ko_r1, final_unsigned)

    # Full ELF / symvers / vermagic / layout / unresolved check
    symvers = parse_symvers(symvers_path)
    elf_info = parse_ko_elf(final_unsigned, clang_bin / "llvm-nm", clang_bin / "llvm-readelf")

    vermagic_actual = elf_info["modinfo"].get("vermagic", [""])[0]
    if vermagic_actual != args.expected_vermagic:
        raise SystemExit(f"vermagic mismatch: {vermagic_actual!r} != {args.expected_vermagic!r}")

    exp_layout = args.expected_layout_crc.lower()
    got_layout = elf_info["versions"].get("module_layout", "")
    if got_layout != exp_layout:
        raise SystemExit(f"module_layout CRC mismatch: {got_layout} != {exp_layout}")

    unresolved: list[str] = []
    crc_mismatches: list[dict[str, str]] = []
    for sym in elf_info["undef_symbols"]:
        if sym.startswith("__kcfi_typeid_") or sym == "_mcount":
            continue
        if sym not in symvers:
            unresolved.append(sym)
        elif sym in elf_info["versions"] and elf_info["versions"][sym] != symvers[sym][0]:
            crc_mismatches.append({
                "symbol": sym,
                "ko_crc": elf_info["versions"][sym],
                "vmlinux_crc": symvers[sym][0],
            })
    if unresolved or crc_mismatches:
        raise SystemExit(f"Symbol gate failed: unresolved={unresolved}, crc_mismatches={crc_mismatches}")

    if elf_info["stub_code_bytes"] <= 0 or elf_info["stub_code_bytes"] > 0x800:
        raise SystemExit(f"Boot stub size out of 4KB layout bounds: {elf_info['stub_code_bytes']}")

    # Real vmlinux kcfi-ko-gate.py verification (unsigned)
    kcfi_json = out_dir / "kcfi_gate.json"
    kcfi_res = subprocess.run(
        [
            sys.executable, "-B", str(kcfi_gate),
            "--ko", final_unsigned.name,
            "--vmlinux", str(vmlinux),
            "--json", str(kcfi_json),
        ],
        cwd=str(out_dir),
        capture_output=True,
        text=True,
    )
    if kcfi_res.returncode != 0:
        raise SystemExit(f"kcfi-ko-gate (unsigned) failed:\n{kcfi_res.stdout}\n{kcfi_res.stderr}")
    kcfi_data = json.loads(kcfi_json.read_text(encoding="utf-8"))

    # Optional CMS signing + signed R1==R2 + signed kcfi gate + modinfo + dual-tamper verification
    cms_info: dict[str, Any] = {"enabled": bool(args.sign)}
    signed_kcfi_summary: dict[str, Any] | None = None
    if args.sign:
        sign_file = kout / "scripts/sign-file"
        key_pem = Path(args.sign_key).resolve() if args.sign_key else (kout / "certs/signing_key.pem")
        cert_in = Path(args.sign_cert).resolve() if args.sign_cert else (kout / "certs/signing_key.x509")
        if not key_pem.is_file():
            raise SystemExit(f"Missing signing private key: {key_pem}")
        if not cert_in.is_file():
            if not args.sign_cert and (kout / "certs/extract-cert").is_file():
                subprocess.run([str(kout / "certs/extract-cert"), str(key_pem), str(cert_in)], check=True)
            else:
                raise SystemExit(f"Missing signing public certificate: {cert_in}")

        cert_bytes = cert_in.read_bytes()
        if RX_PEM_PRIV.search(cert_bytes):
            raise SystemExit(f"Refusing signing certificate containing private key material: {cert_in}")
        cert_der = work_dir / "signing_cert.der"
        if b"-----BEGIN CERTIFICATE-----" in cert_bytes:
            subprocess.run(
                ["openssl", "x509", "-inform", "PEM", "-in", str(cert_in), "-outform", "DER", "-out", str(cert_der)],
                check=True,
                capture_output=True,
            )
        else:
            subprocess.run(
                ["openssl", "x509", "-inform", "DER", "-in", str(cert_in), "-noout"],
                check=True,
                capture_output=True,
            )
            cert_der.write_bytes(cert_bytes)

        final_signed = out_dir / "xhee2kvm.signed.ko"
        shutil.copy2(final_unsigned, final_signed)
        subprocess.run([str(sign_file), "sha512", str(key_pem), str(cert_der), str(final_signed)], check=True)
        signed_sha_r1 = sha256_file(final_signed)

        signed_r2_sha: str | None = None
        signed_r1_eq_r2: bool | None = None
        if args.verify_r1_r2:
            r2_signed = work_dir / "xhee2kvm.r2.signed.ko"
            shutil.copy2(ko_r2, r2_signed)
            subprocess.run([str(sign_file), "sha512", str(key_pem), str(cert_der), str(r2_signed)], check=True)
            signed_r2_sha = sha256_file(r2_signed)
            signed_r1_eq_r2 = (signed_sha_r1 == signed_r2_sha)
            if not signed_r1_eq_r2:
                raise SystemExit(f"Signed R1 != R2 mismatch: {signed_sha_r1} != {signed_r2_sha}")

        modinfo_sig_id = subprocess.check_output(
            ["modinfo", "-F", "sig_id", str(final_signed)], text=True
        ).strip()
        if modinfo_sig_id != "PKCS#7":
            raise SystemExit(f"Unexpected modinfo sig_id={modinfo_sig_id!r} (expected 'PKCS#7')")

        kcfi_signed_json = out_dir / "kcfi_gate_signed.json"
        kcfi_signed_res = subprocess.run(
            [
                sys.executable, "-B", str(kcfi_gate),
                "--ko", final_signed.name,
                "--vmlinux", str(vmlinux),
                "--json", str(kcfi_signed_json),
            ],
            cwd=str(out_dir),
            capture_output=True,
            text=True,
        )
        if kcfi_signed_res.returncode != 0:
            raise SystemExit(
                f"kcfi-ko-gate (signed) failed:\n{kcfi_signed_res.stdout}\n{kcfi_signed_res.stderr}"
            )
        kcfi_signed_data = json.loads(kcfi_signed_json.read_text(encoding="utf-8"))
        if not kcfi_signed_data.get("passed") or kcfi_signed_data.get("failed") != 0:
            raise SystemExit(f"Signed kcfi-ko-gate did not pass: {kcfi_signed_data}")
        if not kcfi_signed_data["modules"][0].get("signed_pkcs7"):
            raise SystemExit("Signed kcfi-ko-gate reported signed_pkcs7=False")

        signed_kcfi_summary = {
            "passed": kcfi_signed_data["passed"],
            "failed": kcfi_signed_data["failed"],
            "signed_pkcs7": kcfi_signed_data["modules"][0]["signed_pkcs7"],
            "got_relocations": kcfi_signed_data["modules"][0]["got_relocation_count"],
            "weak_undef": len(kcfi_signed_data["modules"][0]["weak_undef_symbols"]),
            "kcfi_typeids_count": len(kcfi_signed_data["modules"][0]["kcfi_typeids"]),
            "kcfi_mismatches": len(kcfi_signed_data["modules"][0].get("kcfi_mismatches", [])),
        }

        cms_res = verify_cms_and_dual_tamper(final_signed, cert_der, work_dir)
        cms_info.update(cms_res)
        cms_info["sig_id"] = modinfo_sig_id
        cms_info["signed_size_bytes"] = final_signed.stat().st_size
        cms_info["signed_sha256"] = signed_sha_r1
        cms_info["cert_der_sha256"] = sha256_file(cert_der)
        if signed_r1_eq_r2 is not None:
            cms_info["signed_r1_sha256"] = signed_sha_r1
            cms_info["signed_r2_sha256"] = signed_r2_sha
            cms_info["signed_r1_eq_r2"] = signed_r1_eq_r2
        cms_info["kcfi_gate_signed"] = signed_kcfi_summary
        if not cms_res["passed"]:
            raise SystemExit(f"CMS sign/tamper gate failed: {cms_res}")

        if args.export_cert:
            export_p = Path(args.export_cert).resolve()
            export_p.parent.mkdir(parents=True, exist_ok=True)
            export_bytes = cert_der.read_bytes()
            if RX_PEM_PRIV.search(export_bytes):
                raise SystemExit("Internal guard tripped: private key material in export cert")
            export_p.write_bytes(export_bytes)

    summary = {
        "module": "xhee2kvm.ko",
        "vermagic": vermagic_actual,
        "module_layout_crc": got_layout,
        "modinfo": {k: v[0] if len(v) == 1 else v for k, v in elf_info["modinfo"].items()},
        "size_bytes": elf_info["size_bytes"],
        "sha256_unsigned": sha_r1,
        "warnings_r1": warns_r1,
        "elapsed_sec_r1": dt_r1,
        "this_module_size_hex": elf_info["this_module_size_hex"],
        "max_alloc_section_align": elf_info["max_alloc_section_align"],
        "stub_code_bytes": elf_info["stub_code_bytes"],
        "versions_count": elf_info["versions_count"],
        "unresolved_count": len(unresolved),
        "crc_mismatch_count": len(crc_mismatches),
        "abi_assertions": abi_info,
        "kcfi_gate": {
            "passed": kcfi_data["passed"],
            "failed": kcfi_data["failed"],
            "signed_pkcs7": kcfi_data["modules"][0]["signed_pkcs7"],
            "got_relocations": kcfi_data["modules"][0]["got_relocation_count"],
            "weak_undef": len(kcfi_data["modules"][0]["weak_undef_symbols"]),
            "kcfi_typeids_count": len(kcfi_data["modules"][0]["kcfi_typeids"]),
            "kcfi_mismatches": len(kcfi_data["modules"][0].get("kcfi_mismatches", [])),
        },
        "kcfi_gate_signed": signed_kcfi_summary,
        "reproducibility": r2_info,
        "cms_gate": cms_info,
    }
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(json.dumps({
        "vermagic": summary["vermagic"],
        "module_layout_crc": summary["module_layout_crc"],
        "sha256_unsigned": summary["sha256_unsigned"],
        "warnings": len(warns_r1),
        "unresolved": summary["unresolved_count"],
        "kcfi_gate": summary["kcfi_gate"],
        "r1_eq_r2": r2_info.get("equal"),
        "cms_passed": cms_info.get("passed"),
    }, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
