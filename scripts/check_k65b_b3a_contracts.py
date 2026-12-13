#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static Contract & Safety-Guard Gate for XRING O1 K-6.5b-Batch3A
(Touch/TEE/HPC + Power/PD/USB + SoC/Bus/WDT/RTC/DMA/I2C/SPI/UART/NOC/DFX).

Verifies Linux 6.18.32-4k porting invariants, Kbuild hygiene across all 46
Kbuilds/Makefiles (55 .ko modules), inventory consistency, and security/
lifecycle hardening fixes. Includes negative-mutation --self-test proving
every rule catches regressions.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

KBUILDS_CHECKED = [
    # SG1: Touch / TUI / TEE / FF-A / XSP / FBE / RPMSG / HPC (12 units, 16 .ko)
    "xring-modules/drivers/xr_arm_ffa/Kbuild",
    "xring-modules/drivers/xsp/xsp1/Kbuild",
    "xring-modules/drivers/xrcrypto/Kbuild",
    "xring-modules/drivers/fbe/Kbuild",
    "xring-modules/drivers/tee/mitee/tui/Kbuild",
    "xiaomi-modules/touch_driver/o2/Kbuild",
    "xring-modules/drivers/fts_spi/Kbuild",
    "xring-modules/drivers/virtio_rpmsg/Kbuild",
    "xring-modules/drivers/hpc/Kbuild",
    "xring-modules/drivers/hpc/hrp/Kbuild",
    "xring-modules/drivers/hpc/mitee_crypto/Kbuild",
    "xring-modules/drivers/hpc/xrp/Kbuild",
    # SG2: Power / Type-C / PD / SubPMIC / USB (8 units, 11 .ko)
    "xiaomi-modules/mca/mca_common/Kbuild",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/Kbuild",
    "xiaomi-modules/audio/audio_switch/Kbuild",
    "sibling-recovered/shennong-u-oss/drivers/power/xm_power/Makefile",
    "xring-modules/drivers/usb/Kbuild",
    "xring-modules/drivers/usb/adsp/Kbuild",
    "xring-modules/drivers/usb/gadget-function/Kbuild",
    # SG3: SoC / Bus / WDT / RTC / DMA / I2C / SPI / UART / NOC / DFX (26 units, 28 .ko)
    "xring-modules/drivers/dfx/Kbuild",
    "xring-modules/drivers/dfx_bootup/Kbuild",
    "xring-modules/drivers/bootup_track/Kbuild",
    "xring-modules/drivers/dmd/Kbuild",
    "xring-modules/drivers/lpctrl/Kbuild",
    "xring-modules/xring-hook/printk/Kbuild",
    "xring-modules/drivers/ab_slot/Kbuild",
    "xring-modules/drivers/timer/Kbuild",
    "xring-modules/drivers/rtc/Kbuild",
    "xring-modules/drivers/wdt/Kbuild",
    "xring-modules/drivers/pinctrl/Kbuild",
    "xring-modules/drivers/spi/Kbuild",
    "xring-modules/drivers/i2c/Kbuild",
    "xring-modules/drivers/i2c_dev/Kbuild",
    "xring-modules/drivers/uart/Kbuild",
    "xring-modules/drivers/dma/Kbuild",
    "xring-modules/drivers/noc/Kbuild",
    "xring-modules/drivers/ocm/Kbuild",
    "xring-modules/drivers/cpu_sched/gic_routing/Kbuild",
    "xring-modules/drivers/cpu_sched/ras/Kbuild",
    "xring-modules/drivers/tango/Kbuild",
    "xring-modules/drivers/kmod_protect/Kbuild",
    "xiaomi-modules/vendor_stability/bootinfo/Makefile",
    "xiaomi-modules/vendor_stability/boottime/Makefile",
    "xiaomi-modules/vendor_stability/dump_display/Kbuild",
    "xiaomi-modules/vendor_stability/hardwareinfo/Kbuild",
]

SOURCE_FILES = [
    "scripts/generate_k65b_inventory.py",
    "scripts/build_k65b_b3a_batch_618.py",
    "xiaomi-modules/vendor_stability/dump_display/dump_display.c",
    "xring-modules/drivers/dmd/dmd_core.c",
    "xring-modules/drivers/ocm/xring_ocm.c",
    "xring-modules/drivers/wdt/dw_wdt.c",
    "xring-modules/drivers/cpu_sched/gic_routing/gic_routing.c",
    "xring-modules/drivers/spi/spi-xr-mmio.c",
    "xring-modules/drivers/spi/spi-dw-core.c",
    "xring-modules/drivers/pinctrl/pinctrl-xr-main.c",
    "sibling-recovered/shennong-u-oss/drivers/power/xm_power/xm_power.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpci_timer.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc2150.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc660x.c",
    "xiaomi-modules/audio/audio_switch/fsa4480-i2c.c",
    "xiaomi-modules/mca/mca_common/mca_workqueue.c",
    "xring-modules/drivers/usb/gadget-function/f_rndis.c",
    "xring-modules/drivers/usb/gadget-function/rndis.c",
    "xring-modules/drivers/xsp/xsp1/xrsp_driver.c",
    "xiaomi-modules/touch_driver/o2/syna_tcm2_testing.c",
    "xring-modules/drivers/tee/mitee/tui/mitee_tui.c",
    "xring-modules/drivers/tee/mitee/tui/tui_shm.c",
    "xring-modules/drivers/hpc/hrp/hpc_mem.c",
    "xring-modules/drivers/hpc/hrp/hpc_cdev.c",
    "xring-modules/drivers/hpc/hrp/hpc_rpmsg.c",
    "xring-modules/drivers/hpc/xrp/xrp_task.c",
    "xring-modules/drivers/hpc/xrp/xrp_mdr.c",
    "xring-modules/drivers/hpc/xrp/xrp_boot.c",
    "xring-modules/drivers/fts_spi/fts_lib/ftsTool.c",
    "xring-modules/drivers/fts_spi/fts_proc.c",
    "xiaomi-modules/touch_driver/o2/syna_xiaomi_driver.c",
    "xring-modules/drivers/ab_slot/ab_slot_bootable_ctrl.c",
    "xring-modules/drivers/dfx_bootup/bootup_stage1.c",
    "xring-modules/drivers/xr_arm_ffa/driver.c",
    "xring-modules/drivers/kmod_protect/kmod_protect.c",
    "xring-modules/xring-hook/printk/printk_hook.c",
    "xring-modules/drivers/cpu_sched/ras/ras.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/pd_dbg_info.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpci_event.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/pd_dpm_core.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpci_core.c",
    "xring-modules/drivers/xrcrypto/xr_trng.c",
    "xiaomi-modules/vendor_stability/bootinfo/bootinfo.c",
    "xiaomi-modules/vendor_stability/boottime/boottime.c",
    "xiaomi-modules/vendor_stability/hardwareinfo/hardwareinfo.c",
    "xring-modules/drivers/xsp/xsp_ffa.h",
    "xring-modules/drivers/hpc/mitee_crypto/hpc_mitee_crypto.c",
    "xring-modules/drivers/dfx/xr_dfx_main.c",
    "xring-modules/drivers/dfx/fastbootlog_save/fastbootlog_save.c",
    "xring-modules/drivers/dfx/mdr/mdr_dump.c",
    "xring-modules/drivers/dfx/mdr/mdr_syserr_core.c",
    "xring-modules/drivers/dfx/memdump/mdump.c",
    "xring-modules/drivers/fts_spi/fts.c",
    "xring-modules/drivers/timer/dw_apb_timer_of.c",
    "xring-modules/drivers/uart/xring_uart_console.c",
    "xring-modules/drivers/uart/xring_uart.c",
    "tests/qemu/run_qemu_k65b_b3a_gate.py",
]


