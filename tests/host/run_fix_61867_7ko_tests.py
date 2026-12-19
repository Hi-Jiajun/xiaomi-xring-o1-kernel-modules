#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Unified 3-mode host real-source test & strict negative-mutation runner for:
  FIX-61867-7KO-VPU-HPC-FBE-ISP-PMCOMM-TCPC-20261216

Extracts verbatim C functions from the working tree (or an unpatched git ref
for strict negative mutation), compiles and executes all 5 suites under:
  1. clang_normal          (-O2 -pthread)
  2. clang_asan_ubsan_lsan (-O1 -g -fsanitize=address,undefined,leak -fno-sanitize-recover=all -pthread)
  3. clang_tsan            (-O1 -g -fsanitize=thread -fno-sanitize-recover=all -pthread)

Negative mutation asserts:
  - exact exit code 42 (TEST_FAIL_EXIT_CODE)
  - exact <SUITE>_FAILED failures=<N> summary
  - every expected [FAIL] <TAG> assertion hit (never treating arbitrary non-zero as PASS)
  - explicit PASS vs SKIP accounting
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple


EXPECTED_MUTATION_RC = 42


def load_source(repo_root: Path, rel_path: str, git_ref: Optional[str]) -> str:
    if git_ref is None:
        return (repo_root / rel_path).read_text(encoding="utf-8", errors="replace")
    proc = subprocess.run(
        ["git", "-C", str(repo_root), "show", f"{git_ref}:{rel_path}"],
        capture_output=True,
        text=True,
        check=True,
    )
    return proc.stdout


def extract_function(src: str, func_name: str, required: bool = True) -> Optional[str]:
    """Extract a complete C function definition by brace matching from real driver source."""
    # Match function header ending with '{' (avoiding forward declarations ending with ';')
    pattern = re.compile(
        rf"^[ \t]*(?:static[ \t]+|inline[ \t]+|__maybe_unused[ \t]+)*"
        rf"(?:[A-Za-z_][A-Za-z0-9_*\s]*?[ \t*])?{re.escape(func_name)}[ \t]*\(",
        re.MULTILINE,
    )
    for m in pattern.finditer(src):
        pos = m.start()
        # Find matching ')' of parameter list
        i = src.find("(", m.end() - 1)
        if i < 0:
            continue
        paren = 0
        in_str = False
        in_chr = False
        in_line_cmt = False
        in_blk_cmt = False
        while i < len(src):
            ch = src[i]
            nxt = src[i + 1] if i + 1 < len(src) else ""
            if in_line_cmt:
                if ch == "\n":
                    in_line_cmt = False
            elif in_blk_cmt:
                if ch == "*" and nxt == "/":
                    in_blk_cmt = False
                    i += 1
            elif in_str:
                if ch == "\\":
                    i += 1
                elif ch == '"':
                    in_str = False
            elif in_chr:
                if ch == "\\":
                    i += 1
                elif ch == "'":
                    in_chr = False
            else:
                if ch == "/" and nxt == "/":
                    in_line_cmt = True
                    i += 1
                elif ch == "/" and nxt == "*":
                    in_blk_cmt = True
                    i += 1
                elif ch == '"':
                    in_str = True
                elif ch == "'":
                    in_chr = True
                elif ch == "(":
                    paren += 1
                elif ch == ")":
                    paren -= 1
                    if paren == 0:
                        i += 1
                        break
            i += 1
        # Skip whitespace/comments after ')'
        j = i
        while j < len(src):
            if src[j] in " \t\r\n":
                j += 1
            elif src[j : j + 2] == "/*":
                end_c = src.find("*/", j + 2)
                if end_c < 0:
                    break
                j = end_c + 2
            elif src[j : j + 2] == "//":
                end_c = src.find("\n", j + 2)
                j = len(src) if end_c < 0 else end_c + 1
            else:
                break
        if j >= len(src) or src[j] != "{":
            continue
        # Match balanced '{' ... '}'
        brace = 0
        k = j
        in_str = in_chr = in_line_cmt = in_blk_cmt = False
        while k < len(src):
            ch = src[k]
            nxt = src[k + 1] if k + 1 < len(src) else ""
            if in_line_cmt:
                if ch == "\n":
                    in_line_cmt = False
            elif in_blk_cmt:
                if ch == "*" and nxt == "/":
                    in_blk_cmt = False
                    k += 1
            elif in_str:
                if ch == "\\":
                    k += 1
                elif ch == '"':
                    in_str = False
            elif in_chr:
                if ch == "\\":
                    k += 1
                elif ch == "'":
                    in_chr = False
            else:
                if ch == "/" and nxt == "/":
                    in_line_cmt = True
                    k += 1
                elif ch == "/" and nxt == "*":
                    in_blk_cmt = True
                    k += 1
                elif ch == '"':
                    in_str = True
                elif ch == "'":
                    in_chr = True
                elif ch == "{":
                    brace += 1
                elif ch == "}":
                    brace -= 1
                    if brace == 0:
                        return src[pos : k + 1]
            k += 1
    if required:
        raise RuntimeError(f"Failed to extract function '{func_name}'")
    return None


