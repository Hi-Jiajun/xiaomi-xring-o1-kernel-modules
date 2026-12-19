#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Clean Reproducible R1==R2 Builder & L2 Gate for XRING O1 K-6 Batch (6.18.32-4k).

100% offline offline (zero device commands). Builds all 15 K-6 modules:
  1. shub_boot_prepare.ko    (SensorHub boot/DTS/notifiers + sensor_power)
  2. xr_firq.ko              (SensorHub FIRQ)
  3. shub_app_router.ko      (SensorHub 0x45478000 32 KiB SHM ring + ADT)
  4. shub_sensor.ko          (SensorHub sensor DTS)
  5. redriver.ko             (USB/DP redriver core, OS4 KCFI/layout aligned)
  6. ps5169.ko               (PS5169 redriver)
  7. xring_usb_repeater.ko   (PTN3222 eUSB2 repeater)
  8. xring_usb.ko            (XRING O1 USB core + lpmode/doze/flowctrl)
  9. xrse.ko                 (XRSE basic/rip/secboot + embedded xrse_dfx)
 10. npu_freq_drv.ko         (NPU freq devfreq + SMC 0xc3002501/0xc3002502)
 11. xring-hpc.ko            (HPC boot/virtio/AON/MDR)
 12. mi_thermal_interface.ko (independent thermal_message + ipa_cdev_limits)
 13. mi_compat_stub.ko       (optional independent stub, absent from OS4 stock)
 14. xring-drm.ko            (Display DPU/DSI/DP/mi_disp + OS4 IOCTLs 0x44..0x49)
 15. xring-ade.ko            (Display ADE xplayer /dev/xplayer + WFD/MDR hook)

Also builds isolated QEMU-only test modules in qemu_test_kos/ (NEVER shipped in k6_kos/).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True

RX_WARN = re.compile(r"(?:^|\s)(?:warning|WARNING):", re.M)

K6_BUILT_STOCK_MODS = {
    "xring-drm",
    "xring-ade",
    "xr_firq",
    "shub_boot_prepare",
    "shub_app_router",
    "shub_sensor",
    "redriver",
    "ps5169",
    "xring_usb_repeater",
    "xring_usb",
    "xrse",
    "npu_freq_drv",
    "xring-hpc",
    "mi_thermal_interface",
}

K6_CLOSED_SCOPE_MODS = {
    "xring-dwc3",
    "xring-xhci-hcd",
    "nuvolta_1652",
    "protocol_pd_manager",
}

K6_ALL_STOCK_SCOPE = K6_BUILT_STOCK_MODS | K6_CLOSED_SCOPE_MODS
EXPECTED_KO_COUNT = 15


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def make_env(clang_bin: Path, tmp_dir: Path) -> dict[str, str]:
    tmp_dir.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env["PATH"] = f"{clang_bin}:{env.get('PATH', '')}"
    env["LC_ALL"] = "C"
    env["TZ"] = "UTC"
    env["KBUILD_BUILD_TIMESTAMP"] = "Thu Jan 01 00:00:00 UTC 1970"
    env["KBUILD_BUILD_USER"] = "xring"
    env["KBUILD_BUILD_HOST"] = "xring-o1"
    env["SOURCE_DATE_EPOCH"] = "0"
    env["ZERO_AR_DATE"] = "1"
    env["KBUILD_GENDWARFKSYMS_STABLE"] = "1"
    env["TMPDIR"] = str(tmp_dir)
    env["TEMP"] = str(tmp_dir)
    env["TMP"] = str(tmp_dir)
    return env


def parse_symvers(path: Path) -> dict[str, tuple[str, str, str, str]]:
    out: dict[str, tuple[str, str, str, str]] = {}
    if not path.is_file():
        return out
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = ln.split("\t")
        if len(parts) < 4:
            parts = ln.split()
        if len(parts) >= 4:
            crc, sym, mod, etype = parts[0].strip(), parts[1].strip(), parts[2].strip(), parts[3].strip()
            ns = parts[4].strip() if len(parts) >= 5 else ""
            out[sym] = (crc.lower(), mod, etype, ns)
    return out


def merge_symvers(paths: list[Path], dst: Path) -> Path:
    merged: dict[str, tuple[str, str, str, str]] = {}
    for p in paths:
        for sym, rec in parse_symvers(p).items():
            merged[sym] = rec
    lines = [f"{crc}\t{sym}\t{mod}\t{etype}\t{ns}" for sym, (crc, mod, etype, ns) in sorted(merged.items())]
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text("\n".join(lines) + ("\n" if lines else ""), encoding="utf-8")
    return dst


def copy_tree_clean(src: Path, dst: Path) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src, dst, symlinks=True)


