#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static Contract & Safety-Guard Gate for XRING O1 K-6.5b-Batch3C
(45 modules: all 43 Blocked_MCA_Omitted_Headers + xr_kdump + xr_minidump).

Verifies Linux 6.18.32-4k porting invariants, Kbuild hygiene across all
Batch3C build units, OS4 feature macro parity flags, mievent 63-entry table
integrity, inventory consistency, and security/lifecycle reverse-order fixes.
Includes negative-mutation --self-test proving every rule catches regressions.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

KBUILDS_CHECKED = [
    "xiaomi-modules/mca/mca_platform/Kbuild",
    "xiaomi-modules/mca/mca_strategy/strategy_fg/Kbuild",
    "xiaomi-modules/mca/mca_common/Kbuild",
    "xiaomi-modules/mca/mca_shared_memory/Kbuild",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/Kbuild",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/Kbuild",
    "xiaomi-modules/mca/mca_strategy/strategy_pd/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8510/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8577/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8581/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/fuelgauge_ic/bq27z561/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/Kbuild",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/Kbuild",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/utils/Kbuild",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/extSOC/Kbuild",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/Kbuild",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/init/Kbuild",
    "xiaomi-modules/mca/mca_hardware_monitor/Kbuild",
    "xiaomi-modules/mca/mca_smart_charge/Kbuild",
    "xiaomi-modules/mca/mca_strategy/strategy_wireless/Kbuild",
    "xiaomi-modules/mca/mca_strategy/strategy_charger/Kbuild",
    "xiaomi-modules/mca/mca_business/business_battery/Kbuild",
    "xiaomi-modules/mca/mca_business/business_charger/Kbuild",
    "xiaomi-modules/mca/mca_platform_sysfs/Kbuild",
    "xring-modules/drivers/xr_kdump/Kbuild",
    "xring-modules/drivers/xr_minidump/Kbuild",
]

SOURCE_FILES = [
    "scripts/generate_k65b_inventory.py",
    "scripts/build_k65b_b3c_batch_618.py",
    "xiaomi-modules/mca/include/mca/common/mca_event.h",
    "xiaomi-modules/mca/include/mca/platform/platform_wireless_class.h",
    "xiaomi-modules/mca/include/mca/protocol/protocol_class.h",
    "xiaomi-modules/mca/include/mca/protocol/protocol_pd_class.h",
    "xiaomi-modules/mca/include/mca/strategy/strategy_class.h",
    "xiaomi-modules/mca/include/mca/hardware/hw_path_control.h",
    "xiaomi-modules/mca/include/mca/battmngr/battmngr_notifier.h",
    "xiaomi-modules/mca/include/mca/battmngr/platform_class.h",
    "xiaomi-modules/mca/include/mca/battmngr/xm_charger_core.h",
    "xiaomi-modules/mca/mca_common/mca_charge_interface.c",
    "xiaomi-modules/mca/mca_common/mca_charge_mievent.c",
    "xiaomi-modules/mca/mca_common/mca_sysfs.c",
    "xiaomi-modules/mca/mca_platform/mca_platform_bc12_class.c",
    "xiaomi-modules/mca/mca_protocol/mca_protocol_class.c",
    "xiaomi-modules/mca/mca_shared_memory/charger_partition.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/mca_protocol_pd_class.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/ex_pd_protocol.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/protocol_pd_manager.c",
    "xiaomi-modules/mca/mca_strategy/strategy_pd/mca_pd_auth.c",
    "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8510/sc8510.c",
    "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8577/sc8577.c",
    "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8581/sc8581.c",
    "xiaomi-modules/mca/mca_hardware_ic/fuelgauge_ic/bq27z561/bq27z561.c",
    "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/nuvolta_1652.c",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/sc96231_tx.c",
    "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/sc9625_tx.c",
    "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/utils/battmngr_voter.c",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/utils/platform_class.c",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/extSOC/nanosic_platform.c",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/xm_charger_votable.c",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/xm_charger_core.c",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/main_charge.c",
    "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/init/xm_battmngr_init.c",
    "xiaomi-modules/mca/mca_hardware_monitor/mca_bmd.c",
    "xiaomi-modules/mca/mca_hardware_monitor/mca_connector_antiburn.c",
    "xiaomi-modules/mca/mca_hardware_monitor/mca_ibat_ocp_monitor.c",
    "xiaomi-modules/mca/mca_hardware_monitor/mca_lpd_detect.c",
    "xiaomi-modules/mca/mca_hardware_monitor/mca_path_control.c",
    "xiaomi-modules/mca/mca_hardware_monitor/mca_vbat_ovp_monitor.c",
    "xiaomi-modules/mca/mca_smart_charge/mca_smart_charge.c",
    "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_basic_wireless.c",
    "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_quick_wireless.c",
    "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_wireless_revchg.c",
    "xiaomi-modules/mca/mca_strategy/strategy_charger/mca_buckchg_jeita.c",
    "xiaomi-modules/mca/mca_strategy/strategy_charger/mca_charger_thermal.c",
    "xiaomi-modules/mca/mca_strategy/strategy_charger/mca_strategy_buckchg.c",
    "xiaomi-modules/mca/mca_strategy/strategy_charger/mca_strategy_quickchg.c",
    "xiaomi-modules/mca/mca_strategy/strategy_fg/mca_strategy_fg.c",
    "xiaomi-modules/mca/mca_business/business_battery/mca_business_battery.c",
    "xiaomi-modules/mca/mca_business/business_battery/mca_battery_psy.c",
    "xiaomi-modules/mca/mca_business/business_charger/mca_business_charger.c",
    "xiaomi-modules/mca/mca_business/business_charger/mca_charger_usb_psy.c",
    "xiaomi-modules/mca/mca_business/business_charger/mca_charger_wireless_psy.c",
    "xring-modules/drivers/xr_kdump/xr_kdump.c",
    "xring-modules/drivers/xr_minidump/xr_minidump.c",
    "tests/qemu/run_qemu_k65b_b3c_gate.py",
]


def load_files(root: Path, overrides: dict[str, str] | None = None) -> dict[str, str]:
    out: dict[str, str] = {}
    for rel in sorted(set(KBUILDS_CHECKED + SOURCE_FILES)):
        if overrides and rel in overrides:
            out[rel] = overrides[rel]
        else:
            p = root / rel
            out[rel] = p.read_text(encoding="utf-8", errors="replace") if p.is_file() else ""
    return out


def _idx_before(txt: str, first: str, second: str) -> bool:
    a = txt.find(first)
    b = txt.find(second)
    return a != -1 and b != -1 and a < b


def _fn_body(txt: str, fn_name: str) -> str:
    idx = txt.find(fn_name + "(")
    if idx == -1:
        return ""
    end = txt.find("\n}", idx)
    return txt[idx:end + 2] if end != -1 else txt[idx:]


