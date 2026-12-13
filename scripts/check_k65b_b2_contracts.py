#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static Contract & Safety-Guard Gate for XRING O1 K-6.5b-Batch2
(Modem/PCIe + GPS/Touch/FP/SensorHub/NFC/UWB/IR + SoC/Clk/PMIC/DDR/Thermal).

Verifies all Linux 6.18.32-4k porting invariants, Kbuild hygiene, and security/
lifecycle hardening fixes across all 41 K-6.5b-Batch2 modules (37 Kbuilds) plus
Batch1 tail items (--strip-btf and /dev/connfem live SKU pread regression).
Includes negative-mutation --self-test proving every rule catches regressions.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

KBUILDS_CHECKED = [
    # SG1: Modem / PCIe (5 .ko)
    "xring-modules/drivers/pci/Kbuild",
    "xring-modules/drivers/modem/mediatek/gpio_sap_ctrl/Kbuild",
    "xring-modules/drivers/modem/mediatek/timesync_eap/Kbuild",
    "xring-modules/drivers/modem/mediatek/wwan/pwrctl/common/Makefile",
    "xring-modules/drivers/modem/mediatek/wwan/tmi/common/Makefile",
    # SG2: Peripheral / GPS / Touch / FP / SensorHub / NFC / UWB / IR (11 .ko)
    "xring-modules/drivers/modem/mediatek/gps_mi/Kbuild",
    "xiaomi-modules/fingerprint/mi_fp/Makefile",
    "xiaomi-modules/touch_driver/o2s/Kbuild",
    "xiaomi-modules/consumerir/Kbuild",
    "xring-modules/drivers/sensorhub/ipc/Kbuild",
    "xring-modules/drivers/sensorhub/dfx/Kbuild",
    "xring-modules/drivers/sensorhub/boot/Kbuild",
    "xring-modules/drivers/sensorhub/framework/direct_channel/Kbuild",
    "xring-modules/drivers/nfc-mi/Kbuild",
    "xring-modules/drivers/nfc_ese/Kbuild",
    "xring-modules/drivers/uwb_sr200/Kbuild",
    # SG3: SoC / Clock / PMIC / Regulator / DDR / DVFS / Thermal (25 .ko)
    "xring-modules/drivers/atf_shmem/Kbuild",
    "xring-modules/drivers/efuse/Kbuild",
    "xring-modules/drivers/nv/Kbuild",
    "xring-modules/drivers/hwspinlock/Kbuild",
    "xring-modules/drivers/ipc/Kbuild",
    "xring-modules/drivers/spmi/Kbuild",
    "xring-modules/drivers/pmic/Kbuild",
    "xring-modules/drivers/reset/Kbuild",
    "xring-modules/drivers/perf/perf_actuator/Kbuild",
    "xring-modules/drivers/perf/flowctrl/Kbuild",
    "xring-modules/drivers/perf/flowctrl_vote/Kbuild",
    "xring-modules/drivers/dse/Kbuild",
    "xring-modules/drivers/regulator/Kbuild",
    "xring-modules/drivers/clk/Kbuild",
    "xring-modules/drivers/ddr/Kbuild",
    "xring-modules/drivers/l3/l3_devfreq/Kbuild",
    "xring-modules/drivers/cpu_sched/avs/Kbuild",
    "xring-modules/drivers/cpufreq/Kbuild",
    "xring-modules/drivers/cpu_sched/dvfs_gov/Kbuild",
    "xring-modules/drivers/npufreq/Kbuild",
    "xring-modules/drivers/thermal/Kbuild",
]

SOURCE_FILES = [
    "scripts/build_k65b_b1_batch_618.py",
    "scripts/generate_k65b_inventory.py",
    "tests/qemu/run_qemu_k65b_b1_gate.py",
    "xring-modules/drivers/pci/pcie-xring.c",
    "xring-modules/drivers/modem/mediatek/gpio_sap_ctrl/gpio_sap_ctrl.c",
    "xring-modules/drivers/modem/mediatek/wwan/pwrctl/common/mtk_pwrctl_common.c",
    "xring-modules/drivers/modem/mediatek/wwan/pwrctl/device/mtk_pwrctl_device.c",
    "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_wwan_legacy.c",
    "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c",
    "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_pci.c",
    "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_except.c",
    "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_fsm.c",
    "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_debugfs.c",
    "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_ethtool.c",
    "xring-modules/drivers/modem/mediatek/timesync_eap/timesync.c",
    "xring-modules/drivers/modem/mediatek/gps_mi/gps2scp.c",
    "xiaomi-modules/consumerir/ir-spi.c",
    "xiaomi-modules/fingerprint/mi_fp/fp_driver.c",
    "xiaomi-modules/fingerprint/mi_fp/fp_driver.h",
    "xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_core.c",
    "xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_operations.c",
    "xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_proc.c",
    "xring-modules/drivers/sensorhub/dfx/shub_reset.c",
    "xring-modules/drivers/sensorhub/boot/shub_boot_drv.c",
    "xring-modules/drivers/sensorhub/framework/direct_channel/shub_direct_channel_dev.c",
    "xring-modules/drivers/nfc-mi/i2c_drv.c",
    "xring-modules/drivers/nfc-mi/common_ese.c",
    "xring-modules/drivers/nfc_ese/nfc_ese_driver.c",
    "xring-modules/drivers/uwb_sr200/sr200.c",
    "xring-modules/drivers/nv/xr_nv.c",
    "xring-modules/drivers/hwspinlock/xring_hwspinlock.c",
    "xring-modules/drivers/ipc/ipc_driver/xr_ipc_core.c",
    "xring-modules/drivers/pmic/pmic_key.c",
    "xring-modules/drivers/pmic/mntn_pmic_exception.c",
    "xring-modules/drivers/pmic/pmic_rtc.c",
    "xring-modules/drivers/regulator/xr_ip_regulator_core.c",
    "xring-modules/drivers/clk/clk.c",
    "xring-modules/drivers/clk/xr-clk-fixed-rate.c",
    "xring-modules/drivers/clk/dvfs/xr-media-hw-dvs.c",
    "xring-modules/drivers/clk/dvfs/xr-peri-hw-dvs.c",
    "xring-modules/drivers/ddr/ddr_devfreq/ddr_current_freq.c",
    "xring-modules/drivers/ddr/ddr_flux/ddr_flux.c",
    "xring-modules/drivers/ddr/ddr_vote_dev/ddr_vote_dev.c",
    "xring-modules/drivers/cpu_sched/avs/avs_driver.c",
    "xring-modules/drivers/cpufreq/xr_cpufreq-hw.c",
    "xring-modules/drivers/cpufreq/xr_trace.h",
    "xring-modules/drivers/thermal/xr_tm_main.c",
    "xring-modules/drivers/thermal/walt_thermal.c",
    "xring-modules/drivers/thermal/cpu_pause_cdev.c",
    "xring-modules/drivers/thermal/trace_walt_thermal.h",
    "xring-modules/drivers/perf/perf_actuator/perf_actuator.c",
]