def run_kbuild(
    common: Path,
    kout: Path,
    mod_dir: Path,
    ws_dir: Path,
    stage_root: Path,
    repo: Path,
    clang_bin: Path,
    extra_symvers: Path,
    extra_cflags: list[str],
    extra_vars: list[str],
    jobs: int,
    log_path: Path,
    label: str,
) -> dict:
    env = make_env(clang_bin, stage_root / "_tmp")
    base_flags = [
        f"-I{ws_dir / 'xring_dt_inc'}",
        f"-I{ws_dir / 'xring-uapi'}",
        f"-I{ws_dir / 'xring-modules/include'}",
        f"-I{ws_dir / 'platform/O1'}",
        f"-I{ws_dir / 'include'}",
        *extra_cflags,
        f"-ffile-prefix-map={stage_root}=/k6_stage",
        f"-ffile-prefix-map={ws_dir}=/k6_ws",
        f"-ffile-prefix-map={repo}=/k6_src",
        f"-ffile-prefix-map={Path.home()}=/k6_ext",
        f"-fdebug-prefix-map={stage_root}=/k6_stage",
        f"-fdebug-prefix-map={ws_dir}=/k6_ws",
        f"-fdebug-prefix-map={repo}=/k6_src",
        f"-fdebug-prefix-map={Path.home()}=/k6_ext",
        "-fno-ident",
    ]
    cmd = [
        "make", "-C", str(common), f"O={kout}", f"M={mod_dir}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
        f"KERNEL_SRC={common}", f"XRING_TOP={repo}", f"TOP={ws_dir}", f"ROOT_DIR={ws_dir}",
        f"EXTRA_CFLAGS={' '.join(base_flags)}",
        f"KBUILD_EXTRA_SYMBOLS={extra_symvers}",
        *extra_vars,
        f"-j{jobs}", "modules",
    ]
    t0 = time.monotonic()
    p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    dt = round(time.monotonic() - t0, 2)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_path.write_text(p.stdout, encoding="utf-8")
    warn_lines = [ln for ln in p.stdout.splitlines() if RX_WARN.search(ln)]
    kos = sorted(mod_dir.glob("*.ko"))
    ok = (p.returncode == 0) and (len(kos) > 0) and (len(warn_lines) == 0)
    return {
        "label": label,
        "rc": p.returncode,
        "ok": ok,
        "warnings": len(warn_lines),
        "warn_sample": warn_lines[:10],
        "kos": [str(k) for k in kos],
        "ko_names": [k.name for k in kos],
        "symvers": str(mod_dir / "Module.symvers"),
        "elapsed_sec": dt,
        "log": str(log_path),
        "tail": "\n".join(p.stdout.splitlines()[-40:]) if not ok else "",
    }


