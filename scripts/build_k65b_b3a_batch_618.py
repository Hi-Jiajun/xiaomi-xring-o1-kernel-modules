#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Clean Reproducible R1==R2 Builder & L2 Gate for XRING O1 K-6.5b-Batch3A
(Linux 6.18.32-4k, Clang 22, KCFI, KBUILD_GENDWARFKSYMS_STABLE=1).

100% pure offline offline (zero device commands). Builds all 55 Batch3A modules:
  Subgroup 1 - Touch / TUI / TEE / FF-A / XSP / FBE / RPMSG / HPC (16 .ko):
    tui.ko, synaptics_tcm2.ko, fts_touch_spi.ko, xr_ffa-module.ko,
    xrsp_driver.ko, xring_trng.ko, fbe.ko, rpmsg_ns.ko, virtio_rpmsg_bus.ko,
    hpc_mbox.ko, hpc_mem.ko, hpc_rpmsg.ko, hpc_cdev.ko, hpc_mitee_crypto.ko,
    hpc_xrp_task.ko, hpc_xrp_hw_boot.ko
  Subgroup 2 - Power / Type-C / PD / SubPMIC / USB (11 .ko):
    mca_workqueue.ko, external_tcpc.ko, tcpc_sc2150.ko, tcpc_sc660x.ko,
    subpmic_sc6601a.ko, fsa4480-i2c.ko, xm_power.ko, xring_usb_reset.ko,
    xring_usb_phy.ko, xring_usb_adsp_stub.ko, xring_usb_rndis.ko
  Subgroup 3 - SoC / Bus / WDT / RTC / DMA / I2C / SPI / UART / NOC / DFX (28 .ko):
    ab_slot_bootable_ctrl.ko, apb_timer.ko, dw_apb_rtc.ko, dw_wdt.ko,
    pinctrl-xr.ko, xr_spi_mmio.ko, xring_i2c.ko, i2c_dev.ko, xr_uart.ko,
    xring_axi_dmac.ko, xring-noc.ko, xring-ocm.ko, gic_routing.ko,
    xring_ras.ko, tango32.ko, kmod_protect.ko, xr_dfx.ko,
    xr_bootup_stage1.ko, xr_bootup_stage2.ko,
    xr_bootup_track_stage1.ko, xr_bootup_track_stage2.ko,
    dmd.ko, lp-dfx.ko, xr_vh_printk.ko,
    bootinfo.ko, boottime.ko, dump_display.ko, hardwareinfo.ko

Also supports:
  - --repro (Clean R1 == R2 bit-exact stripped & unstripped verification)
  - --strip-btf / --btf-compare (btf-strip-report.json with KCFI/ABI parity)
  - --unified-b1b2b3a (topological fixed-point relink across B1+B2+B3A = 113 .ko
    in scratch work_dir without mutating historical B1/B2 output dirs, proving
    internal_versions_crc_mismatch_count == 0, plus read-only K-6 shub relink check)
  - --build-qemu-tests (isolated qemu_test_kos/ + qemu_linked/)
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import re
import shutil
import struct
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
    "touch_tee_hpc": [
        "xr_ffa-module.ko",
        "xrsp_driver.ko",
        "xring_trng.ko",
        "fbe.ko",
        "tui.ko",
        "synaptics_tcm2.ko",
        "fts_touch_spi.ko",
        "rpmsg_ns.ko",
        "virtio_rpmsg_bus.ko",
        "hpc_mbox.ko",
        "hpc_mem.ko",
        "hpc_rpmsg.ko",
        "hpc_cdev.ko",
        "hpc_mitee_crypto.ko",
        "hpc_xrp_task.ko",
        "hpc_xrp_hw_boot.ko",
    ],
    "power_usb": [
        "mca_workqueue.ko",
        "external_tcpc.ko",
        "tcpc_sc2150.ko",
        "tcpc_sc660x.ko",
        "subpmic_sc6601a.ko",
        "fsa4480-i2c.ko",
        "xm_power.ko",
        "xring_usb_reset.ko",
        "xring_usb_phy.ko",
        "xring_usb_adsp_stub.ko",
        "xring_usb_rndis.ko",
    ],
    "soc_bus_dfx": [
        "xr_dfx.ko",
        "xr_bootup_stage1.ko",
        "xr_bootup_stage2.ko",
        "xr_bootup_track_stage1.ko",
        "xr_bootup_track_stage2.ko",
        "dmd.ko",
        "lp-dfx.ko",
        "xr_vh_printk.ko",
        "ab_slot_bootable_ctrl.ko",
        "apb_timer.ko",
        "dw_apb_rtc.ko",
        "dw_wdt.ko",
        "pinctrl-xr.ko",
        "xr_spi_mmio.ko",
        "xring_i2c.ko",
        "i2c_dev.ko",
        "xr_uart.ko",
        "xring_axi_dmac.ko",
        "xring-noc.ko",
        "xring-ocm.ko",
        "gic_routing.ko",
        "xring_ras.ko",
        "tango32.ko",
        "kmod_protect.ko",
        "bootinfo.ko",
        "boottime.ko",
        "dump_display.ko",
        "hardwareinfo.ko",
    ],
}

ALL_BATCH3A_KOS = (
    SUBGROUPS["touch_tee_hpc"] + SUBGROUPS["power_usb"] + SUBGROUPS["soc_bus_dfx"]
)
ALL_BATCH3A_STEMS = {k[:-3] for k in ALL_BATCH3A_KOS}

ALL_BATCH1_KOS = [
    "xr_gpufreq.ko", "xr_dynamic_governor.ko", "gpufreq_cdev.ko",
    "gpu_hotplug_cdev.ko", "mali_kbase.ko",
    "xr_doze.ko", "shub_conn_ipc_if.ko", "connfem.ko",
    "wmt_chrdev_wifi_connac3.ko", "wlan_page_pool.ko",
    "conninfra.ko", "btmtk_uart_unify.ko",
    "xrisp_wl28661d.ko", "xrisp_wl28681c.ko", "cameralog.ko",
    "vi5301.ko", "xr_isp.ko",
]

ALL_BATCH2_KOS = [
    "pcie_xring.ko", "gpio_sap_ctrl.ko", "wwan_gpio_pwrctl.ko",
    "mtk_pcie_wwan.ko", "timesync_eap.ko",
    "gps_scp.ko", "mi_fp.ko", "xiaomi_touch_dijun.ko",
    "shub_ipc_drv.ko", "shub_dfx.ko", "shub_boot.ko",
    "shub_direct_channel.ko", "nfc_i2c.ko", "nfc_ese.ko",
    "uwb-sr200.ko", "ir_spi.ko",
    "atf_shmem.ko", "efuse.ko", "xr_nv.ko", "xr_hwspinlock.ko",
    "xr_ipc.ko", "xr-spmi-controller.ko", "xr-pmic-spmi.ko",
    "xr_pmic.ko", "xr_ip_reset.ko", "perf-actuator.ko",
    "flowctrl.ko", "flowctrl_vote.ko", "dse.ko",
    "xr_regulator.ko", "xr-clk.ko", "media-dvfs.ko", "peri-dvfs.ko",
    "xr_ddr.ko", "l3_devfreq.ko", "xring_avs.ko", "xr_cpufreq.ko",
    "cpu_stats.ko", "dvfs-gov.ko", "npu_freq_qos.ko", "xring_thermal.ko",
]

EXPECT_VERMAGIC = "6.18.32-4k SMP preempt mod_unload modversions aarch64"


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


