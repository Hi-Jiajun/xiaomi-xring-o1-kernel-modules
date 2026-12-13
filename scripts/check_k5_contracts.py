#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static + Binary ELF Contract Gate for XRING O1 K-5 Batch (VPU + Audio).

Includes mandatory --self-test mode injecting a deliberate violation into an
isolated NVMe scratch copy for EVERY contract rule so false-green is impossible.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

K5_KBUILDS = [
    "xring-modules/drivers/video/xring_vpu_memmap/Kbuild",
    "xring-modules/drivers/video/vdec/Kbuild",
    "xring-modules/drivers/video/venc/Kbuild",
    "xring-modules/drivers/audio/Kbuild",
    "xring-modules/drivers/audio/asoc/codec/Kbuild",
]

K5_LIFO_PAIRS = [
    (
        "xring-modules/drivers/video/xring_vpu_memmap/memmap.c",
        "vpu_memmap_exit",
        ["misc_deregister(", "kfree(total_head)", "mutex_destroy(&mlist_lock)"],
    ),
    (
        "xring-modules/drivers/audio/fk_audio.c",
        "xring_audio_exit",
        ["audio_platform_exit()", "fk_acore_exit()", "audio_common_exit()", "xring_adsp_driver_exit()"],
    ),
    (
        "xring-modules/drivers/audio/common/fk-common-init.c",
        "audio_common_exit",
        ["xr_audio_calibration_exit()", "fk_audio_tool_exit()", "fk_audio_pinctrl_exit()",
         "fk_audio_ipc_exit()", "xr_audio_dt_shells_exit()", "xr_audif_exit()", "fk_audio_cma_exit()"],
    ),
    (
        "xring-modules/drivers/audio/adsp/adsp_driver_init.c",
        "xring_adsp_driver_exit",
        ["adsp_ssr_exit()", "adsp_boot_exit()"],
    ),
    (
        "xring-modules/drivers/audio/asoc/platform_init.c",
        "audio_platform_exit",
        ["fk_asoc_machine_exit()", "fk_audio_usb_exit()", "fk_fe_dai_exit()"],
    ),
    (
        "xring-modules/drivers/audio/asoc/codec/xring_audio_hw_third_init.c",
        "xring_audio_hw_third_exit",
        ["xring_smartpa_subexit()", "xring_codec_subexit()", "madera_codec_subexit()"],
    ),
    (
        "xring-modules/drivers/audio/asoc/codec/xring_codec/madera/madera-codec-init.c",
        "madera_codec_subexit",
        ["madera_extcon_driver_exit()", "cs47l92_codec_driver_exit()", "madera_dev_module_exit()"],
    ),
]

K5_REQUIRED_NEW_FILES = [
    "include/xring_k5_logic.h",
    "xring-modules/drivers/audio/common/xr-audio-calibration.h",
    "xring-modules/drivers/audio/common/xr-audio-calibration.c",
    "xring-modules/drivers/audio/asoc/codec/Kbuild",
    "xring-modules/drivers/audio/asoc/codec/xring_audio_hw_third_init.c",
]

K5_ZERO_INIT_CHECKS = [
    ("xring-modules/drivers/video/xring_vpu_memmap/memmap.c", "struct vpu_dma_buf dma_buf = { 0 };"),
    ("xring-modules/drivers/video/vdec/hantro_vcmd.c", "struct cmdbuf_mem_parameter mem = { 0 };"),
    ("xring-modules/drivers/video/vdec/hantro_vcmd.c", "struct config_parameter param = { 0 };"),
    ("xring-modules/drivers/video/vdec/vdec_mdr.c", "struct mdr_register_module_result info = { 0 };"),
    ("xring-modules/drivers/video/venc/vcx_vcmd_driver.c", "struct vcmd_core_reg_wr_cfg cfg = { 0 };"),
    ("xring-modules/drivers/video/venc/vcx_vcmd_driver.c", "struct cmdbuf_mem_parameter mem = { 0 };"),
    ("xring-modules/drivers/audio/common/xr-audio-calibration.c", "struct xring_k5_aud_cal_ctx ctx = { 0 };"),
    ("xring-modules/drivers/audio/common/xr-audio-calibration.c", "struct xring_k5_aud_scene_content sc = { 0 };"),
    ("xring-modules/drivers/audio/common/xr-audio-calibration.c", "struct xring_k5_aud_pipeline_ctx pl = { 0 };"),
    ("xring-modules/drivers/audio/common/fk-audio-tool-core.c", "struct SneceContent cal_data_t = { 0 };"),
]

REQUIRED_XR_AUDIO_COMPAT = [
    "xring,xr-compress-dsp",
    "xring,xr-dai-mi2s0",
    "xring,xr-dai-i2s",
    "xring,xr-dai-multi-i2s",
    "xring,xr-dai-vad-i2s",
    "xring,xr-dai-multi-tdm",
    "xring,xr-dai-audio-usb",
    "xring,xr-dai-fe",
    "xring,xr-haptic",
    "xring,xr-hf-dsp",
    "xring,xr-incall-dsp",
    "xring,xr-karaoke",
    "xring,xr-loopback-dsp",
    "xring,xr-lsm-dsp",
    "xring,xr-mmap-dsp",
    "xring,xr-pcm-routing",
    "xring,xr-pcm-dsp",
    "xring,xr-ultra-pcm",
    "xring,xr-fast-pcm",
    "xring,xr-direct-pcm",
    "xring,xr-spatial",
    "xring,xr-voice-dsp",
    "xring,xr-voip-dsp",
    "xring,xr-audio-cma",
    "xring,xr-audio-pinctrl",
    "xring,xr-audio-tool",
    "xring,xr-audio-usb",
    "xring,audio-ipc-drv",
    "xring,audio-mbx-drv",
]

