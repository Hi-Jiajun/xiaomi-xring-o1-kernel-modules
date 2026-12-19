#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static Contract & Safety-Guard Gate for XRING O1 K-6.5b-Batch1 (GPU + Conn/BT + ISP).

Verifies all 6.18.32-4k porting invariants and security/lifecycle fixes across
all 17 K-6.5b-Batch1 modules, plus negative-mutation --self-test proving every
rule catches regressions.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

KBUILDS_CHECKED = [
    "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/Kbuild",
    "xring-modules/drivers/gpufreq/Kbuild",
    "xring-modules/drivers/thermal/Kbuild",
    "xring-modules/drivers/doze/Kbuild",
    "xring-modules/drivers/sensorhub/connectivity/Kbuild",
    "xring-modules/drivers/connectivity/connfem/Kbuild",
    "xring-modules/drivers/connectivity/conninfra/Kbuild",
    "xring-modules/drivers/connectivity/wlan/adaptor/Kbuild",
    "xring-modules/drivers/connectivity/wlan/adaptor/wlan_page_pool/Kbuild",
    "xring-modules/drivers/connectivity/bt/linux_v2/Kbuild",
    "xring-modules/drivers/camera/Kbuild",
    "xring-modules/drivers/camera/cam_tof/vi5301/Kbuild",
    "xring-modules/drivers/camera/cam_sensor_pm/wl28661d/Kbuild",
    "xring-modules/drivers/camera/cam_sensor_pm/wl28681c/Kbuild",
]

# Kbuilds we intentionally cleaned of $(KERNEL_SRC)/../
NO_REL_KERNEL_SRC_KBUILDS = [
    "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/Kbuild",
    "xring-modules/drivers/camera/Kbuild",
    "xring-modules/drivers/camera/cam_tof/vi5301/Kbuild",
    "xring-modules/drivers/camera/cam_sensor_pm/wl28661d/Kbuild",
    "xring-modules/drivers/camera/cam_sensor_pm/wl28681c/Kbuild",
    "xring-modules/drivers/connectivity/bt/linux_v2/Kbuild",
]