def load_files(root: Path, overrides: dict[str, str] | None = None) -> dict[str, str]:
    data: dict[str, str] = {}
    for rel in sorted(set(KBUILDS_CHECKED) | set(SOURCE_FILES)):
        if overrides and rel in overrides:
            data[rel] = overrides[rel]
        else:
            p = root / rel
            data[rel] = p.read_text(encoding="utf-8", errors="replace") if p.is_file() else ""
    return data


def evaluate_contracts(root: Path, overrides: dict[str, str] | None = None) -> list[tuple[str, str]]:
    files = load_files(root, overrides)
    violations: list[tuple[str, str]] = []

    def req(code: str, cond: bool, msg: str) -> None:
        if not cond:
            violations.append((code, msg))

    # R1: Kbuild / Makefile hygiene across all 37 Batch2 units
    for kb in KBUILDS_CHECKED:
        txt = files[kb]
        req("R1_KBUILD_EXISTS", bool(txt), f"missing {kb}")
        req(
            "R1_KBUILD_NO_INCOMPAT_PTR",
            not re.search(r"-Wno-incompatible-pointer-types\b(?!-discards)", txt),
            f"{kb}: forbidden -Wno-incompatible-pointer-types",
        )
        req(
            "R1_KBUILD_NO_IMPLICIT_DECL",
            "-Wno-implicit-function-declaration" not in txt,
            f"{kb}: forbidden -Wno-implicit-function-declaration",
        )
        req(
            "R1_KBUILD_NO_UNCOND_WNO_ERROR",
            not re.search(r"-Wno-error(?:\s|$)", txt),
            f"{kb}: forbidden blanket -Wno-error",
        )
        req(
            "R1_KBUILD_NO_REL_KERNEL_SRC",
            "$(KERNEL_SRC)/../" not in txt,
            f"{kb}: forbidden $(KERNEL_SRC)/../ path",
        )
        req(
            "R1_KBUILD_NO_LDFLAGS_STRIP",
            not re.search(r"^\s*ldflags-y\s*[:+]?=\s*.*(?:\s|^)-s(?:\s|$)", txt, re.M),
            f"{kb}: forbidden ldflags-y -s (breaks BTF/KCFI/DWARF)",
        )

    # R2: Batch1 tail closures & inventory pairing
    b1_bld = files["scripts/build_k65b_b1_batch_618.py"]
    req(
        "R2_B1_STRIP_BTF_FLAG",
        "--strip-btf" in b1_bld and "--remove-section=.BTF" in b1_bld and "--remove-section=.BTF.base" in b1_bld,
        "build_k65b_b1_batch_618.py must support --strip-btf removing .BTF and .BTF.base",
    )
    b1_qemu = files["tests/qemu/run_qemu_k65b_b1_gate.py"]
    req(
        "R2_B1_CONNFEM_PREAD_GATE",
        "test_connfem_pread_sku_live" in b1_qemu and "pread(fd, b8, sizeof(b8), 8)" in b1_qemu and "(off_t)-1" in b1_qemu,
        "run_qemu_k65b_b1_gate.py must verify live SKU pread(8) and negative offsets",
    )
    inv_py = files["scripts/generate_k65b_inventory.py"]
    req(
        "R2_INV_GPS_SCP_EXPLICIT",
        '"gps_scp": "xring-modules/drivers/modem/mediatek/gps_mi"' in inv_py,
        "generate_k65b_inventory.py must map gps_scp to xring-modules/drivers/modem/mediatek/gps_mi",
    )

    # R3: SG1 Modem / PCIe invariants
    pcie = files["xring-modules/drivers/pci/pcie-xring.c"]
    req(
        "R3_PCIE_PORT_BOUNDS_ORDER",
        "port >= 0 && port < XRING_PCIE_MAX_PORT" in pcie,
        "pcie-xring.c must check signed port bounds BEFORE indexing pdev_list[port]",
    )
    req(
        "R3_PCIE_OF_STRING_POLARITY",
        'of_property_read_string(np, "ep-device-type", &ep_dev_type) == 0' in pcie and "of_node_put(np);" in pcie,
        "pcie-xring.c must check of_property_read_string()==0 and call of_node_put(np)",
    )
    sap = files["xring-modules/drivers/modem/mediatek/gpio_sap_ctrl/gpio_sap_ctrl.c"]
    req(
        "R3_GPIO_SAP_IS_ERR",
        "IS_ERR_OR_NULL(" in sap and "static void " in sap,
        "gpio_sap_ctrl.c must check IS_ERR_OR_NULL and use void remove on 6.11+",
    )
    pwrc = files["xring-modules/drivers/modem/mediatek/wwan/pwrctl/common/mtk_pwrctl_common.c"]
    req(
        "R3_PWRCTL_BLOCK_PANIC_CMD17",
        "-EPERM" in pwrc and "weakref(" not in pwrc,
        "mtk_pwrctl_common.c must block deliberate cmd 17 NULL-deref with -EPERM and avoid ELF weakref",
    )
    req(
        "R3_PWRCTL_WQ_NULL_GUARD",
        "if (poweron_linkup_wq) {" in pwrc and "poweron_linkup_wq = NULL;" in pwrc,
        "mtk_pwrctl_common.c must NULL-guard and clear lazy poweron_linkup_wq in deinit",
    )
    pwrd = files["xring-modules/drivers/modem/mediatek/wwan/pwrctl/device/mtk_pwrctl_device.c"]
    req(
        "R3_PWRCTL_NO_WEAKREF_DEV",
        "weakref(" not in pwrd and "extern int mtk_gpio_sap_ctrl_set_off(void);" in pwrd,
        "mtk_pwrctl_device.c must strongly import mtk_gpio_sap_ctrl_set_* (weak_undef=0)",
    )
    wwan_l = files["xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_wwan_legacy.c"]
    req(
        "R3_WWAN_GRO_AND_SOCK_PUT",
        "netif_receive_skb_list(&napi->gro.rx_list);" in wwan_l and "sk_fullsock(sk)" in wwan_l and "sock_put(sk);" in wwan_l,
        "mtk_wwan_legacy.c must use exported netif_receive_skb_list(&napi->gro.rx_list) and sk_fullsock+sock_put",
    )
    tmi_mk = files["xring-modules/drivers/modem/mediatek/wwan/tmi/common/Makefile"]
    req(
        "R3_WWAN_PERL_AUTOGEN",
        "perl $< $@" in tmi_mk,
        "wwan/tmi Makefile must invoke perl $< $@ for 6.12+ $(src)=.",
    )
    req(
        "R3_WWAN_MODULE_DESC",
        "MODULE_DESCRIPTION(" in files["xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_pci.c"],
        "mtk_pci.c must provide MODULE_DESCRIPTION",
    )
    dpmaif = files["xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c"]
    req(
        "R3_DPMAIF_RX_RELOAD_GLOBAL",
        "void xiaomi_modem_rx_reload(struct mtk_dpmaif_ctlb *dcb);" in dpmaif and "if (ms <= 0)" in dpmaif,
        "mtk_dpmaif.c must declare non-static xiaomi_modem_rx_reload and guard ms <= 0 div-by-zero",
    )

    # R4: SG2 Peripheral / GPS / Touch / FP / SensorHub / NFC / UWB invariants
    gps = files["xring-modules/drivers/modem/mediatek/gps_mi/gps2scp.c"]
    req(
        "R4_GPS2SCP_MODULE_BOUNDS",
        "shub_request_msg->module < MODULE_NUM_MAX" in gps and "if (count < 5)" in gps,
        "gps2scp.c must validate module < MODULE_NUM_MAX and reject write count < 5",
    )
    req(
        "R4_GPS2SCP_RING_LOCK_AND_CLAMP",
        "size = (size_t)stored;" in gps and "down(&ring_buf_mtx);\n\tmemset(&scp2gps_data_received" in gps and "READ_ONCE(scp2gps_data_received.msg_read)" in gps,
        "gps2scp.c must clamp read size, hold ring_buf_mtx on close memset, and use READ_ONCE in poll",
    )
    req(
        "R4_GPS2SCP_INIT_EXIT_ORDER",
        gps.find("INIT_WORK(&my_work, my_work_function);") < gps.find("cdev_add(&gps2scp_devobj->chdev")
        and "shub_conn_regist_callback(MODULE_GNSS, NULL);" in gps
        and "cancel_work_sync(&my_work);" in gps,
        "gps2scp.c must init work before cdev_add and unregister SHUB callback + cancel_work_sync on exit",
    )
    fp_c = files["xiaomi-modules/fingerprint/mi_fp/fp_driver.c"]
    req(
        "R4_MIFP_INPUT_UNREGISTER",
        "input_unregister_device(fp_dev->input);" in fp_c and "../../../xring-modules" not in files["xiaomi-modules/fingerprint/mi_fp/fp_driver.h"],
        "mi_fp must call input_unregister_device (not input_free_device on registered dev) and use <soc/xring/...>",
    )
    touch_kb = files["xiaomi-modules/touch_driver/o2s/Kbuild"]
    req(
        "R4_TOUCH_KBUILD_MODULE_OBJS",
        "XIAOMI_TOUCH_DIR = xiaomi" in touch_kb and "xiaomi_touch_dijun-y :=" in touch_kb,
        "touch o2s/Kbuild must use XIAOMI_TOUCH_DIR = xiaomi and xiaomi_touch_dijun-y for 6.12+ -DMODULE",
    )
    touch_c = files["xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_core.c"]
    req(
        "R4_TOUCH_NL_BOUNDS_AND_PSY_ORDER",
        "nlh->nlmsg_len >= NLMSG_HDRLEN && skb->len >= nlh->nlmsg_len" in touch_c
        and touch_c.find("INIT_WORK(&xiaomi_touch->power_supply_work") < touch_c.find("power_supply_reg_notifier(&xiaomi_touch->power_supply_notifier)")
        and touch_c.find("power_supply_unreg_notifier(&xiaomi_touch.power_supply_notifier)") < touch_c.find("cancel_work_sync(&xiaomi_touch.power_supply_work)"),
        "xiaomi_touch_core.c must bound netlink nlmsg_len and order power_supply notifier/work init & teardown",
    )
    touch_proc = files["xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_proc.c"]
    req(
        "R4_TOUCH_PURE_KMI_UID",
        "make_kuid(" not in touch_proc and "make_kgid(" not in touch_proc and "KUIDT_INIT(1000)" in touch_proc,
        "xiaomi_touch_proc.c must use KUIDT_INIT/KGIDT_INIT(1000) for pure GKI KMI parity",
    )
    shub_rst = files["xring-modules/drivers/sensorhub/dfx/shub_reset.c"]
    shub_exit = shub_rst[shub_rst.find("static void sh_reset_exit("):] if "static void sh_reset_exit(" in shub_rst else ""
    req(
        "R4_SHUB_DFX_FIRQ_AND_EXIT",
        "firq_sh_recv_cb_register(" in shub_rst and "firq_sh_recv_cb_unregister(" in shub_exit
        and shub_exit.find("firq_sh_recv_cb_unregister(") < shub_exit.find("destroy_workqueue(")
        and "if (g_sh_lockup_irq_num > 0)" in shub_exit,
        "shub_reset.c must use firq_sh_recv_cb_* and unregister before destroy_workqueue with guarded free_irq",
    )
    req(
        "R4_SHUB_BOOT_CANCEL_TIMESYNC",
        "sh_timesync_cancel();" in files["xring-modules/drivers/sensorhub/boot/shub_boot_drv.c"],
        "shub_boot_drv.c must call sh_timesync_cancel() in remove",
    )
    req(
        "R4_NFC_NONBLOCK_READ_CLAMP",
        "if (count > MAX_NCI_BUFFER_SIZE)" in files["xring-modules/drivers/nfc-mi/i2c_drv.c"],
        "nfc-mi/i2c_drv.c must clamp O_NONBLOCK read count <= MAX_NCI_BUFFER_SIZE",
    )
    req(
        "R4_NFC_ESE_TIMER_SHUTDOWN",
        "timer_shutdown_sync(&cold_reset->timer);" in files["xring-modules/drivers/nfc-mi/common_ese.c"],
        "nfc-mi/common_ese.c must call timer_shutdown_sync in common_ese_exit",
    )
    req(
        "R4_NFC_ESE_PINCTRL_PUT",
        "pinctrl_put(" in files["xring-modules/drivers/nfc_ese/nfc_ese_driver.c"],
        "nfc_ese_driver.c must release pinctrl via pinctrl_put on error/remove",
    )
    sr200 = files["xring-modules/drivers/uwb_sr200/sr200.c"]
    req(
        "R4_SR200_QUEUE_COUNT_AND_EMSGSIZE",
        "limit = min_t(size_t, count, SR200_RXBUF_SIZE - 1);" in sr200 and "ret = -EMSGSIZE;" in sr200,
        "sr200.c copy_from_queue must enforce user count bound and return -EMSGSIZE",
    )
    req(
        "R4_SR200_LOCK_OOM_KTHREAD",
        "if (queue_lock != 0)" in sr200 and "if (node->rx_buffer == NULL)" in sr200
        and "get_task_struct(t);" in sr200 and "put_task_struct(t);" in sr200
        and "sr200_drain_rx_list(sr200_dev);" in sr200,
        "sr200.c must check queue_lock/rx_buffer NULL, refcount spi_thread, and drain rx_list under lock",
    )

    # R5: SG3 SoC / Clock / PMIC / Regulator / DDR / DVFS / Thermal invariants
    nv_c = files["xring-modules/drivers/nv/xr_nv.c"]
    req(
        "R5_NV_BDEV_FILE_API",
        "bdev_file_open_by_path(" in nv_c and "fput(" in nv_c,
        "xr_nv.c must use 6.18 bdev_file_open_by_path + fput (no bdev leak)",
    )
    req(
        "R5_NV_EXIT_NO_DOUBLE_FREE_AND_BOUNDS",
        nv_c.count("g_nve = NULL;") >= 2
        and nv_c.count("count >= sizeof(buf)") >= 3
        and "valid_items > NVE_REGION_SIZE / NV_ITEM_SIZE" in nv_c
        and "min_t(u32, buf->nv_header.valid_size, NV_DATA_SIZE)" in nv_c,
        "xr_nv.c must NULL g_nve on init-fail/exit (prevent MTE KASAN double-free) and bound debugfs/valid_items/crc32",
    )
    hwl = files["xring-modules/drivers/hwspinlock/xring_hwspinlock.c"]
    req(
        "R5_HWLOCK_DEVM_AND_OVERFLOW",
        "devm_add_action_or_reset(" in hwl and "check_mul_overflow(" in hwl and "hwspin_lock_unregister(" not in hwl,
        "xring_hwspinlock.c must use devm LIFO cleanup + check_mul_overflow without unexported hwspin_lock_unregister",
    )
    ipc_c = files["xring-modules/drivers/ipc/ipc_driver/xr_ipc_core.c"]
    req(
        "R5_IPC_HEAP_TASK_AND_KTHREAD_REF",
        "tx_task = kzalloc(" in ipc_c and "get_task_struct(mdev->tx_kthread);" in ipc_c and "put_task_struct(tk);" in ipc_c,
        "xr_ipc_core.c must heap-allocate tx_task and refcount tx_kthread via get/put_task_struct",
    )
    req(
        "R5_PMIC_KEY_TIMER_AND_TRACE_GUARD",
        "timer_delete_sync(&power_volume_timer);" in files["xring-modules/drivers/pmic/pmic_key.c"]
        and "IS_ENABLED(CONFIG_XRING_TRACE_HOOK)" in files["xring-modules/drivers/pmic/pmic_key.c"],
        "pmic_key.c must use timer_delete_sync and guard removed set_sr_keypoint",
    )
    req(
        "R5_PMIC_MNTN_CLEAR_ERR_THREAD",
        "mntn_dev->vbd_thread = NULL;" in files["xring-modules/drivers/pmic/mntn_pmic_exception.c"],
        "mntn_pmic_exception.c must clear vbd_thread on kthread_create failure",
    )
    req(
        "R5_PMIC_RTC_CLEAR_GLOBAL",
        "g_pmic_rtc_dev = NULL;" in files["xring-modules/drivers/pmic/pmic_rtc.c"],
        "pmic_rtc.c must clear g_pmic_rtc_dev on remove",
    )
    reg_c = files["xring-modules/drivers/regulator/xr_ip_regulator_core.c"]
    reg_rm = reg_c[reg_c.rfind("static void "):] if "static void " in reg_c else ""
    req(
        "R5_REGULATOR_NO_UAF",
        "sreg = rdev_get_drvdata(rdev);" in reg_rm
        and reg_rm.find("sreg = rdev_get_drvdata(rdev);") < reg_rm.find("regulator_unregister(rdev);"),
        "xr_ip_regulator_core.c must snapshot drvdata BEFORE regulator_unregister(rdev)",
    )
    clk_c = files["xring-modules/drivers/clk/clk.c"]
    req(
        "R5_CLK_TRACEPOINT_EXPORT",
        "EXPORT_TRACEPOINT_SYMBOL_GPL(clock_set_rate);" in clk_c,
        "clk.c must export clock_set_rate tracepoint for exact OS4 parity",
    )
    req(
        "R5_CLK_FIXED_RATE_NON_STATIC",
        "struct clk_hw *devm_xr_clk_hw_fixed_rate(" in files["xring-modules/drivers/clk/xr-clk-fixed-rate.c"]
        and "static struct clk_hw * __maybe_unused devm_xr_clk_hw_fixed_rate(" not in files["xring-modules/drivers/clk/xr-clk-fixed-rate.c"],
        "xr-clk-fixed-rate.c must keep exported devm_xr_clk_hw_fixed_rate non-static",
    )
    req(
        "R5_CLK_PERI_DVS_NUL_TERM",
        "sizeof(inputstr) - 1" in files["xring-modules/drivers/clk/dvfs/xr-peri-hw-dvs.c"],
        "xr-peri-hw-dvs.c must reserve NUL byte in peri_dvs_summary_write",
    )
    req(
        "R5_DDR_NULL_AND_CLEANUP",
        "if (!g_current_freq_reg)" in files["xring-modules/drivers/ddr/ddr_devfreq/ddr_current_freq.c"]
        and "g_ddr_flux.ddr_flux_rd_addr[ch] = NULL;" in files["xring-modules/drivers/ddr/ddr_flux/ddr_flux.c"]
        and "noop_llseek" in files["xring-modules/drivers/ddr/ddr_vote_dev/ddr_vote_dev.c"],
        "xr_ddr must guard NULL g_current_freq_reg, clear iounmap pointers, and use noop_llseek",
    )
    req(
        "R5_AVS_CANCEL_WORK_SYNC",
        "cancel_delayed_work_sync(" in files["xring-modules/drivers/cpu_sched/avs/avs_driver.c"],
        "avs_driver.c must use cancel_delayed_work_sync",
    )
    cpuf = files["xring-modules/drivers/cpufreq/xr_cpufreq-hw.c"]
    req(
        "R5_CPUFREQ_618_BOOST_AND_ATTR",
        "cpufreq_boost_set_sw" in cpuf and "#define XR_TURBO_ATTR_INDEX\t0" in cpuf
        and "#define TRACE_INCLUDE_PATH ." in files["xring-modules/drivers/cpufreq/xr_trace.h"],
        "xr_cpufreq must use cpufreq_boost_set_sw, 6.13+ XR_TURBO_ATTR_INDEX=0, and TRACE_INCLUDE_PATH .",
    )
    tm_main = files["xring-modules/drivers/thermal/xr_tm_main.c"]
    walt_tm = files["xring-modules/drivers/thermal/walt_thermal.c"]
    req(
        "R5_THERMAL_WALT_EXIT_AND_SYSCTL",
        "walt_thermal_exit();" in tm_main
        and "cancel_delayed_work_sync(&poll_queue);" in walt_tm
        and "proc_douintvec_minmax(" in walt_tm
        and "val[i] = (int)data[i];" in walt_tm
        and "#define TRACE_INCLUDE_PATH ." in files["xring-modules/drivers/thermal/trace_walt_thermal.h"],
        "xring_thermal must call walt_thermal_exit on module exit, cancel_delayed_work_sync, pre-init val[], and use proc_douintvec_minmax",
    )
    req(
        "R5_THERMAL_CPU_PAUSE_FLUSH",
        "flush_work(&pause_cdev->exec_work);" in files["xring-modules/drivers/thermal/cpu_pause_cdev.c"],
        "cpu_pause_cdev.c must flush exec_work after unlocking in cpu_pause_remove",
    )
    req(
        "R5_PERF_ACTUATOR_DESC",
        "MODULE_DESCRIPTION(" in files["xring-modules/drivers/perf/perf_actuator/perf_actuator.c"],
        "perf_actuator.c must include MODULE_DESCRIPTION",
    )

    # R6: Adversarial review hardening invariants (19 rules)
    w_exc = files["xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_except.c"]
    w_exc_exit = w_exc[w_exc.find("int mtk_except_exit("):] if "int mtk_except_exit(" in w_exc else ""
    req(
        "R6_WWAN_EXCEPT_TIMER_SHUTDOWN_ORDER",
        w_exc.find("timer_setup(&except->timer") < w_exc.find("mtk_pwrctl_event_register_callback(")
        and "timer_shutdown_sync(&except->timer);" in w_exc_exit
        and "cancel_delayed_work_sync(&except->remove_rescan);" in w_exc_exit
        and w_exc_exit.find("mtk_fsm_notifier_unregister(") < w_exc_exit.find("timer_shutdown_sync(&except->timer);"),
        "mtk_except.c must init timer before callbacks and unregister before timer_shutdown_sync + cancel_delayed_work_sync",
    )
    w_fsm = files["xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_fsm.c"]
    w_fsm_exit = w_fsm[w_fsm.find("int mtk_fsm_exit("):] if "int mtk_fsm_exit(" in w_fsm else ""
    req(
        "R6_WWAN_FSM_EXIT_SHUTDOWN",
        "timer_shutdown_sync(&fsm->dev_state_poller);" in w_fsm_exit
        and "timer_shutdown_sync(&fsm->evt_timer);" in w_fsm_exit
        and "cancel_delayed_work_sync(&fsm->bootup_dump_work);" in w_fsm_exit
        and "mdev->fsm = NULL;" in w_fsm_exit,
        "mtk_fsm_exit must shut down self-rearming timers, cancel bootup_dump_work, and clear mdev->fsm",
    )
    req(
        "R6_WWAN_DPMAIF_EXIT_SHUTDOWN",
        "timer_shutdown_sync(&dcb->ring_rel_ctrl_timer);" in dpmaif
        and "timer_shutdown_sync(&dcb->traffic_monitor);" in dpmaif
        and "data_blk->dcb = NULL;" in dpmaif,
        "mtk_dpmaif_sw_exit must call timer_shutdown_sync on self-rearming timers and clear data_blk->dcb",
    )
    w_dbg = files["xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_debugfs.c"]
    req(
        "R6_WWAN_DBGFS_KZALLOC_GUARD",
        w_dbg.count("if (!buf)\n\t\treturn -ENOMEM;") >= 2 and "mtk_drv_dentry = NULL;" in w_dbg,
        "mtk_debugfs.c must check kzalloc NULL on both read/write paths and clear mtk_drv_dentry",
    )
    w_eth = files["xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_ethtool.c"]
    req(
        "R6_WWAN_ETHTOOL_HFUNC_BEFORE_RET",
        w_eth.find("rxfh_param->hfunc = ETH_RSS_HASH_TOP;") < w_eth.find("if (!rxfh_param->indir && !rxfh_param->key)"),
        "mtk_ethtool_get_rxfh must populate rxfh_param->hfunc before early return",
    )
    ts_c = files["xring-modules/drivers/modem/mediatek/timesync_eap/timesync.c"]
    req(
        "R6_TIMESYNC_SAFE_INIT_EXIT",
        'const char *ptr_str = "unset";' in ts_c
        and "of_node_put(ptr_node);" in ts_c
        and "IRQ_NOTCONNECTED" not in ts_c
        and "get_task_struct(t);" in ts_c
        and "put_task_struct(t);" in ts_c,
        "timesync.c must init ptr_str, call of_node_put, return valid errno (not IRQ_NOTCONNECTED), and refcount kthread",
    )
    req(
        "R6_PCIE_REMOVE_CLEAR_PDEV_LIST",
        "pdev_list[xring_pcie->port_num] = NULL;" in pcie,
        "pcie-xring.c xring_pcie_remove must clear pdev_list[port_num]",
    )
    ir_c = files["xiaomi-modules/consumerir/ir-spi.c"]
    ir_rm = ir_c[ir_c.find("static void ir_spi_remove("):] if "static void ir_spi_remove(" in ir_c else ""
    req(
        "R6_IR_SPI_SAFE_KREALLOC_AND_TEARDOWN",
        "IR_SPI_MAX_BUFSIZE" in ir_c
        and "new = krealloc(idata->buffer, p, GFP_KERNEL | GFP_DMA);" in ir_c
        and "idata->buffer = new;" in ir_c
        and ir_rm.find("misc_deregister(&ir_spi_dev_drv);") < ir_rm.find("kfree(idata->buffer);"),
        "ir-spi.c must bound/lock/assign krealloc under GFP_KERNEL|GFP_DMA and deregister misc before kfree",
    )
    touch_ops = files["xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_operations.c"]
    req(
        "R6_TOUCH_MMAP_BOUNDS_AND_EFAULT",
        "ULONG_MAX >> PAGE_SHIFT" in touch_ops
        and "size > map_size - offset" in touch_ops
        and "check_add_overflow((unsigned long)temp_phy_bas, offset, &pos)" in touch_ops
        and "return -EFAULT;" in touch_ops,
        "xiaomi_touch_operations.c must bound mmap pgoff/size/phys and return -EFAULT on copy_to_user failure",
    )
    fp_rm = fp_c[fp_c.find("static void fp_remove("):] if "static void fp_remove(" in fp_c else ""
    req(
        "R6_MIFP_CANCEL_SCREEN_DW_BEFORE_UNREG",
        "cancel_delayed_work_sync(&fp_dev->screen_state_dw);" in fp_rm
        and fp_rm.find("cancel_delayed_work_sync(&fp_dev->screen_state_dw);") < fp_rm.find("xring_panel_event_notifier_unregister(cookie);"),
        "fp_driver.c fp_remove must cancel_delayed_work_sync(screen_state_dw) before unregistering panel notifier",
    )
    ese_c = files["xring-modules/drivers/nfc-mi/common_ese.c"]
    req(
        "R6_NFC_ESE_NO_TIMER_PENDING_RACE",
        "if (timer_pending(" not in ese_c and ese_c.count("timer_setup(&cold_reset->timer") == 1,
        "nfc-mi/common_ese.c must avoid timer_pending() race and redundant timer_setup() on active/shutdown timer",
    )
    sboot = files["xring-modules/drivers/sensorhub/boot/shub_boot_drv.c"]
    sboot_pr = sboot[sboot.find("shub_boot_probe("):sboot.find("shub_boot_remove(")] if "shub_boot_probe(" in sboot else ""
    sboot_rm = sboot[sboot.find("shub_boot_remove("):] if "shub_boot_remove(" in sboot else ""
    req(
        "R6_SHUB_BOOT_PROBE_ROLLBACK",
        "sh_timesync_cancel();" in sboot_pr and "sh_unregister_recv_notifier(" in sboot_pr
        and sboot_rm.find("sh_unregister_recv_notifier(") < sboot_rm.find("sh_timesync_cancel();"),
        "shub_boot_drv.c must cancel timesync & notifier on probe error and unregister notifier before cancel on remove",
    )
    sdc = files["xring-modules/drivers/sensorhub/framework/direct_channel/shub_direct_channel_dev.c"]
    sdc_exit = sdc[sdc.find("dev_exit("):] if "dev_exit(" in sdc else ""
    req(
        "R6_SHUB_DC_EFAULT_AND_EXIT_ORDER",
        "return -EFAULT;" in sdc and "-ENOTTY" in sdc
        and sdc_exit.find("misc_deregister(&misc);") < sdc_exit.find("gen_pool_destroy(g_shm_pool);"),
        "shub_direct_channel_dev.c must return -EFAULT/-ENOTTY and deregister misc before destroying pool",
    )
    req(
        "R6_SR200_KTHREAD_WAIT_STOP",
        "kthread_should_stop() || read_abort_requested" in sr200,
        "sr200.c irq thread must wake on kthread_should_stop() || read_abort_requested even while dev_suspend=true",
    )
    req(
        "R6_NV_BIO_CROSS_PAGE_AND_PPOS",
        nv_c.count("check_add_overflow((size_t)offset_in_page, len, &total_len)") >= 2
        and "BUILD_BUG_ON(ITEM_ID_MAX_LEN < NV_ITEM_SIZE * 3 + 1);" in nv_c
        and "*ppos = cnt;" not in nv_c
        and "recover_mask_tem > 3" in nv_c,
        "xr_nv.c must account for offset_in_page in bio page_order, add BUILD_BUG_ON, drop broken *ppos=cnt, and bound recover_mask<=3",
    )
    req(
        "R6_THERMAL_WALT_SIGNED_TEMP_CMP",
        "temp >= (int)sysctl_task_pp_temp[PP_TEMP_TRIP]" in walt_tm
        and "temp <= (int)sysctl_task_pp_temp[PP_TEMP_HYST]" in walt_tm,
        "walt_thermal.c must use signed temp comparisons so sub-zero temps do not wrap unsigned",
    )
    pkey = files["xring-modules/drivers/pmic/pmic_key.c"]
    pmntn = files["xring-modules/drivers/pmic/mntn_pmic_exception.c"]
    req(
        "R6_PMIC_KEY_SHUTDOWN_AND_MNTN_DMD",
        pkey.find("timer_setup(&power_volume_timer") < pkey.find("devm_request_threaded_irq(")
        and "timer_shutdown_sync(&power_volume_timer);" in pkey
        and "dmd_unregister_client(mntn_dev->ocp_dmd_client, &g_ocp_dmd_dev);" in pmntn
        and "dmd_unregister_client(mntn_dev->otmp_dmd_client, &g_otmp_dmd_dev);" in pmntn
        and "get_task_struct(mntn_dev->vbd_thread);" in pmntn
        and "put_task_struct(t);" in pmntn,
        "pmic_key must init timer before devm irq & shutdown_sync on remove; mntn_pmic must pass matching DMD devs & refcount vbd_thread",
    )
    req(
        "R6_AVS_SMC_SIZE_BOUNDS",
        "size < 2 * sizeof(uint32_t) || size > sizeof(nv_info.buf.nv_data)" in files["xring-modules/drivers/cpu_sched/avs/avs_driver.c"],
        "avs_driver.c must validate BL31 SMC size before crc32 to avoid underflow/stack OOB",
    )
    req(
        "R6_DDR_RELEASE_NO_LEAK_AND_DEVM_CLEAR",
        "if (vote_data->value == 0) {\n\t\tkfree(vote_data);" in files["xring-modules/drivers/ddr/ddr_vote_dev/ddr_vote_dev.c"]
        and "devm_add_action_or_reset(dev, ddr_current_freq_clear, NULL)" in files["xring-modules/drivers/ddr/ddr_devfreq/ddr_current_freq.c"],
        "xr_ddr must free vote_data when value==0 on release and clear g_current_freq_reg via devm action",
    )
    req(
        "R6_CLK_DVS_DEBUGFS_CLEANUP",
        "debugfs_remove(g_media_dvs_dbgfs);" in files["xring-modules/drivers/clk/dvfs/xr-media-hw-dvs.c"]
        and "IS_ERR_OR_NULL(dvs_parent)" in files["xring-modules/drivers/clk/dvfs/xr-media-hw-dvs.c"]
        and "debugfs_remove(g_peri_dvs_dbgfs);" in files["xring-modules/drivers/clk/dvfs/xr-peri-hw-dvs.c"]
        and "IS_ERR_OR_NULL(dvs_parent)" in files["xring-modules/drivers/clk/dvfs/xr-peri-hw-dvs.c"],
        "media-dvfs and peri-dvfs must check IS_ERR_OR_NULL and remove debugfs dirs on remove",
    )
    return violations


