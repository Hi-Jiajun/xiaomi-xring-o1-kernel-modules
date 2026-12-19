#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode concurrency & regression runner for R8-r6 VPU/DRM fixes."""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

EXPECTED_MUTATION_RC = 42

MODES: tuple[tuple[str, list[str]], ...] = (
    ("clang_normal", ["-O2", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-parameter",
                      "-Werror=implicit-function-declaration", "-pthread"]),
    ("clang_asan_ubsan_lsan", ["-O1", "-g", "-fsanitize=address,undefined,leak",
                               "-fno-sanitize-recover=all", "-Wall", "-Wno-unused-function",
                               "-Werror=implicit-function-declaration", "-pthread"]),
    ("clang_tsan", ["-O1", "-g", "-fsanitize=thread", "-fno-sanitize-recover=all",
                    "-Wall", "-Wno-unused-function",
                    "-Werror=implicit-function-declaration", "-pthread"]),
)


def load_mod(path: Path, name: str):
    spec = importlib.util.spec_from_file_location(name, str(path))
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def extract_enum(src: str, name: str) -> str:
    m = re.search(rf"^[ \t]*enum[ \t]+{re.escape(name)}[ \t]*\{{", src, re.MULTILINE)
    assert m, f"enum {name} not found"
    end = src.find("};", m.start())
    assert end > m.start()
    return src[m.start() : end + 2]


def prepare_venc(h7, h5, repo: Path, inc_dir: Path, git_ref: str | None) -> None:
    hdr = h7.load_source(repo, "platform/O1/vpu/venc/vcx_driver.h", git_ref)
    (inc_dir / "venc_uapi_extracted.inc").write_text(
        "\n\n".join([
            h5.extract_struct(hdr, "exchange_parameter"),
            h5.extract_struct(hdr, "venc_clk_info"),
            h5.extract_struct(hdr, "exchange_parameter_os4"),
        ]) + "\n", encoding="utf-8",
    )
    priv = h7.load_source(repo, "xring-modules/drivers/video/venc/vcx_vcmd_priv.h", git_ref)
    (inc_dir / "venc_enum_extracted.inc").write_text(
        extract_enum(priv, "cmdbuf_slot_state") + "\n", encoding="utf-8",
    )
    bl = h7.load_source(repo, "xring-modules/drivers/video/venc/bidirect_list.c", git_ref)
    src = h7.load_source(repo, "xring-modules/drivers/video/venc/vcx_vcmd_driver.c", git_ref)
    blocks = [
        h7.extract_function(bl, fn, required=True)
        for fn in ("init_bi_list", "bi_list_insert_node_tail",
                   "bi_list_insert_node_before", "bi_list_remove_node")
    ]
    fns = [
        "vcmd_init_objs", "vcmd_init_nodes", "reset_cmdbuf_obj", "reset_cmdbuf_node",
        "_si_list_put", "_si_list_get", "vcmd_init_si_list", "vcmd_init_free_obj_list",
        "acquire_cmdbuf", "return_cmdbuf", "dev_link_cmdbuf", "free_process_object",
        "proc_add_done_job", "dev_delink_job", "dev_add_job", "dev_insert_job",
        "venc_detach_sizetbl_locked", "venc_vunmap_sizetbl", "dev_remove_job",
        "dev_get_job_num", "vcmd_linking_cancelled", "vcmd_restart_if_idle",
        "vcmd_restart_after_abort", "vcmd_abort_remove_cancelled",
        "vcmd_unwind_after_select_fail", "vcmd_finish_publish_linked", "select_vcmd",
        "wait_process_resource_rdy", "release_process_workload", "acquire_process_resource",
        "return_process_resource", "reserve_cmdbuf", "release_cmdbuf",
        "process_slice_buffer_info", "link_and_run_cmdbuf", "hantrovcmd_release",
        "isr_process_node", "process_vce_slice_size",
    ]
    r2_helpers = {
        "vcmd_restart_if_idle", "vcmd_restart_after_abort",
        "vcmd_abort_remove_cancelled", "vcmd_unwind_after_select_fail",
    }
    for fn in fns:
        code = h7.extract_function(src, fn, required=(fn not in r2_helpers or git_ref is None))
        if not code:
            continue
        if fn == "dev_link_cmdbuf":
            code = code.replace("static void dev_link_cmdbuf(", "static void real_dev_link_cmdbuf(", 1)
        elif fn in ("dev_delink_job", "dev_add_job", "dev_insert_job"):
            code = re.sub(r"\bdev_link_cmdbuf\(", "dev_link_cmdbuf_dispatch(", code)
        blocks.append(code)
    (inc_dir / "venc_conc_extracted.inc").write_text("\n\n".join(blocks) + "\n", encoding="utf-8")

    ioctl_src = h7.extract_function(src, "hantrovcmd_ioctl", required=True)
    (inc_dir / "venc_reserve_case_extracted.inc").write_text(
        h5.extract_ioctl_case(ioctl_src, "HANTRO_IOCH_RESERVE_CMDBUF") + "\n", encoding="utf-8",
    )


