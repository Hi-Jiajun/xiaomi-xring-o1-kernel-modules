#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Generate machine-readable K-6.5b remaining module inventory & dependency DAG
against the full 3-partition OS4.0.5.0 kernel module pool (368 unique modules).

100% pure offline offline. All host paths are passed via CLI arguments.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

sys.dont_write_bytecode = True

COMPLETED_K3 = {
    "dsu_pmu", "l3_lp_ctrl", "securelib", "wlan_drv_gen4m_eap_6639",
    "xr_cpuidle", "xr_pm_comm", "xr_timestamp", "xr_vote_mng",
    "xring_amu", "xring_mpam", "xring_sys_pm",
}
COMPLETED_K4 = {
    "mitee", "mitee_dynamic_secmem", "xr_mem_s1", "xr_ufs",
}
COMPLETED_K5 = {
    "xring_audio_asoc", "xring_audio_hw_third",
    "xring_vdec", "xring_venc", "xring_vpu_memmap",
}
COMPLETED_K6 = {
    "mi_thermal_interface", "npu_freq_drv", "ps5169", "redriver",
    "shub_app_router", "shub_boot_prepare", "shub_sensor", "xr_firq",
    "xring-ade", "xring-drm", "xring-hpc", "xring_usb",
    "xring_usb_repeater", "xrse",
}
COMPLETED_ALL = {
    **{m: "K-3" for m in COMPLETED_K3},
    **{m: "K-4" for m in COMPLETED_K4},
    **{m: "K-5" for m in COMPLETED_K5},
    **{m: "K-6" for m in COMPLETED_K6},
}

BATCH1_GPU = {
    "xr_gpufreq", "xr_dynamic_governor", "gpufreq_cdev",
    "gpu_hotplug_cdev", "mali_kbase",
}
BATCH1_CONN = {
    "xr_doze", "shub_conn_ipc_if", "connfem", "conninfra",
    "wmt_chrdev_wifi_connac3", "wlan_page_pool", "btmtk_uart_unify",
}
BATCH1_ISP = {
    "xrisp_wl28661d", "xrisp_wl28681c", "cameralog", "vi5301", "xr_isp",
}
BATCH1_ALL = {
    **{m: "GPU" for m in BATCH1_GPU},
    **{m: "Connectivity_BT" for m in BATCH1_CONN},
    **{m: "ISP_Camera" for m in BATCH1_ISP},
}

BATCH2_MODEM = {
    "pcie_xring", "gpio_sap_ctrl", "wwan_gpio_pwrctl",
    "mtk_pcie_wwan", "timesync_eap",
}
BATCH2_PERIPH = {
    "gps_scp", "mi_fp", "xiaomi_touch_dijun",
    "shub_ipc_drv", "shub_dfx", "shub_boot", "shub_direct_channel",
    "nfc_i2c", "nfc_ese", "uwb-sr200", "ir_spi",
}
BATCH2_SOC = {
    "atf_shmem", "efuse", "xr_nv", "xr_hwspinlock", "xr_ipc",
    "xr-spmi-controller", "xr-pmic-spmi", "xr_pmic", "xr_ip_reset",
    "perf-actuator", "flowctrl", "flowctrl_vote", "dse",
    "xr_regulator", "xr-clk", "media-dvfs", "peri-dvfs",
    "xr_ddr", "l3_devfreq", "xring_avs", "xr_cpufreq",
    "cpu_stats", "dvfs-gov", "npu_freq_qos", "xring_thermal",
}
BATCH2_ALL = {
    **{m: "Modem_PCIe" for m in BATCH2_MODEM},
    **{m: "Periph_GPS_Touch_FP_SHUB" for m in BATCH2_PERIPH},
    **{m: "SoC_Clk_Power_DDR_Thermal" for m in BATCH2_SOC},
}

# Explicitly deferred out of Batch2 into Batch3 with engineering rationale
DEFERRED_TO_BATCH3_NOTES: dict[str, str] = {
    "touch_boost": "coupled to sched-walt Android-15 walt.h (WALT_NR_CPUS/MAX_CLUSTERS/set_next_entity) and closed os_cpu_* symbols",
    "cpufreq_xres": "coupled to sched-walt Android-15 walt.h and closed os_cpu_plat_common/os_cpu_vip_sched",
    "synaptics_tcm2": "large touch IC panel driver scheduled after xiaomi_touch_dijun core (ported in Batch3A)",
    "fts_touch_spi": "secondary touch IC SPI driver scheduled in Batch3 (ported in Batch3A)",
}