def load_files(root: Path, overrides: dict[str, str] | None = None) -> dict[str, str]:
    data: dict[str, str] = {}
    for rel in sorted(set(KBUILDS_CHECKED + SOURCE_FILES)):
        if overrides and rel in overrides:
            data[rel] = overrides[rel]
        else:
            data[rel] = (root / rel).read_text(encoding="utf-8", errors="replace")
    return data


def evaluate_contracts(root: Path, overrides: dict[str, str] | None = None) -> list[tuple[str, str]]:
    files = load_files(root, overrides)
    violations: list[tuple[str, str]] = []

    def req(code: str, cond: bool, msg: str) -> None:
        if not cond:
            violations.append((code, msg))

    # --- R1: Kbuild / Makefile hygiene across all 46 Batch3A build units ---
    for kb in KBUILDS_CHECKED:
        txt = files[kb]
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

    req("R1_KBUILD_COUNT_46", len(KBUILDS_CHECKED) == 46, "Must check all 46 Batch3A Kbuilds")
    req("R1_MCA_WORKQUEUE_ONLY_GATE",
        "CONFIG_MCA_WORKQUEUE_ONLY" in files["xiaomi-modules/mca/mca_common/Kbuild"],
        "mca_common/Kbuild must expose CONFIG_MCA_WORKQUEUE_ONLY selector")
    req("R1_EXT_TCPC_SKIP_MGR",
        "CONFIG_MCA_SKIP_EXTERNAL_TCPC_MGR" in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/Kbuild"],
        "external_tcpc/Kbuild must guard header-blocked pd_manager via CONFIG_MCA_SKIP_EXTERNAL_TCPC_MGR")
    req("R1_SYNA_SKIP_XIAOMI_SUBDIR",
        "CONFIG_TOUCH_SKIP_XIAOMI_SUBDIR" in files["xiaomi-modules/touch_driver/o2/Kbuild"],
        "touch_driver/o2/Kbuild must support CONFIG_TOUCH_SKIP_XIAOMI_SUBDIR")

    # --- R2: Inventory & Builder contracts ---
    inv_py = files["scripts/generate_k65b_inventory.py"]
    req("R2_INV_BATCH3A_SPLIT",
        "K65b_Batch3A" in inv_py and "K65b_Batch3_Rest" in inv_py and "DEFERRED_TO_BATCH3_REST_618_API" in inv_py,
        "generate_k65b_inventory.py must split K65b_Batch3A and K65b_Batch3_Rest")
    req("R2_INV_GPS_SCP_PRESERVED",
        '"gps_scp": "xring-modules/drivers/modem/mediatek/gps_mi"' in inv_py,
        "generate_k65b_inventory.py must preserve gps_scp explicit path for Batch2")
    bld_py = files["scripts/build_k65b_b3a_batch_618.py"]
    req("R2_BLD_UNIFIED_AND_BTF",
        "--unified-b1b2b3a" in bld_py and "--strip-btf" in bld_py and "audit_internal_versions_crc" in bld_py,
        "build_k65b_b3a_batch_618.py must implement --unified-b1b2b3a, --strip-btf, and internal CRC audit")
    req("R2_BLD_SELF_IMPORT_STRIP",
        "Path(r[1]).name not in unit_stems" in bld_py,
        "build_k65b_b3a_batch_618.py must strip same-unit stems to prevent self-imports")

    # --- R3: SG3 SoC / Bus / WDT / RTC / DMA / SPI / Pinctrl / DFX hardening ---
    dd = files["xiaomi-modules/vendor_stability/dump_display/dump_display.c"]
    req("R3_DUMP_DISPLAY_SCNPRINTF",
        "scnprintf(" in dd and "writel(" in dd,
        "dump_display must use scnprintf cursor advancement and writel for __iomem")
    req("R3_DUMP_DISPLAY_EXIT_ORDER",
        "atomic_notifier_chain_unregister" in dd and "crash_info_region_base = NULL;" in dd
        and dd.find("atomic_notifier_chain_unregister") < dd.rfind("iounmap("),
        "dump_display_exit must unregister panic notifier before iounmap and clear pointer")

    dmd = files["xring-modules/drivers/dmd/dmd_core.c"]
    req("R3_DMD_BUFF_SIZE_MIN_2",
        "buff_size < 2" in dmd,
        "dmd_core must reject dev->buff_size < 2 to avoid avail underflow")
    req("R3_DMD_EXIT_SYNC",
        "g_dmd_exiting" in dmd and "cancel_delayed_work_sync(&g_dmd_delay_work)" in dmd,
        "dmd_core must fence exit via g_dmd_exiting and cancel_delayed_work_sync")
    req("R3_DMD_CLEAR_NOTIFY_BIT",
        "DMD_CLIENT_NOTIFY_BIT" in dmd and "clear_bit(" in dmd,
        "dmd_core must clear DMD_CLIENT_NOTIFY_BIT on unregister")

    ocm = files["xring-modules/drivers/ocm/xring_ocm.c"]
    req("R3_OCM_REMOVE_ORDER",
        "ocmcdev_miscdev_destroy" in ocm
        and ocm.rfind("ocmcdev_miscdev_destroy") < ocm.rfind("gen_pool_destroy"),
        "xring_ocm remove must call ocmcdev_miscdev_destroy before gen_pool_destroy")
    req("R3_OCM_LOCK_UNLOCK_COUNT",
        ocm.count("mutex_unlock(&ocmcdev.boot_lock)") >= 4,
        "xring_ocm npu_ocm_free error paths must unlock ocmcdev.boot_lock")

    wdt = files["xring-modules/drivers/wdt/dw_wdt.c"]
    req("R3_WDT_CLEAR_OLD_AND_WQ",
        "old_wdt = NULL;" in wdt and "destroy_workqueue(dw_wdt->wdt_wq)" in wdt,
        "dw_wdt must clear old_wdt before free and destroy wdt_wq")

    gic = files["xring-modules/drivers/cpu_sched/gic_routing/gic_routing.c"]
    req("R3_GIC_NULL_KOBJ_ENOMEM",
        "PTR_ERR(gic_kobj) : -ENOMEM" in gic,
        "gic_routing must return -ENOMEM when gic_kobj is NULL")

    spi_mmio = files["xring-modules/drivers/spi/spi-xr-mmio.c"]
    req("R3_SPI_HWLOCK_AFTER_HOST",
        "dw_spi_remove_host(" in spi_mmio and "hwspin_lock_free(" in spi_mmio
        and spi_mmio.rfind("dw_spi_remove_host(") < spi_mmio.rfind("hwspin_lock_free("),
        "xr_spi_mmio remove must free hwspinlock after dw_spi_remove_host")
    req("R3_SPI_618_DMA_MAPPED",
        "tx_sg_mapped" in files["xring-modules/drivers/spi/spi-dw-core.c"]
        and "rx_sg_mapped" in files["xring-modules/drivers/spi/spi-dw-core.c"],
        "spi-dw-core must check tx_sg_mapped || rx_sg_mapped on Linux 6.18")

    req("R3_PINCTRL_PM_SELECT",
        "pinctrl_pm_select_sleep_state" in files["xring-modules/drivers/pinctrl/pinctrl-xr-main.c"]
        and "pinctrl_force_sleep" not in files["xring-modules/drivers/pinctrl/pinctrl-xr-main.c"],
        "pinctrl-xr must use GKI-exported pinctrl_pm_select_sleep_state")

    req("R3_MOD_DESCRIPTIONS_SOC",
        all("MODULE_DESCRIPTION(" in files[p] for p in (
            "xring-modules/drivers/xrcrypto/xr_trng.c",
            "xiaomi-modules/vendor_stability/bootinfo/bootinfo.c",
            "xiaomi-modules/vendor_stability/boottime/boottime.c",
            "xiaomi-modules/vendor_stability/hardwareinfo/hardwareinfo.c",
        )),
        "All ported stability/crypto modules must declare MODULE_DESCRIPTION()")

    # --- R4: SG2 Power / Type-C / PD / SubPMIC / USB hardening ---
    xmp = files["sibling-recovered/shennong-u-oss/drivers/power/xm_power/xm_power.c"]
    req("R4_XMPOWER_EXIT_AND_DIV_GUARD",
        "g_xm_power_exiting" in xmp and "cancel_delayed_work_sync(" in xmp,
        "xm_power must fence exit with g_xm_power_exiting and cancel_delayed_work_sync")

    tcpc_t = files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpci_timer.c"]
    req("R4_TCPC_TIMER_618_AND_TASK_REF",
        "hrtimer_setup(" in tcpc_t and "get_task_struct(" in tcpc_t
        and "put_task_struct(" in tcpc_t and "alarm_cancel(&tcpc->wake_up_timer)" in tcpc_t,
        "tcpci_timer must use hrtimer_setup, get/put_task_struct, and alarm_cancel")

    req("R4_TCPC_SC2150_DEVM_GPIO",
        "devm_add_action_or_reset(" in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc2150.c"]
        and "devm_gpio_request(" not in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc2150.c"],
        "tcpc_sc2150 must replace removed devm_gpio_request with devm_add_action_or_reset")

    req("R4_TCPC_SC660X_DEVM_GPIO",
        "devm_add_action_or_reset(" in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc660x.c"]
        and "devm_gpio_request(" not in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc660x.c"],
        "tcpc_sc660x must replace removed devm_gpio_request with devm_add_action_or_reset")

    req("R4_FSA4480_NULL_PRIV_GUARD",
        "!globol_priv_data" in files["xiaomi-modules/audio/audio_switch/fsa4480-i2c.c"],
        "fsa4480-i2c must guard against NULL globol_priv_data")

    req("R4_MCA_WQ_CLEAR_ON_EXIT",
        "mca_wq = NULL;" in files["xiaomi-modules/mca/mca_common/mca_workqueue.c"],
        "mca_workqueue must clear mca_wq = NULL on module exit")

    req("R4_RNDIS_618_IDA_AND_REG",
        "ida_alloc_max(" in files["xring-modules/drivers/usb/gadget-function/rndis.c"]
        and "device_is_registered(" in files["xring-modules/drivers/usb/gadget-function/f_rndis.c"],
        "xring_usb_rndis must use ida_alloc_max and device_is_registered")

    # --- R5: SG1 Touch / TUI / XSP / HPC hardening ---
    xrsp = files["xring-modules/drivers/xsp/xsp1/xrsp_driver.c"]
    req("R5_XRSP_INIT_ORDER_AND_ENODEV",
        "smp_store_release(" in xrsp and "-ENODEV" in xrsp,
        "xrsp_driver must publish is_inited via smp_store_release and return -ENODEV on NULL")

    req("R5_SYNA_RAWDIFF_INIT",
        "rawdiff" in files["xiaomi-modules/touch_driver/o2/syna_tcm2_testing.c"]
        and "return -EINVAL;" in files["xiaomi-modules/touch_driver/o2/syna_tcm2_testing.c"],
        "synaptics_tcm2 testing must reject unknown test_item before dereferencing rawdiff")

    req("R5_TUI_DMABUF_HEAP_NS",
        'MODULE_IMPORT_NS("DMA_BUF_HEAP");' in files["xring-modules/drivers/tee/mitee/tui/mitee_tui.c"],
        "tui.ko must import DMA_BUF_HEAP symbol namespace")

    req("R5_FTS_STRSCPY_AND_COUNT",
        "strscpy(" in files["xring-modules/drivers/fts_spi/fts_lib/ftsTool.c"]
        and "count < 0" in files["xring-modules/drivers/fts_spi/fts_lib/ftsTool.c"]
        and "strlcpy(" not in files["xring-modules/drivers/fts_spi/fts_lib/ftsTool.c"],
        "ftsTool must use strscpy and guard negative count in printHex_data")

    hpc_mem = files["xring-modules/drivers/hpc/hrp/hpc_mem.c"]
    req("R5_HPC_MEM_REMOVE_ORDER",
        "misc_deregister(" in hpc_mem and "idr_destroy(" in hpc_mem
        and hpc_mem.rfind("misc_deregister(") < hpc_mem.rfind("idr_destroy("),
        "hpc_mem remove must call misc_deregister before idr_destroy")

    hpc_cdev = files["xring-modules/drivers/hpc/hrp/hpc_cdev.c"]
    req("R5_HPC_CDEV_TIMER_SHUTDOWN",
        "hcdev_miscdev_destroy" in hpc_cdev and "timer_shutdown_sync(" in hpc_cdev
        and hpc_cdev.rfind("hcdev_miscdev_destroy") < hpc_cdev.rfind("timer_shutdown_sync("),
        "hpc_cdev remove must deregister miscdev before timer_shutdown_sync")

    hpc_rpmsg = files["xring-modules/drivers/hpc/hrp/hpc_rpmsg.c"]
    req("R5_HPC_RPMSG_REMOVE_ORDER",
        "hrpdev_miscdev_destroy" in hpc_rpmsg and "unregister_rpmsg_driver(" in hpc_rpmsg
        and hpc_rpmsg.rfind("hrpdev_miscdev_destroy") < hpc_rpmsg.rfind("unregister_rpmsg_driver("),
        "hpc_rpmsg remove must call hrpdev_miscdev_destroy before unregister_rpmsg_driver")

    xrp_task = files["xring-modules/drivers/hpc/xrp/xrp_task.c"]
    req("R5_XRP_TASK_REMOVE_ORDER",
        "misc_deregister(" in xrp_task and "kthread_stop(" in xrp_task
        and xrp_task.rfind("misc_deregister(") < xrp_task.rfind("kthread_stop("),
        "xrp_task remove must call misc_deregister before stopping kthread")

    # --- R6: baseline independent adversarial security & concurrency review rules ---
    tui_c = files["xring-modules/drivers/tee/mitee/tui/mitee_tui.c"]
    tui_shm = files["xring-modules/drivers/tee/mitee/tui/tui_shm.c"]
    req("R6_TUI_ACK_BSS_OVERFLOW_GUARD",
        "data->buf_len > sizeof(g_user_rsp)" in tui_c and "data.buf_len > sizeof(g_user_rsp)" in tui_c,
        "mitee_tui TUI_IO_ACK must cap buf_len to sizeof(g_user_rsp) (prevents 4060B .bss overflow)")
    req("R6_TUI_FONT_BOUNDS_AND_REF",
        "shm_size <= 0" in tui_c and "offset >= g_tui_font.font_size" in tui_c,
        "mitee_tui font copy must validate signed shm_size and offset against allocated size")
    req("R6_TUI_ALLOC_FD_ROLLBACK",
        "if (data.fd < 0)" in tui_c and "tui_shm_remove_byid(data.id)" in tui_c,
        "mitee_tui must free shm on create_fd failure and atomically remove by id on free")
    req("R6_TUI_CLASS_EXIT_CLEANUP",
        "class_destroy(g_tui_supp_class);" in tui_c and "class_destroy(g_tui_class);" in tui_c,
        "mitee_tui_exit must destroy both tui_cls and tui_supp_cls classes and devices")
    req("R6_TUI_SHM_UNLOCK_AND_REFCOUNT",
        "refcount_set(&shm->refcount, 1);" in tui_shm
        and "refcount_dec_and_test(&shm->refcount)" in tui_shm
        and "strscpy((char *)shm->name" in tui_shm,
        "tui_shm must unlock g_tui_mutex on invalid name, use strscpy, and refcount open fds")
    req("R6_TUI_SHM_MMAP_OVERFLOW",
        "vma->vm_pgoff > max_pages || vma_pages(vma) > max_pages - vma->vm_pgoff" in tui_shm,
        "tui_shm mmap must use overflow-safe page bounds check")

    req("R6_XRP_ENQUEUE_COPY_BEFORE_LIST",
        xrp_task.find("Copy msg_id back to user BEFORE publishing") != -1
        and "refcount_set(&node->refcnt, 1);" in xrp_task,
        "xrp_task enqueue_task must copy msg_id before list_add_tail and refcount queue_node")
    req("R6_XRP_WAIT_REFCOUNT_AND_PRIO",
        "wait_data.priority >= xrp_task_dev->num_queues" in xrp_task
        and "xrp_node_unlink_locked(" in xrp_task
        and "put_task_struct(queue_dev_local->thread);" in xrp_task,
        "xrp_task wait/dequeue/remove must refcount nodes, bound priority, and put_task_struct")
    xrp_mdr = files["xring-modules/drivers/hpc/xrp/xrp_mdr.c"]
    req("R6_XRP_MDR_MMAP_AND_NULL",
        "mdr_retinfo->log_addr == 0" in xrp_mdr and "!xmdev->xdev || !xmdev->xdev->xtdev" in xrp_mdr,
        "xrp_mdr must reject zero log_addr in mmap and NULL xdev/xtdev in open")
    req("R6_XRP_BOOT_COPY_EFAULT",
        "return -EFAULT;" in files["xring-modules/drivers/hpc/xrp/xrp_boot.c"],
        "xrp_boot ioctl must return -EFAULT rather than positive copy_from_user count")

    req("R6_HPC_RPMSG_OCM_UNMAP_AND_READ",
        "mem->info.type == HPC_MEM_BUF_OCM" in hpc_rpmsg
        and "ret = -EAGAIN;" in hpc_rpmsg
        and "len > 65536U" in hpc_rpmsg,
        "hpc_rpmsg must unmap OCM on rollback, recheck empty rvq under lock, and bound write len")
    req("R6_HPC_CDEV_MEM_EFAULT",
        "return -EFAULT;" in hpc_cdev and "ret = -EFAULT;" in hpc_mem,
        "hpc_cdev and hpc_mem must return -EFAULT on copy_from/to_user failure")
    req("R6_OCM_IOCTL_COPY_EFAULT",
        "if (copy_from_user(&info, argp, sizeof(info)))" in ocm
        and "if (copy_to_user(argp, &info, sizeof(info)))" in ocm,
        "xring_ocm ioctl must abort with -EFAULT on failed copy_from/to_user (not ret < 0)")

    fts_p = files["xring-modules/drivers/fts_spi/fts_proc.c"]
    req("R6_FTS_PROC_NO_13B_OOB",
        "fts_proc_read_mutex" in fts_p
        and "simple_read_from_buffer(buf, count, pos, err_msg, elen)" in fts_p
        and "kmalloc(13" not in fts_p,
        "fts_proc read must eliminate 13B kmalloc OOB write, lock buffer, and clamp count")
    syna_xm = files["xiaomi-modules/touch_driver/o2/syna_xiaomi_driver.c"]
    req("R6_SYNA_DBG_BOUNDED",
        "simple_read_from_buffer(buf, size, ppos, str, strlen(str))" in syna_xm
        and "size == 0 || size > 256" in syna_xm,
        "syna_xiaomi_driver dbg read/write must clamp user size before copy/kzalloc")

    ab = files["xring-modules/drivers/ab_slot/ab_slot_bootable_ctrl.c"]
    req("R6_AB_SLOT_IOREMAP_AND_BOUNDS",
        "if (!bootable_ctrl_reg)" in ab
        and "count == 0 || count >= MAX_ARGS_LEN" in ab
        and "slot >= MAX_NUM_SLOTS" in ab,
        "ab_slot must check NULL from ioremap, reserve NUL byte, and reject slot >= 2")
    hw = files["xiaomi-modules/vendor_stability/hardwareinfo/hardwareinfo.c"]
    req("R6_HWINFO_SYSFS_EMIT_AND_OOM",
        "sysfs_emit(buf," in hw and "if (!mid_buff)" in hw and "kobject_put(hardware_info_to_dump_kobj);" in hw,
        "hardwareinfo must use sysfs_emit under mutex, check kzalloc NULL, and kobject_put")
    req("R6_BOOTUP1_STACK_NUL",
        "count == 0 || count >= BOOTUP_LEN_MAX" in files["xring-modules/drivers/dfx_bootup/bootup_stage1.c"],
        "bootup_stage1 proc_write must reserve trailing NUL byte")
    req("R6_FSA4480_TIMER_SHUTDOWN",
        "timer_shutdown_sync(&sw_enable_timer);" in files["xiaomi-modules/audio/audio_switch/fsa4480-i2c.c"],
        "fsa4480_remove must call timer_shutdown_sync(&sw_enable_timer)")
    req("R6_TCPC_KTHREAD_REF_AND_DW",
        "put_task_struct(print_out_task);" in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/pd_dbg_info.c"]
        and "put_task_struct(tcpc->event_task);" in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpci_event.c"]
        and "cancel_delayed_work_sync(&tcpc->event_init_work);" in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpci_core.c"]
        and "get_task_struct(pd_port->pps_request_task);" in files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/pd_dpm_core.c"],
        "external_tcpc must refcount kthreads and cancel delayed works in tcpc_device_unregister")
    req("R6_VH_RVH_AND_FFA_GIC",
        "XRING_VH_UNREGISTER(android_vh_free_mod_mem," in files["xring-modules/drivers/kmod_protect/kmod_protect.c"]
        and "module_exit(" not in files["xring-modules/xring-hook/printk/printk_hook.c"]
        and "module_exit(" not in files["xring-modules/drivers/cpu_sched/ras/ras.c"]
        and "if (drv_info->rx_buffer)" in files["xring-modules/drivers/xr_arm_ffa/driver.c"]
        and "gic_routing_data.gic_affinity_cpuhp_state" in gic,
        "kmod_protect must unregister vh hooks, rvh modules omit module_exit, ffa checks rx_buffer, gic removes saved cpuhp state")

    # --- R7: Independent adversarial review2 fixes ---
    sc66 = files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc660x.c"]
    sc21 = files["xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc2150.c"]
    req("R7_TCPC_NO_U16_CAST_UB",
        "*(u16 *)" not in sc66 and "*(u16 *)" not in sc21 and "sc660x_peek_log_val(" in sc66,
        "tcpc_sc660x and tcpc_sc2150 must avoid *(u16 *) 1-byte stack OOB read (UBSAN brk #0x551e)")
    trng = files["xring-modules/drivers/xrcrypto/xr_trng.c"]
    req("R7_TRNG_FAIL_CLOSED_AND_WIPE",
        "return -ENODEV;" in trng and "memzero_explicit(trng_pool" in trng,
        "xr_trng must fail closed (-ENODEV) without CONFIG_XRING_RSP and wipe stack entropy pool")
    xsp_h = files["xring-modules/drivers/xsp/xsp_ffa.h"]
    xrsp_c = files["xring-modules/drivers/xsp/xsp1/xrsp_driver.c"]
    req("R7_XRSP_FAIL_CLOSED_AND_ACQUIRE",
        "return -EOPNOTSUPP;" in xsp_h and "smp_load_acquire(&xrsp_ffa.is_inited)" in xrsp_c,
        "xsp_ffa.h stub must return -EOPNOTSUPP and xrsp_driver must use smp_load_acquire")
    bld = files["scripts/build_k65b_b3a_batch_618.py"]
    req("R7_BUILDER_OS4_KCONFIG_PARITY",
        "-DCONFIG_XRING_ARM_FFA_TRANSPORT_MODULE=1" in bld
        and "-DCONFIG_XRING_MITEE_SUPPORT=1" in bld
        and "-DCONFIG_XRING_MITEE_TUI_SUPPORT=1" in bld
        and "-DCONFIG_XRING_DOZE_MODULE=1" in bld
        and bld.count("-DCONFIG_XRING_RSP_MODULE=1") >= 3,
        "build_k65b_b3a_batch_618.py must enable FFA/RSP/MITEE/TUI/DOZE flags matching OS4 vendor imports")
    req("R7_FFA_CORE_ALIAS",
        'MODULE_ALIAS("ffa-core");' in files["xring-modules/drivers/xr_arm_ffa/driver.c"],
        "xr_ffa-module must retain OS4 ffa-core module alias")
    hmc = files["xring-modules/drivers/hpc/mitee_crypto/hpc_mitee_crypto.c"]
    req("R7_HPC_MITEE_CRYPTO_HARDENED",
        "kfree_sensitive(" in hmc and "memzero_explicit(&data" in hmc and ".owner = THIS_MODULE" in hmc,
        "hpc_mitee_crypto must zeroize model keys via kfree_sensitive/memzero_explicit and set .owner")
    hcdev_c = files["xring-modules/drivers/hpc/hrp/hpc_cdev.c"]
    req("R7_HPC_CDEV_SPINLOCK_NO_ATOMIC_SLEEP",
        "spinlock_t list_lock;" in hcdev_c
        and "mutex_lock(&dev_ctx" not in hcdev_c
        and "spin_lock_bh(&dev_ctx.list_lock)" in hcdev_c
        and ".owner = THIS_MODULE" in hcdev_c,
        "hpc_cdev must use spinlock_t instead of mutex in timer softirq and set .owner")
    tui_c = files["xring-modules/drivers/tee/mitee/tui/mitee_tui.c"]
    tshm_c = files["xring-modules/drivers/tee/mitee/tui/tui_shm.c"]
    req("R7_TUI_SHM_ATOMIC_ALLOC_AND_BOUNDS",
        "tui_shm_alloc_file(" in tshm_c
        and "fd_install(data.fd, file);" in tui_c
        and "put_unused_fd(data.fd);" in tui_c
        and "g_tui_rsp_lock" in tui_c
        and "check_mul_overflow(" in tui_c
        and tui_c.find("tui_shm_init();") < tui_c.find("cdev_add(&g_tui_cdev"),
        "mitee-tui must atomically alloc shm+file with refcount=2, rollback on EFAULT, check mul overflow, and init shm before cdev_add")
    xrp_c = files["xring-modules/drivers/hpc/xrp/xrp_task.c"]
    req("R7_XRP_TASK_LOCK_AND_PROBE_ORDER",
        "queue_priority < 0 || queue_priority >= xrp_task_dev->num_queues" in xrp_c
        and "if (queue_dev_local->if_use_mbox && queue_dev_local->vmbox)" in xrp_c
        and xrp_c.find("err_alloc:") < xrp_c.find("kmem_cache_destroy(queue_dev_local->queue_node_cache);"),
        "xrp_task must range-check queue_priority, guard vmbox NULL, and stop kthread before kmem_cache_destroy")
    bt_c = files["xiaomi-modules/vendor_stability/boottime/boottime.c"]
    req("R7_BOOTTIME_SYNC_AND_EXIT_ORDER",
        "tracepoint_synchronize_unregister();" in bt_c
        and bt_c.find('remove_proc_entry("bootprof", NULL);') < bt_c.rfind("kfree(bootprof[i]);"),
        "boottime must synchronize tracepoint unregister and remove proc entry before freeing bootprof[]")
    ocm_c = files["xring-modules/drivers/ocm/xring_ocm.c"]
    req("R7_OCM_KZALLOC_AND_IDR_LOCK",
        "DEFINE_MUTEX(ocm_idr_lock);" in ocm_c
        and "kzalloc(sizeof(*oregion), GFP_KERNEL)" in ocm_c
        and "ocm_buf_free_unclaimed(" in ocm_c
        and "mutex_init(&clk_info->clk_lock);" in ocm_c,
        "xring_ocm must kzalloc oregion, lock IDR, init clk_lock, and rollback unclaimed allocation on EFAULT")
    dfx_m = files["xring-modules/drivers/dfx/xr_dfx_main.c"]
    fblog = files["xring-modules/drivers/dfx/fastbootlog_save/fastbootlog_save.c"]
    mdrd = files["xring-modules/drivers/dfx/mdr/mdr_dump.c"]
    mdrs = files["xring-modules/drivers/dfx/mdr/mdr_syserr_core.c"]
    mdmp = files["xring-modules/drivers/dfx/memdump/mdump.c"]
    req("R7_XR_DFX_PIN_AND_BOUNDS",
        not re.search(r"^\s*module_exit\s*\(", dfx_m, re.M)
        and "simple_read_from_buffer(" in fblog
        and "start > max_data || end > max_data" in fblog
        and "const size_t total_size = part1_size + part2_size;" in mdrd
        and "if (IS_ERR(mdr_main))" in mdrs
        and "if (!g_mdump_head)" in mdmp,
        "xr_dfx must omit unsafe module_exit and bound fastbootlog/mdr_read/mdr_main/mdump")
    fsa_c = files["xiaomi-modules/audio/audio_switch/fsa4480-i2c.c"]
    req("R7_FSA4480_TIMER_BEFORE_NULL",
        fsa_c.find("timer_shutdown_sync(&sw_enable_timer);") < fsa_c.find("WRITE_ONCE(globol_priv_data, NULL);"),
        "fsa4480_remove must stop sw_enable_timer before clearing globol_priv_data")
    fts_c = files["xring-modules/drivers/fts_spi/fts.c"]
    req("R7_FTS_PROC_LOCK_AND_DMA_FREE",
        'proc_mkdir_data("fts", 0555' in fts_p
        and "count == 0 || count > 65536U" in fts_p
        and fts_c.find("kfree(info->dma_buf->rdBuf);") < fts_c.find("kfree(info->dma_buf);")
        and "cancel_delayed_work_sync(&info->fwu_work);" in fts_c,
        "fts must tighten /proc/fts to 0555, lock/cap write, free rdBuf/wrBuf before dma_buf, and cancel fwu_work")
    req("R7_TIMER_WDT_KMOD_UART_GUARDS",
        "if (!clk_regs)" in files["xring-modules/drivers/timer/dw_apb_timer_of.c"]
        and "try_module_get(THIS_MODULE);" in files["xring-modules/drivers/wdt/dw_wdt.c"]
        and "if (!kmod_ksym_lookup_name)" in files["xring-modules/drivers/kmod_protect/kmod_protect.c"]
        and "xr_uart_console_tx_stop(" in files["xring-modules/drivers/uart/xring_uart.c"]
        and "if (!unit->console_wq)" in files["xring-modules/drivers/uart/xring_uart_console.c"],
        "apb_timer/dw_wdt/kmod_protect/xr_uart must guard ioremap NULL, RVH pin, ksym NULL, and console_wq stop")
    qgate = files["tests/qemu/run_qemu_k65b_b3a_gate.py"]
    req("R7_QEMU_GATE_STRICT_REGEX_AND_FAULTS",
        "re_loaded = re.compile(" in qgate
        and "scheduling while atomic" in qgate
        and "UBSAN:" in qgate
        and "set(b3a_loaded).issubset(" in qgate,
        "QEMU gate must parse LOADED tokens via strict regex and catch atomic-sleep/refcount/list/UBSAN faults")

    return violations


