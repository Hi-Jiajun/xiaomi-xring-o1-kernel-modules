#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode host test runner for VENC 64B + VDEC 56B + DP panel caps."""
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


def load_helper(repo_root: Path):
    spec = importlib.util.spec_from_file_location(
        "r7_helper", str(repo_root / "tests/host/run_fix_61867_7ko_tests.py")
    )
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def extract_struct(src: str, name: str) -> str:
    m = re.search(rf"^[ \t]*struct[ \t]+{re.escape(name)}[ \t]*\{{", src, re.MULTILINE)
    assert m, f"struct {name} not found"
    i = src.find("{", m.start())
    depth = 0
    while i < len(src):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                semi = src.find(";", i)
                assert semi > i
                return src[m.start() : semi + 1]
        i += 1
    raise RuntimeError(f"unterminated struct {name}")


def extract_ioctl_case(src: str, case_label: str) -> str:
    m = re.search(rf"^[ \t]*case[ \t]+{re.escape(case_label)}[ \t]*:[ \t]*\{{", src, re.MULTILINE)
    assert m, f"case {case_label} not found"
    i = src.find("{", m.start())
    depth = 0
    in_str = False
    in_chr = False
    in_lc = False
    in_bc = False
    while i < len(src):
        ch = src[i]
        nxt = src[i + 1] if i + 1 < len(src) else ""
        if in_lc:
            if ch == "\n":
                in_lc = False
        elif in_bc:
            if ch == "*" and nxt == "/":
                in_bc = False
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
                in_lc = True
                i += 1
            elif ch == "/" and nxt == "*":
                in_bc = True
                i += 1
            elif ch == '"':
                in_str = True
            elif ch == "'":
                in_chr = True
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return src[m.start() : i + 1]
        i += 1
    raise RuntimeError(f"unterminated case {case_label}")


def prepare_vdec(helper, repo: Path, inc_dir: Path, git_ref: str | None) -> None:
    hdr = helper.load_source(repo, "platform/O1/vpu/vdec/hantrovcmd.h", git_ref)
    uapi = [
        "#define VDEC_VCMD_OS4_FLAG_PRIORITY (1U << 0)",
        "#define VDEC_VCMD_OS4_FLAG_HAS_END_CMD (1U << 1)",
        extract_struct(hdr, "exchange_parameter"),
        extract_struct(hdr, "vdec_clk_info"),
        extract_struct(hdr, "exchange_parameter_os4"),
    ]
    (inc_dir / "vdec_uapi_extracted.inc").write_text("\n\n".join(uapi) + "\n", encoding="utf-8")

    src = helper.load_source(repo, "xring-modules/drivers/video/vdec/hantro_vcmd.c", git_ref)
    fns = [
        "_set_jmp_cmd",
        "_set_rreg_addr",
        "_set_cmds",
        "_update_jmp_ie",
        "dev_link_cmdbuf",
        "release_process_workload",
        "acquire_process_resource",
        "return_process_resource",
        "reserve_cmdbuf",
        "release_cmdbuf",
    ]
    blocks = [helper.extract_function(src, fn, required=True) for fn in fns]
    (inc_dir / "vdec_funcs_extracted.inc").write_text("\n\n".join(blocks) + "\n", encoding="utf-8")

    ioctl_src = helper.extract_function(src, "hantrovcmd_ioctl", required=True)
    cases = [
        extract_ioctl_case(ioctl_src, "HANTRO_VCMD_IOCH_RESERVE_CMDBUF"),
        extract_ioctl_case(ioctl_src, "HANTRO_VCMD_IOCH_LINK_RUN_CMDBUF"),
        extract_ioctl_case(ioctl_src, "HANTRO_VCMD_IOCH_RELEASE_CMDBUF"),
    ]
    (inc_dir / "vdec_ioctl_cases_extracted.inc").write_text("\n\n".join(cases) + "\n", encoding="utf-8")