BATCH3A_TOUCH_TEE_HPC = {
    "tui", "synaptics_tcm2", "fts_touch_spi",
    "xr_ffa-module", "xrsp_driver", "xring_trng", "fbe",
    "rpmsg_ns", "virtio_rpmsg_bus",
    "hpc_mbox", "hpc_mem", "hpc_rpmsg", "hpc_cdev",
    "hpc_mitee_crypto", "hpc_xrp_task", "hpc_xrp_hw_boot",
}
BATCH3A_POWER_USB = {
    "mca_workqueue", "external_tcpc", "tcpc_sc2150", "tcpc_sc660x",
    "subpmic_sc6601a", "fsa4480-i2c", "xm_power",
    "xring_usb_reset", "xring_usb_phy", "xring_usb_adsp_stub",
    "xring_usb_rndis",
}
BATCH3A_SOC_BUS_DFX = {
    "ab_slot_bootable_ctrl", "apb_timer", "dw_apb_rtc", "dw_wdt",
    "pinctrl-xr", "xr_spi_mmio", "xring_i2c", "i2c_dev", "xr_uart",
    "xring_axi_dmac", "xring-noc", "xring-ocm", "gic_routing",
    "xring_ras", "tango32", "kmod_protect", "xr_dfx",
    "xr_bootup_stage1", "xr_bootup_stage2",
    "xr_bootup_track_stage1", "xr_bootup_track_stage2",
    "dmd", "lp-dfx", "xr_vh_printk",
    "bootinfo", "boottime", "dump_display", "hardwareinfo",
}
BATCH3A_ALL = {
    **{m: "Touch_TEE_HPC" for m in BATCH3A_TOUCH_TEE_HPC},
    **{m: "Power_PD_USB" for m in BATCH3A_POWER_USB},
    **{m: "SoC_Bus_DFX" for m in BATCH3A_SOC_BUS_DFX},
}

BATCH3B_MM_STORAGE_SMMU = {
    "hwid", "dynamic_readahead", "xr_rpmb",
    "mi_memory", "mi_mempool", "xring_smmu",
}
BATCH3B_MILLET_MIEV_NET_USB = {
    "miev", "migt",
    "millet", "binder_gki", "millet_binder", "millet_hs",
    "millet_oem_cgroup", "millet_pkg", "millet_sig",
    "ftun", "miicmpfilter", "minet", "sla",
    "xm_usb_pri_interface",
}
BATCH3B_MCA_CORE_POWER = {
    "mca_platform_base", "mca_sysfs", "mca_event", "mca_log",
    "mca_parse_dts", "mca_hwid", "mca_common",
    "mca_business_misc_comp", "mca_strategy_class",
    "mca_protocol_class", "mca_protocol_qc_class",
    "mca_platform_subpmic_cid_class", "mca_charge_interface",
    "mca_xring_panel", "mca_platform_bc12_class",
    "mca_platform_loadsw_class", "hl7603", "subpmic_sc6601a_cid",
}
BATCH3B_ALL = {
    **{m: "Memory_Storage_SMMU" for m in BATCH3B_MM_STORAGE_SMMU},
    **{m: "Millet_Miev_Net_USB" for m in BATCH3B_MILLET_MIEV_NET_USB},
    **{m: "MCA_Core_Power" for m in BATCH3B_MCA_CORE_POWER},
}

BATCH3C_MCA_CLASSES = {
    "mca_platform_buckchg_class", "mca_platform_cp_class",
    "mca_platform_fg_ic_ops", "mca_platform_wireless_class",
    "mca_strategy_fg_class",
}
BATCH3C_MCA_PROTOCOL_USB = {
    "mca_charge_mievent", "charger_partition",
    "mca_protocol_pd_class", "mca_xring_usb",
    "ex_pd_protocol", "protocol_pd_manager", "mca_pd_auth",
}
BATCH3C_MCA_HW_IC = {
    "sc8510", "sc8577", "sc8581", "bq27z561",
    "nuvolta_1652", "sc96231_comp", "sc9625_comp",
    "subpmic_sc6601a_driver",
}
BATCH3C_MCA_POGO = {
    "xm_utils", "nanosic_platform", "xm_charger", "xm_battmngr_init",
}
BATCH3C_MCA_STRATEGY_BIZ = {
    "mca_bmd", "mca_connector_antiburn", "mca_ibat_ocp_monitor",
    "mca_lpd_detect", "mca_path_control", "mca_vbat_ovp_monitor",
    "mca_smart_charge",
    "mca_basic_wireless", "mca_quick_wireless", "mca_wireless_revchg",
    "mca_buckchg_jeita", "mca_charger_thermal",
    "mca_strategy_buckchg", "mca_strategy_quickchg",
    "mca_strategy_fg_comp",
    "mca_business_battery_comp", "mca_business_charger_comp",
    "mca_subpmic_sysfs", "mca_xring_o1_sysfs",
}
BATCH3C_GKI618_DFX = {
    "xr_kdump", "xr_minidump",
}
BATCH3C_ALL = {
    **{m: "MCA_Classes" for m in BATCH3C_MCA_CLASSES},
    **{m: "MCA_Protocol_USB" for m in BATCH3C_MCA_PROTOCOL_USB},
    **{m: "MCA_HW_IC" for m in BATCH3C_MCA_HW_IC},
    **{m: "MCA_Pogo_Battmngr" for m in BATCH3C_MCA_POGO},
    **{m: "MCA_Strategy_Biz_Monitor" for m in BATCH3C_MCA_STRATEGY_BIZ},
    **{m: "GKI618_DFX" for m in BATCH3C_GKI618_DFX},
}