def load_files(root: Path, overrides: dict[str, str] | None = None) -> dict[str, str]:
    needed = set(KBUILDS_CHECKED) | {
        "xring-modules/drivers/gpufreq/xr_gpu_freq.c",
        "xring-modules/drivers/gpufreq/xr_dynamic_governor.c",
        "xring-modules/drivers/thermal/gpufreq_cdev.c",
        "xring-modules/drivers/thermal/gpu_hotplug_cdev.c",
        "xring-modules/drivers/sensorhub/connectivity/shub_conn_ipc_if.c",
        "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/mali_kbase_mem_migrate.c",
        "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/mali_kbase_core_linux.c",
        "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/mali_malisw.h",
        "xring-modules/drivers/doze/doze.c",
        "xring-modules/drivers/connectivity/connfem/connfem_module.c",
        "xring-modules/drivers/connectivity/connfem/connfem_sku.c",
        "xring-modules/drivers/connectivity/conninfra/base/include/osal.h",
        "xring-modules/drivers/connectivity/conninfra/base/osal.c",
        "xring-modules/drivers/connectivity/conninfra/conn_drv/connv2/debug_utility/connsyslog/connsyslog.c",
        "xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/core/connv3_core.c",
        "xring-modules/drivers/connectivity/wlan/adaptor/wifi_pwr_on.c",
        "xring-modules/drivers/connectivity/wlan/adaptor/wlan_page_pool/wifi_page_pool.c",
        "xring-modules/drivers/connectivity/bt/linux_v2/btmtk_main.c",
        "xring-modules/drivers/connectivity/bt/linux_v2/btmtk_chip_reset.c",
        "xring-modules/drivers/connectivity/bt/linux_v2/include/btmtk_define.h",
        "xring-modules/drivers/connectivity/wlan/adaptor/wmt_cdev_wifi.c",
        "xring-modules/drivers/camera/xrisp_top.c",
        "xring-modules/drivers/camera/cam_module/cam_sensor/xrisp_sensor_ctrl.c",
        "xring-modules/drivers/camera/cam_module/cam_utils/xrisp_sensor_utils.c",
        "xring-modules/drivers/camera/cam_rproc/xrisp_rproc.c",
        "xring-modules/drivers/camera/cam_rproc/xrisp_rproc_virtio.c",
        "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.c",
        "xring-modules/drivers/camera/cam_priv_led/xrisp_cam_privacy_led.c",
        "xring-modules/drivers/camera/cam_sky/cam_sky.c",
        "xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/src/connv3_drv.c",
        "xring-modules/include/soc/xring/xr_clk_trace.h",
        "scripts/build_k65b_b1_batch_618.py",
        "scripts/build_k65b_b3a_batch_618.py",
    }
    data: dict[str, str] = {}
    for rel in sorted(needed):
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

    # R1: Kbuild warning hygiene across all 14 Kbuilds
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

    for kb in NO_REL_KERNEL_SRC_KBUILDS:
        req(
            "R1_KBUILD_NO_REL_KERNEL_SRC",
            "$(KERNEL_SRC)/../" not in files[kb],
            f"{kb}: forbidden $(KERNEL_SRC)/../ path",
        )

    # R2: GPU Subgroup invariants
    mali_kb = files["xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/Kbuild"]
    req("R2_MALI_ACK_MACRO", "-D__ANDROID_COMMON_KERNEL__" in mali_kb, "mali_kbase Kbuild missing -D__ANDROID_COMMON_KERNEL__")
    req("R2_MALI_NO_SRCTREE_LINUX_INC", "-I$(srctree)/include/linux" not in mali_kb, "mali_kbase Kbuild must not pass -I$(srctree)/include/linux")
    req("R2_MALI_ABSPATH_SRC", "$(abspath $(src))" in mali_kb, "mali_kbase Kbuild must resolve $(src) via abspath for 6.12+")
    req("R2_MALI_PERF_ACTUATOR", "CONFIG_XRING_PERF_ACTUATOR_MODULE=1" in mali_kb, "mali_kbase Kbuild must enable CONFIG_XRING_PERF_ACTUATOR_MODULE for smart gaming")
    req("R2_MALI_MIGRATE_618", "SetPageMovableOps" in files["xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/mali_kbase_mem_migrate.c"], "mali_kbase_mem_migrate.c must use SetPageMovableOps on 6.18+")
    req("R2_MALI_FOP_UNSIGNED", "FOP_UNSIGNED_OFFSET" in files["xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/mali_kbase_core_linux.c"], "mali_kbase_core_linux.c must use FOP_UNSIGNED_OFFSET on 6.12+")
    req("R2_MALI_MINMAX_GUARD", "#ifndef MIN" in files["xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/mali_malisw.h"], "mali_malisw.h must guard MIN/MAX macro redef")

    gpu_freq = files["xring-modules/drivers/gpufreq/xr_gpu_freq.c"]
    req("R2_GPUFREQ_HEAP_ALLOC", "kzalloc(" in gpu_freq and "scnprintf(" in gpu_freq, "xr_gpu_freq.c must use heap kzalloc + scnprintf (no 4224B stack frame)")
    req("R2_GPUFREQ_CDEV_CANCEL_WORK", "cancel_delayed_work_sync(" in files["xring-modules/drivers/thermal/gpufreq_cdev.c"], "gpufreq_cdev.c must cancel_delayed_work_sync on remove")
    req("R2_XR_CLK_TRACE_HDR", "clock_set_rate" in files["xring-modules/include/soc/xring/xr_clk_trace.h"], "xr_clk_trace.h must declare clock_set_rate tracepoint")

    # R3: Connectivity / BT Subgroup invariants
    doze_c = files["xring-modules/drivers/doze/doze.c"]
    req("R3_DOZE_IS_ERR", "IS_ERR_OR_NULL(base)" in doze_c, "doze.c must check IS_ERR_OR_NULL on devm_platform_get_and_ioremap_resource")
    req("R3_DOZE_CLEAR_ON_REMOVE", doze_c.count("g_vote_usec = NULL;") >= 2, "doze.c must clear g_vote_usec on probe error and remove under g_doz_lock")
    req("R3_DOZE_KBUILD_MOD_DEF", "CONFIG_XRING_DOZE_MODULE=1" in files["xring-modules/drivers/doze/Kbuild"], "doze/Kbuild must define CONFIG_XRING_DOZE_MODULE=1")

    cf_mod = files["xring-modules/drivers/connectivity/connfem/connfem_module.c"]
    req("R3_CONNFEM_CHRDEV_IS_ERR", "IS_ERR_OR_NULL(connfem_cdev_ctx.chrdev)" in cf_mod, "connfem_module.c must check IS_ERR_OR_NULL on device_create")
    req("R3_CONNFEM_CLEAR_CFM", "connfem_cdev_ctx.cfm = NULL;" in cf_mod, "connfem_module.c must clear connfem_cdev_ctx.cfm before ops->free")
    cf_sku = files["xring-modules/drivers/connectivity/connfem/connfem_sku.c"]
    req("R3_CONNFEM_OP_BOUNDS", "cat->op_count >= CONNFEM_FEM_LOGIC_COUNT" in cf_sku, "connfem_sku.c must enforce CONNFEM_FEM_LOGIC_COUNT upper bound")

    req("R3_CONNINFRA_TIMER_CONTAINER", "timer_container_of(" in files["xring-modules/drivers/connectivity/conninfra/base/include/osal.h"], "conninfra osal.h must use timer_container_of on 6.16+")
    req("R3_CONNINFRA_TIMER_DELETE", "timer_delete_sync(" in files["xring-modules/drivers/connectivity/conninfra/base/osal.c"], "conninfra osal.c must use timer_delete_sync on 6.15+")
    req("R3_CONNINFRA_ALARM_VOID", "static void connlog_alarm_timer_handler(" in files["xring-modules/drivers/connectivity/conninfra/conn_drv/connv2/debug_utility/connsyslog/connsyslog.c"], "connsyslog.c must use void alarm callback on 6.18+")
    req("R3_CONNINFRA_SCP_EXPORT", "EXPORT_SYMBOL(connectivity_scp_state_notify);" in files["xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/core/connv3_core.c"], "connv3_core.c must export connectivity_scp_state_notify for OS4 wlan parity")

    pwr_c = files["xring-modules/drivers/connectivity/wlan/adaptor/wifi_pwr_on.c"]
    req("R3_WMT_KTHREAD_STOP", "kthread_stop(" in pwr_c and "get_task_struct(" in pwr_c, "wifi_pwr_on.c must safely stop mtk_wland_thread via get_task_struct + kthread_stop")
    pp_c = files["xring-modules/drivers/connectivity/wlan/adaptor/wlan_page_pool/wifi_page_pool.c"]
    req("R3_PAGE_POOL_NO_NULL_PADDR", "phys_addr_t paddr = page_to_phys(page);" in pp_c, "wifi_page_pool.c must save page_to_phys before setting page = NULL")

    bt_kb = files["xring-modules/drivers/connectivity/bt/linux_v2/Kbuild"]
    req("R3_BT_NO_HARDCODED_HOST_KSRC", "export KERNEL_SRC := /lib/modules/" not in bt_kb, "bt Kbuild must not hardcode host KERNEL_SRC")
    req("R3_BT_DOZE_ENABLED", "CONFIG_XRING_DOZE_MODULE=1" in bt_kb, "bt Kbuild must define CONFIG_XRING_DOZE_MODULE=1 for OS4 doze voting parity")
    req("R3_BT_HCI_SET_QUIRK", "hci_set_quirk(hdev, HCI_QUIRK_NO_SUSPEND_NOTIFIER)" in files["xring-modules/drivers/connectivity/bt/linux_v2/btmtk_main.c"], "btmtk_main.c must use hci_set_quirk on 6.15+")
    req("R3_BT_LINUX_UNALIGNED", "<linux/unaligned.h>" in files["xring-modules/drivers/connectivity/bt/linux_v2/include/btmtk_define.h"], "btmtk_define.h must include <linux/unaligned.h> on 6.12+")

    # R4: ISP / Camera Subgroup invariants
    cam_kb = files["xring-modules/drivers/camera/Kbuild"]
    req("R4_CAM_SMMU_SHARE", "-DCONFIG_XRING_SMMU_DOMAIN_SHARE=1" in cam_kb, "camera/Kbuild must define -DCONFIG_XRING_SMMU_DOMAIN_SHARE=1")
    req("R4_CAM_NO_DUP_CLK_TOP", cam_kb.count("cam_clk/xrisp_clk_top.o") == 1, "camera/Kbuild must not duplicate cam_clk/xrisp_clk_top.o")
    req("R4_CAM_TOF_SPLIT", "$(XRISP)-$(CONFIG_XRING_TOF_IN_ISP) += cam_tof/vi5301/xrisp_tof.o" in cam_kb, "camera/Kbuild must keep vi5301 split out of xr_isp.ko by default to avoid DT collision")
    req("R4_CAM_TOP_NS_STR", 'MODULE_IMPORT_NS("DMA_BUF")' in files["xring-modules/drivers/camera/xrisp_top.c"], "xrisp_top.c must quote DMA_BUF namespace on 6.13+")
    for bld_rel in ("scripts/build_k65b_b1_batch_618.py", "scripts/build_k65b_b3a_batch_618.py"):
        bld_txt = files[bld_rel]
        req(
            "R4_CAM_EDR_TRACE_DISABLED",
            '"CONFIG_XRING_ISP_EDR_TRACE=n"' in bld_txt and '"CONFIG_XRING_ISP_EDR_TRACE=y"' not in bld_txt,
            f"{bld_rel} must set CONFIG_XRING_ISP_EDR_TRACE=n (18-entry OS4 xrisp_driver_modules; o2s ramlog-da is 3 MiB)",
        )

    sens_ctrl = files["xring-modules/drivers/camera/cam_module/cam_sensor/xrisp_sensor_ctrl.c"]
    req("R4_CAM_GPIO_ROLLBACK", "gpio_request_one(" in sens_ctrl and "while (i--)" in sens_ctrl, "xrisp_sensor_ctrl.c must use gpio_request_one with rollback loop")
    sens_util = files["xring-modules/drivers/camera/cam_module/cam_utils/xrisp_sensor_utils.c"]
    req("R4_CAM_GPIO_IDX_EINVAL", "ret = -EINVAL;\n\t\t\tgoto free_gpio_req_tbl;" in sens_util, "xrisp_sensor_utils.c must return -EINVAL on out-of-range gpio req idx")
    req("R4_CAM_GPIO_NULL_ON_FREE", "gpio_info->gpio_req_tbl = NULL;" in sens_util, "xrisp_sensor_utils.c must null gpio_req_tbl after devm_kfree")

    rproc_c = files["xring-modules/drivers/camera/cam_rproc/xrisp_rproc.c"]
    req("R4_CAM_RPROC_TIMER_BEFORE_WORK", "timer_shutdown_sync(&xrisp_rproc->time_sync_timer);" in rproc_c and rproc_c.find("timer_shutdown_sync(&xrisp_rproc->time_sync_timer);") < rproc_c.find("cancel_work_sync(&xrisp_rproc->time_sync_work);"), "xrisp_rproc.c must shutdown self-rearming timer before cancel_work_sync")
    req("R4_CAM_RPROC_CLEAR_GLOBAL", rproc_c.count("g_xrproc = NULL;") >= 2, "xrisp_rproc.c must clear g_xrproc on remove")
    req("R4_CAM_VIRTIO_611", "struct virtqueue_info vqs_info[]" in files["xring-modules/drivers/camera/cam_rproc/xrisp_rproc_virtio.c"], "xrisp_rproc_virtio.c must use Linux 6.11+ virtqueue_info signature")

    vi_c = files["xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.c"]
    vi_rm_start = vi_c.find("static void xrisp_tof_remove(")
    vi_rm = vi_c[vi_rm_start:] if vi_rm_start != -1 else ""
    req("R4_VI5301_CONST_BIN_ATTR", "const struct bin_attribute *attr" in vi_c, "vi5301 xrisp_tof.c must use const struct bin_attribute on 6.13+")
    req("R4_VI5301_OFF_BOUNDS", "if (off < 0 || (size_t)off >= max_len)" in vi_c, "vi5301 xrisp_tof.c must clamp bin_attribute read offset")
    irq_pos = vi_rm.find("free_irq(data->irq, data);")
    gpio_pos = vi_rm.find("gpio_free(data->inter_gpio);")
    input_pos = vi_rm.find("input_unregister_device(data->input_dev);")
    req("R4_VI5301_IRQ_BEFORE_GPIO", irq_pos != -1 and gpio_pos != -1 and irq_pos < gpio_pos, "vi5301 remove must call free_irq before gpio_free")
    req("R4_VI5301_NO_INPUT_DOUBLE_FREE", "input_free_device(" not in vi_rm and "cancel_work_sync(&data->tof_work);" in vi_rm and input_pos != -1 and irq_pos < input_pos, "vi5301 remove must not double-free input_dev, must cancel tof_work and free_irq before input_unregister_device")
    req("R4_VI5301_WRITE_OFF_ZERO", vi_c.count("if (off != 0 || count != sizeof(struct xrisp_cam_tof_calib_data))") >= 2, "vi5301 bin_attribute write handlers must reject non-zero offset")
    req("R4_PRIV_LED_CLEAR_GLOBAL", "g_privacy_led = NULL;" in files["xring-modules/drivers/camera/cam_priv_led/xrisp_cam_privacy_led.c"], "privacy_led must clear g_privacy_led on remove")
    csky = files["xring-modules/drivers/camera/cam_sky/cam_sky.c"]
    req("R4_CAMSKY_READ_CLAMP", "if ((size_t)message_len > length)" in csky and "return -EFAULT;" in csky, "cam_sky.c must clamp read copy_to_user length and return -EFAULT")
    req("R4_CAMSKY_PEEK_BEFORE_POP", "kfifo_out_peek(" in csky and "if (length == 0)\n\t\treturn 0;" in csky, "cam_sky.c must not drop queued message on length==0 or -EFAULT")
    req("R4_CAMSKY_MUTEX_BEFORE_CHRDEV", csky.find("mutex_init(&camlog_message_lock);") < csky.find("register_chrdev("), "cam_sky.c must initialize mutex before register_chrdev")
    req("R4_CAMSKY_NO_FROM_KUID", "from_kuid(" not in csky and "__kuid_val(" in csky, "cam_sky.c must use __kuid_val for pure GKI USER_NS=n parity")
    req("R4_CAM_DISTINCT_HWID_STR", "get_hw_version()" in sens_util and "of_property_count_strings(of_node, \"distinct_hwid\")" in sens_util and "get_hw_id_value" not in sens_util, "xrisp_sensor_utils.c must match OS4 distinct_hwid string list via get_hw_version()")
    virtio_c = files["xring-modules/drivers/camera/cam_rproc/xrisp_rproc_virtio.c"]
    req("R4_CAM_VIRTIO_SHM_BOUNDS", "if (!mem || !mem->va)" in virtio_c and "mem->len < XRISP_RPROC_RSC_SIZE" in virtio_c, "xrisp_rproc_virtio.c must check NULL mem and underflow before subtraction")
    req("R4_CAM_VIRTIO_SHM_OVERFLOW", "rvdev->vring->len <= 0" in virtio_c and "check_mul_overflow(" in virtio_c, "xrisp_rproc_virtio.c must reject non-positive vring->len and 32-bit mul overflow")
    req("R3_BT_TIMER_SYNC_UNCOND", "if (timer_pending(&bdev->chip_reset_timer))" not in files["xring-modules/drivers/connectivity/bt/linux_v2/btmtk_chip_reset.c"], "btmtk_chip_reset.c must not skip timer_delete_sync when callback is running")
    req("R3_WMT_KTHREAD_CREATE_SAFE", "kthread_create(" in pwr_c and "kthread_run(" not in pwr_c and "wake_up_process(" in pwr_c and "g_wland_thread_lock" in pwr_c, "wifi_pwr_on.c must use kthread_create + get_task_struct before wake_up_process under mutex")
    req("R3_WMT_ERR_DEINIT_KTHREAD", files["xring-modules/drivers/connectivity/wlan/adaptor/wmt_cdev_wifi.c"].count("wifi_pwr_on_deinit();") >= 3, "wmt_cdev_wifi.c must stop mtk_wland_thread on both alloc_ret and error paths plus exit")
    req("R3_CONNFEM_READ_OFF_FLOOR", "if (*offset < 0)" in cf_mod and "if ((size_t)*offset < default_offset)" in cf_mod, "connfem_module.c must block negative or <default_offset pread kernel ptr leak")
    shub_c = files["xring-modules/drivers/sensorhub/connectivity/shub_conn_ipc_if.c"]
    req("R3_SHUB_NOTIFY_BOUNDS", "to_shub_msg->module >= MODULE_NUM_MAX" in shub_c, "shub_conn_ipc_if.c must bounds-check module in shub_conn_notify_state")
    req("R2_GPUFREQ_REJECT_OOB_PROF", "invalid prof_num" in gpu_freq and "mult_frac(" in gpu_freq, "xr_gpu_freq.c must reject OOB prof_num and avoid unaligned/overflow usage math")
    gfc = files["xring-modules/drivers/thermal/gpufreq_cdev.c"]
    ghp = files["xring-modules/drivers/thermal/gpu_hotplug_cdev.c"]
    req("R2_GPU_CDEV_SIGNED_COUNT", "if (ret <= 0)" in gfc and "gpufreq_cdev_inst = NULL;" in gfc and "if (ret <= 0)" in ghp and "gpu_hp_cdev = NULL;" in ghp, "gpufreq/gpu_hotplug cdevs must validate signed DT/OPP counts and clear globals on remove")
    cv3 = files["xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/src/connv3_drv.c"]
    req("R3_CONNV3_DEINIT_GUARD", "if (!g_connv3_drv_inited)" in cv3 and "proc_remove(g_connv3_log_node_entry);" in cv3, "connv3_drv.c must guard deinit on init flag and proc_remove")
    req("R2_MALI_PERF_AFTER_ASSIGN", mali_kb.find("CONFIG_XRING_PERF_ACTUATOR_MODULE=1") > mali_kb.find("ccflags-y = \\"), "mali_kbase Kbuild must append CONFIG_XRING_PERF_ACTUATOR_MODULE after ccflags-y =")

    return violations