REQUIRED_AUDIO_ASOC_EXPORTS = [
    "usb2aud_cb_register",
    "usb2aud_cb_unregister",
    "xr_adsp_ssr_register",
    "xr_adsp_ssr_unregister",
    "xr_audio_ipc_register",
    "xr_audio_ipc_unregister",
    "xr_audio_ipc_data_send",
    "xr_audio_memory_alloc",
    "get_device_snd_type",
]

FORBIDDEN_AUDIO_ASOC_HWSOC_EXPORTS = [
    "aud_dbg_trace",
    "aud_log_check",
    "aud_log_enable",
    "aud_log_info_query",
    "aud_log_lev_up_get",
    "aud_log_lev_up_set",
    "aud_log_mod_name",
]

REQUIRED_AUDIO_ASOC_HWSOC_IMPORTS = [
    "aud_log_enable",
    "aud_log_info_query",
    "aud_log_lev_up_get",
    "aud_log_lev_up_set",
    "aud_log_mod_name",
]


def _extract_fn_body(text: str, fn_name: str) -> str | None:
    m = re.search(rf"\b{re.escape(fn_name)}\s*\([^)]*\)\s*\{{", text)
    if not m:
        return None
    i = m.end()
    depth = 1
    while i < len(text) and depth > 0:
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
        i += 1
    return text[m.end():i - 1]