def stage_k6_plan(repo: Path, ws_dir: Path, stage: Path) -> list[tuple[str, Path, list[str], list[str]]]:
    tee_inc = repo / "xring-modules/drivers/tee/mitee/mitee/tee"
    sh_root = stage / "sensorhub"
    copy_tree_clean(repo / "xring-modules/drivers/sensorhub", sh_root)

    mca_root = stage / "mca"
    copy_tree_clean(repo / "xiaomi-modules/mca/include", mca_root / "include")
    copy_tree_clean(
        repo / "xiaomi-modules/mca/mca_hardware_ic/redriver/ps5169",
        mca_root / "mca_hardware_ic/redriver/ps5169",
    )

    usb_rep = stage / "usb_rep"
    copy_tree_clean(repo / "xring-modules/drivers/usb", usb_rep)
    usb_core = stage / "usb_core"
    copy_tree_clean(repo / "xring-modules/drivers/usb", usb_core)

    xrse_root = stage / "xrse"
    copy_tree_clean(repo / "xring-modules/drivers/xrse", xrse_root)

    npu_root = stage / "npufreq"
    copy_tree_clean(repo / "xring-modules/drivers/npufreq", npu_root)

    hpc_root = stage / "hpc"
    copy_tree_clean(repo / "xring-modules/drivers/hpc", hpc_root)

    therm_root = stage / "mi_thermal"
    copy_tree_clean(repo / "xiaomi-modules/thermal/mi_thermal_interface", therm_root)

    compat_root = stage / "mi_compat"
    copy_tree_clean(repo / "xiaomi-modules/compat/mi_compat_stub", compat_root)

    dpu_root = stage / "dpu"
    copy_tree_clean(repo / "xring-modules/drivers/display/dpu", dpu_root)
    dpu_hw_dir = dpu_root / "dpu_hw"
    copy_tree_clean(repo / "graphics/dpu_hw", dpu_hw_dir)

    ade_root = stage / "ade"
    copy_tree_clean(repo / "xring-modules/drivers/display/ade", ade_root)

    return [
        ("shub_boot_prepare", sh_root / "boot_prepare", [], ["CONFIG_XRING_SH_BOOT=m"]),
        ("xr_firq", sh_root / "firq", [], ["CONFIG_XRING_FIRQ=m"]),
        ("shub_app_router", sh_root / "framework/app_router",
         ["-DCONFIG_XRING_SH_APP_ROUTER_RESET_SENSOR_POWER=1"],
         ["CONFIG_XRING_SH_APP_ROUTER=m"]),
        ("shub_sensor", sh_root / "sensor", [], ["CONFIG_XRING_SH_SENSOR=m"]),
        ("redriver_ps5169", mca_root / "mca_hardware_ic/redriver/ps5169",
         [f"-I{mca_root / 'include'}", "-DCONFIG_USB_REDRIVER_MODULE=1"],
         ["CONFIG_USB_REDRIVER=m", "CONFIG_USB_REDRIVER_PS5169=m"]),
        ("xring_usb_repeater", usb_rep,
         ["-DCONFIG_XRING_USB_REPEATER_MODULE=1"],
         ["CONFIG_XRING_USB_REPEATER=m"]),
        ("xring_usb", usb_core,
         [f"-I{mca_root}", "-DCONFIG_USB_REDRIVER_MODULE=1", "-DCONFIG_XRING_USB_O1=1",
          "-DCONFIG_XRING_DOZE=1", "-DCONFIG_XRING_SYS_FLOWCTRL=1"],
         ["CONFIG_XRING_USB=m", "CONFIG_XRING_USB_O1=y"]),
        ("xrse", xrse_root,
         [f"-I{tee_inc}", "-DCONFIG_XRING_XRSE_DFX=1", "-DCONFIG_XRING_XRSE_PWRMNG=1",
          "-DCONFIG_XRING_XRSE_RIP=1", "-DCONFIG_XRING_XRSE_SECBOOT=1",
          "-DCONFIG_XRING_XRSE_BOOT_RETRY_RECORD=1",
          "-DCONFIG_MIEV_MODULE=1",
          "-DCONFIG_XRING_MITEE_SUPPORT_MODULE=1"],
         ["CONFIG_XRING_XRSE=m", "CONFIG_XRING_XRSE_DFX=y", "CONFIG_XRING_XRSE_PWRMNG=y",
          "CONFIG_XRING_XRSE_RIP=y", "CONFIG_XRING_XRSE_SECBOOT=y",
          "CONFIG_XRING_XRSE_BOOT_RETRY_RECORD=y",
          "CONFIG_XRING_MITEE_SUPPORT=m"]),
        ("npu_freq_drv", npu_root, [], ["CONFIG_XRING_NPUFREQ_DRV=m"]),
        ("xring-hpc", hpc_root / "hrp",
         [f"-I{tee_inc}", "-DCONFIG_XRING_MITEE_SUPPORT_MODULE=1"],
         ["CONFIG_XRING_HPC_DEVICE=m"]),
        ("mi_thermal_interface", therm_root, [], []),
        ("mi_compat_stub", compat_root, [], []),
        ("xring-drm", dpu_root,
         [f"-I{ws_dir / 'xring-uapi/display'}",
          f"-I{ws_dir / 'xring-modules/include/display'}",
          f"-I{ws_dir / 'platform/O1/common/ddr/include'}",
          f"-I{tee_inc}",
          "-DCONFIG_DRM_XRING_MODULE=1",
          "-DCONFIG_XRING_DOZE=1",
          "-DCONFIG_XRING_CLK_MEDIADVFS=1",
          "-DCONFIG_SWITCH_FSA4480=1",
          "-DCONFIG_XRING_MITEE_SUPPORT_MODULE=1"],
         [f"DRV_SRC={dpu_root}", f"HW_SRC={dpu_hw_dir}", f"dpu_hw={dpu_hw_dir.name}",
          "CONFIG_DRM_XRING=m", "TARGET_PRODUCT=franklin_asic"]),
        ("xring-ade", ade_root, [], ["CONFIG_XRING_ADE=m"]),
    ]