BATCH3D_UPSTREAM_USB = {
    "cfg80211", "drm_display_helper",
    "xring-dwc3", "xring-xhci-hcd",
}
BATCH3D_REPO_UNBLOCKED = {
    "sched-penalty", "xring_usb_adsp_v1",
}
BATCH3D_PLAT_CORE = {
    "os_cpu_plat_common", "os_cpu_vip_sched",
}
BATCH3D_CLEANROOM_DFX = {
    "xr_ip_freq_trace", "fault_report", "mi_wq_dynamic_priority",
    "mem_fault_events", "mtdoops", "mi_rss_monitor",
}
BATCH3D_ALL = {
    **{m: "Upstream_618_USB_DRM_WiFi" for m in BATCH3D_UPSTREAM_USB},
    **{m: "Repo_Unblocked_618" for m in BATCH3D_REPO_UNBLOCKED},
    **{m: "Platform_Sched_Common" for m in BATCH3D_PLAT_CORE},
    **{m: "CleanRoom_DFX_Mem_WQ" for m in BATCH3D_CLEANROOM_DFX},
}

DEFERRED_TO_BATCH3_REST_WALT = {
    "cpq", "cpufreq_xres", "sched-walt", "touch_boost",
}
DEFERRED_TO_BATCH3_REST_618_API = {
    "xring_pwm": "GKI 6.18.32 symbol list trimmed pwmchip_alloc/devm_pwmchip_alloc and drivers/pwm/core.c rejects !chip->uses_pwmchip_alloc with static pwm_class; base.dts status=disabled",
    "xr_zram": "Superseded by K-1 built-in CONFIG_ZRAM=y + CONFIG_ZRAM_BACKEND_LZ4P=y; OS2 zcomp depends on removed crypto_alloc_comp/linux/zpool.h",
}
DEFERRED_TO_BATCH3_REST_FW = {
    "ufs_ffu": "OS2 sibling source targets UFS 2.2 without mi_ufshcd.h or firmware headers; OS4 ufs_ffu.ko embeds 6.1 MB closed UFS 4.1 firmware blob",
}
DEFERRED_TO_BATCH3_REST_MCA_HDR: set[str] = set()
DEFERRED_TO_BATCH3_REST_NOTES: dict[str, str] = {
    **{m: "coupled to Android 15 sched-walt walt.h and closed os_cpu_* symbols" for m in sorted(DEFERRED_TO_BATCH3_REST_WALT)},
    **DEFERRED_TO_BATCH3_REST_618_API,
    **DEFERRED_TO_BATCH3_REST_FW,
}