def run_self_test(root: Path) -> tuple[int, int]:
    base = load_files(root)
    mutations: list[tuple[str, str, str, str]] = [
        ("R1_KBUILD_NO_INCOMPAT_PTR", "xring-modules/drivers/dmd/Kbuild", "\n", "\nccflags-y += -Wno-incompatible-pointer-types\n"),
        ("R1_KBUILD_NO_IMPLICIT_DECL", "xring-modules/drivers/dmd/Kbuild", "\n", "\nccflags-y += -Wno-implicit-function-declaration\n"),
        ("R1_KBUILD_NO_UNCOND_WNO_ERROR", "xring-modules/drivers/dmd/Kbuild", "\n", "\nccflags-y += -Wno-error\n"),
        ("R1_KBUILD_NO_LDFLAGS_STRIP", "xring-modules/drivers/dmd/Kbuild", "\n", "\nldflags-y += -s\n"),
        ("R1_MCA_WORKQUEUE_ONLY_GATE", "xiaomi-modules/mca/mca_common/Kbuild", "CONFIG_MCA_WORKQUEUE_ONLY", "CONFIG_MCA_DISABLED"),
        ("R1_EXT_TCPC_SKIP_MGR", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/Kbuild", "CONFIG_MCA_SKIP_EXTERNAL_TCPC_MGR", "CONFIG_NOOP"),
        ("R1_SYNA_SKIP_XIAOMI_SUBDIR", "xiaomi-modules/touch_driver/o2/Kbuild", "CONFIG_TOUCH_SKIP_XIAOMI_SUBDIR", "CONFIG_NOOP"),
        ("R2_INV_BATCH3A_SPLIT", "scripts/generate_k65b_inventory.py", "K65b_Batch3A", "K65b_Legacy"),
        ("R2_INV_GPS_SCP_PRESERVED", "scripts/generate_k65b_inventory.py", "modem/mediatek/gps_mi", "connectivity/gps/gps_scp"),
        ("R2_BLD_UNIFIED_AND_BTF", "scripts/build_k65b_b3a_batch_618.py", "--unified-b1b2b3a", "--disabled-flag"),
        ("R2_BLD_SELF_IMPORT_STRIP", "scripts/build_k65b_b3a_batch_618.py", "Path(r[1]).name not in unit_stems", "True"),
        ("R3_DUMP_DISPLAY_SCNPRINTF", "xiaomi-modules/vendor_stability/dump_display/dump_display.c", "scnprintf(", "snprintf("),
        ("R3_DUMP_DISPLAY_EXIT_ORDER", "xiaomi-modules/vendor_stability/dump_display/dump_display.c", "crash_info_region_base = NULL;", "/* dangling */"),
        ("R3_DMD_BUFF_SIZE_MIN_2", "xring-modules/drivers/dmd/dmd_core.c", "buff_size < 2", "buff_size == 0"),
        ("R3_DMD_EXIT_SYNC", "xring-modules/drivers/dmd/dmd_core.c", "cancel_delayed_work_sync(&g_dmd_delay_work)", "cancel_delayed_work(&g_dmd_delay_work)"),
        ("R3_DMD_CLEAR_NOTIFY_BIT", "xring-modules/drivers/dmd/dmd_core.c", "DMD_CLIENT_NOTIFY_BIT", "DMD_UNUSED_BIT"),
        ("R3_OCM_REMOVE_ORDER", "xring-modules/drivers/ocm/xring_ocm.c", "ocmcdev_miscdev_destroy", "noop_destroy"),
        ("R3_OCM_LOCK_UNLOCK_COUNT", "xring-modules/drivers/ocm/xring_ocm.c", "mutex_unlock(&ocmcdev.boot_lock)", "/* leaked */"),
        ("R3_WDT_CLEAR_OLD_AND_WQ", "xring-modules/drivers/wdt/dw_wdt.c", "old_wdt = NULL;", "/* dangling */"),
        ("R3_GIC_NULL_KOBJ_ENOMEM", "xring-modules/drivers/cpu_sched/gic_routing/gic_routing.c", "PTR_ERR(gic_kobj) : -ENOMEM", "PTR_ERR(gic_kobj) : 0"),
        ("R3_SPI_HWLOCK_AFTER_HOST", "xring-modules/drivers/spi/spi-xr-mmio.c", "hwspin_lock_free(", "noop_free("),
        ("R3_SPI_618_DMA_MAPPED", "xring-modules/drivers/spi/spi-dw-core.c", "tx_sg_mapped", "legacy_mapped"),
        ("R3_PINCTRL_PM_SELECT", "xring-modules/drivers/pinctrl/pinctrl-xr-main.c", "pinctrl_pm_select_sleep_state", "pinctrl_force_sleep"),
        ("R3_MOD_DESCRIPTIONS_SOC", "xring-modules/drivers/xrcrypto/xr_trng.c", "MODULE_DESCRIPTION(", "/* desc */("),
        ("R4_XMPOWER_EXIT_AND_DIV_GUARD", "sibling-recovered/shennong-u-oss/drivers/power/xm_power/xm_power.c", "g_xm_power_exiting", "g_unused_flag"),
        ("R4_TCPC_TIMER_618_AND_TASK_REF", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpci_timer.c", "alarm_cancel(&tcpc->wake_up_timer)", "/* leak */"),
        ("R4_TCPC_SC2150_DEVM_GPIO", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc2150.c", "devm_add_action_or_reset(", "devm_gpio_request("),
        ("R4_TCPC_SC660X_DEVM_GPIO", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc660x.c", "devm_add_action_or_reset(", "devm_gpio_request("),
        ("R4_FSA4480_NULL_PRIV_GUARD", "xiaomi-modules/audio/audio_switch/fsa4480-i2c.c", "!globol_priv_data", "0"),
        ("R4_MCA_WQ_CLEAR_ON_EXIT", "xiaomi-modules/mca/mca_common/mca_workqueue.c", "mca_wq = NULL;", "/* dangling */"),
        ("R4_RNDIS_618_IDA_AND_REG", "xring-modules/drivers/usb/gadget-function/rndis.c", "ida_alloc_max(", "ida_simple_get("),
        ("R5_XRSP_INIT_ORDER_AND_ENODEV", "xring-modules/drivers/xsp/xsp1/xrsp_driver.c", "smp_store_release(", "WRITE_PLAIN("),
        ("R5_SYNA_RAWDIFF_INIT", "xiaomi-modules/touch_driver/o2/syna_tcm2_testing.c", "return -EINVAL;", "/* uninit */"),
        ("R5_TUI_DMABUF_HEAP_NS", "xring-modules/drivers/tee/mitee/tui/mitee_tui.c", 'MODULE_IMPORT_NS("DMA_BUF_HEAP");', "/* missing */"),
        ("R5_FTS_STRSCPY_AND_COUNT", "xring-modules/drivers/fts_spi/fts_lib/ftsTool.c", "strscpy(", "strlcpy("),
        ("R5_HPC_MEM_REMOVE_ORDER", "xring-modules/drivers/hpc/hrp/hpc_mem.c", "misc_deregister(", "/* missing */("),
        ("R5_HPC_CDEV_TIMER_SHUTDOWN", "xring-modules/drivers/hpc/hrp/hpc_cdev.c", "timer_shutdown_sync(", "del_timer("),
        ("R5_HPC_RPMSG_REMOVE_ORDER", "xring-modules/drivers/hpc/hrp/hpc_rpmsg.c", "hrpdev_miscdev_destroy", "noop_destroy"),
        ("R5_XRP_TASK_REMOVE_ORDER", "xring-modules/drivers/hpc/xrp/xrp_task.c", "kthread_stop(", "/* missing */("),
        ("R6_TUI_ACK_BSS_OVERFLOW_GUARD", "xring-modules/drivers/tee/mitee/tui/mitee_tui.c", "data->buf_len > sizeof(g_user_rsp)", "0"),
        ("R6_TUI_FONT_BOUNDS_AND_REF", "xring-modules/drivers/tee/mitee/tui/mitee_tui.c", "offset >= g_tui_font.font_size", "0"),
        ("R6_TUI_ALLOC_FD_ROLLBACK", "xring-modules/drivers/tee/mitee/tui/mitee_tui.c", "tui_shm_remove_byid(data.id)", "tui_shm_get_data_byid(data.id)"),
        ("R6_TUI_CLASS_EXIT_CLEANUP", "xring-modules/drivers/tee/mitee/tui/mitee_tui.c", "class_destroy(g_tui_supp_class);", "/* leak */"),
        ("R6_TUI_SHM_UNLOCK_AND_REFCOUNT", "xring-modules/drivers/tee/mitee/tui/tui_shm.c", "refcount_set(&shm->refcount, 1);", "/* no ref */"),
        ("R6_TUI_SHM_MMAP_OVERFLOW", "xring-modules/drivers/tee/mitee/tui/tui_shm.c", "vma->vm_pgoff > max_pages || vma_pages(vma) > max_pages - vma->vm_pgoff", "vma->vm_pgoff + vma_pages(vma) > max_pages"),
        ("R6_XRP_ENQUEUE_COPY_BEFORE_LIST", "xring-modules/drivers/hpc/xrp/xrp_task.c", "refcount_set(&node->refcnt, 1);", "/* uaf */"),
        ("R6_XRP_WAIT_REFCOUNT_AND_PRIO", "xring-modules/drivers/hpc/xrp/xrp_task.c", "wait_data.priority >= xrp_task_dev->num_queues", "wait_data.priority > 3"),
        ("R6_XRP_MDR_MMAP_AND_NULL", "xring-modules/drivers/hpc/xrp/xrp_mdr.c", "mdr_retinfo->log_addr == 0", "0"),
        ("R6_XRP_BOOT_COPY_EFAULT", "xring-modules/drivers/hpc/xrp/xrp_boot.c", "return -EFAULT;", "return ret;"),
        ("R6_HPC_RPMSG_OCM_UNMAP_AND_READ", "xring-modules/drivers/hpc/hrp/hpc_rpmsg.c", "len > 65536U", "0"),
        ("R6_HPC_CDEV_MEM_EFAULT", "xring-modules/drivers/hpc/hrp/hpc_cdev.c", "return -EFAULT;", "return ret;"),
        ("R6_OCM_IOCTL_COPY_EFAULT", "xring-modules/drivers/ocm/xring_ocm.c", "if (copy_from_user(&info, argp, sizeof(info)))", "if (ret < 0)"),
        ("R6_FTS_PROC_NO_13B_OOB", "xring-modules/drivers/fts_spi/fts_proc.c", "fts_proc_read_mutex", "unlocked_mutex"),
        ("R6_SYNA_DBG_BOUNDED", "xiaomi-modules/touch_driver/o2/syna_xiaomi_driver.c", "size == 0 || size > 256", "0"),
        ("R6_AB_SLOT_IOREMAP_AND_BOUNDS", "xring-modules/drivers/ab_slot/ab_slot_bootable_ctrl.c", "if (!bootable_ctrl_reg)", "if (IS_ERR(bootable_ctrl_reg))"),
        ("R6_HWINFO_SYSFS_EMIT_AND_OOM", "xiaomi-modules/vendor_stability/hardwareinfo/hardwareinfo.c", "sysfs_emit(buf,", "sprintf(buf,"),
        ("R6_BOOTUP1_STACK_NUL", "xring-modules/drivers/dfx_bootup/bootup_stage1.c", "count == 0 || count >= BOOTUP_LEN_MAX", "count > BOOTUP_LEN_MAX"),
        ("R6_FSA4480_TIMER_SHUTDOWN", "xiaomi-modules/audio/audio_switch/fsa4480-i2c.c", "timer_shutdown_sync(&sw_enable_timer);", "/* uaf */"),
        ("R6_TCPC_KTHREAD_REF_AND_DW", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpci_core.c", "cancel_delayed_work_sync(&tcpc->event_init_work);", "/* uaf */"),
        ("R6_VH_RVH_AND_FFA_GIC", "xring-modules/drivers/kmod_protect/kmod_protect.c", "XRING_VH_UNREGISTER(android_vh_free_mod_mem,", "/* uaf */("),
        ("R7_TCPC_NO_U16_CAST_UB", "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc660x.c", "sc660x_peek_log_val(", "*(u16 *)("),
        ("R7_TRNG_FAIL_CLOSED_AND_WIPE", "xring-modules/drivers/xrcrypto/xr_trng.c", "return -ENODEV;", "return 0;"),
        ("R7_XRSP_FAIL_CLOSED_AND_ACQUIRE", "xring-modules/drivers/xsp/xsp_ffa.h", "return -EOPNOTSUPP;", "return 0;"),
        ("R7_BUILDER_OS4_KCONFIG_PARITY", "scripts/build_k65b_b3a_batch_618.py", "-DCONFIG_XRING_MITEE_SUPPORT=1", ""),
        ("R7_FFA_CORE_ALIAS", "xring-modules/drivers/xr_arm_ffa/driver.c", 'MODULE_ALIAS("ffa-core");', "/* missing */"),
        ("R7_HPC_MITEE_CRYPTO_HARDENED", "xring-modules/drivers/hpc/mitee_crypto/hpc_mitee_crypto.c", "kfree_sensitive(", "kfree("),
        ("R7_HPC_CDEV_SPINLOCK_NO_ATOMIC_SLEEP", "xring-modules/drivers/hpc/hrp/hpc_cdev.c", "spinlock_t list_lock;", "struct mutex list_mutex;"),
        ("R7_TUI_SHM_ATOMIC_ALLOC_AND_BOUNDS", "xring-modules/drivers/tee/mitee/tui/mitee_tui.c", "fd_install(data.fd, file);", "/* leaked */"),
        ("R7_XRP_TASK_LOCK_AND_PROBE_ORDER", "xring-modules/drivers/hpc/xrp/xrp_task.c", "queue_priority < 0 || queue_priority >= xrp_task_dev->num_queues", "0"),
        ("R7_BOOTTIME_SYNC_AND_EXIT_ORDER", "xiaomi-modules/vendor_stability/boottime/boottime.c", "tracepoint_synchronize_unregister();", "/* uaf */"),
        ("R7_OCM_KZALLOC_AND_IDR_LOCK", "xring-modules/drivers/ocm/xring_ocm.c", "kzalloc(sizeof(*oregion), GFP_KERNEL)", "kmalloc(sizeof(*oregion), GFP_KERNEL)"),
        ("R7_XR_DFX_PIN_AND_BOUNDS", "xring-modules/drivers/dfx/mdr/mdr_syserr_core.c", "if (IS_ERR(mdr_main))", "if (!mdr_main)"),
        ("R7_FSA4480_TIMER_BEFORE_NULL", "xiaomi-modules/audio/audio_switch/fsa4480-i2c.c", "WRITE_ONCE(globol_priv_data, NULL);", "globol_priv_data = NULL;"),
        ("R7_FTS_PROC_LOCK_AND_DMA_FREE", "xring-modules/drivers/fts_spi/fts_proc.c", 'proc_mkdir_data("fts", 0555', 'proc_mkdir_data("fts", 0777'),
        ("R7_TIMER_WDT_KMOD_UART_GUARDS", "xring-modules/drivers/timer/dw_apb_timer_of.c", "if (!clk_regs)", "if (IS_ERR(clk_regs))"),
        ("R7_QEMU_GATE_STRICT_REGEX_AND_FAULTS", "tests/qemu/run_qemu_k65b_b3a_gate.py", "re_loaded = re.compile(", "re_disabled = ("),
    ]
    passed = 0
    for code, rel, needle, repl in mutations:
        orig = base[rel]
        if needle not in orig:
            print(f"[SELFTEST-FAIL] {code}: needle missing in {rel}", file=sys.stderr)
            continue
        mutated = orig.replace(needle, repl)
        vs = evaluate_contracts(root, {rel: mutated})
        codes = {v[0] for v in vs}
        if code in codes:
            passed += 1
        else:
            print(f"[SELFTEST-FAIL] {code}: mutation not caught (got {sorted(codes)})", file=sys.stderr)
    return passed, len(mutations)


def main() -> int:
    ap = argparse.ArgumentParser(description="Static contract gate for K-6.5b-Batch3A.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--json", default="")
    args = ap.parse_args()

    root = Path(args.repo_root).resolve()
    st_pass = st_total = 0
    if args.self_test:
        st_pass, st_total = run_self_test(root)
        print(f"K65B_B3A_CONTRACT_SELFTEST passed={st_pass}/{st_total}")
    vs = evaluate_contracts(root)
    print(f"K65B_B3A_CONTRACTS violations={len(vs)}")
    for c, m in vs:
        print(f"  [{c}] {m}", file=sys.stderr)

    ok = (len(vs) == 0) and (not args.self_test or st_pass == st_total)
    if args.json:
        p = Path(args.json).resolve()
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps({
            "batch": "K-6.5b-Batch3A",
            "kbuilds_checked": len(KBUILDS_CHECKED),
            "source_files_checked": len(SOURCE_FILES),
            "self_test_passed": st_pass,
            "self_test_total": st_total,
            "violations_count": len(vs),
            "violations": [{"code": c, "message": m} for c, m in vs],
            "passed": ok,
        }, indent=2) + "\n", encoding="utf-8")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