def stage_test_kunit(repo: Path, stage: Path, rel_dir: str) -> Path:
    root = stage / f"t_{rel_dir.replace('/', '_')}"
    mod = root / rel_dir
    copy_tree_clean(repo / rel_dir, mod)
    copy_tree_clean(repo / "include", root / "include")
    copy_tree_clean(repo / "xring-modules/include", root / "xring-modules/include")
    if rel_dir == "tests/kunit_k4":
        copy_tree_clean(repo / "xring-modules/drivers/tee/mitee/mitee/tee",
                        root / "xring-modules/drivers/tee/mitee/mitee/tee")
        copy_tree_clean(repo / "xring-modules/drivers/ufs/xring-ufs",
                        root / "xring-modules/drivers/ufs/xring-ufs")
    if rel_dir == "tests/kunit_k5":
        kb = mod / "Kbuild"
        lines = [ln for ln in kb.read_text(encoding="utf-8").splitlines()
                 if "xring_k5_live_probe.o" not in ln and "xring_k5_dep_mock.o" not in ln]
        kb.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return mod


def audit_stock_pool_consumers(
    local_sv: Path,
    vendor_sv: Path,
    pool_dirs: list[Path],
    llvm_bin: Path,
    out_json: Path,
) -> dict:
    ours = parse_symvers(local_sv)
    vendor = parse_symvers(vendor_sv)
    stock_k6_syms: dict[str, tuple[str, str]] = {}
    for sym, (crc, mod, _, _) in vendor.items():
        mstem = Path(mod).stem
        if mstem in K6_ALL_STOCK_SCOPE:
            stock_k6_syms[sym] = (crc, mstem)

    nm_bin = str(llvm_bin / "llvm-nm")
    consumers: dict[str, list[str]] = {}
    raw_total_files = 0
    raw_ext_files = 0
    unique_ext_names: set[str] = set()
    unique_built_names: set[str] = set()
    unique_closed_names: set[str] = set()
    for d in pool_dirs:
        if not d.is_dir():
            continue
        for ko in sorted(d.rglob("*.ko")):
            raw_total_files += 1
            if ko.stem in K6_BUILT_STOCK_MODS:
                unique_built_names.add(ko.name)
                continue
            if ko.stem in K6_CLOSED_SCOPE_MODS:
                unique_closed_names.add(ko.name)
                continue
            raw_ext_files += 1
            unique_ext_names.add(ko.name)
            out = subprocess.check_output([nm_bin, "-u", str(ko)], text=True, stderr=subprocess.DEVNULL)
            for ln in out.splitlines():
                parts = ln.split()
                if len(parts) >= 2 and parts[0] == "U" and parts[1] in stock_k6_syms:
                    consumers.setdefault(parts[1], []).append(ko.name)

    exact, delta, missing, collisions = [], [], [], []
    for sym in sorted(ours):
        if sym in vendor:
            vm = Path(vendor[sym][1]).stem
            if vm not in K6_BUILT_STOCK_MODS:
                collisions.append({
                    "sym": sym,
                    "our_mod": ours[sym][1],
                    "stock_mod": vm,
                    "our_crc": ours[sym][0],
                    "os4_crc": vendor[sym][0],
                })

    for sym in sorted(consumers):
        scrc, smod = stock_k6_syms[sym]
        clist = sorted(set(consumers[sym]))
        if sym not in ours:
            missing.append({"sym": sym, "stock_mod": smod, "os4_crc": scrc, "consumers": clist})
        elif ours[sym][0] == scrc:
            exact.append({"sym": sym, "mod": ours[sym][1], "crc": scrc, "consumers": clist})
        else:
            delta.append({
                "sym": sym, "mod": ours[sym][1],
                "our_crc": ours[sym][0], "os4_crc": scrc,
                "consumers": clist,
            })

    summary = {
        "raw_total_ko_files": raw_total_files,
        "scanned_stock_ko_files": raw_ext_files,
        "unique_stock_kos": len(unique_ext_names),
        "unique_k6_built_stock_kos": len(unique_built_names),
        "unique_k6_closed_scope_kos": len(unique_closed_names),
        "unique_k6_stock_kos": len(unique_built_names) + len(unique_closed_names),
        "total_pool_unique_kos": len(unique_ext_names) + len(unique_built_names) + len(unique_closed_names),
        "stock_k6_total_exports": len(stock_k6_syms),
        "our_k6_total_exports": len(ours),
        "consumed_k6_symbols": len(consumers),
        "exact_crc_match": len(exact),
        "closed_struct_crc_delta": len(delta),
        "closed_source_missing_exports": len(missing),
        "export_collision_count": len(collisions),
        "exact": exact,
        "delta": delta,
        "missing": missing,
        "export_collisions": collisions,
        "closed_or_merged_gaps": {
            "wake_bl_gate": "Userspace composer_vdi (libdisplay_composer_vdi_impl.z.so), not in xring-drm.ko.",
            "ptn3222": "No separate ptn3222.ko in OS4.0.5.0; handled by xring_usb_repeater.ko (compatible = 'usb-repeater,PTN3222').",
            "xrse_dfx": "No separate xrse_dfx.ko in OS4.0.5.0; embedded inside xrse.ko (dfx/xrse_mdr.c, compatible = 'xring,xrse_dfx').",
            "xring-dwc3.ko": "Closed-source (0 exports, 0 external consumers); upstream 6.18.32 CONFIG_USB_DWC3=y built into K-1 Image.",
            "xring-xhci-hcd.ko": "Closed-source (0 exports, 0 external consumers); upstream 6.18.32 CONFIG_USB_XHCI_HCD=y built into K-1 Image.",
            "nuvolta_1652.ko": "Upstream dijun-v-oss omits shared xiaomi-modules/mca include/inc/mca/*.h (~11 headers); 0 exports, 0 external consumers; OS4 auth_flag@+0x8aa4 & ops(0x258B) modeled honestly without forging opaque enums.",
            "protocol_pd_manager.ko": "Same missing shared MCA headers as nuvolta_1652.ko; 0 exports, 0 external consumers; evt==0x0b modeled in xring_k6_logic.h.",
            "xring-drm.non_o2s_aliases": "xring,dpu-cmdlist component sub-driver, dpu_wfd_sink_get_tlb_index, 2-channel dpu_wfd_event_{register,unregister}, g_dpu_mdr, and xring-ade.ko are implemented in K-6.5a; non-o2s hardware aliases (xring,veu-wb / xring,xupe-wb / lontium,lt7911uxd) are intentionally skipped.",
            "xring_usb.o3_alias": "OS4 adds xring,o3,usb for newer SoC; omitted cleanly for O1 (xring,o1,usb exported).",
            "mi_compat_stub.ko": "Optional independent read-only/sink stub; absent from OS4.0.5.0 stock partitions.",
        },
    }
    out_json.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return summary