def evaluate_contracts(root: Path, overrides: dict[str, str] | None = None) -> list[tuple[str, str]]:
    files = load_files(root, overrides)
    violations: list[tuple[str, str]] = []

    def req(code: str, cond: bool, msg: str) -> None:
        if not cond:
            violations.append((code, msg))

    # --- R1: Kbuild hygiene across all 28 Batch3C Kbuilds ---
    req("R1_KBUILD_COUNT_28", len(KBUILDS_CHECKED) == 28, "Must check all 28 Batch3C Kbuilds")
    for kb in KBUILDS_CHECKED:
        txt = files[kb]
        req("R1_KBUILD_EXISTS", bool(txt.strip()), f"{kb} must exist and be non-empty")
        req("R1_KBUILD_NO_INCOMPAT_PTR", "-Wno-incompatible-pointer-types" not in txt,
            f"{kb} must not silence -Wincompatible-pointer-types")
        req("R1_KBUILD_NO_IMPLICIT_DECL", "-Wno-implicit-function-declaration" not in txt,
            f"{kb} must not silence -Wimplicit-function-declaration")
        req("R1_KBUILD_NO_UNCOND_WNO_ERROR",
            not re.search(r"(?:^|\s)-Wno-error(?:\s|$)", txt),
            f"{kb} must not pass unconditional -Wno-error")
        req("R1_KBUILD_NO_LDFLAGS_STRIP",
            not re.search(r"ldflags-y\s*[:+]?=\s*.*(?:-s\b|--strip-all)", txt),
            f"{kb} must not strip symbol tables via ldflags-y")

    req("R1_KBUILD_SELECTORS_B3C",
        "CONFIG_MCA_CHARGE_MIEVENT_ONLY" in files["xiaomi-modules/mca/mca_common/Kbuild"]
        and "CONFIG_MCA_SKIP_EXTERNAL_TCPC_CORE" in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/Kbuild"]
        and "CONFIG_MCA_XRING_O1_SYSFS" in files["xiaomi-modules/mca/mca_platform_sysfs/Kbuild"]
        and "CONFIG_MCA_STRATEGY_FG_COMP_ONLY" in files["xiaomi-modules/mca/mca_strategy/strategy_fg/Kbuild"],
        "Backward-compatible Batch3C Kbuild selectors must remain defined")

    # --- R2: Inventory & Builder OS4 parity ---
    inv = files["scripts/generate_k65b_inventory.py"]
    req("R2_INV_BATCH3C_SPLIT",
        "K65b_Batch3C" in inv and "K65b_Batch3D_Rest" in inv
        and "K65b_Batch3B" in inv and "K65b_Batch3C_Rest" in inv
        and "Blocked_Missing_UFS_FFU_FW" in inv,
        "generate_k65b_inventory.py must define K65b_Batch3C and K65b_Batch3D_Rest")

    bld = files["scripts/build_k65b_b3c_batch_618.py"]
    req("R2_BLD_GATES_PRESENT",
        "--unified-b1b2b3a3b3c" in bld and "verify_mievent_tables_vs_os4" in bld
        and "verify_os4_feature_imports" in bld and "scan_ubsan_brk_551e" in bld
        and "-DCONFIG_MIEV_MODULE=1" in bld
        and "-DCONFIG_TCPC_CLASS=1 -DCONFIG_USB_POWER_DELIVERY=1" in bld,
        "build_k65b_b3c_batch_618.py must implement all Batch3C parity and relink gates")

    req("R2_BLD_NO_PARTIAL_UNIT_SYMVERS_SKIP",
        "ondisk_kcrctab_mismatch_count" in bld
        and "if kn not in target_kos:\n                continue" not in bld,
        "run_unit_relink must stage all .ko in a rebuilt unit and verify on-disk __kcrctab vs symvers")
    pch = files["xiaomi-modules/mca/include/mca/protocol/protocol_class.h"]
    req("R3_ADAPTER_CAP_MAX_7",
        "#define ADAPTER_CAP_MAX_NR\t\t7" in pch and "XM_CHARGER_TYPE_POGO = 16" in pch,
        "protocol_class.h must fix ADAPTER_CAP_MAX_NR=7 (prevents pdos[7] OOB) and XM_CHARGER_TYPE_POGO=16")

    ppdh = files["xiaomi-modules/mca/include/mca/protocol/protocol_pd_class.h"]
    req("R3_QTI_USB_TYPES_20_23",
        "QTI_POWER_SUPPLY_TYPE_USB_HVDCP\t\t20" in ppdh
        and "QTI_POWER_SUPPLY_TYPE_USB_FLOAT\t\t23" in ppdh,
        "protocol_pd_class.h must match Xiaomi QTI USB type IDs 20..23")

    wlsh = files["xiaomi-modules/mca/include/mca/platform/platform_wireless_class.h"]
    req("R3_WLS_CHIP_VENDOR_OS4",
        "WLS_CHIP_VENDOR_FUDA1651 = 1" in wlsh
        and "WLS_CHIP_VENDOR_FUDA1665 = 2" in wlsh
        and "WLS_CHIP_VENDOR_FUDA1661 = 3" in wlsh
        and "WLS_CHIP_VENDOR_SC96281 = 4" in wlsh,
        "platform_wireless_class.h must match OS4 WLS_CHIP_VENDOR IDs (1651=1,1665=2,1661=3,96281=4)")

    path_h = files["xiaomi-modules/mca/include/mca/hardware/hw_path_control.h"]
    req("R3_PATH_CONTROL_BITMASKS",
        "PATH_CONTROL_USB = BIT(0)" in path_h and "PATH_CONTROL_VDD = BIT(4)" in path_h,
        "hw_path_control.h must match OS4 power-of-two BIT(0..4) CONTROL_SRC values")

    # --- R4: SG2 / SG3 lifecycle & security contracts ---
    miev = files["xiaomi-modules/mca/mca_common/mca_charge_mievent.c"]
    req("R4_MIEVENT_LOCK_AND_STRNLEN",
        "g_mievent_lock" in miev and "strnlen(" in miev and "INT_MAX" in miev,
        "mca_charge_mievent must hold spinlock, bound strings via strnlen, and avoid INT_MAX wrap")

    cp = files["xiaomi-modules/mca/mca_shared_memory/charger_partition.c"]
    req("R4_CHARGER_PART_SYNC_AND_PUT",
        "cancel_delayed_work_sync(" in cp and "scsi_device_put(" in cp,
        "charger_partition must cancel delayed work synchronously and drop scsi_device ref")

    expd = files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/ex_pd_protocol.c"]
    req("R4_EXPD_HRTIMER_AND_UNREG",
        "hrtimer_setup(" in expd and "unregister_tcp_dev_notifier(" in expd,
        "ex_pd_protocol must use 6.18 hrtimer_setup and unregister TCPC notifier")

    sc8510 = files["xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8510/sc8510.c"]
    req("R4_SC8510_REVERSE_ERR_AND_REMOVE",
        _idx_before(sc8510, "err_register_irq:", "err_register_nb:")
        and _idx_before(sc8510, "err_register_nb:", "err_register_ops:")
        and "unregister_reboot_notifier(&sc->reboot_nb);" in sc8510
        and "platform_class_buckchg_ops_register(AUX_BUCK_CHARGER, NULL, NULL);" in sc8510,
        "sc8510 must unwind reboot_nb -> buckchg_ops in reverse order on probe fail and remove")

    bq = files["xiaomi-modules/mca/mca_hardware_ic/fuelgauge_ic/bq27z561/bq27z561.c"]
    req("R4_BQ27Z561_REMOVE_UNREG",
        "platform_fg_ic_ops_register(bq->dev_role, NULL, NULL);" in bq
        and "mca_log_charge_log_register(bq->dev_role ?" in bq,
        "bq27z561 remove must unregister fg ops using bq->dev_role and clear charge log ops")

    for tag, rel in (
        ("R4_SC96231_INIT_BEFORE_IRQ_AND_REMOVE",
         "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/sc96231_tx.c"),
        ("R4_SC9625_INIT_BEFORE_IRQ_AND_REMOVE",
         "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/sc9625_tx.c"),
    ):
        tx = files[rel]
        req(tag,
            _idx_before(tx, "INIT_DELAYED_WORK(&chip->interrupt_work", "_irq_init(chip);")
            and "platform_class_wireless_register_ops(chip->rx_role, NULL, NULL);" in tx
            and _idx_before(tx, "cancel_delayed_work_sync(&chip->ppe_hall_irq_work);", "mutex_destroy(&chip->i2c_rw_lock);"),
            f"{rel} must init delayed works before irq_init and cancel sync before mutex_destroy")

    sc66 = files["xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c"]
    req("R4_SC6601A_REMOVE_TEARDOWN",
        "platform_class_buckchg_ops_register(MAIN_BUCK_CHARGER, NULL, NULL);" in sc66
        and "unregister_subpmic_device_notifier(&sc->subpmic_nb);" in sc66
        and "cancel_delayed_work_sync(&sc->usb_type_work);" in sc66
        and _idx_before(sc66, "cancel_delayed_work_sync(&sc->usb_type_work);", "mutex_destroy(&sc->bc_detect_lock);"),
        "subpmic_sc6601a_driver remove must unregister ops/notifiers and cancel works before mutex_destroy")

    # --- R5: SG5 pogo/battmngr lock, refcount, and bounds contracts ---
    bv = files["sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/utils/battmngr_voter.c"]
    req("R5_POGO_VOTER_UNLOCK_AND_BOUNDS",
        "default:\n\t\trc = -EINVAL;\n\t\tgoto out;" in bv
        and "votable_type_pogo < 0 || votable_type_pogo >= NUM_VOTABLE_TYPES" in bv
        and "battmngr_voter_debugfs_exit(void)" in bv
        and "IS_ERR_OR_NULL(votable->root)" in bv,
        "battmngr_voter must unlock on default, reject negative types, and clean debugfs")

    pc = files["sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/utils/platform_class.c"]
    req("R5_POGO_CLASS_PUT_DEVICE",
        "put_device(&battmg_dev->dev);" in pc
        and "battmngr_voter_debugfs_exit();" in pc,
        "battmngr platform_class must call put_device() on device_register failure and remove debug_root")

    nano = files["sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/extSOC/nanosic_platform.c"]
    req("R5_NANOSIC_CLAMP_AND_UNREG",
        "if (reg_len > sizeof(reg_data))" in nano
        and "battmngr_device_unregister(g_nano_bdev);" in nano
        and 'MODULE_IMPORT_NS("VFS_internal_' in nano,
        "nanosic_platform must clamp reg_len, unregister nano_ops, and quote MODULE_IMPORT_NS")

    xv = files["sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/xm_charger_votable.c"]
    req("R5_XM_CHARGER_VOTABLE_ROLLBACK",
        "void xm_charger_destroy_votable(" in xv and "goto err_rollback;" in xv,
        "xm_charger_votable must rollback created votables on partial failure")

    mc = files["sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/main_charge.c"]
    req("R5_MAIN_CHARGE_INIT_AND_REMOVE",
        ".remove = xm_pogocharge_shutdown," in mc and "power_supply_put(bq->batt_psy);" in mc,
        "main_charge must wire .remove and release power_supply references")

    bi = files["sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/init/xm_battmngr_init.c"]
    bi_rm = _fn_body(bi, "xm_battmngr_remove")
    req("R5_BATTMNGR_INIT_REVERSE_REMOVE",
        _idx_before(bi_rm, "battmngr_notifier_unregister(&battmngr->battmngr_nb);", "g_battmngr = NULL;")
        and _idx_before(bi_rm, "g_xm_charger = NULL;", "xm_charger_deinit(&battmngr->charger);")
        and _idx_before(bi_rm, "g_battmngr_noti = NULL;", "mutex_destroy(&battmngr->battmngr_noti.notify_lock);")
        and "if (!noti_data || !g_xm_charger)" in bi,
        "xm_battmngr_init must unregister notifier, clear globals BEFORE xm_charger_deinit/mutex_destroy, and guard NULL args")

    # --- R6: SG4 strategy/business/monitor security & lifecycle contracts ---
    ab = files["xiaomi-modules/mca/mca_hardware_monitor/mca_connector_antiburn.c"]
    ab_rm = _fn_body(ab, "connector_antiburn_remove")
    req("R6_ANTIBURN_SYNC_CANCEL",
        _idx_before(ab_rm, "mca_event_block_notify_unregister(MCA_EVENT_TYPE_THERMAL_TEMP, &conn->thermal_board_nb);",
                    "cancel_delayed_work_sync(&conn->monitor_work);")
        and "wakeup_source_unregister(conn->anti_wake_lock);" in ab_rm,
        "mca_connector_antiburn remove must unregister notifier before cancel_delayed_work_sync and free wake_lock")

    lpd = files["xiaomi-modules/mca/mca_hardware_monitor/mca_lpd_detect.c"]
    req("R6_LPD_NULL_GUARD",
        "if (!g_lpd)\n\t\treturn 0;" in lpd,
        "lpd_is_charging_limit must guard NULL g_lpd")

    pathc = files["xiaomi-modules/mca/mca_hardware_monitor/mca_path_control.c"]
    req("R6_PATH_CTRL_NULL_AND_DEFAULT",
        "if (!info)\n\t\treturn -ENODEV;" in pathc and "ret = -EINVAL;" in pathc and "g_info = NULL;" in pathc,
        "mca_path_control must guard NULL g_info and return -EINVAL on unknown CONTROL_SRC")

    sc = files["xiaomi-modules/mca/mca_smart_charge/mca_smart_charge.c"]
    req("R6_SMARTCHG_MMAP_AND_BASP",
        "vma->vm_pgoff != 0 || size == 0 || size > PAGE_SIZE" in sc
        and "if (vma->vm_flags & VM_EXEC)" in sc
        and "buffer_size < sizeof(struct smart_basp_header)" in sc
        and "total_len > buffer_size || total_len > PAGE_SIZE" in sc
        and "smart_charge_vm_ops" in sc
        and _idx_before(sc, "if (ret) {\n\t\tmutex_unlock(&info->data_lock);\n\t\tmca_log_err(\"remap pfn failed", "info->map_flag = 1;"),
        "mca_smart_charge mmap must validate VM_EXEC/vm_pgoff==0/size, hold page ref, enforce non-mmap BASP cap, and set map_flag only on success")
    req("R6_SMARTCHG_IOCTL_AND_CLASS_ERR",
        "return -EFAULT;\n\t\t}\n\t\tinfo->mmap_size = PAGE_SIZE;" in sc
        and "IS_ERR_OR_NULL(info->smart_charge_class)" in sc
        and "IS_ERR_OR_NULL(info->sys_dev)" in sc
        and "if (!val)\n\t\t\treturn NOTIFY_DONE;" in sc
        and "return -EBUSY;" in sc,
        "mca_smart_charge must serialize open (-EBUSY), ioctl (-EFAULT + mmap_size), IS_ERR class/device, and guard NULL panel val")
    sc_rm = _fn_body(sc, "smart_charge_remove")
    req("R6_SMARTCHG_REVERSE_REMOVE",
        _idx_before(sc_rm, "smart_charge_sysfs_remove_group(&pdev->dev);", "cdev_del(&info->pri_dev);")
        and _idx_before(sc_rm, "unregister_chrdev_region(info->dev_num, 1);", "cancel_delayed_work_sync(&info->smart_charge_work);")
        and _idx_before(sc_rm, "mca_destroy_votable(info->smartchg_delta_fv_voter);", "mutex_destroy(&info->data_lock);"),
        "smart_charge_remove must remove notifier/sysfs/device/class/cdev, cancel works, destroy votables before mutex_destroy")

    bw = files["xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_basic_wireless.c"]
    req("R6_BASIC_WLS_STRSCPY",
        "strscpy(buf_tmp, buf, sizeof(buf_tmp));" in bw and "memcpy(buf_tmp, buf, strlen(buf))" not in bw,
        "mca_basic_wireless must use bounded strscpy instead of unbounded memcpy(buf_tmp, buf, strlen(buf))")

    for tag, rel in (
        ("R6_QUICK_WLS_STEP_BOUNDS", "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_quick_wireless.c"),
        ("R6_QUICK_CHG_STEP_BOUNDS", "xiaomi-modules/mca/mca_strategy/strategy_charger/mca_strategy_quickchg.c"),
    ):
        req(tag,
            "pbatt_spec->step_size < 0 || pbatt_spec->step_size > MCA_QUICK_CHARGE_MAX_VOLT_STEP_SIZE" in files[rel],
            f"{rel} must bounds-check pbatt_spec->step_size before copying into stack curve[]")

    bc = files["xiaomi-modules/mca/mca_business/business_charger/mca_business_charger.c"]
    req("R6_BIZ_CHG_LINK_NAME",
        '"charger_common"' in bc and '"charge_common"' not in bc,
        "mca_business_charger must remove charger_common (not misspelled charge_common)")

    for rel in (
        "xiaomi-modules/mca/mca_business/business_battery/mca_battery_psy.c",
        "xiaomi-modules/mca/mca_business/business_charger/mca_charger_usb_psy.c",
        "xiaomi-modules/mca/mca_business/business_charger/mca_charger_wireless_psy.c",
    ):
        req("R6_PSY_FWNODE_618",
            "dev_fwnode(info->dev)" in files[rel] and ".of_node =" not in files[rel],
            f"{rel} must use power_supply_config.fwnode on Linux 6.18")

    # --- R7: SG6 xr_kdump & xr_minidump 6.18 kprobe + OOB + teardown contracts ---
    kd = files["xring-modules/drivers/xr_kdump/xr_kdump.c"]
    req("R7_KDUMP_KPROBE_AND_CHECKSUM",
        "register_kprobe(&kp)" in kd and "unregister_kprobe(&kp)" in kd
        and "PGTY_buddy" in kd and "PGTY_slab" in kd
        and "while (i < count)" in kd and "while (i <= count)" not in kd
        and "kzalloc(init_size, GFP_KERNEL)" in kd
        and "android_debug_symbols.h" not in kd,
        "xr_kdump must use kprobe kallsyms lookup, 6.18 PGTY_*, kzalloc, and fixed checksum32")

    md = files["xring-modules/drivers/xr_minidump/xr_minidump.c"]
    req("R7_MINIDUMP_KPROBE_AND_TEARDOWN",
        "register_kprobe(&kp)" in md and "unregister_kprobe(&kp)" in md
        and "xrmd_reserved_region_present(" in md
        and "synchronize_rcu();" in md
        and "kfree(g_xrmd_task_info.buffer);" in md
        and "of_node_put(node);" in md
        and "while (i < count)" in md and "while (i <= count)" not in md
        and "android_debug_symbols.h" not in md,
        "xr_minidump must guard reserved-memory DT, use kprobe lookup, synchronize_rcu, kfree, of_node_put, and fixed checksum32")

    # --- R9: Round-2 adversarial review security, UBSAN, and teardown contracts ---
    req("R9_NANOSIC_NO_UBSAN_TEMP_IDX",
        "prev_idx < ARRAY_SIZE(temp_power_45W)" in nano and "READ_ONCE(nodev->last_temp_index)" in nano,
        "nanosic_platform must snapshot and bounds-check prev_idx < ARRAY_SIZE(temp_power_45W) (eliminates brk #0x551e)")
    req("R9_NANOSIC_RAW_DATA_INJECT_BOUNDS",
        "if (!buf || len == 0 || len > sizeof(buf_tmp))" in nano
        and "if(!descp || !buf)" in nano
        and "strcat(" not in nano,
        "Nanosic_vendor_raw_data_inject must reject NULL/0/oversize (>68B) and rawdata_show must use scnprintf")

    pda = files["xiaomi-modules/mca/mca_strategy/strategy_pd/mca_pd_auth.c"]
    req("R9_PD_AUTH_BOUNDED_SSCANF_HEX",
        '"%d,%63s"' in pda and "if (ret != 2)\n\t\treturn -EINVAL;" in pda and "needed > out_cap" in pda,
        "mca_pd_auth must bound sscanf to %63s, require ret==2, and enforce out_cap in string2hex")

    qc = files["xiaomi-modules/mca/mca_strategy/strategy_charger/mca_strategy_quickchg.c"]
    req("R9_QUICKCHG_BOUNDED_SSCANF_AND_REMOVE",
        '"%15s %d"' in qc and '"div%d_%15s %d%n"' in qc and "buf += consumed;" in qc
        and "unregister_reboot_notifier(&info->shutdown_notifier);" in qc
        and "cancel_delayed_work_sync(&info->monitor_work);" in qc,
        "mca_strategy_quickchg must bound sscanf %15s, advance via %n, unregister reboot notifier, and cancel works")

    req("R9_BASIC_WLS_ARGS_AND_REMOVE",
        "if (count >= ARRAY_SIZE(args))" in bw and "if (count < 2)" in bw
        and "cancel_delayed_work_sync(&info->trans_data_work);" in bw
        and "power_supply_put(info->batt_psy);" in bw,
        "mca_basic_wireless must bound args[50], check count>=2, cancel all 16 works, and put batt_psy")

    req("R9_BQ27Z561_NO_UNBOUNDED_STRCPY",
        "char data[21] = {0};" in bq and "strscpy(bq->device_name, result, sizeof(bq->device_name));" in bq
        and "strcpy(" not in bq,
        "bq27z561 must NUL-terminate 20-byte block read and use bounded strscpy")

    req("R9_EXPD_STRSCPY_AND_PORT0_UNREG",
        "strcpy(" not in expd and "protocol_class_pd_register_ops(TYPEC_PORT_0, NULL, NULL);" in expd,
        "ex_pd_protocol must use strscpy and unregister TYPEC_PORT_0 (not info->role)")

    ppm = files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/protocol_pd_manager.c"]
    req("R9_PPM_INIT_WORK_BEFORE_DEFER_AND_CANCEL",
        _idx_before(ppm, "INIT_DELAYED_WORK(&ppm->usb_dwork, usb_dwork_handler);", "extcon_init(ppm);")
        and "cancel_delayed_work_sync(&ppm->usb_dwork);" in ppm,
        "protocol_pd_manager must init usb_dwork before defer/goto-out and cancel_delayed_work_sync in remove")

    sc77 = files["xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8577/sc8577.c"]
    sc81 = files["xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8581/sc8581.c"]
    req("R9_CP_FREE_IRQ_AND_CANCEL",
        "free_irq(sc->irq, sc);" in sc77 and "cancel_delayed_work_sync(&sc->irq_handle_work);" in sc77
        and "strcat(" not in sc77 and "strcat(" not in sc81
        and "free_irq(bq->irq, bq);" in sc81 and "cancel_delayed_work_sync(&bq->irq_handle_work);" in sc81
        and "mca_log_charge_log_register(MCA_CHARGE_LOG_ID_CP_MASTER_IC, NULL, NULL);" in sc81,
        "sc8577/sc8581 must free_irq, cancel_delayed_work_sync, avoid unbounded strcat, and unregister charge log ops")

    nuv = files["xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/nuvolta_1652.c"]
    nuv_rm = _fn_body(nuv, "nuvolta_1652_remove")
    req("R9_NUVOLTA_REBOOT_UNREG_AND_WORKS",
        "unregister_reboot_notifier(&chip->shutdown_notifier);" in nuv_rm
        and "platform_class_wireless_register_ops(chip->rx_role, NULL, NULL);" in nuv_rm
        and _idx_before(nuv_rm, "cancel_delayed_work_sync(&chip->interrupt_work);", "mutex_destroy(&chip->i2c_lock);"),
        "nuvolta_1652 must unregister reboot notifier, use chip->rx_role, and cancel 4 works before mutex_destroy")

    req("R9_TX_HALL_IRQS_DISABLED",
        "disable_irq(chip->hall_ppe_s_irq);" in files["sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/sc96231_tx.c"]
        and "disable_irq(chip->hall_ppe_s_irq);" in files["xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/sc9625_tx.c"],
        "sc96231_tx and sc9625_tx must disable all 6 hall IRQs before cancel_delayed_work_sync")

    rev = files["xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_wireless_revchg.c"]
    req("R9_REVCHG_DT_CHECK_REBOOT_AND_VOTER",
        "unregister_reboot_notifier(&info->shutdown_notifier);" in rev
        and "mca_destroy_votable(info->usbin_rev_disable_voter);" in rev
        and "cancel_delayed_work_sync(&info->pen_data_handle_work);" in rev,
        "mca_wireless_revchg must unregister reboot notifier, destroy votable, and cancel 14 works")

    jeita = files["xiaomi-modules/mca/mca_strategy/strategy_charger/mca_buckchg_jeita.c"]
    sbk = files["xiaomi-modules/mca/mca_strategy/strategy_charger/mca_strategy_buckchg.c"]
    req("R9_JEITA_BUCKCHG_DRVDATA_AND_REMOVE",
        "platform_set_drvdata(pdev, info);" in jeita and "cancel_delayed_work_sync(&info->monitor_work);" in jeita
        and "platform_set_drvdata(pdev, info);" in sbk
        and "mca_event_block_notify_unregister(MCA_EVENT_TYPE_THERMAL_TEMP" in sbk,
        "mca_buckchg_jeita and mca_strategy_buckchg must set drvdata and clean up ops/notifiers/works")

    sfg = files["xiaomi-modules/mca/mca_strategy/strategy_fg/mca_strategy_fg.c"]
    req("R9_STRATEGY_FG_INIT_BEFORE_DT_AND_REMOVE",
        _idx_before(sfg, "INIT_DELAYED_WORK(&fg->monitor_work, strategy_fg_monitor_workfunc);", "strategy_fg_parse_dt(fg);")
        and "strategy_class_fg_ops_register(NULL, NULL);" in sfg
        and "cancel_delayed_work_sync(&fg->monitor_work);" in sfg,
        "mca_strategy_fg must init all 5 delayed works before parse_dt defer-0 path and fully teardown in remove")

    req("R9_BIZ_CHG_KTHREAD_AND_ROLLBACK",
        "while (!kthread_should_stop())" in bc
        and "kthread_stop(g_charger_event_thread);" in bc
        and "reg_notify_fail5:\n\t(void)mca_event_block_notify_unregister(MCA_EVENT_CHARGE_STATUS,\n\t\t&charger->chg_sts_nb);" in bc
        and "reg_notify_fail3:\n\t(void)mca_event_block_notify_unregister(MCA_EVENT_TYPE_CHARGE_TYPE,\n\t\t&charger->type_change_nb);" in bc
        and "wakeup_source_unregister(charger->online_wake_lock);" in bc,
        "mca_business_charger must stop event kthread cleanly, fix notifier rollback labels, and unregister wake_lock")

    req("R9_KDUMP_MINIDUMP_RESERVED_MEM_NO_WRAP",
        "xr_kdump_reserved_region_present(" in kd
        and "size - 1 <= res.end - addr" in kd
        and "size - 1 <= res.end - addr" in md,
        "xr_kdump and xr_minidump must guard reserved-memory DT with overflow-safe bounds")

    # --- R10: Round-3 independent adversarial review contracts ---
    pdh = files["xiaomi-modules/mca/include/mca/protocol/protocol_pd_class.h"]
    pch = files["xiaomi-modules/mca/include/mca/protocol/protocol_class.h"]
    evh = files["xiaomi-modules/mca/include/mca/common/mca_event.h"]
    sth = files["xiaomi-modules/mca/include/mca/strategy/strategy_class.h"]
    xmh = files["xiaomi-modules/mca/include/mca/battmngr/xm_charger_core.h"]
    req("R10_OS4_ENUMS_UVDM_AND_CHARGER_TYPE",
        "USBPD_UVDM_CMD_INIT = 50" in pdh
        and "USBPD_UVDM_CMD_NAK = 100" in pdh
        and "USBPD_UVDM_REQUEST_PD_DR = 200" in pdh
        and "USBPD_UVDM_RESET_VSAFE0V = 255" in pdh
        and "XM_CHARGER_TYPE_HVDCP2 = 5" in pch
        and "XM_CHARGER_TYPE_PD = 10" in pch
        and "XM_CHARGER_TYPE_PPS = 11" in pch
        and "XM_CHARGER_TYPE_PD_VERIFY = 12" in pch
        and '"POGO",' in bc,
        "UVDM cmds (50/100/200/255) and XM_CHARGER_TYPE_* (0..16 + POGO text) must match OS4 disassembly")
    req("R10_OS4_ENUMS_EVENT_AND_STRATEGY",
        "#define MCA_EVENT_WIRELESS_DISCONNECT\t\t2" in evh
        and "#define MCA_EVENT_WIRELESS_CONNECT\t\t3" in evh
        and "#define MCA_EVENT_CID_DISCONNECT\t\t7" in evh
        and "#define MCA_EVENT_CHARGE_VERIFY_PROCESS_END\t11" in evh
        and "#define MCA_EVENT_THERMAL_BOARD_TEMP_CHANGE\t65" in evh
        and "#define MCA_EVENT_USB_SUSPEND\t\t\t73" in evh
        and "STRATEGY_STATUS_TYPE_CHARGING = 1" in sth
        and "STRATEGY_STATUS_TYPE_QC_TYPE = 3" in sth
        and "STRATEGY_STATUS_TYPE_POWER_MAX = 8" in sth,
        "mca_event.h and strategy_class.h enum values must match OS4 disassembly")
    req("R10_OS4_ENUMS_XM_CHARGER_USB_TYPES",
        "#define POWER_SUPPLY_TYPE_USB_HVDCP\t20" in xmh
        and "#define POWER_SUPPLY_TYPE_USB_FLOAT\t23" in xmh,
        "xm_charger_core.h POWER_SUPPLY_TYPE_USB_{HVDCP..FLOAT} must be 20..23 matching OS4")

    bpsy = files["xiaomi-modules/mca/mca_business/business_battery/mca_battery_psy.c"]
    upsy = files["xiaomi-modules/mca/mca_business/business_charger/mca_charger_usb_psy.c"]
    wpsy = files["xiaomi-modules/mca/mca_business/business_charger/mca_charger_wireless_psy.c"]
    req("R10_PSY_NO_DEVM_DOUBLE_FREE",
        "devm_power_supply_register(" in bpsy
        and "power_supply_unregister(" not in bpsy
        and "devm_power_supply_register(" in upsy
        and "power_supply_unregister(" not in upsy
        and "devm_power_supply_register(" in wpsy
        and "power_supply_unregister(" not in wpsy
        and "power_supply_put(info->usb_psy);" in bpsy
        and "mca_log_charge_log_register(MCA_CHARGE_LOG_ID_BATTERY_INFO, NULL, NULL);" in bpsy
        and "power_supply_put(info->batt_psy);" in upsy
        and "power_supply_put(info->batt_psy);" in wpsy
        and "business_charger_wireless_psy_deinit(charger->wls_psy_info);" in bc,
        "business_{battery,charger} psy must let devm_power_supply_register release once (no manual power_supply_unregister double-free), put refs, and call wireless_psy_deinit")

    req("R10_NUVOLTA_KTHREAD_SHOULD_STOP_WAIT",
        "(chip->thread_active == HANDLE_INT_THREAD_ACTIVE) ||\n\t\t\tkthread_should_stop()" in nuv
        and "disable_irq_wake(chip->power_good_irq);" in nuv_rm,
        "nuvolta_1652 wait_event_interruptible must check kthread_should_stop() and balance disable_irq_wake")

    nano_aw = _fn_body(nano, "Nanosic_Analyse_RawData_work")
    nano_pw = _fn_body(nano, "Nanosic_Power_Distribution_work")
    req("R10_NANOSIC_NO_RAW_GNODEV_IN_WORK",
        "g_nodev->" not in nano_aw
        and "g_nodev->" not in nano_pw
        and "usb_present = false;" in nano_aw
        and "DEFINE_SPINLOCK(g_rawdata_lock);" in nano
        and "DEFINE_MUTEX(rwlock);" in nano,
        "nanosic_platform work handlers must not dereference g_nodev-> directly and must lock buf_tmp + init usb_present")

    qw = files["xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_quick_wireless.c"]
    req("R10_STRATEGY_5DRV_DESTROY_VOTABLES",
        "mca_destroy_votable(info->flip_fcc_voter);" in jeita
        and "strategy_buckchg_destroy_voter(info);" in sbk
        and "mca_destroy_votable(info->multi_chg_cur_voter);" in qc
        and "strategy_wireless_destroy_voter(info);" in bw
        and "mca_destroy_votable(info->multi_chg_cur_voter);" in qw,
        "All 5 MCA strategy drivers must destroy created mca_votable objects on error/remove")

    req("R10_SMARTCHG_BASP_SNAPSHOT_AND_LOCAL_SPEC",
        "smart_charge_validate_baa_snapshot(" in sc
        and "snap = kmalloc(snap_len, GFP_KERNEL);" in sc
        and "\n\tstatic struct mca_smartchg_if_ops *if_ops;" not in sc
        and "memcpy(&spec, baa_para + offset, offsetof(struct smart_batt_spec, steps));" in qc
        and "memcpy(&spec, baa_para + offset, offsetof(struct smart_batt_spec, steps));" in qw,
        "mca_smart_charge must snapshot/pre-validate BASP & quickchg/quick_wls must copy smart_batt_spec locally")

    pdc = files["xiaomi-modules/mca/mca_protocol/protocol_pd/mca_protocol_pd_class.c"]
    req("R10_CROSS_MOD_OPS_AND_DEBUGFS_UNREG",
        "WRITE_ONCE(g_protocol_class_data[protocol].ops, NULL);" in files["xiaomi-modules/mca/mca_protocol/mca_protocol_class.c"]
        and "WRITE_ONCE(g_bc12_ops_data[role].ops, NULL);" in files["xiaomi-modules/mca/mca_platform/mca_platform_bc12_class.c"]
        and "WRITE_ONCE(g_mca_charge_if_ops[type], NULL);" in files["xiaomi-modules/mca/mca_common/mca_charge_interface.c"]
        and "protocol_class_register_ops(ADAPTER_PROTOCOL_PD, NULL, NULL);" in pdc
        and "platform_bc12_class_ops_register(BC12_MAIN_ROLE, NULL, NULL);" in sc66
        and "mca_debugfs_remove_group_locked_detach(" in files["xiaomi-modules/mca/mca_common/mca_sysfs.c"],
        "Cross-module ops classes and mca_sysfs debugfs groups must support symmetric unregister without extra exports")

    xc = files["sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/xm_charger_core.c"]
    req("R10_XM_CHARGER_NULL_CHG_FEATURE",
        "if (g_xm_charger->chg_feature)" in xc
        and "if (!noti_data || !g_xm_charger)" in xc
        and "xm_charger_deinit(charger);" in xc,
        "xm_charger_core must guard NULL chg_feature on PD_VERIFED, guard NULL args, and rollback init")

    req("R10_DFX_MINIDUMP_ATOMIC_AND_KDUMP_GROW",
        "atomic_cmpxchg(&g_xrmd_logbuf_registered, 0, 1)" in md
        and "atomic_cmpxchg(&is_xrmd_in_oops_handler, 0, 1)" in md
        and "if (!stack_vm_area)" in md
        and "if (type->cnt >= type->max)" in kd
        and "if (idx < type->cnt)" in kd,
        "xr_minidump must use atomic_cmpxchg/stack_vm_area guards and xr_kdump must grow inside mem_insert_region")

    req("R10_BQ_SCNPRINTF_CP_VAL_LT1_HEX_MASK",
        "sprintf(&strbuf[idx]" not in bq
        and "scnprintf((char *)strbuf + idx" in bq
        and "else if (val < 1)" in sc77
        and "else if (val < 1)" in sc81
        and "else if (reg_info.count < 1)" not in sc77
        and "else if (reg_info.count < 1)" not in sc81
        and ") & 0x0f;" in pda,
        "bq27z561 must use scnprintf, sc8577/sc8581 must check val < 1, and mca_pd_auth odd nibble must mask & 0x0f")

    # --- R8: QEMU gate 13 fault patterns ---
    qg = files["tests/qemu/run_qemu_k65b_b3c_gate.py"]
    if qg:
        for pat in (
            '"oops"', '"unhandled"', '"cfi"', '"bug"', '"kasan"', '"panic"', '"warn"',
            '"atomic_sleep"', '"refcount"', '"list_corrupt"', '"ubsan"',
            '"sym_crc_mismatch"', '"sym_unknown"',
        ):
            req("R8_QEMU_13_FAULTS", pat in qg, f"run_qemu_k65b_b3c_gate.py missing fault pattern {pat}")
    else:
        req("R8_QEMU_13_FAULTS", False, "tests/qemu/run_qemu_k65b_b3c_gate.py missing")

    return violations