# Verified non-literal source path overrides inside repository
EXPLICIT_SOURCE_MAP: dict[str, str] = {
    "btmtk_uart_unify": "xring-modules/drivers/connectivity/bt/linux_v2",
    "cameralog": "xring-modules/drivers/camera/cam_sky",
    "vi5301": "xring-modules/drivers/camera/cam_tof/vi5301",
    "xr_isp": "xring-modules/drivers/camera",
    "xrisp_wl28661d": "xring-modules/drivers/camera/cam_sensor_pm/wl28661d",
    "xrisp_wl28681c": "xring-modules/drivers/camera/cam_sensor_pm/wl28681c",
    "wmt_chrdev_wifi_connac3": "xring-modules/drivers/connectivity/wlan/adaptor",
    "wlan_page_pool": "xring-modules/drivers/connectivity/wlan/adaptor/wlan_page_pool",
    "mali_kbase": "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0",
    "xr_gpufreq": "xring-modules/drivers/gpufreq",
    "xr_dynamic_governor": "xring-modules/drivers/gpufreq",
    "gpufreq_cdev": "xring-modules/drivers/thermal",
    "gpu_hotplug_cdev": "xring-modules/drivers/thermal",
    "xr_doze": "xring-modules/drivers/doze",
    "shub_conn_ipc_if": "xring-modules/drivers/sensorhub/connectivity",
    "connfem": "xring-modules/drivers/connectivity/connfem",
    "conninfra": "xring-modules/drivers/connectivity/conninfra",
    "gps_scp": "xring-modules/drivers/modem/mediatek/gps_mi",
    "mtk_pcie_wwan": "xring-modules/drivers/modem/mediatek/wwan/tmi/common",
    "wwan_gpio_pwrctl": "xring-modules/drivers/modem/mediatek/wwan/pwrctl/common",
    "gpio_sap_ctrl": "xring-modules/drivers/modem/mediatek/gpio_sap_ctrl",
    "timesync_eap": "xring-modules/drivers/modem/mediatek/timesync_eap",
    "pcie_xring": "xring-modules/drivers/pci",
    "mi_fp": "xiaomi-modules/fingerprint/mi_fp",
    "xiaomi_touch_dijun": "xiaomi-modules/touch_driver/o2s",
    "ir_spi": "xiaomi-modules/consumerir",
    "shub_ipc_drv": "xring-modules/drivers/sensorhub/ipc",
    "shub_dfx": "xring-modules/drivers/sensorhub/dfx",
    "shub_boot": "xring-modules/drivers/sensorhub/boot",
    "shub_direct_channel": "xring-modules/drivers/sensorhub/framework/direct_channel",
    "nfc_i2c": "xring-modules/drivers/nfc-mi",
    "nfc_ese": "xring-modules/drivers/nfc_ese",
    "uwb-sr200": "xring-modules/drivers/uwb_sr200",
    "hwid": "sibling-recovered/vili-r-oss/drivers/misc",
    "xr_hwspinlock": "xring-modules/drivers/hwspinlock",
    "ufs_ffu": "sibling-recovered/erhu-w-oss/drivers/scsi/mi_ufs/mi_ffu",
    "xring_usb_adsp_v1": "xring-modules/drivers/usb/adsp",
    "xm_usb_pri_interface": "sibling-recovered/shuntian-x-oss/drivers/usb/gadget/function",
    "millet": "xring-modules/drivers/mihw/millet",
    "mca_event": "xiaomi-modules/mca/mca_common",
    "mca_parse_dts": "xiaomi-modules/mca/mca_common",
    "mca_sysfs": "xiaomi-modules/mca/mca_common",
    "mca_strategy_fg_class": "xiaomi-modules/mca/mca_strategy/strategy_fg",
    "mca_strategy_fg_comp": "xiaomi-modules/mca/mca_strategy/strategy_fg",
    "mca_xring_o1_sysfs": "xiaomi-modules/mca/mca_platform_sysfs",
    "wlan_drv_gen4m_eap_6639": "xring-modules/drivers/connectivity/wlan/core/gen4m",
    "xring_audio_asoc": "xring-modules/drivers/audio/asoc",
    "xring_audio_hw_third": "xring-modules/drivers/audio/asoc/codec",
    "xring_vdec": "xring-modules/drivers/video/vdec",
    "xring_venc": "xring-modules/drivers/video/venc",
    "xring_vpu_memmap": "xring-modules/drivers/video/vpu_memmap",
    "xring-drm": "xring-modules/drivers/display/dpu",
    "xring-ade": "xring-modules/drivers/display/ade",
    "xring-hpc": "xring-modules/drivers/hpc/hrp",
    "npu_freq_drv": "xring-modules/drivers/npu/freq",
    "xr_ufs": "xring-modules/drivers/ufs",
    "xr_mem_s1": "xring-modules/drivers/mem_adapter",
    "mitee": "xring-modules/drivers/tee/mitee",
    "os_cpu_plat_common": "xring-modules/drivers/cpu_sched/xiaomi_sched",
    "os_cpu_vip_sched": "xring-modules/drivers/cpu_sched/xiaomi_sched",
    "xr_ip_freq_trace": "xring-modules/drivers/clk",
    "fault_report": "xiaomi-modules/vendor_stability/fault_report",
    "mi_wq_dynamic_priority": "xiaomi-modules/mi_wq_dynamic_priority",
    "mem_fault_events": "xiaomi-modules/mi_memory/mem_fault_events",
    "mtdoops": "xiaomi-modules/vendor_stability/mtd",
    "mi_rss_monitor": "xiaomi-modules/mi_memory/mi_rss_monitor",
    "sched-penalty": "xring-modules/drivers/cpu_sched/walt",
    "xring-dwc3": "kernel-patches/6.18.32/0003-usb-xring-dwc3-module.patch",
    "xring-xhci-hcd": "kernel-patches/6.18.32/0004-usb-xring-xhci-hcd-module.patch",
}

LINUX_UPSTREAM_CANDIDATES = {
    "dw_mmc", "dw_mmc-pltfm", "nvmem_qfprom", "spidev", "goodix_ts",
    "leds-gpio", "gpio-keys", "pwm-regulator", "i2c-dev",
    "snd-soc-dummy", "pl022", "spi-pl022", "amba-pl011",
    "arm-smmu-v3", "arm_dsu_pmu", "arm_spe_pmu", "phy-generic",
    "typec", "tcpm", "ucsi", "cros_ec", "rtc-pl031",
}

BATCH2_PRIORITY_PREFIXES = (
    "xr-clk", "xr_clk", "xring-clk", "xring_clk",
    "xr_pinctrl", "xring-pinctrl", "pinctrl", "xr_gpio", "gpio",
    "xr_pmic", "pmic", "regulator", "xr_reg",
    "xr_ipc", "xring_ipc", "ipc", "mbox", "xr_mbox", "xr_rproc",
    "xring-smmu", "xring_smmu", "smmu", "iommu", "xr_dma", "dma",
    "xr_i2c", "i2c", "xr_spi", "spi", "xr_uart", "uart", "xr_pwm", "pwm",
    "xr_pcie", "pcie", "xr_phy", "phy", "ufs", "xr_reset", "reset",
    "xr_wdt", "wdt", "watchdog", "xr_rtc", "rtc", "xr_efuse", "efuse",
    "xr_hwspinlock", "hwspinlock", "xr_thermal", "xring_thermal",
    "xr_cpufreq", "cpufreq", "xring_cpufreq", "ddrfreq", "ddr",
    "perf-actuator", "perf_actuator", "mdr", "xring_mdr", "xr_mdr",
    "hwid", "noc", "xring_noc", "xr_noc", "mca_", "subpmic", "sc85",
    "sc96", "bq", "tcpc", "nu", "pd_", "xm_usb", "charger", "battery",
)