def strip_export_macros(code: str) -> str:
    return re.sub(r"^\s*EXPORT_SYMBOL(?:_GPL)?\([^)]*\);\s*$", "", code, flags=re.MULTILINE)


def generate_b1_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    vdec_hantro = load_source(repo_root, "xring-modules/drivers/video/vdec/hantro_dec.c", git_ref)
    vdec_pb = load_source(repo_root, "xring-modules/drivers/video/vdec/vdec_power_base.c", git_ref)
    vdec_pm = load_source(repo_root, "xring-modules/drivers/video/vdec/vdec_power_manager.c", git_ref)
    venc_vcmd = load_source(repo_root, "xring-modules/drivers/video/venc/vcx_vcmd_driver.c", git_ref)
    venc_pm = load_source(repo_root, "xring-modules/drivers/video/venc/venc_power_manager.c", git_ref)

    parts: List[str] = ["/* Auto-extracted verbatim from B1 VDEC/VENC driver sources */"]

    # VDEC real subsys SMMU hw init/deinit (and optional R1 core TBU helpers for R1 negative mutation)
    parts.append(extract_function(vdec_pm, "vdec_subsys_hw_init"))
    parts.append(extract_function(vdec_pm, "vdec_subsys_hw_deinit"))
    for opt_vdec_tbu in ("vdec_smmu_tbu_power_on", "vdec_smmu_tbu_power_off"):
        fn_tbu = extract_function(vdec_pm, opt_vdec_tbu, required=False)
        if fn_tbu:
            parts.append(fn_tbu)

    # VDEC QoS + core hw config + power base
    parts.append(extract_function(vdec_hantro, "vdec_qos_cfg"))
    parts.append(extract_function(vdec_hantro, "vdec_core_hw_config"))
    fn_deinit = extract_function(vdec_hantro, "vdec_core_hw_deinit", required=False)
    if fn_deinit:
        parts.append(fn_deinit)
    parts.append(extract_function(vdec_pb, "_domain_needs_to_power_on"))
    parts.append(extract_function(vdec_pb, "power_off_state_check"))
    parts.append(extract_function(vdec_pb, "vdec_power_on"))
    parts.append(extract_function(vdec_pb, "vdec_power_off"))
    parts.append(extract_function(vdec_pb, "vdec_force_power_on"))
    parts.append(extract_function(vdec_pb, "vdec_force_power_off"))

    # VENC QoS + power manager + deferred open/release + DTS parse
    parts.append(extract_function(venc_vcmd, "venc_qos_cfg"))
    parts.append(extract_function(venc_pm, "hantroenc_get_vcmdmgr"))
    parts.append(extract_function(venc_pm, "venc_power_on"))
    parts.append(extract_function(venc_pm, "venc_probe_power_on"))
    parts.append(extract_function(venc_pm, "hantroenc_power_on"))

    fn_put_flags = extract_function(venc_vcmd, "hantrovcmd_power_put_flags", required=False)
    if fn_put_flags:
        parts.append(fn_put_flags)
    fn_ctx_get = extract_function(venc_vcmd, "hantrovcmd_ctx_power_get", required=False)
    if fn_ctx_get:
        parts.append("#define HAS_HANTROVCMD_CTX_POWER_GET 1")
        parts.append(fn_ctx_get)
    parts.append(extract_function(venc_vcmd, "hantrovcmd_open"))
    parts.append(extract_function(venc_vcmd, "hantrovcmd_release"))
    parts.append(extract_function(venc_vcmd, "venc_parse_dts"))

    # Extract verbatim case HANTRO_IOCH_SET_CMDBUF_POOL_BASE { ... } from hantrovcmd_ioctl
    ioctl_fn = extract_function(venc_vcmd, "hantrovcmd_ioctl")
    case_m = re.search(r"case\s+HANTRO_IOCH_SET_CMDBUF_POOL_BASE\s*:\s*\{", ioctl_fn)
    if case_m:
        start_idx = case_m.start()
        brace_idx = case_m.end() - 1
        depth = 0
        k = brace_idx
        while k < len(ioctl_fn):
            if ioctl_fn[k] == "{":
                depth += 1
            elif ioctl_fn[k] == "}":
                depth -= 1
                if depth == 0:
                    break
            k += 1
        case_body = ioctl_fn[start_idx : k + 1]
        parts.append(
            "static long b1_dispatch_set_cmdbuf_pool_base(unsigned int cmd, unsigned long arg)\n"
            "{\n"
            "\tswitch (cmd) {\n"
            f"\t{case_body}\n"
            "\tdefault:\n"
            "\t\treturn -ENOTTY;\n"
            "\t}\n"
            "\treturn 0;\n"
            "}\n"
        )
    else:
        parts.append(
            "static long b1_dispatch_set_cmdbuf_pool_base(unsigned int cmd, unsigned long arg)\n"
            "{\n"
            "\t(void)cmd; (void)arg;\n"
            "\treturn -ENOTTY;\n"
            "}\n"
        )

    return "\n\n".join(parts) + "\n"


