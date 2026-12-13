#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Clean Reproducible R1==R2 Builder & L2 Gate for XRING O1 K-6.5b-Batch3B
(Linux 6.18.32-4k, Clang 22, KCFI, KBUILD_GENDWARFKSYMS_STABLE=1).

100% pure offline offline (zero device commands). Builds all 38 Batch3B modules:
  Subgroup 1 - Memory / Storage / RPMB / SMMU (6 .ko):
    hwid.ko, dynamic_readahead.ko, xr_rpmb.ko,
    mi_memory.ko, mi_mempool.ko, xring_smmu.ko
  Subgroup 2 - Millet / Miev / Migt / Net / USB Gadget (14 .ko):
    miev.ko, migt.ko,
    millet.ko, binder_gki.ko, millet_binder.ko, millet_hs.ko,
    millet_oem_cgroup.ko, millet_pkg.ko, millet_sig.ko,
    ftun.ko, miicmpfilter.ko, minet.ko, sla.ko,
    xm_usb_pri_interface.ko
  Subgroup 3 - MCA Core & Power (18 .ko):
    mca_platform_base.ko, mca_sysfs.ko, mca_event.ko, mca_log.ko,
    mca_parse_dts.ko, mca_hwid.ko, mca_common.ko,
    mca_business_misc_comp.ko, mca_strategy_class.ko,
    mca_protocol_class.ko, mca_protocol_qc_class.ko,
    mca_platform_subpmic_cid_class.ko, mca_charge_interface.ko,
    mca_xring_panel.ko, mca_platform_bc12_class.ko,
    mca_platform_loadsw_class.ko, hl7603.ko, subpmic_sc6601a_cid.ko