def run_checks(
    repo: Path,
    ko_dir: Path | None = None,
    local_symvers: Path | None = None,
    our_symvers: Path | None = None,
    llvm_bin: Path | None = None,
) -> list[dict]:
    failures: list[dict] = []

    def fail(rule: str, detail: str) -> None:
        failures.append({"rule": rule, "detail": detail})

    # R1: Required new K-5 independent files exist and contain zero U+00B7 middle dots
    for rel in K5_REQUIRED_NEW_FILES:
        p = repo / rel
        if not p.is_file():
            fail("R1_FILES", f"missing required file: {rel}")
            continue
        if "\u00b7" in p.read_text(encoding="utf-8", errors="replace"):
            fail("R1_NO_MIDDOT", f"U+00B7 middle dot found in {rel}")

    # R2: Kbuild hygiene — no $(KERNEL_SRC)/../, no -Wno-incompatible-pointer-types,
    #     no -Wno-implicit-function-declaration, VPU must define CONFIG_XRING_SMMU_DOMAIN_SHARE=1
    for rel in K5_KBUILDS:
        p = repo / rel
        if not p.is_file():
            fail("R2_KBUILD", f"missing Kbuild: {rel}")
            continue
        txt = p.read_text(encoding="utf-8", errors="replace")
        if "$(KERNEL_SRC)/../" in txt:
            fail("R2_KBUILD_PARENT_REF", f"{rel} still references $(KERNEL_SRC)/../")
        if "-Wno-incompatible-pointer-types " in txt or re.search(r"-Wno-incompatible-pointer-types\b(?!-discards)", txt):
            fail("R2_KBUILD_INCOMPAT_PTR", f"{rel} suppresses -Wincompatible-pointer-types (KCFI hazard)")
        if "-Wno-implicit-function-declaration" in txt:
            fail("R2_KBUILD_IMPLICIT_DECL", f"{rel} suppresses -Wimplicit-function-declaration")
        if rel in ("xring-modules/drivers/video/vdec/Kbuild", "xring-modules/drivers/video/venc/Kbuild"):
            if "-DCONFIG_XRING_SMMU_DOMAIN_SHARE=1" not in txt:
                fail("R2_VPU_SMMU_5ARG", f"{rel} missing -DCONFIG_XRING_SMMU_DOMAIN_SHARE=1")

    # R3: VPU 3 OS4 IOCTLs + xring_memmap_set_device rename + SMMU order
    vdec_h = (repo / "platform/O1/vpu/vdec/hantrovcmd.h").read_text(encoding="utf-8", errors="replace")
    if "HANTRO_VCMD_IOCH_RELEASE_OWNERS" not in vdec_h or "HANTRO_VCMD_IOCH_RELEASE_OWNER" not in vdec_h:
        fail("R3_VDEC_IOCTLS", "hantrovcmd.h missing IOCTL 46/47 definitions")
    venc_h = (repo / "platform/O1/vpu/venc/vcx_driver.h").read_text(encoding="utf-8", errors="replace")
    if "HANTRO_IOCH_WRITE_CORE_REGS" not in venc_h or "struct vcmd_core_reg_wr_cfg" not in venc_h:
        fail("R3_VENC_IOCTL54", "vcx_driver.h missing IOCTL 54 / struct vcmd_core_reg_wr_cfg")
    mm_c = (repo / "xring-modules/drivers/video/xring_vpu_memmap/memmap.c").read_text(encoding="utf-8", errors="replace")
    if "EXPORT_SYMBOL_GPL(xring_memmap_set_device)" not in mm_c:
        fail("R3_MEMMAP_EXPORT", "memmap.c must export xring_memmap_set_device")
    vdec_pm = (repo / "xring-modules/drivers/video/vdec/vdec_power_manager.c").read_text(encoding="utf-8", errors="replace")
    hw_init = _extract_fn_body(vdec_pm, "vdec_subsys_hw_init") or ""
    p_tcu = hw_init.find("XRING_SMMU_TCU_POWER_ON")
    p_sid = hw_init.find("xring_smmu_sid_set")
    p_tbu = hw_init.find("XRING_SMMU_TBU_POWER_ON")
    if not (0 <= p_tcu < p_sid < p_tbu):
        fail("R3_VDEC_SMMU_ORDER", "vdec_subsys_hw_init must follow OS4 tcu -> sid -> tbu order")
    venc_clk_c = (repo / "xring-modules/drivers/video/venc/venc_clk.c").read_text(encoding="utf-8", errors="replace")
    for label, txt in (("vdec_power_manager.c", vdec_pm), ("venc_clk.c", venc_clk_c)):
        if 'of_property_count_u32_elems(' in txt and 'power-levels-array' in txt:
            fail("R3_VPU_PWR_LVL_STR", f"{label} must parse power-levels-array as strings, not u32")
        if 'of_property_count_strings(' not in txt or 'of_property_read_string_index(' not in txt:
            fail("R3_VPU_PWR_LVL_STR", f"{label} missing string-array DT parser for power-levels-array")

    # R4: VDEC hw_build_id (0x1fc000 + main_off + 0x4d4) auto-refresh hooks + IRQ-safe lock
    vcmd_c = (repo / "xring-modules/drivers/video/vdec/hantro_vcmd.c").read_text(encoding="utf-8", errors="replace")
    abn_c = (repo / "xring-modules/drivers/video/vdec/hantro_abnormal_irq.c").read_text(encoding="utf-8", errors="replace")
    hdec_c = (repo / "xring-modules/drivers/video/vdec/hantro_dec.c").read_text(encoding="utf-8", errors="replace")
    vmdr_c = (repo / "xring-modules/drivers/video/vdec/vdec_mdr.c").read_text(encoding="utf-8", errors="replace")
    for label, txt, needle in [
        ("latch", vcmd_c, "xring_k5_vdec_bid_latch("),
        ("irq_bus_err", abn_c, "vcmd_mark_dev_bus_err(dev)"),
        ("irq_refresh", abn_c, "vcmd_refresh_dev_hw_build_id(dev, true"),
        ("reset_asic", vcmd_c, 'vcmd_refresh_dev_hw_build_id(&dev[n], true, "vcmd_reset_asic")'),
        ("reset_cur", vcmd_c, 'vcmd_refresh_dev_hw_build_id(dev, true, "vcmd_reset_current_asic")'),
        ("watchdog", vcmd_c, 'vcmd_refresh_dev_hw_build_id(dev, true, "watchdog")'),
        ("pm_resume", vcmd_c, 'vcmd_refresh_dev_hw_build_id(dev, true, "pm_resume")'),
        ("ioctl_cmdbuf", vcmd_c, 'vcmd_refresh_mgr_hw_build_id(vcmd_mgr, false, "ioctl_get_cmdbuf_param")'),
        ("ioctl_vcmd", vcmd_c, 'vcmd_refresh_dev_hw_build_id(dev, false, "ioctl_get_vcmd_param")'),
        ("open", vcmd_c, 'vcmd_refresh_mgr_hw_build_id(vcmd_mgr, false, "open")'),
        ("vcmd_isr_err", vcmd_c, "vcmd_mark_dev_bus_err(dev);"),
        ("vcmd_cmd_err", vcmd_c, 'vcmd_refresh_dev_hw_build_id(dev, true, "vcmd_cmd_err")'),
        ("hantrodec_reset", hdec_c, 'vcmd_refresh_mgr_hw_build_id(dec_dev->priv_data, true'),
        ("mdr_reset", vmdr_c, 'vcmd_refresh_mgr_hw_build_id(dec_dev->priv_data, false, "mdr_reset")'),
        ("dma_wmb", vcmd_c, "dma_wmb()"),
    ]:
        if needle not in txt:
            fail("R4_VDEC_BID_HOOK", f"missing VDEC hw_build_id hook: {label}")
    if "MODULE_DEVICE_TABLE(of, vdec_of_match);" not in hdec_c:
        fail("R3_VDEC_OF_ALIAS", "hantro_dec.c missing MODULE_DEVICE_TABLE(of, vdec_of_match)")

    # R5: No bare spin_lock() on reg_mem_lock or owner_lock, no GFP_KERNEL inside IRQ refresh
    ref_body = _extract_fn_body(vcmd_c, "vcmd_refresh_dev_hw_build_id") or ""
    if "spin_lock_irqsave(&dev->reg_mem_lock" not in ref_body or "spin_unlock_irqrestore(&dev->reg_mem_lock" not in ref_body:
        fail("R5_IRQ_SPINLOCK", "vcmd_refresh_dev_hw_build_id must use spin_lock_irqsave/irqrestore")
    if "power_count[POWER_VDEC_CORE]" not in ref_body or "power_count[POWER_VDEC_SUBSYS]" not in ref_body:
        fail("R4_VDEC_BID_PWR_GUARD", "vcmd_refresh_dev_hw_build_id must gate MMIO on VDEC core+subsys power_count")
    if "GFP_KERNEL" in ref_body or "msleep(" in ref_body or "mutex_lock(" in ref_body:
        fail("R5_ATOMIC_SLEEP", "vcmd_refresh_dev_hw_build_id must not sleep or allocate GFP_KERNEL")
    if re.search(r"\bspin_lock\s*\(\s*&[^)]*(reg_mem_lock|owner_lock)", vcmd_c):
        fail("R5_BARE_SPINLOCK", "bare spin_lock() on IRQ-shared reg_mem_lock/owner_lock in hantro_vcmd.c")
    vcm_c = (repo / "xring-modules/drivers/video/vdec/vdec_clk_manager.c").read_text(encoding="utf-8", errors="replace")
    if re.search(r"\bspin_lock\s*\(\s*&[^)]*owner_lock", vcm_c):
        fail("R5_BARE_SPINLOCK", "bare spin_lock() on owner_lock in vdec_clk_manager.c")
    rm_owner = _extract_fn_body(vcm_c, "xring_vdec_clk_mgr_remove_owner") or ""
    if "spin_lock_irqsave(&cm->owner_lock" not in rm_owner:
        fail("R5_IRQ_SPINLOCK", "xring_vdec_clk_mgr_remove_owner must use spin_lock_irqsave")

    # R6: If unregister_trace_* is ever called in K-5 dirs, tracepoint_synchronize_unregister() must exist
    for sub in ("xring-modules/drivers/video/vdec", "xring-modules/drivers/video/venc", "xring-modules/drivers/audio"):
        d = repo / sub
        if not d.is_dir():
            continue
        for cf in sorted(d.rglob("*.c")):
            s = cf.read_text(encoding="utf-8", errors="replace")
            if "unregister_trace_" in s and "tracepoint_synchronize_unregister()" not in s:
                fail("R6_TRACEPOINT_SYNC", f"{cf.relative_to(repo)} calls unregister_trace_* without tracepoint_synchronize_unregister()")

    # R7: Strict LIFO teardown ordering
    for rel, fn_name, order in K5_LIFO_PAIRS:
        p = repo / rel
        if not p.is_file():
            fail("R7_LIFO", f"missing {rel}")
            continue
        body = _extract_fn_body(p.read_text(encoding="utf-8", errors="replace"), fn_name)
        if body is None:
            fail("R7_LIFO", f"{rel}: function {fn_name} not found")
            continue
        pos = -1
        for tok in order:
            idx = body.find(tok)
            if idx < 0:
                fail("R7_LIFO", f"{rel}:{fn_name} missing call {tok}")
                break
            if idx < pos:
                fail("R7_LIFO", f"{rel}:{fn_name} out-of-order (expected {tok} later)")
                break
            pos = idx

    # R8: IPC rmmod deadlock prevention (g_ipc_thrd_stop -> complete_all -> kthread_stop)
    ipc_c = (repo / "xring-modules/drivers/audio/common/fk-audio-ipc.c").read_text(encoding="utf-8", errors="replace")
    ipc_exit = _extract_fn_body(ipc_c, "fk_audio_ipc_exit") or ""
    p_flag = ipc_exit.find("atomic_set(&g_ipc_thrd_stop, 1)")
    p_comp = ipc_exit.find("complete_all(&k_dsp2ap_signal)")
    p_stop = ipc_exit.find("kthread_stop(dsp2ap_msg_thrd)")
    if not (0 <= p_flag < p_comp < p_stop):
        fail("R8_IPC_DEADLOCK", "fk_audio_ipc_exit must set g_ipc_thrd_stop before complete_all and kthread_stop")

    # R9: Zero-initialized stack structs crossing user/firmware boundaries
    for rel, snippet in K5_ZERO_INIT_CHECKS:
        p = repo / rel
        if not p.is_file() or snippet not in p.read_text(encoding="utf-8", errors="replace"):
            fail("R9_ZERO_INIT", f"{rel} missing zero-init: {snippet}")

    # R10: Zero leftover xring,fk-* DT strings in audio C sources + all required xring,xr-* present
    audio_root = repo / "xring-modules/drivers/audio"
    audio_blob = []
    for cf in sorted(audio_root.rglob("*.c")):
        s = cf.read_text(encoding="utf-8", errors="replace")
        if "xring,fk-" in s:
            fail("R10_LEFTOVER_FK_DT", f"leftover xring,fk- in {cf.relative_to(repo)}")
        audio_blob.append(s)
    joined_audio = "\n".join(audio_blob)
    for compat in REQUIRED_XR_AUDIO_COMPAT:
        if f'"{compat}"' not in joined_audio:
            fail("R10_MISSING_XR_DT", f"missing OS4 DT string: {compat}")

    # R11: /dev/xring_audio_cal IOCTLs + single-fetch TOCTOU + u16 cap + CS47L92 BCLK + CS35L45 prefix
    cal_c = (repo / "xring-modules/drivers/audio/common/xr-audio-calibration.c").read_text(encoding="utf-8", errors="replace")
    for tok in ('"xring_audio_cal"', "_IOWR('C', 223, void *)", "_IOWR('C', 228, void *)",
                "fk_audio_tool_set_cal_k(", "xr_audio_memory_alloc(int mem_id, struct device *dev,"):
        if tok not in cal_c:
            fail("R11_AUDIO_CAL", f"xr-audio-calibration.c missing {tok}")
    if "fk_audio_tool_set_cal(" in cal_c:
        fail("R11_AUDIO_CAL_TOCTOU", "xr-audio-calibration.c must use single-fetch fk_audio_tool_set_cal_k()")
    if "xring_k5_aud_mem_id_to_static(" not in cal_c:
        fail("R11_AUDIO_MEM_ID_MAP", "xr_audio_memory_alloc must translate OS4 mem_id=11 via xring_k5_aud_mem_id_to_static()")
    mem_alloc_body = _extract_fn_body(cal_c, "xr_audio_memory_alloc") or ""
    if "if (!dev)" not in mem_alloc_body:
        fail("R11_AUDIO_DMA_DEV_GUARD", "xr_audio_memory_alloc must guard dynamic CMA dev != NULL")
    cma_c = (repo / "xring-modules/drivers/audio/common/fk-audio-cma.c").read_text(encoding="utf-8", errors="replace")
    if "if (!dev || !dma_handle || size == 0)" not in cma_c:
        fail("R11_AUDIO_DMA_DEV_GUARD", "fk_audio_buffer_alloc must guard dev/dma_handle/size")
    tc_c = (repo / "xring-modules/drivers/audio/common/fk-audio-tool-core.c").read_text(encoding="utf-8", errors="replace")
    if "len > 0xffffU" not in tc_c:
        fail("R11_AUDIO_CAL_U16", "fk-audio-tool-core.c missing U16_MAX truncation guard in fk_audio_tool_cal_store()")
    if "if (!dma_dev)" not in tc_c:
        fail("R11_AUDIO_DMA_DEV_GUARD", "fk_audio_tool_cal_store must guard unprobed audio_tool_misc.parent")
    cs47_c = (repo / "xring-modules/drivers/audio/asoc/codec/xring_codec/madera/soc-codecs/cs47l92.c").read_text(encoding="utf-8", errors="replace")
    for tok in ("cs47l92_clock_bclk_set_get", "cs47l92_clock_bclk_set_put", 'SOC_SINGLE_EXT("Codec Clock Bclk Set",'):
        if tok not in cs47_c:
            fail("R11_CS47L92_BCLK", f"cs47l92.c missing {tok}")
    cs45_dsp = (repo / "xring-modules/drivers/audio/asoc/codec/xring_pa/cs35l45/wm_adsp.c").read_text(encoding="utf-8", errors="replace")
    if re.search(r"EXPORT_SYMBOL_GPL\(wm_adsp_cal_controls\)", cs45_dsp):
        fail("R11_CS35L45_PREFIX", "unprefixed wm_adsp_cal_controls export in cs35l45/wm_adsp.c")
    aud_kb = (repo / "xring-modules/drivers/audio/Kbuild").read_text(encoding="utf-8", errors="replace")
    if re.search(r"^\s*AUDIO_OBJS\s*\+=\s*common/fk-audio-log\.o\b", aud_kb, re.M):
        fail("R11_AUDIO_NO_LOG_INLINE", "audio/Kbuild must not inline common/fk-audio-log.o (collides with xring_audio_hw_soc.ko)")
    audif_c = (repo / "xring-modules/drivers/audio/common/fk-audif-dev.c").read_text(encoding="utf-8", errors="replace")
    audif_init_body = _extract_fn_body(audif_c, "xr_audif_init") or ""
    if "-EBUSY" not in audif_init_body:
        fail("R11_AUDIF_EBUSY_GUARD", "fk-audif-dev.c xr_audif_init must normalize -EBUSY when stock hw_soc owns xr-audif")
    audif_exit_body = _extract_fn_body(audif_c, "xr_audif_exit") or ""
    if "if (g_xr_audif_drv_registered)" not in audif_exit_body:
        fail("R11_AUDIF_REG_GUARD", "fk-audif-dev.c xr_audif_exit must guard platform_driver_unregister with if (g_xr_audif_drv_registered)")

    # R12: Optional binary ELF & symvers checks (production k5_kos/)
    if local_symvers and local_symvers.is_file():
        lmap: dict[str, tuple[str, str]] = {}
        for ln in local_symvers.read_text(encoding="utf-8", errors="replace").splitlines():
            parts = ln.split()
            if len(parts) >= 3:
                lmap[parts[1]] = (parts[0].lower(), parts[2])
        for sym in REQUIRED_AUDIO_ASOC_EXPORTS + ["xring_memmap_set_device", "get_dma_buf_by_iova",
                                                  "codec_reg_debugs_read", "codec_reg_debugs_write"]:
            if sym not in lmap:
                fail("R12_EXPORT_MISSING", f"required K-5 export missing from symvers: {sym}")
        c43_cnt = sum(1 for k in lmap if k.startswith("cs35l43_wm_adsp"))
        if c43_cnt < 20:
            fail("R12_CS35L43_PREFIX", f"expected >=20 cs35l43_wm_adsp* exports, got {c43_cnt}")
        if "wm_adsp_cal_controls" in lmap:
            fail("R12_CS35L45_PREFIX", "unprefixed wm_adsp_cal_controls present in symvers")
        hwsoc_collide = [s for s in FORBIDDEN_AUDIO_ASOC_HWSOC_EXPORTS if s in lmap]
        if hwsoc_collide:
            fail("R12_AUDIO_HWSOC_COLLISION", f"xring_audio_asoc collides with xring_audio_hw_soc exports: {hwsoc_collide}")
        if our_symvers and our_symvers.is_file():
            vmlinux_syms = {
                ln.split()[1] for ln in our_symvers.read_text(encoding="utf-8", errors="replace").splitlines()
                if len(ln.split()) >= 2
            }
            collisions = sorted(set(lmap) & vmlinux_syms)
            if collisions:
                fail("R12_VMLINUX_COLLISION", f"exports collide with vmlinux: {collisions[:8]}")

    if ko_dir and ko_dir.is_dir():
        expected_kos = [
            "xring_vpu_memmap.ko", "xring_vdec.ko", "xring_venc.ko",
            "xring_audio_hw_third.ko", "xring_audio_asoc.ko",
        ]
        strings_bin = str((llvm_bin / "llvm-strings") if llvm_bin and (llvm_bin / "llvm-strings").is_file() else "strings")
        for kname in expected_kos:
            kp = ko_dir / kname
            if not kp.is_file():
                fail("R12_MISSING_KO", f"missing production module: {kname}")
                continue
            out = subprocess.check_output([strings_bin, str(kp)], text=True, errors="replace")
            if "/home/" in out:
                fail("R12_HOST_PATH_LEAK", f"host /home/ path string leaked into {kname}")
        third_ko = ko_dir / "xring_audio_hw_third.ko"
        nm_bin = str((llvm_bin / "llvm-nm") if llvm_bin and (llvm_bin / "llvm-nm").is_file() else "nm")
        if third_ko.is_file():
            syms = subprocess.check_output([nm_bin, "-g", "--defined-only", str(third_ko)], text=True)
            names = [ln.split()[-1] for ln in syms.splitlines() if ln.strip()]
            if "debugfs_data" in names:
                fail("R12_DUP_GLOBAL", "global debugfs_data leaked in xring_audio_hw_third.ko")
        asoc_ko = ko_dir / "xring_audio_asoc.ko"
        if asoc_ko.is_file():
            all_syms = subprocess.check_output([nm_bin, str(asoc_ko)], text=True)
            exported_crcs = {
                ln.split()[-1][6:]
                for ln in all_syms.splitlines()
                if len(ln.split()) >= 2 and ln.split()[-1].startswith("__crc_")
            }
            elf_collide = [s for s in FORBIDDEN_AUDIO_ASOC_HWSOC_EXPORTS if s in exported_crcs]
            if elf_collide:
                fail("R12_AUDIO_HWSOC_COLLISION", f"xring_audio_asoc.ko ELF exports collide with hw_soc: {elf_collide}")
            undef_syms = {
                ln.split()[1]
                for ln in all_syms.splitlines()
                if len(ln.split()) >= 2 and ln.split()[0] == "U"
            }
            missing_hwsoc_imp = [s for s in REQUIRED_AUDIO_ASOC_HWSOC_IMPORTS if s not in undef_syms]
            if missing_hwsoc_imp:
                fail("R12_AUDIO_HWSOC_IMPORT", f"xring_audio_asoc.ko missing external hw_soc imports: {missing_hwsoc_imp}")

    return failures