def generate_b2_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    hpc_boot = load_source(repo_root, "xring-modules/drivers/hpc/hrp/hpc_boot.c", git_ref)
    parts: List[str] = ["/* Auto-extracted verbatim from B2 xring-hpc hpc_boot.c */"]

    m_arb = re.search(
        r"struct\s+hpc_npu_arb_state\s*\{.*?\};\s*static\s+struct\s+hpc_npu_arb_state\s+g_npu_arb;",
        hpc_boot,
        flags=re.DOTALL,
    )
    if m_arb:
        parts.append(m_arb.group(0))

    for opt_fn in [
        "hpc_npu_hwlock_acquire",
        "hpc_npu_hwlock_release",
        "set_npu_usage_status",
        "get_npu_status_before_powerup",
        "get_npu_status_before_powerdown",
        "hpc_of_unparse_npu_arb",
        "hpc_of_parse_npu_arb",
    ]:
        fn = extract_function(hpc_boot, opt_fn, required=False)
        if fn:
            if opt_fn == "hpc_of_parse_npu_arb":
                parts.append("#define HAS_HPC_OF_PARSE_NPU_ARB 1")
            parts.append(fn)

    parts.append(extract_function(hpc_boot, "hdev_boot"))
    parts.append(extract_function(hpc_boot, "hdev_shutdown"))
    parts.append(extract_function(hpc_boot, "hdev_resource_release"))
    return "\n\n".join(parts) + "\n"


def generate_b3_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    fbe_ca = load_source(repo_root, "xring-modules/drivers/fbe/fbe_ca.c", git_ref)
    mp_c = load_source(repo_root, "xring-modules/drivers/fbe/model_protection.c", git_ref)
    isp_ca = load_source(repo_root, "xring-modules/drivers/camera/cam_tee/xrisp_tee_ca.c", git_ref)

    parts: List[str] = ["/* Auto-extracted verbatim from B3 fbe_ca.c, model_protection.c, xrisp_tee_ca.c */"]

    # FBE: rename alloc_shared_mem -> fbe_alloc_shared_mem, free_shared_mem -> fbe_free_shared_mem
    fbe_alloc = extract_function(fbe_ca, "alloc_shared_mem")
    fbe_free = extract_function(fbe_ca, "free_shared_mem")
    fbe_alloc_rn = re.sub(r"\balloc_shared_mem\b", "fbe_alloc_shared_mem", fbe_alloc)
    fbe_free_rn = re.sub(r"\bfree_shared_mem\b", "fbe_free_shared_mem", fbe_free)
    parts.append(fbe_alloc_rn)
    parts.append(fbe_free_rn)
    if re.search(r"fbe_free_shared_mem\s*\([^,]+,[^,]+,[^,]+\)", fbe_free_rn):
        parts.append(
            "static void fbe_free_shared_mem_wrap(u8 *buf, u32 size, struct tee_shm *shm)\n"
            "{ fbe_free_shared_mem(buf, size, shm); }\n"
        )
    else:
        parts.append(
            "static void fbe_free_shared_mem_wrap(u8 *buf, u32 size, struct tee_shm *shm)\n"
            "{ (void)size; fbe_free_shared_mem(buf, shm); }\n"
        )

    # Model protection: rename alloc_shared_mem -> mp_alloc_shared_mem, free_shared_mem -> mp_free_shared_mem
    mp_alloc = extract_function(mp_c, "alloc_shared_mem")
    mp_free = extract_function(mp_c, "free_shared_mem")
    mp_alloc_rn = re.sub(r"\balloc_shared_mem\b", "mp_alloc_shared_mem", mp_alloc)
    mp_free_rn = re.sub(r"\bfree_shared_mem\b", "mp_free_shared_mem", mp_free)
    parts.append(mp_alloc_rn)
    parts.append(mp_free_rn)
    if re.search(r"mp_free_shared_mem\s*\([^,]+,[^,]+,[^,]+\)", mp_free_rn):
        parts.append(
            "static void mp_free_shared_mem_wrap(u8 *buf, u32 size, struct tee_shm *shm)\n"
            "{ mp_free_shared_mem(buf, size, shm); }\n"
        )
    else:
        parts.append(
            "static void mp_free_shared_mem_wrap(u8 *buf, u32 size, struct tee_shm *shm)\n"
            "{ (void)size; mp_free_shared_mem(buf, shm); }\n"
        )

    # XR_ISP TEE CA (OS4 parity uses get_zeroed_page_retry + xrisp_ca_shm_reserve;
    # B3 intermediate uses alloc_pages_align_zeroed/free_pages_align; unpatched uses kzalloc_page_align)
    for opt_fn in [
        "get_zeroed_page_retry",
        "xrisp_ca_shm_reserve",
        "xrisp_ca_shm_free",
        "xrisp_ca_page_order",
        "alloc_pages_align_zeroed",
        "free_pages_align",
        "kzalloc_page_align",
    ]:
        fn = extract_function(isp_ca, opt_fn, required=False)
        if fn:
            if opt_fn == "xrisp_ca_shm_reserve":
                parts.append("#define HAS_XRISP_CA_SHM_RESERVE 1")
            parts.append(fn)
    parts.append(extract_function(isp_ca, "xrisp_sec_fw_load"))
    parts.append(extract_function(isp_ca, "xrisp_nsbuf_ssmmu_map_core"))
    fn_sgt = extract_function(isp_ca, "xrisp_sgt_to_sgt_pa", required=False)
    if fn_sgt:
        parts.append(fn_sgt)
    parts.append(extract_function(isp_ca, "xrisp_ns_cmabuf_ssmmu_map_core"))
    parts.append(extract_function(isp_ca, "xrisp_ns_dmabuf_ssmmu_map_core"))

    return "\n\n".join(parts) + "\n"