def prepare_vdec(h7, h5, repo: Path, inc_dir: Path, git_ref: str | None) -> None:
    hdr = h7.load_source(repo, "platform/O1/vpu/vdec/hantrovcmd.h", git_ref)
    (inc_dir / "vdec_uapi_extracted.inc").write_text(
        "\n\n".join([
            "#define VDEC_VCMD_OS4_FLAG_PRIORITY (1U << 0)",
            "#define VDEC_VCMD_OS4_FLAG_HAS_END_CMD (1U << 1)",
            h5.extract_struct(hdr, "exchange_parameter"),
            h5.extract_struct(hdr, "vdec_clk_info"),
            h5.extract_struct(hdr, "exchange_parameter_os4"),
        ]) + "\n", encoding="utf-8",
    )
    priv = h7.load_source(repo, "xring-modules/drivers/video/vdec/hantrovcmd_priv.h", git_ref)
    (inc_dir / "vdec_enum_extracted.inc").write_text(
        extract_enum(priv, "cmdbuf_slot_state") + "\n", encoding="utf-8",
    )
    bl = h7.load_source(repo, "xring-modules/drivers/video/vdec/bidirect_list.c", git_ref)
    src = h7.load_source(repo, "xring-modules/drivers/video/vdec/hantro_vcmd.c", git_ref)
    ax = h7.load_source(repo, "xring-modules/drivers/video/vdec/hantro_axife.c", git_ref)
    blocks = [
        h7.extract_function(bl, fn, required=True)
        for fn in ("init_bi_list", "bi_list_insert_node_tail",
                   "bi_list_insert_node_before", "bi_list_remove_node")
    ]
    fns = [
        "vcmd_init_objs", "vcmd_init_nodes", "reset_cmdbuf_obj", "reset_cmdbuf_node",
        "_si_list_put", "_si_list_get", "vcmd_init_si_list", "vcmd_init_free_obj_list",
        "acquire_cmdbuf", "return_cmdbuf", "dev_link_cmdbuf", "free_process_object",
        "proc_add_done_job", "dev_delink_job", "dev_delink_job2",
        "dev_add_job", "dev_insert_job", "dev_remove_job", "dev_remove_job2",
        "dev_get_job_num", "_wait_vcmd_abort", "vcmd_abort",
        "vcmd_linking_cancelled", "vcmd_restart_if_idle", "vcmd_restart_after_abort",
        "vcmd_abort_remove_cancelled", "vcmd_unwind_after_select_fail",
        "vcmd_finish_publish_linked", "select_vcmd",
        "wait_process_resource_rdy", "release_process_workload", "acquire_process_resource",
        "return_process_resource", "reserve_cmdbuf", "release_cmdbuf",
        "do_normal_stage1", "do_normal_stage2", "link_and_run_cmdbuf",
        "drop_release_cmdbufs", "drop_owner", "hantrovcmd_release",
        "isr_process_node", "_vcmd_process_bus_err_bh", "vcmd_pm_suspend",
    ]
    r2_helpers = {
        "vcmd_restart_if_idle", "vcmd_restart_after_abort",
        "vcmd_abort_remove_cancelled", "vcmd_unwind_after_select_fail",
    }
    for fn in fns:
        code = h7.extract_function(src, fn, required=(fn not in r2_helpers or git_ref is None))
        if not code:
            continue
        if fn == "vcmd_abort":
            code = code.replace("static int vcmd_abort(", "static int real_vcmd_abort(", 1)
        elif fn == "dev_link_cmdbuf":
            code = code.replace("static void dev_link_cmdbuf(", "static void real_dev_link_cmdbuf(", 1)
        elif fn == "isr_process_node":
            code = code.replace("static int isr_process_node(", "static int real_isr_process_node(", 1)
        else:
            if fn != "_wait_vcmd_abort":
                code = re.sub(r"\bvcmd_abort\(", "vcmd_abort_dispatch(", code)
            code = re.sub(r"\bdev_link_cmdbuf\(", "dev_link_cmdbuf_dispatch(", code)
            code = re.sub(r"\bisr_process_node\(", "isr_process_node_dispatch(", code)
        blocks.append(code)
    blocks.append(h7.extract_function(ax, "AXIFEFlush", required=True))
    (inc_dir / "vdec_conc_extracted.inc").write_text("\n\n".join(blocks) + "\n", encoding="utf-8")

    ioctl_src = h7.extract_function(src, "hantrovcmd_ioctl", required=True)
    (inc_dir / "vdec_reserve_case_extracted.inc").write_text(
        h5.extract_ioctl_case(ioctl_src, "HANTRO_VCMD_IOCH_RESERVE_CMDBUF") + "\n", encoding="utf-8",
    )


