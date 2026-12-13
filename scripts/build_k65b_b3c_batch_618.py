#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reproducible Linux 6.18.32-4k builder and gate runner for XRING O1 K-6.5b-Batch3C
(45 modules: all 43 Blocked_MCA_Omitted_Headers + xr_kdump + xr_minidump).

Subgroups:
  - SG1 (5 .ko):  mca_platform_{buckchg,cp,fg_ic_ops,wireless}_class, mca_strategy_fg_class
  - SG2 (7 .ko):  mca_charge_mievent, charger_partition, mca_protocol_pd_class,
                  mca_xring_usb, ex_pd_protocol, protocol_pd_manager, mca_pd_auth
  - SG3 (8 .ko):  sc8510, sc8577, sc8581, bq27z561, nuvolta_1652,
                  sc96231_comp, sc9625_comp, subpmic_sc6601a_driver
  - SG5 (4 .ko):  xm_utils, nanosic_platform, xm_charger, xm_battmngr_init
  - SG4 (19 .ko): mca_{bmd,connector_antiburn,ibat_ocp_monitor,lpd_detect,path_control,vbat_ovp_monitor},
                  mca_smart_charge, mca_{basic_wireless,quick_wireless,wireless_revchg},
                  mca_{buckchg_jeita,charger_thermal,strategy_buckchg,strategy_quickchg},
                  mca_strategy_fg_comp, mca_business_{battery,charger}_comp,
                  mca_{subpmic,xring_o1}_sysfs
  - SG6 (2 .ko):  xr_kdump, xr_minidump

100% pure offline offline. Never mutates historical B1/B2/B3A/B3B outputs.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True

SG1_MCA_CLASSES_KOS = (
    "mca_platform_buckchg_class.ko",
    "mca_platform_cp_class.ko",
    "mca_platform_fg_ic_ops.ko",
    "mca_platform_wireless_class.ko",
    "mca_strategy_fg_class.ko",
)
SG2_MCA_PROTOCOL_USB_KOS = (
    "mca_charge_mievent.ko",
    "charger_partition.ko",
    "mca_protocol_pd_class.ko",
    "mca_xring_usb.ko",
    "ex_pd_protocol.ko",
    "protocol_pd_manager.ko",
    "mca_pd_auth.ko",
)
SG3_MCA_HW_IC_KOS = (
    "sc8510.ko",
    "sc8577.ko",
    "sc8581.ko",
    "bq27z561.ko",
    "nuvolta_1652.ko",
    "sc96231_comp.ko",
    "sc9625_comp.ko",
    "subpmic_sc6601a_driver.ko",
)
SG5_MCA_POGO_KOS = (
    "xm_utils.ko",
    "nanosic_platform.ko",
    "xm_charger.ko",
    "xm_battmngr_init.ko",
)
SG4_MCA_STRATEGY_BIZ_KOS = (
    "mca_bmd.ko",
    "mca_connector_antiburn.ko",
    "mca_ibat_ocp_monitor.ko",
    "mca_lpd_detect.ko",
    "mca_path_control.ko",
    "mca_vbat_ovp_monitor.ko",
    "mca_smart_charge.ko",
    "mca_basic_wireless.ko",
    "mca_quick_wireless.ko",
    "mca_wireless_revchg.ko",
    "mca_buckchg_jeita.ko",
    "mca_charger_thermal.ko",
    "mca_strategy_buckchg.ko",
    "mca_strategy_quickchg.ko",
    "mca_strategy_fg_comp.ko",
    "mca_business_battery_comp.ko",
    "mca_business_charger_comp.ko",
    "mca_subpmic_sysfs.ko",
    "mca_xring_o1_sysfs.ko",
)
SG6_GKI618_DFX_KOS = (
    "xr_kdump.ko",
    "xr_minidump.ko",
)

ALL_BATCH3C_KOS = (
    SG1_MCA_CLASSES_KOS
    + SG2_MCA_PROTOCOL_USB_KOS
    + SG3_MCA_HW_IC_KOS
    + SG5_MCA_POGO_KOS
    + SG4_MCA_STRATEGY_BIZ_KOS
    + SG6_GKI618_DFX_KOS
)
assert len(ALL_BATCH3C_KOS) == 45 and len(set(ALL_BATCH3C_KOS)) == 45

PAIRED_B3A_FOR_QEMU = (
    "mca_workqueue.ko",
    "external_tcpc.ko",
)
PAIRED_B3B_FOR_QEMU = (
    "hwid.ko",
    "miev.ko",
    "mca_sysfs.ko",
    "mca_event.ko",
    "mca_log.ko",
    "mca_platform_base.ko",
    "mca_parse_dts.ko",
    "mca_hwid.ko",
    "mca_common.ko",
    "mca_strategy_class.ko",
    "mca_protocol_class.ko",
    "mca_protocol_qc_class.ko",
    "mca_platform_subpmic_cid_class.ko",
    "mca_charge_interface.ko",
    "mca_platform_bc12_class.ko",
    "mca_platform_loadsw_class.ko",
)