def make_build_units() -> list[tuple[str, str, list[str], str, list[str]]]:
    """Topological build order across all 46 units (55 .ko modules)."""
    return [
        # --- Foundational FF-A / XSP / DFX / Bootup providers first ---
        ("xr_ffa", "xring-modules/drivers/xr_arm_ffa",
         ["CONFIG_XRING_ARM_FFA_TRANSPORT=m"], "", ["xr_ffa-module.ko"]),
        ("xrsp_driver", "xring-modules/drivers/xsp/xsp1",
         ["CONFIG_XRING_RSP=m"],
         "-DCONFIG_XRING_RSP_MODULE=1 -DCONFIG_XRING_ARM_FFA_TRANSPORT_MODULE=1",
         ["xrsp_driver.ko"]),
        ("xr_dfx", "xring-modules/drivers/dfx",
         ["CONFIG_XRING_DFX=m", "CONFIG_XRING_DFX_SWITCH=y", "CONFIG_XRING_MDR=y",
          "CONFIG_XRING_REBOOT_REASON=y", "CONFIG_XRING_FASTBOOTLOG_SAVE=y",
          "CONFIG_XRING_MEMDUMP=y"],
         "-DCONFIG_XRING_DFX_SWITCH=1 -DCONFIG_XRING_MDR=1 "
         "-DCONFIG_XRING_REBOOT_REASON=1 -DCONFIG_XRING_FASTBOOTLOG_SAVE=1 "
         "-DCONFIG_XRING_MEMDUMP=1",
         ["xr_dfx.ko"]),
        ("xr_bootup_stage", "xring-modules/drivers/dfx_bootup",
         ["CONFIG_XRING_BOOTUP_STAGE1=m", "CONFIG_XRING_BOOTUP_STAGE2=m"],
         "", ["xr_bootup_stage1.ko", "xr_bootup_stage2.ko"]),
        ("xr_bootup_track", "xring-modules/drivers/bootup_track",
         ["CONFIG_XRING_BOOTUP_TRACK_STAGE1=m", "CONFIG_XRING_BOOTUP_TRACK_STAGE2=m"],
         "", ["xr_bootup_track_stage1.ko", "xr_bootup_track_stage2.ko"]),
        ("dmd", "xring-modules/drivers/dmd",
         ["CONFIG_XRING_DMD=m"], "", ["dmd.ko"]),
        ("lp_dfx", "xring-modules/drivers/lpctrl",
         ["CONFIG_XRING_LP_MDR=m"], "", ["lp-dfx.ko"]),
        ("xr_vh_printk", "xring-modules/xring-hook/printk",
         ["CONFIG_XRING_PRINTK_HOOK=m"], "", ["xr_vh_printk.ko"]),

        # --- SG3: SoC / Bus / WDT / RTC / DMA / I2C / SPI / UART / NOC / Stability ---
        ("ab_slot", "xring-modules/drivers/ab_slot",
         ["CONFIG_XRING_AB_SLOT_BOOTABLE_CTRL=m"], "", ["ab_slot_bootable_ctrl.ko"]),
        ("apb_timer", "xring-modules/drivers/timer",
         ["CONFIG_XRING_TIMER=m"], "", ["apb_timer.ko"]),
        ("dw_apb_rtc", "xring-modules/drivers/rtc",
         ["CONFIG_XRING_RTC=m"], "", ["dw_apb_rtc.ko"]),
        ("dw_wdt", "xring-modules/drivers/wdt",
         ["CONFIG_XRING_WDT=m"], "", ["dw_wdt.ko"]),
        ("pinctrl_xr", "xring-modules/drivers/pinctrl",
         ["CONFIG_XRING_PINCTRL=m", "CONFIG_XRING_PINCTRL_O1=y"],
         "-DCONFIG_XRING_PINCTRL_O1=1 -DCONFIG_XRING_RSP_MODULE=1", ["pinctrl-xr.ko"]),
        ("xr_spi_mmio", "xring-modules/drivers/spi",
         ["CONFIG_XRING_SPI=m", "CONFIG_XRING_SPI_DMA_WRAP=y"],
         "-DCONFIG_XRING_SPI_MODULE=1 -DCONFIG_XRING_SPI_DMA_WRAP=1",
         ["xr_spi_mmio.ko"]),
        ("xring_i2c", "xring-modules/drivers/i2c",
         ["CONFIG_XRING_DW_APB_I2C=m"],
         "-DCONFIG_XRING_I2C_DESIGNWARE=1 -DCONFIG_XRING_I2C_DMA=1 -DCONFIG_XRING_I2C_DEBUGFS=1",
         ["xring_i2c.ko"]),
        ("i2c_dev", "xring-modules/drivers/i2c_dev",
         ["CONFIG_XRING_I2C_CHARDEV=m"], "", ["i2c_dev.ko"]),
        ("xr_uart", "xring-modules/drivers/uart",
         ["CONFIG_XRING_UART=m", "CONFIG_XRING_UART_DMA=y",
          "CONFIG_XRING_UART_DEBUG_FS=y", "CONFIG_XRING_UART_HWLOCK=y"],
         "-DCONFIG_XRING_UART_NR_UARTS=4 -DCONFIG_XRING_UART_DMA=1 "
         "-DCONFIG_XRING_UART_DEBUG_FS=1 -DCONFIG_XRING_UART_HWLOCK=1 "
         "-DCONFIG_XRING_UART_CONSOLE_SUPPORT=1 -DCONFIG_XRING_DOZE_MODULE=1",
         ["xr_uart.ko"]),
        ("xring_axi_dmac", "xring-modules/drivers/dma",
         ["CONFIG_XRING_DW_AXI_DMA=m"], "", ["xring_axi_dmac.ko"]),
        ("xring_noc", "xring-modules/drivers/noc",
         ["CONFIG_XRING_NOC=m", "CONFIG_XRING_NOC_DMA_EXCEPTION=y"],
         "-DCONFIG_XRING_NOC_DMA_EXCEPTION=1", ["xring-noc.ko"]),
        ("xring_ocm", "xring-modules/drivers/ocm",
         ["CONFIG_XRING_OCM=m"], "", ["xring-ocm.ko"]),
        ("gic_routing", "xring-modules/drivers/cpu_sched/gic_routing",
         ["CONFIG_XRING_GIC_ROUTING=m"], "", ["gic_routing.ko"]),
        ("xring_ras", "xring-modules/drivers/cpu_sched/ras",
         ["CONFIG_XRING_RAS=m"], "", ["xring_ras.ko"]),
        ("tango32", "xring-modules/drivers/tango",
         ["CONFIG_TANGO32=m"], "", ["tango32.ko"]),
        ("kmod_protect", "xring-modules/drivers/kmod_protect",
         ["CONFIG_XRING_KMOD_PROTECT=m"], "", ["kmod_protect.ko"]),
        ("bootinfo", "xiaomi-modules/vendor_stability/bootinfo",
         ["CONFIG_XM_BOOTINFO=m"], "", ["bootinfo.ko"]),
        ("boottime", "xiaomi-modules/vendor_stability/boottime",
         ["CONFIG_MI_BOOT_TIME=m"], "", ["boottime.ko"]),
        ("dump_display", "xiaomi-modules/vendor_stability/dump_display",
         ["CONFIG_MI_DUMP_DISPLAY=m"], "", ["dump_display.ko"]),
        ("hardwareinfo", "xiaomi-modules/vendor_stability/hardwareinfo",
         ["CONFIG_HARDWARE_INFO=m"], "", ["hardwareinfo.ko"]),

        # --- SG2: Power / Type-C / PD / SubPMIC / USB (11 .ko) ---
        ("mca_workqueue", "xiaomi-modules/mca/mca_common",
         ["CONFIG_MCA_WORKQUEUE_ONLY=m"], "", ["mca_workqueue.ko"]),
        ("external_tcpc", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc",
         ["CONFIG_MCA_PROTOCOL_EXTERNAL_TCPC=m", "CONFIG_TCPC_SC2150=m",
          "CONFIG_TCPC_SC660X=m", "CONFIG_MCA_SKIP_EXTERNAL_TCPC_MGR=y"],
         "-DCONFIG_TCPC_CLASS=1 -DCONFIG_USB_POWER_DELIVERY=1",
         ["external_tcpc.ko", "tcpc_sc2150.ko", "tcpc_sc660x.ko"]),
        ("subpmic_sc6601a", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601",
         ["CONFIG_MCA_XM_SUBPMIC_SC6601A=m"], "", ["subpmic_sc6601a.ko"]),
        ("fsa4480_i2c", "xiaomi-modules/audio/audio_switch",
         ["CONFIG_AUDIO_SWITCH_FSA4480=m"], "-DCONFIG_AUDIO_SWITCH_FSA4480=1",
         ["fsa4480-i2c.ko"]),
        ("xm_power", "sibling-recovered/shennong-u-oss/drivers/power/xm_power",
         ["CONFIG_XM_POWER=m"], "", ["xm_power.ko"]),
        ("xring_usb_base", "xring-modules/drivers/usb",
         ["CONFIG_XRING_USB_RESET=m", "CONFIG_XRING_USB_PHY=m", "CONFIG_XRING_USB_O1=y"],
         "-DCONFIG_XRING_USB_O1=1 -DCONFIG_XRING_USB_REPEATER_MODULE=1",
         ["xring_usb_reset.ko", "xring_usb_phy.ko"]),
        ("xring_usb_adsp_stub", "xring-modules/drivers/usb/adsp",
         ["CONFIG_XRING_USB_ADSP_STUB=m"], "", ["xring_usb_adsp_stub.ko"]),
        ("xring_usb_rndis", "xring-modules/drivers/usb/gadget-function",
         ["CONFIG_XRING_USB_CONFIGFS_RNDIS=m"], "", ["xring_usb_rndis.ko"]),

        # --- SG1: Remaining Touch / TUI / Crypto / FBE / RPMSG / HPC (14 .ko) ---
        ("xring_trng", "xring-modules/drivers/xrcrypto",
         ["CONFIG_XRING_CRYPTO=m"], "-DCONFIG_XRING_RSP_MODULE=1", ["xring_trng.ko"]),
        ("fbe", "xring-modules/drivers/fbe",
         ["CONFIG_XRING_FBE=m"], "", ["fbe.ko"]),
        ("tui", "xring-modules/drivers/tee/mitee/tui",
         [], "", ["tui.ko"]),
        ("synaptics_tcm2", "xiaomi-modules/touch_driver/o2",
         ["TARGET_PRODUCT=dijun", "CONFIG_TOUCH_SKIP_XIAOMI_SUBDIR=y"],
         "-DTOUCH_PLATFORM_XRING -DCONFIG_TRUSTED_TOUCH_XRING "
         "-DTOUCH_SYNA_BOOTLOADER_RECOVERY -DTOUCH_SPI_CS_CLK_DELAY "
         "-DTOUCH_THP_SUPPORT -DTOUCH_FOD_SUPPORT -DTOUCH_SENSORHUB_SUPPORT "
         "-DCONFIG_XRING_DOZE_MODULE=1",
         ["synaptics_tcm2.ko"]),
        ("fts_touch_spi", "xring-modules/drivers/fts_spi",
         ["CONFIG_XRING_FTS=m"],
         "-DCONFIG_XRING_MITEE_TUI_SUPPORT=1 -DCONFIG_XRING_DOZE_MODULE=1",
         ["fts_touch_spi.ko"]),
        ("virtio_rpmsg", "xring-modules/drivers/virtio_rpmsg",
         ["CONFIG_XRING_RPMSG_NS=m", "CONFIG_XRING_RPMSG_VIRTIO=m"],
         "", ["rpmsg_ns.ko", "virtio_rpmsg_bus.ko"]),
        ("hpc_mbox", "xring-modules/drivers/hpc",
         ["CONFIG_XRING_HPC_MBOX=m"], "", ["hpc_mbox.ko"]),
        ("hpc_hrp", "xring-modules/drivers/hpc/hrp",
         ["CONFIG_XRING_HPC_HEAP=m", "CONFIG_XRING_HPC_RPMSG=m",
          "CONFIG_XRING_HPC_CDEV=m"],
         "", ["hpc_mem.ko", "hpc_rpmsg.ko", "hpc_cdev.ko"]),
        ("hpc_mitee_crypto", "xring-modules/drivers/hpc/mitee_crypto",
         ["CONFIG_XRING_HPC_MITEE_CRYPTO=m"], "-DCONFIG_XRING_MITEE_SUPPORT=1",
         ["hpc_mitee_crypto.ko"]),
        ("hpc_xrp", "xring-modules/drivers/hpc/xrp",
         ["CONFIG_XRING_HPC_XRP=m", "CONFIG_XRING_HPC_XRP_HW_SIMPLE=m"],
         "", ["hpc_xrp_task.ko", "hpc_xrp_hw_boot.ko"]),
    ]