def scan_repo_kbuilds(repo: Path) -> dict[str, list[str]]:
    """Index module target stems declared in Kbuild/Makefile across repo."""
    targets: dict[str, list[str]] = defaultdict(list)
    rx_obj = re.compile(r"obj-(?:\$\([^)]*\)|[^\s:+?]*)\s*[:+?]?=\s*([^\n#]+)")
    rx_modvar = re.compile(r"^\s*(?:MODULE_NAME|MOD_NAME|XRISP|CAMERA_LOG)\s*[:?]?=\s*([A-Za-z0-9_.-]+)", re.M)
    scan_roots = ["xring-modules", "xiaomi-modules", "graphics", "sibling-recovered"]
    for sr in scan_roots:
        base = repo / sr
        if not base.is_dir():
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = sorted(d for d in dirnames if d not in {".git", ".build_tmp", "__pycache__"})
            for fn in sorted(filenames):
                if fn not in {"Kbuild", "Makefile"} and not fn.startswith("Kbuild."):
                    continue
                p = Path(dirpath) / fn
                rel_dir = str(p.parent.relative_to(repo))
                txt = p.read_text(encoding="utf-8", errors="replace")
                vars_found = rx_modvar.findall(txt)
                for v in vars_found:
                    if not v.startswith("$"):
                        targets[v].append(rel_dir)
                for m in rx_obj.finditer(txt):
                    for tok in m.group(1).split():
                        if tok.endswith(".o") and "$(" not in tok:
                            stem = tok[:-2].split("/")[-1]
                            targets[stem].append(rel_dir)
    # Deduplicate lists preserving sorted order
    return {k: sorted(set(v)) for k, v in targets.items()}


def scan_kernel_upstream(ksrc: Path) -> dict[str, str]:
    """Index simple obj- targets in Linux 6.18.32 kernel source tree."""
    out: dict[str, str] = {}
    if not ksrc or not ksrc.is_dir():
        return out
    rx_obj = re.compile(r"obj-(?:\$\([^)]*\)|[^\s:+?]*)\s*[:+?]?=\s*([^\n#]+)")
    for sub in ("drivers", "sound", "net", "fs", "crypto", "lib"):
        base = ksrc / sub
        if not base.is_dir():
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = [d for d in dirnames if d not in {".git", "__pycache__"}]
            if "Makefile" not in filenames:
                continue
            p = Path(dirpath) / "Makefile"
            txt = p.read_text(encoding="utf-8", errors="replace")
            for m in rx_obj.finditer(txt):
                for tok in m.group(1).split():
                    if tok.endswith(".o") and "$(" not in tok:
                        stem = tok[:-2].split("/")[-1]
                        if stem not in out:
                            out[stem] = str(p.parent.relative_to(ksrc))
    return out


def read_ko_elf(readelf: str, ko_path: Path) -> tuple[list[str], list[str], list[str]]:
    """Return (exports, undefined_syms, depends_modinfo)."""
    exports: set[str] = set()
    undefs: set[str] = set()
    depends: list[str] = []
    out = subprocess.check_output([readelf, "-sW", str(ko_path)], text=True, errors="replace")
    for ln in out.splitlines():
        ps = ln.split()
        if len(ps) < 8:
            continue
        ndx, name = ps[6], ps[7]
        if ndx == "UND":
            if not name.startswith("__kcfi_typeid_"):
                undefs.add(name)
        elif name.startswith("__ksymtab_"):
            sym = name[len("__ksymtab_"):]
            if sym and not sym.startswith("_"):
                exports.add(sym)
            elif sym:
                exports.add(sym)
    mi = subprocess.run(
        [readelf, "-p", ".modinfo", str(ko_path)],
        stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, errors="replace",
    ).stdout
    for ln in mi.splitlines():
        m = re.search(r"depends=([^\s]*)", ln)
        if m and m.group(1):
            for dep in m.group(1).split(","):
                dep = dep.strip()
                if dep and dep not in depends:
                    depends.append(dep)
    return sorted(exports), sorted(undefs), sorted(depends)


def match_source(stem: str, kbuild_idx: dict[str, list[str]], repo: Path) -> tuple[str | None, str]:
    if stem in EXPLICIT_SOURCE_MAP and (repo / EXPLICIT_SOURCE_MAP[stem]).exists():
        return EXPLICIT_SOURCE_MAP[stem], "explicit_verified"
    alt_under = stem.replace("-", "_")
    alt_dash = stem.replace("_", "-")
    for key in (stem, alt_under, alt_dash):
        if key in kbuild_idx:
            return kbuild_idx[key][0], "kbuild_target"
    return None, "none"