def prepare_dpu(h7, h5, repo: Path, inc_dir: Path, git_ref: str | None, dp_only: bool = False) -> None:
    if not dp_only:
        dpu = h7.load_source(repo, "xring-modules/drivers/display/dpu/dpu_drv.c", git_ref)
        blocks = ["static atomic_t dpu_platform_shutdown_done = ATOMIC_INIT(0);"]
        for fn in ("_get_dpu_pm_string", "dpu_pm_suspend", "dpu_drm_bind", "dpu_drm_unbind",
                   "dpu_pdev_probe", "dpu_pdev_shutdown"):
            blocks.append(h7.extract_function(dpu, fn, required=True))
        (inc_dir / "dpu_shutdown_extracted.inc").write_text("\n\n".join(blocks) + "\n", encoding="utf-8")
    dp = h7.load_source(repo, "xring-modules/drivers/display/dpu/dp/dp_panel.c", git_ref)
    dp_blocks = [
        h7.extract_function(dp, fn, required=True)
        for fn in ("dp_panel_update_dsc_caps", "dp_panel_update_link_caps", "dp_panel_get_caps")
    ]
    (inc_dir / "dp_panel_extracted.inc").write_text("\n\n".join(dp_blocks) + "\n", encoding="utf-8")


def compile_and_run(clang: str, src_c: Path, inc_dir: Path, repo: Path, bin_p: Path,
                    flags: list[str], run_args: list[str] | None = None,
                    compile_if_missing: bool = False) -> tuple[int, str, float]:
    t0 = time.monotonic()
    if not (compile_if_missing and bin_p.is_file()):
        cmd = [clang, "-std=c11", f"-I{inc_dir}", f"-I{repo / 'include'}", *flags, str(src_c), "-o", str(bin_p)]
        rc_c = subprocess.run(cmd, capture_output=True, text=True)
        if rc_c.returncode != 0:
            return 1001, rc_c.stdout + rc_c.stderr, round(time.monotonic() - t0, 3)
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=0:halt_on_error=1"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    env["TSAN_OPTIONS"] = "halt_on_error=1"
    try:
        rc_r = subprocess.run([str(bin_p), *(run_args or [])], capture_output=True, text=True, env=env, timeout=20)
        return rc_r.returncode, (rc_r.stdout + rc_r.stderr).strip(), round(time.monotonic() - t0, 3)
    except subprocess.TimeoutExpired as exc:
        out = ((exc.stdout or b"").decode(errors="replace") if isinstance(exc.stdout, bytes) else (exc.stdout or ""))
        err = ((exc.stderr or b"").decode(errors="replace") if isinstance(exc.stderr, bytes) else (exc.stderr or ""))
        return 124, f"TIMEOUT\n{out}{err}".strip(), round(time.monotonic() - t0, 3)


