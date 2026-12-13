#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Clean Reproducible R1==R2 Builder & L2 Gate for XRING O1 K-6.5b-Batch2
(Linux 6.18.32-4k, Clang 22, KCFI, KBUILD_GENDWARFKSYMS_STABLE=1).

100% pure offline offline (zero device commands). Builds all 41 Batch2 modules:
  Subgroup 1 - Modem / PCIe (5 .ko, feeding #07):
    pcie_xring.ko, gpio_sap_ctrl.ko, wwan_gpio_pwrctl.ko,
    mtk_pcie_wwan.ko, timesync_eap.ko
  Subgroup 2 - Peripheral / GPS / Touch / FP / SensorHub / NFC / UWB / IR (11 .ko, feeding #06/#07/#08/#09):
    gps_scp.ko (paired with Batch1 shub_conn_ipc_if.ko), mi_fp.ko,
    xiaomi_touch_dijun.ko, shub_ipc_drv.ko, shub_dfx.ko, shub_boot.ko,
    shub_direct_channel.ko, nfc_i2c.ko, nfc_ese.ko, uwb-sr200.ko, ir_spi.ko
  Subgroup 3 - SoC / Clock / PMIC / Regulator / DDR / DVFS / Thermal (25 .ko, feeding ):
    atf_shmem.ko, efuse.ko, xr_nv.ko, xr_hwspinlock.ko, xr_ipc.ko,
    xr-spmi-controller.ko, xr-pmic-spmi.ko, xr_pmic.ko, xr_ip_reset.ko,
    perf-actuator.ko, flowctrl.ko, flowctrl_vote.ko, dse.ko,
    xr_regulator.ko, xr-clk.ko, media-dvfs.ko, peri-dvfs.ko,
    xr_ddr.ko, l3_devfreq.ko, xring_avs.ko, xr_cpufreq.ko,
    cpu_stats.ko, dvfs-gov.ko, npu_freq_qos.ko, xring_thermal.ko

Also supports optional --strip-btf (--remove-section=.BTF --remove-section=.BTF.base)
and --btf-compare (generating btf-strip-report.json with size deltas & KCFI/ABI parity),
standalone + combined Batch1+Batch2 368-module pool audits, and isolated QEMU test
modules under qemu_test_kos/ (NEVER mixed into production k65b_b2_kos/).
"""
from __future__ import annotations

import argparse
import hashlib
import struct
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
    "modem": [
        "pcie_xring.ko",
        "gpio_sap_ctrl.ko",
        "wwan_gpio_pwrctl.ko",
        "mtk_pcie_wwan.ko",
        "timesync_eap.ko",
    ],
    "periph": [
        "gps_scp.ko",
        "mi_fp.ko",
        "xiaomi_touch_dijun.ko",
        "shub_ipc_drv.ko",
        "shub_dfx.ko",
        "shub_boot.ko",
        "shub_direct_channel.ko",
        "nfc_i2c.ko",
        "nfc_ese.ko",
        "uwb-sr200.ko",
        "ir_spi.ko",
    ],
    "soc": [
        "atf_shmem.ko",
        "efuse.ko",
        "xr_nv.ko",
        "xr_hwspinlock.ko",
        "xr_ipc.ko",
        "xr-spmi-controller.ko",
        "xr-pmic-spmi.ko",
        "xr_pmic.ko",
        "xr_ip_reset.ko",
        "perf-actuator.ko",
        "flowctrl.ko",
        "flowctrl_vote.ko",
        "dse.ko",
        "xr_regulator.ko",
        "xr-clk.ko",
        "media-dvfs.ko",
        "peri-dvfs.ko",
        "xr_ddr.ko",
        "l3_devfreq.ko",
        "xring_avs.ko",
        "xr_cpufreq.ko",
        "cpu_stats.ko",
        "dvfs-gov.ko",
        "npu_freq_qos.ko",
        "xring_thermal.ko",
    ],
}

ALL_BATCH2_KOS = SUBGROUPS["modem"] + SUBGROUPS["periph"] + SUBGROUPS["soc"]
ALL_BATCH2_STEMS = {k[:-3] for k in ALL_BATCH2_KOS}

ALL_BATCH1_KOS = [
    "xr_gpufreq.ko", "xr_dynamic_governor.ko", "gpufreq_cdev.ko",
    "gpu_hotplug_cdev.ko", "mali_kbase.ko",
    "xr_doze.ko", "shub_conn_ipc_if.ko", "connfem.ko",
    "wmt_chrdev_wifi_connac3.ko", "wlan_page_pool.ko",
    "conninfra.ko", "btmtk_uart_unify.ko",
    "xrisp_wl28661d.ko", "xrisp_wl28681c.ko", "cameralog.ko",
    "vi5301.ko", "xr_isp.ko",
]
ALL_BATCH1_STEMS = {k[:-3] for k in ALL_BATCH1_KOS}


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
            crc = parts[0].strip().lower()
            sym = parts[1].strip()
            mod = parts[2].strip()
            etype = parts[3].strip()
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


def has_btf_sections(readelf: Path, ko: Path) -> list[str]:
    out = subprocess.check_output([str(readelf), "-SW", str(ko)], text=True, errors="replace")
    found = []
    for sec in (".BTF", ".BTF.base"):
        if re.search(rf"\s{re.escape(sec)}\s", out):
            found.append(sec)
    return found


def make_build_units(repo: Path) -> list[tuple[str, str, list[str], str, list[str]]]:
    """Topological build order across SG3 (SoC base) -> SG2 (Periph) -> SG1 (Modem/PCIe)."""
    return [
        # --- SG3: SoC / Clock / PMIC / Regulator / DDR / DVFS / Thermal (25 .ko) ---
        ("atf_shmem", "xring-modules/drivers/atf_shmem", ["CONFIG_XRING_ATF_SHMEM=m"], "", ["atf_shmem.ko"]),
        ("efuse", "xring-modules/drivers/efuse", ["CONFIG_XRING_EFUSE=m"], "", ["efuse.ko"]),
        ("xr_nv", "xring-modules/drivers/nv", ["CONFIG_XRING_NV=m"], "", ["xr_nv.ko"]),
        ("xr_hwspinlock", "xring-modules/drivers/hwspinlock", ["CONFIG_XRING_HWLOCK=m"], "", ["xr_hwspinlock.ko"]),
        ("xr_ipc", "xring-modules/drivers/ipc",
         ["CONFIG_XRING_IPC=y", "CONFIG_XRING_IPC_PROT=y"],
         "-DCONFIG_XRING_IPC=1 -DCONFIG_XRING_IPC_PROT=1",
         ["xr_ipc.ko"]),
        ("xr_spmi", "xring-modules/drivers/spmi", ["CONFIG_XRING_SPMI=m"], "", ["xr-spmi-controller.ko"]),
        ("xr_pmic", "xring-modules/drivers/pmic",
         ["CONFIG_XRING_PMIC_SPMI=m", "CONFIG_XRING_PMIC=m",
          "CONFIG_XRING_PMIC_RTC=y", "CONFIG_XRING_PMIC_ADC=y",
          "CONFIG_XRING_PMIC_RGB_LED=y", "CONFIG_XRING_PMIC_KEY=y",
          "CONFIG_XRING_PMIC_MNTN=y"],
         "-DCONFIG_XRING_PMIC_RTC=1 -DCONFIG_XRING_PMIC_ADC=1 "
         "-DCONFIG_XRING_PMIC_RGB_LED=1 -DCONFIG_XRING_PMIC_KEY=1 "
         "-DCONFIG_XRING_PMIC_MNTN=1",
         ["xr-pmic-spmi.ko", "xr_pmic.ko"]),
        ("xr_ip_reset", "xring-modules/drivers/reset", ["CONFIG_XRING_RESET_O1=m"], "", ["xr_ip_reset.ko"]),
        ("perf_actuator", "xring-modules/drivers/perf/perf_actuator", ["CONFIG_XRING_PERF_ACTUATOR=m"], "", ["perf-actuator.ko"]),
        ("flowctrl", "xring-modules/drivers/perf/flowctrl", ["CONFIG_XRING_SYS_FLOWCTRL=m"], "", ["flowctrl.ko"]),
        ("flowctrl_vote", "xring-modules/drivers/perf/flowctrl_vote", ["CONFIG_XRING_SYS_FLOWCTRL_VOTE=m"], "", ["flowctrl_vote.ko"]),
        ("dse", "xring-modules/drivers/dse", ["CONFIG_XRING_DSE=m"], "", ["dse.ko"]),
        ("xr_regulator", "xring-modules/drivers/regulator",
         ["CONFIG_XRING_REGULATOR=m", "CONFIG_XRING_IP_REGULATOR=y",
          "CONFIG_XRING_BOB_REGULATOR=y", "CONFIG_XRING_PMIC_REGULATOR=y"],
         "-DCONFIG_XRING_IP_REGULATOR=1 -DCONFIG_XRING_BOB_REGULATOR=1 -DCONFIG_XRING_PMIC_REGULATOR=1",
         ["xr_regulator.ko"]),
        ("xr_clk", "xring-modules/drivers/clk",
         ["CONFIG_XRING_CLK=m", "CONFIG_XRING_CLK_COMMON=y", "CONFIG_XRING_CLK_O1=y",
          "CONFIG_XRING_CLK_PM_MONITOR=y",
          "CONFIG_XRING_CLK_MEDIADVFS=m", "CONFIG_XRING_CLK_PERIDVFS=m"],
         "-DCONFIG_XRING_CLK_COMMON=1 -DCONFIG_XRING_CLK_O1=1 -DCONFIG_XRING_CLK_FAST_DFS=1 "
         "-DCONFIG_XRING_CLK_PM_MONITOR=1 -DCONFIG_XRING_CLK_MEDIADVFS_MODULE=1 "
         "-DCONFIG_XRING_CLK_PERIDVFS_MODULE=1",
         ["xr-clk.ko", "media-dvfs.ko", "peri-dvfs.ko"]),
        ("xr_ddr", "xring-modules/drivers/ddr",
         ["CONFIG_XRING_DDR=m", "CONFIG_XRING_DDR_DEVFREQ=y", "CONFIG_XRING_DDR_VOTE_DEV=y",
          "CONFIG_XRING_DDR_FLUX=y", "CONFIG_XRING_DDR_INFO=y"],
         "-DCONFIG_XRING_DDR_DEVFREQ=1 -DCONFIG_XRING_DDR_VOTE_DEV=1 "
         "-DCONFIG_XRING_DDR_FLUX=1 -DCONFIG_XRING_DDR_INFO=1",
         ["xr_ddr.ko"]),
        ("l3_devfreq", "xring-modules/drivers/l3/l3_devfreq", ["CONFIG_XRING_L3_DEVFREQ=m"], "", ["l3_devfreq.ko"]),
        ("xring_avs", "xring-modules/drivers/cpu_sched/avs", ["CONFIG_XRING_AVS=m"], "", ["xring_avs.ko"]),
        ("xr_cpufreq", "xring-modules/drivers/cpufreq",
         ["CONFIG_XRING_CPUFREQ_DRV=m", "CONFIG_XRING_CPUTIME_STATS=m"],
         "",
         ["xr_cpufreq.ko", "cpu_stats.ko"]),
        ("dvfs_gov", "xring-modules/drivers/cpu_sched/dvfs_gov", ["CONFIG_XRING_DVFS_GOV=m"], "", ["dvfs-gov.ko"]),
        ("npu_freq_qos", "xring-modules/drivers/npufreq", ["CONFIG_XRING_NPUFRQ_QOS=m"], "", ["npu_freq_qos.ko"]),
        ("xring_thermal", "xring-modules/drivers/thermal",
         ["CONFIG_XRING_THERMAL=m", "CONFIG_XRING_SOC_THERMAL=y", "CONFIG_XRING_BOARD_THERMAL=y",
          "CONFIG_XRING_VIRTUAL_THERMAL=y", "CONFIG_XRING_CPUFREQ_CDEV=y", "CONFIG_XRING_CPU_PAUSE_CDEV=y",
          "CONFIG_XRING_CPU_HOTPLUG_CDEV=y", "CONFIG_XRING_TASK_PP=y"],
         "-DCONFIG_XRING_SOC_THERMAL=1 -DCONFIG_XRING_BOARD_THERMAL=1 -DCONFIG_XRING_VIRTUAL_THERMAL=1 "
         "-DCONFIG_XRING_CPUFREQ_CDEV=1 -DCONFIG_XRING_CPU_PAUSE_CDEV=1 "
         "-DCONFIG_XRING_CPU_HOTPLUG_CDEV=1 -DCONFIG_XRING_TASK_PP=1",
         ["xring_thermal.ko"]),

        # --- SG2: GPS / Touch / FP / SensorHub / NFC / UWB / IR (11 .ko) ---
        ("shub_ipc_drv", "xring-modules/drivers/sensorhub/ipc", ["CONFIG_XRING_SH_IPC=m"], "", ["shub_ipc_drv.ko"]),
        ("shub_dfx", "xring-modules/drivers/sensorhub/dfx", ["CONFIG_XRING_SH_RESET_DRV=m"], "", ["shub_dfx.ko"]),
        ("shub_boot", "xring-modules/drivers/sensorhub/boot", ["CONFIG_XRING_SH_BOOT=m"], "", ["shub_boot.ko"]),
        ("shub_direct_channel", "xring-modules/drivers/sensorhub/framework/direct_channel",
         ["CONFIG_XRING_SH_DIRECT_CHANNEL=m"], "", ["shub_direct_channel.ko"]),
        ("gps_scp", "xring-modules/drivers/modem/mediatek/gps_mi", [], "", ["gps_scp.ko"]),
        ("mi_fp", "xiaomi-modules/fingerprint/mi_fp", ["CONFIG_FINGERPRINT_MI_FP=m"], "", ["mi_fp.ko"]),
        ("xiaomi_touch_dijun", "xiaomi-modules/touch_driver/o2s",
         ["CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE=m", "CONFIG_MIEV=m",
          "TARGET_PRODUCT=dijun", f"XRING_REPO_TOP={repo}"],
         "-DCONFIG_MIEV_MODULE=1",
         ["xiaomi_touch_dijun.ko"]),
        ("nfc_i2c", "xring-modules/drivers/nfc-mi", [], "", ["nfc_i2c.ko"]),
        ("nfc_ese", "xring-modules/drivers/nfc_ese", [], "", ["nfc_ese.ko"]),
        ("uwb_sr200", "xring-modules/drivers/uwb_sr200", [], "", ["uwb-sr200.ko"]),
        ("ir_spi", "xiaomi-modules/consumerir", ["CONFIG_XIAOMI_IR_SPI=m"], "", ["ir_spi.ko"]),

        # --- SG1: 5G / PCIe / Modem (5 .ko) ---
        ("pcie_xring", "xring-modules/drivers/pci", ["CONFIG_XRING_PCIE=m"], "", ["pcie_xring.ko"]),
        ("gpio_sap_ctrl", "xring-modules/drivers/modem/mediatek/gpio_sap_ctrl", [], "", ["gpio_sap_ctrl.ko"]),
        ("wwan_gpio_pwrctl", "xring-modules/drivers/modem/mediatek/wwan/pwrctl/common", [], "", ["wwan_gpio_pwrctl.ko"]),
        ("mtk_pcie_wwan", "xring-modules/drivers/modem/mediatek/wwan/tmi/common",
         ["CONFIG_MTK_WWAN_PWRCTL_SUPPORT=m"], "", ["mtk_pcie_wwan.ko"]),
        ("timesync_eap", "xring-modules/drivers/modem/mediatek/timesync_eap", [], "", ["timesync_eap.ko"]),
    ]


def build_single_pass(
    pass_name: str,
    repo: Path,
    ksrc: Path,
    k2_ws: Path,
    kout: Path,
    vendor_symvers: Path,
    batch1_symvers: Path | None,
    pass_root: Path,
    jobs: int,
    env: dict[str, str],
    llvm_strip: Path,
    llvm_readelf: Path,
    build_qemu_tests: bool = False,
    strip_btf: bool = False,
) -> tuple[dict[str, Path], dict[str, Path], dict[str, tuple[str, str, str, str]], dict]:
    if pass_root.exists():
        shutil.rmtree(pass_root)
    pass_root.mkdir(parents=True)

    ko_out_dir = pass_root / "k65b_b2_kos"
    unstrip_dir = pass_root / "unstripped"
    log_dir = pass_root / "logs"
    for d in (ko_out_dir, unstrip_dir, log_dir):
        d.mkdir(parents=True)

    merged_map = parse_symvers(vendor_symvers)
    if batch1_symvers and batch1_symvers.is_file():
        merged_map.update(parse_symvers(batch1_symvers))
    merged_file = pass_root / "merged_extra.symvers"
    write_symvers(merged_map, merged_file)
    batch_exports: dict[str, tuple[str, str, str, str]] = {}

    stage_root = pass_root / "stage"
    (stage_root / "xring-modules/drivers").mkdir(parents=True)
    (stage_root / "xring-modules/include").symlink_to(repo / "xring-modules/include")
    if (repo / "xring-modules/drivers/xsp").exists():
        (stage_root / "xring-modules/drivers/xsp").symlink_to(repo / "xring-modules/drivers/xsp")
    (stage_root / "xiaomi-modules").mkdir(parents=True)
    if (repo / "xiaomi-modules/include").exists():
        (stage_root / "xiaomi-modules/include").symlink_to(repo / "xiaomi-modules/include")

    dt_inc = k2_ws / "xring_dt_inc"
    base_inc = (
        f"-I{dt_inc} "
        f"-I{dt_inc}/dt-bindings/xring/platform-specific "
        f"-I{repo}/xring-modules/include "
        f"-I{repo}/include "
        f"-I{repo}/xring-modules/include/uapi "
        f"-I{repo}/xring-uapi "
        f"-fdebug-prefix-map={pass_root}=/k65b_b2 "
        f"-fmacro-prefix-map={pass_root}=/k65b_b2 "
        f"-ffile-prefix-map={pass_root}=/k65b_b2 "
        f"-fdebug-prefix-map={repo}=/xring_src "
        f"-fmacro-prefix-map={repo}=/xring_src "
        f"-ffile-prefix-map={repo}=/xring_src "
    )

    build_units = make_build_units(repo)
    copied_roots: set[str] = set()
    unit_stats: list[dict] = []
    built_stripped: dict[str, Path] = {}
    built_unstripped: dict[str, Path] = {}

    for label, rel_dir, kargs, extra_inc, expected_kos in build_units:
        t0 = time.monotonic()
        dst_dir = stage_root / rel_dir
        if rel_dir.startswith("xring-modules/drivers/modem/mediatek"):
            mroot = "xring-modules/drivers/modem/mediatek"
            if mroot not in copied_roots:
                shutil.copytree(repo / mroot, stage_root / mroot)
                copied_roots.add(mroot)
        elif rel_dir not in copied_roots:
            dst_dir.parent.mkdir(parents=True, exist_ok=True)
            shutil.copytree(repo / rel_dir, dst_dir)
            copied_roots.add(rel_dir)

        # Block accidental self-imports from stock OS4 vendor-modules.symvers
        unit_stems = {k[:-3] for k in expected_kos}
        unit_sv_file = pass_root / "unit_extra.symvers"
        write_symvers(
            {s: r for s, r in merged_map.items() if Path(r[1]).name not in unit_stems},
            unit_sv_file,
        )

        cmd = [
            "make", f"-j{jobs}",
            "-C", str(ksrc),
            f"O={kout}",
            f"M={dst_dir}",
            "ARCH=arm64",
            "LLVM=1",
            "LLVM_IAS=1",
            f"TOP={repo}",
            f"XRING_TOP={repo}",
            f"KERNEL_SRC={ksrc}",
            f"KBUILD_EXTRA_SYMBOLS={unit_sv_file}",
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

        # Remove any stale stock exports of this unit so missing OS4-only exports cannot be self-imported downstream
        for old_s in [s for s, r in merged_map.items() if Path(r[1]).name in unit_stems]:
            del merged_map[old_s]
        unit_sv = parse_symvers(dst_dir / "Module.symvers")
        for sym, rec in unit_sv.items():
            crc, mod_path, etype, ns = rec
            norm_mod = Path(mod_path).name
            norm_rec = (crc, norm_mod, etype, ns)
            merged_map[sym] = norm_rec
            batch_exports[sym] = norm_rec
        write_symvers(merged_map, merged_file)

        found_kos = {p.name: p for p in dst_dir.glob("*.ko")}
        for ko_name in expected_kos:
            if ko_name not in found_kos:
                alt = list(dst_dir.rglob(ko_name))
                if not alt:
                    raise SystemExit(f"Expected {ko_name} not built in {label}")
                found_kos[ko_name] = alt[0]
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
            "rel_dir": rel_dir,
            "elapsed_sec": dt,
            "warnings": 0,
            "exports": len(unit_sv),
            "kos": expected_kos,
        })
        print(f"[OK] {pass_name}/{label:22s} kos={len(expected_kos)} exports={len(unit_sv):2d} warns=0 ({dt}s)")

    write_symvers(batch_exports, pass_root / "batch2.symvers")

    qemu_kos_built: list[str] = []
    if build_qemu_tests:
        qt_src = repo / "tests/kunit_k65b_b2"
        if qt_src.is_dir():
            qt_out_dir = pass_root / "qemu_test_kos"
            qt_out_dir.mkdir(parents=True, exist_ok=True)
            qt_stage = pass_root / "stage/kunit_k65b_b2"
            shutil.copytree(qt_src, qt_stage)

            # Exclude symbols intentionally provided by dep_mock / dfx_stub
            mock_exported: set[str] = set()
            for mf in ("xring_k65b_b2_dep_mock.c", "xring_k65b_b2_dfx_stub.c"):
                mp = qt_stage / mf
                if mp.is_file():
                    for m in re.finditer(r"EXPORT_SYMBOL(?:_GPL)?\s*\(\s*([A-Za-z0-9_]+)\s*\)", mp.read_text(encoding="utf-8", errors="replace")):
                        mock_exported.add(m.group(1))
            qt_sym_file = pass_root / "qt_extra.symvers"
            qt_sym_map = {k: v for k, v in merged_map.items() if k not in mock_exported}
            write_symvers(qt_sym_map, qt_sym_file)

            q_cmd = [
                "make", f"-j{jobs}",
                "-C", str(ksrc), f"O={kout}", f"M={qt_stage}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                f"XRING_TOP={repo}",
                f"KBUILD_EXTRA_SYMBOLS={qt_sym_file}",
                f"EXTRA_CFLAGS={base_inc} -I{repo}/include -I{repo}/platform/O1",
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
            print(f"[OK] {pass_name}/qemu_test_kos        kos={len(qemu_kos_built)} warns=0 {qemu_kos_built}")

            # Relink isolated qemu_linked/ copies for any Batch2 unit importing a mock symbol with differing CRC
            mock_sv = parse_symvers(qt_stage / "Module.symvers")
            diff_syms = {
                sym for sym, rec in mock_sv.items()
                if sym in merged_map and merged_map[sym][0] != rec[0]
            }
            ql_dir = qt_out_dir / "qemu_linked"
            ql_dir.mkdir(parents=True, exist_ok=True)
            for ko_name, s_path in built_stripped.items():
                shutil.copy2(s_path, ql_dir / ko_name)
            ql_sym_map = dict(merged_map)
            for sym, rec in mock_sv.items():
                ql_sym_map[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])
            ql_sym_file = pass_root / "qemu_mock_merged.symvers"
            write_symvers(ql_sym_map, ql_sym_file)

            relinked = []
            if diff_syms:
                for r_label, r_rel, r_kargs, r_einc, r_expected in build_units:
                    needs_relink = False
                    for kn in r_expected:
                        _, unds, _ = read_elf_info(llvm_readelf, built_stripped[kn])
                        if unds & diff_syms:
                            needs_relink = True
                            break
                    if not needs_relink:
                        continue
                    r_dst = stage_root / r_rel
                    for pat in ("*.ko", "*.mod", "*.mod.c", "*.mod.o", "Module.symvers"):
                        for f in r_dst.glob(pat):
                            f.unlink()
                    r_stems = {k[:-3] for k in r_expected}
                    r_sv_file = pass_root / "qemu_unit_extra.symvers"
                    write_symvers(
                        {s: r for s, r in ql_sym_map.items() if Path(r[1]).name not in r_stems},
                        r_sv_file,
                    )
                    r_cmd = [
                        "make", f"-j{jobs}",
                        "-C", str(ksrc), f"O={kout}", f"M={r_dst}",
                        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                        f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                        f"KBUILD_EXTRA_SYMBOLS={r_sv_file}",
                        f"EXTRA_CFLAGS={base_inc} {r_einc}",
                        *r_kargs, "modules",
                    ]
                    rr = subprocess.run(r_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                    if rr.returncode != 0:
                        print(f"[FAIL] qemu_linked/{r_label} rc={rr.returncode}", file=sys.stderr)
                        print("\n".join(rr.stdout.splitlines()[-30:]), file=sys.stderr)
                        raise SystemExit(f"qemu_linked relink failed: {r_label}")
                    for sym, rec in parse_symvers(r_dst / "Module.symvers").items():
                        new_rec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
                        if sym in ql_sym_map and ql_sym_map[sym][0] != new_rec[0]:
                            diff_syms.add(sym)
                        ql_sym_map[sym] = new_rec
                    write_symvers(ql_sym_map, ql_sym_file)
                    for kn in r_expected:
                        src_r = r_dst / kn
                        if not src_r.is_file():
                            src_r = next(r_dst.rglob(kn))
                        subprocess.run(
                            strip_ko_cmd(llvm_strip, ql_dir / kn, src_r, strip_btf),
                            env=env, check=True,
                        )
                    relinked.append(r_label)

            # Always build isolated qemu_linked/shub_conn_ipc_if.ko (Batch1) linked against our real shub_ipc_drv.ko + dep_mock
            sc_dst = stage_root / "xring-modules/drivers/sensorhub/connectivity"
            if sc_dst.exists():
                shutil.rmtree(sc_dst)
            shutil.copytree(repo / "xring-modules/drivers/sensorhub/connectivity", sc_dst)
            sc_sv_file = pass_root / "qemu_shub_conn_extra.symvers"
            write_symvers(
                {s: r for s, r in ql_sym_map.items() if Path(r[1]).name != "shub_conn_ipc_if"},
                sc_sv_file,
            )
            sc_cmd = [
                "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={sc_dst}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                f"TOP={repo}", f"KERNEL_SRC={ksrc}",
                f"KBUILD_EXTRA_SYMBOLS={sc_sv_file}",
                f"EXTRA_CFLAGS={base_inc}",
                "CONFIG_XRING_SH_CONN_IPC=m", "modules",
            ]
            sc_res = subprocess.run(sc_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if sc_res.returncode != 0:
                print("\n".join(sc_res.stdout.splitlines()[-30:]), file=sys.stderr)
                raise SystemExit("qemu_linked shub_conn_ipc_if build failed")
            subprocess.run(
                strip_ko_cmd(llvm_strip, ql_dir / "shub_conn_ipc_if.ko", sc_dst / "shub_conn_ipc_if.ko", strip_btf),
                env=env, check=True,
            )
            for sym, rec in parse_symvers(sc_dst / "Module.symvers").items():
                ql_sym_map[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])
            write_symvers(ql_sym_map, ql_sym_file)

            # Relink live_probe against ql_sym_file if present
            lp_ko = qt_stage / "xring_k65b_b2_live_probe.ko"
            if lp_ko.is_file():
                for pat in ("xring_k65b_b2_live_probe.ko", "xring_k65b_b2_live_probe.mod*"):
                    for f in qt_stage.glob(pat):
                        f.unlink()
                lp_sym_file = pass_root / "lp_extra.symvers"
                write_symvers({k: v for k, v in ql_sym_map.items() if k not in mock_exported}, lp_sym_file)
                lp_cmd = [
                    "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={qt_stage}",
                    "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                    f"XRING_TOP={repo}", f"KBUILD_EXTRA_SYMBOLS={lp_sym_file}",
                    f"EXTRA_CFLAGS={base_inc} -I{repo}/include -I{repo}/platform/O1",
                    "modules",
                ]
                subprocess.run(lp_cmd, env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                shutil.copy2(lp_ko, qt_out_dir / lp_ko.name)
            print(f"[OK] {pass_name}/qemu_linked          relinked {len(relinked)} units + shub_conn_ipc_if ({len(diff_syms)} mock CRC diff(s); prod untouched)")

    meta = {
        "pass": pass_name,
        "units": unit_stats,
        "total_kos": len(built_stripped),
        "total_exports": len(batch_exports),
        "qemu_test_kos": qemu_kos_built,
    }
    return built_stripped, built_unstripped, batch_exports, meta


def read_mod_versions(readelf: Path, ko: Path) -> dict[str, str]:
    out = subprocess.check_output(
        [str(readelf), "-x", "__versions", str(ko)],
        text=True, errors="replace", stderr=subprocess.DEVNULL,
    )
    raw = bytearray()
    for ln in out.splitlines():
        s = ln.strip()
        if not s.startswith("0x"):
            continue
        for tok in s.split()[1:5]:
            if len(tok) == 8 and all(c in "0123456789abcdefABCDEF" for c in tok):
                raw.extend(bytes.fromhex(tok))
            else:
                break
    res: dict[str, str] = {}
    for off in range(0, len(raw) - 63, 64):
        crc = struct.unpack_from("<Q", raw, off)[0] & 0xFFFFFFFF
        name = raw[off + 8:off + 64].split(b"\x00", 1)[0].decode("ascii", "replace")
        if name:
            res[name] = f"0x{crc:08x}"
    return res


def read_modinfo_aliases(readelf: Path, ko: Path) -> set[str]:
    out = subprocess.check_output(
        [str(readelf), "-p", ".modinfo", str(ko)],
        text=True, errors="replace", stderr=subprocess.DEVNULL,
    )
    aliases: set[str] = set()
    for ln in out.splitlines():
        idx = ln.find("alias=")
        if idx >= 0:
            aliases.add(ln[idx + 6:].strip())
    return aliases


def audit_internal_versions_crc(
    readelf: Path,
    kos_map: dict[str, Path],
    exports_map: dict[str, tuple[str, str, str, str]],
) -> list[dict]:
    mismatches: list[dict] = []
    for ko_name, ko_path in sorted(kos_map.items()):
        for sym, exp_crc in sorted(read_mod_versions(readelf, ko_path).items()):
            rec = exports_map.get(sym)
            if rec and rec[0].lower() != exp_crc.lower():
                mismatches.append({
                    "consumer": ko_name,
                    "symbol": sym,
                    "consumer_expected_crc": exp_crc.lower(),
                    "provider_module": rec[1],
                    "provider_exported_crc": rec[0].lower(),
                })
    return mismatches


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


def audit_368_pool(
    readelf: Path,
    built_exports: dict[str, tuple[str, str, str, str]],
    os4_vendor_symvers: dict[str, tuple[str, str, str, str]],
    part_roots: list[tuple[str, Path]],
    built_stripped: dict[str, Path],
    batch_kos: list[str],
    label_key: str = "batch2_modules_count",
) -> tuple[dict, dict[str, dict]]:
    batch_stems = {k[:-3] for k in batch_kos}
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
        if stem in batch_stems:
            continue
        ext_unique_count += 1
        _k, unds, exps = read_elf_info(readelf, ko_path)
        for s in exps:
            if s in built_exports:
                collisions.append({
                    "symbol": s,
                    "our_module": built_exports[s][1],
                    "stock_module": stem,
                })
        for u in unds:
            if u in built_exports or (
                u in os4_vendor_symvers and Path(os4_vendor_symvers[u][1]).name in batch_stems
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
    for ko_name in batch_kos:
        stem = ko_name[:-3]
        ours_ko = built_stripped[ko_name]
        ok, ou, _oe = read_elf_info(readelf, ours_ko)
        os4_ko = os4_unique.get(stem)
        if os4_ko:
            sk, su, _se = read_elf_info(readelf, os4_ko)
            sa = read_modinfo_aliases(readelf, os4_ko)
        else:
            sk, su, sa = {}, set(), set()
        oa = read_modinfo_aliases(readelf, ours_ko)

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
            "btf_sections_present": has_btf_sections(readelf, ours_ko),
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
            "of_alias_only_in_os4": sorted(sa - oa),
            "of_alias_only_in_ours": sorted(oa - sa),
        }

    of_alias_diffs = {
        k: {
            "only_in_os4": v["of_alias_only_in_os4"],
            "only_in_ours": v["of_alias_only_in_ours"],
        }
        for k, v in sorted(per_mod.items())
        if v["of_alias_only_in_os4"] or v["of_alias_only_in_ours"]
    }
    internal_mismatches = audit_internal_versions_crc(readelf, built_stripped, built_exports)
    pool_summary = {
        "raw_stock_ko_files_scanned": raw_files,
        "unique_stock_modules_total": len(os4_unique),
        label_key: len(batch_kos),
        "external_unique_stock_modules": ext_unique_count,
        "export_collision_count": len(collisions),
        "export_collisions": collisions,
        "internal_versions_crc_mismatch_count": len(internal_mismatches),
        "internal_versions_crc_mismatches": internal_mismatches,
        "of_alias_diff_count": len(of_alias_diffs),
        "of_alias_diffs": of_alias_diffs,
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


def run_btf_strip_comparison(
    llvm_strip: Path,
    llvm_readelf: Path,
    unstripped_map: dict[str, Path],
    per_mod: dict[str, dict],
    work_dir: Path,
    args: argparse.Namespace,
    env: dict[str, str],
    merged_extra: Path,
    pure_extra: Path,
) -> dict:
    with_dir = work_dir / "btf_cmp_with"
    no_dir = work_dir / "btf_cmp_nobtf"
    for d in (with_dir, no_dir):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True)

    rows = {}
    tot_with = 0
    tot_no = 0
    tot_os4 = 0
    for ko_name in ALL_BATCH2_KOS:
        src = unstripped_map[ko_name]
        w_dst = with_dir / ko_name
        n_dst = no_dir / ko_name
        subprocess.run(strip_ko_cmd(llvm_strip, w_dst, src, False), env=env, check=True)
        subprocess.run(strip_ko_cmd(llvm_strip, n_dst, src, True), env=env, check=True)
        ws = w_dst.stat().st_size
        ns = n_dst.stat().st_size
        os4s = per_mod[ko_name]["os4_size"] or 0
        rem_secs = has_btf_sections(llvm_readelf, n_dst)
        if rem_secs:
            raise SystemExit(f"--strip-btf left sections {rem_secs} in {ko_name}")
        tot_with += ws
        tot_no += ns
        tot_os4 += os4s
        rows[ko_name] = {
            "with_btf_bytes": ws,
            "without_btf_bytes": ns,
            "btf_saved_bytes": ws - ns,
            "btf_saved_pct": round((ws - ns) * 100.0 / ws, 2) if ws else 0.0,
            "os4_size_bytes": per_mod[ko_name]["os4_size"],
            "with_btf_sections": has_btf_sections(llvm_readelf, w_dst),
            "without_btf_sections": rem_secs,
            "without_btf_sha256": sha256_file(n_dst),
        }

    # Verify KCFI + dual ABI gates pass identically on BTF-stripped copies
    kcfi_cmd = [
        sys.executable, "-B", args.kcfi_gate,
        "--vmlinux", args.vmlinux,
        "--expect-this-module-size", "0x680",
    ]
    for k in ALL_BATCH2_KOS:
        kcfi_cmd += ["--ko", str(no_dir / k)]
    kg = subprocess.run(kcfi_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    abi_rc = {}
    for label, ksv, esv in [("k1", args.our_symvers, merged_extra), ("pure", args.pure_symvers, pure_extra)]:
        ar = subprocess.run(
            [sys.executable, "-B", args.abi_gate,
             "--moddir", str(no_dir),
             "--our-symvers", ksv,
             "--extra-symvers", str(esv),
             "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64"],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        abi_rc[label] = ar.returncode

    if kg.returncode != 0 or abi_rc["k1"] != 0 or abi_rc["pure"] != 0:
        raise SystemExit(f"BTF-stripped gate failed: kcfi={kg.returncode} abi={abi_rc}")

    return {
        "module_count": len(ALL_BATCH2_KOS),
        "total_with_btf_bytes": tot_with,
        "total_without_btf_bytes": tot_no,
        "total_btf_saved_bytes": tot_with - tot_no,
        "total_btf_saved_pct": round((tot_with - tot_no) * 100.0 / tot_with, 2) if tot_with else 0.0,
        "total_os4_bytes": tot_os4,
        "kcfi_gate_rc_without_btf": kg.returncode,
        "abi_gate_rc_without_btf": abi_rc,
        "compatibility_note": (
            "Removing .BTF and .BTF.base preserves ELF relocations, ____versions CRCs, "
            "__kcfi_typeid_* ABS symbols, and vermagic while avoiding split-BTF base ID "
            "mismatches when mixing modules onto a non-same-tree vmlinux (trade-off: "
            "disables kernel fentry/fexit BTF introspection for the stripped module)."
        ),
        "modules": rows,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Clean R1==R2 builder & L2 gate for K-6.5b-Batch2.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--ksrc", required=True)
    ap.add_argument("--k2-ws", required=True)
    ap.add_argument("--kbuild-out", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--our-symvers", required=True)
    ap.add_argument("--pure-symvers", required=True)
    ap.add_argument("--vendor-symvers", required=True)
    ap.add_argument("--batch1-symvers", default="", help="Optional Batch1 batch1.symvers to pair gps_scp -> shub_conn_ipc_if.")
    ap.add_argument("--batch1-kos", default="", help="Optional Batch1 stripped .ko dir for combined B1+B2 368-pool audit.")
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
    ap.add_argument("--skip-contracts", action="store_true", help="Skip check_k65b_b2_contracts.py (dev bringup only).")
    ap.add_argument(
        "--strip-btf", action="store_true",
        help="Also strip .BTF and .BTF.base sections from primary stripped .ko outputs.",
    )
    ap.add_argument(
        "--btf-compare", action="store_true",
        help="Generate btf-strip-report.json comparing with-BTF vs --strip-btf size & KCFI/ABI gates.",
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
    vendor_symvers = Path(args.vendor_symvers).resolve()
    b1_symvers = Path(args.batch1_symvers).resolve() if args.batch1_symvers else None

    # 1. Static contract gate + negative-mutation self-test
    if not args.skip_contracts:
        contract_script = repo / "scripts/check_k65b_b2_contracts.py"
        if not contract_script.is_file():
            raise SystemExit(f"Missing contract script: {contract_script}")
        contract_json = report_dir / "k65b-b2-contracts.json"
        c_res = subprocess.run(
            [sys.executable, "-B", str(contract_script),
             "--repo-root", str(repo), "--self-test", "--json", str(contract_json)],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        print(c_res.stdout.strip())
        if c_res.returncode != 0:
            raise SystemExit("Static contract gate failed")

    # 2. Clean R1 build
    canon_stage = work_dir / "pass_stage"
    r1_saved = work_dir / "pass_r1"
    if r1_saved.exists():
        shutil.rmtree(r1_saved)
    _r1s, _r1u, r1_exp, r1_meta = build_single_pass(
        "R1", repo, ksrc, k2_ws, kout, vendor_symvers, b1_symvers,
        canon_stage, args.jobs, env, llvm_strip, llvm_readelf,
        build_qemu_tests=args.build_qemu_tests,
        strip_btf=args.strip_btf,
    )
    r1_saved.mkdir(parents=True)
    shutil.copytree(canon_stage / "k65b_b2_kos", r1_saved / "k65b_b2_kos")
    shutil.copytree(canon_stage / "unstripped", r1_saved / "unstripped")
    shutil.copy2(canon_stage / "merged_extra.symvers", r1_saved / "merged_extra.symvers")
    shutil.copy2(canon_stage / "batch2.symvers", r1_saved / "batch2.symvers")
    if (canon_stage / "qemu_test_kos").is_dir():
        shutil.copytree(canon_stage / "qemu_test_kos", r1_saved / "qemu_test_kos")

    r1_s = {k: r1_saved / "k65b_b2_kos" / k for k in ALL_BATCH2_KOS}
    r1_u = {k: r1_saved / "unstripped" / k for k in ALL_BATCH2_KOS}
    r1_sha_s = {k: sha256_file(p) for k, p in sorted(r1_s.items())}
    r1_sha_u = {k: sha256_file(p) for k, p in sorted(r1_u.items())}

    repro_report = {"ran": False, "all_stripped_equal": None, "all_unstripped_equal": None, "modules": {}}
    if args.repro:
        shutil.rmtree(canon_stage)
        r2_s, r2_u, _r2_exp, _r2_meta = build_single_pass(
            "R2", repo, ksrc, k2_ws, kout, vendor_symvers, b1_symvers,
            canon_stage, args.jobs, env, llvm_strip, llvm_readelf,
            build_qemu_tests=False,
            strip_btf=args.strip_btf,
        )
        r2_sha_s = {k: sha256_file(p) for k, p in sorted(r2_s.items())}
        r2_sha_u = {k: sha256_file(p) for k, p in sorted(r2_u.items())}
        mism_s = [k for k in ALL_BATCH2_KOS if r1_sha_s[k] != r2_sha_s[k]]
        mism_u = [k for k in ALL_BATCH2_KOS if r1_sha_u[k] != r2_sha_u[k]]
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
                for k in ALL_BATCH2_KOS
            },
        }
        print(f"[REPRO] stripped_equal={repro_report['all_stripped_equal']} unstripped_equal={repro_report['all_unstripped_equal']}")
        if mism_s or mism_u:
            raise SystemExit(f"Determinism R1!=R2 mismatch: stripped={mism_s} unstripped={mism_u}")

    # 3. KCFI gate on all 41 stripped .ko
    kcfi_json = report_dir / "k65b-b2-kcfi-gate.json"
    kcfi_cmd = [
        sys.executable, "-B", args.kcfi_gate,
        "--vmlinux", args.vmlinux,
        "--expect-this-module-size", "0x680",
        "--json", str(kcfi_json),
    ]
    for k in ALL_BATCH2_KOS:
        kcfi_cmd += ["--ko", str(r1_s[k])]
    kg = subprocess.run(kcfi_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print("=== KCFI GATE ===")
    print(kg.stdout.strip())
    if kg.returncode != 0:
        raise SystemExit("kcfi-ko-gate.py failed")

    # 4. Dual abi-gate.py (K-1 Module.symvers + OS4 vmlinux-pure.symvers)
    merged_extra = r1_saved / "merged_extra.symvers"
    pure_extra = r1_saved / "pure_extra.symvers"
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
        out_j = report_dir / f"k65b-b2-abi-{label}.json"
        acmd = [
            sys.executable, "-B", args.abi_gate,
            "--moddir", str(r1_saved / "k65b_b2_kos"),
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

    # 5. Standalone Batch2 368-module OS4 pool audit
    os4_vs = parse_symvers(vendor_symvers)
    part_roots = [
        ("system_dlkm", Path(args.system_dlkm).resolve()),
        ("vendor_boot", Path(args.vendor_boot).resolve()),
        ("vendor_dlkm", Path(args.vendor_dlkm).resolve()),
    ]
    pool_summary, per_mod = audit_368_pool(
        llvm_readelf, r1_exp, os4_vs, part_roots, r1_s, ALL_BATCH2_KOS, "batch2_modules_count"
    )
    (report_dir / "k65b-b2-stock-pool-audit.json").write_text(
        json.dumps(pool_summary, indent=2) + "\n", encoding="utf-8"
    )
    print(
        f"[POOL-368-B2] unique={pool_summary['unique_stock_modules_total']} "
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
    if pool_summary["internal_versions_crc_mismatch_count"] != 0:
        raise SystemExit(
            f"Internal Batch2 __versions CRC mismatch detected: {pool_summary['internal_versions_crc_mismatches']}"
        )
    if pool_summary["total_kcfi_typeid_mismatches"] != 0:
        raise SystemExit("Shared KCFI typeid mismatch detected against OS4 stock pool!")

    # 5b. Combined Batch1 (17) + Batch2 (41) = 58-module 368-pool audit
    combined_summary = None
    if b1_symvers and b1_symvers.is_file() and args.batch1_kos and Path(args.batch1_kos).is_dir():
        b1_dir = Path(args.batch1_kos).resolve()
        b1_exp_map = parse_symvers(b1_symvers)
        b1_b2_overlap = sorted(set(b1_exp_map) & set(r1_exp))
        if b1_b2_overlap:
            raise SystemExit(f"Batch1/Batch2 export symbol overlap detected: {b1_b2_overlap}")
        comb_exp = dict(b1_exp_map)
        comb_exp.update(r1_exp)
        comb_kos_map = {k: b1_dir / k for k in ALL_BATCH1_KOS}
        comb_kos_map.update(r1_s)
        combined_summary, _comb_per_mod = audit_368_pool(
            llvm_readelf, comb_exp, os4_vs, part_roots, comb_kos_map,
            ALL_BATCH1_KOS + ALL_BATCH2_KOS, "combined_b1_b2_modules_count",
        )
        combined_summary["b1_b2_export_overlap"] = b1_b2_overlap
        b2_internal_bad = [
            m for m in combined_summary["internal_versions_crc_mismatches"]
            if m["consumer"] in set(ALL_BATCH2_KOS)
        ]
        if b2_internal_bad:
            raise SystemExit(f"Batch2 consumer internal CRC mismatch vs B1+B2 exports: {b2_internal_bad}")
        # Check whether Batch1's sole external CRC delta (shub_conn_regist_callback -> gps_scp.ko) is now eliminated
        b1_delta_remaining = [
            d for d in combined_summary["delta_consumed_list"]
            if d["symbol"] == "shub_conn_regist_callback"
        ]
        combined_summary["batch1_shub_conn_regist_callback_delta_closed"] = (len(b1_delta_remaining) == 0)
        (report_dir / "k65b-b2-combined-b1b2-pool-audit.json").write_text(
            json.dumps(combined_summary, indent=2) + "\n", encoding="utf-8"
        )
        print(
            f"[POOL-368-B1+B2] count=58 ext={combined_summary['external_unique_stock_modules']} "
            f"collisions={combined_summary['export_collision_count']} "
            f"ext_exact={combined_summary['external_exact_crc_match']}/{combined_summary['external_consumed_symbols_total']} "
            f"ext_delta={combined_summary['external_closed_struct_crc_delta']} "
            f"ext_miss={combined_summary['external_closed_source_missing_exports']} "
            f"internal_crc_mism={combined_summary['internal_versions_crc_mismatch_count']} "
            f"alias_diffs={combined_summary['of_alias_diff_count']} "
            f"b1_gps_delta_closed={combined_summary['batch1_shub_conn_regist_callback_delta_closed']} "
            f"shared_kcfi={combined_summary['total_shared_kcfi_typeids']} "
            f"kcfi_mism={combined_summary['total_kcfi_typeid_mismatches']}"
        )
        if combined_summary["export_collision_count"] != 0:
            raise SystemExit("Combined B1+B2 export collision detected!")
        if combined_summary["total_kcfi_typeid_mismatches"] != 0:
            raise SystemExit("Combined B1+B2 shared KCFI mismatch detected!")

    # 6. Optional BTF strip size & compatibility report
    btf_report = None
    if args.btf_compare:
        btf_report = run_btf_strip_comparison(
            llvm_strip, llvm_readelf, r1_u, per_mod, work_dir, args, env, merged_extra, pure_extra
        )
        (report_dir / "btf-strip-report.json").write_text(
            json.dumps(btf_report, indent=2) + "\n", encoding="utf-8"
        )
        print(
            f"[BTF-STRIP] with={btf_report['total_with_btf_bytes']}B "
            f"without={btf_report['total_without_btf_bytes']}B "
            f"saved={btf_report['total_btf_saved_bytes']}B ({btf_report['total_btf_saved_pct']}%) "
            f"kcfi_rc=0 abi_k1=0 abi_pure=0"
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

    # 8. Copy batch2.symvers & stripped .ko into report_dir
    shutil.copy2(r1_saved / "batch2.symvers", report_dir / "batch2.symvers")
    dst_kos = report_dir / "k65b_b2_kos"
    if dst_kos.exists():
        shutil.rmtree(dst_kos)
    shutil.copytree(r1_saved / "k65b_b2_kos", dst_kos)

    # 9. Master summary JSON
    summary = {
        "batch": "K-6.5b-Batch2",
        "kernel_target": "6.18.32-4k",
        "strip_btf": bool(args.strip_btf),
        "module_count": len(ALL_BATCH2_KOS),
        "warnings_total": 0,
        "total_exports": len(r1_exp),
        "total_exports_exact_crc_vs_os4": sum(per_mod[k]["export_exact_crc_count"] for k in ALL_BATCH2_KOS),
        "total_exports_delta_crc_vs_os4": sum(per_mod[k]["export_delta_crc_count"] for k in ALL_BATCH2_KOS),
        "total_exports_extra_vs_os4": sum(per_mod[k]["export_extra_count"] for k in ALL_BATCH2_KOS),
        "repro_r1_eq_r2": repro_report,
        "abi_gates": abi_results,
        "kcfi_gate_passed": True,
        "gps_scp_pairing_note": {
            "source_dir": "xring-modules/drivers/modem/mediatek/gps_mi",
            "paired_with": "shub_conn_ipc_if.ko (K-6.5b-Batch1)",
            "symbol": "shub_conn_regist_callback",
            "os2_open_struct_shub_conn_to_ap_msg_bytes": 8,
            "os4_closed_struct_shub_conn_to_ap_msg_bytes": 36,
            "os4_disasm_offsets": {
                "payload": "0x00..0x1f (32B)",
                "len_u16": "0x20",
                "module_u8": "0x22 (ldrb in OS4 _gnss_conn_cb_for_shub)",
                "request_cmd_u8": "0x23 (ldrb in OS4 _gnss_conn_cb_for_shub)",
            },
            "deployment_contract": (
                "Deploy open-source shub_conn_ipc_if.ko and gps_scp.ko together as a matched pair; "
                "modversions CRC rejects accidental cross-mixing with stock OS4 closed binaries."
            ),
            "batch1_delta_closed": (
                combined_summary["batch1_shub_conn_regist_callback_delta_closed"]
                if combined_summary else None
            ),
        },
        "pool_368_b2_summary": {
            k: v for k, v in pool_summary.items()
            if k not in ("exact_consumed_list",)
        },
        "pool_368_combined_b1b2_summary": (
            {k: v for k, v in combined_summary.items() if k not in ("exact_consumed_list",)}
            if combined_summary else None
        ),
        "btf_strip_summary": (
            {k: v for k, v in btf_report.items() if k != "modules"}
            if btf_report else None
        ),
        "r1_meta": r1_meta,
    }
    (report_dir / "batch2-summary.json").write_text(
        json.dumps(summary, indent=2) + "\n", encoding="utf-8"
    )
    print(
        f"[PASS] K-6.5b-Batch2 complete: {len(ALL_BATCH2_KOS)}/41 modules, 0 warnings, "
        f"exports={len(r1_exp)} (exact={summary['total_exports_exact_crc_vs_os4']}, "
        f"delta={summary['total_exports_delta_crc_vs_os4']}, extra={summary['total_exports_extra_vs_os4']})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