def make_base_inc(repo: Path, k2_ws: Path, pass_root: Path, prefix_tag: str = "/k65b_b3a") -> str:
    dt_inc = k2_ws / "xring_dt_inc"
    return (
        f"-I{dt_inc} "
        f"-I{dt_inc}/dt-bindings/xring/platform-specific "
        f"-I{repo}/xring-modules/include "
        f"-I{repo}/include "
        f"-I{repo}/xring-modules/include/uapi "
        f"-I{repo}/xring-uapi "
        f"-I{repo}/xring-modules/drivers/xr_arm_ffa "
        f"-I{repo}/xring-modules/drivers/xsp "
        f"-I{repo}/xring-modules/drivers/tee/mitee/mitee/tee "
        f"-I{repo}/xring-modules/drivers/tee/mitee/tui "
        f"-I{repo}/xring-modules/drivers/spi "
        f"-I{repo}/xiaomi-modules/mca/include "
        f"-fdebug-prefix-map={pass_root}={prefix_tag} "
        f"-fmacro-prefix-map={pass_root}={prefix_tag} "
        f"-ffile-prefix-map={pass_root}={prefix_tag} "
        f"-fdebug-prefix-map={repo}=/xring_src "
        f"-fmacro-prefix-map={repo}=/xring_src "
        f"-ffile-prefix-map={repo}=/xring_src "
    )


def prepare_stage_root(stage_root: Path, repo: Path) -> None:
    (stage_root / "xring-modules/drivers/tee/mitee").mkdir(parents=True, exist_ok=True)
    (stage_root / "xring-modules/include").symlink_to(repo / "xring-modules/include")
    (stage_root / "xring-modules/drivers/tee/mitee/mitee").symlink_to(
        repo / "xring-modules/drivers/tee/mitee/mitee"
    )
    (stage_root / "xiaomi-modules/touch_driver").mkdir(parents=True, exist_ok=True)
    (stage_root / "xiaomi-modules/touch_driver/xiaomi").symlink_to(
        repo / "xiaomi-modules/touch_driver/xiaomi"
    )
    if (repo / "xiaomi-modules/include").exists():
        (stage_root / "xiaomi-modules/include").symlink_to(repo / "xiaomi-modules/include")


def ensure_unit_copied(rel_dir: str, repo: Path, stage_root: Path, copied_roots: set[str]) -> Path:
    shared_parents = (
        "xring-modules/drivers/hpc",
        "xring-modules/drivers/usb",
    )
    for sp in shared_parents:
        if rel_dir == sp or rel_dir.startswith(sp + "/"):
            if sp not in copied_roots:
                dst = stage_root / sp
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copytree(repo / sp, dst)
                copied_roots.add(sp)
            return stage_root / rel_dir
    if rel_dir not in copied_roots:
        dst = stage_root / rel_dir
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(repo / rel_dir, dst)
        copied_roots.add(rel_dir)
    return stage_root / rel_dir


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