def compare_mock_crcs(mock_ko: Path, mock_sv_path: Path, vendor_sv_path: Path, report_json: Path) -> dict:
    m_sv = parse_symvers(mock_sv_path)
    v_sv = parse_symvers(vendor_sv_path)
    exact, delta = [], []
    for sym in sorted(m_sv):
        mcrc = m_sv[sym][0]
        vcrc = v_sv.get(sym, ("MISSING", "", "", ""))[0]
        if mcrc == vcrc:
            exact.append({"sym": sym, "crc": mcrc})
        else:
            delta.append({"sym": sym, "mock_crc": mcrc, "os4_crc": vcrc})
    info = {
        "mock_ko": str(mock_ko),
        "total": len(m_sv),
        "exact": len(exact),
        "delta": len(delta),
        "exact_list": exact,
        "delta_list": delta,
    }
    report_json.write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    return info


def main() -> int:
    ap = argparse.ArgumentParser(description="Build & L2-verify XRING O1 K-6 batch on Linux 6.18.32-4k.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--our-symvers", required=True)
    ap.add_argument("--pure-symvers", default="")
    ap.add_argument("--vendor-symvers", required=True)
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--kcfi-gate", required=True)
    ap.add_argument("--abi-gate", required=True)
    ap.add_argument("--pool-dir", action="append", default=[])
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--repro", action="store_true")
    args = ap.parse_args()

    for label, pstr in (("work-dir", args.work_dir), ("out-dir", args.out_dir)):
        pr = str(Path(pstr).expanduser().resolve())
        if pr.startswith(("/tmp/", "/dev/shm/")) or pr in ("/tmp", "/dev/shm"):
            raise SystemExit(f"Refusing RAM disk for --{label}: {pr}")

    repo = Path(args.repo_root).expanduser().resolve()
    work_dir = Path(args.work_dir).expanduser().resolve()
    ws_dir = work_dir / "k2_ws"
    kout = work_dir / "kbuild_618_o"
    common = ws_dir / "common"
    out_dir = Path(args.out_dir).expanduser().resolve()
    clang_bin = Path(args.clang_bin).expanduser().resolve()
    llvm_strip = clang_bin / "llvm-strip"
    vendor_sv = Path(args.vendor_symvers).expanduser().resolve()

    ko_dir = out_dir / "k6_kos"
    unstr_dir = out_dir / "k6_kos_unstripped"
    test_ko_dir = out_dir / "qemu_test_kos"
    log_dir = out_dir / "logs"
    for d in (ko_dir, unstr_dir, test_ko_dir):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True, exist_ok=True)
    log_dir.mkdir(parents=True, exist_ok=True)

    passes = ["r1", "r2"] if args.repro else ["r1"]
    ko_hash_raw: dict[str, dict[str, str]] = {p: {} for p in passes}
    ko_hash_str: dict[str, dict[str, str]] = {p: {} for p in passes}
    r1_records: list[dict] = []
    all_built_ok = True
    local_k6_sv = out_dir / "k6-local-exports.symvers"
    merged_extra_sv = out_dir / "k6-merged-extra.symvers"
    mock_crc_info: dict = {}

    if not all_built_ok:
        repro_ok = False
    for p_name in passes:
        if p_name == "r2" and not all_built_ok:
            break
        stage = work_dir / "stage_k6_canonical"
        if stage.exists():
            shutil.rmtree(stage)
        stage.mkdir(parents=True)

        plan = stage_k6_plan(repo, ws_dir, stage)
        built_svs: list[Path] = []
        for label, mod_dir, ecf, evars in plan:
            active_sv = merge_symvers([vendor_sv, *built_svs], stage / f"active_{label}.symvers")
            res = run_kbuild(
                common, kout, mod_dir, ws_dir, stage, repo, clang_bin,
                active_sv, ecf, evars, args.jobs,
                log_dir / f"build_{p_name}_{label}.log", label,
            )
            if p_name == "r1":
                r1_records.append(res)
            if res["ok"]:
                svp = Path(res["symvers"])
                if svp.is_file() and svp.stat().st_size > 0:
                    built_svs.append(svp)
                for ks in res["kos"]:
                    kp = Path(ks)
                    sp = stage / f"{kp.name}.stripped"
                    subprocess.run([str(llvm_strip), "--strip-debug", str(kp), "-o", str(sp)], check=True)
                    ko_hash_raw[p_name][kp.name] = sha256_file(kp)
                    ko_hash_str[p_name][kp.name] = sha256_file(sp)
                    if p_name == "r1":
                        shutil.copy2(sp, ko_dir / kp.name)
                        shutil.copy2(kp, unstr_dir / f"{kp.stem}.unstripped.ko")
            else:
                all_built_ok = False
            print(f"[{p_name.upper()} {'PASS' if res['ok'] else 'FAIL'}] {label:<24} kos={res['ko_names']} warn={res['warnings']} ({res['elapsed_sec']}s)")
            if not res["ok"]:
                print(res["tail"], file=sys.stderr)

        if p_name == "r1" and all_built_ok:
            merge_symvers(built_svs, local_k6_sv)
            merge_symvers([vendor_sv, *built_svs], merged_extra_sv)

            for t_rel in ("tests/kunit", "tests/kunit_k3", "tests/kunit_k4", "tests/kunit_k5", "tests/kunit_k6"):
                t_mod = stage_test_kunit(repo, stage, t_rel)
                tres = run_kbuild(
                    common, kout, t_mod, ws_dir, stage, repo, clang_bin,
                    merged_extra_sv, [], [], args.jobs,
                    log_dir / f"build_r1_{t_rel.replace('/', '_')}.log", t_rel,
                )
                if tres["ok"]:
                    for ks in tres["kos"]:
                        kp = Path(ks)
                        subprocess.run([str(llvm_strip), "--strip-debug", str(kp),
                                        "-o", str(test_ko_dir / kp.name)], check=True)
                    if t_rel == "tests/kunit_k6":
                        mock_sv = out_dir / "k6-dep-mock.symvers"
                        shutil.copy2(tres["symvers"], mock_sv)
                        mock_crc_info = compare_mock_crcs(
                            test_ko_dir / "xring_k6_dep_mock.ko",
                            mock_sv, vendor_sv, out_dir / "k6-dep-mock-crc.json",
                        )
                        print(f"[INFO] k6_dep_mock CRC parity vs OS4: total={mock_crc_info['total']} "
                              f"exact={mock_crc_info['exact']} delta={mock_crc_info['delta']}")
                else:
                    all_built_ok = False
                    print(tres["tail"], file=sys.stderr)
                print(f"[R1 {'PASS' if tres['ok'] else 'FAIL'}] {t_rel:<24} kos={tres['ko_names']} warn={tres['warnings']} ({tres['elapsed_sec']}s)")

            if all_built_ok and mock_crc_info.get("delta", 0) > 0:
                delta_syms = {d["sym"] for d in mock_crc_info["delta_list"]}
                nm_bin = str(clang_bin / "llvm-nm")
                ql_dir = test_ko_dir / "qemu_linked"
                ql_dir.mkdir(parents=True, exist_ok=True)
                mock_sv = out_dir / "k6-dep-mock.symvers"
                q_stage = work_dir / "stage_k6_qemu_mocklink"
                if q_stage.exists():
                    shutil.rmtree(q_stage)
                q_stage.mkdir(parents=True)
                q_plan = stage_k6_plan(repo, ws_dir, q_stage)
                q_svs: list[Path] = [mock_sv, local_k6_sv]
                relinked = []
                rec_by_label = {r["label"]: r for r in r1_records}
                for label, mod_dir, ecf, evars in q_plan:
                    knames = rec_by_label[label]["ko_names"]
                    needs_relink = False
                    for kn in knames:
                        uout = subprocess.check_output([nm_bin, "-u", str(ko_dir / kn)], text=True)
                        for ln in uout.splitlines():
                            ps = ln.split()
                            if len(ps) >= 2 and ps[0] == "U" and ps[1] in delta_syms:
                                needs_relink = True
                                break
                    if not needs_relink:
                        for kn in knames:
                            shutil.copy2(ko_dir / kn, ql_dir / kn)
                        continue
                    q_act = merge_symvers([vendor_sv, *q_svs], q_stage / f"q_{label}.symvers")
                    qres = run_kbuild(
                        common, kout, mod_dir, ws_dir, q_stage, repo, clang_bin,
                        q_act, ecf, evars, args.jobs,
                        log_dir / f"build_qemu_link_{label}.log", f"qemu_{label}",
                    )
                    if not qres["ok"]:
                        all_built_ok = False
                        print(qres["tail"], file=sys.stderr)
                        break
                    svp = Path(qres["symvers"])
                    if svp.is_file() and svp.stat().st_size > 0:
                        q_svs.append(svp)
                    for ks in qres["kos"]:
                        kp = Path(ks)
                        subprocess.run([str(llvm_strip), "--strip-debug", str(kp),
                                        "-o", str(ql_dir / kp.name)], check=True)
                        relinked.append(kp.name)
                print(f"[INFO] built qemu_test_kos/qemu_linked/ (relinked={relinked}, delta={mock_crc_info['delta']})")

    repro_ok = all_built_ok and (len(ko_hash_str["r1"]) == EXPECTED_KO_COUNT)
    repro_diffs: list[dict] = []
    if args.repro:
        if len(ko_hash_str["r1"]) != EXPECTED_KO_COUNT or len(ko_hash_str["r2"]) != EXPECTED_KO_COUNT:
            repro_ok = False
        for kname in sorted(set(ko_hash_str["r1"]) | set(ko_hash_str["r2"])):
            if (ko_hash_str["r1"].get(kname) != ko_hash_str["r2"].get(kname) or
                    ko_hash_raw["r1"].get(kname) != ko_hash_raw["r2"].get(kname)):
                repro_ok = False
                repro_diffs.append({
                    "artifact": kname,
                    "str_r1": ko_hash_str["r1"].get(kname), "str_r2": ko_hash_str["r2"].get(kname),
                    "raw_r1": ko_hash_raw["r1"].get(kname), "raw_r2": ko_hash_raw["r2"].get(kname),
                })
        print(f"[{'PASS' if repro_ok else 'FAIL'}] clean_r1_eq_r2 kos={len(ko_hash_str['r1'])} diffs={len(repro_diffs)}")

    gates_ok = all_built_ok and repro_ok
    gate_results: dict[str, bool] = {}

    def run_gate(name: str, cmd: list[str], log_file: Path) -> bool:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        log_file.write_text(p.stdout, encoding="utf-8")
        ok = p.returncode == 0
        gate_results[name] = ok
        print(f"[{'PASS' if ok else 'FAIL'}] {name} (rc={p.returncode})")
        if not ok:
            print("\n".join(p.stdout.splitlines()[-30:]), file=sys.stderr)
        return ok

    pool_summary: dict = {}
    if all_built_ok:
        gates_ok &= run_gate(
            "kcfi_ko_gate",
            [sys.executable, "-B", str(Path(args.kcfi_gate).expanduser().resolve()),
             "--dir", str(ko_dir),
             "--vmlinux", str(Path(args.vmlinux).expanduser().resolve()),
             "--json", str(out_dir / "k6-kcfi-gate.json")],
            log_dir / "l2_k6_kcfi_gate.log",
        )
        gates_ok &= run_gate(
            "abi_gate_k1_symvers",
            [sys.executable, "-B", str(Path(args.abi_gate).expanduser().resolve()),
             "--our-symvers", str(Path(args.our_symvers).expanduser().resolve()),
             "--extra-symvers", str(merged_extra_sv),
             "--modules", str(ko_dir),
             "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
             "--json", str(out_dir / "k6-abi-gate-k1.json"),
             "--out", str(out_dir / "k6-abi-gate-k1.md")],
            log_dir / "l2_k6_abi_gate_k1.log",
        )
        if args.pure_symvers and Path(args.pure_symvers).expanduser().is_file():
            gates_ok &= run_gate(
                "abi_gate_pure_symvers",
                [sys.executable, "-B", str(Path(args.abi_gate).expanduser().resolve()),
                 "--our-symvers", str(Path(args.pure_symvers).expanduser().resolve()),
                 "--extra-symvers", str(merged_extra_sv),
                 "--modules", str(ko_dir),
                 "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
                 "--json", str(out_dir / "k6-abi-gate-pure.json"),
                 "--out", str(out_dir / "k6-abi-gate-pure.md")],
                log_dir / "l2_k6_abi_gate_pure.log",
            )
        gates_ok &= run_gate(
            "k6_contracts_selftest",
            [sys.executable, "-B", str(repo / "scripts/check_k6_contracts.py"),
             "--repo-root", str(repo),
             "--tmp-dir", str(work_dir / "contract_tmp"),
             "--self-test"],
            log_dir / "l2_k6_contracts_selftest.log",
        )
        gates_ok &= run_gate(
            "k6_contracts_full",
            [sys.executable, "-B", str(repo / "scripts/check_k6_contracts.py"),
             "--repo-root", str(repo),
             "--ko-dir", str(ko_dir),
             "--local-symvers", str(local_k6_sv),
             "--our-symvers", str(Path(args.our_symvers).expanduser().resolve()),
             "--llvm-bin", str(clang_bin),
             "--json", str(out_dir / "k6-contracts-report.json")],
            log_dir / "l2_k6_contracts_full.log",
        )
        a64_abi_bin = work_dir / "l2_abi_k6_aarch64"
        gates_ok &= run_gate(
            "abi_static_asserts_aarch64_hosted",
            ["/usr/bin/aarch64-linux-gnu-gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
             f"-I{repo / 'include'}", str(repo / "tests/abi/test_abi_static_asserts.c"),
             "-o", str(a64_abi_bin)],
            log_dir / "l2_k6_abi_static_aarch64.log",
        )
        if args.pool_dir:
            pool_summary = audit_stock_pool_consumers(
                local_k6_sv, vendor_sv,
                [Path(d).expanduser().resolve() for d in args.pool_dir],
                clang_bin, out_dir / "k6-stock-pool-audit.json",
            )
            print(
                f"[INFO] stock_pool_audit ext_unique={pool_summary['unique_stock_kos']} "
                f"k6_built={pool_summary['unique_k6_built_stock_kos']} "
                f"k6_closed={pool_summary['unique_k6_closed_scope_kos']} "
                f"total_unique={pool_summary['total_pool_unique_kos']} "
                f"raw_total={pool_summary['raw_total_ko_files']} "
                f"raw_ext={pool_summary['scanned_stock_ko_files']} "
                f"consumed={pool_summary['consumed_k6_symbols']} "
                f"exact={pool_summary['exact_crc_match']} "
                f"crc_delta={pool_summary['closed_struct_crc_delta']} "
                f"closed_missing={pool_summary['closed_source_missing_exports']} "
                f"export_collisions={pool_summary['export_collision_count']}"
            )
            if pool_summary["export_collision_count"] > 0:
                print(
                    f"[FAIL] stock_pool_export_collisions count={pool_summary['export_collision_count']}",
                    file=sys.stderr,
                )
                gate_results["stock_pool_export_collisions"] = False
                gates_ok = False
            else:
                gate_results["stock_pool_export_collisions"] = True

    summary = {
        "passed": gates_ok,
        "all_built_ok": all_built_ok,
        "repro_checked": args.repro,
        "repro_ok": repro_ok,
        "repro_diffs": repro_diffs,
        "ko_count": len(ko_hash_str["r1"]),
        "ko_sha256_stripped": ko_hash_str["r1"],
        "ko_sha256_unstripped": ko_hash_raw["r1"],
        "mock_crc_summary": {
            k: mock_crc_info[k] for k in ("total", "exact", "delta")
        } if mock_crc_info else {},
        "gates": gate_results,
        "stock_pool_audit_counts": {
            k: pool_summary[k] for k in (
                "raw_total_ko_files", "scanned_stock_ko_files", "unique_stock_kos",
                "unique_k6_built_stock_kos", "unique_k6_closed_scope_kos",
                "unique_k6_stock_kos", "total_pool_unique_kos",
                "consumed_k6_symbols", "exact_crc_match",
                "closed_struct_crc_delta", "closed_source_missing_exports",
                "export_collision_count",
            )
        } if pool_summary else {},
        "modules": r1_records,
    }
    (out_dir / "k6-build-summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"K6_BATCH_SUMMARY passed={gates_ok} kos={len(ko_hash_str['r1'])} repro={repro_ok}")
    return 0 if gates_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