def generate_b4_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    pm_comm = load_source(repo_root, "xring-modules/drivers/pm_comm/pm_comm.c", git_ref)
    parts: List[str] = ["/* Auto-extracted verbatim from B4 pm_comm.c */"]

    # Include #define PM_COMM_LPIS_* if present
    for m in re.finditer(r"^#define\s+PM_COMM_LPIS_\w+.*$", pm_comm, flags=re.MULTILINE):
        parts.append(m.group(0))

    fn_res_off = extract_function(pm_comm, "pm_comm_resolve_sign_offset", required=False)
    if fn_res_off:
        parts.append(fn_res_off)
    parts.append(strip_export_macros(extract_function(pm_comm, "sys_state_votemng_xctrl_shmem")))
    parts.append(strip_export_macros(extract_function(pm_comm, "sys_state_votemng_lpctrl_shmem")))
    parts.append(extract_function(pm_comm, "pm_comm_probe"))
    parts.append(extract_function(pm_comm, "pm_comm_remove"))
    return "\n\n".join(parts) + "\n"


def generate_a1_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    tcpc = load_source(
        repo_root,
        "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpc_sc660x.c",
        git_ref,
    )
    usb = load_source(repo_root, "xring-modules/drivers/usb/xr-usb-core.c", git_ref)
    parts: List[str] = ["/* Auto-extracted verbatim from A1 tcpc_sc660x.c + xr-usb-core.c */"]

    # Extract enum sc660x_shutdown_phase and lock/atomic globals
    m_enum = re.search(
        r"enum\s+sc660x_shutdown_phase\s*\{.*?\};",
        tcpc,
        flags=re.DOTALL,
    )
    if not m_enum:
        raise RuntimeError("Missing enum sc660x_shutdown_phase in tcpc_sc660x.c")
    parts.append(m_enum.group(0))

    for pat in [
        r"^static\s+DEFINE_MUTEX\(sc660x_shutdown_lock\);$",
        r"^static\s+DECLARE_RWSEM\(sc660x_write_rwsem\);$",
        r"^static\s+atomic_t\s+sc660x_shutdown_state\s*=.*;$",
        r"^static\s+atomic_long_t\s+sc660x_shutdown_owner\s*=.*;$",
        r"^static\s+atomic_long_t\s+sc660x_shutdown_event_task\s*=.*;$",
        r"^static\s+atomic_long_t\s+sc660x_shutdown_timer_task\s*=.*;$",
    ]:
        gm = re.search(pat, tcpc, flags=re.MULTILINE)
        if gm:
            # DEFINE_MUTEX / DECLARE_RWSEM macros already expand to 'static ...'
            line = re.sub(r"^static\s+(DEFINE_MUTEX|DECLARE_RWSEM)", r"\1", gm.group(0))
            parts.append(line)

    if "sc660x_shutdown_event_task" in tcpc and "sc660x_shutdown_timer_task" in tcpc:
        parts.append("#define HAS_SC660X_EVENT_TIMER_SNAPSHOTS 1")

    fn_allow = extract_function(tcpc, "sc660x_is_shutdown_allowed_task", required=False)
    if fn_allow:
        parts.append(fn_allow)
    parts.append(extract_function(tcpc, "sc660x_write_blocked"))
    parts.append(extract_function(tcpc, "sc660x_write_device"))
    parts.append(extract_function(tcpc, "sc660x_shutdown"))

    # xring_usb functions
    depop = extract_function(usb, "xr_usb_depopulate_dwc3")
    shdn = extract_function(usb, "xr_usb_shutdown")
    teardown = extract_function(usb, "xr_usb_teardown")
    if "if (!xr_usb || !xr_usb->dwc3)" in depop and "if (!xr_usb)" in shdn and "if (!xr_usb)" in teardown:
        parts.append("#define HAS_XR_USB_NULL_GUARDS 1")

    parts.append("static void xr_usb_enter_lpmode(struct xring_usb *xr_usb);")
    parts.append(depop)
    parts.append(extract_function(usb, "xr_usb_hardware_exit"))
    parts.append(extract_function(usb, "xr_usb_enter_lpmode"))
    parts.append(teardown)
    parts.append(shdn)
    return "\n\n".join(parts) + "\n"


