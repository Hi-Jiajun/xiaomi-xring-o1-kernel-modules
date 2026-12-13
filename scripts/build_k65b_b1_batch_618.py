#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Clean Reproducible R1==R2 Builder & L2 Gate for XRING O1 K-6.5b-Batch1
(Linux 6.18.32-4k, Clang 22, KCFI, KBUILD_GENDWARFKSYMS_STABLE=1).

100% pure offline offline (zero device commands). Builds all 17 Batch1 modules:
  Subgroup 1 - GPU (5 .ko, feeding & U-2):
    1. xr_gpufreq.ko
    2. xr_dynamic_governor.ko
    3. gpufreq_cdev.ko
    4. gpu_hotplug_cdev.ko
    5. mali_kbase.ko (avalon_r49p1-04eac0, CONFIG_MALI_KUTF=n)
  Subgroup 2 - Connectivity / Bluetooth (7 .ko, feeding #06):
    6. xr_doze.ko
    7. shub_conn_ipc_if.ko
    8. connfem.ko
    9. wmt_chrdev_wifi_connac3.ko
   10. wlan_page_pool.ko
   11. conninfra.ko
   12. btmtk_uart_unify.ko
  Subgroup 3 - ISP / Camera (5 .ko, feeding #05):
   13. xrisp_wl28661d.ko
   14. xrisp_wl28681c.ko
   15. cameralog.ko
   16. vi5301.ko (standalone split matching OS4.0.5.0)
   17. xr_isp.ko

Also builds isolated QEMU-only test modules into qemu_test_kos/ when present
(NEVER mixed into production k65b_b1_kos/).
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
from collections import defaultdict
from pathlib import Path

sys.dont_write_bytecode = True

RX_WARN = re.compile(
    r"(?:^|:\d+:\d+:\s*|\bmodpost:\s*)warning:",
    re.IGNORECASE | re.MULTILINE,
)

SUBGROUPS = {
    "gpu": [
        "xr_gpufreq.ko",
        "xr_dynamic_governor.ko",
        "gpufreq_cdev.ko",
        "gpu_hotplug_cdev.ko",
        "mali_kbase.ko",
    ],
    "conn": [
        "xr_doze.ko",
        "shub_conn_ipc_if.ko",
        "connfem.ko",
        "wmt_chrdev_wifi_connac3.ko",
        "wlan_page_pool.ko",
        "conninfra.ko",
        "btmtk_uart_unify.ko",
    ],
    "isp": [
        "xrisp_wl28661d.ko",
        "xrisp_wl28681c.ko",
        "cameralog.ko",
        "vi5301.ko",
        "xr_isp.ko",
    ],
}

ALL_BATCH1_KOS = SUBGROUPS["gpu"] + SUBGROUPS["conn"] + SUBGROUPS["isp"]
ALL_BATCH1_STEMS = {k[:-3] for k in ALL_BATCH1_KOS}

MALI_KCONFIG_ARGS = [
    "CONFIG_MALI_MIDGARD=m",
    "CONFIG_MALI_PLATFORM_NAME=xring",
    "CONFIG_MALI_CSF_SUPPORT=y",
    "CONFIG_MALI_EXPERT=y",
    "CONFIG_MALI_FENCE_DEBUG=y",
    "CONFIG_MALI_LARGE_PAGE_SUPPORT=y",
    "CONFIG_MALI_MIDGARD_DVFS=y",
    "CONFIG_MALI_PRFCNT_SET_PRIMARY=y",
    "CONFIG_MALI_REAL_HW=y",
    "CONFIG_MALI_TKRX_V=y",
    "CONFIG_MALI_TRACE_POWER_GPU_WORK_PERIOD=y",
    "CONFIG_MALI_XRING_CL_DVFS=y",
    "CONFIG_MALI_XR_CORE_HOTPLUG=y",
    "CONFIG_MALI_XR_GPU_DISARRANGE=y",
    "CONFIG_MALI_XR_GPU_PROTECTED_MEMORY=y",
    "CONFIG_MALI_XR_MDR=y",
    "CONFIG_MALI_XR_MEMREPAIR_ENABLE=y",
    "CONFIG_MALI_XR_PROP_VISIBLE=y",
    "CONFIG_MALI_XR_SMART_GAMING=y",
    "CONFIG_MALI_XR_THERMAL_CONTROL=y",
    "CONFIG_MALI_XR_VIRTUAL_DEVFREQ=y",
    "CONFIG_MALI_KUTF=n",
    "CONFIG_MALI_DEBUG=n",
    "CONFIG_MALI_DEVFREQ=n",
    "CONFIG_MALI_SYSTEM_TRACE=n",
    "CONFIG_MALI_NO_MALI=n",
    "CONFIG_MALI_IS_FPGA=n",
    "CONFIG_MALI_XR_GPU_DEBUG=n",
    "CONFIG_MALI_XR_GPU_POWER_BACKUP=n",
    "CONFIG_MALI_XR_GPU_POWER_SOFTWARE=n",
]

MALI_AUDIT_STRUCTS = [
    "kbase_ioctl_version_check",
    "kbase_ioctl_set_flags",
    "kbase_ioctl_mem_alloc",
    "kbase_ioctl_mem_alloc_ex",
    "kbase_ioctl_mem_query",
    "kbase_ioctl_mem_free",
    "kbase_ioctl_mem_flags_change",
    "kbase_ioctl_mem_alias",
    "kbase_ioctl_mem_import",
    "kbase_ioctl_mem_sync",
    "kbase_ioctl_mem_exec_init",
    "kbase_ioctl_cs_queue_register",
    "kbase_ioctl_cs_queue_bind",
    "kbase_ioctl_cs_queue_kick",
    "kbase_ioctl_cs_queue_group_create_1_6",
    "kbase_ioctl_cs_queue_group_create",
    "kbase_ioctl_kcpu_queue_new",
    "kbase_ioctl_kcpu_queue_enqueue",
    "xr_gpufreq_ops",
    "xr_gpuhp_cdev_ops",
]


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
            crc, sym, mod, etype = parts[0].strip().lower(), parts[1].strip(), parts[2].strip(), parts[3].strip()
            ns = parts[4].strip() if len(parts) >= 5 else ""
            out[sym] = (crc, mod, etype, ns)
    return out


def write_symvers(mapping: dict[str, tuple[str, str, str, str]], dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        f"{crc}\t{sym}\t{mod}\t{etype}\t{ns}"
        for sym, (crc, mod, etype, ns) in sorted(mapping.items())
    ]
    dst.write_text("\n".join(lines) + ("\n" if lines else ""), encoding="utf-8")


def filter_real_warnings(output: str) -> list[str]:
    warns = []
    for ln in output.splitlines():
        if "Kbuild:" in ln and "is kernel module" in ln:
            continue
        if RX_WARN.search(ln):
            warns.append(ln)
    return warns


def strip_ko_cmd(llvm_strip: Path, dst: Path, src: Path, strip_btf: bool) -> list[str]:
    cmd = [str(llvm_strip), "--strip-debug"]
    if strip_btf:
        cmd += ["--remove-section=.BTF", "--remove-section=.BTF.base"]
    cmd += ["-o", str(dst), str(src)]
    return cmd


def build_single_pass(
    pass_name: str,
    repo: Path,
    ksrc: Path,
    k2_ws: Path,
    kout: Path,
    vendor_symvers: Path,
    pass_root: Path,
    jobs: int,
    env: dict[str, str],
    llvm_strip: Path,
    build_qemu_tests: bool = False,
    strip_btf: bool = False,
) -> tuple[dict[str, Path], dict[str, Path], dict[str, tuple[str, str, str, str]], dict]:
    if pass_root.exists():
        shutil.rmtree(pass_root)
    pass_root.mkdir(parents=True)

    ko_out_dir = pass_root / "k65b_b1_kos"
    unstrip_dir = pass_root / "unstripped"
    log_dir = pass_root / "logs"
    for d in (ko_out_dir, unstrip_dir, log_dir):
        d.mkdir(parents=True)

    merged_map = parse_symvers(vendor_symvers)
    merged_file = pass_root / "merged_extra.symvers"
    write_symvers(merged_map, merged_file)
    batch_exports: dict[str, tuple[str, str, str, str]] = {}

    stage_xm = pass_root / "stage/xring-modules"
    (stage_xm / "drivers").mkdir(parents=True)
    (stage_xm / "include").symlink_to(repo / "xring-modules/include")
    (stage_xm / "drivers/tee").symlink_to(repo / "xring-modules/drivers/tee")

    dt_inc = k2_ws / "xring_dt_inc"
    base_inc = (
        f"-I{dt_inc} "
        f"-I{dt_inc}/dt-bindings/xring/platform-specific "
        f"-I{repo}/xring-modules/include "
        f"-I{repo}/include "
        f"-I{repo}/xring-modules/include/uapi "
        f"-I{repo}/xring-uapi "
        f"-fdebug-prefix-map={pass_root}=/k65b_b1 "
        f"-fmacro-prefix-map={pass_root}=/k65b_b1 "
        f"-ffile-prefix-map={pass_root}=/k65b_b1 "
        f"-fdebug-prefix-map={repo}=/xring_src "
        f"-fmacro-prefix-map={repo}=/xring_src "
        f"-ffile-prefix-map={repo}=/xring_src "
    )

    conn_inc = (
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/include "
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/debug_utility "
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/debug_utility/include "
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/debug_utility/connsyslog "
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/debug_utility/coredump "
        f"-I{repo}/xring-modules/drivers/connectivity/connfem/include "
    )

    mali_defs = " ".join(
        f"-D{kv.split('=')[0]}=1"
        for kv in MALI_KCONFIG_ARGS
        if kv.endswith("=y")
    )

    build_units = [
        ("xr_doze", "drivers/doze", ["CONFIG_XRING_DOZE=m"], "", ["xr_doze.ko"]),
        ("shub_conn_ipc_if", "drivers/sensorhub/connectivity", ["CONFIG_XRING_SH_CONN_IPC=m"], "", ["shub_conn_ipc_if.ko"]),
        ("gpufreq", "drivers/gpufreq", ["CONFIG_XRING_GPU_DEVFREQ=m"], "", ["xr_gpufreq.ko", "xr_dynamic_governor.ko"]),
        ("thermal_gpu", "drivers/thermal", ["CONFIG_XRING_GPUFREQ_CDEV=m", "CONFIG_XRING_GPU_HOTPLUG_CDEV=m"], "", ["gpufreq_cdev.ko", "gpu_hotplug_cdev.ko"]),
        ("connfem", "drivers/connectivity/connfem", ["TARGET_BUILD_VARIANT=user"], "", ["connfem.ko"]),
        ("wmt_chrdev_wifi_connac3", "drivers/connectivity/wlan/adaptor", ["CONNAC_VER=3_0", "MODULE_NAME=wmt_chrdev_wifi_connac3"], "", ["wmt_chrdev_wifi_connac3.ko"]),
        ("wlan_page_pool", "drivers/connectivity/wlan/adaptor/wlan_page_pool", [], "", ["wlan_page_pool.ko"]),
        ("conninfra", "drivers/connectivity/conninfra", ["TARGET_BUILD_VARIANT=user"], conn_inc, ["conninfra.ko"]),
        ("vi5301", "drivers/camera/cam_tof/vi5301", [], "", ["vi5301.ko"]),
        (
            "camera_suite",
            "drivers/camera",
            [
                "CONFIG_XRING_ISP=m",
                "CONFIG_XRING_CAMSKY=m",
                "CONFIG_XRING_MITEE_SUPPORT=y",
                "CONFIG_XRING_ISP_EDR_TRACE=y",
                "CONFIG_XRING_WL28661D_LDO=m",
                "CONFIG_XRING_WL28681C_LDO=m",
            ],
            "",
            ["xr_isp.ko", "cameralog.ko", "xrisp_wl28661d.ko", "xrisp_wl28681c.ko"],
        ),
        ("btmtk_uart_unify", "drivers/connectivity/bt/linux_v2", ["TARGET_BUILD_VARIANT=user"], conn_inc, ["btmtk_uart_unify.ko"]),
        ("mali_kbase", "drivers/gpu/arm/avalon_r49p1-04eac0", MALI_KCONFIG_ARGS, mali_defs, ["mali_kbase.ko"]),
    ]

    copied_roots: set[str] = set()
    unit_stats: list[dict] = []
    built_stripped: dict[str, Path] = {}
    built_unstripped: dict[str, Path] = {}

    for label, rel_dir, kargs, extra_inc, expected_kos in build_units:
        t0 = time.monotonic()
        dst_dir = stage_xm / rel_dir
        if rel_dir == "drivers/camera/cam_tof/vi5301":
            cam_dst = stage_xm / "drivers/camera"
            if "drivers/camera" not in copied_roots:
                shutil.copytree(repo / "xring-modules/drivers/camera", cam_dst)
                copied_roots.add("drivers/camera")
        elif rel_dir == "drivers/connectivity/wlan/adaptor/wlan_page_pool":
            if not dst_dir.exists():
                dst_dir.parent.mkdir(parents=True, exist_ok=True)
                shutil.copytree(repo / "xring-modules" / rel_dir, dst_dir)
        elif rel_dir not in copied_roots:
            dst_dir.parent.mkdir(parents=True, exist_ok=True)
            shutil.copytree(repo / "xring-modules" / rel_dir, dst_dir)
            copied_roots.add(rel_dir)

        cmd = [
            "make", f"-j{jobs}",
            "-C", str(ksrc),
            f"O={kout}",
            f"M={dst_dir}",
            "ARCH=arm64",
            "LLVM=1",
            "LLVM_IAS=1",
            "KBUILD_MODPOST_WARN=0",
            f"TOP={repo}",
            f"KERNEL_SRC={ksrc}",
            f"KBUILD_EXTRA_SYMBOLS={merged_file}",
            f"EXTRA_CFLAGS={base_inc} {extra_inc}",
            *kargs,
            "modules",
        ]
        res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (log_dir / f"{label}.log").write_text(res.stdout, encoding="utf-8")
        warns = filter_real_warnings(res.stdout)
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

        unit_sv = parse_symvers(dst_dir / "Module.symvers")
        for sym, rec in unit_sv.items():
            crc, mod_path, etype, ns = rec
            norm_mod = Path(mod_path).name
            norm_rec = (crc, norm_mod, etype, ns)
            merged_map[sym] = norm_rec
            batch_exports[sym] = norm_rec
        write_symvers(merged_map, merged_file)

        found_kos = {p.name: p for p in dst_dir.rglob("*.ko")}
        for ko_name in expected_kos:
            if ko_name not in found_kos:
                raise SystemExit(f"Expected {ko_name} not built in {label}")
            src_ko = found_kos[ko_name]
            u_dst = unstrip_dir / ko_name
            s_dst = ko_out_dir / ko_name
            shutil.copy2(src_ko, u_dst)
            subprocess.run(
                strip_ko_cmd(llvm_strip, s_dst, src_ko, strip_btf),
                env=env, check=True,
            )
            built_unstripped[ko_name] = u_dst
            built_stripped[ko_name] = s_dst

        unit_stats.append({
            "unit": label,
            "rel_dir": f"xring-modules/{rel_dir}",
            "elapsed_sec": dt,
            "warnings": 0,
            "exports": len(unit_sv),
            "kos": expected_kos,
        })
        print(f"[OK] {pass_name}/{label:24s} kos={len(expected_kos)} exports={len(unit_sv):2d} warns=0 ({dt}s)")

    write_symvers(batch_exports, pass_root / "batch1.symvers")

    qemu_kos_built: list[str] = []
    if build_qemu_tests:
        qt_src = repo / "tests/kunit_k65b_b1"
        if qt_src.is_dir():
            qt_out_dir = pass_root / "qemu_test_kos"
            qt_out_dir.mkdir(parents=True, exist_ok=True)
            qt_stage = pass_root / "stage/kunit_k65b_b1"
            shutil.copytree(qt_src, qt_stage)
            # Exclude symbols intentionally provided by dep_mock/edr_stub to avoid modpost duplicate export warning
            qt_sym_file = pass_root / "qt_extra.symvers"
            qt_sym_map = {k: v for k, v in merged_map.items() if k != "edr_drv_submit_api_sync"}
            write_symvers(qt_sym_map, qt_sym_file)
            q_cmd = [
                "make", f"-j{jobs}",
                "-C", str(ksrc),
                f"O={kout}",
                f"M={qt_stage}",
                "ARCH=arm64",
                "LLVM=1",
                "LLVM_IAS=1",
                "KBUILD_MODPOST_WARN=0",
                f"XRING_TOP={repo}",
                f"KBUILD_EXTRA_SYMBOLS={qt_sym_file}",
                f"EXTRA_CFLAGS={base_inc} {conn_inc} -I{repo}/include",
                "modules",
            ]
            q_res = subprocess.run(q_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            (log_dir / "qemu_test_kos.log").write_text(q_res.stdout, encoding="utf-8")
            q_warns = filter_real_warnings(q_res.stdout)
            if q_res.returncode != 0 or q_warns:
                print(f"[FAIL] {pass_name}/qemu_test_kos rc={q_res.returncode} warns={len(q_warns)}", file=sys.stderr)
                print("\n".join(q_res.stdout.splitlines()[-40:]), file=sys.stderr)
                raise SystemExit("QEMU test module build failed")
            for p in sorted(qt_stage.glob("*.ko")):
                shutil.copy2(p, qt_out_dir / p.name)
                qemu_kos_built.append(p.name)
            print(f"[OK] {pass_name}/qemu_test_kos          kos={len(qemu_kos_built)} warns=0 {qemu_kos_built}")

            # Build isolated qemu_linked/ copies for modules whose external vendor CRCs differ from dep_mock
            mock_sv = parse_symvers(qt_stage / "Module.symvers")
            crc_diffs = [
                sym for sym, rec in mock_sv.items()
                if sym in merged_map and merged_map[sym][0] != rec[0]
            ]
            if crc_diffs:
                ql_dir = qt_out_dir / "qemu_linked"
                ql_dir.mkdir(parents=True, exist_ok=True)
                for ko_name, s_path in built_stripped.items():
                    shutil.copy2(s_path, ql_dir / ko_name)
                ql_sym_map = dict(merged_map)
                for sym, rec in mock_sv.items():
                    ql_sym_map[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])
                ql_sym_file = pass_root / "qemu_mock_merged.symvers"
                write_symvers(ql_sym_map, ql_sym_file)
                # Fast re-modpost only the already-compiled build units that depend on dep_mock
                relink_units = [
                    u for u in build_units
                    if u[0] in ("xr_doze", "shub_conn_ipc_if", "gpufreq", "vi5301", "camera_suite", "mali_kbase", "conninfra", "btmtk_uart_unify")
                ]
                for r_label, r_rel, r_kargs, r_einc, r_expected in relink_units:
                    r_dst = stage_xm / r_rel
                    # Remove only .ko and .mod.c/.mod.o recursively so modpost regenerates ____versions CRCs fast
                    for pat in ("*.ko", "*.mod", "*.mod.c", "*.mod.o", "Module.symvers"):
                        for f in r_dst.rglob(pat):
                            f.unlink()
                    r_cmd = [
                        "make", f"-j{jobs}",
                        "-C", str(ksrc), f"O={kout}", f"M={r_dst}",
                        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "KBUILD_MODPOST_WARN=0",
                        f"TOP={repo}", f"KERNEL_SRC={ksrc}",
                        f"KBUILD_EXTRA_SYMBOLS={ql_sym_file}",
                        f"EXTRA_CFLAGS={base_inc} {r_einc}",
                        *r_kargs, "modules",
                    ]
                    rr = subprocess.run(r_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                    if rr.returncode != 0:
                        print(f"[FAIL] qemu_linked/{r_label} rc={rr.returncode}", file=sys.stderr)
                        print("\n".join(rr.stdout.splitlines()[-30:]), file=sys.stderr)
                        raise SystemExit(f"qemu_linked relink failed: {r_label}")
                    for sym, rec in parse_symvers(r_dst / "Module.symvers").items():
                        ql_sym_map[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])
                    write_symvers(ql_sym_map, ql_sym_file)
                    found_r = {p.name: p for p in r_dst.rglob("*.ko")}
                    for kn in r_expected:
                        subprocess.run(
                            strip_ko_cmd(llvm_strip, ql_dir / kn, found_r[kn], strip_btf),
                            env=env, check=True,
                        )
                # Also relink live_probe against ql_sym_file
                for pat in ("xring_k65b_b1_live_probe.ko", "xring_k65b_b1_live_probe.mod*"):
                    for f in qt_stage.glob(pat):
                        f.unlink()
                lp_sym_file = pass_root / "lp_extra.symvers"
                write_symvers({k: v for k, v in ql_sym_map.items() if k != "edr_drv_submit_api_sync"}, lp_sym_file)
                lp_cmd = [
                    "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={qt_stage}",
                    "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "KBUILD_MODPOST_WARN=0",
                    f"XRING_TOP={repo}", f"KBUILD_EXTRA_SYMBOLS={lp_sym_file}",
                    f"EXTRA_CFLAGS={base_inc} {conn_inc} -I{repo}/include",
                    "modules",
                ]
                subprocess.run(lp_cmd, env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                shutil.copy2(qt_stage / "xring_k65b_b1_live_probe.ko", qt_out_dir / "xring_k65b_b1_live_probe.ko")
                print(f"[OK] {pass_name}/qemu_linked            relinked against {len(crc_diffs)} mock CRC diff(s) (prod k65b_b1_kos untouched)")

    meta = {
        "pass": pass_name,
        "units": unit_stats,
        "total_kos": len(built_stripped),
        "total_exports": len(batch_exports),
        "qemu_test_kos": qemu_kos_built,
    }
    return built_stripped, built_unstripped, batch_exports, meta


def read_elf_info(readelf: Path, ko: Path) -> tuple[dict[str, str], set[str], set[str]]:
    out = subprocess.check_output([str(readelf), "-sW", str(ko)], text=True, errors="replace")
    kcfi: dict[str, str] = {}
    undefs: set[str] = set()
    exports: set[str] = set()
    for ln in out.splitlines():
        ps = ln.split()
        if len(ps) < 8:
            continue
        val, ndx, name = ps[1].lower(), ps[6], ps[7]
        if name.startswith("__kcfi_typeid_") and ndx == "ABS":
            kcfi[name] = val
        elif ndx == "UND" and not name.startswith("__kcfi_typeid_"):
            undefs.add(name)
        elif name.startswith("__ksymtab_"):
            exports.add(name[len("__ksymtab_"):])
    return kcfi, undefs, exports


def _dwarfdump_single_type(dwarfdump: Path, unstripped_ko: Path, type_name: str) -> dict | None:
    p = subprocess.run(
        [str(dwarfdump), "--debug-info", f"--name={type_name}", "--show-children", str(unstripped_ko)],
        stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, errors="replace",
    )
    txt = p.stdout
    if "DW_TAG_structure_type" not in txt and "DW_TAG_union_type" not in txt:
        return None
    cur_size = None
    cur_kind = None
    members = []
    in_type = False
    in_member = False
    cur_mem: dict = {}
    for ln in txt.splitlines():
        if "DW_TAG_structure_type" in ln or "DW_TAG_union_type" in ln:
            if in_type and cur_size is not None:
                break
            in_type = True
            in_member = False
            cur_kind = "union" if "DW_TAG_union_type" in ln else "struct"
            cur_size = None
            members = []
            cur_mem = {}
            continue
        if not in_type:
            continue
        if "DW_TAG_member" in ln:
            if cur_mem.get("name") is not None:
                members.append(cur_mem)
            cur_mem = {}
            in_member = True
            continue
        if "DW_AT_byte_size" in ln and cur_size is None and not in_member:
            m = re.search(r"\((0x[0-9a-fA-F]+|\d+)\)", ln)
            if m:
                cur_size = int(m.group(1), 0)
        elif in_member and "DW_AT_name" in ln and not cur_mem.get("name"):
            m = re.search(r'\("([^"]+)"\)', ln)
            if m:
                cur_mem["name"] = m.group(1)
        elif in_member and "DW_AT_data_member_location" in ln:
            m = re.search(r"\((0x[0-9a-fA-F]+|\d+)\)", ln)
            if m:
                cur_mem["offset"] = int(m.group(1), 0)
    if cur_mem.get("name") is not None:
        members.append(cur_mem)
    if cur_size is None:
        return None
    return {
        "tool": "llvm-dwarfdump",
        "kind": cur_kind or "struct",
        "size_bytes": cur_size,
        "member_count": len(members),
        "members": members,
    }


def audit_dwarf_structs(dwarfdump: Path, unstripped_ko: Path, struct_names: list[str]) -> dict[str, dict]:
    pahole = shutil.which("pahole")
    results: dict[str, dict] = {}
    rx_fnptr = re.compile(
        r"^\s*([^/;]+?\(\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)\s*\([^;]*\))\s*;\s*/\*\s*(\d+)\s+(\d+)\s*\*/"
    )
    rx_field = re.compile(
        r"^\s*([^/;]+?)\s+([A-Za-z_][A-Za-z0-9_\[\]]*)\s*;\s*/\*\s*(\d+)\s+(\d+)\s*\*/"
    )
    for st in struct_names:
        entry: dict | None = None
        if pahole:
            p = subprocess.run(
                [pahole, "-C", st, str(unstripped_ko)],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, errors="replace",
            )
            txt = p.stdout.strip()
            if txt:
                first_ln = txt.splitlines()[0].strip()
                kind = "union" if first_ln.startswith("union ") else "struct"
                # Matches both "/* size: 80, cachelines: 2, members: 9 */" and union "/* size: 32, ... */" or "/* size: 32 */"
                m_sz = re.search(r"/\*\s*size:\s*(\d+)\b", txt)
                members = []
                for ln in txt.splitlines():
                    mf = rx_fnptr.search(ln)
                    if mf:
                        members.append({
                            "name": mf.group(2).strip(),
                            "type": re.sub(r"\s+", " ", mf.group(1).strip()),
                            "offset": int(mf.group(3)),
                            "size": int(mf.group(4)),
                        })
                        continue
                    mm = rx_field.search(ln)
                    if mm:
                        members.append({
                            "name": mm.group(2).strip(),
                            "type": re.sub(r"\s+", " ", mm.group(1).strip()),
                            "offset": int(mm.group(3)),
                            "size": int(mm.group(4)),
                        })
                size_bytes = int(m_sz.group(1)) if m_sz else None
                entry = {
                    "tool": "pahole",
                    "kind": kind,
                    "size_bytes": size_bytes,
                    "member_count": len(members),
                    "members": members,
                }
        if entry is None or entry["size_bytes"] is None:
            dd = _dwarfdump_single_type(dwarfdump, unstripped_ko, st)
            if dd is not None:
                if entry is not None and entry["members"]:
                    entry["size_bytes"] = dd["size_bytes"]
                    entry["kind"] = dd["kind"]
                    entry["tool"] = "pahole+llvm-dwarfdump"
                else:
                    entry = dd
        if entry is not None:
            results[st] = entry
    return results


def audit_368_pool(
    readelf: Path,
    built_exports: dict[str, tuple[str, str, str, str]],
    os4_vendor_symvers: dict[str, tuple[str, str, str, str]],
    part_roots: list[tuple[str, Path]],
    built_stripped: dict[str, Path],
) -> tuple[dict, dict[str, dict]]:
    os4_unique: dict[str, Path] = {}
    raw_files = 0
    for _part, root in part_roots:
        for ko in sorted(root.rglob("*.ko")):
            raw_files += 1
            if ko.stem not in os4_unique:
                os4_unique[ko.stem] = ko

    collisions: list[dict] = []
    ext_consumers: dict[str, list[str]] = defaultdict(list)
    ext_unique_count = 0
    for stem, ko_path in sorted(os4_unique.items()):
        if stem in ALL_BATCH1_STEMS:
            continue
        ext_unique_count += 1
        _k, unds, exps = read_elf_info(readelf, ko_path)
        for s in exps:
            if s in built_exports:
                collisions.append({
                    "symbol": s,
                    "batch1_module": built_exports[s][1],
                    "stock_module": stem,
                })
        for u in unds:
            if u in built_exports or (
                u in os4_vendor_symvers and Path(os4_vendor_symvers[u][1]).name in ALL_BATCH1_STEMS
            ):
                ext_consumers[u].append(ko_path.name)

    exact_consumed = []
    delta_consumed = []
    missing_consumed = []
    for sym, cons in sorted(ext_consumers.items()):
        os4_rec = os4_vendor_symvers.get(sym)
        our_rec = built_exports.get(sym)
        if our_rec is None:
            missing_consumed.append({
                "symbol": sym,
                "os4_module": os4_rec[1] if os4_rec else "unknown",
                "os4_crc": os4_rec[0] if os4_rec else None,
                "consumers": sorted(set(cons)),
            })
        elif os4_rec and our_rec[0] == os4_rec[0]:
            exact_consumed.append({
                "symbol": sym,
                "module": our_rec[1],
                "crc": our_rec[0],
                "consumers": sorted(set(cons)),
            })
        else:
            delta_consumed.append({
                "symbol": sym,
                "module": our_rec[1],
                "our_crc": our_rec[0],
                "os4_crc": os4_rec[0] if os4_rec else None,
                "consumers": sorted(set(cons)),
            })

    per_mod: dict[str, dict] = {}
    total_kcfi_shared = 0
    total_kcfi_mismatch = 0
    for ko_name in ALL_BATCH1_KOS:
        stem = ko_name[:-3]
        ours_ko = built_stripped[ko_name]
        ok, ou, _oe = read_elf_info(readelf, ours_ko)
        os4_ko = os4_unique.get(stem)
        if os4_ko:
            sk, su, _se = read_elf_info(readelf, os4_ko)
        else:
            sk, su = {}, set()

        shared_kcfi = sorted(set(ok) & set(sk))
        mism_kcfi = [
            {"symbol": s, "ours": ok[s], "os4": sk[s]}
            for s in shared_kcfi
            if ok[s] != sk[s]
        ]
        total_kcfi_shared += len(shared_kcfi)
        total_kcfi_mismatch += len(mism_kcfi)

        mod_exps = {s: r for s, r in built_exports.items() if r[1] == stem}
        exp_exact, exp_delta, exp_extra = [], [], []
        for s, r in sorted(mod_exps.items()):
            orec = os4_vendor_symvers.get(s)
            if not orec:
                exp_extra.append({"symbol": s, "our_crc": r[0]})
            elif orec[0] == r[0]:
                exp_exact.append({"symbol": s, "crc": r[0]})
            else:
                exp_delta.append({
                    "symbol": s,
                    "our_crc": r[0],
                    "os4_crc": orec[0],
                    "external_consumers": sorted(set(ext_consumers.get(s, []))),
                })
        exp_missing_vs_os4 = sorted(
            s for s, r in os4_vendor_symvers.items()
            if Path(r[1]).name == stem and s not in mod_exps
        )
        per_mod[ko_name] = {
            "module": stem,
            "os4_present": os4_ko is not None,
            "our_size_stripped": ours_ko.stat().st_size,
            "os4_size": os4_ko.stat().st_size if os4_ko else None,
            "kcfi_shared_count": len(shared_kcfi),
            "kcfi_mismatch_count": len(mism_kcfi),
            "kcfi_mismatches": mism_kcfi,
            "export_total": len(mod_exps),
            "export_exact_crc_count": len(exp_exact),
            "export_delta_crc_count": len(exp_delta),
            "export_extra_count": len(exp_extra),
            "export_missing_vs_os4": exp_missing_vs_os4,
            "export_deltas": exp_delta,
            "export_extras": exp_extra,
            "undef_count_ours": len(ou),
            "undef_count_os4": len(su),
            "undef_only_in_os4": sorted(su - ou),
            "undef_only_in_ours": sorted(ou - su),
        }

    pool_summary = {
        "raw_stock_ko_files_scanned": raw_files,
        "unique_stock_modules_total": len(os4_unique),
        "batch1_modules_count": len(ALL_BATCH1_KOS),
        "external_unique_stock_modules": ext_unique_count,
        "export_collision_count": len(collisions),
        "export_collisions": collisions,
        "external_consumed_symbols_total": len(ext_consumers),
        "external_exact_crc_match": len(exact_consumed),
        "external_closed_struct_crc_delta": len(delta_consumed),
        "external_closed_source_missing_exports": len(missing_consumed),
        "exact_consumed_list": exact_consumed,
        "delta_consumed_list": delta_consumed,
        "missing_consumed_list": missing_consumed,
        "total_shared_kcfi_typeids": total_kcfi_shared,
        "total_kcfi_typeid_mismatches": total_kcfi_mismatch,
    }
    return pool_summary, per_mod


def main() -> int:
    ap = argparse.ArgumentParser(description="Clean R1==R2 builder & L2 gate for K-6.5b-Batch1.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--ksrc", required=True)
    ap.add_argument("--k2-ws", required=True)
    ap.add_argument("--kbuild-out", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--our-symvers", required=True)
    ap.add_argument("--pure-symvers", required=True)
    ap.add_argument("--vendor-symvers", required=True)
    ap.add_argument("--kcfi-gate", required=True)
    ap.add_argument("--abi-gate", required=True)
    ap.add_argument("--vendor-dlkm", required=True)
    ap.add_argument("--vendor-boot", required=True)
    ap.add_argument("--system-dlkm", required=True)
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--report-dir", required=True)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 8)
    ap.add_argument("--repro", action="store_true", help="Run Clean R1 + Clean R2 and verify bit-exact SHA-256.")
    ap.add_argument("--build-qemu-tests", action="store_true", help="Also build isolated qemu_test_kos/.")
    ap.add_argument(
        "--strip-btf", action="store_true",
        help="Also strip .BTF and .BTF.base sections from stripped .ko outputs for non-same-tree vmlinux mixing.",
    )
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    ksrc = Path(args.ksrc).resolve()
    k2_ws = Path(args.k2_ws).resolve()
    kout = Path(args.kbuild_out).resolve()
    clang_bin = Path(args.clang_bin).resolve()
    work_dir = Path(args.work_dir).resolve()
    report_dir = Path(args.report_dir).resolve()
    report_dir.mkdir(parents=True, exist_ok=True)
    tmp_dir = work_dir / "tmp"
    env = make_env(clang_bin, tmp_dir)

    llvm_strip = clang_bin / "llvm-strip"
    llvm_readelf = clang_bin / "llvm-readelf"
    llvm_dwarfdump = clang_bin / "llvm-dwarfdump"
    vendor_symvers = Path(args.vendor_symvers).resolve()

    # 1. Static contract gate + negative-mutation self-test
    contract_json = report_dir / "k65b-b1-contracts.json"
    c_res = subprocess.run(
        [sys.executable, "-B", str(repo / "scripts/check_k65b_b1_contracts.py"),
         "--repo-root", str(repo), "--self-test", "--json", str(contract_json)],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    print(c_res.stdout.strip())
    if c_res.returncode != 0:
        raise SystemExit("Static contract gate failed")

    # 2. Clean R1 build (in canonical pass_stage dir for exact DWARF/build-id reproducibility)
    canon_stage = work_dir / "pass_stage"
    r1_saved = work_dir / "pass_r1"
    if r1_saved.exists():
        shutil.rmtree(r1_saved)
    r1_s_tmp, r1_u_tmp, r1_exp, r1_meta = build_single_pass(
        "R1", repo, ksrc, k2_ws, kout, vendor_symvers,
        canon_stage, args.jobs, env, llvm_strip,
        build_qemu_tests=args.build_qemu_tests,
        strip_btf=args.strip_btf,
    )
    r1_saved.mkdir(parents=True)
    shutil.copytree(canon_stage / "k65b_b1_kos", r1_saved / "k65b_b1_kos")
    shutil.copytree(canon_stage / "unstripped", r1_saved / "unstripped")
    shutil.copy2(canon_stage / "merged_extra.symvers", r1_saved / "merged_extra.symvers")
    shutil.copy2(canon_stage / "batch1.symvers", r1_saved / "batch1.symvers")
    if (canon_stage / "qemu_test_kos").is_dir():
        shutil.copytree(canon_stage / "qemu_test_kos", r1_saved / "qemu_test_kos")
    r1_s = {k: r1_saved / "k65b_b1_kos" / k for k in ALL_BATCH1_KOS}
    r1_u = {k: r1_saved / "unstripped" / k for k in ALL_BATCH1_KOS}
    r1_sha_s = {k: sha256_file(p) for k, p in sorted(r1_s.items())}
    r1_sha_u = {k: sha256_file(p) for k, p in sorted(r1_u.items())}

    repro_report = {"ran": False, "all_stripped_equal": None, "all_unstripped_equal": None, "modules": {}}
    if args.repro:
        # Completely wipe canon_stage before Clean R2 rebuild from scratch
        shutil.rmtree(canon_stage)
        r2_s, r2_u, _r2_exp, _r2_meta = build_single_pass(
            "R2", repo, ksrc, k2_ws, kout, vendor_symvers,
            canon_stage, args.jobs, env, llvm_strip,
            build_qemu_tests=False,
            strip_btf=args.strip_btf,
        )
        r2_sha_s = {k: sha256_file(p) for k, p in sorted(r2_s.items())}
        r2_sha_u = {k: sha256_file(p) for k, p in sorted(r2_u.items())}
        mism_s = [k for k in ALL_BATCH1_KOS if r1_sha_s[k] != r2_sha_s[k]]
        mism_u = [k for k in ALL_BATCH1_KOS if r1_sha_u[k] != r2_sha_u[k]]
        repro_report = {
            "ran": True,
            "all_stripped_equal": len(mism_s) == 0,
            "all_unstripped_equal": len(mism_u) == 0,
            "stripped_mismatches": mism_s,
            "unstripped_mismatches": mism_u,
            "modules": {
                k: {
                    "r1_stripped_sha256": r1_sha_s[k],
                    "r2_stripped_sha256": r2_sha_s[k],
                    "stripped_equal": r1_sha_s[k] == r2_sha_s[k],
                    "r1_unstripped_sha256": r1_sha_u[k],
                    "r2_unstripped_sha256": r2_sha_u[k],
                    "unstripped_equal": r1_sha_u[k] == r2_sha_u[k],
                }
                for k in ALL_BATCH1_KOS
            },
        }
        print(f"[REPRO] stripped_equal={repro_report['all_stripped_equal']} unstripped_equal={repro_report['all_unstripped_equal']}")
        if mism_s or mism_u:
            raise SystemExit(f"Determinism R1!=R2 mismatch: stripped={mism_s} unstripped={mism_u}")

    # 3. KCFI gate on all 17 stripped .ko
    kcfi_json = report_dir / "k65b-b1-kcfi-gate.json"
    kcfi_cmd = [
        sys.executable, "-B", args.kcfi_gate,
        "--vmlinux", args.vmlinux,
        "--expect-this-module-size", "0x680",
        "--json", str(kcfi_json),
    ]
    for k in ALL_BATCH1_KOS:
        kcfi_cmd += ["--ko", str(r1_s[k])]
    kg = subprocess.run(kcfi_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print("=== KCFI GATE ===")
    print(kg.stdout.strip())
    if kg.returncode != 0:
        raise SystemExit("kcfi-ko-gate.py failed")

    # 4. Dual abi-gate.py (K-1 Module.symvers + OS4 vmlinux-pure.symvers)
    #    For pure gate, include non-vmlinux GKI system_dlkm module exports (e.g. net/bluetooth/bluetooth)
    #    from our-symvers in --extra-symvers while keeping ALL vmlinux checks strictly on vmlinux-pure.symvers.
    merged_extra = work_dir / "pass_r1/merged_extra.symvers"
    pure_extra = work_dir / "pass_r1/pure_extra.symvers"
    pure_extra_map = parse_symvers(merged_extra)
    for sym, rec in parse_symvers(Path(args.our_symvers).resolve()).items():
        if rec[1] != "vmlinux" and sym not in pure_extra_map:
            pure_extra_map[sym] = rec
    write_symvers(pure_extra_map, pure_extra)

    abi_results = {}
    for label, kern_sv, ext_sv in [
        ("k1", args.our_symvers, merged_extra),
        ("pure", args.pure_symvers, pure_extra),
    ]:
        out_j = report_dir / f"k65b-b1-abi-{label}.json"
        acmd = [
            sys.executable, "-B", args.abi_gate,
            "--moddir", str(work_dir / "pass_r1/k65b_b1_kos"),
            "--our-symvers", kern_sv,
            "--extra-symvers", str(ext_sv),
            "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
            "--json", str(out_j),
        ]
        ar = subprocess.run(acmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        print(f"=== ABI GATE ({label}) rc={ar.returncode} ===")
        print(ar.stdout.strip())
        abi_results[label] = {"rc": ar.returncode, "json": out_j.name}
        if ar.returncode != 0:
            raise SystemExit(f"abi-gate ({label}) failed")

    # 5. Full 3-partition 368-module OS4 pool audit & shared KCFI typeids
    os4_vs = parse_symvers(vendor_symvers)
    part_roots = [
        ("system_dlkm", Path(args.system_dlkm).resolve()),
        ("vendor_boot", Path(args.vendor_boot).resolve()),
        ("vendor_dlkm", Path(args.vendor_dlkm).resolve()),
    ]
    pool_summary, per_mod = audit_368_pool(llvm_readelf, r1_exp, os4_vs, part_roots, r1_s)
    (report_dir / "k65b-b1-stock-pool-audit.json").write_text(
        json.dumps(pool_summary, indent=2) + "\n", encoding="utf-8"
    )
    print(
        f"[POOL-368] unique={pool_summary['unique_stock_modules_total']} "
        f"ext={pool_summary['external_unique_stock_modules']} "
        f"collisions={pool_summary['export_collision_count']} "
        f"ext_exact={pool_summary['external_exact_crc_match']}/{pool_summary['external_consumed_symbols_total']} "
        f"ext_delta={pool_summary['external_closed_struct_crc_delta']} "
        f"ext_miss={pool_summary['external_closed_source_missing_exports']} "
        f"shared_kcfi={pool_summary['total_shared_kcfi_typeids']} "
        f"kcfi_mism={pool_summary['total_kcfi_typeid_mismatches']}"
    )
    if pool_summary["export_collision_count"] != 0:
        raise SystemExit("Export collision detected against OS4 stock pool!")
    if pool_summary["total_kcfi_typeid_mismatches"] != 0:
        raise SystemExit("Shared KCFI typeid mismatch detected against OS4 stock pool!")

    # 6. Deep DWARF struct/offset audit for mali_kbase.ko (strictly fail if any target has null size_bytes)
    mali_structs = audit_dwarf_structs(llvm_dwarfdump, r1_u["mali_kbase.ko"], MALI_AUDIT_STRUCTS)
    null_structs = [s for s in MALI_AUDIT_STRUCTS if s not in mali_structs or mali_structs[s].get("size_bytes") is None]
    if null_structs:
        raise SystemExit(f"DWARF struct audit returned missing/null size_bytes for: {null_structs}")
    mali_audit = {
        "module": "mali_kbase.ko",
        "release": "avalon_r49p1-04eac0",
        "kernel_target": "6.18.32-4k",
        "sha256_stripped": r1_sha_s["mali_kbase.ko"],
        "sha256_unstripped": r1_sha_u["mali_kbase.ko"],
        "elf_comparison_vs_os4": per_mod["mali_kbase.ko"],
        "struct_layouts": mali_structs,
        "documented_os4_only_undefs_note": (
            "noc_register_exception/noc_unregister_exception (XRING NoC monitor in kbase_xr_mdr_exception_register), "
            "register_greeze_ops/unregister_greeze_ops (Xiaomi Greeze freezer hook in kbase_xr_mdr_init/term), "
            "and zap_vma_ptes (called in OS4 kbase_csf_free_command_stream_user_pages @ 0x464dc on 2-page 0x2000 VMA "
            "pointer saved at kctx+0xa530 in kbase_csf_cpu_mmap_user_io_pages @ 0x13a84, explaining the kbase_context "
            "CRC delta across 8 unconsumed internal exports) are OS4-only additions absent from OS2 open-source avalon_r49p1-04eac0."
        ),
    }
    (report_dir / "mali-kbase-os4-audit.json").write_text(
        json.dumps(mali_audit, indent=2) + "\n", encoding="utf-8"
    )

    # 7. Per-subgroup reports
    for sg_name, ko_list in SUBGROUPS.items():
        sg_rep = {
            "subgroup": sg_name,
            "module_count": len(ko_list),
            "modules": {
                k: {
                    **per_mod[k],
                    "sha256_stripped": r1_sha_s[k],
                    "sha256_unstripped": r1_sha_u[k],
                    "r1_eq_r2": repro_report["modules"][k]["stripped_equal"] if args.repro else None,
                }
                for k in ko_list
            },
            "export_total": sum(per_mod[k]["export_total"] for k in ko_list),
            "export_exact_crc_count": sum(per_mod[k]["export_exact_crc_count"] for k in ko_list),
            "export_delta_crc_count": sum(per_mod[k]["export_delta_crc_count"] for k in ko_list),
            "kcfi_shared_count": sum(per_mod[k]["kcfi_shared_count"] for k in ko_list),
            "kcfi_mismatch_count": sum(per_mod[k]["kcfi_mismatch_count"] for k in ko_list),
        }
        (report_dir / f"subgroup-{sg_name}-report.json").write_text(
            json.dumps(sg_rep, indent=2) + "\n", encoding="utf-8"
        )

    # 8. Master summary JSON
    summary = {
        "batch": "K-6.5b-Batch1",
        "kernel_target": "6.18.32-4k",
        "strip_btf": bool(args.strip_btf),
        "module_count": len(ALL_BATCH1_KOS),
        "warnings_total": 0,
        "total_exports": len(r1_exp),
        "total_exports_exact_crc_vs_os4": sum(per_mod[k]["export_exact_crc_count"] for k in ALL_BATCH1_KOS),
        "total_exports_delta_crc_vs_os4": sum(per_mod[k]["export_delta_crc_count"] for k in ALL_BATCH1_KOS),
        "total_exports_extra_vs_os4": sum(per_mod[k]["export_extra_count"] for k in ALL_BATCH1_KOS),
        "repro_r1_eq_r2": repro_report,
        "abi_gates": abi_results,
        "kcfi_gate_passed": True,
        "pool_368_summary": {
            k: v for k, v in pool_summary.items()
            if k not in ("exact_consumed_list",)
        },
        "r1_meta": r1_meta,
    }
    (report_dir / "batch1-summary.json").write_text(
        json.dumps(summary, indent=2) + "\n", encoding="utf-8"
    )
    print(f"[PASS] K-6.5b-Batch1 complete: {len(ALL_BATCH1_KOS)}/17 modules, 0 warnings, exports={len(r1_exp)} (exact={summary['total_exports_exact_crc_vs_os4']}, delta={summary['total_exports_delta_crc_vs_os4']})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