def compute_topo_depth(stem: str, deps_map: dict[str, list[str]], cache: dict[str, int], visiting: set[str]) -> int:
    if stem in cache:
        return cache[stem]
    if stem in visiting:
        return 0
    visiting.add(stem)
    d = 0
    for dep in deps_map.get(stem, []):
        if dep in deps_map:
            d = max(d, 1 + compute_topo_depth(dep, deps_map, cache, visiting))
    visiting.remove(stem)
    cache[stem] = d
    return d


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate K-6.5b remaining module inventory JSON.")
    ap.add_argument("--repo-root", required=True)
    ap.add_argument("--ksrc", default="")
    ap.add_argument("--readelf", required=True)
    ap.add_argument("--vendor-dlkm", required=True)
    ap.add_argument("--vendor-boot", required=True)
    ap.add_argument("--system-dlkm", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    ksrc = Path(args.ksrc).resolve() if args.ksrc else None

    part_dirs = [
        ("system_dlkm", Path(args.system_dlkm).resolve()),
        ("vendor_boot", Path(args.vendor_boot).resolve()),
        ("vendor_dlkm", Path(args.vendor_dlkm).resolve()),
    ]

    # Collect unique module stems across all 3 partitions
    pool: dict[str, dict] = {}
    raw_file_count = 0
    for part, root in part_dirs:
        if not root.is_dir():
            raise SystemExit(f"missing partition dir: {root}")
        for ko in sorted(root.rglob("*.ko")):
            raw_file_count += 1
            stem = ko.stem
            if stem not in pool:
                pool[stem] = {
                    "module": stem,
                    "filename": ko.name,
                    "partitions": [part],
                    "primary_partition": part,
                    "size_bytes": ko.stat().st_size,
                    "sample_path": ko,
                }
            elif part not in pool[stem]["partitions"]:
                pool[stem]["partitions"].append(part)

    kbuild_idx = scan_repo_kbuilds(repo)
    upstream_idx = scan_kernel_upstream(ksrc) if ksrc else {}

    # Read ELF exports / undefined / modinfo depends for all unique modules
    sym_provider: dict[str, str] = {}
    for stem, rec in sorted(pool.items()):
        exports, undefs, mod_deps = read_ko_elf(args.readelf, rec["sample_path"])
        rec["export_count"] = len(exports)
        rec["undef_count"] = len(undefs)
        rec["exports_sample"] = exports[:12]
        rec["modinfo_depends"] = mod_deps
        rec["_undefs"] = undefs
        for s in exports:
            sym_provider[s] = stem

    deps_map: dict[str, list[str]] = {}
    consumed_by: dict[str, set[str]] = defaultdict(set)
    for stem, rec in sorted(pool.items()):
        dset = set()
        for d in rec["modinfo_depends"]:
            # normalize '-' vs '_'
            if d in pool:
                dset.add(d)
            elif d.replace("_", "-") in pool:
                dset.add(d.replace("_", "-"))
            elif d.replace("-", "_") in pool:
                dset.add(d.replace("-", "_"))
        for u in rec["_undefs"]:
            prov = sym_provider.get(u)
            if prov and prov != stem:
                dset.add(prov)
        deps_sorted = sorted(dset)
        deps_map[stem] = deps_sorted
        for d in deps_sorted:
            consumed_by[d].add(stem)

    topo_cache: dict[str, int] = {}
    entries: list[dict] = []
    counts: dict[str, int] = defaultdict(int)
    batch1_list, batch2_list, batch3a_list, batch3b_list, batch3c_list, batch3d_list, batch3d_rest_list, upstream_list, zero_src_list = [], [], [], [], [], [], [], [], []

    for stem, rec in sorted(pool.items()):
        part = rec["primary_partition"]
        is_gki = part == "system_dlkm"
        src_dir, match_kind = match_source(stem, kbuild_idx, repo)
        up_dir = upstream_idx.get(stem) or upstream_idx.get(stem.replace("-", "_")) or upstream_idx.get(stem.replace("_", "-"))
        depth = compute_topo_depth(stem, deps_map, topo_cache, set())
        cby = sorted(consumed_by.get(stem, set()))

        if is_gki:
            bucket = "GKI_System_DLKM"
            subgroup = "GKI"
        elif stem in COMPLETED_ALL:
            bucket = f"Completed_{COMPLETED_ALL[stem]}"
            subgroup = COMPLETED_ALL[stem]
        elif stem in BATCH1_ALL:
            bucket = "K65b_Batch1"
            subgroup = BATCH1_ALL[stem]
            batch1_list.append(stem)
        elif stem in BATCH2_ALL:
            bucket = "K65b_Batch2"
            subgroup = BATCH2_ALL[stem]
            batch2_list.append(stem)
        elif stem in BATCH3A_ALL:
            bucket = "K65b_Batch3A"
            subgroup = BATCH3A_ALL[stem]
            batch3a_list.append(stem)
        elif stem in BATCH3B_ALL:
            bucket = "K65b_Batch3B"
            subgroup = BATCH3B_ALL[stem]
            batch3b_list.append(stem)
        elif stem in BATCH3C_ALL:
            bucket = "K65b_Batch3C"
            subgroup = BATCH3C_ALL[stem]
            batch3c_list.append(stem)
        elif stem in BATCH3D_ALL:
            bucket = "K65b_Batch3D"
            subgroup = BATCH3D_ALL[stem]
            batch3d_list.append(stem)
        elif src_dir is not None:
            # Supersedes prior K65b_Batch3_Rest and K65b_Batch3C_Rest buckets after harvesting K65b_Batch3C + K65b_Batch3D
            # (all 43 Blocked_MCA_Omitted_Headers + xr_kdump + xr_minidump + 13 Batch3D tail modules)
            bucket = "K65b_Batch3D_Rest"
            if stem in DEFERRED_TO_BATCH3_REST_WALT:
                subgroup = "Blocked_WALT_Sched"
            elif stem in DEFERRED_TO_BATCH3_REST_618_API:
                subgroup = "Blocked_618_GKI_API"
            elif stem in DEFERRED_TO_BATCH3_REST_FW:
                subgroup = "Blocked_Missing_UFS_FFU_FW"
            elif stem in DEFERRED_TO_BATCH3_REST_MCA_HDR:
                subgroup = "Blocked_MCA_Omitted_Headers"
            else:
                subgroup = "Batch3D_Candidate"
            batch3d_rest_list.append(stem)
        elif up_dir is not None:
            bucket = "Linux_Upstream_InTree"
            subgroup = "Upstream_6.18"
            upstream_list.append(stem)
        else:
            bucket = "Zero_Source_Closed"
            subgroup = "Closed_No_OSS_Source"
            zero_src_list.append(stem)

        counts[bucket] += 1
        note = DEFERRED_TO_BATCH3_REST_NOTES.get(stem)
        entries.append({
            "module": stem,
            "filename": rec["filename"],
            "partitions": rec["partitions"],
            "primary_partition": part,
            "size_bytes": rec["size_bytes"],
            "bucket": bucket,
            "subgroup": subgroup,
            "source_dir": src_dir,
            "source_match_kind": match_kind,
            "upstream_kernel_dir": up_dir if (not is_gki and src_dir is None) else None,
            "export_count": rec["export_count"],
            "undef_count": rec["undef_count"],
            "topo_depth": depth,
            "depends_on": deps_map[stem],
            "consumed_by": cby,
            "consumer_count": len(cby),
            **({"deferred_note": note} if note else {}),
        })

    # Verify sum == unique count
    total_unique = len(pool)
    vendor_total = sum(1 for e in entries if e["primary_partition"] != "system_dlkm")
    completed_total = sum(v for k, v in counts.items() if k.startswith("Completed_"))

    # Group repo Kbuild targets not in OS4 pool (auxiliary/unused/optional sources)
    matched_dirs = {e["source_dir"] for e in entries if e["source_dir"]}
    cum_b2 = completed_total + len(batch1_list) + len(batch2_list)
    cum_b3a = cum_b2 + len(batch3a_list)
    cum_b3b = cum_b3a + len(batch3b_list)
    cum_b3c = cum_b3b + len(batch3c_list)
    cum_b3d = cum_b3c + len(batch3d_list)
    rest_subgroups: dict[str, list[str]] = defaultdict(list)
    for e in entries:
        if e["bucket"] == "K65b_Batch3D_Rest":
            rest_subgroups[e["subgroup"]].append(e["module"])
    summary = {
        "schema_version": "1.4",
        "baseline_head_note": "OS4.0.5.0 3-partition module pool cross-referenced against xiaomi-xring-o1-kernel-modules",
        "raw_ko_files_scanned": raw_file_count,
        "unique_modules_total": total_unique,
        "gki_system_dlkm_total": counts["GKI_System_DLKM"],
        "vendor_modules_total": vendor_total,
        "completed_k3_to_k65a_total": completed_total,
        "completed_cumulative_through_batch2": cum_b2,
        "completed_cumulative_through_batch3a": cum_b3a,
        "completed_cumulative_pct_through_batch3a": round(cum_b3a * 100.0 / vendor_total, 2) if vendor_total else 0.0,
        "completed_cumulative_through_batch3b": cum_b3b,
        "completed_cumulative_pct_through_batch3b": round(cum_b3b * 100.0 / vendor_total, 2) if vendor_total else 0.0,
        "completed_cumulative_through_batch3c": cum_b3c,
        "completed_cumulative_pct_through_batch3c": round(cum_b3c * 100.0 / vendor_total, 2) if vendor_total else 0.0,
        "completed_cumulative_with_gki_through_batch3c": cum_b3c + counts["GKI_System_DLKM"],
        "completed_cumulative_with_gki_pct_through_batch3c": round((cum_b3c + counts["GKI_System_DLKM"]) * 100.0 / total_unique, 2) if total_unique else 0.0,
        "completed_cumulative_through_batch3d": cum_b3d,
        "completed_cumulative_pct_through_batch3d": round(cum_b3d * 100.0 / vendor_total, 2) if vendor_total else 0.0,
        "completed_cumulative_with_gki_through_batch3d": cum_b3d + counts["GKI_System_DLKM"],
        "completed_cumulative_with_gki_pct_through_batch3d": round((cum_b3d + counts["GKI_System_DLKM"]) * 100.0 / total_unique, 2) if total_unique else 0.0,
        "remaining_vendor_before_k65b": vendor_total - completed_total,
        "remaining_vendor_after_batch2": vendor_total - cum_b2,
        "remaining_vendor_after_batch3a": vendor_total - cum_b3a,
        "remaining_vendor_after_batch3b": vendor_total - cum_b3b,
        "remaining_vendor_after_batch3c": vendor_total - cum_b3c,
        "remaining_vendor_after_batch3d": vendor_total - cum_b3d,
        "bucket_counts": dict(sorted(counts.items())),
        "sum_check_ok": sum(counts.values()) == total_unique,
        "k65b_batch1_count": len(batch1_list),
        "k65b_batch1_subgroups": {
            "GPU": sorted(BATCH1_GPU),
            "Connectivity_BT": sorted(BATCH1_CONN),
            "ISP_Camera": sorted(BATCH1_ISP),
        },
        "k65b_batch2_count": len(batch2_list),
        "k65b_batch2_subgroups": {
            "Modem_PCIe": sorted(BATCH2_MODEM),
            "Periph_GPS_Touch_FP_SHUB": sorted(BATCH2_PERIPH),
            "SoC_Clk_Power_DDR_Thermal": sorted(BATCH2_SOC),
        },
        "k65b_batch3a_count": len(batch3a_list),
        "k65b_batch3a_subgroups": {
            "Touch_TEE_HPC": sorted(BATCH3A_TOUCH_TEE_HPC),
            "Power_PD_USB": sorted(BATCH3A_POWER_USB),
            "SoC_Bus_DFX": sorted(BATCH3A_SOC_BUS_DFX),
        },
        "k65b_batch3b_count": len(batch3b_list),
        "k65b_batch3b_subgroups": {
            "Memory_Storage_SMMU": sorted(BATCH3B_MM_STORAGE_SMMU),
            "Millet_Miev_Net_USB": sorted(BATCH3B_MILLET_MIEV_NET_USB),
            "MCA_Core_Power": sorted(BATCH3B_MCA_CORE_POWER),
        },
        "k65b_batch3c_count": len(batch3c_list),
        "k65b_batch3c_subgroups": {
            "MCA_Classes": sorted(BATCH3C_MCA_CLASSES),
            "MCA_Protocol_USB": sorted(BATCH3C_MCA_PROTOCOL_USB),
            "MCA_HW_IC": sorted(BATCH3C_MCA_HW_IC),
            "MCA_Pogo_Battmngr": sorted(BATCH3C_MCA_POGO),
            "MCA_Strategy_Biz_Monitor": sorted(BATCH3C_MCA_STRATEGY_BIZ),
            "GKI618_DFX": sorted(BATCH3C_GKI618_DFX),
        },
        "k65b_batch3d_count": len(batch3d_list),
        "k65b_batch3d_subgroups": {
            "Upstream_618_USB_DRM_WiFi": sorted(BATCH3D_UPSTREAM_USB),
            "Repo_Unblocked_618": sorted(BATCH3D_REPO_UNBLOCKED),
            "Platform_Sched_Common": sorted(BATCH3D_PLAT_CORE),
            "CleanRoom_DFX_Mem_WQ": sorted(BATCH3D_CLEANROOM_DFX),
        },
        "k65b_batch2_deferred_to_batch3": DEFERRED_TO_BATCH3_NOTES,
        "k65b_batch3d_rest_count": len(batch3d_rest_list),
        "k65b_batch3d_rest_subgroup_counts": {k: len(v) for k, v in sorted(rest_subgroups.items())},
        "k65b_batch3d_rest_subgroups": {k: sorted(v) for k, v in sorted(rest_subgroups.items())},
        "k65b_batch3_deferred_618_api": DEFERRED_TO_BATCH3_REST_618_API,
        "k65b_batch3_deferred_missing_fw": DEFERRED_TO_BATCH3_REST_FW,
        "linux_upstream_intree_count": len(upstream_list),
        "zero_source_closed_count": len(zero_src_list),
        "repo_matched_source_dirs_count": len(matched_dirs),
    }

    report = {
        "summary": summary,
        "batch_lists": {
            "K65b_Batch1": sorted(batch1_list),
            "K65b_Batch2": sorted(batch2_list),
            "K65b_Batch3A": sorted(batch3a_list),
            "K65b_Batch3B": sorted(batch3b_list),
            "K65b_Batch3C": sorted(batch3c_list),
            "K65b_Batch3D": sorted(batch3d_list),
            "K65b_Batch3D_Rest": sorted(batch3d_rest_list),
            "Linux_Upstream_InTree": sorted(upstream_list),
            "Zero_Source_Closed": sorted(zero_src_list),
        },
        "modules": entries,
    }

    out_path = Path(args.out).resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(report, indent=2, sort_keys=False) + "\n", encoding="utf-8")
    print(json.dumps(summary, indent=2))
    return 0 if summary["sum_check_ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