def run_self_test(root: Path) -> tuple[int, int]:
    base = load_files(root)
    mutations: list[tuple[str, str, str, str]] = [
        ("R1_KBUILD_NO_INCOMPAT_PTR", "xring-modules/drivers/pci/Kbuild", "\n", "\nccflags-y += -Wno-incompatible-pointer-types\n"),
        ("R1_KBUILD_NO_IMPLICIT_DECL", "xring-modules/drivers/pci/Kbuild", "\n", "\nccflags-y += -Wno-implicit-function-declaration\n"),
        ("R1_KBUILD_NO_UNCOND_WNO_ERROR", "xring-modules/drivers/pci/Kbuild", "\n", "\nccflags-y += -Wno-error\n"),
        ("R1_KBUILD_NO_REL_KERNEL_SRC", "xring-modules/drivers/ddr/Kbuild", "XRING_DDR_PLAT", "$(KERNEL_SRC)/../xring-modules"),
        ("R1_KBUILD_NO_LDFLAGS_STRIP", "xring-modules/drivers/modem/mediatek/gps_mi/Kbuild", "\n", "\nldflags-y += -s\n"),
        ("R2_B1_STRIP_BTF_FLAG", "scripts/build_k65b_b1_batch_618.py", "--strip-btf", "--no-op"),
        ("R2_B1_CONNFEM_PREAD_GATE", "tests/qemu/run_qemu_k65b_b1_gate.py", "test_connfem_pread_sku_live", "noop_fn"),
        ("R2_INV_GPS_SCP_EXPLICIT", "scripts/generate_k65b_inventory.py", "modem/mediatek/gps_mi", "connectivity/gps/gps_scp"),
        ("R3_PCIE_PORT_BOUNDS_ORDER", "xring-modules/drivers/pci/pcie-xring.c", "port >= 0 && port < XRING_PCIE_MAX_PORT", "port < XRING_PCIE_MAX_PORT"),
        ("R3_PCIE_OF_STRING_POLARITY", "xring-modules/drivers/pci/pcie-xring.c", "== 0", "!= 0"),
        ("R3_GPIO_SAP_IS_ERR", "xring-modules/drivers/modem/mediatek/gpio_sap_ctrl/gpio_sap_ctrl.c", "IS_ERR_OR_NULL(", "NULL == ("),
        ("R3_PWRCTL_BLOCK_PANIC_CMD17", "xring-modules/drivers/modem/mediatek/wwan/pwrctl/common/mtk_pwrctl_common.c", "-EPERM", "0"),
        ("R3_PWRCTL_WQ_NULL_GUARD", "xring-modules/drivers/modem/mediatek/wwan/pwrctl/common/mtk_pwrctl_common.c", "if (poweron_linkup_wq) {", "if (1) {"),
        ("R3_PWRCTL_NO_WEAKREF_DEV", "xring-modules/drivers/modem/mediatek/wwan/pwrctl/device/mtk_pwrctl_device.c", "extern int mtk_gpio_sap_ctrl_set_off(void);", "static __attribute__((weakref(\"x\"))) int f(void);"),
        ("R3_WWAN_GRO_AND_SOCK_PUT", "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_wwan_legacy.c", "sock_put(sk);", "/* leak */"),
        ("R3_WWAN_PERL_AUTOGEN", "xring-modules/drivers/modem/mediatek/wwan/tmi/common/Makefile", "perl $< $@", "$< $@"),
        ("R3_WWAN_MODULE_DESC", "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_pci.c", "MODULE_DESCRIPTION(", "/* desc */("),
        ("R3_DPMAIF_RX_RELOAD_GLOBAL", "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c", "if (ms <= 0)", "if (0)"),
        ("R4_GPS2SCP_MODULE_BOUNDS", "xring-modules/drivers/modem/mediatek/gps_mi/gps2scp.c", "if (count < 5)", "if (0)"),
        ("R4_GPS2SCP_RING_LOCK_AND_CLAMP", "xring-modules/drivers/modem/mediatek/gps_mi/gps2scp.c", "READ_ONCE(scp2gps_data_received.msg_read)", "scp2gps_data_received.msg_read"),
        ("R4_GPS2SCP_INIT_EXIT_ORDER", "xring-modules/drivers/modem/mediatek/gps_mi/gps2scp.c", "cancel_work_sync(&my_work);", "/* omitted */"),
        ("R4_MIFP_INPUT_UNREGISTER", "xiaomi-modules/fingerprint/mi_fp/fp_driver.c", "input_unregister_device(fp_dev->input);", "input_free_device(fp_dev->input);"),
        ("R4_TOUCH_KBUILD_MODULE_OBJS", "xiaomi-modules/touch_driver/o2s/Kbuild", "XIAOMI_TOUCH_DIR = xiaomi", "XIAOMI_TOUCH_DIR = ./xiaomi"),
        ("R4_TOUCH_NL_BOUNDS_AND_PSY_ORDER", "xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_core.c", "nlh->nlmsg_len >= NLMSG_HDRLEN && skb->len >= nlh->nlmsg_len", "1"),
        ("R4_TOUCH_PURE_KMI_UID", "xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_proc.c", "KUIDT_INIT(1000)", "make_kuid(current_user_ns(), 1000)"),
        ("R4_SHUB_DFX_FIRQ_AND_EXIT", "xring-modules/drivers/sensorhub/dfx/shub_reset.c", "firq_sh_recv_cb_register(", "firq_recv_cb_register("),
        ("R4_SHUB_BOOT_CANCEL_TIMESYNC", "xring-modules/drivers/sensorhub/boot/shub_boot_drv.c", "sh_timesync_cancel();", "/* leak */"),
        ("R4_NFC_NONBLOCK_READ_CLAMP", "xring-modules/drivers/nfc-mi/i2c_drv.c", "if (count > MAX_NCI_BUFFER_SIZE)", "if (0)"),
        ("R4_NFC_ESE_TIMER_SHUTDOWN", "xring-modules/drivers/nfc-mi/common_ese.c", "timer_shutdown_sync(&cold_reset->timer);", "/* omitted */"),
        ("R4_NFC_ESE_PINCTRL_PUT", "xring-modules/drivers/nfc_ese/nfc_ese_driver.c", "pinctrl_put(", "/* leak */("),
        ("R4_SR200_QUEUE_COUNT_AND_EMSGSIZE", "xring-modules/drivers/uwb_sr200/sr200.c", "ret = -EMSGSIZE;", "/* overflow */"),
        ("R4_SR200_LOCK_OOM_KTHREAD", "xring-modules/drivers/uwb_sr200/sr200.c", "if (node->rx_buffer == NULL)", "if (0)"),
        ("R5_NV_BDEV_FILE_API", "xring-modules/drivers/nv/xr_nv.c", "fput(", "/* leak */("),
        ("R5_NV_EXIT_NO_DOUBLE_FREE_AND_BOUNDS", "xring-modules/drivers/nv/xr_nv.c", "g_nve = NULL;", "/* dangling */"),
        ("R5_HWLOCK_DEVM_AND_OVERFLOW", "xring-modules/drivers/hwspinlock/xring_hwspinlock.c", "check_mul_overflow(", "mul_unsafe("),
        ("R5_IPC_HEAP_TASK_AND_KTHREAD_REF", "xring-modules/drivers/ipc/ipc_driver/xr_ipc_core.c", "get_task_struct(mdev->tx_kthread);", "/* no ref */"),
        ("R5_PMIC_KEY_TIMER_AND_TRACE_GUARD", "xring-modules/drivers/pmic/pmic_key.c", "timer_delete_sync(&power_volume_timer);", "del_timer(&power_volume_timer);"),
        ("R5_PMIC_MNTN_CLEAR_ERR_THREAD", "xring-modules/drivers/pmic/mntn_pmic_exception.c", "mntn_dev->vbd_thread = NULL;", "/* err_ptr */"),
        ("R5_PMIC_RTC_CLEAR_GLOBAL", "xring-modules/drivers/pmic/pmic_rtc.c", "g_pmic_rtc_dev = NULL;", "/* dangling */"),
        ("R5_REGULATOR_NO_UAF", "xring-modules/drivers/regulator/xr_ip_regulator_core.c", "sreg = rdev_get_drvdata(rdev);\n\tregulator_unregister(rdev);", "regulator_unregister(rdev);\n\tsreg = rdev_get_drvdata(rdev);"),
        ("R5_CLK_TRACEPOINT_EXPORT", "xring-modules/drivers/clk/clk.c", "EXPORT_TRACEPOINT_SYMBOL_GPL(clock_set_rate);", "/* omitted */"),
        ("R5_CLK_FIXED_RATE_NON_STATIC", "xring-modules/drivers/clk/xr-clk-fixed-rate.c", "struct clk_hw *devm_xr_clk_hw_fixed_rate(", "static struct clk_hw * __maybe_unused devm_xr_clk_hw_fixed_rate("),
        ("R5_CLK_PERI_DVS_NUL_TERM", "xring-modules/drivers/clk/dvfs/xr-peri-hw-dvs.c", "sizeof(inputstr) - 1", "sizeof(inputstr)"),
        ("R5_DDR_NULL_AND_CLEANUP", "xring-modules/drivers/ddr/ddr_devfreq/ddr_current_freq.c", "if (!g_current_freq_reg)", "if (0)"),
        ("R5_AVS_CANCEL_WORK_SYNC", "xring-modules/drivers/cpu_sched/avs/avs_driver.c", "cancel_delayed_work_sync(", "cancel_delayed_work("),
        ("R5_CPUFREQ_618_BOOST_AND_ATTR", "xring-modules/drivers/cpufreq/xr_cpufreq-hw.c", "cpufreq_boost_set_sw", "cpufreq_boost_legacy"),
        ("R5_THERMAL_WALT_EXIT_AND_SYSCTL", "xring-modules/drivers/thermal/xr_tm_main.c", "walt_thermal_exit();", "/* UAF */"),
        ("R5_THERMAL_CPU_PAUSE_FLUSH", "xring-modules/drivers/thermal/cpu_pause_cdev.c", "flush_work(&pause_cdev->exec_work);", "/* UAF */"),
        ("R5_PERF_ACTUATOR_DESC", "xring-modules/drivers/perf/perf_actuator/perf_actuator.c", "MODULE_DESCRIPTION(", "/* desc */("),
        ("R6_WWAN_EXCEPT_TIMER_SHUTDOWN_ORDER", "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_except.c", "timer_shutdown_sync(&except->timer);", "timer_delete(&except->timer);"),
        ("R6_WWAN_FSM_EXIT_SHUTDOWN", "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_fsm.c", "timer_shutdown_sync(&fsm->dev_state_poller);", "/* UAF */"),
        ("R6_WWAN_DPMAIF_EXIT_SHUTDOWN", "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_dpmaif.c", "timer_shutdown_sync(&dcb->ring_rel_ctrl_timer);", "/* UAF */"),
        ("R6_WWAN_DBGFS_KZALLOC_GUARD", "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_debugfs.c", "if (!buf)\n\t\treturn -ENOMEM;", "/* oom */"),
        ("R6_WWAN_ETHTOOL_HFUNC_BEFORE_RET", "xring-modules/drivers/modem/mediatek/wwan/tmi/common/mtk_ethtool.c", "rxfh_param->hfunc = ETH_RSS_HASH_TOP;\n\tif (!rxfh_param->indir && !rxfh_param->key)\n\t\treturn 0;", "if (!rxfh_param->indir && !rxfh_param->key)\n\t\treturn 0;\n\trxfh_param->hfunc = ETH_RSS_HASH_TOP;"),
        ("R6_TIMESYNC_SAFE_INIT_EXIT", "xring-modules/drivers/modem/mediatek/timesync_eap/timesync.c", 'const char *ptr_str = "unset";', "const char *ptr_str;"),
        ("R6_PCIE_REMOVE_CLEAR_PDEV_LIST", "xring-modules/drivers/pci/pcie-xring.c", "pdev_list[xring_pcie->port_num] = NULL;", "/* dangling */"),
        ("R6_IR_SPI_SAFE_KREALLOC_AND_TEARDOWN", "xiaomi-modules/consumerir/ir-spi.c", "idata->buffer = new;", "/* uaf */"),
        ("R6_TOUCH_MMAP_BOUNDS_AND_EFAULT", "xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_operations.c", "size > map_size - offset", "0"),
        ("R6_MIFP_CANCEL_SCREEN_DW_BEFORE_UNREG", "xiaomi-modules/fingerprint/mi_fp/fp_driver.c", "if (fp_dev->screen_state_wq)\n\t\tcancel_delayed_work_sync(&fp_dev->screen_state_dw);", "/* uaf */"),
        ("R6_NFC_ESE_NO_TIMER_PENDING_RACE", "xring-modules/drivers/nfc-mi/common_ese.c", "timer_delete_sync(&cold_reset->timer);", "if (timer_pending(&cold_reset->timer) == 1) timer_delete_sync(&cold_reset->timer);"),
        ("R6_SHUB_BOOT_PROBE_ROLLBACK", "xring-modules/drivers/sensorhub/boot/shub_boot_drv.c", "sh_unregister_recv_notifier(IPC_VC_AO_NS_SH_AP_DEFAULT,\n\t\t\tTAG_SH_PM_AP_SR, &g_sh_boot_msg);\n\t\tsh_timesync_cancel();", "/* leak */"),
        ("R6_SHUB_DC_EFAULT_AND_EXIT_ORDER", "xring-modules/drivers/sensorhub/framework/direct_channel/shub_direct_channel_dev.c", "return -EFAULT;", "return 1;"),
        ("R6_SR200_KTHREAD_WAIT_STOP", "xring-modules/drivers/uwb_sr200/sr200.c", "kthread_should_stop() || read_abort_requested", "0"),
        ("R6_NV_BIO_CROSS_PAGE_AND_PPOS", "xring-modules/drivers/nv/xr_nv.c", "BUILD_BUG_ON(ITEM_ID_MAX_LEN < NV_ITEM_SIZE * 3 + 1);", "/* unguarded */"),
        ("R6_THERMAL_WALT_SIGNED_TEMP_CMP", "xring-modules/drivers/thermal/walt_thermal.c", "(int)sysctl_task_pp_temp[PP_TEMP_TRIP]", "sysctl_task_pp_temp[PP_TEMP_TRIP]"),
        ("R6_PMIC_KEY_SHUTDOWN_AND_MNTN_DMD", "xring-modules/drivers/pmic/mntn_pmic_exception.c", "&g_ocp_dmd_dev", "&g_vbd_dmd_dev"),
        ("R6_AVS_SMC_SIZE_BOUNDS", "xring-modules/drivers/cpu_sched/avs/avs_driver.c", "size < 2 * sizeof(uint32_t) || size > sizeof(nv_info.buf.nv_data)", "0"),
        ("R6_DDR_RELEASE_NO_LEAK_AND_DEVM_CLEAR", "xring-modules/drivers/ddr/ddr_vote_dev/ddr_vote_dev.c", "if (vote_data->value == 0) {\n\t\tkfree(vote_data);", "if (vote_data->value == 0) {\n\t\t/* leak */"),
        ("R6_CLK_DVS_DEBUGFS_CLEANUP", "xring-modules/drivers/clk/dvfs/xr-media-hw-dvs.c", "debugfs_remove(g_media_dvs_dbgfs);", "/* leak */"),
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
    ap = argparse.ArgumentParser(description="Static contract gate for K-6.5b-Batch2.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--json", default="")
    args = ap.parse_args()

    root = Path(args.repo_root).resolve()
    st_pass = st_total = 0
    if args.self_test:
        st_pass, st_total = run_self_test(root)
        print(f"K65B_B2_CONTRACT_SELFTEST passed={st_pass}/{st_total}")
    vs = evaluate_contracts(root)
    print(f"K65B_B2_CONTRACTS violations={len(vs)}")
    for c, m in vs:
        print(f"  [{c}] {m}", file=sys.stderr)

    ok = (len(vs) == 0) and (not args.self_test or st_pass == st_total)
    if args.json:
        p = Path(args.json).resolve()
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps({
            "batch": "K-6.5b-Batch2",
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