def run_self_test(repo: Path, tmp_dir: Path) -> int:
    if str(tmp_dir).startswith(("/tmp/", "/dev/shm/")):
        raise SystemExit(f"Refusing RAM disk for --tmp-dir: {tmp_dir}")
    st_root = tmp_dir / "k5_contract_selftest"
    if st_root.exists():
        shutil.rmtree(st_root)
    st_root.mkdir(parents=True)

    # Copy minimal subset of files scanned by run_checks
    needed = set(K5_REQUIRED_NEW_FILES + K5_KBUILDS + [
        "platform/O1/vpu/vdec/hantrovcmd.h",
        "platform/O1/vpu/venc/vcx_driver.h",
        "xring-modules/drivers/video/xring_vpu_memmap/memmap.c",
        "xring-modules/drivers/video/vdec/vdec_power_manager.c",
        "xring-modules/drivers/video/vdec/hantro_vcmd.c",
        "xring-modules/drivers/video/vdec/hantro_abnormal_irq.c",
        "xring-modules/drivers/video/vdec/hantro_dec.c",
        "xring-modules/drivers/video/vdec/vdec_mdr.c",
        "xring-modules/drivers/video/vdec/vdec_clk_manager.c",
        "xring-modules/drivers/video/venc/venc_clk.c",
        "xring-modules/drivers/video/venc/vcx_vcmd_driver.c",
    ])
    for rel, _, _ in K5_LIFO_PAIRS:
        needed.add(rel)
    for rel, _ in K5_ZERO_INIT_CHECKS:
        needed.add(rel)
    for cf in (repo / "xring-modules/drivers/audio").rglob("*.c"):
        needed.add(str(cf.relative_to(repo)))

    for rel in sorted(needed):
        src = repo / rel
        dst = st_root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)

    base_fail = run_checks(st_root)
    if base_fail:
        print(f"SELFTEST_BASELINE_FAIL: {base_fail}", file=sys.stderr)
        return 1

    def test_mut(name: str, rel: str, old: str, new: str, expect_rule: str) -> bool:
        p = st_root / rel
        orig = p.read_text(encoding="utf-8", errors="replace")
        assert old in orig, f"mutation {name}: pattern missing in {rel}"
        p.write_text(orig.replace(old, new, 1), encoding="utf-8")
        try:
            fs = run_checks(st_root)
            hit = any(f["rule"] == expect_rule for f in fs)
            if not hit:
                print(f"[SELFTEST FAIL] {name}: expected {expect_rule}, got {fs}", file=sys.stderr)
            return hit
        finally:
            p.write_text(orig, encoding="utf-8")

    mutations = [
        ("middot", "include/xring_k5_logic.h", "Independent", "Clean\u00b7Room", "R1_NO_MIDDOT"),
        ("kbuild_parent", "xring-modules/drivers/video/vdec/Kbuild", "$(XRING_TOP)/include", "$(KERNEL_SRC)/../include", "R2_KBUILD_PARENT_REF"),
        ("kbuild_ptr", "xring-modules/drivers/video/vdec/Kbuild", "-Wno-unused", "-Wno-incompatible-pointer-types -Wno-unused", "R2_KBUILD_INCOMPAT_PTR"),
        ("vpu_smmu_5arg", "xring-modules/drivers/video/venc/Kbuild", "-DCONFIG_XRING_SMMU_DOMAIN_SHARE=1", "-DCONFIG_DUMMY=1", "R2_VPU_SMMU_5ARG"),
        ("vdec_ioctl46", "platform/O1/vpu/vdec/hantrovcmd.h", "HANTRO_VCMD_IOCH_RELEASE_OWNERS", "HANTRO_VCMD_REMOVED", "R3_VDEC_IOCTLS"),
        ("venc_ioctl54", "platform/O1/vpu/venc/vcx_driver.h", "HANTRO_IOCH_WRITE_CORE_REGS", "HANTRO_REMOVED", "R3_VENC_IOCTL54"),
        ("memmap_sym", "xring-modules/drivers/video/xring_vpu_memmap/memmap.c", "EXPORT_SYMBOL_GPL(xring_memmap_set_device)", "EXPORT_SYMBOL_GPL(memmap_set_device)", "R3_MEMMAP_EXPORT"),
        ("smmu_order", "xring-modules/drivers/video/vdec/vdec_power_manager.c", "xring_smmu_sid_set(", "/* moved */ xring_smmu_tbu_ctrl(pm->dev, pm->tbu_name, XRING_SMMU_TBU_POWER_ON); xring_smmu_sid_set(", "R3_VDEC_SMMU_ORDER"),
        ("vdec_bid_irq", "xring-modules/drivers/video/vdec/hantro_abnormal_irq.c", "vcmd_mark_dev_bus_err(dev)", "/* dropped */", "R4_VDEC_BID_HOOK"),
        ("bare_spinlock", "xring-modules/drivers/video/vdec/vdec_clk_manager.c", "spin_lock_irqsave(&cm->owner_lock, flags)", "spin_lock(&cm->owner_lock)", "R5_BARE_SPINLOCK"),
        ("atomic_sleep", "xring-modules/drivers/video/vdec/hantro_vcmd.c", "dma_wmb();", "msleep(1); dma_wmb();", "R5_ATOMIC_SLEEP"),
        ("tp_sync", "xring-modules/drivers/audio/fk_audio.c", "audio_platform_exit();", "unregister_trace_dummy(NULL, NULL); audio_platform_exit();", "R6_TRACEPOINT_SYNC"),
        ("lifo_order", "xring-modules/drivers/audio/fk_audio.c", "audio_platform_exit();\n\tfk_acore_exit();", "fk_acore_exit();\n\taudio_platform_exit();", "R7_LIFO"),
        ("ipc_deadlock", "xring-modules/drivers/audio/common/fk-audio-ipc.c", "complete_all(&k_dsp2ap_signal);\n\t\tkthread_stop(dsp2ap_msg_thrd);", "kthread_stop(dsp2ap_msg_thrd);\n\t\tcomplete_all(&k_dsp2ap_signal);", "R8_IPC_DEADLOCK"),
        ("zero_init", "xring-modules/drivers/audio/common/xr-audio-calibration.c", "struct xring_k5_aud_cal_ctx ctx = { 0 };", "struct xring_k5_aud_cal_ctx ctx;", "R9_ZERO_INIT"),
        ("leftover_fk_dt", "xring-modules/drivers/audio/asoc/fk-pcm.c", "xring,xr-pcm-dsp", "xring,fk-pcm-dsp", "R10_LEFTOVER_FK_DT"),
        ("audio_cal_toctou", "xring-modules/drivers/audio/common/xr-audio-calibration.c", "fk_audio_tool_set_cal_k(", "fk_audio_tool_set_cal(", "R11_AUDIO_CAL_TOCTOU"),
        ("audio_cal_u16", "xring-modules/drivers/audio/common/fk-audio-tool-core.c", "len > 0xffffU", "len > 0xffffffffU", "R11_AUDIO_CAL_U16"),
        ("cs47_bclk", "xring-modules/drivers/audio/asoc/codec/xring_codec/madera/soc-codecs/cs47l92.c", 'SOC_SINGLE_EXT("Codec Clock Bclk Set",', 'SOC_SINGLE_EXT("Removed",', "R11_CS47L92_BCLK"),
        ("cs45_prefix", "xring-modules/drivers/audio/asoc/codec/xring_pa/cs35l45/wm_adsp.c", "EXPORT_SYMBOL_GPL(cs35l45_wm_adsp_cal_controls)", "EXPORT_SYMBOL_GPL(wm_adsp_cal_controls)", "R11_CS35L45_PREFIX"),
        ("vdec_pwr_str", "xring-modules/drivers/video/vdec/vdec_power_manager.c", 'of_property_count_strings(vdec_node, "power-levels-array")', 'of_property_count_u32_elems(vdec_node, "power-levels-array")', "R3_VPU_PWR_LVL_STR"),
        ("venc_pwr_str", "xring-modules/drivers/video/venc/venc_clk.c", 'of_property_count_strings(node, "power-levels-array")', 'of_property_count_u32_elems(node, "power-levels-array")', "R3_VPU_PWR_LVL_STR"),
        ("vdec_of_alias", "xring-modules/drivers/video/vdec/hantro_dec.c", "MODULE_DEVICE_TABLE(of, vdec_of_match);", "/* dropped */", "R3_VDEC_OF_ALIAS"),
        ("vdec_bid_pwr", "xring-modules/drivers/video/vdec/hantro_vcmd.c", "power_count[POWER_VDEC_CORE]", "dummy_count[0]", "R4_VDEC_BID_PWR_GUARD"),
        ("ipc_stop_flag", "xring-modules/drivers/audio/common/fk-audio-ipc.c", "atomic_set(&g_ipc_thrd_stop, 1);", "/* dropped */", "R8_IPC_DEADLOCK"),
        ("aud_mem_id11", "xring-modules/drivers/audio/common/xr-audio-calibration.c", "xring_k5_aud_mem_id_to_static(", "dummy_map(", "R11_AUDIO_MEM_ID_MAP"),
        ("aud_dma_dev", "xring-modules/drivers/audio/common/fk-audio-tool-core.c", "if (!dma_dev)", "if (0)", "R11_AUDIO_DMA_DEV_GUARD"),
        ("aud_log_inline", "xring-modules/drivers/audio/Kbuild", "AUDIO_OBJS += common/fk-audio-memlayout.o", "AUDIO_OBJS += common/fk-audio-log.o\nAUDIO_OBJS += common/fk-audio-memlayout.o", "R11_AUDIO_NO_LOG_INLINE"),
        ("audif_ebusy_guard", "xring-modules/drivers/audio/common/fk-audif-dev.c", "ret == -EBUSY || ret == -EEXIST", "ret == -ENOENT", "R11_AUDIF_EBUSY_GUARD"),
        ("audif_reg_guard", "xring-modules/drivers/audio/common/fk-audif-dev.c", "if (g_xr_audif_drv_registered)", "if (1)", "R11_AUDIF_REG_GUARD"),
    ]
    passed = 0
    for mut in mutations:
        if test_mut(*mut):
            passed += 1
    shutil.rmtree(st_root)
    ok = passed == len(mutations)
    print(f"K5_CONTRACTS_SELFTEST {'PASS' if ok else 'FAIL'} caught={passed}/{len(mutations)}")
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description="K-5 static + ELF contract gate.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--tmp-dir", default="")
    ap.add_argument("--ko-dir", default="")
    ap.add_argument("--local-symvers", default="")
    ap.add_argument("--our-symvers", default="")
    ap.add_argument("--llvm-bin", default="")
    ap.add_argument("--json", default="")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()

    repo = Path(args.repo_root).expanduser().resolve()
    if args.self_test:
        td = Path(args.tmp_dir).expanduser().resolve() if args.tmp_dir else (repo / ".build_tmp/k5/contract_tmp")
        return run_self_test(repo, td)

    failures = run_checks(
        repo,
        ko_dir=Path(args.ko_dir).resolve() if args.ko_dir else None,
        local_symvers=Path(args.local_symvers).resolve() if args.local_symvers else None,
        our_symvers=Path(args.our_symvers).resolve() if args.our_symvers else None,
        llvm_bin=Path(args.llvm_bin).resolve() if args.llvm_bin else None,
    )
    report = {"passed": len(failures) == 0, "failure_count": len(failures), "failures": failures}
    if args.json:
        jp = Path(args.json).expanduser().resolve()
        jp.parent.mkdir(parents=True, exist_ok=True)
        jp.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if failures:
        for f in failures:
            print(f"[FAIL] {f['rule']}: {f['detail']}", file=sys.stderr)
        print(f"K5_CONTRACTS_GATE FAIL failures={len(failures)}")
        return 1
    print("K5_CONTRACTS_GATE PASS rules=12 failures=0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