def build_single_pass(
    pass_name: str,
    repo: Path,
    ksrc: Path,
    k2_ws: Path,
    kout: Path,
    vendor_symvers: Path,
    batch1_symvers: Path | None,
    batch2_symvers: Path | None,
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

    ko_out_dir = pass_root / "k65b_b3a_kos"
    unstrip_dir = pass_root / "unstripped"
    log_dir = pass_root / "logs"
    for d in (ko_out_dir, unstrip_dir, log_dir):
        d.mkdir(parents=True)

    merged_map = parse_symvers(vendor_symvers)
    if batch1_symvers and batch1_symvers.is_file():
        b1_map = parse_symvers(batch1_symvers)
        b1_stems = {k[:-3] for k in ALL_BATCH1_KOS}
        for old_s in [s for s, r in merged_map.items() if Path(r[1]).name in b1_stems]:
            del merged_map[old_s]
        merged_map.update(b1_map)
    if batch2_symvers and batch2_symvers.is_file():
        b2_map = parse_symvers(batch2_symvers)
        b2_stems = {k[:-3] for k in ALL_BATCH2_KOS}
        for old_s in [s for s, r in merged_map.items() if Path(r[1]).name in b2_stems]:
            del merged_map[old_s]
        merged_map.update(b2_map)
    merged_file = pass_root / "merged_extra.symvers"
    write_symvers(merged_map, merged_file)
    batch_exports: dict[str, tuple[str, str, str, str]] = {}

    stage_root = pass_root / "stage"
    prepare_stage_root(stage_root, repo)
    base_inc = make_base_inc(repo, k2_ws, pass_root, "/k65b_b3a")

    build_units = make_build_units()
    copied_roots: set[str] = set()
    unit_stats: list[dict] = []
    built_stripped: dict[str, Path] = {}
    built_unstripped: dict[str, Path] = {}

    for label, rel_dir, kargs, extra_inc, expected_kos in build_units:
        t0 = time.monotonic()
        dst_dir = ensure_unit_copied(rel_dir, repo, stage_root, copied_roots)

        # Strip unit's own stems from stock symvers so self-imports fail loudly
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

        # Purge stale stock exports for this unit before inserting our freshly built exports
        for old_s in [s for s, r in merged_map.items() if Path(r[1]).name in unit_stems]:
            del merged_map[old_s]
        unit_sv = parse_symvers(dst_dir / "Module.symvers")
        for sym, rec in unit_sv.items():
            crc, mod_path, etype, ns = rec
            norm_rec = (crc, Path(mod_path).name, etype, ns)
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
        print(f"[OK] {pass_name}/{label:22s} kos={len(expected_kos)} exports={len(unit_sv):3d} warns=0 ({dt}s)")

    if sorted(built_stripped.keys()) != sorted(ALL_BATCH3A_KOS):
        raise SystemExit(
            f"Built .ko set mismatch: extra={set(built_stripped) - set(ALL_BATCH3A_KOS)} "
            f"missing={set(ALL_BATCH3A_KOS) - set(built_stripped)}"
        )

    write_symvers(batch_exports, pass_root / "batch3a.symvers")

    qemu_kos_built: list[str] = []
    if build_qemu_tests:
        qt_src = repo / "tests/kunit_k65b_b3a"
        if qt_src.is_dir():
            qt_out_dir = pass_root / "qemu_test_kos"
            qt_out_dir.mkdir(parents=True, exist_ok=True)
            qt_stage = pass_root / "stage/kunit_k65b_b3a"
            shutil.copytree(qt_src, qt_stage)

            mock_exported: set[str] = set()
            for mf in ("xring_k65b_b3a_dep_mock.c", "xring_k65b_b3a_ffa_stub.c"):
                mp = qt_stage / mf
                if mp.is_file():
                    for m in re.finditer(
                        r"EXPORT_SYMBOL(?:_GPL)?\s*\(\s*([A-Za-z0-9_]+)\s*\)",
                        mp.read_text(encoding="utf-8", errors="replace"),
                    ):
                        mock_exported.add(m.group(1))
            qt_sym_file = pass_root / "qt_extra.symvers"
            write_symvers({k: v for k, v in merged_map.items() if k not in mock_exported}, qt_sym_file)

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

            # Also build isolated qemu_linked/xiaomi_touch_dijun.ko (Batch2) paired with real synaptics_tcm2.ko
            xt_dst = stage_root / "xiaomi-modules/touch_driver/o2s"
            if xt_dst.exists():
                shutil.rmtree(xt_dst)
            shutil.copytree(repo / "xiaomi-modules/touch_driver/o2s", xt_dst)
            xt_sv_file = pass_root / "qemu_xiaomi_touch_extra.symvers"
            write_symvers(
                {s: r for s, r in ql_sym_map.items() if Path(r[1]).name != "xiaomi_touch_dijun"},
                xt_sv_file,
            )
            xt_cmd = [
                "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={xt_dst}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                f"TOP={repo}", f"XRING_REPO_TOP={repo}", f"KERNEL_SRC={ksrc}",
                f"KBUILD_EXTRA_SYMBOLS={xt_sv_file}",
                f"EXTRA_CFLAGS={base_inc} -DCONFIG_MIEV_MODULE=1",
                "CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE=m", "CONFIG_MIEV=m",
                "TARGET_PRODUCT=dijun", "modules",
            ]
            xt_res = subprocess.run(xt_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if xt_res.returncode != 0:
                print("\n".join(xt_res.stdout.splitlines()[-30:]), file=sys.stderr)
                raise SystemExit("qemu_linked xiaomi_touch_dijun build failed")
            subprocess.run(
                strip_ko_cmd(llvm_strip, ql_dir / "xiaomi_touch_dijun.ko", xt_dst / "xiaomi_touch_dijun.ko", strip_btf),
                env=env, check=True,
            )
            for sym, rec in parse_symvers(xt_dst / "Module.symvers").items():
                nrec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
                if sym in ql_sym_map and ql_sym_map[sym][0] != nrec[0]:
                    diff_syms.add(sym)
                ql_sym_map[sym] = nrec
            write_symvers(ql_sym_map, ql_sym_file)

            relinked: list[str] = []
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

            # Relink live_probe against ql_sym_file if present
            lp_ko = qt_stage / "xring_k65b_b3a_live_probe.ko"
            if lp_ko.is_file():
                for pat in ("xring_k65b_b3a_live_probe.ko", "xring_k65b_b3a_live_probe.mod*"):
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
            print(f"[OK] {pass_name}/qemu_linked          relinked {len(relinked)} units + xiaomi_touch_dijun ({len(diff_syms)} mock CRC diff(s); prod untouched)")

    meta = {
        "pass": pass_name,
        "units": unit_stats,
        "total_kos": len(built_stripped),
        "total_exports": len(batch_exports),
        "qemu_test_kos": qemu_kos_built,
    }
    return built_stripped, built_unstripped, batch_exports, meta


def audit_368_pool(
    readelf: Path,
    built_exports: dict[str, tuple[str, str, str, str]],
    os4_vendor_symvers: dict[str, tuple[str, str, str, str]],
    part_roots: list[tuple[str, Path]],
    built_stripped: dict[str, Path],
    batch_kos: list[str],
    label_key: str = "batch3a_modules_count",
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

    exact_consumed, delta_consumed, missing_consumed = [], [], []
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

        mod_exps = {s: r for s, r in built_exports.items() if Path(r[1]).name == stem}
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


def _load_py_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _get_b1_unit_specs(repo: Path) -> list[tuple[str, str, list[str], str, list[str]]]:
    b1_mod = _load_py_module("b1_builder_mod", repo / "scripts/build_k65b_b1_batch_618.py")
    mali_args = list(getattr(b1_mod, "MALI_KCONFIG_ARGS", []))
    mali_defs = " ".join(f"-D{kv.split('=')[0]}=1" for kv in mali_args if kv.endswith("=y"))
    conn_inc = (
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/include "
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/debug_utility "
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/debug_utility/include "
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/debug_utility/connsyslog "
        f"-I{repo}/xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/debug_utility/coredump "
        f"-I{repo}/xring-modules/drivers/connectivity/connfem/include "
    )
    return [
        ("b1_xr_doze", "xring-modules/drivers/doze", ["CONFIG_XRING_DOZE=m"], "", ["xr_doze.ko"]),
        ("b1_shub_conn_ipc_if", "xring-modules/drivers/sensorhub/connectivity", ["CONFIG_XRING_SH_CONN_IPC=m"], "", ["shub_conn_ipc_if.ko"]),
        ("b1_gpufreq", "xring-modules/drivers/gpufreq", ["CONFIG_XRING_GPU_DEVFREQ=m"], "", ["xr_gpufreq.ko", "xr_dynamic_governor.ko"]),
        ("b1_thermal_gpu", "xring-modules/drivers/thermal", ["CONFIG_XRING_GPUFREQ_CDEV=m", "CONFIG_XRING_GPU_HOTPLUG_CDEV=m"], "", ["gpufreq_cdev.ko", "gpu_hotplug_cdev.ko"]),
        ("b1_connfem", "xring-modules/drivers/connectivity/connfem", ["TARGET_BUILD_VARIANT=user"], "", ["connfem.ko"]),
        ("b1_wmt_chrdev", "xring-modules/drivers/connectivity/wlan/adaptor", ["CONNAC_VER=3_0", "MODULE_NAME=wmt_chrdev_wifi_connac3"], "", ["wmt_chrdev_wifi_connac3.ko"]),
        ("b1_wlan_page_pool", "xring-modules/drivers/connectivity/wlan/adaptor/wlan_page_pool", [], "", ["wlan_page_pool.ko"]),
        ("b1_conninfra", "xring-modules/drivers/connectivity/conninfra", ["TARGET_BUILD_VARIANT=user"], conn_inc, ["conninfra.ko"]),
        ("b1_vi5301", "xring-modules/drivers/camera/cam_tof/vi5301", [], "", ["vi5301.ko"]),
        ("b1_camera_suite", "xring-modules/drivers/camera",
         ["CONFIG_XRING_ISP=m", "CONFIG_XRING_CAMSKY=m", "CONFIG_XRING_MITEE_SUPPORT=y",
          "CONFIG_XRING_ISP_EDR_TRACE=n", "CONFIG_XRING_WL28661D_LDO=m", "CONFIG_XRING_WL28681C_LDO=m"],
         "", ["xr_isp.ko", "cameralog.ko", "xrisp_wl28661d.ko", "xrisp_wl28681c.ko"]),
        ("b1_btmtk_uart_unify", "xring-modules/drivers/connectivity/bt/linux_v2", ["TARGET_BUILD_VARIANT=user"], conn_inc, ["btmtk_uart_unify.ko"]),
        ("b1_mali_kbase", "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0", mali_args, mali_defs, ["mali_kbase.ko"]),
    ]


def run_unified_b1b2b3a_verification(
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
    b3a_exports: dict[str, tuple[str, str, str, str]],
    b3a_kos_map: dict[str, Path],
    part_roots: list[tuple[str, Path]],
    args: argparse.Namespace,
    env: dict[str, str],
    llvm_strip: Path,
    llvm_readelf: Path,
) -> dict:
    """Verify combined B1 (17) + B2 (41) + B3A (55) = 113-module pool before & after
    topological Module.symvers relinking inside scratch work_dir (historical B1/B2 dirs untouched),
    plus read-only K-6 shub_app_router/shub_sensor relink pairing verification."""
    os4_vs = parse_symvers(vendor_symvers)
    b1_exp = parse_symvers(b1_symvers)
    b2_exp = parse_symvers(b2_symvers)

    ov_12 = sorted(set(b1_exp) & set(b2_exp))
    ov_13 = sorted(set(b1_exp) & set(b3a_exports))
    ov_23 = sorted(set(b2_exp) & set(b3a_exports))
    if ov_12 or ov_13 or ov_23:
        raise SystemExit(f"Cross-batch export overlap: b1&b2={ov_12} b1&b3a={ov_13} b2&b3a={ov_23}")

    unified_exp: dict[str, tuple[str, str, str, str]] = {}
    for src_map in (b1_exp, b2_exp, b3a_exports):
        for sym, rec in src_map.items():
            unified_exp[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])

    all_113_kos = ALL_BATCH1_KOS + ALL_BATCH2_KOS + ALL_BATCH3A_KOS
    raw_kos_map: dict[str, Path] = {}
    for k in ALL_BATCH1_KOS:
        raw_kos_map[k] = b1_kos_dir / k
    for k in ALL_BATCH2_KOS:
        raw_kos_map[k] = b2_kos_dir / k
    raw_kos_map.update(b3a_kos_map)

    before_mismatches = audit_internal_versions_crc(llvm_readelf, raw_kos_map, unified_exp)
    print(f"[UNIFIED-BEFORE] B1+B2+B3A (113 .ko) internal_crc_mism={len(before_mismatches)}")
    for mm in before_mismatches:
        print(f"  BEFORE: {mm['consumer']} -> {mm['symbol']} (exp {mm['consumer_expected_crc']} vs {mm['provider_module']} {mm['provider_exported_crc']})")

    # Build unified unit lookup across B1, B2, B3A
    b2_mod = _load_py_module("b2_builder_mod", repo / "scripts/build_k65b_b2_batch_618.py")
    b1_units = _get_b1_unit_specs(repo)
    b2_units = [("b2_" + u[0], u[1], u[2], u[3], u[4]) for u in b2_mod.make_build_units(repo)]
    b3a_units = [("b3a_" + u[0], u[1], u[2], u[3], u[4]) for u in make_build_units()]
    all_units = b1_units + b2_units + b3a_units
    ko_to_unit = {}
    for u in all_units:
        for kn in u[4]:
            ko_to_unit[kn] = u

    u_root = work_dir / "unified_b1b2b3a"
    if u_root.exists():
        shutil.rmtree(u_root)
    u_kos_dir = u_root / "kos_113"
    u_relinked_dir = u_root / "relinked_kos"
    u_log_dir = u_root / "logs"
    for d in (u_kos_dir, u_relinked_dir, u_log_dir):
        d.mkdir(parents=True, exist_ok=True)
    for k, p in raw_kos_map.items():
        shutil.copy2(p, u_kos_dir / k)

    all_113_stems = {k[:-3] for k in all_113_kos}
    merged_all = {s: r for s, r in os4_vs.items() if Path(r[1]).name not in all_113_stems}
    merged_all.update(unified_exp)

    cur_kos_map = {k: u_kos_dir / k for k in all_113_kos}
    relinked_records: list[dict] = []
    relinked_set: set[str] = set()
    rounds_run = 0
    for rnd in range(1, 4):
        mism = audit_internal_versions_crc(llvm_readelf, cur_kos_map, unified_exp)
        if not mism:
            break
        rounds_run = rnd
        bad_consumers = sorted({m["consumer"] for m in mism})
        units_to_run = []
        seen_labels: set[str] = set()
        for c in bad_consumers:
            u = ko_to_unit[c]
            if u[0] not in seen_labels:
                seen_labels.add(u[0])
                units_to_run.append(u)

        for label, rel_dir, kargs, extra_inc, expected_kos in units_to_run:
            t0 = time.monotonic()
            ustage = u_root / f"stage_r{rnd}_{label}"
            prepare_stage_root(ustage, repo)
            if rel_dir.startswith("xring-modules/drivers/modem/mediatek"):
                mroot = "xring-modules/drivers/modem/mediatek"
                shutil.copytree(repo / mroot, ustage / mroot)
                dst_dir = ustage / rel_dir
            elif rel_dir == "xring-modules/drivers/camera/cam_tof/vi5301":
                shutil.copytree(repo / "xring-modules/drivers/camera", ustage / "xring-modules/drivers/camera")
                dst_dir = ustage / rel_dir
            else:
                dst_dir = ensure_unit_copied(rel_dir, repo, ustage, set())
            # B1 camera_suite expects drivers/tee headers via base_inc (already included) + relative paths
            u_base_inc = make_base_inc(repo, k2_ws, ustage, f"/unified_{label}")
            u_stems = {k[:-3] for k in expected_kos}
            sv_file = u_root / f"sv_r{rnd}_{label}.symvers"
            write_symvers(
                {s: r for s, r in merged_all.items() if Path(r[1]).name not in u_stems},
                sv_file,
            )
            cmd = [
                "make", f"-j{args.jobs}",
                "-C", str(ksrc), f"O={kout}", f"M={dst_dir}",
                "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
                f"KBUILD_EXTRA_SYMBOLS={sv_file}",
                f"EXTRA_CFLAGS={u_base_inc} {extra_inc}",
                *kargs, "modules",
            ]
            res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            (u_log_dir / f"r{rnd}_{label}.log").write_text(res.stdout, encoding="utf-8")
            warns = filter_real_warnings(res.stdout)
            dt = round(time.monotonic() - t0, 2)
            if res.returncode != 0 or warns:
                print(f"[FAIL] unified/{label} rc={res.returncode} warns={len(warns)}", file=sys.stderr)
                print("\n".join(res.stdout.splitlines()[-40:]), file=sys.stderr)
                raise SystemExit(f"Unified B1+B2+B3A relink failed: {label}")

            for old_s in [s for s, r in merged_all.items() if Path(r[1]).name in u_stems]:
                del merged_all[old_s]
            for old_s in [s for s, r in unified_exp.items() if Path(r[1]).name in u_stems]:
                del unified_exp[old_s]
            for sym, rec in parse_symvers(dst_dir / "Module.symvers").items():
                nrec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
                merged_all[sym] = nrec
                unified_exp[sym] = nrec

            for kn in expected_kos:
                if kn not in bad_consumers:
                    continue
                src_ko = dst_dir / kn
                if not src_ko.is_file():
                    src_ko = next(dst_dir.rglob(kn))
                old_sha = sha256_file(u_kos_dir / kn)
                subprocess.run(
                    strip_ko_cmd(llvm_strip, u_kos_dir / kn, src_ko, bool(args.strip_btf)),
                    env=env, check=True,
                )
                shutil.copy2(u_kos_dir / kn, u_relinked_dir / kn)
                new_sha = sha256_file(u_kos_dir / kn)
                relinked_set.add(kn)
                relinked_records.append({
                    "round": rnd,
                    "unit": label,
                    "module": kn,
                    "warnings": 0,
                    "elapsed_sec": dt,
                    "size_bytes": (u_kos_dir / kn).stat().st_size,
                    "before_sha256": old_sha,
                    "after_sha256": new_sha,
                })
            print(f"[OK] unified/r{rnd}/{label:22s} relinked={[k for k in expected_kos if k in bad_consumers]} warns=0 ({dt}s)")

    # Validate relinked .ko with kcfi-ko-gate + dual abi-gate
    relinked_kcfi_rc = 0
    relinked_abi_rc = {"k1": 0, "pure": 0}
    unified_sym_file = u_root / "unified_all_extra.symvers"
    write_symvers(merged_all, unified_sym_file)
    pure_u_map = dict(merged_all)
    for sym, rec in parse_symvers(Path(args.our_symvers).resolve()).items():
        if rec[1] != "vmlinux" and sym not in pure_u_map:
            pure_u_map[sym] = rec
    unified_pure_file = u_root / "unified_pure_extra.symvers"
    write_symvers(pure_u_map, unified_pure_file)

    if relinked_set:
        kcmd = [
            sys.executable, "-B", args.kcfi_gate,
            "--vmlinux", args.vmlinux,
            "--expect-this-module-size", "0x680",
        ]
        for kn in sorted(relinked_set):
            kcmd += ["--ko", str(u_relinked_dir / kn)]
        kg = subprocess.run(kcmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        relinked_kcfi_rc = kg.returncode
        if kg.returncode != 0:
            print(kg.stdout, file=sys.stderr)
            raise SystemExit("Unified relinked kcfi-ko-gate failed")
        for lbl, ksv, esv in [("k1", args.our_symvers, unified_sym_file), ("pure", args.pure_symvers, unified_pure_file)]:
            ar = subprocess.run(
                [sys.executable, "-B", args.abi_gate,
                 "--moddir", str(u_relinked_dir),
                 "--our-symvers", ksv,
                 "--extra-symvers", str(esv),
                 "--expect-vermagic", EXPECT_VERMAGIC],
                env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            )
            relinked_abi_rc[lbl] = ar.returncode
            if ar.returncode != 0:
                print(ar.stdout, file=sys.stderr)
                raise SystemExit(f"Unified relinked abi-gate ({lbl}) failed")

        # Save relinked copies to report_dir/unified_relinked_kos/ (historical B1/B2 dirs untouched!)
        dst_rel = report_dir / "unified_relinked_kos"
        if dst_rel.exists():
            shutil.rmtree(dst_rel)
        shutil.copytree(u_relinked_dir, dst_rel)

    write_symvers(unified_exp, report_dir / "unified-b1b2b3a.symvers")

    comb_summary, _comb_pm = audit_368_pool(
        llvm_readelf, unified_exp, os4_vs, part_roots, cur_kos_map,
        all_113_kos, "unified_b1_b2_b3a_modules_count",
    )

    if comb_summary["internal_versions_crc_mismatch_count"] != 0:
        raise SystemExit(
            f"Unified B1+B2+B3A still has internal CRC mismatches: {comb_summary['internal_versions_crc_mismatches']}"
        )
    if comb_summary["export_collision_count"] != 0:
        raise SystemExit(f"Unified B1+B2+B3A export collisions: {comb_summary['export_collisions']}")
    if comb_summary["total_kcfi_typeid_mismatches"] != 0:
        raise SystemExit("Unified B1+B2+B3A shared KCFI mismatch detected!")

    # Separate read-only K-6 SHUB relink check (shub_app_router.ko + shub_sensor.ko, NOT counted in B3A)
    k6_shub_root = work_dir / "unified_k6_shub"
    if k6_shub_root.exists():
        shutil.rmtree(k6_shub_root)
    k6_kos_dir = k6_shub_root / "kos"
    k6_kos_dir.mkdir(parents=True, exist_ok=True)
    k6_stage = k6_shub_root / "stage"
    shutil.copytree(repo / "xring-modules/drivers/sensorhub", k6_stage / "sensorhub")
    k6_base = make_base_inc(repo, k2_ws, k6_stage, "/k6_shub_check") + f" -I{repo}/include"
    k6_units = [
        ("shub_app_router", k6_stage / "sensorhub/framework/app_router",
         ["CONFIG_XRING_SH_APP_ROUTER=m"], "-DCONFIG_XRING_SH_APP_ROUTER_RESET_SENSOR_POWER=1", "shub_app_router.ko"),
        ("shub_sensor", k6_stage / "sensorhub/sensor",
         ["CONFIG_XRING_SH_SENSOR=m"], "", "shub_sensor.ko"),
    ]
    k6_sv_map = dict(merged_all)
    k6_results = []
    for k_lbl, k_dir, k_kargs, k_einc, k_ko in k6_units:
        k_sv_file = k6_shub_root / f"{k_lbl}.symvers"
        write_symvers({s: r for s, r in k6_sv_map.items() if Path(r[1]).name != k_ko[:-3]}, k_sv_file)
        kr = subprocess.run(
            ["make", f"-j{args.jobs}", "-C", str(ksrc), f"O={kout}", f"M={k_dir}",
             "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
             f"TOP={repo}", f"KERNEL_SRC={ksrc}",
             f"KBUILD_EXTRA_SYMBOLS={k_sv_file}",
             f"EXTRA_CFLAGS={k6_base} {k_einc}",
             *k_kargs, "modules"],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        kw = filter_real_warnings(kr.stdout)
        if kr.returncode != 0 or kw:
            k6_results.append({"module": k_ko, "rc": kr.returncode, "warnings": len(kw), "passed": False})
            continue
        dst_k = k6_kos_dir / k_ko
        subprocess.run(strip_ko_cmd(llvm_strip, dst_k, k_dir / k_ko, bool(args.strip_btf)), env=env, check=True)
        for sym, rec in parse_symvers(k_dir / "Module.symvers").items():
            k6_sv_map[sym] = (rec[0], Path(rec[1]).name, rec[2], rec[3])
        vers = read_mod_versions(llvm_readelf, dst_k)
        shub_syms = {
            s: {"consumer_crc": vers[s], "shub_ipc_drv_crc": unified_exp[s][0], "match": vers[s] == unified_exp[s][0]}
            for s in ("sh_ipc_get_shm", "sh_register_recv_notifier", "sh_unregister_recv_notifier")
            if s in vers and s in unified_exp
        }
        k6_results.append({
            "module": k_ko,
            "rc": 0,
            "warnings": 0,
            "size_bytes": dst_k.stat().st_size,
            "sha256": sha256_file(dst_k),
            "shub_ipc_drv_imports": shub_syms,
            "all_shub_imports_matched": all(v["match"] for v in shub_syms.values()),
            "passed": True,
        })

    k6_kcfi_rc = -1
    if all(r.get("passed") for r in k6_results):
        kk = subprocess.run(
            [sys.executable, "-B", args.kcfi_gate, "--vmlinux", args.vmlinux,
             "--expect-this-module-size", "0x680",
             "--ko", str(k6_kos_dir / "shub_app_router.ko"),
             "--ko", str(k6_kos_dir / "shub_sensor.ko")],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        k6_kcfi_rc = kk.returncode

    # Separate read-only K-4 mitee.ko relink check against xr_ffa-module.ko (NOT counted in B3A)
    k4_mitee_root = work_dir / "unified_k4_mitee"
    if k4_mitee_root.exists():
        shutil.rmtree(k4_mitee_root)
    k4_stage = k4_mitee_root / "mitee_tree"
    k4_mod_dir = k4_stage / "xring-modules/drivers/tee/mitee/mitee"
    shutil.copytree(repo / "xring-modules/drivers/tee/mitee/mitee", k4_mod_dir)
    shutil.copytree(repo / "xring-modules/drivers/xr_arm_ffa", k4_stage / "xring-modules/drivers/xr_arm_ffa")
    k4_sv_file = k4_mitee_root / "mitee.symvers"
    write_symvers({s: r for s, r in merged_all.items() if Path(r[1]).name != "mitee"}, k4_sv_file)
    k4_base = (
        make_base_inc(repo, k2_ws, k4_stage, "/k4_mitee_check")
        + f" -I{repo}/include -I{k4_mod_dir}/tee -DCONFIG_XRING_ARM_FFA_TRANSPORT_MODULE=1"
    )
    mr = subprocess.run(
        ["make", f"-j{args.jobs}", "-C", str(ksrc), f"O={kout}", f"M={k4_mod_dir}",
         "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
         f"TOP={repo}", f"KERNEL_SRC={ksrc}",
         f"KBUILD_EXTRA_SYMBOLS={k4_sv_file}",
         f"EXTRA_CFLAGS={k4_base}", "CONFIG_XRING_ARM_FFA_TRANSPORT=m", "modules"],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    mw = filter_real_warnings(mr.stdout)
    k4_mitee_info: dict = {
        "note": "Read-only K-4 relink check (mitee.ko already counted in Completed_K-4, NOT double-counted in Batch3A).",
        "rc": mr.returncode,
        "warnings": len(mw),
        "all_passed": False,
    }
    if mr.returncode == 0 and not mw and (k4_mod_dir / "mitee.ko").is_file():
        dst_m = k4_mitee_root / "mitee.ko"
        subprocess.run(strip_ko_cmd(llvm_strip, dst_m, k4_mod_dir / "mitee.ko", bool(args.strip_btf)), env=env, check=True)
        mvers = read_mod_versions(llvm_readelf, dst_m)
        ffa_syms = {
            s: {"consumer_crc": mvers[s], "xr_ffa_crc": unified_exp[s][0], "match": mvers[s] == unified_exp[s][0]}
            for s in ("ffa_driver_register", "ffa_driver_unregister")
            if s in mvers and s in unified_exp
        }
        mk = subprocess.run(
            [sys.executable, "-B", args.kcfi_gate, "--vmlinux", args.vmlinux,
             "--expect-this-module-size", "0x680", "--ko", str(dst_m)],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        k4_mitee_info.update({
            "size_bytes": dst_m.stat().st_size,
            "sha256": sha256_file(dst_m),
            "kcfi_gate_rc": mk.returncode,
            "xr_ffa_imports": ffa_syms,
            "all_ffa_imports_matched": len(ffa_syms) == 2 and all(v["match"] for v in ffa_syms.values()),
            "all_passed": mk.returncode == 0 and len(ffa_syms) == 2 and all(v["match"] for v in ffa_syms.values()),
        })

    # Check which Batch2 external deltas closed in B1+B2+B3A vs with K-6 SHUB
    b2_6_deltas = [
        "add_common_data_to_buf",
        "register_touch_panel",
        "sh_ipc_get_shm",
        "sh_register_recv_notifier",
        "sh_unregister_recv_notifier",
        "nv_read_write_item",
    ]
    cur_delta_syms = {d["symbol"] for d in comb_summary["delta_consumed_list"]}
    comb_summary["cross_batch_export_overlaps"] = {"b1_b2": ov_12, "b1_b3a": ov_13, "b2_b3a": ov_23}
    comb_summary["before_unified_relink_internal_crc_mismatch_count"] = len(before_mismatches)
    comb_summary["before_unified_relink_internal_crc_mismatches"] = before_mismatches
    comb_summary["relink_fixed_point_rounds"] = rounds_run
    comb_summary["relinked_modules_count"] = len(relinked_set)
    comb_summary["relinked_modules"] = relinked_records
    comb_summary["relinked_kcfi_gate_rc"] = relinked_kcfi_rc
    comb_summary["relinked_abi_gate_rc"] = relinked_abi_rc
    comb_summary["historical_b1_b2_dirs_modified"] = False
    comb_summary["batch2_six_ext_deltas_status_in_b1b2b3a"] = {
        s: ("CLOSED_IN_B1B2B3A" if s not in cur_delta_syms else "STILL_EXTERNAL_IN_B1B2B3A")
        for s in b2_6_deltas
    }
    comb_summary["k6_shub_relink_verification"] = {
        "note": "Read-only K-6 relink check (shub_app_router & shub_sensor already counted in Completed_K-6, NOT double-counted in Batch3A).",
        "kcfi_gate_rc": k6_kcfi_rc,
        "all_passed": all(r.get("passed") and r.get("all_shub_imports_matched") for r in k6_results) and k6_kcfi_rc == 0,
        "modules": k6_results,
    }
    comb_summary["k4_mitee_relink_verification"] = k4_mitee_info
    comb_summary["true_closed_source_ext_deltas_after_k4_k6_relink"] = [
        d for d in comb_summary["delta_consumed_list"]
        if d["symbol"] not in (
            "sh_ipc_get_shm", "sh_register_recv_notifier", "sh_unregister_recv_notifier",
            "ffa_driver_register", "ffa_driver_unregister",
        )
    ]

    (report_dir / "k65b-b3a-unified-b1b2b3a-pool-audit.json").write_text(
        json.dumps(comb_summary, indent=2) + "\n", encoding="utf-8"
    )
    print(
        f"[POOL-368-UNIFIED-B1+B2+B3A] count=113 ext={comb_summary['external_unique_stock_modules']} "
        f"collisions={comb_summary['export_collision_count']} "
        f"internal_crc_before={len(before_mismatches)} -> after={comb_summary['internal_versions_crc_mismatch_count']} "
        f"relinked={len(relinked_set)} "
        f"ext_exact={comb_summary['external_exact_crc_match']}/{comb_summary['external_consumed_symbols_total']} "
        f"ext_delta={comb_summary['external_closed_struct_crc_delta']} "
        f"ext_miss={comb_summary['external_closed_source_missing_exports']} "
        f"alias_diffs={comb_summary['of_alias_diff_count']} "
        f"shared_kcfi={comb_summary['total_shared_kcfi_typeids']} "
        f"kcfi_mism={comb_summary['total_kcfi_typeid_mismatches']} "
        f"k6_shub_ok={comb_summary['k6_shub_relink_verification']['all_passed']} "
        f"k4_mitee_ok={k4_mitee_info['all_passed']} "
        f"closed_only_deltas={len(comb_summary['true_closed_source_ext_deltas_after_k4_k6_relink'])}"
    )
    return comb_summary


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
    for ko_name in ALL_BATCH3A_KOS:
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

    kcfi_cmd = [
        sys.executable, "-B", args.kcfi_gate,
        "--vmlinux", args.vmlinux,
        "--expect-this-module-size", "0x680",
    ]
    for k in ALL_BATCH3A_KOS:
        kcfi_cmd += ["--ko", str(no_dir / k)]
    kg = subprocess.run(kcfi_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    abi_rc = {}
    for label, ksv, esv in [("k1", args.our_symvers, merged_extra), ("pure", args.pure_symvers, pure_extra)]:
        ar = subprocess.run(
            [sys.executable, "-B", args.abi_gate,
             "--moddir", str(no_dir),
             "--our-symvers", ksv,
             "--extra-symvers", str(esv),
             "--expect-vermagic", EXPECT_VERMAGIC],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        abi_rc[label] = ar.returncode

    if kg.returncode != 0 or abi_rc["k1"] != 0 or abi_rc["pure"] != 0:
        raise SystemExit(f"BTF-stripped gate failed: kcfi={kg.returncode} abi={abi_rc}")

    return {
        "module_count": len(ALL_BATCH3A_KOS),
        "total_with_btf_bytes": tot_with,
        "total_without_btf_bytes": tot_no,
        "total_btf_saved_bytes": tot_with - tot_no,
        "total_btf_saved_pct": round((tot_with - tot_no) * 100.0 / tot_with, 2) if tot_with else 0.0,
        "total_os4_bytes": tot_os4,
        "kcfi_gate_rc_without_btf": kg.returncode,
        "abi_gate_rc_without_btf": abi_rc,
        "compatibility_note": (
            "Removing .BTF and .BTF.base preserves ELF relocations, __versions CRCs, "
            "__kcfi_typeid_* ABS symbols, and vermagic while avoiding split-BTF base ID "
            "mismatches across non-same-tree vmlinux builds (trade-off: disables fentry/fexit BTF)."
        ),
        "modules": rows,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Clean R1==R2 builder & L2 gate for K-6.5b-Batch3A.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--ksrc", required=True)
    ap.add_argument("--k2-ws", required=True)
    ap.add_argument("--kbuild-out", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--our-symvers", required=True)
    ap.add_argument("--pure-symvers", required=True)
    ap.add_argument("--vendor-symvers", required=True)
    ap.add_argument("--batch1-symvers", default="")
    ap.add_argument("--batch1-kos", default="")
    ap.add_argument("--batch2-symvers", default="")
    ap.add_argument("--batch2-kos", default="")
    ap.add_argument("--kcfi-gate", required=True)
    ap.add_argument("--abi-gate", required=True)
    ap.add_argument("--vendor-dlkm", required=True)
    ap.add_argument("--vendor-boot", required=True)
    ap.add_argument("--system-dlkm", required=True)
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--report-dir", required=True)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 16)
    ap.add_argument("--repro", action="store_true")
    ap.add_argument("--build-qemu-tests", action="store_true")
    ap.add_argument("--skip-contracts", action="store_true")
    ap.add_argument("--strip-btf", action="store_true")
    ap.add_argument("--btf-compare", action="store_true")
    ap.add_argument("--unified-b1b2b3a", action="store_true")
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    ksrc = Path(args.ksrc).resolve()
    k2_ws = Path(args.k2_ws).resolve()
    kout = Path(args.kbuild_out).resolve()
    clang_bin = Path(args.clang_bin).resolve()
    work_dir = Path(args.work_dir).resolve()
    report_dir = Path(args.report_dir).resolve()
    report_dir.mkdir(parents=True, exist_ok=True)
    env = make_env(clang_bin, work_dir / "tmp")

    # Keep llvm-strip basename intact (do not resolve symlink to llvm-objcopy)
    llvm_strip = Path(os.path.abspath(str(clang_bin / "llvm-strip")))
    llvm_readelf = Path(os.path.abspath(str(clang_bin / "llvm-readelf")))
    vendor_symvers = Path(args.vendor_symvers).resolve()
    b1_symvers = Path(args.batch1_symvers).resolve() if args.batch1_symvers else None
    b2_symvers = Path(args.batch2_symvers).resolve() if args.batch2_symvers else None

    if not args.skip_contracts:
        contract_script = repo / "scripts/check_k65b_b3a_contracts.py"
        if not contract_script.is_file():
            raise SystemExit(f"Missing contract script: {contract_script}")
        c_json = report_dir / "k65b-b3a-contracts.json"
        c_res = subprocess.run(
            [sys.executable, "-B", str(contract_script),
             "--repo-root", str(repo), "--self-test", "--json", str(c_json)],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        print(c_res.stdout.strip())
        if c_res.returncode != 0:
            raise SystemExit("Static contract gate failed")

    # Clean R1
    canon_stage = work_dir / "pass_stage"
    r1_saved = work_dir / "pass_r1"
    if r1_saved.exists():
        shutil.rmtree(r1_saved)
    _r1s, _r1u, r1_exp, r1_meta = build_single_pass(
        "R1", repo, ksrc, k2_ws, kout, vendor_symvers, b1_symvers, b2_symvers,
        canon_stage, args.jobs, env, llvm_strip, llvm_readelf,
        build_qemu_tests=args.build_qemu_tests,
        strip_btf=args.strip_btf,
    )
    r1_saved.mkdir(parents=True)
    shutil.copytree(canon_stage / "k65b_b3a_kos", r1_saved / "k65b_b3a_kos")
    shutil.copytree(canon_stage / "unstripped", r1_saved / "unstripped")
    shutil.copy2(canon_stage / "merged_extra.symvers", r1_saved / "merged_extra.symvers")
    shutil.copy2(canon_stage / "batch3a.symvers", r1_saved / "batch3a.symvers")
    if (canon_stage / "qemu_test_kos").is_dir():
        shutil.copytree(canon_stage / "qemu_test_kos", r1_saved / "qemu_test_kos")

    r1_s = {k: r1_saved / "k65b_b3a_kos" / k for k in ALL_BATCH3A_KOS}
    r1_u = {k: r1_saved / "unstripped" / k for k in ALL_BATCH3A_KOS}
    r1_sha_s = {k: sha256_file(p) for k, p in sorted(r1_s.items())}
    r1_sha_u = {k: sha256_file(p) for k, p in sorted(r1_u.items())}

    repro_report = {"ran": False, "all_stripped_equal": None, "all_unstripped_equal": None, "modules": {}}
    if args.repro:
        shutil.rmtree(canon_stage)
        r2_s, r2_u, _r2_exp, _r2_meta = build_single_pass(
            "R2", repo, ksrc, k2_ws, kout, vendor_symvers, b1_symvers, b2_symvers,
            canon_stage, args.jobs, env, llvm_strip, llvm_readelf,
            build_qemu_tests=False,
            strip_btf=args.strip_btf,
        )
        r2_sha_s = {k: sha256_file(p) for k, p in sorted(r2_s.items())}
        r2_sha_u = {k: sha256_file(p) for k, p in sorted(r2_u.items())}
        mism_s = [k for k in ALL_BATCH3A_KOS if r1_sha_s[k] != r2_sha_s[k]]
        mism_u = [k for k in ALL_BATCH3A_KOS if r1_sha_u[k] != r2_sha_u[k]]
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
                for k in ALL_BATCH3A_KOS
            },
        }
        print(f"[REPRO] stripped_equal={repro_report['all_stripped_equal']} unstripped_equal={repro_report['all_unstripped_equal']}")
        if mism_s or mism_u:
            raise SystemExit(f"Determinism R1!=R2 mismatch: stripped={mism_s} unstripped={mism_u}")

    # KCFI gate on all 55 stripped .ko
    kcfi_json = report_dir / "k65b-b3a-kcfi-gate.json"
    kcfi_cmd = [
        sys.executable, "-B", args.kcfi_gate,
        "--vmlinux", args.vmlinux,
        "--expect-this-module-size", "0x680",
        "--json", str(kcfi_json),
    ]
    for k in ALL_BATCH3A_KOS:
        kcfi_cmd += ["--ko", str(r1_s[k])]
    kg = subprocess.run(kcfi_cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print("=== KCFI GATE ===")
    print(kg.stdout.strip())
    if kg.returncode != 0:
        raise SystemExit("kcfi-ko-gate.py failed")

    # Dual abi-gate (k1 + pure)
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
        out_j = report_dir / f"k65b-b3a-abi-{label}.json"
        ar = subprocess.run(
            [sys.executable, "-B", args.abi_gate,
             "--moddir", str(r1_saved / "k65b_b3a_kos"),
             "--our-symvers", kern_sv,
             "--extra-symvers", str(ext_sv),
             "--expect-vermagic", EXPECT_VERMAGIC,
             "--json", str(out_j)],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        print(f"=== ABI GATE ({label}) rc={ar.returncode} ===")
        print(ar.stdout.strip())
        abi_results[label] = {"rc": ar.returncode, "json": out_j.name}
        if ar.returncode != 0:
            raise SystemExit(f"abi-gate ({label}) failed")

    # Standalone Batch3A 368-module pool audit
    os4_vs = parse_symvers(vendor_symvers)
    part_roots = [
        ("system_dlkm", Path(args.system_dlkm).resolve()),
        ("vendor_boot", Path(args.vendor_boot).resolve()),
        ("vendor_dlkm", Path(args.vendor_dlkm).resolve()),
    ]
    pool_summary, per_mod = audit_368_pool(
        llvm_readelf, r1_exp, os4_vs, part_roots, r1_s, ALL_BATCH3A_KOS, "batch3a_modules_count"
    )
    (report_dir / "k65b-b3a-stock-pool-audit.json").write_text(
        json.dumps(pool_summary, indent=2) + "\n", encoding="utf-8"
    )
    print(
        f"[POOL-368-B3A] unique={pool_summary['unique_stock_modules_total']} "
        f"ext={pool_summary['external_unique_stock_modules']} "
        f"collisions={pool_summary['export_collision_count']} "
        f"internal_crc_mism={pool_summary['internal_versions_crc_mismatch_count']} "
        f"ext_exact={pool_summary['external_exact_crc_match']}/{pool_summary['external_consumed_symbols_total']} "
        f"ext_delta={pool_summary['external_closed_struct_crc_delta']} "
        f"ext_miss={pool_summary['external_closed_source_missing_exports']} "
        f"alias_diffs={pool_summary['of_alias_diff_count']} "
        f"shared_kcfi={pool_summary['total_shared_kcfi_typeids']} "
        f"kcfi_mism={pool_summary['total_kcfi_typeid_mismatches']}"
    )
    if pool_summary["export_collision_count"] != 0:
        raise SystemExit("Export collision detected against OS4 stock pool!")
    if pool_summary["internal_versions_crc_mismatch_count"] != 0:
        raise SystemExit(f"Internal Batch3A CRC mismatch: {pool_summary['internal_versions_crc_mismatches']}")
    if pool_summary["total_kcfi_typeid_mismatches"] != 0:
        raise SystemExit("Shared KCFI typeid mismatch detected against OS4 stock pool!")

    # Unified B1 + B2 + B3A topological verification
    unified_summary = None
    if args.unified_b1b2b3a:
        if not (b1_symvers and b1_symvers.is_file() and args.batch1_kos and b2_symvers and b2_symvers.is_file() and args.batch2_kos):
            raise SystemExit("--unified-b1b2b3a requires --batch1-{symvers,kos} and --batch2-{symvers,kos}")
        unified_summary = run_unified_b1b2b3a_verification(
            repo, ksrc, k2_ws, kout, work_dir, report_dir, vendor_symvers,
            b1_symvers, Path(args.batch1_kos).resolve(),
            b2_symvers, Path(args.batch2_kos).resolve(),
            r1_exp, r1_s, part_roots, args, env, llvm_strip, llvm_readelf,
        )

    # BTF strip comparison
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

    # Per-subgroup reports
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

    shutil.copy2(r1_saved / "batch3a.symvers", report_dir / "batch3a.symvers")
    dst_kos = report_dir / "k65b_b3a_kos"
    if dst_kos.exists():
        shutil.rmtree(dst_kos)
    shutil.copytree(r1_saved / "k65b_b3a_kos", dst_kos)

    summary = {
        "batch": "K-6.5b-Batch3A",
        "kernel_target": "6.18.32-4k",
        "strip_btf": bool(args.strip_btf),
        "module_count": len(ALL_BATCH3A_KOS),
        "unit_count": len(r1_meta["units"]),
        "warnings_total": 0,
        "total_exports": len(r1_exp),
        "total_exports_exact_crc_vs_os4": sum(per_mod[k]["export_exact_crc_count"] for k in ALL_BATCH3A_KOS),
        "total_exports_delta_crc_vs_os4": sum(per_mod[k]["export_delta_crc_count"] for k in ALL_BATCH3A_KOS),
        "total_exports_extra_vs_os4": sum(per_mod[k]["export_extra_count"] for k in ALL_BATCH3A_KOS),
        "repro_r1_eq_r2": repro_report,
        "abi_gates": abi_results,
        "kcfi_gate_passed": True,
        "pool_368_b3a_summary": {
            k: v for k, v in pool_summary.items() if k not in ("exact_consumed_list",)
        },
        "pool_368_unified_b1b2b3a_summary": (
            {k: v for k, v in unified_summary.items() if k not in ("exact_consumed_list",)}
            if unified_summary else None
        ),
        "btf_strip_summary": (
            {k: v for k, v in btf_report.items() if k != "modules"}
            if btf_report else None
        ),
        "r1_meta": r1_meta,
    }
    (report_dir / "batch3a-summary.json").write_text(
        json.dumps(summary, indent=2) + "\n", encoding="utf-8"
    )
    print(
        f"[PASS] K-6.5b-Batch3A complete: {len(ALL_BATCH3A_KOS)}/55 modules, 0 warnings, "
        f"exports={len(r1_exp)} (exact={summary['total_exports_exact_crc_vs_os4']}, "
        f"delta={summary['total_exports_delta_crc_vs_os4']}, extra={summary['total_exports_extra_vs_os4']})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