Also includes:
  - Full OS4 stock ELF symbol / alias / .text parity audit (dead-stub detector)
  - Full llvm-objdump UBSAN brk #0x551e trap zero-trimming hard gate
  - Read-only verification of Batch3A tail fixes (dump_display.ko dump_fingerprint
    0xad3655bd export + synaptics_tcm2.ko brk #0x551e == 0)
  - --repro (Clean R1 == R2 bit-exact stripped & unstripped verification)
  - --btf-compare / --strip-btf (btf-strip-report.json with KCFI/dual-ABI parity)
  - --unified-b1b2b3a3b (topological fixed-point relink across B1+B2+B3A+B3B =
    151 .ko in scratch work_dir without mutating historical B1/B2/B3A dirs)
  - --build-qemu-tests (isolated qemu_test_kos/ + qemu_linked/)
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

SUBGROUPS = {
    "mm_storage_smmu": [
        "hwid.ko",
        "dynamic_readahead.ko",
        "xr_rpmb.ko",
        "mi_memory.ko",
        "mi_mempool.ko",
        "xring_smmu.ko",
    ],
    "millet_miev_net_usb": [
        "miev.ko",
        "migt.ko",
        "millet.ko",
        "binder_gki.ko",
        "millet_binder.ko",
        "millet_hs.ko",
        "millet_oem_cgroup.ko",
        "millet_pkg.ko",
        "millet_sig.ko",
        "ftun.ko",
        "miicmpfilter.ko",
        "minet.ko",
        "sla.ko",
        "xm_usb_pri_interface.ko",
    ],
    "mca_core_power": [
        "mca_platform_base.ko",
        "mca_sysfs.ko",
        "mca_event.ko",
        "mca_log.ko",
        "mca_parse_dts.ko",
        "mca_hwid.ko",
        "mca_common.ko",
        "mca_business_misc_comp.ko",
        "mca_strategy_class.ko",
        "mca_protocol_class.ko",
        "mca_protocol_qc_class.ko",
        "mca_platform_subpmic_cid_class.ko",
        "mca_charge_interface.ko",
        "mca_xring_panel.ko",
        "mca_platform_bc12_class.ko",
        "mca_platform_loadsw_class.ko",
        "hl7603.ko",
        "subpmic_sc6601a_cid.ko",
    ],
}

ALL_BATCH3B_KOS = (
    SUBGROUPS["mm_storage_smmu"]
    + SUBGROUPS["millet_miev_net_usb"]
    + SUBGROUPS["mca_core_power"]
)
ALL_BATCH3B_STEMS = {k[:-3] for k in ALL_BATCH3B_KOS}

EXPECT_VERMAGIC = "6.18.32-4k SMP preempt mod_unload modversions aarch64"
RX_BRK_551E = re.compile(r"\bbrk\s+#0x551e\b", re.IGNORECASE)


def _load_mod(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Failed to load module {path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def make_build_units(repo: Path, ksrc: Path) -> list[tuple[str, str, list[str], str, list[str]]]:
    """Return 22 topological build units covering all 38 Batch3B .ko modules."""
    return [
        # --- SG1: Memory / Storage / RPMB / SMMU (6 units, 6 .ko) ---
        ("hwid", "sibling-recovered/vili-r-oss/drivers/misc",
         ["CONFIG_MI_HWID=m"],
         f"-I{repo}/sibling-recovered/vili-r-oss/include/linux",
         ["hwid.ko"]),
        ("dynamic_readahead", "xiaomi-modules/mi_dynamic_readahead",
         ["CONFIG_MI_DYNAMIC_READAHEAD=m"],
         "",
         ["dynamic_readahead.ko"]),
        ("xr_rpmb", "xring-modules/drivers/rpmb",
         ["CONFIG_XRING_RPMB=m", "CONFIG_XRING_RPMB_INTF_DEV=y"],
         "-DCONFIG_XRING_RPMB_MODULE=1 -DCONFIG_XRING_RPMB_INTF_DEV=1",
         ["xr_rpmb.ko"]),
        ("mi_memory", "sibling-recovered/zeus-s-oss/drivers/misc/mi-memory",
         ["CONFIG_MI_MEMORY_SYSFS=m"],
         f"-I{ksrc}/drivers/ufs/core -I{repo}/xring-modules/drivers/ufs/xring-ufs",
         ["mi_memory.ko"]),
        ("mi_mempool", "sibling-recovered/sheng-u-oss/drivers/staging/mi-perf/mi_mempool",
         ["CONFIG_MI_MEMPOOL=m"],
         "",
         ["mi_mempool.ko"]),
        ("xring_smmu", "xring-modules/drivers/smmu",
         ["CONFIG_XRING_SMMU=m", "CONFIG_XRING_SMMU_DUMP_PGTABLE=y",
          "CONFIG_XRING_IOMMU_MAP=y", "CONFIG_XRING_SMMU_DEBUGFS=y",
          "CONFIG_XRING_SMMU_TCU_TBU_RECONSTRUCT=y",
          "CONFIG_XRING_SMMU_DOMAIN_SHARE=y"],
         f"-I{ksrc}/drivers/iommu -I{ksrc}/drivers/iommu/arm/arm-smmu-v3 "
         "-DCONFIG_XRING_SMMU_MODULE=1 -DCONFIG_XRING_SMMU_DUMP_PGTABLE=1 "
         "-DCONFIG_XRING_IOMMU_MAP=1 -DCONFIG_XRING_SMMU_DEBUGFS=1 "
         "-DCONFIG_XRING_SMMU_DOMAIN_SHARE=1",
         ["xring_smmu.ko"]),

        # --- SG2: Millet / Miev / Migt / Net / USB Gadget (8 units, 14 .ko) ---
        ("miev", "sibling-recovered/yupei-w-oss/drivers/staging/miev",
         ["CONFIG_MIEV=m"],
         "-DCONFIG_MIEV_MODULE=1",
         ["miev.ko"]),
        ("migt", "xring-modules/drivers/migt",
         ["CONFIG_MIGT=m"],
         "",
         ["migt.ko"]),
        ("millet_suite", "xring-modules/drivers/mihw/millet",
         ["CONFIG_MILLET_CORE=m", "CONFIG_MILLET_BINDER_GKI=m",
          "CONFIG_MILLET_BINDER=m", "CONFIG_MILLET_HS=m",
          "CONFIG_MILLET_CGROUP=m", "CONFIG_MILLET_PKG=m",
          "CONFIG_MILLET_SIG=m"],
         "-DCONFIG_MILLET_CORE_MODULE=1",
         ["millet.ko", "binder_gki.ko", "millet_binder.ko", "millet_hs.ko",
          "millet_oem_cgroup.ko", "millet_pkg.ko", "millet_sig.ko"]),
        ("ftun", "xiaomi-modules/mi_net/ftun",
         [],
         "",
         ["ftun.ko"]),
        ("miicmpfilter", "xiaomi-modules/mi_net/miicmpfilter",
         [],
         "",
         ["miicmpfilter.ko"]),
        ("minet", "xiaomi-modules/mi_net/minet",
         [],
         "",
         ["minet.ko"]),
        ("sla", "xiaomi-modules/mi_net/slm",
         [],
         "",
         ["sla.ko"]),
        ("xm_usb_pri_interface", "sibling-recovered/shuntian-x-oss/drivers/usb/gadget/function",
         ["CONFIG_USB_CONFIGFS_F_XM=m"],
         f"-I{ksrc}/drivers/usb/gadget/function",
         ["xm_usb_pri_interface.ko"]),

        # --- SG3: MCA Core & Power (8 units, 18 .ko; strict DAG order) ---
        ("mca_common_base", "xiaomi-modules/mca/mca_common",
         ["CONFIG_MCA_SYSFS_ONLY=m", "CONFIG_MCA_EVENT_ONLY=m",
          "CONFIG_MCA_LOG_ONLY=m", "CONFIG_MCA_PARSE_DTS_ONLY=m",
          "CONFIG_MCA_HWID_ONLY=m", "CONFIG_MCA_COMMON_ONLY=m",
          "CONFIG_MCA_CHARGE_IF_ONLY=m", "CONFIG_MCA_SUPPORT_HBM_MODE=m"],
         f"-I{repo}/sibling-recovered/vili-r-oss/include/linux",
         ["mca_sysfs.ko", "mca_event.ko", "mca_log.ko", "mca_parse_dts.ko",
          "mca_hwid.ko", "mca_common.ko", "mca_charge_interface.ko",
          "mca_xring_panel.ko"]),
        ("mca_strategy_class", "xiaomi-modules/mca/mca_strategy",
         ["CONFIG_MCA_STRATEGY_CLASS_ONLY=m"],
         "",
         ["mca_strategy_class.ko"]),
        ("mca_protocol_class", "xiaomi-modules/mca/mca_protocol",
         ["CONFIG_MCA_PROTOCOL_CLASS_ONLY=m"],
         "",
         ["mca_protocol_class.ko"]),
        ("mca_protocol_qc", "xiaomi-modules/mca/mca_protocol/protocol_qc",
         ["CONFIG_MCA_PROTOCOL_QC=m"],
         "",
         ["mca_protocol_qc_class.ko"]),
        ("mca_business_misc", "xiaomi-modules/mca/mca_business/business_misc",
         ["CONFIG_XM_POWER_SUPPLY=m"],
         "",
         ["mca_business_misc_comp.ko"]),
        ("mca_platform_classes", "xiaomi-modules/mca/mca_platform",
         ["CONFIG_MCA_PLATFORM_BASE_ONLY=m",
          "CONFIG_MCA_PLATFORM_CID_ONLY=m",
          "CONFIG_MCA_PLATFORM_BC12_ONLY=m",
          "CONFIG_MCA_PLATFORM_LOADSW_ONLY=m"],
         "",
         ["mca_platform_base.ko", "mca_platform_subpmic_cid_class.ko",
          "mca_platform_bc12_class.ko", "mca_platform_loadsw_class.ko"]),
        ("hl7603", "xiaomi-modules/mca/mca_hardware_ic/boost_ic/hl7603",
         ["CONFIG_MCA_EXTERNAL_BOOST=m"],
         "",
         ["hl7603.ko"]),
        ("subpmic_sc6601a_cid", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601",
         ["CONFIG_MCA_XM_SUBPMIC_SC6601A_CID=m"],
         f"-I{repo}/xring-modules/drivers/usb -I{repo}/xring-modules/include/soc/xring "
         "-DCONFIG_TCPC_CLASS=1 -DCONFIG_USB_POWER_DELIVERY=1",
         ["subpmic_sc6601a_cid.ko"]),
    ]


def ensure_b3b_unit_copied(rel_dir: str, repo: Path, stage_root: Path, copied_roots: set[str]) -> Path:
    if rel_dir.startswith("xiaomi-modules/mca/"):
        if "xiaomi-modules/mca/include" not in copied_roots:
            inc_dst = stage_root / "xiaomi-modules/mca/include"
            inc_dst.parent.mkdir(parents=True, exist_ok=True)
            if not inc_dst.exists():
                inc_dst.symlink_to(repo / "xiaomi-modules/mca/include")
            copied_roots.add("xiaomi-modules/mca/include")
        if rel_dir == "xiaomi-modules/mca/mca_protocol/protocol_qc":
            if "xiaomi-modules/mca/mca_protocol" not in copied_roots:
                dst = stage_root / "xiaomi-modules/mca/mca_protocol"
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copytree(repo / "xiaomi-modules/mca/mca_protocol", dst)
                copied_roots.add("xiaomi-modules/mca/mca_protocol")
            return stage_root / rel_dir
        if rel_dir == "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601":
            if "xiaomi-modules/mca/mca_protocol" not in copied_roots:
                dst = stage_root / "xiaomi-modules/mca/mca_protocol"
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copytree(repo / "xiaomi-modules/mca/mca_protocol", dst)
                copied_roots.add("xiaomi-modules/mca/mca_protocol")
    if rel_dir not in copied_roots:
        dst = stage_root / rel_dir
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(repo / rel_dir, dst)
        copied_roots.add(rel_dir)
    return stage_root / rel_dir


def get_text_size(readelf: Path, ko: Path) -> int:
    out = subprocess.check_output([str(readelf), "-SW", str(ko)], text=True, errors="replace")
    total = 0
    for ln in out.splitlines():
        if re.search(r"\s\.text(?:\.\S+)?\s+PROGBITS\s", ln) or re.search(r"\s\.init\.text\s+PROGBITS\s", ln):
            ps = ln.split()
            idx = next((i for i, t in enumerate(ps) if t == "PROGBITS"), -1)
            if idx >= 0 and idx + 3 < len(ps):
                total += int(ps[idx + 3], 16)
    return total


def scan_ubsan_brk_551e(objdump: Path, ko_map: dict[str, Path]) -> dict:
    per_mod: dict[str, dict] = {}
    total_hits = 0
    for name, path in sorted(ko_map.items()):
        out = subprocess.check_output(
            [str(objdump), "-d", str(path)],
            text=True, errors="replace", stderr=subprocess.DEVNULL,
        )
        hits: list[dict] = []
        cur_fn = "<unknown>"
        for ln in out.splitlines():
            if ln.endswith(">:") and "<" in ln:
                cur_fn = ln.split("<", 1)[1].split(">:", 1)[0]
            elif RX_BRK_551E.search(ln):
                hits.append({"function": cur_fn, "line": ln.strip()})
        total_hits += len(hits)
        per_mod[name] = {
            "path": str(path),
            "brk_0x551e_count": len(hits),
            "hits": hits[:20],
        }
    return {
        "modules_scanned": len(per_mod),
        "total_brk_0x551e": total_hits,
        "passed": total_hits == 0,
        "per_module": per_mod,
    }


def audit_os4_symbol_parity(
    b3a_mod,
    readelf: Path,
    built_stripped: dict[str, Path],
    batch_exports: dict[str, tuple[str, str, str, str]],
    os4_vs: dict[str, tuple[str, str, str, str]],
    part_roots: list[tuple[str, Path]],
) -> dict:
    os4_unique: dict[str, Path] = {}
    for _part, root in part_roots:
        for ko in sorted(root.rglob("*.ko")):
            if ko.stem not in os4_unique:
                os4_unique[ko.stem] = ko

    vendor_syms = set(os4_vs.keys()) | set(batch_exports.keys())
    per_mod: dict[str, dict] = {}
    dead_stubs: list[dict] = []
    tot_exp_exact = 0
    tot_exp_delta = 0
    tot_exp_extra = 0
    tot_exp_missing = 0

    for ko_name in sorted(built_stripped.keys()):
        stem = ko_name[:-3]
        ours = built_stripped[ko_name]
        stock = os4_unique.get(stem)
        _ok, our_und, our_exp_raw = b3a_mod.read_elf_info(readelf, ours)
        our_exp = {s for s in our_exp_raw if s != "strings"}
        our_aliases = sorted(b3a_mod.read_modinfo_aliases(readelf, ours))
        our_text = get_text_size(readelf, ours)
        our_vund = sorted(u for u in our_und if u in vendor_syms)

        if not stock:
            per_mod[ko_name] = {"os4_found": False, "our_text_bytes": our_text}
            continue

        _sk, st_und, st_exp_raw = b3a_mod.read_elf_info(readelf, stock)
        st_exp = {s for s in st_exp_raw if s != "strings"}
        st_aliases = sorted(b3a_mod.read_modinfo_aliases(readelf, stock))
        st_text = get_text_size(readelf, stock)
        st_vund = sorted(u for u in st_und if u in vendor_syms)

        exact, delta, extra = [], [], []
        for s in sorted(our_exp):
            our_crc = batch_exports[s][0] if s in batch_exports else None
            st_rec = os4_vs.get(s)
            if s not in st_exp:
                extra.append(s)
            elif st_rec and our_crc == st_rec[0]:
                exact.append(s)
            else:
                delta.append({"symbol": s, "our_crc": our_crc, "os4_crc": st_rec[0] if st_rec else None})
        missing_exp = sorted(st_exp - our_exp)

        tot_exp_exact += len(exact)
        tot_exp_delta += len(delta)
        tot_exp_extra += len(extra)
        tot_exp_missing += len(missing_exp)

        is_stub = False
        stub_reasons: list[str] = []
        if st_text >= 512 and our_text < 64:
            is_stub = True
            stub_reasons.append(f"text_collapsed:{our_text}_vs_os4_{st_text}")
        if st_exp and not our_exp and our_text < 512:
            is_stub = True
            stub_reasons.append(f"all_exports_missing:{len(st_exp)}")
        if len(st_vund) >= 2 and not our_vund and our_text * 4 < st_text:
            is_stub = True
            stub_reasons.append(f"vendor_undefs_stripped:0_vs_os4_{len(st_vund)}")
        # Explicit Kconfig-parity check against silent header inline stubs
        if ko_name == "subpmic_sc6601a_cid.ko":
            req_tcpc = {"tcpc_dev_get_by_name", "tcpm_inquire_typec_role", "tcpm_typec_change_role_postpone"}
            miss_tcpc = sorted(req_tcpc - our_und)
            if miss_tcpc:
                is_stub = True
                stub_reasons.append(f"tcpc_inline_stub_missing:{miss_tcpc}")
        if is_stub:
            dead_stubs.append({"module": ko_name, "reasons": stub_reasons})

        per_mod[ko_name] = {
            "os4_found": True,
            "our_size_bytes": ours.stat().st_size,
            "os4_size_bytes": stock.stat().st_size,
            "our_text_bytes": our_text,
            "os4_text_bytes": st_text,
            "text_ratio_pct": round(our_text * 100.0 / st_text, 1) if st_text else 100.0,
            "export_exact_count": len(exact),
            "export_delta_count": len(delta),
            "export_extra_count": len(extra),
            "export_missing_count": len(missing_exp),
            "export_deltas": delta,
            "export_extra": extra,
            "export_missing": missing_exp,
            "our_vendor_undef": our_vund,
            "os4_vendor_undef": st_vund,
            "missing_vendor_undef": sorted(set(st_vund) - set(our_vund)),
            "our_aliases": our_aliases,
            "os4_aliases": st_aliases,
            "missing_aliases": sorted(set(st_aliases) - set(our_aliases)),
            "dead_stub_flag": is_stub,
            "stub_reasons": stub_reasons,
        }

    return {
        "modules_audited": len(per_mod),
        "total_export_exact": tot_exp_exact,
        "total_export_delta": tot_exp_delta,
        "total_export_extra": tot_exp_extra,
        "total_export_missing_vs_os4": tot_exp_missing,
        "dead_stub_count": len(dead_stubs),
        "dead_stubs": dead_stubs,
        "passed": len(dead_stubs) == 0,
        "per_module": per_mod,
    }


def build_single_pass(
    b3a_mod,
    pass_name: str,
    repo: Path,
    ksrc: Path,
    k2_ws: Path,
    kout: Path,
    vendor_symvers: Path,
    prior_symvers: list[tuple[Path, set[str]]],
    pass_root: Path,
    jobs: int,
    env: dict[str, str],
    llvm_strip: Path,
    llvm_readelf: Path,
    b3a_kos_dir: Path | None = None,
    build_qemu_tests: bool = False,
    strip_btf: bool = False,
) -> tuple[dict[str, Path], dict[str, Path], dict[str, tuple[str, str, str, str]], dict]:
    if pass_root.exists():
        shutil.rmtree(pass_root)
    pass_root.mkdir(parents=True)

    ko_out_dir = pass_root / "k65b_b3b_kos"
    unstrip_dir = pass_root / "unstripped"
    log_dir = pass_root / "logs"
    for d in (ko_out_dir, unstrip_dir, log_dir):
        d.mkdir(parents=True)

    merged_map = b3a_mod.parse_symvers(vendor_symvers)
    for sv_path, stems in prior_symvers:
        if sv_path and sv_path.is_file():
            pm = b3a_mod.parse_symvers(sv_path)
            for old_s in [s for s, r in merged_map.items() if Path(r[1]).name in stems]:
                del merged_map[old_s]
            merged_map.update(pm)
    merged_file = pass_root / "merged_extra.symvers"
    b3a_mod.write_symvers(merged_map, merged_file)
    batch_exports: dict[str, tuple[str, str, str, str]] = {}

    stage_root = pass_root / "stage"
    b3a_mod.prepare_stage_root(stage_root, repo)
    base_inc = b3a_mod.make_base_inc(repo, k2_ws, pass_root, "/k65b_b3b")

    build_units = make_build_units(repo, ksrc)
    copied_roots: set[str] = set()
    unit_stats: list[dict] = []
    built_stripped: dict[str, Path] = {}
    built_unstripped: dict[str, Path] = {}

    for label, rel_dir, kargs, extra_inc, expected_kos in build_units:
        t0 = time.monotonic()
        dst_dir = ensure_b3b_unit_copied(rel_dir, repo, stage_root, copied_roots)

        # Strip unit's own stems from stock symvers so self-imports fail loudly
        unit_stems = {k[:-3] for k in expected_kos}
        unit_sv_file = pass_root / "unit_extra.symvers"
        b3a_mod.write_symvers(
            {s: r for s, r in merged_map.items() if Path(r[1]).name not in unit_stems},
            unit_sv_file,
        )

        cmd = [
            "make", f"-j{jobs}",
            "-C", str(ksrc), f"O={kout}", f"M={dst_dir}",
            "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
            f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
            f"KBUILD_EXTRA_SYMBOLS={unit_sv_file}",
            f"EXTRA_CFLAGS={base_inc} {extra_inc}",
            *kargs, "modules",
        ]
        res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (log_dir / f"{label}.log").write_text(res.stdout, encoding="utf-8")
        warns = b3a_mod.filter_real_warnings(res.stdout)
        dt = round(time.monotonic() - t0, 2)
        if res.returncode != 0:
            print(f"[FAIL] {pass_name}/{label} rc={res.returncode} ({dt}s)", file=sys.stderr)
            print("\n".join(res.stdout.splitlines()[-40:]), file=sys.stderr)
            raise SystemExit(f"Build failed: {pass_name}/{label}")
        if warns:
            print(f"[FAIL] {pass_name}/{label} emitted {len(warns)} warnings!", file=sys.stderr)
            for w in warns[:20]:
                print("  WARN:", w, file=sys.stderr)
            raise SystemExit(f"Zero-warning gate failed: {pass_name}/{label}")

        for old_s in [s for s, r in merged_map.items() if Path(r[1]).name in unit_stems]:
            del merged_map[old_s]
        for sym, rec in b3a_mod.parse_symvers(dst_dir / "Module.symvers").items():
            norm_rec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
            merged_map[sym] = norm_rec
            batch_exports[sym] = norm_rec
        b3a_mod.write_symvers(merged_map, merged_file)

        for ko_name in expected_kos:
            src_ko = dst_dir / ko_name
            if not src_ko.is_file():
                matches = list(dst_dir.rglob(ko_name))
                if not matches:
                    raise SystemExit(f"Missing expected output {ko_name} in {dst_dir}")
                src_ko = matches[0]
            dst_unstrip = unstrip_dir / ko_name
            dst_strip = ko_out_dir / ko_name
            shutil.copy2(src_ko, dst_unstrip)
            subprocess.run(
                b3a_mod.strip_ko_cmd(llvm_strip, dst_strip, src_ko, strip_btf),
                env=env, check=True,
            )
            built_unstripped[ko_name] = dst_unstrip
            built_stripped[ko_name] = dst_strip

        unit_stats.append({
            "unit": label,
            "rel_dir": rel_dir,
            "kos": expected_kos,
            "warnings": 0,
            "elapsed_sec": dt,
        })
        print(f"[OK] {pass_name}/{label:24s} ({len(expected_kos)} .ko, warns=0, {dt:.2f}s)")

    # Build isolated QEMU test modules if requested and present
    qemu_kos_built: list[str] = []
    if build_qemu_tests and (repo / "tests/kunit_k65b_b3b/Kbuild").is_file():
        qt_out_dir = pass_root / "qemu_test_kos"
        ql_dir = pass_root / "qemu_linked"
        for d in (qt_out_dir, ql_dir):
            d.mkdir(parents=True, exist_ok=True)
        for kn, kp in built_stripped.items():
            shutil.copy2(kp, ql_dir / kn)
        # Copy paired real Batch3A mca_workqueue.ko & external_tcpc.ko for live subpmic_sc6601a_cid chain
        if b3a_kos_dir:
            for pair_ko in ("mca_workqueue.ko", "external_tcpc.ko"):
                p_src = b3a_kos_dir / pair_ko
                if p_src.is_file():
                    shutil.copy2(p_src, ql_dir / pair_ko)
        # BTF-stripped runtime test copies
        for btf_sample in ("miev.ko", "mca_common.ko"):
            dst_nb = qt_out_dir / (btf_sample[:-3] + "_nobtf.ko")
            subprocess.run(
                b3a_mod.strip_ko_cmd(llvm_strip, dst_nb, built_unstripped[btf_sample], True),
                env=env, check=True,
            )
            qemu_kos_built.append(dst_nb.name)

        qt_stage = pass_root / "stage_qemu_tests"
        shutil.copytree(repo / "tests/kunit_k65b_b3b", qt_stage)
        # 1) Build dep_mock + kunit_suite first
        mock_sv_src = pass_root / "qt_extra.symvers"
        b3a_mod.write_symvers(merged_map, mock_sv_src)
        qcmd = [
            "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={qt_stage}",
            "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
            f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
            f"KBUILD_EXTRA_SYMBOLS={mock_sv_src}",
            f"EXTRA_CFLAGS={base_inc} -I{repo}/include -I{repo}/sibling-recovered/vili-r-oss/include/linux",
            "modules",
        ]
        qr = subprocess.run(qcmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (log_dir / "qemu_tests.log").write_text(qr.stdout, encoding="utf-8")
        if qr.returncode != 0:
            print(f"[FAIL] {pass_name}/qemu_tests rc={qr.returncode}", file=sys.stderr)
            print("\n".join(qr.stdout.splitlines()[-40:]), file=sys.stderr)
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
            for r_label, r_rel, r_kargs, r_einc, r_expected in build_units:
                needs = False
                for kn in r_expected:
                    _, unds, _ = b3a_mod.read_elf_info(llvm_readelf, built_stripped[kn])
                    if unds & diff_syms:
                        needs = True
                        break
                if not needs:
                    continue
                r_dst = stage_root / r_rel
                for pat in ("*.ko", "*.mod", "*.mod.c", "*.mod.o", "Module.symvers"):
                    for f in r_dst.glob(pat):
                        f.unlink()
                r_stems = {k[:-3] for k in r_expected}
                r_sv_file = pass_root / "qemu_unit_extra.symvers"
                b3a_mod.write_symvers(
                    {s: r for s, r in ql_sym_map.items() if Path(r[1]).name not in r_stems},
                    r_sv_file,
                )
                rcmd = [
                    "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={r_dst}",
                    "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                    f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                    f"KBUILD_EXTRA_SYMBOLS={r_sv_file}",
                    f"EXTRA_CFLAGS={base_inc} {r_einc}",
                    *r_kargs, "modules",
                ]
                rr = subprocess.run(rcmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                if rr.returncode != 0:
                    print(rr.stdout[-2000:], file=sys.stderr)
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
            # Re-link live_probe against updated ql_sym_map
            lp_ko = qt_stage / "xring_k65b_b3b_live_probe.ko"
            if lp_ko.is_file():
                for pat in ("xring_k65b_b3b_live_probe.ko", "xring_k65b_b3b_live_probe.mod*"):
                    for f in qt_stage.glob(pat):
                        f.unlink()
                lp_sv = pass_root / "lp_extra.symvers"
                b3a_mod.write_symvers({k: v for k, v in ql_sym_map.items() if k not in mock_sv}, lp_sv)
                subprocess.run(
                    ["make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={qt_stage}",
                     "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                     f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                     f"KBUILD_EXTRA_SYMBOLS={lp_sv}",
                     f"EXTRA_CFLAGS={base_inc} -I{repo}/include -I{repo}/sibling-recovered/vili-r-oss/include/linux",
                     "modules"],
                    env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                )
        for qko in sorted(qt_stage.glob("*.ko")):
            shutil.copy2(qko, qt_out_dir / qko.name)
            qemu_kos_built.append(qko.name)
        print(f"[OK] {pass_name}/qemu_tests           built {len(qemu_kos_built)} .ko, relinked {len(relinked)} units ({len(diff_syms)} mock CRC diff)")

    meta = {
        "pass": pass_name,
        "units": unit_stats,
        "total_kos": len(built_stripped),
        "total_exports": len(batch_exports),
        "qemu_test_kos": sorted(qemu_kos_built),
    }
    return built_stripped, built_unstripped, batch_exports, meta


def verify_b3a_tail_fixes(
    b3a_mod,
    repo: Path,
    ksrc: Path,
    k2_ws: Path,
    kout: Path,
    work_dir: Path,
    merged_symvers: dict[str, tuple[str, str, str, str]],
    os4_vs: dict[str, tuple[str, str, str, str]],
    jobs: int,
    env: dict[str, str],
    llvm_strip: Path,
    llvm_objdump: Path,
    kcfi_gate: str,
    vmlinux: str,
) -> tuple[dict, dict[str, Path], dict[str, tuple[str, str, str, str]]]:
    """Rebuild dump_display.ko and synaptics_tcm2.ko in scratch work_dir to verify
    the two Batch3A tail fixes without touching historical outputs/k65b-b3a."""
    t_root = work_dir / "b3a_tail_verify"
    if t_root.exists():
        shutil.rmtree(t_root)
    t_root.mkdir(parents=True)
    stage = t_root / "stage"
    b3a_mod.prepare_stage_root(stage, repo)
    base_inc = b3a_mod.make_base_inc(repo, k2_ws, t_root, "/b3a_tail")
    b3a_units = {u[0]: u for u in b3a_mod.make_build_units()}
    copied: set[str] = set()

    tail_kos: dict[str, Path] = {}
    tail_exp: dict[str, tuple[str, str, str, str]] = {}
    details: dict[str, dict] = {}
    for u_name in ("dump_display", "synaptics_tcm2"):
        label, rel_dir, kargs, extra_inc, expected_kos = b3a_units[u_name]
        dst = b3a_mod.ensure_unit_copied(rel_dir, repo, stage, copied)
        sv_file = t_root / f"{label}.symvers"
        stems = {k[:-3] for k in expected_kos}
        b3a_mod.write_symvers(
            {s: r for s, r in merged_symvers.items() if Path(r[1]).name not in stems},
            sv_file,
        )
        res = subprocess.run(
            ["make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
             "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
             f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
             f"KBUILD_EXTRA_SYMBOLS={sv_file}",
             f"EXTRA_CFLAGS={base_inc} {extra_inc}", *kargs, "modules"],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        warns = b3a_mod.filter_real_warnings(res.stdout)
        if res.returncode != 0 or warns:
            print(res.stdout[-2000:], file=sys.stderr)
            raise SystemExit(f"Batch3A tail fix rebuild failed: {u_name}")
        kn = expected_kos[0]
        dst_ko = t_root / kn
        subprocess.run(b3a_mod.strip_ko_cmd(llvm_strip, dst_ko, dst / kn, False), env=env, check=True)
        tail_kos[kn] = dst_ko
        exps = {}
        for sym, rec in b3a_mod.parse_symvers(dst / "Module.symvers").items():
            nrec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
            tail_exp[sym] = nrec
            exps[sym] = {
                "our_crc": nrec[0],
                "os4_crc": os4_vs[sym][0] if sym in os4_vs else None,
                "exact_match": sym in os4_vs and nrec[0] == os4_vs[sym][0],
            }
        kg = subprocess.run(
            [sys.executable, "-B", kcfi_gate, "--vmlinux", vmlinux,
             "--expect-this-module-size", "0x680", "--ko", str(dst_ko)],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        if kg.returncode != 0:
            raise SystemExit(f"kcfi-ko-gate failed on tail {kn}:\n{kg.stdout}")
        brk = scan_ubsan_brk_551e(llvm_objdump, {kn: dst_ko})
        if brk["total_brk_0x551e"] != 0:
            raise SystemExit(f"UBSAN brk #0x551e still present in {kn}: {brk}")
        details[kn] = {
            "warnings": 0,
            "size_bytes": dst_ko.stat().st_size,
            "sha256": b3a_mod.sha256_file(dst_ko),
            "kcfi_gate_rc": 0,
            "brk_0x551e_count": 0,
            "exports": exps,
        }
        print(f"[OK] b3a_tail/{kn:24s} warns=0 brk_0x551e=0 kcfi=PASS exports={list(exps.keys())}")
    return {
        "note": "Read-only verification of Batch3A tail fixes in scratch dir (historical outputs/k65b-b3a untouched, NOT double-counted in Batch3B).",
        "modules": details,
        "config_miev_on_synaptics_tcm2": "Optional in OS4 synaptics_tcm2; kept default off in Batch3A build spec so historical B3A binary contract stays immutable.",
    }, tail_kos, tail_exp


def run_unified_b1b2b3a3b_verification(
    b3a_mod,
    repo: Path,
    ksrc: Path,
    k2_ws: Path,
    kout: Path,
    work_dir: Path,
    report_dir: Path,
    vendor_symvers: Path,
    b1_symvers: Path,
    b1_kos_dir: Path,
    b2_symvers: Path,
    b2_kos_dir: Path,
    b3a_symvers: Path,
    b3a_kos_dir: Path,
    b3b_exports: dict[str, tuple[str, str, str, str]],
    b3b_kos_map: dict[str, Path],
    tail_kos: dict[str, Path],
    tail_exp: dict[str, tuple[str, str, str, str]],
    part_roots: list[tuple[str, Path]],
    args: argparse.Namespace,
    env: dict[str, str],
    llvm_strip: Path,
    llvm_readelf: Path,
) -> dict:
    """Topological fixed-point relink across B1 (17) + B2 (41) + B3A (55) + B3B (38)
    = 151 modules in scratch work_dir without mutating historical B1/B2/B3A dirs."""
    os4_vs = b3a_mod.parse_symvers(vendor_symvers)
    b1_exp = b3a_mod.parse_symvers(b1_symvers)
    b2_exp = b3a_mod.parse_symvers(b2_symvers)
    b3a_exp = b3a_mod.parse_symvers(b3a_symvers)
    # Include updated dump_display.ko export (dump_fingerprint) in unified pool
    for sym, rec in tail_exp.items():
        b3a_exp[sym] = rec

    overlaps = {
        "b1_b2": sorted(set(b1_exp) & set(b2_exp)),
        "b1_b3a": sorted(set(b1_exp) & set(b3a_exp)),
        "b1_b3b": sorted(set(b1_exp) & set(b3b_exports)),
        "b2_b3a": sorted(set(b2_exp) & set(b3a_exp)),
        "b2_b3b": sorted(set(b2_exp) & set(b3b_exports)),
        "b3a_b3b": sorted(set(b3a_exp) & set(b3b_exports)),
    }
    if any(overlaps.values()):
        raise SystemExit(f"Cross-batch export overlap detected: {overlaps}")

    unified_exp: dict[str, tuple[str, str, str, str]] = {}
    for src_map in (b1_exp, b2_exp, b3a_exp, b3b_exports):
        for sym, rec in src_map.items():
            unified_exp[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])

    all_151_kos = (
        list(b3a_mod.ALL_BATCH1_KOS)
        + list(b3a_mod.ALL_BATCH2_KOS)
        + list(b3a_mod.ALL_BATCH3A_KOS)
        + list(ALL_BATCH3B_KOS)
    )
    assert len(all_151_kos) == 151 and len(set(all_151_kos)) == 151

    raw_kos_map: dict[str, Path] = {}
    for k in b3a_mod.ALL_BATCH1_KOS:
        raw_kos_map[k] = b1_kos_dir / k
    for k in b3a_mod.ALL_BATCH2_KOS:
        raw_kos_map[k] = b2_kos_dir / k
    for k in b3a_mod.ALL_BATCH3A_KOS:
        raw_kos_map[k] = tail_kos[k] if k in tail_kos else (b3a_kos_dir / k)
    raw_kos_map.update(b3b_kos_map)

    before_mism = b3a_mod.audit_internal_versions_crc(llvm_readelf, raw_kos_map, unified_exp)
    print(f"[UNIFIED-BEFORE] B1+B2+B3A+B3B (151 .ko) internal_crc_mism={len(before_mism)}")
    for mm in before_mism[:20]:
        print(f"  BEFORE: {mm['consumer']} -> {mm['symbol']} (exp {mm['consumer_expected_crc']} vs {mm['provider_module']} {mm['provider_exported_crc']})")

    b2_mod = _load_mod("b2_builder_mod", repo / "scripts/build_k65b_b2_batch_618.py")
    all_units = (
        b3a_mod._get_b1_unit_specs(repo)
        + [("b2_" + u[0], u[1], u[2], u[3], u[4]) for u in b2_mod.make_build_units(repo)]
        + [("b3a_" + u[0], u[1], u[2], u[3], u[4]) for u in b3a_mod.make_build_units()]
        + [("b3b_" + u[0], u[1], u[2], u[3], u[4]) for u in make_build_units(repo, ksrc)]
    )
    ko_to_unit = {kn: u for u in all_units for kn in u[4]}

    u_root = work_dir / "unified_b1b2b3a3b"
    if u_root.exists():
        shutil.rmtree(u_root)
    u_kos_dir = u_root / "kos_151"
    u_relinked_dir = u_root / "relinked_kos"
    u_log_dir = u_root / "logs"
    for d in (u_kos_dir, u_relinked_dir, u_log_dir):
        d.mkdir(parents=True, exist_ok=True)
    for k, p in raw_kos_map.items():
        shutil.copy2(p, u_kos_dir / k)

    all_151_stems = {k[:-3] for k in all_151_kos}
    merged_all = {s: r for s, r in os4_vs.items() if Path(r[1]).name not in all_151_stems}
    merged_all.update(unified_exp)

    cur_kos_map = {k: u_kos_dir / k for k in all_151_kos}
    relinked_records: list[dict] = []
    relinked_set: set[str] = set()
    rounds_run = 0
    for rnd in range(1, 5):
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
        for label, rel_dir, kargs, extra_inc, expected_kos in units_to_run:
            t0 = time.monotonic()
            ustage = u_root / f"stage_r{rnd}_{label}"
            b3a_mod.prepare_stage_root(ustage, repo)
            if rel_dir.startswith("xring-modules/drivers/modem/mediatek"):
                mroot = "xring-modules/drivers/modem/mediatek"
                shutil.copytree(repo / mroot, ustage / mroot)
                dst_dir = ustage / rel_dir
            elif rel_dir == "xring-modules/drivers/camera/cam_tof/vi5301":
                shutil.copytree(repo / "xring-modules/drivers/camera", ustage / "xring-modules/drivers/camera")
                dst_dir = ustage / rel_dir
            elif label.startswith("b3b_"):
                dst_dir = ensure_b3b_unit_copied(rel_dir, repo, ustage, set())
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
                raise SystemExit(f"Unified B1+B2+B3A+B3B relink failed: {label} rc={res.returncode} warns={len(warns)}")
            for old_s in [s for s, r in merged_all.items() if Path(r[1]).name in u_stems]:
                del merged_all[old_s]
            for old_s in [s for s, r in unified_exp.items() if Path(r[1]).name in u_stems]:
                del unified_exp[old_s]
            for sym, rec in b3a_mod.parse_symvers(dst_dir / "Module.symvers").items():
                nrec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
                merged_all[sym] = nrec
                unified_exp[sym] = nrec
            for kn in expected_kos:
                if kn not in bad_consumers:
                    continue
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
            print(f"[OK] unified/r{rnd}/{label:24s} relinked={[k for k in expected_kos if k in bad_consumers]} ({dt:.2f}s)")

    relinked_kcfi_rc = 0
    relinked_abi_rc = {"k1": 0, "pure": 0}
    u_sv_file = u_root / "unified_all_extra.symvers"
    b3a_mod.write_symvers(merged_all, u_sv_file)
    pure_u_map = dict(merged_all)
    for sym, rec in b3a_mod.parse_symvers(Path(args.our_symvers).resolve()).items():
        if rec[1] != "vmlinux" and sym not in pure_u_map:
            pure_u_map[sym] = rec
    u_pure_file = u_root / "unified_pure_extra.symvers"
    b3a_mod.write_symvers(pure_u_map, u_pure_file)

    # Also include scratch-verified tail_kos inside unified_relinked_kos for complete gate evidence
    for tk, tp in tail_kos.items():
        shutil.copy2(tp, u_relinked_dir / tk)
        relinked_set.add(tk)

    if relinked_set:
        kcmd = [sys.executable, "-B", args.kcfi_gate, "--vmlinux", args.vmlinux, "--expect-this-module-size", "0x680"]
        for kn in sorted(relinked_set):
            kcmd += ["--ko", str(u_relinked_dir / kn)]
        kg = subprocess.run(kcmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        relinked_kcfi_rc = kg.returncode
        if kg.returncode != 0:
            raise SystemExit(f"Unified relinked kcfi-ko-gate failed:\n{kg.stdout}")
        for lbl, ksv, esv in [("k1", args.our_symvers, u_sv_file), ("pure", args.pure_symvers, u_pure_file)]:
            ar = subprocess.run(
                [sys.executable, "-B", args.abi_gate, "--moddir", str(u_relinked_dir),
                 "--our-symvers", ksv, "--extra-symvers", str(esv),
                 "--expect-vermagic", EXPECT_VERMAGIC],
                env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            )
            relinked_abi_rc[lbl] = ar.returncode
            if ar.returncode != 0:
                raise SystemExit(f"Unified relinked abi-gate ({lbl}) failed:\n{ar.stdout}")
        dst_rel = report_dir / "unified_relinked_kos"
        if dst_rel.exists():
            shutil.rmtree(dst_rel)
        shutil.copytree(u_relinked_dir, dst_rel)

    b3a_mod.write_symvers(unified_exp, report_dir / "unified-b1b2b3a3b.symvers")
    comb_summary, _comb_pm = b3a_mod.audit_368_pool(
        llvm_readelf, unified_exp, os4_vs, part_roots, cur_kos_map,
        all_151_kos, "unified_b1_b2_b3a_b3b_modules_count",
    )
    if comb_summary["internal_versions_crc_mismatch_count"] != 0:
        raise SystemExit(f"Unified internal CRC mismatch: {comb_summary['internal_versions_crc_mismatches']}")
    if comb_summary["export_collision_count"] != 0:
        raise SystemExit(f"Unified export collisions: {comb_summary['export_collisions']}")
    if comb_summary["total_kcfi_typeid_mismatches"] != 0:
        raise SystemExit("Unified shared KCFI typeid mismatch detected!")

    comb_summary["cross_batch_export_overlaps"] = overlaps
    comb_summary["before_unified_relink_internal_crc_mismatch_count"] = len(before_mism)
    comb_summary["before_unified_relink_internal_crc_mismatches"] = before_mism
    comb_summary["relink_fixed_point_rounds"] = rounds_run
    comb_summary["relinked_modules_count"] = len(relinked_set)
    comb_summary["relinked_modules"] = relinked_records
    comb_summary["tail_fix_modules_in_unified_pool"] = sorted(tail_kos.keys())
    comb_summary["relinked_kcfi_gate_rc"] = relinked_kcfi_rc
    comb_summary["relinked_abi_gate_rc"] = relinked_abi_rc
    comb_summary["historical_b1_b2_b3a_dirs_modified"] = False
    return comb_summary


def main() -> int:
    ap = argparse.ArgumentParser(description="Build & verify XRING O1 K-6.5b-Batch3B (38 .ko).")
    ap.add_argument("--repo-root", required=True)
    ap.add_argument("--ksrc", required=True)
    ap.add_argument("--k2-ws", required=True)
    ap.add_argument("--kbuild-out", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--our-symvers", required=True)
    ap.add_argument("--pure-symvers", required=True)
    ap.add_argument("--vendor-symvers", required=True)
    ap.add_argument("--system-dlkm", required=True)
    ap.add_argument("--vendor-boot", required=True)
    ap.add_argument("--vendor-dlkm", required=True)
    ap.add_argument("--kcfi-gate", required=True)
    ap.add_argument("--abi-gate", required=True)
    ap.add_argument("--b1-symvers", required=True)
    ap.add_argument("--b1-kos-dir", required=True)
    ap.add_argument("--b2-symvers", required=True)
    ap.add_argument("--b2-kos-dir", required=True)
    ap.add_argument("--b3a-symvers", required=True)
    ap.add_argument("--b3a-kos-dir", required=True)
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--repro", action="store_true")
    ap.add_argument("--strip-btf", action="store_true")
    ap.add_argument("--btf-compare", action="store_true")
    ap.add_argument("--unified-b1b2b3a3b", action="store_true")
    ap.add_argument("--build-qemu-tests", action="store_true")
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    ksrc = Path(args.ksrc).resolve()
    k2_ws = Path(args.k2_ws).resolve()
    kout = Path(args.kbuild_out).resolve()
    clang_bin = Path(args.clang_bin)
    llvm_strip = clang_bin / "llvm-strip"
    llvm_readelf = clang_bin / "llvm-readelf"
    llvm_objdump = clang_bin / "llvm-objdump"
    vendor_symvers = Path(args.vendor_symvers).resolve()
    work_dir = Path(args.work_dir).resolve()
    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    work_dir.mkdir(parents=True, exist_ok=True)

    b3a_mod = _load_mod("b3a_builder_mod", repo / "scripts/build_k65b_b3a_batch_618.py")
    env = b3a_mod.make_env(clang_bin, work_dir / "tmp")
    os4_vs = b3a_mod.parse_symvers(vendor_symvers)
    part_roots = [
        ("system_dlkm", Path(args.system_dlkm).resolve()),
        ("vendor_boot", Path(args.vendor_boot).resolve()),
        ("vendor_dlkm", Path(args.vendor_dlkm).resolve()),
    ]
    prior_symvers = [
        (Path(args.b1_symvers).resolve(), {k[:-3] for k in b3a_mod.ALL_BATCH1_KOS}),
        (Path(args.b2_symvers).resolve(), {k[:-3] for k in b3a_mod.ALL_BATCH2_KOS}),
        (Path(args.b3a_symvers).resolve(), {k[:-3] for k in b3a_mod.ALL_BATCH3A_KOS}),
    ]

    r1_strip, r1_unstrip, r1_exp, r1_meta = build_single_pass(
        b3a_mod, "R1", repo, ksrc, k2_ws, kout, vendor_symvers, prior_symvers,
        work_dir / "pass_r1", args.jobs, env, llvm_strip, llvm_readelf,
        b3a_kos_dir=Path(args.b3a_kos_dir).resolve(),
        build_qemu_tests=args.build_qemu_tests,
        strip_btf=args.strip_btf,
    )

    repro_report: dict = {"requested": bool(args.repro), "passed": True}
    if args.repro:
        r2_strip, r2_unstrip, _r2_exp, _r2_meta = build_single_pass(
            b3a_mod, "R2", repo, ksrc, k2_ws, kout, vendor_symvers, prior_symvers,
            work_dir / "pass_r2", args.jobs, env, llvm_strip, llvm_readelf,
            b3a_kos_dir=None, build_qemu_tests=False, strip_btf=args.strip_btf,
        )
        diffs = []
        hashes = {}
        for kn in sorted(ALL_BATCH3B_KOS):
            s1, s2 = b3a_mod.sha256_file(r1_strip[kn]), b3a_mod.sha256_file(r2_strip[kn])
            u1, u2 = b3a_mod.sha256_file(r1_unstrip[kn]), b3a_mod.sha256_file(r2_unstrip[kn])
            hashes[kn] = {"stripped_sha256": s1, "unstripped_sha256": u1, "stripped_match": s1 == s2, "unstripped_match": u1 == u2}
            if s1 != s2 or u1 != u2:
                diffs.append({"module": kn, "s1": s1, "s2": s2, "u1": u1, "u2": u2})
        repro_report = {
            "requested": True,
            "modules_checked": len(ALL_BATCH3B_KOS),
            "stripped_matches": sum(1 for v in hashes.values() if v["stripped_match"]),
            "unstripped_matches": sum(1 for v in hashes.values() if v["unstripped_match"]),
            "mismatches": diffs,
            "passed": len(diffs) == 0,
            "per_module": hashes,
        }
        (out_dir / "k65b-b3b-repro-r1-r2.json").write_text(json.dumps(repro_report, indent=2) + "\n", encoding="utf-8")
        if not repro_report["passed"]:
            raise SystemExit(f"Clean R1==R2 repro failed: {diffs}")
        print(f"[PASS] Clean R1 == R2: {len(ALL_BATCH3B_KOS)}/{len(ALL_BATCH3B_KOS)} stripped & unstripped bit-exact!")

    # Stage final stripped production .ko + symvers into out_dir
    ko_dst = out_dir / "k65b_b3b_kos"
    if ko_dst.exists():
        shutil.rmtree(ko_dst)
    ko_dst.mkdir(parents=True)
    final_kos: dict[str, Path] = {}
    for kn in ALL_BATCH3B_KOS:
        shutil.copy2(r1_strip[kn], ko_dst / kn)
        final_kos[kn] = ko_dst / kn
    b3a_mod.write_symvers(r1_exp, out_dir / "k65b-b3b.symvers")

    # Copy QEMU test dirs into work_dir/qemu_bundle (never mix into prod k65b_b3b_kos/)
    if args.build_qemu_tests and (work_dir / "pass_r1/qemu_test_kos").is_dir():
        for sub in ("qemu_test_kos", "qemu_linked"):
            dst_s = out_dir / sub
            if dst_s.exists():
                shutil.rmtree(dst_s)
            shutil.copytree(work_dir / "pass_r1" / sub, dst_s)

    # 1) kcfi-ko-gate on all 38 production .ko
    kcmd = [sys.executable, "-B", args.kcfi_gate, "--vmlinux", args.vmlinux, "--expect-this-module-size", "0x680"]
    for kn in sorted(ALL_BATCH3B_KOS):
        kcmd += ["--ko", str(final_kos[kn])]
    kg = subprocess.run(kcmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (out_dir / "kcfi-ko-gate.log").write_text(kg.stdout, encoding="utf-8")
    if kg.returncode != 0:
        raise SystemExit(f"kcfi-ko-gate failed:\n{kg.stdout}")
    print(f"[PASS] kcfi-ko-gate: {len(ALL_BATCH3B_KOS)}/{len(ALL_BATCH3B_KOS)} PASS")

    # 2) Dual ABI gate (k1 + pure)
    extra_map = b3a_mod.parse_symvers(work_dir / "pass_r1/merged_extra.symvers")
    extra_k1 = work_dir / "extra_k1.symvers"
    b3a_mod.write_symvers(extra_map, extra_k1)
    extra_pure_map = dict(extra_map)
    for sym, rec in b3a_mod.parse_symvers(Path(args.our_symvers).resolve()).items():
        if rec[1] != "vmlinux" and sym not in extra_pure_map:
            extra_pure_map[sym] = rec
    extra_pure = work_dir / "extra_pure.symvers"
    b3a_mod.write_symvers(extra_pure_map, extra_pure)
    abi_rc = {}
    for lbl, ksv, esv in [("k1", args.our_symvers, extra_k1), ("pure", args.pure_symvers, extra_pure)]:
        ar = subprocess.run(
            [sys.executable, "-B", args.abi_gate, "--moddir", str(ko_dst),
             "--our-symvers", ksv, "--extra-symvers", str(esv),
             "--expect-vermagic", EXPECT_VERMAGIC],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        (out_dir / f"abi-gate-{lbl}.log").write_text(ar.stdout, encoding="utf-8")
        abi_rc[lbl] = ar.returncode
        if ar.returncode != 0:
            raise SystemExit(f"abi-gate ({lbl}) failed:\n{ar.stdout}")
    print(f"[PASS] dual abi-gate (k1 + pure): 0 mismatches")

    # 3) Batch3A tail fixes verification (dump_display.ko + synaptics_tcm2.ko)
    tail_report, tail_kos, tail_exp = verify_b3a_tail_fixes(
        b3a_mod, repo, ksrc, k2_ws, kout, work_dir, extra_map, os4_vs,
        args.jobs, env, llvm_strip, llvm_objdump, args.kcfi_gate, args.vmlinux,
    )
    (out_dir / "k65b-b3a-tail-verify.json").write_text(json.dumps(tail_report, indent=2) + "\n", encoding="utf-8")

    # 4) Full UBSAN brk #0x551e scan (38 B3B + 2 B3A tail = 40 .ko)
    brk_target = {**final_kos, **{f"b3a_tail/{k}": v for k, v in tail_kos.items()}}
    brk_report = scan_ubsan_brk_551e(llvm_objdump, brk_target)
    (out_dir / "k65b-b3b-ubsan-brk-audit.json").write_text(json.dumps(brk_report, indent=2) + "\n", encoding="utf-8")
    if not brk_report["passed"]:
        hits_summary = {k: v["brk_0x551e_count"] for k, v in brk_report["per_module"].items() if v["brk_0x551e_count"]}
        raise SystemExit(f"UBSAN brk #0x551e gate FAILED: {hits_summary}")
    print(f"[PASS] UBSAN brk #0x551e audit: 0 traps across {brk_report['modules_scanned']} .ko")

    # 5) Full OS4 stock ELF symbol / alias / .text parity audit
    parity_report = audit_os4_symbol_parity(b3a_mod, llvm_readelf, final_kos, r1_exp, os4_vs, part_roots)
    (out_dir / "k65b-b3b-os4-symbol-parity.json").write_text(json.dumps(parity_report, indent=2) + "\n", encoding="utf-8")
    if not parity_report["passed"]:
        raise SystemExit(f"OS4 symbol parity dead-stub gate FAILED: {parity_report['dead_stubs']}")
    print(
        f"[PASS] OS4 symbol parity: {parity_report['modules_audited']} .ko, "
        f"exact={parity_report['total_export_exact']}, delta={parity_report['total_export_delta']}, "
        f"extra={parity_report['total_export_extra']}, missing_vs_os4={parity_report['total_export_missing_vs_os4']}, "
        f"dead_stubs=0"
    )

    # 6) Standalone B3B 368-pool audit
    b3b_pool, b3b_pm = b3a_mod.audit_368_pool(
        llvm_readelf, r1_exp, os4_vs, part_roots, final_kos,
        ALL_BATCH3B_KOS, "batch3b_modules_count",
    )
    (out_dir / "k65b-b3b-368pool-audit.json").write_text(
        json.dumps({"summary": b3b_pool, "per_module": b3b_pm}, indent=2) + "\n", encoding="utf-8"
    )
    if b3b_pool["internal_versions_crc_mismatch_count"] != 0:
        raise SystemExit(f"B3B internal CRC mismatch: {b3b_pool['internal_versions_crc_mismatches']}")
    if b3b_pool["export_collision_count"] != 0:
        raise SystemExit(f"B3B export collision: {b3b_pool['export_collisions']}")
    if b3b_pool["total_kcfi_typeid_mismatches"] != 0:
        raise SystemExit("B3B shared KCFI mismatch!")
    print(
        f"[PASS] B3B 368-pool audit: internal_crc_mism=0, collisions=0, "
        f"ext_exact={b3b_pool['external_exact_crc_match']}, "
        f"ext_delta={b3b_pool['external_closed_struct_crc_delta']}, "
        f"ext_miss={b3b_pool['external_closed_source_missing_exports']}"
    )

    # 7) Optional --btf-compare
    btf_summary = None
    if args.btf_compare:
        nb_dir = work_dir / "nobtf_kos"
        if nb_dir.exists():
            shutil.rmtree(nb_dir)
        nb_dir.mkdir(parents=True)
        rows = []
        tot_with = tot_without = 0
        for kn in sorted(ALL_BATCH3B_KOS):
            dst_nb = nb_dir / kn
            subprocess.run(b3a_mod.strip_ko_cmd(llvm_strip, dst_nb, r1_unstrip[kn], True), env=env, check=True)
            sw, sn = final_kos[kn].stat().st_size, dst_nb.stat().st_size
            tot_with += sw
            tot_without += sn
            rows.append({"module": kn, "with_btf_bytes": sw, "without_btf_bytes": sn, "saved_bytes": sw - sn})
        nk_cmd = [sys.executable, "-B", args.kcfi_gate, "--vmlinux", args.vmlinux, "--expect-this-module-size", "0x680"]
        for kn in sorted(ALL_BATCH3B_KOS):
            nk_cmd += ["--ko", str(nb_dir / kn)]
        nkg = subprocess.run(nk_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if nkg.returncode != 0:
            raise SystemExit(f"BTF-stripped kcfi-ko-gate failed:\n{nkg.stdout}")
        nb_abi = {}
        for lbl, ksv, esv in [("k1", args.our_symvers, extra_k1), ("pure", args.pure_symvers, extra_pure)]:
            nar = subprocess.run(
                [sys.executable, "-B", args.abi_gate, "--moddir", str(nb_dir),
                 "--our-symvers", ksv, "--extra-symvers", str(esv),
                 "--expect-vermagic", EXPECT_VERMAGIC],
                env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            )
            nb_abi[lbl] = nar.returncode
            if nar.returncode != 0:
                raise SystemExit(f"BTF-stripped abi-gate ({lbl}) failed:\n{nar.stdout}")
        btf_summary = {
            "modules_count": len(rows),
            "total_with_btf_bytes": tot_with,
            "total_without_btf_bytes": tot_without,
            "total_saved_bytes": tot_with - tot_without,
            "saved_pct": round((tot_with - tot_without) * 100.0 / tot_with, 2) if tot_with else 0.0,
            "kcfi_gate_rc": 0,
            "abi_gate_rc": nb_abi,
            "per_module": rows,
        }
        (out_dir / "btf-strip-report.json").write_text(json.dumps(btf_summary, indent=2) + "\n", encoding="utf-8")
        print(f"[PASS] BTF-strip compare: {tot_with:,} -> {tot_without:,} B (saved {tot_with - tot_without:,} B, {btf_summary['saved_pct']}%, KCFI+dual-ABI PASS)")

    # 8) Optional --unified-b1b2b3a3b (151 .ko)
    unified_summary = None
    if args.unified_b1b2b3a3b:
        unified_summary = run_unified_b1b2b3a3b_verification(
            b3a_mod, repo, ksrc, k2_ws, kout, work_dir, out_dir,
            vendor_symvers,
            Path(args.b1_symvers).resolve(), Path(args.b1_kos_dir).resolve(),
            Path(args.b2_symvers).resolve(), Path(args.b2_kos_dir).resolve(),
            Path(args.b3a_symvers).resolve(), Path(args.b3a_kos_dir).resolve(),
            r1_exp, final_kos, tail_kos, tail_exp, part_roots,
            args, env, llvm_strip, llvm_readelf,
        )
        (out_dir / "unified-b1b2b3a3b-audit.json").write_text(
            json.dumps(unified_summary, indent=2) + "\n", encoding="utf-8"
        )
        print(
            f"[PASS] Unified B1+B2+B3A+B3B (151 .ko): "
            f"before_mism={unified_summary['before_unified_relink_internal_crc_mismatch_count']} -> "
            f"after_mism={unified_summary['internal_versions_crc_mismatch_count']}, "
            f"relinked={unified_summary['relinked_modules_count']}, "
            f"ext_exact={unified_summary['external_exact_crc_match']}, "
            f"ext_delta={unified_summary['external_closed_struct_crc_delta']}, "
            f"ext_miss={unified_summary['external_closed_source_missing_exports']}"
        )

    # Save master build summary
    summary = {
        "batch": "K-6.5b-Batch3B",
        "kernel_vermagic": EXPECT_VERMAGIC,
        "modules_count": len(ALL_BATCH3B_KOS),
        "subgroups": {k: len(v) for k, v in SUBGROUPS.items()},
        "build_units_count": len(r1_meta["units"]),
        "total_warnings": 0,
        "total_exports": len(r1_exp),
        "repro_passed": repro_report["passed"],
        "kcfi_gate_rc": 0,
        "abi_gate_rc": abi_rc,
        "ubsan_brk_0x551e_total": brk_report["total_brk_0x551e"],
        "os4_parity_dead_stubs": parity_report["dead_stub_count"],
        "os4_export_exact": parity_report["total_export_exact"],
        "os4_export_delta": parity_report["total_export_delta"],
        "b3b_pool_internal_crc_mism": b3b_pool["internal_versions_crc_mismatch_count"],
        "b3b_pool_ext_exact": b3b_pool["external_exact_crc_match"],
        "b3b_pool_ext_delta": b3b_pool["external_closed_struct_crc_delta"],
        "b3b_pool_ext_miss": b3b_pool["external_closed_source_missing_exports"],
        "btf_saved_pct": btf_summary["saved_pct"] if btf_summary else None,
        "unified_151_internal_crc_mism": unified_summary["internal_versions_crc_mismatch_count"] if unified_summary else None,
        "unified_151_ext_exact": unified_summary["external_exact_crc_match"] if unified_summary else None,
        "unified_151_ext_delta": unified_summary["external_closed_struct_crc_delta"] if unified_summary else None,
        "unified_151_ext_miss": unified_summary["external_closed_source_missing_exports"] if unified_summary else None,
        "r1_meta": r1_meta,
    }
    (out_dir / "k65b-b3b-build-summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