def prepare_venc(helper, repo: Path, inc_dir: Path, git_ref: str | None) -> None:
    hdr = helper.load_source(repo, "platform/O1/vpu/venc/vcx_driver.h", git_ref)
    uapi = [
        extract_struct(hdr, "exchange_parameter"),
        extract_struct(hdr, "venc_clk_info"),
        extract_struct(hdr, "exchange_parameter_os4"),
    ]
    (inc_dir / "venc_uapi_extracted.inc").write_text("\n\n".join(uapi) + "\n", encoding="utf-8")

    src = helper.load_source(repo, "xring-modules/drivers/video/venc/vcx_vcmd_driver.c", git_ref)
    axife = helper.load_source(repo, "xring-modules/drivers/video/venc/vcx_axife.c", git_ref)
    fns = [
        "_set_jmp_cmd",
        "_set_rreg_addr",
        "_set_cmds",
        "release_process_workload",
        "acquire_process_resource",
        "return_process_resource",
        "venc_detach_sizetbl_locked",
        "venc_vunmap_sizetbl",
        "reserve_cmdbuf",
        "release_cmdbuf",
    ]
    blocks = [helper.extract_function(src, fn, required=True) for fn in fns]
    blocks.append(helper.extract_function(axife, "AXIFEFlush", required=True))
    (inc_dir / "venc_funcs_extracted.inc").write_text("\n\n".join(blocks) + "\n", encoding="utf-8")

    ioctl_src = helper.extract_function(src, "hantrovcmd_ioctl", required=True)
    cases = [
        extract_ioctl_case(ioctl_src, "HANTRO_IOCH_RESERVE_CMDBUF"),
        extract_ioctl_case(ioctl_src, "HANTRO_IOCH_LINK_RUN_CMDBUF"),
        extract_ioctl_case(ioctl_src, "HANTRO_IOCH_RELEASE_CMDBUF"),
    ]
    (inc_dir / "venc_ioctl_cases_extracted.inc").write_text("\n\n".join(cases) + "\n", encoding="utf-8")


def prepare_dp(helper, repo: Path, inc_dir: Path, git_ref: str | None) -> None:
    src = helper.load_source(repo, "xring-modules/drivers/display/dpu/dp/dp_panel.c", git_ref)
    fns = ["dp_panel_update_dsc_caps", "dp_panel_update_link_caps", "dp_panel_get_caps"]
    blocks = [helper.extract_function(src, fn, required=True) for fn in fns]
    (inc_dir / "dp_panel_extracted.inc").write_text("\n\n".join(blocks) + "\n", encoding="utf-8")


def compile_and_run(clang: str, src_c: Path, inc_dir: Path, repo: Path, bin_p: Path,
                    flags: list[str]) -> tuple[int, str, float]:
    t0 = time.monotonic()
    cmd = [clang, "-std=c11", f"-I{inc_dir}", f"-I{repo / 'include'}", *flags, str(src_c), "-o", str(bin_p)]
    rc_c = subprocess.run(cmd, capture_output=True, text=True)
    if rc_c.returncode != 0:
        return 1001, rc_c.stdout + rc_c.stderr, round(time.monotonic() - t0, 3)
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=0:halt_on_error=1"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    env["TSAN_OPTIONS"] = "halt_on_error=1"
    rc_r = subprocess.run([str(bin_p)], capture_output=True, text=True, env=env, timeout=30)
    return rc_r.returncode, (rc_r.stdout + rc_r.stderr).strip(), round(time.monotonic() - t0, 3)