def run_negative_checks(h7, h5, clang: str, repo: Path, tmp: Path, base_ref: str) -> list[dict[str, Any]]:
    neg: list[dict[str, Any]] = []

    def rec(tag: str, ok: bool, detail: str) -> None:
        neg.append({"check": tag, "ref": base_ref, "passed": ok, "detail": detail})
        print(f"[NEG] {tag:38s} -> {'PASS' if ok else 'FAIL'} ({detail})")

    venc_old = h7.load_source(repo, "xring-modules/drivers/video/venc/vcx_vcmd_driver.c", base_ref)
    rel_old_e = h7.extract_function(venc_old, "release_cmdbuf", required=True)
    venc_new = h7.load_source(repo, "xring-modules/drivers/video/venc/vcx_vcmd_driver.c", None)
    rel_new_e = h7.extract_function(venc_new, "release_cmdbuf", required=True)
    rec("R8_R5_P0_6_VUNMAP_BEFORE_REMOVE",
        0 <= rel_old_e.find("dma_buf_vunmap(") < rel_old_e.find("dev_remove_job(") and
        "dma_buf_vunmap(" not in rel_new_e and
        0 <= rel_new_e.find("dev_remove_job(") < rel_new_e.rfind("venc_vunmap_sizetbl("),
        "old had unlocked vunmap before dev_remove_job; new unmaps after dev_remove_job")

    vdec_old = h7.load_source(repo, "xring-modules/drivers/video/vdec/hantro_vcmd.c", base_ref)
    rel_old_d = h7.extract_function(vdec_old, "release_cmdbuf", required=True)
    rec("R8_R5_P0_7_LOCKLESS_RELEASE",
        "slot_lock" not in rel_old_e and "slot_lock" not in rel_old_d,
        "old VENC/VDEC release_cmdbuf lacked slot_lock state machine")

    bh_old = h7.extract_function(vdec_old, "_vcmd_process_bus_err_bh", required=True)
    bh_new = h7.extract_function(h7.load_source(repo, "xring-modules/drivers/video/vdec/hantro_vcmd.c", None),
                                 "_vcmd_process_bus_err_bh", required=True)
    rec("R8_R5_P1_05_EARLY_IDLE",
        "has_next" not in bh_old and "dev->state = VCMD_STATE_IDLE;" in bh_old and
        "if (!has_next)" in bh_new and "was_working" in bh_new,
        "old VDEC bus_err_bh unconditionally set IDLE before isr_process_node")

    dpu_old = h7.load_source(repo, "xring-modules/drivers/display/dpu/dpu_drv.c", base_ref)
    dpu_new = h7.load_source(repo, "xring-modules/drivers/display/dpu/dpu_drv.c", None)
    rec("R8_R5_P1_3_NO_SHUTDOWN",
        "dpu_pdev_shutdown" not in dpu_old and ".shutdown = dpu_pdev_shutdown" in dpu_new,
        "old dpu_drv.c lacked dpu_pdev_shutdown hook")

    # Executable negative 1: old VDEC AXIFEFlush returns 0 on 0x7fffffff due to !(x) >> 31
    nd = tmp / "neg_axife"
    nd.mkdir(parents=True)
    ax_old = h7.load_source(repo, "xring-modules/drivers/video/vdec/hantro_axife.c", base_ref)
    (nd / "ax.c").write_text(
        "#include <stdint.h>\n#include <stddef.h>\n#define __iomem\n#define HANTRO_AXIFE_OFFSET 0\n"
        "#define AXI_REG0_SW_HWCFG 0\n#define LOGLVL_DEBUG 0\n#define LOGLVL_ERROR 1\n"
        "#define vdec_axife_klog(...) ((void)0)\nstatic int reads=0;\n"
        "static void iowrite32(uint32_t v, void *p){(void)v;(void)p;}\n"
        "static uint32_t ioread32(const void *p){(void)p; reads++; return 0x7fffffffU;}\n"
        "static void mdelay(unsigned long m){(void)m;}\n"
        + h7.extract_function(ax_old, "AXIFEFlush", required=True)
        + "\nint main(void){ volatile unsigned char r[16]={0}; int rc=AXIFEFlush(r); return (rc==0 && reads==1)?0:42; }\n",
        encoding="utf-8",
    )
    rc_ax = subprocess.run([clang, "-O2", str(nd / "ax.c"), "-o", str(nd / "ax")], capture_output=True)
    run_ax = subprocess.run([str(nd / "ax")], capture_output=True) if rc_ax.returncode == 0 else rc_ax
    rec("R8_R5_P2_VDEC_AXIFE_NEG_EXEC", rc_ax.returncode == 0 and run_ax.returncode == 0,
        "old AXIFEFlush falsely returned 0 on bit31=0")

    # Executable negative 2: old dp_panel.c leaves stale dsc_caps & fails FEC-clears-DSC
    ndp = tmp / "neg_dp"
    ndp.mkdir(parents=True)
    prepare_dpu(h7, h5, repo, ndp, base_ref, dp_only=True)
    rc, out, _ = compile_and_run(clang, repo / "tests/host/test_fix_r8_r6_dpu_shutdown.c",
                                 ndp, repo, ndp / "dp_neg", [*MODES[0][1], "-DDP_ONLY"])
    rec("R8_R5_P2_DP_STALE_DSC_NEG_EXEC",
        rc == EXPECTED_MUTATION_RC and "P2_DP_PLUG2_STALE_DSC_WIPED" in out and
        "P2_DP_FEC_FAIL_CLEARS_DSC" in out,
        f"rc={rc}")
    return neg