def _load_mod(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def make_build_units(repo: Path) -> list[tuple[str, str, list[str], str, list[str]]]:
    usb_inc = (
        f"-I{repo}/xring-modules/drivers/usb "
        f"-I{repo}/xring-modules/include/soc/xring"
    )
    mon_inc = f"-I{repo}/xiaomi-modules/mca/mca_hardware_monitor/inc"
    return [
        # --- SG1: MCA Platform & FG Classes (5 .ko) ---
        ("mca_platform_buckchg_class", "xiaomi-modules/mca/mca_platform",
         ["CONFIG_MCA_PLATFORM_BUCKCHG_ONLY=m"], "", ["mca_platform_buckchg_class.ko"]),
        ("mca_platform_cp_class", "xiaomi-modules/mca/mca_platform",
         ["CONFIG_MCA_PLATFORM_CP_ONLY=m"], "", ["mca_platform_cp_class.ko"]),
        ("mca_platform_fg_ic_ops", "xiaomi-modules/mca/mca_platform",
         ["CONFIG_MCA_PLATFORM_FG_IC_ONLY=m"], "", ["mca_platform_fg_ic_ops.ko"]),
        ("mca_platform_wireless_class", "xiaomi-modules/mca/mca_platform",
         ["CONFIG_MCA_PLATFORM_WIRELESS_ONLY=m"], "", ["mca_platform_wireless_class.ko"]),
        ("mca_strategy_fg_class", "xiaomi-modules/mca/mca_strategy/strategy_fg",
         ["CONFIG_MCA_STRATEGY_FG_CLASS_ONLY=m"], "", ["mca_strategy_fg_class.ko"]),

        # --- SG2: MCA Protocol / PD / USB / Shared Memory / MiEvent (7 .ko) ---
        ("mca_charge_mievent", "xiaomi-modules/mca/mca_common",
         ["CONFIG_MCA_CHARGE_MIEVENT_ONLY=m"], "-DCONFIG_MIEV_MODULE=1",
         ["mca_charge_mievent.ko"]),
        ("charger_partition", "xiaomi-modules/mca/mca_shared_memory",
         ["CONFIG_XM_POWER_SUPPLY=m"], "", ["charger_partition.ko"]),
        ("mca_protocol_pd_class", "xiaomi-modules/mca/mca_protocol/protocol_pd",
         ["CONFIG_MCA_PROTOCOL_PD=m"], "", ["mca_protocol_pd_class.ko"]),
        ("mca_xring_usb", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601",
         ["CONFIG_MCA_XRING_USB=m"], usb_inc, ["mca_xring_usb.ko"]),
        ("ext_tcpc_mgr", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc",
         ["CONFIG_MCA_PROTOCOL_EXTERNAL_TCPC=m", "CONFIG_MCA_SKIP_EXTERNAL_TCPC_CORE=y"],
         "-DCONFIG_TCPC_CLASS=1 -DCONFIG_USB_POWER_DELIVERY=1",
         ["ex_pd_protocol.ko", "protocol_pd_manager.ko"]),
        ("mca_pd_auth", "xiaomi-modules/mca/mca_strategy/strategy_pd",
         ["CONFIG_XM_POWER_SUPPLY=m"], "", ["mca_pd_auth.ko"]),

        # --- SG3: MCA Hardware IC Drivers (8 .ko) ---
        ("sc8510", "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8510",
         ["CONFIG_MCA_CHARGER_PUMP_SC8510=m"], "", ["sc8510.ko"]),
        ("sc8577", "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8577",
         ["CONFIG_MCA_CHARGER_PUMP_SC8577=m"], "", ["sc8577.ko"]),
        ("sc8581", "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8581",
         ["CONFIG_MCA_EXTERNAL_CP=m"], "", ["sc8581.ko"]),
        ("bq27z561", "xiaomi-modules/mca/mca_hardware_ic/fuelgauge_ic/bq27z561",
         ["CONFIG_MCA_EXTERNAL_FG=m"], "", ["bq27z561.ko"]),
        ("nuvolta_1652", "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652",
         ["CONFIG_MCA_EXTERNAL_WIRELESS=m"], "", ["nuvolta_1652.ko"]),
        ("sc96231_tx", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx",
         ["CONFIG_MCA_EXTERNAL_WIRELESS_SC96231_TX=m"], "", ["sc96231_comp.ko"]),
        ("sc9625_tx", "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx",
         ["CONFIG_MCA_EXTERNAL_WIRELESS_SC9625_TX=m"], "", ["sc9625_comp.ko"]),
        ("mca_hardware_monitor_early", "xiaomi-modules/mca/mca_hardware_monitor",
         ["CONFIG_MCA_HW_MON_EARLY_ONLY=m"], "",
         ["mca_connector_antiburn.ko", "mca_lpd_detect.ko",
          "mca_vbat_ovp_monitor.ko", "mca_ibat_ocp_monitor.ko"]),
        ("subpmic_sc6601a_driver", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601",
         ["CONFIG_MCA_XM_SUBPMIC_SC6601A_DRIVER=m"], f"{usb_inc} {mon_inc}",
         ["subpmic_sc6601a_driver.ko"]),

        # --- SG5: MCA Pogo / Battmngr (4 .ko) ---
        ("xm_utils", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/utils",
         ["CONFIG_XM_POGO_DRIVER=m"], "", ["xm_utils.ko"]),
        ("nanosic_platform", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/extSOC",
         ["CONFIG_XM_POGO_DRIVER=m"], "", ["nanosic_platform.ko"]),
        ("xm_charger", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr",
         ["CONFIG_XM_POGO_DRIVER=m"], "", ["xm_charger.ko"]),
        ("xm_battmngr_init", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/init",
         ["CONFIG_XM_POGO_DRIVER=m"], "", ["xm_battmngr_init.ko"]),

        # --- SG4: MCA Strategy / Business / Monitor / Sysfs (15 remaining .ko) ---
        ("mca_smart_charge", "xiaomi-modules/mca/mca_smart_charge",
         ["CONFIG_XM_POWER_SUPPLY=m"], "", ["mca_smart_charge.ko"]),
        ("mca_strategy_wireless", "xiaomi-modules/mca/mca_strategy/strategy_wireless",
         ["CONFIG_XM_POWER_SUPPLY=m"], "",
         ["mca_basic_wireless.ko", "mca_quick_wireless.ko", "mca_wireless_revchg.ko"]),
        ("mca_hardware_monitor_late", "xiaomi-modules/mca/mca_hardware_monitor",
         ["CONFIG_MCA_HW_MON_LATE_ONLY=m"], "",
         ["mca_bmd.ko", "mca_path_control.ko"]),
        ("mca_strategy_charger", "xiaomi-modules/mca/mca_strategy/strategy_charger",
         ["CONFIG_XM_POWER_SUPPLY=m"], "",
         ["mca_buckchg_jeita.ko", "mca_charger_thermal.ko",
          "mca_strategy_buckchg.ko", "mca_strategy_quickchg.ko"]),
        ("mca_strategy_fg_comp", "xiaomi-modules/mca/mca_strategy/strategy_fg",
         ["CONFIG_MCA_STRATEGY_FG_COMP_ONLY=m"], "", ["mca_strategy_fg_comp.ko"]),
        ("mca_business_battery", "xiaomi-modules/mca/mca_business/business_battery",
         ["CONFIG_XM_POWER_SUPPLY=m"], "", ["mca_business_battery_comp.ko"]),
        ("mca_business_charger", "xiaomi-modules/mca/mca_business/business_charger",
         ["CONFIG_XM_POWER_SUPPLY=m"], "", ["mca_business_charger_comp.ko"]),
        ("mca_platform_sysfs", "xiaomi-modules/mca/mca_platform_sysfs",
         ["CONFIG_MCA_SUBPMIC_SYSFS=m", "CONFIG_MCA_XRING_O1_SYSFS=m"], "",
         ["mca_subpmic_sysfs.ko", "mca_xring_o1_sysfs.ko"]),

        # --- SG6: GKI-6.18 DFX Adaptations (2 .ko) ---
        ("xr_kdump", "xring-modules/drivers/xr_kdump",
         ["CONFIG_XRING_KDUMP=m"], "", ["xr_kdump.ko"]),
        ("xr_minidump", "xring-modules/drivers/xr_minidump",
         ["CONFIG_XRING_MINIDUMP=m"], "", ["xr_minidump.ko"]),
    ]


def ensure_b3c_unit_copied(rel_dir: str, repo: Path, stage_root: Path, label: str) -> Path:
    dst = stage_root / label / rel_dir
    if dst.exists():
        shutil.rmtree(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(repo / rel_dir, dst)
    # Wire sibling relative includes (../../../../mca_hardware_monitor/inc & ../extSOC)
    if rel_dir.startswith("xiaomi-modules/mca/"):
        mon_inc_dst = stage_root / label / "xiaomi-modules/mca/mca_hardware_monitor/inc"
        if not mon_inc_dst.exists():
            mon_inc_dst.parent.mkdir(parents=True, exist_ok=True)
            mon_inc_dst.symlink_to(repo / "xiaomi-modules/mca/mca_hardware_monitor/inc")
    if rel_dir.endswith("/mca_pogo/battmngr"):
        ext_dst = dst.parent / "extSOC"
        if not ext_dst.exists():
            ext_dst.symlink_to(repo / "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/extSOC")
    return dst


def make_b3c_base_inc(repo: Path, k2_ws: Path, stage_root: Path, remap_prefix: str = "/b3c") -> str:
    return (
        f"-I{repo}/xiaomi-modules/mca/include "
        f"-I{repo}/xring-modules/include -I{repo}/xring-uapi "
        f"-I{repo}/include -I{k2_ws}/xring_dt_inc "
        f"-I{repo}/sibling-recovered/vili-r-oss/include/linux "
        f"-I{repo}/sibling-recovered/yupei-w-oss/include "
        f"-fdebug-prefix-map={stage_root}={remap_prefix} "
        f"-ffile-prefix-map={stage_root}={remap_prefix} "
        f"-fmacro-prefix-map={stage_root}={remap_prefix} "
        f"-fdebug-prefix-map={repo}=/repo "
        f"-ffile-prefix-map={repo}=/repo "
        f"-fmacro-prefix-map={repo}=/repo"
    )


def verify_mievent_tables_vs_os4(llvm_readelf: Path, our_ko: Path, os4_ko: Path) -> dict:
    """Byte-for-byte ELF symbol payload comparison of the 3 OS4 mievent tables."""
    def extract_sym(ko: Path, sym_name: str) -> bytes:
        secs_out = subprocess.check_output([str(llvm_readelf), "-SW", str(ko)], text=True)
        sec_off: dict[int, int] = {}
        for ln in secs_out.splitlines():
            m = re.match(r"\s*\[\s*(\d+)\]\s+\S+\s+\S+\s+[0-9a-f]+\s+([0-9a-f]+)\s+([0-9a-f]+)", ln)
            if m:
                sec_off[int(m.group(1))] = int(m.group(2), 16)
        syms_out = subprocess.check_output([str(llvm_readelf), "-sW", str(ko)], text=True)
        for ln in syms_out.splitlines():
            parts = ln.split()
            if len(parts) >= 8 and parts[7] == sym_name:
                val = int(parts[1], 16)
                sz = int(parts[2], 0)
                shndx = int(parts[6])
                raw = ko.read_bytes()
                off = sec_off[shndx] + val
                return raw[off:off + sz]
        raise KeyError(f"{sym_name} not found in {ko}")

    tables = {}
    all_ok = True
    for name, expected_sz in (
        ("g_charge_mievent_info", 63 * 560),
        ("g_upload_type_plug_info", 55 * 8),
        ("g_upload_type_time_info", 8 * 16),
    ):
        a = extract_sym(our_ko, name)
        b = extract_sym(os4_ko, name)
        eq = (a == b) and (len(a) == expected_sz)
        if not eq:
            all_ok = False
        tables[name] = {
            "our_bytes": len(a),
            "os4_bytes": len(b),
            "expected_bytes": expected_sz,
            "byte_exact_match": eq,
        }
    return {"all_byte_exact": all_ok, "tables": tables}


def verify_os4_feature_imports(llvm_nm: Path, kos_map: dict[str, Path]) -> dict:
    checks = {
        "mca_charge_mievent.ko": ["cdev_tevent_alloc", "cdev_tevent_add_int", "cdev_tevent_add_str", "cdev_tevent_write", "cdev_tevent_destroy"],
        "ex_pd_protocol.ko": ["tcpc_dev_get_by_name", "tcpci_ops_get_antiburn_status", "tcpm_dpm_pd_request"],
        "protocol_pd_manager.ko": ["tcpc_class", "tcpc_dev_get_by_name", "tcpm_inquire_cc_polarity"],
        "subpmic_sc6601a_driver.ko": ["mca_lpd_get_reg", "xr_usb_port_of_get", "xr_usb_port_of_put"],
        "xr_kdump.ko": ["register_kprobe", "unregister_kprobe"],
        "xr_minidump.ko": ["register_kprobe", "unregister_kprobe"],
    }
    res = {}
    all_ok = True
    for kn, req_syms in checks.items():
        out = subprocess.check_output([str(llvm_nm), "-u", str(kos_map[kn])], text=True)
        undefs = {ln.split()[-1] for ln in out.splitlines() if ln.strip()}
        missing = [s for s in req_syms if s not in undefs]
        if missing:
            all_ok = False
        res[kn] = {"required": req_syms, "missing": missing, "ok": not missing}
    return {"all_ok": all_ok, "modules": res}


def build_pass(
    pass_name: str,
    b3a_mod,
    repo: Path,
    ksrc: Path,
    k2_ws: Path,
    kout: Path,
    clang_bin: Path,
    vendor_symvers: Path,
    prev_unified_symvers: Path,
    pass_root: Path,
    out_ko_dir: Path,
    jobs: int,
    strip_btf: bool,
    build_qemu_tests: bool = False,
    qemu_out_root: Path | None = None,
    b3a_kos_dir: Path | None = None,
    b3b_kos_dir: Path | None = None,
    b3b_relinked_dir: Path | None = None,
) -> tuple[dict[str, Path], dict[str, Path], dict[str, tuple[str, str, str, str]], dict]:
    if pass_root.exists():
        shutil.rmtree(pass_root)
    stage_root = pass_root / "stage"
    log_dir = pass_root / "logs"
    unstrip_dir = pass_root / "unstripped"
    for d in (stage_root, log_dir, unstrip_dir, out_ko_dir):
        d.mkdir(parents=True, exist_ok=True)

    env = b3a_mod.make_env(clang_bin, pass_root / "tmp")
    llvm_strip = clang_bin / "llvm-strip"
    llvm_readelf = clang_bin / "llvm-readelf"

    os4_vs = b3a_mod.parse_symvers(vendor_symvers)
    prev_vs = b3a_mod.parse_symvers(prev_unified_symvers)
    b3c_stems = {k[:-3] for k in ALL_BATCH3C_KOS}
    merged_map = {s: r for s, r in os4_vs.items() if Path(r[1]).name not in b3c_stems}
    for s, r in prev_vs.items():
        if Path(r[1]).name not in b3c_stems:
            merged_map[s] = (r[0], Path(r[1]).name, r[2], r[3])

    base_inc = make_b3c_base_inc(repo, k2_ws, stage_root, "/b3c")
    units = make_build_units(repo)
    built_stripped: dict[str, Path] = {}
    built_unstripped: dict[str, Path] = {}
    batch_exports: dict[str, tuple[str, str, str, str]] = {}
    unit_stats: list[dict] = []

    for label, rel_dir, kargs, extra_cflags, expected_kos in units:
        t0 = time.monotonic()
        dst = ensure_b3c_unit_copied(rel_dir, repo, stage_root, label)
        u_stems = {k[:-3] for k in expected_kos}
        sv_file = pass_root / f"{label}.symvers"
        b3a_mod.write_symvers(
            {s: r for s, r in merged_map.items() if Path(r[1]).name not in u_stems},
            sv_file,
        )
        cmd = [
            "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
            "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
            f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
            f"KBUILD_EXTRA_SYMBOLS={sv_file}",
            f"EXTRA_CFLAGS={base_inc} {extra_cflags}",
            *kargs, "modules",
        ]
        res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (log_dir / f"{label}.log").write_text(res.stdout, encoding="utf-8")
        warns = b3a_mod.filter_real_warnings(res.stdout)
        dt = round(time.monotonic() - t0, 2)
        if res.returncode != 0 or warns:
            print(f"[FAIL] {pass_name}/{label} rc={res.returncode} warns={len(warns)} ({dt:.2f}s)", file=sys.stderr)
            print("\n".join(res.stdout.splitlines()[-50:]), file=sys.stderr)
            raise SystemExit(f"Build failed on unit {label}")

        u_exp = b3a_mod.parse_symvers(dst / "Module.symvers")
        for sym, rec in u_exp.items():
            nrec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
            if sym in batch_exports:
                raise SystemExit(f"Duplicate Batch3C export: {sym}")
            batch_exports[sym] = nrec
            merged_map[sym] = nrec

        for kn in expected_kos:
            src_ko = dst / kn
            if not src_ko.is_file():
                hits = list(dst.rglob(kn))
                if not hits:
                    raise SystemExit(f"Expected {kn} not produced in unit {label}")
                src_ko = hits[0]
            ust = unstrip_dir / kn
            shutil.copy2(src_ko, ust)
            st = out_ko_dir / kn
            subprocess.run(b3a_mod.strip_ko_cmd(llvm_strip, st, src_ko, strip_btf), env=env, check=True)
            built_unstripped[kn] = ust
            built_stripped[kn] = st

        ex_cnt = sum(1 for s, r in u_exp.items() if s in os4_vs and os4_vs[s][0] == r[0])
        dl_cnt = sum(1 for s, r in u_exp.items() if s in os4_vs and os4_vs[s][0] != r[0])
        unit_stats.append({
            "unit": label,
            "rel_dir": rel_dir,
            "kos": expected_kos,
            "warnings": 0,
            "exports": len(u_exp),
            "os4_exact": ex_cnt,
            "os4_delta": dl_cnt,
            "elapsed_sec": dt,
        })
        print(f"[OK] {pass_name}/{label:28s} kos={len(expected_kos)} exp={len(u_exp):3d} (exact={ex_cnt:3d} delta={dl_cnt:2d}) {dt:.2f}s")

    assert set(built_stripped.keys()) == set(ALL_BATCH3C_KOS)

    qemu_kos_built: list[str] = []
    if build_qemu_tests and qemu_out_root is not None:
        qt_out = qemu_out_root / "qemu_test_kos"
        ql_dir = qemu_out_root / "qemu_linked"
        for d in (qt_out, ql_dir):
            if d.exists():
                shutil.rmtree(d)
            d.mkdir(parents=True)
        for kn, kp in built_stripped.items():
            shutil.copy2(kp, ql_dir / kn)
        # Copy paired real B3A and B3B modules
        if b3a_kos_dir:
            for pko in PAIRED_B3A_FOR_QEMU:
                src = (b3b_relinked_dir / pko) if (b3b_relinked_dir and (b3b_relinked_dir / pko).is_file()) else (b3a_kos_dir / pko)
                if src.is_file():
                    shutil.copy2(src, ql_dir / pko)
        if b3b_kos_dir:
            for pko in PAIRED_B3B_FOR_QEMU:
                src = (b3b_relinked_dir / pko) if (b3b_relinked_dir and (b3b_relinked_dir / pko).is_file()) else (b3b_kos_dir / pko)
                if src.is_file():
                    shutil.copy2(src, ql_dir / pko)

        # BTF-stripped runtime test copies
        for sample in ("mca_charge_mievent.ko", "xm_utils.ko", "xr_kdump.ko"):
            dst_nb = qt_out / (sample[:-3] + "_nobtf.ko")
            subprocess.run(
                b3a_mod.strip_ko_cmd(llvm_strip, dst_nb, built_unstripped[sample], True),
                env=env, check=True,
            )
            qemu_kos_built.append(dst_nb.name)

        kunit_src = repo / "tests/kunit_k65b_b3c"
        if kunit_src.is_dir():
            qt_stage = pass_root / "stage_qemu_tests"
            shutil.copytree(kunit_src, qt_stage)
            mock_sv_src = pass_root / "qt_extra.symvers"
            b3a_mod.write_symvers(merged_map, mock_sv_src)
            usb_inc = f"-I{repo}/xring-modules/drivers/usb -I{repo}/xring-modules/include/soc/xring"
            mon_inc = f"-I{repo}/xiaomi-modules/mca/mca_hardware_monitor/inc"
            qcmd = [
                "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={qt_stage}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                f"KBUILD_EXTRA_SYMBOLS={mock_sv_src}",
                f"EXTRA_CFLAGS={base_inc} {usb_inc} {mon_inc}",
                "modules",
            ]
            qr = subprocess.run(qcmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            (log_dir / "qemu_tests.log").write_text(qr.stdout, encoding="utf-8")
            if qr.returncode != 0:
                print(qr.stdout[-3000:], file=sys.stderr)
                raise SystemExit("QEMU test module build failed")
            mock_sv = b3a_mod.parse_symvers(qt_stage / "Module.symvers")
            ql_sym_map = dict(merged_map)
            diff_syms: set[str] = set()
            for sym, rec in mock_sv.items():
                nrec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
                if sym in ql_sym_map and ql_sym_map[sym][0] != nrec[0]:
                    diff_syms.add(sym)
                ql_sym_map[sym] = nrec
            relinked: list[str] = []
            if diff_syms:
                for r_label, r_rel, r_kargs, r_ecflags, r_expected in units:
                    needs = any(
                        bool(b3a_mod.read_elf_info(llvm_readelf, built_stripped[kn])[1] & diff_syms)
                        for kn in r_expected
                    )
                    if not needs:
                        continue
                    r_dst = stage_root / r_label / r_rel
                    for pat in ("*.ko", "*.mod", "*.mod.c", "*.mod.o", "Module.symvers"):
                        for f in r_dst.glob(pat):
                            f.unlink()
                    r_stems = {k[:-3] for k in r_expected}
                    r_sv = pass_root / "qemu_unit_extra.symvers"
                    b3a_mod.write_symvers(
                        {s: r for s, r in ql_sym_map.items() if Path(r[1]).name not in r_stems},
                        r_sv,
                    )
                    rr = subprocess.run(
                        ["make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={r_dst}",
                         "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                         f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                         f"KBUILD_EXTRA_SYMBOLS={r_sv}",
                         f"EXTRA_CFLAGS={base_inc} {r_ecflags}",
                         *r_kargs, "modules"],
                        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                    )
                    if rr.returncode != 0:
                        print(rr.stdout[-2500:], file=sys.stderr)
                        raise SystemExit(f"qemu_linked relink failed: {r_label}")
                    for sym, rec in b3a_mod.parse_symvers(r_dst / "Module.symvers").items():
                        nrec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
                        if sym in ql_sym_map and ql_sym_map[sym][0] != nrec[0]:
                            diff_syms.add(sym)
                        ql_sym_map[sym] = nrec
                    for kn in r_expected:
                        src_r = r_dst / kn
                        if not src_r.is_file():
                            src_r = next(r_dst.rglob(kn))
                        subprocess.run(
                            b3a_mod.strip_ko_cmd(llvm_strip, ql_dir / kn, src_r, strip_btf),
                            env=env, check=True,
                        )
                    relinked.append(r_label)
                # Also relink live_probe if any B3C export CRC shifted
                lp_ko = qt_stage / "xring_k65b_b3c_live_probe.ko"
                if lp_ko.is_file():
                    for pat in ("xring_k65b_b3c_live_probe.ko", "xring_k65b_b3c_live_probe.mod*"):
                        for f in qt_stage.glob(pat):
                            f.unlink()
                    lp_sv = pass_root / "lp_extra.symvers"
                    b3a_mod.write_symvers({k: v for k, v in ql_sym_map.items() if k not in mock_sv}, lp_sv)
                    subprocess.run(
                        ["make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={qt_stage}",
                         "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                         f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                         f"KBUILD_EXTRA_SYMBOLS={lp_sv}",
                         f"EXTRA_CFLAGS={base_inc} {usb_inc} {mon_inc}",
                         "modules"],
                        env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    )
            for qko in sorted(qt_stage.glob("*.ko")):
                shutil.copy2(qko, qt_out / qko.name)
                qemu_kos_built.append(qko.name)
            print(f"[OK] {pass_name}/qemu_tests built {len(qemu_kos_built)} .ko, relinked {len(relinked)} units (diff_syms={len(diff_syms)})")

    meta = {
        "pass": pass_name,
        "units": unit_stats,
        "total_kos": len(built_stripped),
        "total_exports": len(batch_exports),
        "qemu_test_kos": sorted(qemu_kos_built),
    }
    return built_stripped, built_unstripped, batch_exports, meta


def run_unified_b1b2b3a3b3c(
    b3a_mod,
    b3b_mod,
    repo: Path,
    ksrc: Path,
    k2_ws: Path,
    kout: Path,
    work_dir: Path,
    report_dir: Path,
    vendor_symvers: Path,
    b1_kos_dir: Path,
    b2_kos_dir: Path,
    b3a_kos_dir: Path,
    b3b_kos_dir: Path,
    b3b_relinked_dir: Path,
    prev_unified_symvers: Path,
    b3c_exports: dict[str, tuple[str, str, str, str]],
    b3c_kos_map: dict[str, Path],
    part_roots: list[tuple[str, Path]],
    args: argparse.Namespace,
    env: dict[str, str],
    llvm_strip: Path,
    llvm_readelf: Path,
    llvm_objdump: Path,
) -> dict:
    """Topological fixed-point relink across B1 (17) + B2 (41) + B3A (55) + B3B (38)
    + B3C (45) = 196 modules without mutating historical B1/B2/B3A/B3B outputs."""
    os4_vs = b3a_mod.parse_symvers(vendor_symvers)
    prev_exp = b3a_mod.parse_symvers(prev_unified_symvers)

    overlap = sorted(set(prev_exp) & set(b3c_exports))
    if overlap:
        raise SystemExit(f"Cross-batch export collision with B1..B3B: {overlap[:20]}")

    unified_exp: dict[str, tuple[str, str, str, str]] = {}
    for sym, rec in prev_exp.items():
        unified_exp[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])
    for sym, rec in b3c_exports.items():
        unified_exp[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])

    all_196_kos = (
        list(b3a_mod.ALL_BATCH1_KOS)
        + list(b3a_mod.ALL_BATCH2_KOS)
        + list(b3a_mod.ALL_BATCH3A_KOS)
        + list(b3b_mod.ALL_BATCH3B_KOS)
        + list(ALL_BATCH3C_KOS)
    )
    assert len(all_196_kos) == 196 and len(set(all_196_kos)) == 196

    def pick_prev(base_dir: Path, kn: str) -> Path:
        rl = b3b_relinked_dir / kn
        return rl if rl.is_file() else (base_dir / kn)

    raw_kos_map: dict[str, Path] = {}
    for k in b3a_mod.ALL_BATCH1_KOS:
        raw_kos_map[k] = pick_prev(b1_kos_dir, k)
    for k in b3a_mod.ALL_BATCH2_KOS:
        raw_kos_map[k] = pick_prev(b2_kos_dir, k)
    for k in b3a_mod.ALL_BATCH3A_KOS:
        raw_kos_map[k] = pick_prev(b3a_kos_dir, k)
    for k in b3b_mod.ALL_BATCH3B_KOS:
        raw_kos_map[k] = pick_prev(b3b_kos_dir, k)
    raw_kos_map.update(b3c_kos_map)

    before_mism = b3a_mod.audit_internal_versions_crc(llvm_readelf, raw_kos_map, unified_exp)
    print(f"[UNIFIED-BEFORE] B1+B2+B3A+B3B+B3C (196 .ko) internal_crc_mism={len(before_mism)}")

    b2_mod = _load_mod("b2_builder_mod", repo / "scripts/build_k65b_b2_batch_618.py")
    all_units = (
        b3a_mod._get_b1_unit_specs(repo)
        + [("b2_" + u[0], u[1], u[2], u[3], u[4]) for u in b2_mod.make_build_units(repo)]
        + [("b3a_" + u[0], u[1], u[2], u[3], u[4]) for u in b3a_mod.make_build_units()]
        + [("b3b_" + u[0], u[1], u[2], u[3], u[4]) for u in b3b_mod.make_build_units(repo, ksrc)]
        + [("b3c_" + u[0], u[1], u[2], u[3], u[4]) for u in make_build_units(repo)]
    )
    ko_to_unit = {kn: u for u in all_units for kn in u[4]}

    u_root = work_dir / "unified_b1b2b3a3b3c"
    if u_root.exists():
        shutil.rmtree(u_root)
    u_kos_dir = u_root / "kos_196"
    u_relinked_dir = u_root / "relinked_kos"
    u_log_dir = u_root / "logs"
    for d in (u_kos_dir, u_relinked_dir, u_log_dir):
        d.mkdir(parents=True, exist_ok=True)
    for k, p in raw_kos_map.items():
        shutil.copy2(p, u_kos_dir / k)

    all_196_stems = {k[:-3] for k in all_196_kos}
    merged_all = {s: r for s, r in os4_vs.items() if Path(r[1]).name not in all_196_stems}
    # Preserve cross-track K-6 switch/fsa4480-i2c.ko export mca_lpd_get_reg (B3A ships audio_switch/fsa4480-i2c.ko)
    if "mca_lpd_get_reg" in os4_vs and "mca_lpd_get_reg" not in unified_exp:
        merged_all["mca_lpd_get_reg"] = os4_vs["mca_lpd_get_reg"]
    merged_all.update(unified_exp)

    cur_kos_map = {k: u_kos_dir / k for k in all_196_kos}
    relinked_records: list[dict] = []
    relinked_set: set[str] = set()
    rounds_run = 0

    def run_unit_relink(rnd: int, u_spec, target_kos: set[str]) -> None:
        label, rel_dir, kargs, extra_inc, expected_kos = u_spec
        t0 = time.monotonic()
        ustage = u_root / f"stage_r{rnd}_{label}"
        if ustage.exists():
            shutil.rmtree(ustage)
        if label.startswith("b3c_"):
            dst_dir = ensure_b3c_unit_copied(rel_dir, repo, ustage, label)
            u_base_inc = make_b3c_base_inc(repo, k2_ws, ustage, f"/unified_{label}")
        else:
            b3a_mod.prepare_stage_root(ustage, repo)
            if rel_dir.startswith("xring-modules/drivers/modem/mediatek"):
                mroot = "xring-modules/drivers/modem/mediatek"
                shutil.copytree(repo / mroot, ustage / mroot)
                dst_dir = ustage / rel_dir
            elif rel_dir == "xring-modules/drivers/camera/cam_tof/vi5301":
                shutil.copytree(repo / "xring-modules/drivers/camera", ustage / "xring-modules/drivers/camera")
                dst_dir = ustage / rel_dir
            elif label.startswith("b3b_"):
                dst_dir = b3b_mod.ensure_b3b_unit_copied(rel_dir, repo, ustage, set())
            else:
                dst_dir = b3a_mod.ensure_unit_copied(rel_dir, repo, ustage, set())
            u_base_inc = b3a_mod.make_base_inc(repo, k2_ws, ustage, f"/unified_{label}")
        u_stems = {k[:-3] for k in expected_kos}
        sv_file = u_root / f"sv_r{rnd}_{label}.symvers"
        b3a_mod.write_symvers(
            {s: r for s, r in merged_all.items() if Path(r[1]).name not in u_stems},
            sv_file,
        )
        res = subprocess.run(
            ["make", f"-j{args.jobs}", "-C", str(ksrc), f"O={kout}", f"M={dst_dir}",
             "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
             f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
             f"KBUILD_EXTRA_SYMBOLS={sv_file}",
             f"EXTRA_CFLAGS={u_base_inc} {extra_inc}",
             *kargs, "modules"],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        (u_log_dir / f"r{rnd}_{label}.log").write_text(res.stdout, encoding="utf-8")
        warns = b3a_mod.filter_real_warnings(res.stdout)
        dt = round(time.monotonic() - t0, 2)
        if res.returncode != 0 or warns:
            print(res.stdout[-2500:], file=sys.stderr)
            raise SystemExit(f"Unified relink failed: {label} rc={res.returncode} warns={len(warns)}")
        for old_s in [s for s, r in merged_all.items() if Path(r[1]).name in u_stems]:
            del merged_all[old_s]
        for old_s in [s for s, r in unified_exp.items() if Path(r[1]).name in u_stems]:
            del unified_exp[old_s]
        for sym, rec in b3a_mod.parse_symvers(dst_dir / "Module.symvers").items():
            nrec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
            merged_all[sym] = nrec
            unified_exp[sym] = nrec
        # Every .ko emitted by a rebuilt multi-module unit MUST be staged together so
        # on-disk __kcrctab matches the unit's refreshed Module.symvers (no partial skip).
        copied_kos: list[str] = []
        for kn in expected_kos:
            src_ko = dst_dir / kn
            if not src_ko.is_file():
                src_ko = next(dst_dir.rglob(kn))
            old_sha = b3a_mod.sha256_file(u_kos_dir / kn)
            subprocess.run(
                b3a_mod.strip_ko_cmd(llvm_strip, u_kos_dir / kn, src_ko, bool(args.strip_btf)),
                env=env, check=True,
            )
            shutil.copy2(u_kos_dir / kn, u_relinked_dir / kn)
            relinked_set.add(kn)
            copied_kos.append(kn)
            relinked_records.append({
                "round": rnd,
                "unit": label,
                "module": kn,
                "warnings": 0,
                "elapsed_sec": dt,
                "size_bytes": (u_kos_dir / kn).stat().st_size,
                "before_sha256": old_sha,
                "after_sha256": b3a_mod.sha256_file(u_kos_dir / kn),
            })
        print(f"[OK] unified/r{rnd}/{label:28s} relinked={sorted(copied_kos)} ({dt:.2f}s)")

    # Round 0: Refresh B3B modules whose shared headers gained full struct bodies (grouped by unit)
    r0_groups: dict[str, tuple[tuple, set[str]]] = {}
    for hdr_refreshed in (
        "mca_protocol_class.ko",
        "mca_protocol_qc_class.ko",
        "mca_platform_bc12_class.ko",
        "mca_charge_interface.ko",
        "mca_event.ko",
        "mca_log.ko",
        "mca_sysfs.ko",
    ):
        if hdr_refreshed in ko_to_unit:
            u = ko_to_unit[hdr_refreshed]
            if u[0] not in r0_groups:
                r0_groups[u[0]] = (u, set())
            r0_groups[u[0]][1].add(hdr_refreshed)
    for u, tset in r0_groups.values():
        run_unit_relink(0, u, tset)

    for rnd in range(1, 6):
        mism = b3a_mod.audit_internal_versions_crc(llvm_readelf, cur_kos_map, unified_exp)
        if not mism:
            break
        rounds_run = rnd
        bad_consumers = sorted({m["consumer"] for m in mism})
        units_to_run = []
        seen: set[str] = set()
        for c in bad_consumers:
            u = ko_to_unit[c]
            if u[0] not in seen:
                seen.add(u[0])
                units_to_run.append(u)
        bad_set = set(bad_consumers)
        for u in units_to_run:
            run_unit_relink(rnd, u, bad_set)

    after_mism = b3a_mod.audit_internal_versions_crc(llvm_readelf, cur_kos_map, unified_exp)
    if after_mism:
        for mm in after_mism[:15]:
            print(f"  REMAINING MISMATCH: {mm}", file=sys.stderr)
        raise SystemExit(f"Unified fixed-point did not converge: {len(after_mism)} mismatches remain")

    # Verify on-disk ELF __kcrctab bytes match unified_exp across ALL 196 .ko
    kcrctab_mism: list[dict] = []
    for kn, kp in sorted(cur_kos_map.items()):
        data = kp.read_bytes()
        sec_out = subprocess.check_output([str(llvm_readelf), "-SW", str(kp)], text=True)
        sec_off: dict[str, tuple[int, int]] = {}
        sec_idx_name: dict[str, str] = {}
        for ln in sec_out.splitlines():
            m = re.match(r"\s*\[\s*(\d+)\]\s+(\S+)\s+\S+\s+[0-9a-fA-F]+\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", ln)
            if m:
                idx_s, sname, soff, ssz = m.groups()
                sec_idx_name[idx_s] = sname
                if sname in ("__kcrctab", "__kcrctab_gpl"):
                    sec_off[sname] = (int(soff, 16), int(ssz, 16))
        if not sec_off:
            continue
        sym_out = subprocess.check_output([str(llvm_readelf), "-sW", str(kp)], text=True)
        for ln in sym_out.splitlines():
            parts = ln.split()
            if len(parts) >= 8 and parts[7].startswith("__crc_"):
                sym_name = parts[7][6:]
                if sym_name not in unified_exp:
                    continue
                shndx = parts[6]
                val = int(parts[1], 16)
                if shndx == "ABS":
                    ondisk = val & 0xFFFFFFFF
                elif shndx in sec_idx_name and sec_idx_name[shndx] in sec_off:
                    boff, bsz = sec_off[sec_idx_name[shndx]]
                    if val + 4 <= bsz:
                        ondisk = int.from_bytes(data[boff + val:boff + val + 4], "little")
                    else:
                        continue
                else:
                    continue
                exp_crc = int(unified_exp[sym_name][0], 16)
                if ondisk != exp_crc:
                    kcrctab_mism.append({
                        "module": kn, "symbol": sym_name,
                        "ondisk_crc": f"0x{ondisk:08x}", "symvers_crc": f"0x{exp_crc:08x}",
                    })
    if kcrctab_mism:
        raise SystemExit(f"On-disk ELF __kcrctab vs unified symvers mismatch ({len(kcrctab_mism)}): {kcrctab_mism[:10]}")

    # Export unified symvers & relinked_kos
    out_uni_sv = report_dir / "unified-b1b2b3a3b3c.symvers"
    b3a_mod.write_symvers(unified_exp, out_uni_sv)
    out_rel_dir = report_dir / "unified_relinked_kos"
    if out_rel_dir.exists():
        shutil.rmtree(out_rel_dir)
    out_rel_dir.mkdir(parents=True)
    for kp in sorted(u_relinked_dir.glob("*.ko")):
        shutil.copy2(kp, out_rel_dir / kp.name)

    # Gate relinked .ko with KCFI, dual ABI, and UBSAN brk #0x551e
    u_sv_all = u_root / "unified_all_extra.symvers"
    b3a_mod.write_symvers(merged_all, u_sv_all)
    relinked_map = {p.name: p for p in sorted(out_rel_dir.glob("*.ko"))}
    rel_kcfi_rc = 0
    rel_abi_rc = {"k1": 0, "pure": 0}
    rel_brk = {"total_brk_0x551e": 0, "modules_with_hits": {}}
    if relinked_map:
        kr = subprocess.run(
            [sys.executable, "-B", args.kcfi_gate, "--vmlinux", args.vmlinux,
             "--expect-this-module-size", "0x680", "--dir", str(out_rel_dir)],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        rel_kcfi_rc = kr.returncode
        (u_log_dir / "relinked_kcfi.log").write_text(kr.stdout, encoding="utf-8")
        if rel_kcfi_rc != 0:
            raise SystemExit(f"Unified relinked kcfi-ko-gate failed:\n{kr.stdout[-2000:]}")
        for tag, ksv in (("k1", args.our_symvers), ("pure", args.pure_symvers)):
            ar = subprocess.run(
                [sys.executable, "-B", args.abi_gate,
                 "--our-symvers", ksv, "--extra-symvers", str(u_sv_all),
                 "--modules", str(out_rel_dir),
                 "--expect-vermagic", args.expect_vermagic],
                env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            )
            rel_abi_rc[tag] = ar.returncode
            (u_log_dir / f"relinked_abi_{tag}.log").write_text(ar.stdout, encoding="utf-8")
            if ar.returncode != 0:
                raise SystemExit(f"Unified relinked abi-gate ({tag}) failed:\n{ar.stdout[-2000:]}")
        rel_brk = b3b_mod.scan_ubsan_brk_551e(llvm_objdump, relinked_map)
        if rel_brk["total_brk_0x551e"] != 0:
            raise SystemExit(f"UBSAN brk #0x551e in unified relinked kos: {rel_brk}")

    # Copy refreshed B3B/B3C modules into qemu_linked and reconcile against dep_mock CRCs
    ql_dir = report_dir / "qemu_linked"
    qt_out = report_dir / "qemu_test_kos"
    if ql_dir.is_dir():
        for kn, kp in relinked_map.items():
            if (ql_dir / kn).is_file():
                shutil.copy2(kp, ql_dir / kn)
        qt_stage = work_dir / "pass_r1/stage_qemu_tests"
        if qt_stage.is_dir() and (qt_stage / "Module.symvers").is_file():
            mock_sv = b3a_mod.parse_symvers(qt_stage / "Module.symvers")
            ql_all = dict(merged_all)
            for sym, rec in mock_sv.items():
                ql_all[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])
            ql_kos_map = {p.name: p for p in sorted(ql_dir.glob("*.ko"))}
            for q_rnd in range(1, 5):
                qmism = b3a_mod.audit_internal_versions_crc(llvm_readelf, ql_kos_map, ql_all)
                if not qmism:
                    break
                qbad = sorted({m["consumer"] for m in qmism})
                qseen: set[str] = set()
                for c in qbad:
                    u = ko_to_unit.get(c)
                    if not u or u[0] in qseen:
                        continue
                    qseen.add(u[0])
                    q_label, q_rel, q_kargs, q_einc, q_exp = u
                    qstage = u_root / f"qstage_r{q_rnd}_{q_label}"
                    if qstage.exists():
                        shutil.rmtree(qstage)
                    if q_label.startswith("b3c_"):
                        qdst = ensure_b3c_unit_copied(q_rel, repo, qstage, q_label)
                        qbase = make_b3c_base_inc(repo, k2_ws, qstage, f"/ql_{q_label}")
                    else:
                        b3a_mod.prepare_stage_root(qstage, repo)
                        qdst = b3b_mod.ensure_b3b_unit_copied(q_rel, repo, qstage, set()) if q_label.startswith("b3b_") else b3a_mod.ensure_unit_copied(q_rel, repo, qstage, set())
                        qbase = b3a_mod.make_base_inc(repo, k2_ws, qstage, f"/ql_{q_label}")
                    qstems = {k[:-3] for k in q_exp}
                    qsv = u_root / f"qsv_r{q_rnd}_{q_label}.symvers"
                    b3a_mod.write_symvers({s: r for s, r in ql_all.items() if Path(r[1]).name not in qstems}, qsv)
                    subprocess.run(
                        ["make", f"-j{args.jobs}", "-C", str(ksrc), f"O={kout}", f"M={qdst}",
                         "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                         f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                         f"KBUILD_EXTRA_SYMBOLS={qsv}",
                         f"EXTRA_CFLAGS={qbase} {q_einc}",
                         *q_kargs, "modules"],
                        env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    )
                    for sym, rec in b3a_mod.parse_symvers(qdst / "Module.symvers").items():
                        ql_all[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])
                    for kn in q_exp:
                        if kn in ql_kos_map:
                            sko = qdst / kn if (qdst / kn).is_file() else next(qdst.rglob(kn))
                            subprocess.run(b3a_mod.strip_ko_cmd(llvm_strip, ql_dir / kn, sko, bool(args.strip_btf)), env=env, check=True)
            rem_q = b3a_mod.audit_internal_versions_crc(llvm_readelf, ql_kos_map, ql_all)
            if rem_q:
                raise SystemExit(f"qemu_linked CRC reconcile failed: {rem_q[:10]}")
            # Rebuild live_probe/kunit/dep_mock exports check & relink live_probe against final ql_all
            lp_stage = u_root / "qstage_tests_final"
            if lp_stage.exists():
                shutil.rmtree(lp_stage)
            shutil.copytree(repo / "tests/kunit_k65b_b3c", lp_stage)
            lpsv = u_root / "ql_final_tests.symvers"
            b3a_mod.write_symvers({s: r for s, r in ql_all.items() if s not in mock_sv}, lpsv)
            qbase_t = make_b3c_base_inc(repo, k2_ws, lp_stage, "/ql_tests")
            usb_inc = f"-I{repo}/xring-modules/drivers/usb -I{repo}/xring-modules/include/soc/xring"
            mon_inc = f"-I{repo}/xiaomi-modules/mca/mca_hardware_monitor/inc"
            subprocess.run(
                ["make", f"-j{args.jobs}", "-C", str(ksrc), f"O={kout}", f"M={lp_stage}",
                 "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                 f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                 f"KBUILD_EXTRA_SYMBOLS={lpsv}",
                 f"EXTRA_CFLAGS={qbase_t} {usb_inc} {mon_inc}",
                 "modules"],
                env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            )
            for qko in sorted(lp_stage.glob("*.ko")):
                shutil.copy2(qko, qt_out / qko.name)
            # Re-derive _nobtf.ko from finalized qemu_linked modules so CRCs always match runtime stack
            for sample in ("mca_charge_mievent.ko", "xm_utils.ko", "xr_kdump.ko"):
                dst_nb = qt_out / (sample[:-3] + "_nobtf.ko")
                subprocess.run(
                    b3a_mod.strip_ko_cmd(llvm_strip, dst_nb, ql_dir / sample, True),
                    env=env, check=True,
                )
            print("[OK] qemu_linked reconciled with unified + dep_mock CRCs (0 mismatches)")

    audit = {
        "total_modules": 196,
        "batch_counts": {"B1": 17, "B2": 41, "B3A": 55, "B3B": 38, "B3C": 45},
        "unified_export_count": len(unified_exp),
        "export_collision_count": len(overlap),
        "before_internal_versions_crc_mismatch_count": len(before_mism),
        "internal_versions_crc_mismatch_count": len(after_mism),
        "ondisk_kcrctab_mismatch_count": len(kcrctab_mism),
        "fixed_point_rounds": rounds_run,
        "relinked_unique_count": len(relinked_set),
        "relinked_modules": sorted(relinked_set),
        "relinked_records": relinked_records,
        "relinked_kcfi_rc": rel_kcfi_rc,
        "relinked_abi_rc": rel_abi_rc,
        "relinked_ubsan_brk_0x551e": rel_brk["total_brk_0x551e"],
        "historical_dirs_mutated": False,
    }
    (report_dir / "unified-b1b2b3a3b3c-audit.json").write_text(json.dumps(audit, indent=2) + "\n", encoding="utf-8")
    print(f"[UNIFIED-AFTER] 196 .ko exports={len(unified_exp)} collisions=0 internal_crc_mism=0 kcrctab_mism={len(kcrctab_mism)} relinked={len(relinked_set)} brk_551e=0 rounds={rounds_run}")
    return audit


def main() -> int:
    ap = argparse.ArgumentParser(description="Build & gate XRING O1 K-6.5b-Batch3C (45 modules).")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--ksrc", required=True)
    ap.add_argument("--k2-ws", required=True)
    ap.add_argument("--kout", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--our-symvers", required=True)
    ap.add_argument("--pure-symvers", required=True)
    ap.add_argument("--vendor-symvers", required=True)
    ap.add_argument("--b1-kos-dir", required=True)
    ap.add_argument("--b2-kos-dir", required=True)
    ap.add_argument("--b3a-kos-dir", required=True)
    ap.add_argument("--b3b-kos-dir", required=True)
    ap.add_argument("--b3b-relinked-dir", required=True)
    ap.add_argument("--prev-unified-symvers", required=True)
    ap.add_argument("--system-dlkm", required=True)
    ap.add_argument("--vendor-boot", required=True)
    ap.add_argument("--vendor-dlkm", required=True)
    ap.add_argument("--kcfi-gate", required=True)
    ap.add_argument("--abi-gate", required=True)
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--jobs", type=int, default=16)
    ap.add_argument("--expect-vermagic", default="6.18.32-4k SMP preempt mod_unload modversions aarch64")
    ap.add_argument("--strip-btf", action="store_true")
    ap.add_argument("--repro", action="store_true")
    ap.add_argument("--btf-compare", action="store_true")
    ap.add_argument("--unified-b1b2b3a3b3c", action="store_true")
    ap.add_argument("--build-qemu-tests", action="store_true")
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    ksrc = Path(args.ksrc).resolve()
    k2_ws = Path(args.k2_ws).resolve()
    kout = Path(args.kout).resolve()
    clang_bin = Path(args.clang_bin).resolve()
    work_dir = Path(args.work_dir).resolve()
    out_dir = Path(args.out_dir).resolve()
    ko_out_dir = out_dir / "k65b_b3c_kos"
    work_dir.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)
    if ko_out_dir.exists():
        shutil.rmtree(ko_out_dir)

    b3a_mod = _load_mod("b3a_builder_mod", repo / "scripts/build_k65b_b3a_batch_618.py")
    b3b_mod = _load_mod("b3b_builder_mod", repo / "scripts/build_k65b_b3b_batch_618.py")
    llvm_strip = clang_bin / "llvm-strip"
    llvm_readelf = clang_bin / "llvm-readelf"
    llvm_objdump = clang_bin / "llvm-objdump"
    llvm_nm = clang_bin / "llvm-nm"
    env = b3a_mod.make_env(clang_bin, work_dir / "env_tmp")

    # Pass R1
    r1_st, r1_un, r1_exp, r1_meta = build_pass(
        "r1", b3a_mod, repo, ksrc, k2_ws, kout, clang_bin,
        Path(args.vendor_symvers).resolve(), Path(args.prev_unified_symvers).resolve(),
        work_dir / "pass_r1", ko_out_dir, args.jobs, bool(args.strip_btf),
        build_qemu_tests=bool(args.build_qemu_tests), qemu_out_root=out_dir,
        b3a_kos_dir=Path(args.b3a_kos_dir).resolve(),
        b3b_kos_dir=Path(args.b3b_kos_dir).resolve(),
        b3b_relinked_dir=Path(args.b3b_relinked_dir).resolve(),
    )

    b3c_sv_path = out_dir / "k65b-b3c.symvers"
    b3a_mod.write_symvers(r1_exp, b3c_sv_path)

    # Pass R2 reproducibility check
    repro_rep = None
    if args.repro:
        r2_ko_dir = work_dir / "r2_kos"
        if r2_ko_dir.exists():
            shutil.rmtree(r2_ko_dir)
        r2_st, r2_un, r2_exp, _ = build_pass(
            "r2", b3a_mod, repo, ksrc, k2_ws, kout, clang_bin,
            Path(args.vendor_symvers).resolve(), Path(args.prev_unified_symvers).resolve(),
            work_dir / "pass_r2", r2_ko_dir, args.jobs, bool(args.strip_btf),
        )
        mism_st, mism_un = [], []
        hashes = {}
        for kn in ALL_BATCH3C_KOS:
            s1, s2 = b3a_mod.sha256_file(r1_st[kn]), b3a_mod.sha256_file(r2_st[kn])
            u1, u2 = b3a_mod.sha256_file(r1_un[kn]), b3a_mod.sha256_file(r2_un[kn])
            if s1 != s2:
                mism_st.append(kn)
            if u1 != u2:
                mism_un.append(kn)
            hashes[kn] = {"stripped_sha256": s1, "unstripped_sha256": u1, "size_bytes": r1_st[kn].stat().st_size}
        sv_eq = (r1_exp == r2_exp)
        repro_ok = (not mism_st) and (not mism_un) and sv_eq
        repro_rep = {
            "total_kos": len(ALL_BATCH3C_KOS),
            "stripped_exact_match": len(ALL_BATCH3C_KOS) - len(mism_st),
            "unstripped_exact_match": len(ALL_BATCH3C_KOS) - len(mism_un),
            "stripped_mismatches": mism_st,
            "unstripped_mismatches": mism_un,
            "symvers_exact_match": sv_eq,
            "reproducible_all_pass": repro_ok,
            "modules": hashes,
        }
        (out_dir / "k65b-b3c-repro-r1-r2.json").write_text(json.dumps(repro_rep, indent=2) + "\n", encoding="utf-8")
        print(f"[REPRO] stripped={repro_rep['stripped_exact_match']}/45 unstripped={repro_rep['unstripped_exact_match']}/45 symvers_eq={sv_eq}")
        if not repro_ok:
            raise SystemExit(f"Clean R1 != R2: stripped={mism_st} unstripped={mism_un}")

    # kcfi-ko-gate
    kcfi_res = subprocess.run(
        [sys.executable, "-B", args.kcfi_gate, "--vmlinux", args.vmlinux,
         "--expect-this-module-size", "0x680", "--dir", str(ko_out_dir)],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    (out_dir / "kcfi-ko-gate.log").write_text(kcfi_res.stdout, encoding="utf-8")
    print(f"[KCFI] rc={kcfi_res.returncode} ({kcfi_res.stdout.strip().splitlines()[-1] if kcfi_res.stdout.strip() else ''})")
    if kcfi_res.returncode != 0:
        raise SystemExit(f"kcfi-ko-gate failed:\n{kcfi_res.stdout[-2000:]}")

    # Dual ABI gate (k1 + pure)
    os4_vs = b3a_mod.parse_symvers(Path(args.vendor_symvers).resolve())
    prev_vs = b3a_mod.parse_symvers(Path(args.prev_unified_symvers).resolve())
    b3c_stems = {k[:-3] for k in ALL_BATCH3C_KOS}
    extra_sv_map = {s: r for s, r in os4_vs.items() if Path(r[1]).name not in b3c_stems}
    for s, r in prev_vs.items():
        if Path(r[1]).name not in b3c_stems:
            extra_sv_map[s] = (r[0], Path(r[1]).name, r[2], r[3])
    extra_sv_map.update(r1_exp)
    extra_sv_file = work_dir / "abi_extra.symvers"
    b3a_mod.write_symvers(extra_sv_map, extra_sv_file)

    abi_rc = {}
    for tag, ksv in (("k1", args.our_symvers), ("pure", args.pure_symvers)):
        ar = subprocess.run(
            [sys.executable, "-B", args.abi_gate,
             "--our-symvers", ksv, "--extra-symvers", str(extra_sv_file),
             "--modules", str(ko_out_dir),
             "--expect-vermagic", args.expect_vermagic],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        (out_dir / f"abi-gate-{tag}.log").write_text(ar.stdout, encoding="utf-8")
        abi_rc[tag] = ar.returncode
        print(f"[ABI-{tag.upper()}] rc={ar.returncode} ({ar.stdout.strip().splitlines()[-1] if ar.stdout.strip() else ''})")
        if ar.returncode != 0:
            raise SystemExit(f"abi-gate ({tag}) failed:\n{ar.stdout[-2000:]}")

    # UBSAN brk #0x551e scan
    brk_rep = b3b_mod.scan_ubsan_brk_551e(llvm_objdump, r1_st)
    (out_dir / "k65b-b3c-ubsan-brk-audit.json").write_text(json.dumps(brk_rep, indent=2) + "\n", encoding="utf-8")
    print(f"[UBSAN-BRK] total_brk_0x551e={brk_rep['total_brk_0x551e']}")
    if brk_rep["total_brk_0x551e"] != 0:
        raise SystemExit(f"UBSAN brk #0x551e found: {brk_rep}")

    # OS4 symbol parity + mievent 3-table byte-exact + feature import checks
    part_roots = [
        ("system_dlkm", Path(args.system_dlkm).resolve()),
        ("vendor_boot", Path(args.vendor_boot).resolve()),
        ("vendor_dlkm", Path(args.vendor_dlkm).resolve()),
    ]
    os4_ko_index: dict[str, Path] = {}
    for _, root_p in part_roots:
        for kp in root_p.rglob("*.ko"):
            os4_ko_index.setdefault(kp.name, kp)

    parity_rep = b3b_mod.audit_os4_symbol_parity(b3a_mod, llvm_readelf, r1_st, r1_exp, os4_vs, part_roots)
    mievent_rep = verify_mievent_tables_vs_os4(
        llvm_readelf, r1_st["mca_charge_mievent.ko"], os4_ko_index["mca_charge_mievent.ko"]
    )
    feat_rep = verify_os4_feature_imports(llvm_nm, r1_st)
    parity_rep["mievent_63_table_byte_exact"] = mievent_rep
    parity_rep["os4_feature_imports"] = feat_rep
    (out_dir / "k65b-b3c-os4-symbol-parity.json").write_text(json.dumps(parity_rep, indent=2) + "\n", encoding="utf-8")
    print(f"[PARITY] mievent_exact={mievent_rep['all_byte_exact']} feat_ok={feat_rep['all_ok']} summary={parity_rep.get('summary', {})}")
    if not mievent_rep["all_byte_exact"]:
        raise SystemExit(f"mca_charge_mievent table mismatch vs OS4: {mievent_rep}")
    if not feat_rep["all_ok"]:
        raise SystemExit(f"OS4 feature import parity failure: {feat_rep}")

    # --strip-btf comparison
    btf_rep = None
    if args.btf_compare:
        nb_dir = work_dir / "nobtf_kos"
        if nb_dir.exists():
            shutil.rmtree(nb_dir)
        nb_dir.mkdir(parents=True)
        tot_with = 0
        tot_no = 0
        per_mod = {}
        for kn in ALL_BATCH3C_KOS:
            dst_nb = nb_dir / kn
            subprocess.run(b3a_mod.strip_ko_cmd(llvm_strip, dst_nb, r1_un[kn], True), env=env, check=True)
            sw, sn = r1_st[kn].stat().st_size, dst_nb.stat().st_size
            tot_with += sw
            tot_no += sn
            per_mod[kn] = {"with_btf": sw, "strip_btf": sn, "saved": sw - sn}
        nk = subprocess.run(
            [sys.executable, "-B", args.kcfi_gate, "--vmlinux", args.vmlinux,
             "--expect-this-module-size", "0x680", "--dir", str(nb_dir)],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        na = {}
        for tag, ksv in (("k1", args.our_symvers), ("pure", args.pure_symvers)):
            ar = subprocess.run(
                [sys.executable, "-B", args.abi_gate,
                 "--our-symvers", ksv, "--extra-symvers", str(extra_sv_file),
                 "--modules", str(nb_dir), "--expect-vermagic", args.expect_vermagic],
                env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            )
            na[tag] = ar.returncode
        btf_rep = {
            "total_with_btf_bytes": tot_with,
            "total_strip_btf_bytes": tot_no,
            "saved_bytes": tot_with - tot_no,
            "saved_pct": round((tot_with - tot_no) * 100.0 / tot_with, 2) if tot_with else 0.0,
            "nobtf_kcfi_rc": nk.returncode,
            "nobtf_abi_rc": na,
            "modules": per_mod,
        }
        (out_dir / "btf-strip-report.json").write_text(json.dumps(btf_rep, indent=2) + "\n", encoding="utf-8")
        print(f"[BTF] with={tot_with} strip={tot_no} saved={tot_with-tot_no} ({btf_rep['saved_pct']}%) kcfi={nk.returncode} abi={na}")
        if nk.returncode != 0 or any(v != 0 for v in na.values()):
            raise SystemExit("BTF-stripped KCFI/ABI gate failed")

    # Unified B1+B2+B3A+B3B+B3C fixed-point relink (196 .ko)
    uni_rep = None
    if args.unified_b1b2b3a3b3c:
        uni_rep = run_unified_b1b2b3a3b3c(
            b3a_mod, b3b_mod, repo, ksrc, k2_ws, kout, work_dir, out_dir,
            Path(args.vendor_symvers).resolve(),
            Path(args.b1_kos_dir).resolve(),
            Path(args.b2_kos_dir).resolve(),
            Path(args.b3a_kos_dir).resolve(),
            Path(args.b3b_kos_dir).resolve(),
            Path(args.b3b_relinked_dir).resolve(),
            Path(args.prev_unified_symvers).resolve(),
            r1_exp, r1_st, part_roots, args, env, llvm_strip, llvm_readelf, llvm_objdump,
        )

    # 368-pool inventory audit
    inv_path = out_dir / "k65b-remaining-inventory.json"
    subprocess.run([
        sys.executable, "-B", str(repo / "scripts/generate_k65b_inventory.py"),
        "--repo-root", str(repo),
        "--system-dlkm", args.system_dlkm,
        "--vendor-boot", args.vendor_boot,
        "--vendor-dlkm", args.vendor_dlkm,
        "--ksrc", args.ksrc,
        "--readelf", str(llvm_readelf),
        "--out", str(inv_path),
    ], env=env, check=True, stdout=subprocess.DEVNULL)
    inv_data = json.loads(inv_path.read_text(encoding="utf-8"))
    pool_audit = {
        "unique_modules_total": inv_data["summary"]["unique_modules_total"],
        "sum_check_ok": inv_data["summary"]["sum_check_ok"],
        "vendor_modules_total": inv_data["summary"]["vendor_modules_total"],
        "completed_cumulative_through_batch3c": inv_data["summary"]["completed_cumulative_through_batch3c"],
        "completed_cumulative_pct_through_batch3c": inv_data["summary"]["completed_cumulative_pct_through_batch3c"],
        "bucket_counts": inv_data["summary"]["bucket_counts"],
        "k65b_batch3d_rest_subgroup_counts": inv_data["summary"]["k65b_batch3d_rest_subgroup_counts"],
    }
    (out_dir / "k65b-b3c-368pool-audit.json").write_text(json.dumps(pool_audit, indent=2) + "\n", encoding="utf-8")

    summary = {
        "batch": "K-6.5b-Batch3C",
        "total_kos": len(ALL_BATCH3C_KOS),
        "total_units": len(r1_meta["units"]),
        "total_warnings": 0,
        "total_exports": len(r1_exp),
        "kcfi_gate_rc": kcfi_res.returncode,
        "abi_gate_rc": abi_rc,
        "ubsan_brk_0x551e_total": brk_rep["total_brk_0x551e"],
        "mievent_63_table_byte_exact": mievent_rep["all_byte_exact"],
        "os4_feature_imports_ok": feat_rep["all_ok"],
        "reproducible_all_pass": repro_rep["reproducible_all_pass"] if repro_rep else None,
        "btf_saved_pct": btf_rep["saved_pct"] if btf_rep else None,
        "unified_196_collisions": uni_rep["export_collision_count"] if uni_rep else None,
        "unified_196_crc_mismatches": uni_rep["internal_versions_crc_mismatch_count"] if uni_rep else None,
        "unified_196_relinked_count": uni_rep["relinked_unique_count"] if uni_rep else None,
        "unified_196_ubsan_brk_0x551e": uni_rep["relinked_ubsan_brk_0x551e"] if uni_rep else None,
        "pool_368_sum_check_ok": pool_audit["sum_check_ok"],
        "cumulative_vendor_completed": f"{pool_audit['completed_cumulative_through_batch3c']}/{pool_audit['vendor_modules_total']} ({pool_audit['completed_cumulative_pct_through_batch3c']}%)",
        "units": r1_meta["units"],
        "qemu_test_kos": r1_meta["qemu_test_kos"],
    }
    (out_dir / "k65b-b3c-build-summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"[SUMMARY] K-6.5b-Batch3C 45/45 PASS cumulative={summary['cumulative_vendor_completed']} sum_check_ok={pool_audit['sum_check_ok']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