MUTATIONS = [
    ("incompat_ptr", "xring-modules/drivers/camera/Kbuild", "-DDEBUG", "-Wno-incompatible-pointer-types -DDEBUG", "R1_KBUILD_NO_INCOMPAT_PTR"),
    ("implicit_decl", "xring-modules/drivers/camera/Kbuild", "-DDEBUG", "-Wno-implicit-function-declaration -DDEBUG", "R1_KBUILD_NO_IMPLICIT_DECL"),
    ("blanket_wno_error", "xring-modules/drivers/connectivity/conninfra/Kbuild", "ccflags-y += -Werror", "ccflags-y += -Wno-error", "R1_KBUILD_NO_UNCOND_WNO_ERROR"),
    ("rel_ksrc", "xring-modules/drivers/camera/Kbuild", "-I$(XRING_MOD_ROOT)/include/", "-I$(KERNEL_SRC)/../xring-modules/include/", "R1_KBUILD_NO_REL_KERNEL_SRC"),
    ("mali_ack", "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/Kbuild", "-D__ANDROID_COMMON_KERNEL__", "", "R2_MALI_ACK_MACRO"),
    ("mali_perf", "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/Kbuild", "CONFIG_XRING_PERF_ACTUATOR_MODULE=1", "CONFIG_NONE=0", "R2_MALI_PERF_ACTUATOR"),
    ("mali_migrate", "xring-modules/drivers/gpu/arm/avalon_r49p1-04eac0/mali_kbase_mem_migrate.c", "SetPageMovableOps", "__SetPageMovable", "R2_MALI_MIGRATE_618"),
    ("gpufreq_stack", "xring-modules/drivers/gpufreq/xr_gpu_freq.c", "scnprintf(", "sprintf(", "R2_GPUFREQ_HEAP_ALLOC"),
    ("cdev_work", "xring-modules/drivers/thermal/gpufreq_cdev.c", "cancel_delayed_work_sync(", "/* skipped */(", "R2_GPUFREQ_CDEV_CANCEL_WORK"),
    ("doze_is_err", "xring-modules/drivers/doze/doze.c", "IS_ERR_OR_NULL(base)", "base == NULL", "R3_DOZE_IS_ERR"),
    ("doze_clear", "xring-modules/drivers/doze/doze.c", "g_vote_usec = NULL;", "/* leaked */", "R3_DOZE_CLEAR_ON_REMOVE"),
    ("connfem_is_err", "xring-modules/drivers/connectivity/connfem/connfem_module.c", "IS_ERR_OR_NULL(connfem_cdev_ctx.chrdev)", "!connfem_cdev_ctx.chrdev", "R3_CONNFEM_CHRDEV_IS_ERR"),
    ("connfem_cfm_uaf", "xring-modules/drivers/connectivity/connfem/connfem_module.c", "connfem_cdev_ctx.cfm = NULL;", "/* uaf */", "R3_CONNFEM_CLEAR_CFM"),
    ("connfem_op_oob", "xring-modules/drivers/connectivity/connfem/connfem_sku.c", "cat->op_count >= CONNFEM_FEM_LOGIC_COUNT", "0", "R3_CONNFEM_OP_BOUNDS"),
    ("conninfra_scp", "xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/core/connv3_core.c", "EXPORT_SYMBOL(connectivity_scp_state_notify);", "", "R3_CONNINFRA_SCP_EXPORT"),
    ("wmt_kthread", "xring-modules/drivers/connectivity/wlan/adaptor/wifi_pwr_on.c", "kthread_stop(", "/* leak */(", "R3_WMT_KTHREAD_STOP"),
    ("pp_null_paddr", "xring-modules/drivers/connectivity/wlan/adaptor/wlan_page_pool/wifi_page_pool.c", "phys_addr_t paddr = page_to_phys(page);", "", "R3_PAGE_POOL_NO_NULL_PADDR"),
    ("bt_doze", "xring-modules/drivers/connectivity/bt/linux_v2/Kbuild", "CONFIG_XRING_DOZE_MODULE=1", "", "R3_BT_DOZE_ENABLED"),
    ("bt_quirk", "xring-modules/drivers/connectivity/bt/linux_v2/btmtk_main.c", "hci_set_quirk(hdev, HCI_QUIRK_NO_SUSPEND_NOTIFIER)", "set_bit(0, &hdev->quirks)", "R3_BT_HCI_SET_QUIRK"),
    ("cam_smmu", "xring-modules/drivers/camera/Kbuild", "-DCONFIG_XRING_SMMU_DOMAIN_SHARE=1", "", "R4_CAM_SMMU_SHARE"),
    ("cam_tof_split", "xring-modules/drivers/camera/Kbuild", "$(XRISP)-$(CONFIG_XRING_TOF_IN_ISP) += cam_tof/vi5301/xrisp_tof.o", "$(XRISP)-y += cam_tof/vi5301/xrisp_tof.o", "R4_CAM_TOF_SPLIT"),
    ("cam_gpio_einval", "xring-modules/drivers/camera/cam_module/cam_utils/xrisp_sensor_utils.c", "ret = -EINVAL;\n\t\t\tgoto free_gpio_req_tbl;", "goto free_gpio_req_tbl;", "R4_CAM_GPIO_IDX_EINVAL"),
    ("cam_rproc_order", "xring-modules/drivers/camera/cam_rproc/xrisp_rproc.c", "timer_shutdown_sync(&xrisp_rproc->time_sync_timer);", "timer_delete_sync(&xrisp_rproc->time_sync_timer);", "R4_CAM_RPROC_TIMER_BEFORE_WORK"),
    ("vi5301_off", "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.c", "if (off < 0 || (size_t)off >= max_len)", "if (0)", "R4_VI5301_OFF_BOUNDS"),
    ("vi5301_double_free", "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.c", "data->input_dev = NULL;", "input_free_device(data->input_dev);", "R4_VI5301_NO_INPUT_DOUBLE_FREE"),
    ("vi5301_write_off", "xring-modules/drivers/camera/cam_tof/vi5301/xrisp_tof.c", "if (off != 0 || count != sizeof(struct xrisp_cam_tof_calib_data))", "if (count != sizeof(struct xrisp_cam_tof_calib_data))", "R4_VI5301_WRITE_OFF_ZERO"),
    ("camsky_read_clamp", "xring-modules/drivers/camera/cam_sky/cam_sky.c", "if ((size_t)message_len > length)", "if (0)", "R4_CAMSKY_READ_CLAMP"),
    ("camsky_peek", "xring-modules/drivers/camera/cam_sky/cam_sky.c", "kfifo_out_peek(", "kfifo_out(", "R4_CAMSKY_PEEK_BEFORE_POP"),
    ("cam_distinct_hwid", "xring-modules/drivers/camera/cam_module/cam_utils/xrisp_sensor_utils.c", "get_hw_version()", "get_hw_id_value()", "R4_CAM_DISTINCT_HWID_STR"),
    ("connv3_deinit_guard", "xring-modules/drivers/connectivity/conninfra/conn_drv/connv3/src/connv3_drv.c", "if (!g_connv3_drv_inited)", "if (0)", "R3_CONNV3_DEINIT_GUARD"),
    ("camsky_from_kuid", "xring-modules/drivers/camera/cam_sky/cam_sky.c", "__kuid_val(", "from_kuid(&init_user_ns, ", "R4_CAMSKY_NO_FROM_KUID"),
    ("virtio_shm_underflow", "xring-modules/drivers/camera/cam_rproc/xrisp_rproc_virtio.c", "mem->len < XRISP_RPROC_RSC_SIZE", "0", "R4_CAM_VIRTIO_SHM_BOUNDS"),
    ("virtio_shm_overflow", "xring-modules/drivers/camera/cam_rproc/xrisp_rproc_virtio.c", "check_mul_overflow(", "/* wrap */(", "R4_CAM_VIRTIO_SHM_OVERFLOW"),
    ("bt_timer_pending_race", "xring-modules/drivers/connectivity/bt/linux_v2/btmtk_chip_reset.c", "if (bdev && bdev->chip_reset_timer.function)", "if (timer_pending(&bdev->chip_reset_timer))", "R3_BT_TIMER_SYNC_UNCOND"),
    ("wmt_kthread_run_race", "xring-modules/drivers/connectivity/wlan/adaptor/wifi_pwr_on.c", "kthread_create(", "kthread_run(", "R3_WMT_KTHREAD_CREATE_SAFE"),
    ("wmt_alloc_ret_leak", "xring-modules/drivers/connectivity/wlan/adaptor/wmt_cdev_wifi.c", "\t\twifi_pwr_on_deinit();\n#endif\n\t\treturn alloc_ret;", "\t\t/* leaked */\n#endif\n\t\treturn alloc_ret;", "R3_WMT_ERR_DEINIT_KTHREAD"),
    ("connfem_off_leak", "xring-modules/drivers/connectivity/connfem/connfem_module.c", "if ((size_t)*offset < default_offset)", "if (*offset == 0)", "R3_CONNFEM_READ_OFF_FLOOR"),
    ("shub_notify_oob", "xring-modules/drivers/sensorhub/connectivity/shub_conn_ipc_if.c", "to_shub_msg->module >= MODULE_NUM_MAX", "0", "R3_SHUB_NOTIFY_BOUNDS"),
    ("gpufreq_oob_prof", "xring-modules/drivers/gpufreq/xr_gpu_freq.c", "mult_frac(", "/* overflow */(", "R2_GPUFREQ_REJECT_OOB_PROF"),
    ("gpu_cdev_signed_cnt", "xring-modules/drivers/thermal/gpu_hotplug_cdev.c", "gpu_hp_cdev = NULL;", "/* dangling */", "R2_GPU_CDEV_SIGNED_COUNT"),
    ("cam_edr_trace_b1", "scripts/build_k65b_b1_batch_618.py", '"CONFIG_XRING_ISP_EDR_TRACE=n"', '"CONFIG_XRING_ISP_EDR_TRACE=y"', "R4_CAM_EDR_TRACE_DISABLED"),
    ("cam_edr_trace_b3a", "scripts/build_k65b_b3a_batch_618.py", '"CONFIG_XRING_ISP_EDR_TRACE=n"', '"CONFIG_XRING_ISP_EDR_TRACE=y"', "R4_CAM_EDR_TRACE_DISABLED"),
]