def run_w5d_negative_checks(h7, h5, clang: str, repo: Path, tmp: Path, w5d_ref: str) -> list[dict[str, Any]]:
    neg: list[dict[str, Any]] = []

    def rec(tag: str, ok: bool, detail: str) -> None:
        neg.append({"check": tag, "ref": w5d_ref, "passed": ok, "detail": detail})
        print(f"[NEG-W5D] {tag:40s} -> {'PASS' if ok else 'FAIL'} ({detail})", flush=True)

    nvenc = tmp / "neg_w5d_venc"
    nvenc.mkdir(parents=True)
    prepare_venc(h7, h5, repo, nvenc, w5d_ref)
    venc_bin = nvenc / "venc_w5d"
    venc_asan = nvenc / "venc_w5d_asan"
    venc_cases = [
        ("W5D_VENC_P0_1_TAIL_JMP_NEG_EXEC", venc_bin, MODES[0][1], ["--only", "p01"],
         lambda rc, out: rc == EXPECTED_MUTATION_RC and ("P01_" in out)),
        ("W5D_VENC_P0_2_PO_BARRIER_ASAN_NEG_EXEC", venc_asan, MODES[1][1], ["--only", "p02"],
         lambda rc, out: rc != 0 and ("heap-use-after-free" in out or "P02_" in out)),
        ("W5D_VENC_P1_1_HIGH_PRIO_NEG_EXEC", venc_bin, MODES[0][1], ["--only", "p11"],
         lambda rc, out: rc == EXPECTED_MUTATION_RC and ("P11_" in out)),
        ("W5D_VENC_P1_2_ISR_REAP_NEG_EXEC", venc_bin, MODES[0][1], ["--only", "p12"],
         lambda rc, out: rc == EXPECTED_MUTATION_RC and ("P12_" in out)),
        ("W5D_VENC_P2_3_BATCH_VUNMAP_NEG_EXEC", venc_bin, MODES[0][1], ["--only", "p23"],
         lambda rc, out: rc == EXPECTED_MUTATION_RC and ("P23_" in out)),
    ]
    for tag, bp, fl, rargs, pred in venc_cases:
        rc, out, _ = compile_and_run(clang, repo / "tests/host/test_fix_r8_r6_venc_conc.c",
                                     nvenc, repo, bp, fl, run_args=rargs, compile_if_missing=True)
        ok = pred(rc, out)
        first_fail = next((ln for ln in out.splitlines() if "[FAIL]" in ln or "ERROR: AddressSanitizer" in ln), out[:160])
        rec(tag, ok, f"rc={rc} {first_fail[:120]}")

    nvdec = tmp / "neg_w5d_vdec"
    nvdec.mkdir(parents=True)
    prepare_vdec(h7, h5, repo, nvdec, w5d_ref)
    vdec_bin = nvdec / "vdec_w5d"
    vdec_asan = nvdec / "vdec_w5d_asan"
    vdec_cases = [
        ("W5D_VDEC_P0_1_TAIL_JMP_NEG_EXEC", vdec_bin, MODES[0][1], ["--only", "p01"],
         lambda rc, out: rc == EXPECTED_MUTATION_RC and ("P01_" in out)),
        ("W5D_VDEC_P0_2_PO_BARRIER_ASAN_NEG_EXEC", vdec_asan, MODES[1][1], ["--only", "p02"],
         lambda rc, out: rc != 0 and ("heap-use-after-free" in out or "P02_" in out)),
        ("W5D_VDEC_P0_3_DOWN_BADCID_NEG_EXEC", vdec_bin, MODES[0][1], ["--only", "p03"],
         lambda rc, out: rc == EXPECTED_MUTATION_RC and ("P03_" in out)),
        ("W5D_VDEC_P1_1_HIGH_PRIO_NEG_EXEC", vdec_bin, MODES[0][1], ["--only", "p11"],
         lambda rc, out: rc == EXPECTED_MUTATION_RC and ("P11_" in out)),
        ("W5D_VDEC_P1_2_ISR_REAP_NEG_EXEC", vdec_bin, MODES[0][1], ["--only", "p12"],
         lambda rc, out: rc == EXPECTED_MUTATION_RC and ("P12_" in out)),
    ]
    for tag, bp, fl, rargs, pred in vdec_cases:
        rc, out, _ = compile_and_run(clang, repo / "tests/host/test_fix_r8_r6_vdec_conc.c",
                                     nvdec, repo, bp, fl, run_args=rargs, compile_if_missing=True)
        ok = pred(rc, out)
        first_fail = next((ln for ln in out.splitlines() if "[FAIL]" in ln or "ERROR: AddressSanitizer" in ln), out[:160])
        rec(tag, ok, f"rc={rc} {first_fail[:120]}")

    ndpu = tmp / "neg_w5d_dpu"
    ndpu.mkdir(parents=True)
    prepare_dpu(h7, h5, repo, ndpu, w5d_ref)
    rc, out, _ = compile_and_run(clang, repo / "tests/host/test_fix_r8_r6_dpu_shutdown.c",
                                 ndpu, repo, ndpu / "dpu_w5d", MODES[0][1], run_args=["--only", "p13_drvdata"])
    first_fail = next((ln for ln in out.splitlines() if "[FAIL]" in ln), out[:160])
    rec("W5D_DPU_P1_3_DRVDATA_NEG_EXEC",
        rc == EXPECTED_MUTATION_RC and "P13_BIND_" in out and "P13_UNBIND_" in out,
        f"rc={rc} {first_fail[:120]}")
    return neg


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", default=str(Path(__file__).resolve().parents[2]))
    ap.add_argument("--tmp-dir", required=True)
    ap.add_argument("--clang", default="clang")
    ap.add_argument("--base-git-ref", default="")
    ap.add_argument("--w5d-git-ref", default="")
    ap.add_argument("--json-out", default="")
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    tmp = Path(args.tmp_dir).resolve()
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)

    h7 = load_mod(repo / "tests/host/run_fix_61867_7ko_tests.py", "h7")
    h5 = load_mod(repo / "tests/host/run_fix_r8_r5_vpu_dp_tests.py", "h5")

    suites = [
        ("venc_conc", "test_fix_r8_r6_venc_conc.c", prepare_venc, "R8_R6_VENC_CONC_SUITE_PASS"),
        ("vdec_conc", "test_fix_r8_r6_vdec_conc.c", prepare_vdec, "R8_R6_VDEC_CONC_SUITE_PASS"),
        ("dpu_shutdown", "test_fix_r8_r6_dpu_shutdown.c", prepare_dpu, "R8_R6_DPU_SHUTDOWN_SUITE_PASS"),
    ]

    results: list[dict[str, Any]] = []
    pass_cnt = 0
    fail_cnt = 0
    for sname, cname, prep_fn, marker in suites:
        inc_dir = tmp / "patched" / sname
        inc_dir.mkdir(parents=True)
        prep_fn(h7, h5, repo, inc_dir, None)
        for mname, flags in MODES:
            bin_p = inc_dir / f"{sname}_{mname}"
            rc, out, dt = compile_and_run(args.clang, repo / "tests/host" / cname,
                                          inc_dir, repo, bin_p, flags)
            ok = (rc == 0) and (marker in out)
            pass_cnt += int(ok)
            fail_cnt += int(not ok)
            last_ln = out.splitlines()[-1] if out else ""
            print(f"[POS] {sname:14s} {mname:22s} -> {'PASS' if ok else 'FAIL'} (rc={rc}, {dt:.2f}s) {last_ln}", flush=True)
            if not ok:
                print(out[-3000:])
            results.append({"suite": sname, "mode": mname, "rc": rc, "elapsed_s": dt,
                            "passed": ok, "output": out[-3000:]})

    neg_results: list[dict[str, Any]] = []
    if args.base_git_ref:
        neg_results.extend(run_negative_checks(h7, h5, args.clang, repo, tmp, args.base_git_ref))
    if args.w5d_git_ref:
        neg_results.extend(run_w5d_negative_checks(h7, h5, args.clang, repo, tmp, args.w5d_git_ref))
    for n in neg_results:
        pass_cnt += int(n["passed"])
        fail_cnt += int(not n["passed"])

    overall = "PASS" if fail_cnt == 0 else "FAIL"
    print(f"OVERALL={overall} pass={pass_cnt} fail={fail_cnt}")
    if args.json_out:
        jp = Path(args.json_out)
        jp.parent.mkdir(parents=True, exist_ok=True)
        jp.write_text(json.dumps({
            "overall": overall, "pass": pass_cnt, "fail": fail_cnt,
            "results": results, "negative": neg_results,
        }, indent=2) + "\n", encoding="utf-8")
    return 0 if fail_cnt == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