def check_source_invariants(repo: Path, base_ref: str | None) -> list[dict[str, Any]]:
    checks: list[dict[str, Any]] = []

    def rec(name: str, ok: bool, detail: str) -> None:
        checks.append({"check": name, "passed": ok, "detail": detail})
        print(f"[INV] {name:38s} -> {'PASS' if ok else 'FAIL'} ({detail})")

    venc_kb = (repo / "xring-modules/drivers/video/venc/Kbuild").read_text(encoding="utf-8")
    rec("VENC_3BD30D7_NO_FSIGNED_CHAR", "-fsigned-char" not in venc_kb, "venc/Kbuild clean")

    vdec_c = (repo / "xring-modules/drivers/video/vdec/hantro_vcmd.c").read_text(encoding="utf-8")
    rec("VDEC_3ARG_GET_DMA_BUF_BY_IOVA",
        "extern int get_dma_buf_by_iova(unsigned long iova, unsigned long *offset, struct dma_buf **dma_buf);" in vdec_c,
        "3-arg signature preserved")
    rec("VDEC_0016_EXT_INT_GATE",
        "VCMD_REGISTER_EXT_INT_GATE_OFFSET" in vdec_c and "dev->intr_gate_mask | dev->abn_irq_mask" in vdec_c,
        "0016 IRQ gate present")

    vdec_pm = (repo / "xring-modules/drivers/video/vdec/vdec_power_manager.c").read_text(encoding="utf-8")
    vdec_pb = (repo / "xring-modules/drivers/video/vdec/vdec_power_base.c").read_text(encoding="utf-8")
    rec("VDEC_0007_SINGLE_DOMAIN_TBU",
        vdec_pm.count("xring_smmu_tbu_ctrl(") == 2 and vdec_pb.count("xring_smmu_tbu_ctrl(") == 0,
        f"pm={vdec_pm.count('xring_smmu_tbu_ctrl(')} pb={vdec_pb.count('xring_smmu_tbu_ctrl(')}")

    venc_c = (repo / "xring-modules/drivers/video/venc/vcx_vcmd_driver.c").read_text(encoding="utf-8")
    rec("VENC_0001_POOL_BASE_IOCTL", "0xc0086b1bU" in venc_c and "hantrovcmd_ctx_power_get" in venc_c,
        "0xc0086b1b + deferred power_get preserved")
    rec("VENC_0017_CHRDEV_CLASS", 'class_create("xring_venc_cls")' in venc_c, "xring_venc_cls present")
    rec("VENC_0018_EXT_INT_GATE", "dev->intr_gate_mask | dev->abn_irq_mask" in venc_c, "0018 IRQ gate present")

    venc_pm = (repo / "xring-modules/drivers/video/venc/venc_power_manager.c").read_text(encoding="utf-8")
    rec("VENC_0006_NULL_VCMDMGR_TEARDOWN",
        "early probe rollback" in venc_pm and "mutex_unlock(&pm->pm_lock);" in venc_pm,
        "0006 + 0001 mutex_unlock preserved")

    if base_ref:
        diff_names = subprocess.check_output(
            ["git", "-C", str(repo), "diff", "--name-only", base_ref], text=True
        ).splitlines()
        dp_power_touched = any("dp_power" in p or "dsi_" in p or "hss1" in p for p in diff_names)
        rec("DP_POWER_DSI_HSS1_UNTOUCHED", not dp_power_touched, f"dp_power/dsi/hss1_touched={dp_power_touched}")
        forbidden = [p for p in diff_names if p.startswith((
            "xring-modules/drivers/camera/", "xring-modules/drivers/sensorhub/",
            "xring-modules/drivers/audio/", "xring-modules/drivers/pci/",
            "xring-modules/drivers/connectivity/wlan/", "xring-modules/drivers/ddr",
            "xiaomi-modules/mca/",
        )) or p == "scripts/build_k65b_b1_batch_618.py"]
        rec("SCOPE_PATH_DISJOINT", not forbidden, f"forbidden={forbidden}")
    return checks


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", default=str(Path(__file__).resolve().parents[2]))
    ap.add_argument("--tmp-dir", required=True)
    ap.add_argument("--clang", default="clang")
    ap.add_argument("--unpatched-git-ref", default="")
    ap.add_argument("--json-out", default="")
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    tmp = Path(args.tmp_dir).resolve()
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)

    helper = load_helper(repo)
    suites = [
        ("vdec_56b_abi", "test_fix_r8_r5_vdec_abi.c", prepare_vdec, "VDEC_56B_ABI_SUITE_PASS"),
        ("venc_64b_abi", "test_fix_r8_r5_venc_abi.c", prepare_venc, "VENC_64B_ABI_SUITE_PASS"),
        ("dp_panel_caps", "test_fix_r8_r5_dp_panel.c", prepare_dp, "DP_PANEL_CAPS_SUITE_PASS"),
    ]

    results: list[dict[str, Any]] = []
    pass_cnt = 0
    fail_cnt = 0

    for sname, cname, prep_fn, marker in suites:
        inc_dir = tmp / "patched" / sname
        inc_dir.mkdir(parents=True)
        prep_fn(helper, repo, inc_dir, None)
        for mname, flags in MODES:
            bin_p = inc_dir / f"{sname}_{mname}"
            rc, out, dt = compile_and_run(clang := args.clang, repo / "tests/host" / cname,
                                          inc_dir, repo, bin_p, flags)
            ok = (rc == 0) and (marker in out)
            if ok:
                pass_cnt += 1
            else:
                fail_cnt += 1
            first_ln = out.splitlines()[-1] if out else ""
            print(f"[POS] {sname:15s} {mname:22s} -> {'PASS' if ok else 'FAIL'} (rc={rc}, {dt:.2f}s) {first_ln}")
            if not ok:
                print(out[-2000:])
            results.append({"kind": "POS", "suite": sname, "mode": mname, "rc": rc,
                            "elapsed_s": dt, "passed": ok, "output": out[-2000:]})

    inv_checks = check_source_invariants(repo, args.unpatched_git_ref or None)
    for c in inv_checks:
        if c["passed"]:
            pass_cnt += 1
        else:
            fail_cnt += 1

    neg_results: list[dict[str, Any]] = []
    if args.unpatched_git_ref:
        inc_dp = tmp / "unpatched" / "dp_panel_caps"
        inc_dp.mkdir(parents=True)
        prepare_dp(helper, repo, inc_dp, args.unpatched_git_ref)
        rc, out, dt = compile_and_run(args.clang, repo / "tests/host/test_fix_r8_r5_dp_panel.c",
                                      inc_dp, repo, inc_dp / "dp_neg", MODES[0][1])
        expected_tags = ("DP_FEC_EIO_NONFATAL", "DP_DSC_EIO_NONFATAL",
                         "DP_DPRX_EIO_NONFATAL", "DP_ALL_OPT_FAIL_STILL_ALLOWS_HPD")
        ok_neg = (rc == EXPECTED_MUTATION_RC) and ("DP_PANEL_CAPS_FAILED failures=4" in out) and \
                 all(f"[FAIL] {t}" in out for t in expected_tags)
        if ok_neg:
            pass_cnt += 1
        else:
            fail_cnt += 1
        print(f"[NEG] {'dp_panel_caps':15s} {'clang_normal':22s} -> {'PASS' if ok_neg else 'FAIL'} (rc={rc}, {dt:.2f}s)")
        neg_results.append({"suite": "dp_panel_caps", "ref": args.unpatched_git_ref, "rc": rc,
                            "passed": ok_neg, "output": out[-1000:]})

        # Unpatched VDEC/VENC baseline proof: f86eb4d lacks exchange_parameter_os4 and has broken AXIFEFlush / core_id>0 before cmdbuf_linked==0
        vdec_old = helper.load_source(repo, "xring-modules/drivers/video/vdec/hantro_vcmd.c", args.unpatched_git_ref)
        rel_old = helper.extract_function(vdec_old, "release_cmdbuf", required=True)
        ok_vdec_neg = ("exchange_parameter_os4" not in vdec_old and
                       "dev->intr_gate_mask | dev->abn_irq_mask" not in vdec_old and
                       rel_old.find("obj->core_id > 0") < rel_old.find("obj->cmdbuf_linked == 0"))
        venc_old = helper.load_source(repo, "xring-modules/drivers/video/venc/vcx_vcmd_driver.c", args.unpatched_git_ref)
        ax_old = helper.load_source(repo, "xring-modules/drivers/video/venc/vcx_axife.c", args.unpatched_git_ref)
        ok_venc_neg = ("exchange_parameter_os4" not in venc_old and
                       "xring_venc_cls" not in venc_old and
                       "dev->intr_gate_mask | dev->abn_irq_mask" not in venc_old and
                       "!(ioread32(((void __iomem *)(hwregs + AXI_REG0_SW_HWCFG)))) >> 31" in ax_old)
        for tag, okv in (("vdec_56b_unpatched_absent", ok_vdec_neg), ("venc_64b_unpatched_absent", ok_venc_neg)):
            if okv:
                pass_cnt += 1
            else:
                fail_cnt += 1
            print(f"[NEG] {tag:38s} -> {'PASS' if okv else 'FAIL'}")
            neg_results.append({"suite": tag, "ref": args.unpatched_git_ref, "passed": okv})

    overall = "PASS" if fail_cnt == 0 else "FAIL"
    print(f"OVERALL={overall} pass={pass_cnt} fail={fail_cnt}")
    summary = {"overall": overall, "pass": pass_cnt, "fail": fail_cnt,
               "results": results, "invariants": inv_checks, "negative": neg_results}
    if args.json_out:
        jp = Path(args.json_out)
        jp.parent.mkdir(parents=True, exist_ok=True)
        jp.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0 if fail_cnt == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