def run_self_test(root: Path) -> bool:
    base = load_files(root)
    mutations = [
        ("R1_KBUILD_NO_INCOMPAT_PTR", "xiaomi-modules/mca/mca_smart_charge/Kbuild", "", "\nccflags-y += -Wno-incompatible-pointer-types\n"),
        ("R1_KBUILD_NO_IMPLICIT_DECL", "xiaomi-modules/mca/mca_smart_charge/Kbuild", "", "\nccflags-y += -Wno-implicit-function-declaration\n"),
        ("R1_KBUILD_NO_UNCOND_WNO_ERROR", "xring-modules/drivers/xr_kdump/Kbuild", "", "\nccflags-y += -Wno-error\n"),
        ("R1_KBUILD_NO_LDFLAGS_STRIP", "xring-modules/drivers/xr_minidump/Kbuild", "", "\nldflags-y += -s\n"),
        ("R1_KBUILD_SELECTORS_B3C", "xiaomi-modules/mca/mca_platform_sysfs/Kbuild", "CONFIG_MCA_XRING_O1_SYSFS", "CONFIG_OTHER"),
        ("R2_INV_BATCH3C_SPLIT", "scripts/generate_k65b_inventory.py", "K65b_Batch3D_Rest", "K65b_Other"),
        ("R2_BLD_GATES_PRESENT", "scripts/build_k65b_b3c_batch_618.py", "-DCONFIG_MIEV_MODULE=1", ""),
        ("R2_BLD_NO_PARTIAL_UNIT_SYMVERS_SKIP", "scripts/build_k65b_b3c_batch_618.py", "ondisk_kcrctab_mismatch_count", "skipped_check"),
        ("R3_ADAPTER_CAP_MAX_7", "xiaomi-modules/mca/include/mca/protocol/protocol_class.h", "#define ADAPTER_CAP_MAX_NR\t\t7", "#define ADAPTER_CAP_MAX_NR\t\t10"),
        ("R3_QTI_USB_TYPES_20_23", "xiaomi-modules/mca/include/mca/protocol/protocol_pd_class.h", "QTI_POWER_SUPPLY_TYPE_USB_FLOAT\t\t23", "QTI_POWER_SUPPLY_TYPE_USB_FLOAT\t\t16"),
        ("R3_WLS_CHIP_VENDOR_OS4", "xiaomi-modules/mca/include/mca/platform/platform_wireless_class.h", "WLS_CHIP_VENDOR_FUDA1661 = 3", "WLS_CHIP_VENDOR_FUDA1661 = 1"),
        ("R3_PATH_CONTROL_BITMASKS", "xiaomi-modules/mca/include/mca/hardware/hw_path_control.h", "PATH_CONTROL_VDD = BIT(4)", "PATH_CONTROL_VDD = 4"),
        ("R4_MIEVENT_LOCK_AND_STRNLEN", "xiaomi-modules/mca/mca_common/mca_charge_mievent.c", "strnlen(", "strlen("),
        ("R4_CHARGER_PART_SYNC_AND_PUT", "xiaomi-modules/mca/mca_shared_memory/charger_partition.c", "cancel_delayed_work_sync(", "cancel_delayed_work("),
        ("R4_EXPD_HRTIMER_AND_UNREG", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/ex_pd_protocol.c", "hrtimer_setup(", "hrtimer_init("),
        ("R4_SC8510_REVERSE_ERR_AND_REMOVE", "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8510/sc8510.c", "unregister_reboot_notifier(&sc->reboot_nb);", ""),
        ("R4_BQ27Z561_REMOVE_UNREG", "xiaomi-modules/mca/mca_hardware_ic/fuelgauge_ic/bq27z561/bq27z561.c", "bq->dev_role, NULL, NULL", "bq->chip_role, NULL, NULL"),
        ("R4_SC96231_INIT_BEFORE_IRQ_AND_REMOVE", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/sc96231_tx.c", "cancel_delayed_work_sync(&chip->ppe_hall_irq_work);", ""),
        ("R4_SC9625_INIT_BEFORE_IRQ_AND_REMOVE", "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/sc9625_tx.c", "cancel_delayed_work_sync(&chip->ppe_hall_irq_work);", ""),
        ("R4_SC6601A_REMOVE_TEARDOWN", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_driver.c", "unregister_subpmic_device_notifier(&sc->subpmic_nb);", ""),
        ("R5_POGO_VOTER_UNLOCK_AND_BOUNDS", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/utils/battmngr_voter.c", "default:\n\t\trc = -EINVAL;\n\t\tgoto out;", "default:\n\t\treturn -EINVAL;"),
        ("R5_POGO_CLASS_PUT_DEVICE", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/utils/platform_class.c", "put_device(&battmg_dev->dev);", "kfree(battmg_dev);"),
        ("R5_NANOSIC_CLAMP_AND_UNREG", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/extSOC/nanosic_platform.c", "if (reg_len > sizeof(reg_data))", "if (0)"),
        ("R5_XM_CHARGER_VOTABLE_ROLLBACK", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/xm_charger_votable.c", "goto err_rollback;", "return rc;"),
        ("R5_MAIN_CHARGE_INIT_AND_REMOVE", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/main_charge.c", ".remove = xm_pogocharge_shutdown,", ""),
        ("R5_BATTMNGR_INIT_REVERSE_REMOVE", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/init/xm_battmngr_init.c", "if (!noti_data || !g_xm_charger)", "if (0)"),
        ("R6_ANTIBURN_SYNC_CANCEL", "xiaomi-modules/mca/mca_hardware_monitor/mca_connector_antiburn.c", "cancel_delayed_work_sync(&conn->monitor_work);", "cancel_delayed_work(&conn->monitor_work);"),
        ("R6_LPD_NULL_GUARD", "xiaomi-modules/mca/mca_hardware_monitor/mca_lpd_detect.c", "if (!g_lpd)\n\t\treturn 0;", ""),
        ("R6_PATH_CTRL_NULL_AND_DEFAULT", "xiaomi-modules/mca/mca_hardware_monitor/mca_path_control.c", "if (!info)\n\t\treturn -ENODEV;", ""),
        ("R6_SMARTCHG_MMAP_AND_BASP", "xiaomi-modules/mca/mca_smart_charge/mca_smart_charge.c", "vma->vm_pgoff != 0 || ", ""),
        ("R6_SMARTCHG_IOCTL_AND_CLASS_ERR", "xiaomi-modules/mca/mca_smart_charge/mca_smart_charge.c", "IS_ERR_OR_NULL(info->smart_charge_class)", "!info->smart_charge_class"),
        ("R6_SMARTCHG_REVERSE_REMOVE", "xiaomi-modules/mca/mca_smart_charge/mca_smart_charge.c", "mutex_destroy(&info->data_lock);", ""),
        ("R6_BASIC_WLS_STRSCPY", "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_basic_wireless.c", "strscpy(buf_tmp, buf, sizeof(buf_tmp));", "memcpy(buf_tmp, buf, strlen(buf));"),
        ("R6_QUICK_WLS_STEP_BOUNDS", "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_quick_wireless.c", "pbatt_spec->step_size > MCA_QUICK_CHARGE_MAX_VOLT_STEP_SIZE", "0"),
        ("R6_QUICK_CHG_STEP_BOUNDS", "xiaomi-modules/mca/mca_strategy/strategy_charger/mca_strategy_quickchg.c", "pbatt_spec->step_size > MCA_QUICK_CHARGE_MAX_VOLT_STEP_SIZE", "0"),
        ("R6_BIZ_CHG_LINK_NAME", "xiaomi-modules/mca/mca_business/business_charger/mca_business_charger.c", '"charger_common"', '"charge_common"'),
        ("R6_PSY_FWNODE_618", "xiaomi-modules/mca/mca_business/business_battery/mca_battery_psy.c", "dev_fwnode(info->dev)", "info->dev->of_node"),
        ("R7_KDUMP_KPROBE_AND_CHECKSUM", "xring-modules/drivers/xr_kdump/xr_kdump.c", "while (i < count)", "while (i <= count)"),
        ("R7_MINIDUMP_KPROBE_AND_TEARDOWN", "xring-modules/drivers/xr_minidump/xr_minidump.c", "synchronize_rcu();", ""),
        ("R8_QEMU_13_FAULTS", "tests/qemu/run_qemu_k65b_b3c_gate.py", '"atomic_sleep"', '"removed"'),
        ("R9_NANOSIC_NO_UBSAN_TEMP_IDX", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/extSOC/nanosic_platform.c", "prev_idx < ARRAY_SIZE(temp_power_45W)", "1"),
        ("R9_NANOSIC_RAW_DATA_INJECT_BOUNDS", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/extSOC/nanosic_platform.c", "len > sizeof(buf_tmp)", "0"),
        ("R9_PD_AUTH_BOUNDED_SSCANF_HEX", "xiaomi-modules/mca/mca_strategy/strategy_pd/mca_pd_auth.c", '"%d,%63s"', '"%d,%s"'),
        ("R9_QUICKCHG_BOUNDED_SSCANF_AND_REMOVE", "xiaomi-modules/mca/mca_strategy/strategy_charger/mca_strategy_quickchg.c", '"%15s %d"', '"%s %d"'),
        ("R9_BASIC_WLS_ARGS_AND_REMOVE", "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_basic_wireless.c", "if (count >= ARRAY_SIZE(args))", "if (0)"),
        ("R9_BQ27Z561_NO_UNBOUNDED_STRCPY", "xiaomi-modules/mca/mca_hardware_ic/fuelgauge_ic/bq27z561/bq27z561.c", "char data[21] = {0};", "char data[20] = {0};"),
        ("R9_EXPD_STRSCPY_AND_PORT0_UNREG", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/ex_pd_protocol.c", "protocol_class_pd_register_ops(TYPEC_PORT_0, NULL, NULL);", "protocol_class_pd_register_ops(info->role, NULL, NULL);"),
        ("R9_PPM_INIT_WORK_BEFORE_DEFER_AND_CANCEL", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/protocol_pd_manager.c", "cancel_delayed_work_sync(&ppm->usb_dwork);", ""),
        ("R9_CP_FREE_IRQ_AND_CANCEL", "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8577/sc8577.c", "free_irq(sc->irq, sc);", ""),
        ("R9_NUVOLTA_REBOOT_UNREG_AND_WORKS", "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/nuvolta_1652.c", "unregister_reboot_notifier(&chip->shutdown_notifier);", ""),
        ("R9_TX_HALL_IRQS_DISABLED", "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/sc9625_tx.c", "disable_irq(chip->hall_ppe_s_irq);", ""),
        ("R9_REVCHG_DT_CHECK_REBOOT_AND_VOTER", "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_wireless_revchg.c", "mca_destroy_votable(info->usbin_rev_disable_voter);", ""),
        ("R9_JEITA_BUCKCHG_DRVDATA_AND_REMOVE", "xiaomi-modules/mca/mca_strategy/strategy_charger/mca_buckchg_jeita.c", "platform_set_drvdata(pdev, info);", ""),
        ("R9_STRATEGY_FG_INIT_BEFORE_DT_AND_REMOVE", "xiaomi-modules/mca/mca_strategy/strategy_fg/mca_strategy_fg.c", "strategy_class_fg_ops_register(NULL, NULL);", ""),
        ("R9_BIZ_CHG_KTHREAD_AND_ROLLBACK", "xiaomi-modules/mca/mca_business/business_charger/mca_business_charger.c", "while (!kthread_should_stop())", "while (1)"),
        ("R9_KDUMP_MINIDUMP_RESERVED_MEM_NO_WRAP", "xring-modules/drivers/xr_kdump/xr_kdump.c", "xr_kdump_reserved_region_present(", "always_true("),
        ("R10_OS4_ENUMS_UVDM_AND_CHARGER_TYPE", "xiaomi-modules/mca/include/mca/protocol/protocol_pd_class.h", "USBPD_UVDM_CMD_INIT = 50", "USBPD_UVDM_CMD_INIT = 11"),
        ("R10_OS4_ENUMS_EVENT_AND_STRATEGY", "xiaomi-modules/mca/include/mca/common/mca_event.h", "#define MCA_EVENT_WIRELESS_DISCONNECT\t\t2", "#define MCA_EVENT_WIRELESS_DISCONNECT\t\t3"),
        ("R10_OS4_ENUMS_XM_CHARGER_USB_TYPES", "xiaomi-modules/mca/include/mca/battmngr/xm_charger_core.h", "#define POWER_SUPPLY_TYPE_USB_HVDCP\t20", "#define POWER_SUPPLY_TYPE_USB_HVDCP\t12"),
        ("R10_PSY_NO_DEVM_DOUBLE_FREE", "xiaomi-modules/mca/mca_business/business_battery/mca_battery_psy.c", "\tinfo->batt_psy = NULL;\n}", "\tpower_supply_unregister(info->batt_psy);\n\tinfo->batt_psy = NULL;\n}"),
        ("R10_NUVOLTA_KTHREAD_SHOULD_STOP_WAIT", "xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/nuvolta_1652.c", "||\n\t\t\tkthread_should_stop()", ""),
        ("R10_NANOSIC_NO_RAW_GNODEV_IN_WORK", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/extSOC/nanosic_platform.c", "nodev->gObject = gObject;", "g_nodev->gObject = gObject;"),
        ("R10_STRATEGY_5DRV_DESTROY_VOTABLES", "xiaomi-modules/mca/mca_strategy/strategy_charger/mca_buckchg_jeita.c", "mca_destroy_votable(info->flip_fcc_voter);", ""),
        ("R10_SMARTCHG_BASP_SNAPSHOT_AND_LOCAL_SPEC", "xiaomi-modules/mca/mca_smart_charge/mca_smart_charge.c", "snap = kmalloc(snap_len, GFP_KERNEL);", "snap = info->mmap_addr;"),
        ("R10_CROSS_MOD_OPS_AND_DEBUGFS_UNREG", "xiaomi-modules/mca/mca_protocol/protocol_pd/mca_protocol_pd_class.c", "protocol_class_register_ops(ADAPTER_PROTOCOL_PD, NULL, NULL);", ""),
        ("R10_XM_CHARGER_NULL_CHG_FEATURE", "sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_pogo/battmngr/xm_charger_core.c", "if (g_xm_charger->chg_feature)", "if (1)"),
        ("R10_DFX_MINIDUMP_ATOMIC_AND_KDUMP_GROW", "xring-modules/drivers/xr_kdump/xr_kdump.c", "if (type->cnt >= type->max)", "if (0)"),
        ("R10_BQ_SCNPRINTF_CP_VAL_LT1_HEX_MASK", "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8577/sc8577.c", "else if (val < 1)", "else if (reg_info.count < 1)"),
    ]
    passed = 0
    for code, rel, old, new in mutations:
        src = base[rel]
        mutated = src.replace(old, new) if old else (src + new)
        viols = evaluate_contracts(root, {rel: mutated})
        codes = {v[0] for v in viols}
        if code in codes:
            passed += 1
        else:
            print(f"[SELFTEST FAIL] mutation did not trigger {code} on {rel} (got {sorted(codes)})", file=sys.stderr)
    print(f"K65B_B3C_CONTRACT_SELFTEST passed={passed}/{len(mutations)}")
    return passed == len(mutations)


def main() -> int:
    ap = argparse.ArgumentParser(description="Static contract gate for XRING O1 K-6.5b-Batch3C.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    root = Path(args.repo_root).resolve()

    ok = True
    if args.self_test:
        ok = run_self_test(root) and ok
    viols = evaluate_contracts(root)
    print(f"K65B_B3C_CONTRACTS violations={len(viols)}")
    for c, m in viols:
        print(f"  [{c}] {m}", file=sys.stderr)
    return 0 if (ok and not viols) else 1


if __name__ == "__main__":
    raise SystemExit(main())