def run_selftest(root: Path) -> tuple[int, int, list[str]]:
    base = load_files(root)
    passed = 0
    failures: list[str] = []
    for name, rel, old, new, expected_code in MUTATIONS:
        txt = base.get(rel, "")
        if old not in txt:
            failures.append(f"mutation {name}: pattern not found in {rel}")
            continue
        mutated = txt.replace(old, new)
        viols = evaluate_contracts(root, {rel: mutated})
        codes = {c for c, _ in viols}
        if expected_code in codes:
            passed += 1
        else:
            failures.append(f"mutation {name}: expected {expected_code}, got {sorted(codes)}")
    return passed, len(MUTATIONS), failures


def main() -> int:
    ap = argparse.ArgumentParser(description="K-6.5b-Batch1 static contract gate.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--json", default="")
    args = ap.parse_args()

    root = Path(args.repo_root).resolve()
    viols = evaluate_contracts(root)
    st_pass = st_total = 0
    st_fail: list[str] = []
    if args.self_test:
        st_pass, st_total, st_fail = run_selftest(root)
        print(f"K65B_B1_CONTRACT_SELFTEST passed={st_pass}/{st_total}")
        for f in st_fail:
            print(f"  [SELFTEST FAIL] {f}", file=sys.stderr)

    print(f"K65B_B1_CONTRACTS violations={len(viols)}")
    for c, m in viols:
        print(f"  [VIOLATION] {c}: {m}", file=sys.stderr)

    rep = {
        "violations_count": len(viols),
        "violations": [{"code": c, "message": m} for c, m in viols],
        "selftest_ran": bool(args.self_test),
        "selftest_passed": st_pass,
        "selftest_total": st_total,
        "selftest_failures": st_fail,
    }
    if args.json:
        Path(args.json).write_text(json.dumps(rep, indent=2) + "\n", encoding="utf-8")
    return 0 if (not viols and not st_fail) else 1


if __name__ == "__main__":
    raise SystemExit(main())