def generate_smmu_venc_probe_inc(repo_root: Path, git_ref: Optional[str]) -> str:
    smmu = load_source(repo_root, "xring-modules/drivers/smmu/xring_iommu_dma.c", git_ref)
    venc_pm = load_source(repo_root, "xring-modules/drivers/video/venc/venc_power_manager.c", git_ref)
    parts: List[str] = ["/* Auto-extracted verbatim from Commit 0006 xring_iommu_dma.c + venc_power_manager.c */"]

    parts.append(extract_function(smmu, "xring_iommu_setup_dma_ops"))
    parts.append(extract_function(venc_pm, "hantroenc_get_vcmdmgr"))
    parts.append(extract_function(venc_pm, "power_off_state_check"))
    parts.append(extract_function(venc_pm, "venc_power_off"))
    parts.append(extract_function(venc_pm, "venc_force_power_off"))
    parts.append(extract_function(venc_pm, "hantroenc_power_off"))
    return "\n\n".join(parts) + "\n"


SUITES = [
    {
        "id": "b1_vpu",
        "c_file": "tests/host/test_fix_b1_vpu.c",
        "inc_name": "b1_vpu_extracted.inc",
        "gen": generate_b1_inc,
        "pass_sentinel": "B1_VPU_SUITE_PASS fd_delta=0",
        "fail_prefix": "B1_VPU_SUITE_FAILED failures=",
        "expected_mutation_tags": [
            "B1_VDEC_QOS_READBACK_NONFATAL",
            "B1_VENC_QOS_READBACK_NONFATAL",
            "B1_VDEC_RG_FAIL_NO_BUG_ON",
            "B1_VDEC_HW_CFG_FAIL_ROLLBACK",
            "B1_VDEC_FORCE_HW_CFG_ROLLBACK",
            "B1_VDEC_NULL_DEV_GUARDS",
            "B1_VENC_HWINIT_FAIL_NO_BUGON_AND_TBU_ROLLBACK",
            "B1_VENC_RG_FAIL_ISOLATES_MEDIA2",
            "B1_VENC_PROBE_MEDIA2_FAIL_UNLOCKS_MUTEX",
            "B1_VENC_OPEN_NO_EAGER_POWERON",
            "B1_VENC_CONCURRENT_CTX_POWER_GET",
            "B1_VENC_DTS_OS4_AXIFE0_SIZE",
            "B1_VENC_IOCTL_SET_CMDBUF_POOL_BASE",
        ],
        "r1_expected_mutation_tags": [
            "B1_VDEC_FULL_LIFECYCLE_SINGLE_TBU",
            "B1_VDEC_INVERTED_CLOSE_BEFORE_RPM_SUSPEND_SINGLE_TBU",
            "B1_VDEC_HW_CFG_FAIL_ROLLBACK",
            "B1_VDEC_FORCE_HW_CFG_ROLLBACK",
            "B1_VDEC_FORCE_SYMMETRIC_TBU",
            "B1_VDEC_NULL_DEV_GUARDS",
        ],
    },
    {
        "id": "b2_hpc",
        "c_file": "tests/host/test_fix_b2_hpc.c",
        "inc_name": "b2_hpc_extracted.inc",
        "gen": generate_b2_inc,
        "pass_sentinel": "B2_HPC_SUITE_PASS fd_delta=0",
        "fail_prefix": "B2_HPC_SUITE_FAILED failures=",
        "expected_mutation_tags": [
            "B2_HPC_OS4_DT_PARSE",
            "B2_HPC_BOOT_CLAIMS_ACPU_BMASK",
            "B2_HPC_SHUTDOWN_RESETS_IDLE",
            "B2_HPC_BOOT_FAIL_ROLLBACK_IDLE",
            "B2_HPC_NPU_BUSY_TIMEOUT",
            "B2_HPC_HWLOCK_TIMEOUT",
        ],
    },
    {
        "id": "b3_page_alloc",
        "c_file": "tests/host/test_fix_b3_page_alloc.c",
        "inc_name": "b3_page_alloc_extracted.inc",
        "gen": generate_b3_inc,
        "pass_sentinel": "B3_PAGE_ALLOC_SUITE_PASS fd_delta=0",
        "fail_prefix": "B3_PAGE_ALLOC_SUITE_FAILED failures=",
        "expected_mutation_tags": [
            "B3_FBE_PAGE_ALLOC_NO_SLAB_WARN",
            "B3_FBE_BOUNDARY_GUARD",
            "B3_MP_PAGE_ALLOC_NO_SLAB_WARN",
            "B3_ISP_FW_LOAD_PAGE_ALLOC",
            "B3_ISP_CMABUF_PAGE_ALLOC",
            "B3_ISP_DMABUF_PAGE_ALLOC",
            "B3_TSAN_PARALLEL_ZERO_WARN_ZERO_LEAK",
        ],
    },
    {
        "id": "b4_pm_comm",
        "c_file": "tests/host/test_fix_b4_pm_comm.c",
        "inc_name": "b4_pm_comm_extracted.inc",
        "gen": generate_b4_inc,
        "pass_sentinel": "B4_PM_COMM_SUITE_PASS fd_delta=0",
        "fail_prefix": "B4_PM_COMM_SUITE_FAILED failures=",
        "expected_mutation_tags": [
            "B4_OS4_PROBE_OFFSET_0X7A0",
            "B4_OS4_XCTRL_WRITES_0X7A0_PRESERVES_0X000",
            "B4_OS4_LPCTRL_WRITES_0X7A0_PRESERVES_0X000",
            "B4_TSAN_CONCURRENT_CANARY_INTACT",
            "B4_UNDERSIZED_RES_REJECTED",
            "B4_NON_MEM_RES_REJECTED",
        ],
    },
    {
        "id": "a1_tcpc_usb",
        "c_file": "tests/host/test_fix_a1_tcpc_usb.c",
        "inc_name": "a1_tcpc_usb_extracted.inc",
        "gen": generate_a1_inc,
        "pass_sentinel": "A1_TCPC_USB_SUITE_PASS fd_delta=0",
        "fail_prefix": "A1_TCPC_USB_SUITE_FAILED failures=",
        "expected_mutation_tags": [
            "A1_TCPC_SHUTDOWN_ALLOWS_EVENT_TASK",
            "A1_TCPC_SHUTDOWN_ALLOWS_TIMER_TASK",
            "A1_USB_HW_EXIT_CALLS_LPMODE_AND_MEM_SDDS",
            "A1_USB_HW_EXIT_USB2_ONLY_UNVOTES",
            "A1_USB_LPMODE_P4PG_FAIL_NO_DOUBLE_POWERDOWN",
            "A1_USB_TEARDOWN_UNREGISTERS_KPROBES_FIRST",
            "A1_USB_NULL_GUARDS",
        ],
    },
    {
        "id": "smmu_venc_p0",
        "c_file": "tests/host/test_fix_smmu_venc_probe.c",
        "inc_name": "smmu_venc_probe_extracted.inc",
        "gen": generate_smmu_venc_probe_inc,
        "pass_sentinel": "SMMU_VENC_PROBE_SUITE_PASS fd_delta=0",
        "fail_prefix": "SMMU_VENC_PROBE_SUITE_FAILED failures=",
        "expected_mutation_tags": [
            "SMMU_CLEARS_DMA_IOMMU_NO_SPLIT_STATE",
            "SMMU_TSAN_CLEAN_POST_STATE",
            "VENC_EARLY_PROBE_POWER_OFF_NO_REGULATOR_LEAK",
            "VENC_FORCE_POWER_OFF_NULL_VCMDMGR_NO_LEAK",
        ],
    },
]

