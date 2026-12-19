#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0-only
"""Reproducible full-tree Linux 6.18.67-4k (KMI-6) out-of-tree builder for XRING O1.

Compiles all 255 open-source XRING O1 / Xiaomi vendor kernel modules across:
  - B3D_SG1 (4 .ko): cfg80211, drm_display_helper, xring-dwc3, xring-xhci-hcd
  - K3      (10 .ko): core SoC/PM/cpuidle/PMU/AMU/MPAM foundations
  - B3A     (54 .ko): core SoC/IPC/USB/TEE/touch/HPC drivers (excluding legacy audio_switch)
  - B3B     (38 .ko): storage/MCA common & platform classes
  - SWITCH  (1 .ko): canonical dijun xring-modules/switch/fsa4480-i2c.ko (7 exports)
  - B2      (41 .ko): SoC/clk/dvfs/pmic/thermal/perf-actuator/sensorhub/modem
  - B1      (17 .ko): camera ISP, mali_kbase, sensorhub conn
  - B3C     (45 .ko): MCA hardware IC, PD, wireless & charger strategies
  - K4      (4 .ko): mitee, xr_mem_s1, mitee_dynamic_secmem, xr_ufs (KMI-6 bsg guard)
  - K6      (14 .ko): SensorHub, USB, XRSE, NPU, HPC, Thermal, xring-drm, xring-ade
  - K5      (6 .ko): xring_vpu_memmap, xring_vdec, xring_venc,
                     xring_audio_hw_soc, xring_audio_hw_third, xring_audio_asoc
  - B3D_REST(10 .ko): sched-penalty, xring_usb_adsp_v1, os_cpu_plat_common,
                      os_cpu_vip_sched, xr_ip_freq_trace, DFX/memory monitors
  - EXT10   (10 .ko): sched-walt, cpufreq_xres, touch_boost, os_cpu_qi, os_cpu_qs,
                      cpnv, cpq, xr_zram, xring_pwm, ufs_ffu
  - MT6639  (1 .ko): wlan_drv_gen4m_eap_6639.ko (R2)

Supports Pass-1 topological symbol collection and Pass-2 parallel strict-modpost
convergence (KBUILD_MODPOST_WARN=) for unequal-length R1 == R2 verification.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
os.environ["LC_ALL"] = "C"
os.environ["LANG"] = "C"
os.environ["TZ"] = "UTC"

RX_WARN = re.compile(r"(?:^|:\d+:\d+:\s*|\bmodpost:\s*)warning:", re.IGNORECASE | re.MULTILINE)
RX_MODPOST_UNDEF = re.compile(r"\bmodpost:.*\bundefined!", re.IGNORECASE)
RX_MITEE_EOPNOTSUPP = re.compile(r"#-0x5f\b|#-95\b", re.IGNORECASE)

VENDOR_AC_EXCLUDE = frozenset({
    "CONFIG_XRING_TRACE_HOOK",
    "CONFIG_XRING_HWLOCK",
    "CONFIG_XRING_GPIO_DEBUG",
    "CONFIG_MTK_DEVLINK",
    "CONFIG_CFG80211",
    "CONFIG_MAC80211",
    "CONFIG_MODULE_SIG_ALL",
    "CONFIG_XRING_KMOD_PROTECT",
})
VENDOR_AC_BATCH_GROUPS = frozenset({"B3A", "B3B", "B2", "B3C"})
VENDOR_AC_B1_UNITS = frozenset({"b1_xr_doze"})
VENDOR_AC_K3_EXCLUDE_UNITS = frozenset()

FORBIDDEN_STUB_MARKERS: tuple[bytes, ...] = (
    b"failing closed (-EOPNOTSUPP)",
    b"CONFIG_XRING_RSP disabled, failing closed",
)

NON_STUB_REQUIRED_DEPS: dict[str, set[str]] = {
    "mitee.ko": {"xr_ffa_module", "xr_dfx", "miev"},
    "xr-pmic-spmi.ko": {"xrsp_driver"},
    "xr-clk.ko": {"xrsp_driver", "xr_doze", "xr_pmic_spmi", "xr_vote_mng"},
    "xr_regulator.ko": {"xrsp_driver", "flowctrl", "xr_vote_mng", "xr_timestamp"},
    "xr_ip_reset.ko": {"xrsp_driver"},
    "xr_mem_s1.ko": {"xring_smmu", "mitee", "miev"},
    "pinctrl-xr.ko": {"xrsp_driver"},
    "xring_trng.ko": {"xrsp_driver"},
    "xr_ddr.ko": {"perf_actuator", "xr_clk", "xr_vote_mng", "securelib"},
    "xr_bootup_track_stage2.ko": {"miev", "xr_timestamp"},
}

NON_STUB_FORBIDDEN_DEPS: dict[str, set[str]] = {
    "xr_spi_mmio.ko": {"xr_hwspinlock"},
}

NON_STUB_XRSP_CALLERS: tuple[str, ...] = (
    "xr-pmic-spmi.ko",
    "xr-clk.ko",
    "xr_regulator.ko",
    "xr_ip_reset.ko",
    "pinctrl-xr.ko",
    "xring_trng.ko",
)

SCHED_WALT_KARGS = [
    "CONFIG_XRING_SCHED_WALT=m",
    "CONFIG_XRING_CORECTL=y",
    "CONFIG_XRING_SCHED_VIP=y",
    "CONFIG_XRING_WALT_AMU=y",
    "CONFIG_XRING_RT_TRACKER=y",
    "CONFIG_XRING_TASK_PP=y",
    "CONFIG_XRING_CPUINFO_TRIM=y",
]

HEAVY_UNITS = {
    "b1_mali_kbase",
    "k6_xring-drm",
    "k5_xring_audio_hw_third",
    "k5_xring_audio_asoc",
    "wlan_drv_gen4m_eap_6639",
    "ext10_sched-walt",
    "b3d_cfg80211",
    "k4_xr_ufs",
}


def load_mod(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_symvers_checked(
    path: Path,
) -> tuple[dict[str, tuple[str, str, str, str]], list[dict[str, Any]]]:
    out: dict[str, tuple[str, str, str, str]] = {}
    dups: list[dict[str, Any]] = []
    if not path.is_file():
        return out, dups
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        cols = ln.split("\t")
        if len(cols) >= 4 and cols[0].startswith("0x"):
            sym = cols[1].strip()
            rec = (
                cols[0].strip().lower(),
                Path(cols[2].strip()).name,
                cols[3].strip(),
                cols[4].strip() if len(cols) >= 5 else "",
            )
            if sym in out:
                dups.append({
                    "symbol": sym,
                    "prev": out[sym],
                    "new": rec,
                    "same_record": out[sym] == rec,
                    "source": str(path),
                })
            out[sym] = rec
    return out, dups


def parse_symvers(path: Path) -> dict[str, tuple[str, str, str, str]]:
    mapping, _ = parse_symvers_checked(path)
    return mapping


def write_symvers(mapping: dict[str, tuple[str, str, str, str]], dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        f"{crc}\t{sym}\t{mod}\t{etype}\t{ns}"
        for sym, (crc, mod, etype, ns) in sorted(mapping.items())
    ]
    dst.write_text("\n".join(lines) + ("\n" if lines else ""), encoding="utf-8")


def filter_real_warnings(out: str) -> list[str]:
    res = []
    for ln in out.splitlines():
        if "Skipping BTF generation" in ln:
            continue
        if "Kbuild:" in ln and "is kernel module" in ln:
            continue
        if RX_WARN.search(ln):
            res.append(ln)
    return res


def copy_clean(src: Path, dst: Path) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src, dst, symlinks=True)


def make_vendor_autoconf(repo: Path, dst: Path) -> Path:
    ac_vals: dict[str, str] = {}
    for cfg_rel in (
        "configs/O1/O1_gki.fragment",
        "configs/xiaomi/xiaomi_deconfig.common",
        "configs/xiaomi/dijun/xiaomi_deconfig.dijun",
    ):
        cfg_p = repo / cfg_rel
        if not cfg_p.is_file():
            continue
        for raw_ln in cfg_p.read_text(encoding="utf-8", errors="replace").splitlines():
            ln = raw_ln.strip()
            if not ln or ln.startswith("#") or "=" not in ln:
                continue
            k, v = [x.strip() for x in ln.split("=", 1)]
            if k in VENDOR_AC_EXCLUDE or k.startswith(("CONFIG_CFG80211_", "CONFIG_MAC80211_", "CONFIG_MTK_DEVLINK_")):
                continue
            ac_vals[k] = v
    ac_vals["CONFIG_MIEV"] = "m"
    lines = ["/* Auto-generated unified XRING O1 vendor autoconf (KMI-6) */"]
    for k in sorted(ac_vals):
        v = ac_vals[k]
        if v == "m":
            lines.extend([f"#ifndef {k}_MODULE", f"#define {k}_MODULE 1", "#endif"])
        elif v == "y":
            lines.extend([f"#ifndef {k}", f"#define {k} 1", "#endif"])
        elif v.startswith('"') and v.endswith('"'):
            lines.extend([f"#ifndef {k}", f"#define {k} {v}", "#endif"])
        elif re.fullmatch(r"-?(?:0x[0-9a-fA-F]+|[0-9]+)", v):
            lines.extend([f"#ifndef {k}", f"#define {k} {v}", "#endif"])
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return dst


def norm_mod_dep(dep: str) -> str:
    return dep.strip().replace("-", "_")


def parse_modinfo_depends(ko_path: Path) -> tuple[list[str], set[str]]:
    out = subprocess.check_output(
        ["modinfo", "-F", "depends", str(ko_path)],
        text=True,
        errors="replace",
    ).strip()
    raw = [d.strip() for d in out.split(",") if d.strip()]
    return raw, {norm_mod_dep(d) for d in raw}


def scan_ko_stub_markers(
    ko_paths: dict[str, Path],
    markers: tuple[bytes, ...] = FORBIDDEN_STUB_MARKERS,
) -> list[dict[str, Any]]:
    hits: list[dict[str, Any]] = []
    for kn, kp in sorted(ko_paths.items()):
        blob = kp.read_bytes()
        for mk in markers:
            if mk in blob:
                hits.append({
                    "module": kn,
                    "marker": mk.decode("ascii", errors="replace"),
                })
    return hits


def has_aarch64_call_reloc(disasm: str, symbol: str) -> bool:
    return bool(
        re.search(
            rf"^\s*(?:[0-9a-fA-F]+:\s+)?R_AARCH64_(?:CALL26|JUMP26)\s+{re.escape(symbol)}(?:\s|\+|$)",
            disasm,
            re.MULTILINE,
        )
    )


def verify_mitee_ffa_disasm(
    disasm_reg: str,
    disasm_unreg: str | None = None,
) -> list[str]:
    errs: list[str] = []
    if not has_aarch64_call_reloc(disasm_reg, "ffa_driver_register"):
        errs.append(
            "mitee.ko::mitee_ffa_register missing R_AARCH64_CALL26/JUMP26 ffa_driver_register relocation"
        )
    if RX_MITEE_EOPNOTSUPP.search(disasm_reg):
        errs.append("mitee.ko::mitee_ffa_register contains unconditional -EOPNOTSUPP (#-0x5f) stub")
    if disasm_unreg is not None and not has_aarch64_call_reloc(disasm_unreg, "ffa_driver_unregister"):
        errs.append(
            "mitee.ko::mitee_ffa_unregister missing R_AARCH64_CALL26/JUMP26 ffa_driver_unregister relocation"
        )
    return errs


def verify_xr_mem_s1_disasm(disasm_sga: str) -> list[str]:
    errs: list[str] = []
    if not has_aarch64_call_reloc(disasm_sga, "xring_change_secpage_range"):
        errs.append(
            "xr_mem_s1.ko::sga_change_page_prot missing R_AARCH64_CALL26/JUMP26 xring_change_secpage_range relocation"
        )
    return errs


def make_skipped_non_stub_gate() -> dict[str, Any]:
    return {
        "status": "SKIPPED",
        "skipped": True,
        "passed": None,
        "errors": [],
    }


def check_non_stub_disasm_and_parity(
    ko_dir: Path,
    clang_bin: Path,
    *,
    require_all_targets: bool = True,
) -> dict[str, Any]:
    llvm_objdump = clang_bin / "llvm-objdump"
    llvm_nm = clang_bin / "llvm-nm"
    ko_paths = {p.name: p for p in sorted(ko_dir.glob("*.ko"))}
    errors: list[str] = []

    stub_hits = scan_ko_stub_markers(ko_paths)
    for hit in stub_hits:
        errors.append(f"rodata stub marker in {hit['module']}: {hit['marker']}")

    dep_checks: dict[str, Any] = {}
    for kn, req in sorted(NON_STUB_REQUIRED_DEPS.items()):
        kp = ko_paths.get(kn)
        if kp is None:
            if require_all_targets:
                errors.append(f"missing required non-stub target module: {kn}")
            continue
        raw_deps, norm_deps = parse_modinfo_depends(kp)
        missing = sorted(req - norm_deps)
        dep_checks[kn] = {
            "depends_raw": raw_deps,
            "depends_norm": sorted(norm_deps),
            "required_norm": sorted(req),
            "missing_norm": missing,
            "passed": not missing,
        }
        if missing:
            errors.append(f"{kn} missing required depends: {missing} (got={raw_deps})")

    forbidden_dep_checks: dict[str, Any] = {}
    for kn, forb in sorted(NON_STUB_FORBIDDEN_DEPS.items()):
        kp = ko_paths.get(kn)
        if kp is None:
            if require_all_targets:
                errors.append(f"missing forbidden-dep check module: {kn}")
            continue
        raw_deps, norm_deps = parse_modinfo_depends(kp)
        present = sorted(forb & norm_deps)
        forbidden_dep_checks[kn] = {
            "depends_raw": raw_deps,
            "forbidden_norm": sorted(forb),
            "present_forbidden": present,
            "passed": not present,
        }
        if present:
            errors.append(f"{kn} contains forbidden dependency inversion: {present} (got={raw_deps})")

    mitee_disasm_res: dict[str, Any] = {"checked": False, "passed": True}
    if "mitee.ko" in ko_paths:
        mitee_p = ko_paths["mitee.ko"]
        d_reg = subprocess.check_output(
            [str(llvm_objdump), "-dr", "--disassemble-symbols=mitee_ffa_register", str(mitee_p)],
            text=True,
            errors="replace",
        )
        d_unreg = subprocess.check_output(
            [str(llvm_objdump), "-dr", "--disassemble-symbols=mitee_ffa_unregister", str(mitee_p)],
            text=True,
            errors="replace",
        )
        m_errs = verify_mitee_ffa_disasm(d_reg, d_unreg)
        errors.extend(m_errs)
        mitee_disasm_res = {
            "checked": True,
            "has_ffa_driver_register": has_aarch64_call_reloc(d_reg, "ffa_driver_register"),
            "has_ffa_driver_unregister": has_aarch64_call_reloc(d_unreg, "ffa_driver_unregister"),
            "has_eopnotsupp_stub": bool(RX_MITEE_EOPNOTSUPP.search(d_reg)),
            "passed": not m_errs,
            "mitee_ffa_register_disasm": d_reg.strip(),
            "mitee_ffa_unregister_disasm": d_unreg.strip(),
        }
    elif require_all_targets:
        errors.append("mitee.ko missing for disassembly gate")
        mitee_disasm_res = {"checked": False, "passed": False}

    xrmem_disasm_res: dict[str, Any] = {"checked": False, "passed": True}
    if "xr_mem_s1.ko" in ko_paths:
        xrmem_p = ko_paths["xr_mem_s1.ko"]
        d_sga = subprocess.check_output(
            [str(llvm_objdump), "-dr", "--disassemble-symbols=sga_change_page_prot", str(xrmem_p)],
            text=True,
            errors="replace",
        )
        x_errs = verify_xr_mem_s1_disasm(d_sga)
        errors.extend(x_errs)
        xrmem_disasm_res = {
            "checked": True,
            "has_xring_change_secpage_range": has_aarch64_call_reloc(d_sga, "xring_change_secpage_range"),
            "passed": not x_errs,
            "sga_change_page_prot_disasm_excerpt": "\n".join(d_sga.splitlines()[:60]),
        }
    elif require_all_targets:
        errors.append("xr_mem_s1.ko missing for disassembly gate")
        xrmem_disasm_res = {"checked": False, "passed": False}

    xrsp_caller_checks: dict[str, Any] = {}
    for kn in NON_STUB_XRSP_CALLERS:
        kp = ko_paths.get(kn)
        if kp is None:
            if require_all_targets:
                errors.append(f"{kn} missing for xrsp_ffa_direct_message import check")
            continue
        nm_out = subprocess.check_output(
            [str(llvm_nm), "-u", str(kp)],
            text=True,
            errors="replace",
        )
        has_xrsp = any(ln.split()[-1] == "xrsp_ffa_direct_message" for ln in nm_out.splitlines() if ln.strip())
        xrsp_caller_checks[kn] = {"imports_xrsp_ffa_direct_message": has_xrsp, "passed": has_xrsp}
        if not has_xrsp:
            errors.append(f"{kn} missing external symbol import xrsp_ffa_direct_message")

    return {
        "status": "PASS" if len(errors) == 0 else "FAIL",
        "skipped": False,
        "scanned_ko_count": len(ko_paths),
        "require_all_targets": require_all_targets,
        "stub_marker_hits_count": len(stub_hits),
        "stub_marker_hits": stub_hits,
        "dep_checks": dep_checks,
        "forbidden_dep_checks": forbidden_dep_checks,
        "mitee_disasm": mitee_disasm_res,
        "xr_mem_s1_disasm": xrmem_disasm_res,
        "xrsp_caller_checks": xrsp_caller_checks,
        "errors": errors,
        "passed": len(errors) == 0,
    }


def prefix_map_flags(pairs: list[tuple[Path, str]]) -> str:
    # Clang evaluates -f*-prefix-map in last-match-wins (LIFO) order:
    # emit shortest/most-general prefixes FIRST and longest/most-specific LAST.
    resolved_pairs: list[tuple[str, str]] = []
    seen: set[str] = set()
    for p, virt in pairs:
        ps = str(p.resolve())
        if ps not in seen:
            seen.add(ps)
            resolved_pairs.append((ps, virt))
    resolved_pairs.sort(key=lambda item: (len(item[0]), item[0]))
    flags: list[str] = []
    for ps, virt in resolved_pairs:
        flags.append(f"-ffile-prefix-map={ps}={virt}")
        flags.append(f"-fdebug-prefix-map={ps}={virt}")
        flags.append(f"-fmacro-prefix-map={ps}={virt}")
    flags.append("-fno-ident")
    return " ".join(flags)


def run_make(
    cmd: list[str],
    env: dict[str, str],
    log_path: Path,
) -> tuple[int, str, list[str], float]:
    t0 = time.monotonic()
    res = subprocess.run(
        cmd,
        env=env,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    dt = round(time.monotonic() - t0, 2)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_path.write_text(res.stdout, encoding="utf-8")
    warns = filter_real_warnings(res.stdout)
    return res.returncode, res.stdout, warns, dt


def main() -> int:
    ap = argparse.ArgumentParser(description="Build all 255 open-source XRING O1 vendor modules on 6.18.67-4k.")
    ap.add_argument("--repo", required=True)
    ap.add_argument("--ksrc", required=True)
    ap.add_argument("--k2-ws", required=True)
    ap.add_argument("--kout", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--jobs", type=int, default=16)
    ap.add_argument("--unit-workers", type=int, default=1,
                    help="Concurrent unit workers (use >1 only with --seed-symvers)")
    ap.add_argument("--strict-modpost", action="store_true")
    ap.add_argument("--seed-symvers", default="", help="Genuine 6.18.67 vendor symvers for Pass-2 convergence")
    ap.add_argument("--only-groups", default="", help="Optional comma-separated group filter")
    ap.add_argument("--skip-non-stub-gate", action="store_true", help="Skip offline non-stub disassembly/rodata gate")
    args = ap.parse_args()

    repo = Path(args.repo).resolve()
    ksrc = Path(args.ksrc).resolve()
    k2_ws = Path(args.k2_ws).resolve()
    kout = Path(args.kout).resolve()
    clang_bin = Path(args.clang_bin).resolve()
    work_dir = Path(args.work_dir).resolve()
    llvm_strip = clang_bin / "llvm-strip"

    if str(work_dir).startswith(("/tmp/", "/dev/shm/")) or str(work_dir) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to write build tree to RAM disk (/tmp or /dev/shm).")

    stage_root = work_dir / "stage"
    out_ko_dir = work_dir / "kos_stripped"
    out_raw_dir = work_dir / "kos_unstripped"
    log_dir = work_dir / "unit_logs"
    tmp_dir = work_dir / "tmp"
    for d in (stage_root, out_ko_dir, out_raw_dir, log_dir, tmp_dir):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True, exist_ok=True)

    b2_mod = load_mod("b2_mod", repo / "scripts/build_k65b_b2_batch_618.py")
    b3a_mod = load_mod("b3a_mod", repo / "scripts/build_k65b_b3a_batch_618.py")
    b3b_mod = load_mod("b3b_mod", repo / "scripts/build_k65b_b3b_batch_618.py")
    b3c_mod = load_mod("b3c_mod", repo / "scripts/build_k65b_b3c_batch_618.py")
    b3d_mod = load_mod("b3d_mod", repo / "scripts/build_k65b_b3d_batch_618.py")
    k4_mod = load_mod("k4_mod", repo / "scripts/build_k4_batch_618.py")
    k5_mod = load_mod("k5_mod", repo / "scripts/build_k5_batch_618.py")
    k6_mod = load_mod("k6_mod", repo / "scripts/build_k6_batch_618.py")

    base_env = b3a_mod.make_env(clang_bin, tmp_dir)
    base_env.pop("KBUILD_MODPOST_WARN", None)
    base_env["SOURCE_DATE_EPOCH"] = "1700000000"
    base_env["KBUILD_BUILD_TIMESTAMP"] = "Tue Nov 14 22:13:20 UTC 2023"
    base_env["DRIVER_BUILD_DATE"] = "Tue Nov 14 22:13:20 UTC 2023"
    base_env["KBUILD_BUILD_USER"] = "builder"
    base_env["KBUILD_BUILD_HOST"] = "dijun"
    base_env["KBUILD_GENDWARFKSYMS_STABLE"] = "1"

    # scripts/Makefile.modpost uses $(if $(KBUILD_MODPOST_WARN),-w): any non-empty
    # string (including "0") enables -w. Strict mode must pass an empty value.
    modpost_warn_flag = "KBUILD_MODPOST_WARN=" if args.strict_modpost else "KBUILD_MODPOST_WARN=1"
    only_groups = {g.strip() for g in args.only_groups.split(",") if g.strip()}
    vendor_ac = make_vendor_autoconf(repo, stage_root / "vendor_autoconf.h")

    vmlinux_map, vmlinux_dups = parse_symvers_checked(kout / "Module.symvers")
    vmlinux_syms = set(vmlinux_map.keys())

    seed_map: dict[str, tuple[str, str, str, str]] = {}
    seed_dups: list[dict[str, Any]] = []
    seed_vmlinux_collisions: list[dict[str, Any]] = []
    if args.seed_symvers and Path(args.seed_symvers).is_file():
        parsed_seed, seed_dups = parse_symvers_checked(Path(args.seed_symvers))
        for sym, rec in parsed_seed.items():
            if sym in vmlinux_syms:
                seed_vmlinux_collisions.append({
                    "symbol": sym,
                    "vmlinux": vmlinux_map[sym],
                    "seed": rec,
                })
        seed_map.update(parsed_seed)

    merged_map: dict[str, tuple[str, str, str, str]] = dict(seed_map)
    fresh_exports: dict[str, tuple[str, str, str, str]] = {}
    fresh_export_units: dict[str, str] = {}
    export_conflicts: list[dict[str, Any]] = []
    vmlinux_collisions: list[dict[str, Any]] = []
    lock = threading.Lock()

    results: list[dict[str, Any]] = []
    built_kos: dict[str, str] = {}
    failed_units: list[dict[str, Any]] = []
    warn_units: list[dict[str, Any]] = []
    undef_units: list[dict[str, Any]] = []

    common_pmap_pairs: list[tuple[Path, str]] = [
        (Path.home(), "/host"),
        (ksrc, "/ksrc"),
        (kout, "/kout"),
        (repo, "/src"),
        (k2_ws, "/ws"),
        (work_dir, "/work"),
        (stage_root, "/stage"),
    ]

    def unit_pmap(extra_pairs: list[tuple[Path, str]]) -> str:
        return prefix_map_flags(common_pmap_pairs + extra_pairs)

    def make_unit_env(uid: str) -> dict[str, str]:
        utmp = tmp_dir / uid
        utmp.mkdir(parents=True, exist_ok=True)
        e = dict(base_env)
        e["TMPDIR"] = str(utmp)
        return e

    def make_sv_for(uid: str, exp_kos: list[str], frozen: bool) -> Path:
        stems = {k[:-3].replace("-", "_") for k in exp_kos} | {k[:-3] for k in exp_kos}
        sv = stage_root / f"sv_{uid}.symvers"
        with lock:
            src_map = seed_map if frozen else merged_map
            filtered = {
                s: r for s, r in src_map.items()
                if r[1] not in stems and r[1].replace("-", "_") not in stems
            }
        write_symvers(filtered, sv)
        return sv

    def record_result(
        group: str,
        label: str,
        dst_dir: Path,
        expected_kos: list[str],
        rc: int,
        out_txt: str,
        warns: list[str],
        dt: float,
        uenv: dict[str, str],
    ) -> None:
        found_kos: dict[str, Path] = {}
        if rc == 0:
            for kn in expected_kos:
                p = dst_dir / kn
                if not p.is_file():
                    hits = list(dst_dir.rglob(kn))
                    if hits:
                        p = hits[0]
                if p.is_file():
                    found_kos[kn] = p

        undef_lines = [ln for ln in out_txt.splitlines() if RX_MODPOST_UNDEF.search(ln)]
        ok = (
            (rc == 0)
            and (len(found_kos) == len(expected_kos))
            and (not args.strict_modpost or not undef_lines)
        )
        new_exp, intra_dups = (
            parse_symvers_checked(dst_dir / "Module.symvers") if ok else ({}, [])
        )

        if ok:
            for kn, kp in found_kos.items():
                shutil.copy2(kp, out_raw_dir / kn)
                subprocess.run(
                    [
                        str(llvm_strip),
                        "--strip-debug",
                        "--remove-section=.BTF",
                        "--remove-section=.BTF.base",
                        "-o",
                        str(out_ko_dir / kn),
                        str(kp),
                    ],
                    env=uenv,
                    check=True,
                )

        with lock:
            unit_key = f"{group}/{label}"
            for dup in intra_dups:
                export_conflicts.append({
                    "kind": "intra_unit_duplicate",
                    "symbol": dup["symbol"],
                    "prev": dup["prev"],
                    "new": dup["new"],
                    "same_record": dup["same_record"],
                    "unit": unit_key,
                })
            for sym, rec in new_exp.items():
                if sym in vmlinux_syms:
                    col = {
                        "kind": "vmlinux_collision",
                        "symbol": sym,
                        "vmlinux": vmlinux_map[sym],
                        "vendor": rec,
                        "unit": unit_key,
                    }
                    vmlinux_collisions.append(col)
                    export_conflicts.append(col)
                    continue
                if sym in fresh_exports:
                    export_conflicts.append({
                        "kind": "cross_unit_duplicate",
                        "symbol": sym,
                        "prev": fresh_exports[sym],
                        "prev_unit": fresh_export_units.get(sym, ""),
                        "new": rec,
                        "same_record": fresh_exports[sym] == rec,
                        "unit": unit_key,
                    })
                fresh_exports[sym] = rec
                fresh_export_units[sym] = unit_key
                merged_map[sym] = rec
            if ok:
                for kn in found_kos:
                    built_kos[kn] = unit_key

            rec_obj = {
                "group": group,
                "unit": label,
                "expected_kos": expected_kos,
                "built_kos": sorted(found_kos.keys()),
                "rc": rc,
                "ok": ok,
                "warnings": len(warns),
                "warn_sample": warns[:5],
                "undefined_count": len(undef_lines),
                "modpost_undefined": undef_lines[:20],
                "exports": len(new_exp),
                "elapsed_sec": dt,
            }
            results.append(rec_obj)
            if undef_lines:
                undef_units.append(rec_obj)
            if not ok:
                err_lines = [
                    ln for ln in out_txt.splitlines()
                    if "error:" in ln.lower() or "ERROR:" in ln or "fatal error:" in ln.lower()
                ][:10]
                if undef_lines:
                    for ul in undef_lines[:10]:
                        if ul not in err_lines:
                            err_lines.append(ul)
                rec_obj["errors"] = err_lines or out_txt.splitlines()[-10:]
                failed_units.append(rec_obj)
                print(
                    f"[FAIL] {group}/{label} rc={rc} built={len(found_kos)}/{len(expected_kos)} "
                    f"undef={len(undef_lines)} ({dt}s) :: {rec_obj['errors'][:2]}",
                    flush=True,
                )
            elif warns:
                warn_units.append(rec_obj)
                print(
                    f"[WARN] {group}/{label} kos={len(found_kos)} exp={len(new_exp)} "
                    f"warns={len(warns)} ({dt}s) :: {warns[0][:120]}",
                    flush=True,
                )

    # Build a flat list of unit callables so Pass 1 can execute sequentially and
    # Pass 2 (with frozen seed_symvers) can execute concurrently across cores.
    tasks: list[tuple[str, str, Any]] = []
    frozen_seed = bool(seed_map) and args.unit_workers > 1
    per_unit_jobs_light = max(2, args.jobs // max(1, args.unit_workers)) if frozen_seed else args.jobs

    def unit_jobs(uid: str) -> int:
        if not frozen_seed:
            return args.jobs
        return min(args.jobs, max(4, per_unit_jobs_light * 2)) if uid in HEAVY_UNITS else per_unit_jobs_light

    def add_task(group: str, label: str, fn: Any) -> None:
        if only_groups and group not in only_groups:
            return
        tasks.append((group, label, fn))

    # =========================================================================
    # 1. B3D_SG1 (4 .ko: cfg80211, drm_display_helper, xring-dwc3, xring-xhci-hcd)
    # =========================================================================
    def run_cfg80211() -> None:
        uid = "b3d_cfg80211"
        uenv = make_unit_env(uid)
        b3d_stage = stage_root / "b3d_sg1/cfg80211"
        dst = b3d_stage / "net/wireless"
        copy_clean(ksrc / "net/wireless", dst)
        pmap = unit_pmap([(dst, "/b3d_cfg80211")])
        cmd = [
            "make", f"-j{unit_jobs(uid)}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
            "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
            "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
            f"KCFLAGS={pmap}",
            f"EXTRA_CFLAGS=-I{dst}",
            "CONFIG_CFG80211=m", "CONFIG_NL80211_TESTMODE=y",
            "CONFIG_CFG80211_CERTIFICATION_ONUS=y", "CONFIG_CFG80211_REQUIRE_SIGNED_REGDB=y",
            "CONFIG_CFG80211_USE_KERNEL_REGDB_KEYS=y", "CONFIG_CFG80211_REG_CELLULAR_HINTS=y",
            "CONFIG_CFG80211_DEFAULT_PS=y", "CONFIG_CFG80211_CRDA_SUPPORT=y",
            "CONFIG_CFG80211_DEBUGFS=", "CONFIG_CFG80211_WEXT=", "CONFIG_CFG80211_KUNIT_TEST=",
            "modules",
        ]
        rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
        record_result("B3D_SG1", "cfg80211", dst, ["cfg80211.ko"], rc, out_txt, warns, dt, uenv)

    def run_drm_display_helper() -> None:
        uid = "b3d_drm_display_helper"
        uenv = make_unit_env(uid)
        b3d_stage = stage_root / "b3d_sg1/drm_display_helper"
        dst = b3d_stage / "drivers/gpu/drm/display"
        copy_clean(ksrc / "drivers/gpu/drm/display", dst)
        (dst / "Kbuild").write_text(
            "# SPDX-License-Identifier: GPL-2.0-only\n"
            "obj-m := drm_display_helper.o\n"
            "drm_display_helper-y := drm_display_helper_mod.o drm_dp_dual_mode_helper.o "
            "drm_dp_helper.o drm_dp_mst_topology.o drm_hdmi_cec_notifier_helper.o\n"
            "ccflags-y += -I$(src) -DCONFIG_DRM_DISPLAY_HELPER_MODULE=1 "
            "-DCONFIG_DRM_DISPLAY_DP_HELPER=1 -DCONFIG_DRM_DISPLAY_HDMI_CEC_NOTIFIER_HELPER=1\n",
            encoding="utf-8",
        )
        pmap = unit_pmap([(dst, "/b3d_drm_display_helper")])
        cmd = [
            "make", f"-j{unit_jobs(uid)}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
            "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
            "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
            f"KCFLAGS={pmap}", "modules",
        ]
        rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
        record_result("B3D_SG1", "drm_display_helper", dst, ["drm_display_helper.ko"], rc, out_txt, warns, dt, uenv)

    def make_usb_host_runner(ulab: str, urel: str, upatches: list[Path], ukbuild: str, uko: str):
        def _run() -> None:
            uid = f"b3d_{ulab}"
            uenv = make_unit_env(uid)
            troot = stage_root / "b3d_sg1" / ulab
            dst = troot / urel
            copy_clean(ksrc / urel, dst)
            for sib in ("host", "core", "dwc3"):
                sl = dst.parent / sib
                if not sl.exists() and (ksrc / "drivers/usb" / sib).is_dir():
                    sl.symlink_to((ksrc / "drivers/usb" / sib).resolve())
            for upatch in upatches:
                if not upatch.is_file():
                    continue
                pr = subprocess.run(
                    ["patch", "-p1", "--forward", "--batch", "-i", str(upatch)],
                    cwd=str(troot),
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                )
                if pr.returncode != 0:
                    record_result("B3D_SG1", ulab, dst, [uko], pr.returncode, pr.stdout, [], 0.0, uenv)
                    return
            (dst / "Kbuild").write_text(ukbuild, encoding="utf-8")
            sv = make_sv_for(uid, [uko], frozen_seed)
            pmap = unit_pmap([(troot, f"/{uid}"), (dst, f"/{uid}/mod")])
            cmd = [
                "make", f"-j{unit_jobs(uid)}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
                "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
                f"KBUILD_EXTRA_SYMBOLS={sv}",
                f"KCFLAGS={pmap}", "modules",
            ]
            rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
            record_result("B3D_SG1", ulab, dst, [uko], rc, out_txt, warns, dt, uenv)
        return _run

    add_task("B3D_SG1", "cfg80211", run_cfg80211)
    add_task("B3D_SG1", "drm_display_helper", run_drm_display_helper)
    add_task(
        "B3D_SG1",
        "xring-dwc3",
        make_usb_host_runner(
            "xring-dwc3",
            "drivers/usb/dwc3",
            [repo / "kernel-patches/6.18.32/0003-usb-xring-dwc3-module.patch"],
            "# SPDX-License-Identifier: GPL-2.0-only\nobj-m := xring-dwc3.o\n"
            "xring-dwc3-y := core.o trace.o host.o gadget.o ep0.o drd.o debugfs.o\n"
            "ccflags-y += -I$(src) -D__DISABLE_EXPORTS\n",
            "xring-dwc3.ko",
        ),
    )
    xhci_patches = [repo / "kernel-patches/6.18.32/0004-usb-xring-xhci-hcd-module.patch"]
    xhci_plat_txt = (ksrc / "drivers/usb/host/xhci-plat.c").read_text(encoding="utf-8", errors="replace")
    if "trace_android_vh_xhci_suspend" in xhci_plat_txt:
        xhci_patches.append(repo / "kernel-patches/6.18.67/0001-usb-xring-xhci-hcd-disable-trimmed-vh-hooks.patch")
    add_task(
        "B3D_SG1",
        "xring-xhci-hcd",
        make_usb_host_runner(
            "xring-xhci-hcd",
            "drivers/usb/host",
            xhci_patches,
            "# SPDX-License-Identifier: GPL-2.0-only\nobj-m := xring-xhci-hcd.o\n"
            "xring-xhci-hcd-y := xhci.o xhci-mem.o xhci-ext-caps.o xhci-ring.o "
            "xhci-hub.o xhci-dbg.o xhci-trace.o xhci-dbgcap.o xhci-dbgtty.o "
            "xhci-debugfs.o xhci-sideband.o xhci-plat.o\n"
            "ccflags-y += -I$(src) -D__DISABLE_EXPORTS -UCONFIG_USB_PCI\n",
            "xring-xhci-hcd.ko",
        ),
    )

    # =========================================================================
    # 2. K-3 foundations (10 std .ko)
    # =========================================================================
    k3_targets = [
        ("securelib", "xring-modules/secure/securelib", ["CONFIG_SECURE_LIB=m"], True, ["securelib.ko"]),
        ("xr_timestamp", "xring-modules/drivers/timestamp", ["CONFIG_XRING_TIMESTAMP=m"], True, ["xr_timestamp.ko"]),
        ("xr_vote_mng", "xring-modules/drivers/vote_mng", ["CONFIG_XRING_VOTE_MNG=m"], True, ["xr_vote_mng.ko"]),
        ("xr_pm_comm", "xring-modules/drivers/pm_comm", ["CONFIG_XRING_PM_COMM=m"], True, ["xr_pm_comm.ko"]),
        ("xring_sys_pm", "xring-modules/drivers/pm", ["CONFIG_XRING_SYS_PM=m"], False, ["xring_sys_pm.ko"]),
        ("l3_lp_ctrl", "xring-modules/drivers/l3/l3_lp_ctrl", ["CONFIG_XRING_L3_LP_CTRL=m"], True, ["l3_lp_ctrl.ko"]),
        ("xr_cpuidle", "xring-modules/drivers/cpuidle", ["CONFIG_XRING_CPUIDLE=m", "CONFIG_XRING_SCHED_WALT=m"], False, ["xr_cpuidle.ko"]),
        ("dsu_pmu", "xring-modules/drivers/dsu_pmu", ["CONFIG_XRING_DSU_PMU=m", "CONFIG_XRING_DSU_PMU_EVENT_COUNTER_64BITS=y"], True, ["dsu_pmu.ko"]),
        ("xring_amu", "xring-modules/drivers/cpu_sched/amu", ["CONFIG_XRING_AMU=m"], True, ["xring_amu.ko"]),
        ("xring_mpam", "xring-modules/drivers/cpu_sched/mpam", ["CONFIG_XRING_MPAM=m"], False, ["xring_mpam.ko"]),
    ]

    def make_k3_runner(label: str, rel_d: str, evars: list[str], compat: bool, exp_kos: list[str]):
        def _run() -> None:
            uid = f"k3_{label}"
            uenv = make_unit_env(uid)
            dst = stage_root / "k3" / label
            copy_clean(repo / rel_d, dst)
            pmap = unit_pmap([(dst, f"/{uid}")])
            inc_flags = [
                f"-I{k2_ws / 'xring_dt_inc'}",
                f"-I{k2_ws / 'xring-uapi'}",
                f"-I{k2_ws / 'xring-modules/include'}",
                f"-I{k2_ws / 'xring-modules/include/soc/xring/securelib'}",
                f"-I{k2_ws / 'xring-modules/include/inc'}",
                f"-I{k2_ws / 'xring-modules/drivers/cpu_sched/mpam/include'}",
                f"-I{k2_ws / 'platform/O1'}",
                f"-I{k2_ws / 'include'}",
            ]
            if label not in VENDOR_AC_K3_EXCLUDE_UNITS:
                inc_flags.insert(0, f"-imacros {vendor_ac}")
            if compat:
                inc_flags.extend(["-Wno-missing-prototypes", f"-include {k2_ws / 'include/xring_kcompat_618.h'}"])
            sv = make_sv_for(uid, exp_kos, frozen_seed)
            cmd = [
                "make", f"-j{unit_jobs(uid)}", "-C", str(k2_ws / "common"), f"O={kout}", f"M={dst}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
                "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
                f"KERNEL_SRC={k2_ws / 'common'}", f"TOP={k2_ws}", f"ROOT_DIR={k2_ws}",
                f"KCFLAGS={pmap}",
                f"EXTRA_CFLAGS={' '.join(inc_flags)}",
                f"KBUILD_EXTRA_SYMBOLS={sv}",
                *evars, "modules",
            ]
            rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
            record_result("K3", label, dst, exp_kos, rc, out_txt, warns, dt, uenv)
        return _run

    for label, rel_d, evars, compat, exp_kos in k3_targets:
        add_task("K3", label, make_k3_runner(label, rel_d, evars, compat, exp_kos))

    # =========================================================================
    # 3. B3A (54 .ko, excluding legacy audio_switch/fsa4480-i2c) -> B3B (38) ->
    #    SWITCH (canonical xring-modules/switch/fsa4480-i2c.ko) -> B2 (41) ->
    #    B1 (17) -> B3C (45)
    # =========================================================================
    def make_batch_runner(grp_name: str, label: str, rel_dir: str, kargs: list[str], extra_inc: str, expected_kos: list[str]):
        def _run() -> None:
            uid = f"{grp_name}_{label}"
            uenv = make_unit_env(uid)
            ustage = stage_root / grp_name.lower() / label
            if grp_name == "B3C":
                dst_dir = b3c_mod.ensure_b3c_unit_copied(rel_dir, repo, ustage, label)
                u_base_inc = b3c_mod.make_b3c_base_inc(repo, k2_ws, ustage, f"/{label}")
            else:
                b3a_mod.prepare_stage_root(ustage, repo)
                if rel_dir.startswith("xring-modules/drivers/modem/mediatek"):
                    mroot = "xring-modules/drivers/modem/mediatek"
                    shutil.copytree(repo / mroot, ustage / mroot, symlinks=True)
                    dst_dir = ustage / rel_dir
                elif rel_dir == "xring-modules/drivers/camera/cam_tof/vi5301":
                    shutil.copytree(repo / "xring-modules/drivers/camera", ustage / "xring-modules/drivers/camera", symlinks=True)
                    dst_dir = ustage / rel_dir
                elif grp_name == "B3B":
                    dst_dir = b3b_mod.ensure_b3b_unit_copied(rel_dir, repo, ustage, set())
                else:
                    dst_dir = b3a_mod.ensure_unit_copied(rel_dir, repo, ustage, set())
                u_base_inc = b3a_mod.make_base_inc(repo, k2_ws, ustage, f"/{label}")
            sv = make_sv_for(uid, expected_kos, frozen_seed)
            pmap = unit_pmap([(ustage, f"/{uid}"), (dst_dir, f"/{uid}/mod")])
            use_vendor_ac = (
                grp_name in VENDOR_AC_BATCH_GROUPS
                or (grp_name == "B1" and label in VENDOR_AC_B1_UNITS)
            )
            ac_flag = f"-imacros {vendor_ac} " if use_vendor_ac else ""
            cmd = [
                "make", f"-j{unit_jobs(uid)}", "-C", str(ksrc), f"O={kout}", f"M={dst_dir}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
                "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
                f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                f"KBUILD_EXTRA_SYMBOLS={sv}",
                f"KCFLAGS={pmap}",
                f"EXTRA_CFLAGS={ac_flag}{u_base_inc} {pmap} {extra_inc}",
                *kargs, "modules",
            ]
            rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
            record_result(grp_name, label, dst_dir, expected_kos, rc, out_txt, warns, dt, uenv)
        return _run

    b3a_units = [("b3a_" + u[0], u[1], u[2], u[3], u[4]) for u in b3a_mod.make_build_units() if u[0] != "fsa4480_i2c"]
    b3b_units = [("b3b_" + u[0], u[1], u[2], u[3], u[4]) for u in b3b_mod.make_build_units(repo, ksrc)]
    b2_units = [("b2_" + u[0], u[1], u[2], u[3], u[4]) for u in b2_mod.make_build_units(repo)]
    b1_units = b3a_mod._get_b1_unit_specs(repo)
    b3c_units = [("b3c_" + u[0], u[1], u[2], u[3], u[4]) for u in b3c_mod.make_build_units(repo)]

    for label, rel_dir, kargs, extra_inc, expected_kos in b3a_units:
        add_task("B3A", label, make_batch_runner("B3A", label, rel_dir, kargs, extra_inc, expected_kos))
    for label, rel_dir, kargs, extra_inc, expected_kos in b3b_units:
        add_task("B3B", label, make_batch_runner("B3B", label, rel_dir, kargs, extra_inc, expected_kos))

    # Canonical dijun xring-modules/switch/fsa4480-i2c.ko (7 exports)
    def run_switch_fsa4480() -> None:
        uid = "switch_fsa4480_i2c"
        uenv = make_unit_env(uid)
        ustage = stage_root / "switch/fsa4480_i2c"
        dst = ustage / "xring-modules/switch"
        copy_clean(repo / "xring-modules/switch", dst)
        sv = make_sv_for(uid, ["fsa4480-i2c.ko"], frozen_seed)
        pmap = unit_pmap([(ustage, f"/{uid}"), (dst, f"/{uid}/mod")])
        inc_flags = [
            f"-I{k2_ws / 'xring_dt_inc'}",
            f"-I{k2_ws / 'xring-uapi'}",
            f"-I{k2_ws / 'xring-modules/include'}",
            f"-I{k2_ws / 'xring-modules/include/inc'}",
            f"-I{repo / 'xiaomi-modules/mca'}",
            f"-I{repo / 'xiaomi-modules/mca/include'}",
            f"-I{k2_ws / 'platform/O1'}",
            f"-I{k2_ws / 'include'}",
            f"-imacros {vendor_ac}",
        ]
        cmd = [
            "make", f"-j{unit_jobs(uid)}", "-C", str(k2_ws / "common"), f"O={kout}", f"M={dst}",
            "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
            "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
            f"KERNEL_SRC={k2_ws / 'common'}", f"TOP={k2_ws}", f"ROOT_DIR={k2_ws}",
            f"KCFLAGS={pmap}",
            f"EXTRA_CFLAGS={' '.join(inc_flags)}",
            f"KBUILD_EXTRA_SYMBOLS={sv}",
            "CONFIG_SWITCH_FSA4480=m", "modules",
        ]
        rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
        record_result("SWITCH", "fsa4480-i2c", dst, ["fsa4480-i2c.ko"], rc, out_txt, warns, dt, uenv)

    add_task("SWITCH", "fsa4480-i2c", run_switch_fsa4480)

    for label, rel_dir, kargs, extra_inc, expected_kos in b2_units:
        add_task("B2", label, make_batch_runner("B2", label, rel_dir, kargs, extra_inc, expected_kos))
    for label, rel_dir, kargs, extra_inc, expected_kos in b1_units:
        add_task("B1", label, make_batch_runner("B1", label, rel_dir, kargs, extra_inc, expected_kos))
    for label, rel_dir, kargs, extra_inc, expected_kos in b3c_units:
        add_task("B3C", label, make_batch_runner("B3C", label, rel_dir, kargs, extra_inc, expected_kos))

    # =========================================================================
    # 4. K-4 (mitee, xr_mem_s1, mitee_dynamic_secmem, xr_ufs)
    # =========================================================================
    def make_k4_runner(label: str, stager: Any, extra_ecf: list[str], evars: list[str], exp_kos: list[str]):
        def _run() -> None:
            uid = f"k4_{label}"
            uenv = make_unit_env(uid)
            k4_stage = stage_root / "k4" / label
            k4_stage.mkdir(parents=True, exist_ok=True)
            mod_dir = stager(repo, k4_stage)
            sv = make_sv_for(uid, exp_kos, frozen_seed)
            ecf = [x.format(stage=str(k4_stage)) for x in extra_ecf]
            pmap = unit_pmap([(k4_stage, f"/{uid}"), (mod_dir, f"/{uid}/mod")])
            base_flags = [
                f"-imacros {vendor_ac}",
                f"-I{k2_ws / 'xring_dt_inc'}", f"-I{k2_ws / 'xring-uapi'}",
                f"-I{k2_ws / 'xring-modules/include'}", f"-I{k2_ws / 'platform/O1'}",
                f"-I{k2_ws / 'include'}", *ecf,
            ]
            cmd = [
                "make", f"-j{unit_jobs(uid)}", "-C", str(k2_ws / "common"), f"O={kout}", f"M={mod_dir}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
                "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
                f"KERNEL_SRC={k2_ws / 'common'}", f"TOP={k2_ws}", f"ROOT_DIR={k2_ws}",
                f"KCFLAGS={pmap}",
                f"EXTRA_CFLAGS={' '.join(base_flags)}",
                f"KBUILD_EXTRA_SYMBOLS={sv}",
                *evars, "modules",
            ]
            rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
            record_result("K4", label, mod_dir, exp_kos, rc, out_txt, warns, dt, uenv)
        return _run

    add_task("K4", "mitee", make_k4_runner("mitee", k4_mod.stage_mitee, [], [], ["mitee.ko"]))
    add_task("K4", "xr_mem_s1", make_k4_runner("xr_mem_s1", k4_mod.stage_xr_mem_s1, [], [], ["xr_mem_s1.ko"]))
    add_task(
        "K4",
        "mitee_dynamic_secmem",
        make_k4_runner(
            "mitee_dynamic_secmem",
            k4_mod.stage_secmem,
            ["-I{stage}/secmem_tree/xring-modules/drivers/tee/mitee/mitee/tee"],
            [],
            ["mitee_dynamic_secmem.ko"],
        ),
    )
    add_task(
        "K4",
        "xr_ufs",
        make_k4_runner(
            "xr_ufs",
            k4_mod.stage_xr_ufs,
            ["-DCONFIG_XRING_RPMB_MODULE=1", "-DCONFIG_XRING_RPMB_INTF_DEV=1"],
            ["CONFIG_XRING_UFS=m", "CONFIG_XRING_UFS_CRYPTO=y", "CONFIG_XRING_UFS_RPMB=y", "CONFIG_XRING_UFS_EMBED_CORE=y"],
            ["xr_ufs.ko"],
        ),
    )

    # =========================================================================
    # 5. K-6 (14 stock .ko)
    # =========================================================================
    k6_expected = {
        "shub_boot_prepare": ["shub_boot_prepare.ko"],
        "xr_firq": ["xr_firq.ko"],
        "shub_app_router": ["shub_app_router.ko"],
        "shub_sensor": ["shub_sensor.ko"],
        "redriver_ps5169": ["redriver.ko", "ps5169.ko"],
        "xring_usb_repeater": ["xring_usb_repeater.ko"],
        "xring_usb": ["xring_usb.ko"],
        "xrse": ["xrse.ko"],
        "npu_freq_drv": ["npu_freq_drv.ko"],
        "xring-hpc": ["xring-hpc.ko"],
        "mi_thermal_interface": ["mi_thermal_interface.ko"],
        "xring-drm": ["xring-drm.ko"],
        "xring-ade": ["xring-ade.ko"],
    }
    if not only_groups or "K6" in only_groups:
        k6_stage = stage_root / "k6"
        k6_stage.mkdir(parents=True, exist_ok=True)
        k6_plan = k6_mod.stage_k6_plan(repo, k2_ws, k6_stage)

        def make_k6_runner(label: str, mod_dir: Path, ecf: list[str], evars: list[str], exp_kos: list[str]):
            def _run() -> None:
                uid = f"k6_{label}"
                uenv = make_unit_env(uid)
                sv = make_sv_for(uid, exp_kos, frozen_seed)
                pmap = unit_pmap([(k6_stage, "/k6"), (mod_dir, f"/{uid}")])
                base_flags = [
                    f"-I{k2_ws / 'xring_dt_inc'}", f"-I{k2_ws / 'xring-uapi'}",
                    f"-I{k2_ws / 'xring-modules/include'}", f"-I{k2_ws / 'platform/O1'}",
                    f"-I{k2_ws / 'include'}", *ecf,
                ]
                cmd = [
                    "make", f"-j{unit_jobs(uid)}", "-C", str(k2_ws / "common"), f"O={kout}", f"M={mod_dir}",
                    "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
                    "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
                    f"KERNEL_SRC={k2_ws / 'common'}", f"TOP={k2_ws}", f"ROOT_DIR={k2_ws}", f"XRING_TOP={repo}",
                    f"KCFLAGS={pmap}",
                    f"EXTRA_CFLAGS={' '.join(base_flags)}",
                    f"KBUILD_EXTRA_SYMBOLS={sv}",
                    *evars, "modules",
                ]
                rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
                record_result("K6", label, mod_dir, exp_kos, rc, out_txt, warns, dt, uenv)
            return _run

        for label, mod_dir, ecf, evars in k6_plan:
            exp_kos = k6_expected.get(label, [])
            if not exp_kos:
                continue
            add_task("K6", label, make_k6_runner(label, mod_dir, ecf, evars, exp_kos))

    # =========================================================================
    # 6. K-5 (6 .ko: vpu_memmap, vdec, venc, audio_hw_soc, audio_hw_third, audio_asoc)
    # =========================================================================
    if not only_groups or "K5" in only_groups:
        def make_k5_runner(label: str, kind: str, sub: str, evars: list[str], exp_kos: list[str]):
            def _run() -> None:
                uid = f"k5_{label}"
                uenv = make_unit_env(uid)
                k5_stage = stage_root / "k5" / label
                k5_stage.mkdir(parents=True, exist_ok=True)
                root_d = k5_mod.stage_video(repo, k5_stage) if kind == "video" else k5_mod.stage_audio(repo, k5_stage)
                mod_dir = (root_d / sub) if sub else root_d
                sv = make_sv_for(uid, exp_kos, frozen_seed)
                pmap = unit_pmap([(k5_stage, f"/{uid}"), (mod_dir, f"/{uid}/mod")])
                base_flags = [
                    f"-I{k2_ws / 'xring_dt_inc'}", f"-I{k2_ws / 'xring-uapi'}",
                    f"-I{k2_ws / 'xring-modules/include'}", f"-I{k2_ws / 'platform/O1'}",
                    f"-I{k2_ws / 'include'}",
                ]
                cmd = [
                    "make", f"-j{unit_jobs(uid)}", "-C", str(k2_ws / "common"), f"O={kout}", f"M={mod_dir}",
                    "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
                    "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
                    f"KERNEL_SRC={k2_ws / 'common'}", f"TOP={k2_ws}", f"ROOT_DIR={k2_ws}", f"XRING_TOP={repo}",
                    f"KCFLAGS={pmap}",
                    f"EXTRA_CFLAGS={' '.join(base_flags)}",
                    f"KBUILD_EXTRA_SYMBOLS={sv}",
                    *evars, "modules",
                ]
                rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
                record_result("K5", label, mod_dir, exp_kos, rc, out_txt, warns, dt, uenv)
            return _run

        add_task("K5", "xring_vpu_memmap", make_k5_runner("xring_vpu_memmap", "video", "xring_vpu_memmap", [], ["xring_vpu_memmap.ko"]))
        add_task("K5", "xring_vdec", make_k5_runner("xring_vdec", "video", "vdec", [], ["xring_vdec.ko"]))
        add_task("K5", "xring_venc", make_k5_runner("xring_venc", "video", "venc", [], ["xring_venc.ko"]))
        add_task("K5", "xring_audio_hw_soc", make_k5_runner("xring_audio_hw_soc", "audio", "hw_soc", ["CONFIG_XRING_AUDIO_HW_SOC=m"], ["xring_audio_hw_soc.ko"]))
        add_task("K5", "xring_audio_hw_third", make_k5_runner("xring_audio_hw_third", "audio", "asoc/codec", [], ["xring_audio_hw_third.ko"]))
        add_task("K5", "xring_audio_asoc", make_k5_runner("xring_audio_asoc", "audio", "", ["XRING_AUDIO_SKIP_THIRD=1", "XRING_AUDIO_SKIP_HW_SOC=1", "CONFIG_XRING_AUDIO=m"], ["xring_audio_asoc.ko"]))

    # =========================================================================
    # 7. B3D_REST (10 .ko)
    # =========================================================================
    b3d_repo_units = [
        ("sched-penalty", "xring-modules/drivers/cpu_sched/walt", ["CONFIG_XRING_SCHED_PENALTY_ONLY=m"], "", ["sched-penalty.ko"]),
        ("xring_usb_adsp_v1", "xring-modules/drivers/usb/adsp", ["CONFIG_XRING_USB_ADSP_V1_ONLY=m"], f"-I{ksrc}/drivers/usb/host -I{repo}/xring-modules/drivers/audio", ["xring_usb_adsp_v1.ko"]),
        ("os_cpu_plat_common", "xring-modules/drivers/cpu_sched/xiaomi_sched", ["CONFIG_XRING_OS_CPU_PLAT_COMMON=m"], "", ["os_cpu_plat_common.ko"]),
        ("os_cpu_vip_sched", "xring-modules/drivers/cpu_sched/xiaomi_sched", ["CONFIG_XRING_OS_CPU_VIP_SCHED=m"], "", ["os_cpu_vip_sched.ko"]),
        ("xr_ip_freq_trace", "xring-modules/drivers/clk", ["CONFIG_XRING_IP_FREQ_TRACE_ONLY=m"], "", ["xr_ip_freq_trace.ko"]),
        ("fault_report", "xiaomi-modules/vendor_stability/fault_report", ["CONFIG_MI_FAULT_REPORT=m"], "", ["fault_report.ko"]),
        ("mi_wq_dynamic_priority", "xiaomi-modules/mi_wq_dynamic_priority", ["CONFIG_MI_WQ_DYNAMIC_PRIORITY=m"], "", ["mi_wq_dynamic_priority.ko"]),
        ("mem_fault_events", "xiaomi-modules/mi_memory/mem_fault_events", ["CONFIG_MI_MEM_FAULT_EVENTS=m"], "", ["mem_fault_events.ko"]),
        ("mtdoops", "xiaomi-modules/vendor_stability/mtd", ["CONFIG_MI_BOOT_MONITOR_MTDOOPS=m"], "", ["mtdoops.ko"]),
        ("mi_rss_monitor", "xiaomi-modules/mi_memory/mi_rss_monitor", ["CONFIG_MI_RSS_MONITOR=m"], "", ["mi_rss_monitor.ko"]),
    ]

    def make_b3d_rest_runner(label: str, rel_dir: str, kargs: list[str], extra_cf: str, exp_kos: list[str]):
        def _run() -> None:
            uid = f"b3d_{label}"
            uenv = make_unit_env(uid)
            b3d_stage = stage_root / "b3d_rest" / label
            dst = b3d_stage / rel_dir
            copy_clean(repo / rel_dir, dst)
            b3d_base_inc = b3d_mod.make_b3d_base_inc(repo, k2_ws, b3d_stage, f"/{uid}")
            sv = make_sv_for(uid, exp_kos, frozen_seed)
            pmap = unit_pmap([(b3d_stage, f"/{uid}"), (dst, f"/{uid}/mod")])
            cmd = [
                "make", f"-j{unit_jobs(uid)}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
                "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
                f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                f"KBUILD_EXTRA_SYMBOLS={sv}",
                f"KCFLAGS={pmap}",
                f"EXTRA_CFLAGS={b3d_base_inc} {pmap} {extra_cf}",
                *kargs, "modules",
            ]
            rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
            record_result("B3D_REST", label, dst, exp_kos, rc, out_txt, warns, dt, uenv)
        return _run

    for label, rel_dir, kargs, extra_cf, exp_kos in b3d_repo_units:
        add_task("B3D_REST", label, make_b3d_rest_runner(label, rel_dir, kargs, extra_cf, exp_kos))

    # =========================================================================
    # 8. EXT10 (10 ported XRING O1 open-source vendor modules)
    # =========================================================================
    ext10_units = [
        ("sched-walt", "xring-modules/drivers/cpu_sched/walt", SCHED_WALT_KARGS, f"-I{repo}/xring-modules/drivers/cpu_sched/xiaomi_sched", False, ["sched-walt.ko"]),
        ("cpufreq_xres", "xring-modules/drivers/cpufreq", ["CONFIG_XRING_CPUFREQ_GOV=m"], "", False, ["cpufreq_xres.ko"]),
        ("touch_boost", "xring-modules/drivers/cpu_sched/touch_boost", ["CONFIG_XRING_TOUCH_BOOST=m"], "", False, ["touch_boost.ko"]),
        ("os_cpu_qi", "xring-modules/drivers/cpu_sched/qis/qi", ["CONFIG_XRING_QOS_INHERIT=m"], "", True, ["os_cpu_qi.ko"]),
        ("os_cpu_qs", "xring-modules/drivers/cpu_sched/qis/qs", ["CONFIG_XRING_QOS_SCHED=m"], "", True, ["os_cpu_qs.ko"]),
        ("cpnv", "xring-modules/drivers/cpnv", ["CONFIG_XRING_CPNV=m"], "", False, ["cpnv.ko"]),
        ("cpq", "sibling-recovered/yupei-w-oss/block/cpq", ["CONFIG_CPQ_IOSCHED=m"], "", True, ["cpq.ko"]),
        ("xr_zram", "xring-modules/drivers/zram", ["CONFIG_XRING_ZRAM=m", "CONFIG_XRING_ZRAM_LZ4P=y"], "", False, ["xr_zram.ko"]),
        ("xring_pwm", "xring-modules/drivers/pwm", ["CONFIG_XRING_PWM=m"], "", False, ["xring_pwm.ko"]),
        ("ufs_ffu", "sibling-recovered/erhu-w-oss/drivers/scsi/mi_ufs/mi_ffu", ["CONFIG_MI_UFS_FFU=m"], f"-I{repo}/xring-modules/drivers/ufs/xring-ufs", False, ["ufs_ffu.ko"]),
    ]

    def make_ext10_runner(label: str, rel_dir: str, kargs: list[str], extra_cf: str, use_ac: bool, exp_kos: list[str]):
        def _run() -> None:
            uid = f"ext10_{label}"
            uenv = make_unit_env(uid)
            ustage = stage_root / "ext10" / label
            dst = ustage / rel_dir
            copy_clean(repo / rel_dir, dst)
            # Symlink top-level repo dirs into ustage so relative Kbuild paths (../../../include, ../xiaomi_sched, etc.) resolve
            for top_d in ("xring-modules/include", "xring-uapi", "platform", "include"):
                t_dst = ustage / top_d
                if not t_dst.exists():
                    t_dst.parent.mkdir(parents=True, exist_ok=True)
                    t_dst.symlink_to((repo / top_d).resolve())
            if rel_dir == "xring-modules/drivers/cpu_sched/walt":
                xs_dst = ustage / "xring-modules/drivers/cpu_sched/xiaomi_sched"
                if not xs_dst.exists():
                    xs_dst.symlink_to((repo / "xring-modules/drivers/cpu_sched/xiaomi_sched").resolve())
            elif rel_dir.startswith("sibling-recovered/erhu-w-oss"):
                ufs_dst = ustage / "xring-modules/drivers/ufs/xring-ufs"
                if not ufs_dst.exists():
                    ufs_dst.parent.mkdir(parents=True, exist_ok=True)
                    ufs_dst.symlink_to((repo / "xring-modules/drivers/ufs/xring-ufs").resolve())

            pmap = unit_pmap([(ustage, f"/{uid}"), (dst, f"/{uid}/mod")])
            inc_flags = [
                f"-I{k2_ws / 'xring_dt_inc'}",
                f"-I{k2_ws / 'xring-uapi'}",
                f"-I{k2_ws / 'xring-modules/include'}",
                f"-I{k2_ws / 'platform/O1'}",
                f"-I{k2_ws / 'include'}",
            ]
            if use_ac:
                inc_flags.append(f"-imacros {vendor_ac}")
            if extra_cf:
                inc_flags.append(extra_cf)

            sv = make_sv_for(uid, exp_kos, frozen_seed)
            aflags_pmap = f"-fdebug-prefix-map={Path.home()}=/host -fdebug-prefix-map={repo}=/src -fdebug-prefix-map={work_dir}=/work -fdebug-prefix-map={ustage}=/{uid} -fdebug-prefix-map={dst}=/{uid}/mod"
            cmd = [
                "make", f"-j{unit_jobs(uid)}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
                "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
                f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                f"KBUILD_EXTRA_SYMBOLS={sv}",
                f"KCFLAGS={pmap}",
                f"EXTRA_CFLAGS={' '.join(inc_flags)}",
                f"KBUILD_AFLAGS_MODULE={aflags_pmap}",
                *kargs, "modules",
            ]
            rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / f"{uid}.log")
            record_result("EXT10", label, dst, exp_kos, rc, out_txt, warns, dt, uenv)
        return _run

    for label, rel_dir, kargs, extra_cf, use_ac, exp_kos in ext10_units:
        add_task("EXT10", label, make_ext10_runner(label, rel_dir, kargs, extra_cf, use_ac, exp_kos))

    # =========================================================================
    # 9. MT6639 R2 (wlan_drv_gen4m_eap_6639.ko)
    # =========================================================================
    def run_mt6639() -> None:
        uid = "wlan_drv_gen4m_eap_6639"
        uenv = make_unit_env(uid)
        g_root = stage_root / "gen4m"
        (g_root / "xring-modules/drivers/connectivity/wlan/core").mkdir(parents=True, exist_ok=True)
        for sub in (
            "xring-modules/include",
            "xring-modules/drivers/connectivity/connfem",
            "xring-modules/drivers/connectivity/conninfra",
            "xring-modules/drivers/connectivity/wlan/adaptor",
            "xring-modules/drivers/connectivity/wlan/core/gen4m",
        ):
            if sub.endswith("gen4m"):
                copy_clean(repo / sub, g_root / sub)
            else:
                (g_root / sub).parent.mkdir(parents=True, exist_ok=True)
                (g_root / sub).symlink_to((repo / sub).resolve())
        gen4m_dir = g_root / "xring-modules/drivers/connectivity/wlan/core/gen4m"
        sv = make_sv_for(uid, ["wlan_drv_gen4m_eap_6639.ko"], frozen_seed)
        pmap = "-march=armv9.2-a " + unit_pmap([(g_root, "/gen4m"), (gen4m_dir, "/gen4m/mod")])
        cmd = [
            "make", f"-j{unit_jobs(uid)}", "-C", str(k2_ws / "common"), f"O={kout}", f"M={gen4m_dir}",
            "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
            "KBUILD_GENDWARFKSYMS_STABLE=1", modpost_warn_flag,
            f"KBUILD_EXTRA_SYMBOLS={sv}",
            f"KCFLAGS={pmap}",
            "TARGET_BUILD_VARIANT=user", "SEGMENT=SP",
            "MODULE_NAME=wlan_drv_gen4m_eap_6639",
            f"TOP={g_root}", f"ROOT_DIR={g_root}",
            f"CONFIG_MTK_WIFI_CONNV3_PATH={g_root / 'xring-modules/drivers/connectivity/conninfra'}",
            "CFG_SUPPORT_CN_6G_EXT=1",
            "DRIVER_BUILD_DATE=Tue Nov 14 22:13:20 UTC 2023",
            "modules",
        ]
        rc, out_txt, warns, dt = run_make(cmd, uenv, log_dir / "mt6639_gen4m.log")
        record_result("MT6639", "wlan_drv_gen4m_eap_6639", gen4m_dir, ["wlan_drv_gen4m_eap_6639.ko"], rc, out_txt, warns, dt, uenv)

    add_task("MT6639", "wlan_drv_gen4m_eap_6639", run_mt6639)

    t_all = time.monotonic()
    if frozen_seed:
        print(f"=== PARALLEL PASS-2 START: units={len(tasks)} workers={args.unit_workers} jobs={args.jobs} strict={args.strict_modpost} ===", flush=True)
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.unit_workers) as pool:
            futs = [pool.submit(fn) for _, _, fn in tasks]
            for f in concurrent.futures.as_completed(futs):
                f.result()
    else:
        print(f"=== SEQUENTIAL PASS START: units={len(tasks)} jobs={args.jobs} strict={args.strict_modpost} ===", flush=True)
        cur_grp = ""
        t_grp = time.monotonic()
        for grp, _lbl, fn in tasks:
            if cur_grp and grp != cur_grp:
                print(
                    f"[GROUP {cur_grp}] done in {round(time.monotonic() - t_grp, 1)}s "
                    f"(total built={len(built_kos)}, failed={len(failed_units)})",
                    flush=True,
                )
                t_grp = time.monotonic()
            cur_grp = grp
            fn()
        if cur_grp:
            print(
                f"[GROUP {cur_grp}] done in {round(time.monotonic() - t_grp, 1)}s "
                f"(total built={len(built_kos)}, failed={len(failed_units)})",
                flush=True,
            )

    total_sec = round(time.monotonic() - t_all, 1)
    # Write ONLY freshly produced exports (deterministic sorted 5-column Kbuild format)
    sv_out = work_dir / "vendor-modules.symvers"
    write_symvers(fresh_exports, sv_out)

    ko_hashes = {
        kn: sha256_file(out_ko_dir / kn)
        for kn in sorted(built_kos)
        if (out_ko_dir / kn).is_file()
    }
    if args.skip_non_stub_gate:
        non_stub_gate = make_skipped_non_stub_gate()
        print("[NON-STUB GATE SKIPPED] --skip-non-stub-gate requested", flush=True)
    else:
        non_stub_gate = check_non_stub_disasm_and_parity(
            out_ko_dir,
            clang_bin,
            require_all_targets=(not only_groups),
        )
        if not non_stub_gate["passed"]:
            print(f"[NON-STUB GATE FAIL] errors={non_stub_gate['errors']}", flush=True)
        else:
            print(
                f"[NON-STUB GATE PASS] scanned={non_stub_gate['scanned_ko_count']} "
                f"stub_hits=0 mitee_ffa=OK xr_mem_s1_tzasc=OK xrsp_callers={len(non_stub_gate['xrsp_caller_checks'])}",
                flush=True,
            )

    undefined_total = sum(u["undefined_count"] for u in undef_units)
    summary = {
        "total_units": len(results),
        "unique_kos_built": len(built_kos),
        "failed_units_count": len(failed_units),
        "warn_units_count": len(warn_units),
        "undefined_units_count": len(undef_units),
        "undefined_total": undefined_total,
        "export_conflicts_count": len(export_conflicts),
        "vmlinux_collisions_count": len(vmlinux_collisions),
        "vmlinux_symvers_duplicates_count": len(vmlinux_dups),
        "seed_symvers_duplicates_count": len(seed_dups),
        "seed_vmlinux_collisions_count": len(seed_vmlinux_collisions),
        "collected_vendor_exports": len(fresh_exports),
        "vendor_symvers_sha256": sha256_file(sv_out),
        "elapsed_sec": total_sec,
        "strict_modpost": bool(args.strict_modpost),
        "modpost_warn_flag": modpost_warn_flag,
        "non_stub_gate_status": non_stub_gate["status"],
        "non_stub_gate_passed": None if args.skip_non_stub_gate else bool(non_stub_gate["passed"]),
        "non_stub_gate": non_stub_gate,
        "export_conflicts": export_conflicts,
        "vmlinux_collisions": vmlinux_collisions,
        "vmlinux_symvers_duplicates": vmlinux_dups,
        "seed_symvers_duplicates": seed_dups,
        "seed_vmlinux_collisions": seed_vmlinux_collisions,
        "failed_units": failed_units,
        "undef_units": undef_units,
        "warn_units": warn_units,
        "built_kos": dict(sorted(built_kos.items())),
        "ko_sha256": ko_hashes,
        "results": sorted(results, key=lambda r: (r["group"], r["unit"])),
    }
    (work_dir / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(
        f"=== BUILD DONE in {total_sec}s: units={len(results)} unique_kos={len(built_kos)} "
        f"failed={len(failed_units)} warns={len(warn_units)} undef_units={len(undef_units)} "
        f"undef_total={undefined_total} conflicts={len(export_conflicts)} "
        f"vmlinux_collisions={len(vmlinux_collisions)} non_stub_gate={non_stub_gate['status']} "
        f"modpost_flag={modpost_warn_flag!r} "
        f"vendor_exports={len(fresh_exports)} sv_sha256={summary['vendor_symvers_sha256'][:16]} ===",
        flush=True,
    )
    ok_all = (
        not failed_units
        and not export_conflicts
        and not vmlinux_collisions
        and not vmlinux_dups
        and not seed_dups
        and not seed_vmlinux_collisions
        and (args.skip_non_stub_gate or bool(non_stub_gate["passed"]))
        and (not args.strict_modpost or not undef_units)
    )
    return 0 if ok_all else 1


if __name__ == "__main__":
    raise SystemExit(main())