MODES = [
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-pthread"], {}),
    (
        "clang_asan_ubsan_lsan",
        ["-O1", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined,leak", "-fno-sanitize-recover=all", "-pthread"],
        {"ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1:abort_on_error=0", "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"},
    ),
    (
        "clang_tsan",
        ["-O1", "-g", "-Wall", "-Wextra", "-fsanitize=thread", "-fno-sanitize-recover=all", "-pthread"],
        {"TSAN_OPTIONS": "halt_on_error=1:second_deadlock_stack=1"},
    ),
]


def compile_and_run(
    clang_bin: str,
    c_src: Path,
    inc_dir: Path,
    out_bin: Path,
    cflags: List[str],
    extra_env: Dict[str, str],
) -> Tuple[int, str, str, float]:
    cmd = [clang_bin, "-std=gnu11", f"-I{inc_dir}", str(c_src), "-o", str(out_bin)] + cflags
    t0 = time.monotonic()
    cc = subprocess.run(cmd, capture_output=True, text=True)
    if cc.returncode != 0:
        return (1000 + cc.returncode, cc.stdout, f"[COMPILE_ERROR]\n{cc.stderr}", time.monotonic() - t0)
    env = os.environ.copy()
    env.update(extra_env)
    run = subprocess.run([str(out_bin)], capture_output=True, text=True, env=env, timeout=60)
    return (run.returncode, run.stdout, run.stderr, time.monotonic() - t0)


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 3-mode real-source tests & strict negative mutations")
    ap.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--tmp-dir", type=Path, required=True, help="NVMe scratch directory (never /tmp or /dev/shm)")
    ap.add_argument("--clang", default=shutil.which("clang") or "clang")
    ap.add_argument("--unpatched-git-ref", default="", help="Git ref for strict negative mutation verification")
    ap.add_argument("--r1-git-ref", default="", help="Optional R1 (pre-0007) git ref for dual-baseline negative mutation")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    repo_root = args.repo_root.resolve()
    work_dir = (args.tmp_dir / "host_3mode_work").resolve()
    work_dir.mkdir(parents=True, exist_ok=True)

    summary = {
        "runner": "run_fix_61867_7ko_tests.py",
        "clang": args.clang,
        "unpatched_git_ref": args.unpatched_git_ref or None,
        "r1_git_ref": args.r1_git_ref or None,
        "positive_runs": [],
        "negative_mutations": [],
        "counts": {"pass": 0, "fail": 0, "skip": 0},
        "overall": "PENDING",
    }

    all_ok = True

    # 1. Positive 3-mode runs on working tree
    pos_dir = work_dir / "patched"
    pos_dir.mkdir(parents=True, exist_ok=True)
    for suite in SUITES:
        inc_code = suite["gen"](repo_root, None)
        (pos_dir / suite["inc_name"]).write_text(inc_code, encoding="utf-8")
        c_src = repo_root / suite["c_file"]

        for mode_name, cflags, extra_env in MODES:
            bin_path = pos_dir / f"{suite['id']}_{mode_name}"
            rc, out, err, dur = compile_and_run(args.clang, c_src, pos_dir, bin_path, cflags, extra_env)
            passed = (rc == 0) and (suite["pass_sentinel"] in out)
            rec = {
                "suite": suite["id"],
                "mode": mode_name,
                "status": "PASS" if passed else "FAIL",
                "returncode": rc,
                "duration_sec": round(dur, 3),
                "stdout_line": out.strip().splitlines()[-1] if out.strip() else "",
                "stderr_tail": err.strip().splitlines()[-8:] if err.strip() else [],
            }
            summary["positive_runs"].append(rec)
            summary["counts"]["pass" if passed else "fail"] += 1
            print(f"[POS] {suite['id']:14s} {mode_name:22s} -> {rec['status']} (rc={rc}, {dur:.2f}s) {rec['stdout_line']}")
            if not passed:
                all_ok = False
                if err:
                    print(err, file=sys.stderr)

    # 2. Strict negative mutations against unpatched baseline git ref
    if args.unpatched_git_ref:
        neg_dir = work_dir / "unpatched_mutation"
        neg_dir.mkdir(parents=True, exist_ok=True)
        norm_cflags, norm_env = MODES[0][1], MODES[0][2]
        for suite in SUITES:
            inc_code = suite["gen"](repo_root, args.unpatched_git_ref)
            (neg_dir / suite["inc_name"]).write_text(inc_code, encoding="utf-8")
            c_src = repo_root / suite["c_file"]
            bin_path = neg_dir / f"{suite['id']}_neg"
            rc, out, err, dur = compile_and_run(args.clang, c_src, neg_dir, bin_path, norm_cflags, norm_env)

            hit_tags = re.findall(r"^\[FAIL\]\s+([A-Z0-9_]+):", err, flags=re.MULTILINE)
            missing_tags = [t for t in suite["expected_mutation_tags"] if t not in hit_tags]
            has_summary = suite["fail_prefix"] in err
            exact_rc = (rc == EXPECTED_MUTATION_RC)
            passed = exact_rc and has_summary and (len(missing_tags) == 0)

            rec = {
                "suite": suite["id"],
                "baseline_kind": "pre_r1_baseline",
                "git_ref": args.unpatched_git_ref,
                "status": "PASS" if passed else "FAIL",
                "returncode": rc,
                "expected_returncode": EXPECTED_MUTATION_RC,
                "has_fail_summary": has_summary,
                "hit_tags": sorted(set(hit_tags)),
                "expected_tags": suite["expected_mutation_tags"],
                "missing_tags": missing_tags,
                "duration_sec": round(dur, 3),
            }
            summary["negative_mutations"].append(rec)
            summary["counts"]["pass" if passed else "fail"] += 1
            print(
                f"[NEG] {suite['id']:14s} vs {args.unpatched_git_ref[:10]} -> {rec['status']} "
                f"(rc={rc}/{EXPECTED_MUTATION_RC}, hits={len(rec['hit_tags'])}, missing={len(missing_tags)})"
            )
            if not passed:
                all_ok = False
                print(f"  missing_tags={missing_tags}", file=sys.stderr)
                if err:
                    print(err, file=sys.stderr)
    else:
        for suite in SUITES:
            summary["negative_mutations"].append({
                "suite": suite["id"],
                "status": "SKIP",
                "reason": "no --unpatched-git-ref specified",
            })
            summary["counts"]["skip"] += 1
            print(f"[NEG] {suite['id']:14s} -> SKIP (no --unpatched-git-ref)")

    # 3. Optional strict negative mutation against R1 (0001..0006 without 0007)
    if args.r1_git_ref:
        r1_neg_dir = work_dir / "r1_pre0007_mutation"
        r1_neg_dir.mkdir(parents=True, exist_ok=True)
        norm_cflags, norm_env = MODES[0][1], MODES[0][2]
        for suite in SUITES:
            r1_expected = suite.get("r1_expected_mutation_tags")
            if not r1_expected:
                continue
            inc_code = suite["gen"](repo_root, args.r1_git_ref)
            (r1_neg_dir / suite["inc_name"]).write_text(inc_code, encoding="utf-8")
            c_src = repo_root / suite["c_file"]
            bin_path = r1_neg_dir / f"{suite['id']}_r1_neg"
            rc, out, err, dur = compile_and_run(args.clang, c_src, r1_neg_dir, bin_path, norm_cflags, norm_env)

            hit_tags = re.findall(r"^\[FAIL\]\s+([A-Z0-9_]+):", err, flags=re.MULTILINE)
            missing_tags = [t for t in r1_expected if t not in hit_tags]
            has_summary = suite["fail_prefix"] in err
            exact_rc = (rc == EXPECTED_MUTATION_RC)
            passed = exact_rc and has_summary and (len(missing_tags) == 0)

            rec = {
                "suite": suite["id"],
                "baseline_kind": "r1_pre_0007",
                "git_ref": args.r1_git_ref,
                "status": "PASS" if passed else "FAIL",
                "returncode": rc,
                "expected_returncode": EXPECTED_MUTATION_RC,
                "has_fail_summary": has_summary,
                "hit_tags": sorted(set(hit_tags)),
                "expected_tags": r1_expected,
                "missing_tags": missing_tags,
                "duration_sec": round(dur, 3),
            }
            summary["negative_mutations"].append(rec)
            summary["counts"]["pass" if passed else "fail"] += 1
            print(
                f"[NEG-R1] {suite['id']:11s} vs {args.r1_git_ref[:10]} -> {rec['status']} "
                f"(rc={rc}/{EXPECTED_MUTATION_RC}, hits={len(rec['hit_tags'])}, missing={len(missing_tags)})"
            )
            if not passed:
                all_ok = False
                print(f"  missing_tags={missing_tags}", file=sys.stderr)
                if err:
                    print(err, file=sys.stderr)

    summary["overall"] = "PASS" if all_ok else "FAIL"
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print(
        f"OVERALL={summary['overall']} pass={summary['counts']['pass']} "
        f"fail={summary['counts']['fail']} skip={summary['counts']['skip']}"
    )
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
