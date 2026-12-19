#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Unified 3-mode host real-source test & strict negative-mutation runner for:
  FIX-61867-R8-CLOSURE-ALL10-MODULES-20261216

Extracts verbatim C functions from the patched working tree (and from the
pre-closure R8 0011 baseline git ref for strict negative mutation), compiles
and runs under:
  1. clang_normal          (-O2 -g -Wall -Wextra -Werror -pthread)
  2. clang_asan_ubsan_lsan (-O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined,leak -fno-sanitize-recover=all -pthread)
  3. clang_tsan            (-O1 -g -Wall -Wextra -Werror -fsanitize=thread -fno-sanitize-recover=all -pthread)
Also checks 0020 A1 build-macro restoration (xr_cpuidle + xrse) on patched vs baseline.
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

sys.dont_write_bytecode = True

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
    pattern = re.compile(
        rf"^[ \t]*(?:static[ \t]+|inline[ \t]+|__init[ \t]+|__maybe_unused[ \t]+|noinline[ \t]+)*"
        rf"(?:[A-Za-z_][A-Za-z0-9_*\s]*?[ \t*])?{re.escape(func_name)}[ \t]*\(",
        re.MULTILINE,
    )
    for m in pattern.finditer(src):
        pos = m.start()
        i = src.find("(", m.end() - 1)
        if i < 0:
            continue
        paren = 0
        in_str = in_chr = in_line_cmt = in_blk_cmt = False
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


def make_static(fn: str) -> str:
    s = fn.lstrip()
    if s.startswith("static "):
        return fn
    return "static " + fn


def write_extracted_incs(repo_root: Path, out_dir: Path, git_ref: Optional[str]) -> List[str]:
    extra_defs: List[str] = []

    # 0012 wwan_gpio_pwrctl
    c_src = load_source(repo_root, "xring-modules/drivers/modem/mediatek/wwan/pwrctl/common/mtk_pwrctl_common.c", git_ref)
    d_src = load_source(repo_root, "xring-modules/drivers/modem/mediatek/wwan/pwrctl/device/mtk_pwrctl_device.c", git_ref)
    wwan_parts = ["/* Verbatim extracted from mtk_pwrctl_common.c & mtk_pwrctl_device.c */"]
    if "struct gpio_desc *mtk_pwrctl_gpio_request" not in c_src:
        extra_defs.append("-DR8C_WWAN_LEGACY_INT_GPIO=1")
    for fn_name in ("mtk_pwrctl_gpio_request", "mtk_pwrctl_irq_request", "mtk_pwrctl_irq_free"):
        wwan_parts.append(make_static(extract_function(c_src, fn_name)))
    for fn_name in ("mtk_pwrctl_gpio_set_value", "mtk_pwrctl_gpio_get_value"):
        fn = extract_function(d_src, fn_name, required=False)
        if fn:
            wwan_parts.append(fn)
    for fn_name in (
        "mtk_pwrctl_gpio_debounce",
        "mtk_pwrctl_dev_gpio_init",
        "mtk_pwrctl_dev_gpio_uninit",
        "mtk_pwrctl_dev_param_init",
        "mtk_power_irq_register",
        "mtk_power_irq_unregister",
    ):
        wwan_parts.append(make_static(extract_function(d_src, fn_name)))
    (out_dir / "r8c_wwan_extracted.inc").write_text("\n\n".join(wwan_parts) + "\n", encoding="utf-8")

    # 0013 xring_smmu
    smmu_src = load_source(repo_root, "xring-modules/drivers/smmu/xring_smmuv3.c", git_ref)
    (out_dir / "r8c_smmu_extracted.inc").write_text(
        extract_function(smmu_src, "arm_smmu_domain_alloc_paging") + "\n", encoding="utf-8"
    )

    # 0014 xr_regulator
    reg_src = load_source(repo_root, "xring-modules/drivers/regulator/xr_pmic_regulator.c", git_ref)
    reg_parts = [
        extract_function(reg_src, "pmic_regulator_is_enabled"),
        extract_function(reg_src, "pmic_regulator_enable"),
    ]
    (out_dir / "r8c_regulator_extracted.inc").write_text("\n\n".join(reg_parts) + "\n", encoding="utf-8")

    # 0015 xr-pmic-spmi
    spmi_src = load_source(repo_root, "xring-modules/drivers/pmic/xr-pmic-spmi.c", git_ref)
    spmi_parts: List[str] = []
    for fn_name in (
        "spmi_sec_reg_data0",
        "reg_ffa_write",
        "reg_ffa_read",
        "reg_ffa_bulk_read",
        "reg_ffa_bulk_write",
        "xr_pmic_reg_read",
        "xr_pmic_reg_write",
        "xr_pmic_reg_bulk_read",
        "xr_pmic_reg_bulk_write",
    ):
        req = fn_name not in ("spmi_sec_reg_data0", "reg_ffa_bulk_read", "reg_ffa_bulk_write")
        fn = extract_function(spmi_src, fn_name, required=req)
        if fn:
            spmi_parts.append(make_static(fn))
    (out_dir / "r8c_spmi_extracted.inc").write_text("\n\n".join(spmi_parts) + "\n", encoding="utf-8")

    # 0016 xring_audio_asoc
    aud_dev = load_source(repo_root, "xring-modules/drivers/audio/common/fk-audif-dev.c", git_ref)
    aud_proc = load_source(repo_root, "xring-modules/drivers/audio/acore/fk-acore-process.c", git_ref)
    aud_parts: List[str] = []
    for fn_name in ("audif_clk_status_read", "xr_audif_init", "xr_audif_exit"):
        aud_parts.append(make_static(extract_function(aud_dev, fn_name)))
    for fn_name in (
        "fk_acore_process_startup",
        "fk_acore_process_start",
        "fk_acore_process_stop",
        "fk_acore_playback_buf_put",
        "fk_acore_capture_buf_put",
        "fk_acore_create_data_proc",
        "fk_acore_destroy_data_proc",
    ):
        aud_parts.append(make_static(extract_function(aud_proc, fn_name)))
    (out_dir / "r8c_audio_extracted.inc").write_text("\n\n".join(aud_parts) + "\n", encoding="utf-8")

    # 0017 shub_boot
    shub_src = load_source(repo_root, "xring-modules/drivers/sensorhub/boot/shub_boot_drv.c", git_ref)
    shub_parts: List[str] = []
    for fn_name in ("notifier_blank_unblank_callcack", "shub_boot_atomic_firq_cb", "shub_boot_probe", "shub_boot_remove"):
        req = fn_name in ("shub_boot_probe", "shub_boot_remove")
        fn = extract_function(shub_src, fn_name, required=req)
        if fn:
            shub_parts.append(make_static(fn))
    (out_dir / "r8c_shub_extracted.inc").write_text("\n\n".join(shub_parts) + "\n", encoding="utf-8")

    # 0018 wlan_6639
    wlan_src = load_source(repo_root, "xring-modules/drivers/connectivity/wlan/core/gen4m/os/linux/plat/f1/plat_priv.c", git_ref)
    wlan_parts = [make_static(extract_function(wlan_src, "f1_kalCheckBoostCpuMargin"))]
    fn_bcp = extract_function(wlan_src, "f1_kalBoostCpuPolicy", required=False)
    if fn_bcp:
        wlan_parts.append(make_static(fn_bcp))
        wlan_parts.append(make_static(extract_function(wlan_src, "kalBoostCpuPolicy")))
    else:
        # Unpatched baseline falls back to the 8-byte __weak stub in gl_kal.c
        wlan_parts.append("static int32_t kalBoostCpuPolicy(struct ADAPTER *prAdapter) { (void)prAdapter; return 0; }")
    (out_dir / "r8c_wlan_extracted.inc").write_text("\n\n".join(wlan_parts) + "\n", encoding="utf-8")

    # 0019 xring_mpam
    hw_src = load_source(repo_root, "xring-modules/drivers/cpu_sched/mpam/src/mpam_hw_operator.c", git_ref)
    mgr_src = load_source(repo_root, "xring-modules/drivers/cpu_sched/mpam/src/mpam_partid_map_mgr.c", git_ref)
    ui_src = load_source(repo_root, "xring-modules/drivers/cpu_sched/mpam/src/mpam_user_interface.c", git_ref)
    mpam_parts: List[str] = []
    for src_txt, fn_name, stub in (
        (hw_src, "mpam_get_partid_cpor_config", "static int mpam_get_partid_cpor_config(struct mpam_msc *m, u16 p, u32 *r) { (void)m; (void)p; (void)r; return -EOPNOTSUPP; }"),
        (hw_src, "mpam_get_partid_mbw_config", "static int mpam_get_partid_mbw_config(struct mpam_msc *m, u16 p, u32 *r) { (void)m; (void)p; (void)r; return -EOPNOTSUPP; }"),
        (mgr_src, "mpam_set_qos_enable", "static int mpam_set_qos_enable(bool e) { (void)e; return -EOPNOTSUPP; }"),
        (mgr_src, "mpam_get_qos_enable", "static bool mpam_get_qos_enable(void) { return false; }"),
        (mgr_src, "mpam_set_high_qos_partid", "static int mpam_set_high_qos_partid(u16 p) { (void)p; return -EOPNOTSUPP; }"),
        (mgr_src, "mpam_get_high_qos_partid", "static u16 mpam_get_high_qos_partid(void) { return 0; }"),
        (ui_src, "mpam_partids_show", "static ssize_t mpam_partids_show(struct device *d, struct device_attribute *a, char *b) { (void)d; (void)a; (void)b; return -EOPNOTSUPP; }"),
        (ui_src, "mpam_qos_enable_show", "static ssize_t mpam_qos_enable_show(struct kobject *k, struct kobj_attribute *a, char *b) { (void)k; (void)a; (void)b; return -EOPNOTSUPP; }"),
        (ui_src, "mpam_qos_enable_store", "static ssize_t mpam_qos_enable_store(struct kobject *k, struct kobj_attribute *a, const char *b, size_t c) { (void)k; (void)a; (void)b; (void)c; return -EOPNOTSUPP; }"),
        (ui_src, "mpam_high_qos_partid_show", "static ssize_t mpam_high_qos_partid_show(struct kobject *k, struct kobj_attribute *a, char *b) { (void)k; (void)a; (void)b; return -EOPNOTSUPP; }"),
        (ui_src, "mpam_high_qos_partid_store", "static ssize_t mpam_high_qos_partid_store(struct kobject *k, struct kobj_attribute *a, const char *b, size_t c) { (void)k; (void)a; (void)b; (void)c; return -EOPNOTSUPP; }"),
    ):
        fn = extract_function(src_txt, fn_name, required=False)
        mpam_parts.append(make_static(fn) if fn else stub)
    (out_dir / "r8c_mpam_extracted.inc").write_text("\n\n".join(mpam_parts) + "\n", encoding="utf-8")

    return extra_defs


def check_0020_macros(repo_root: Path, git_ref: Optional[str]) -> Dict[str, bool]:
    kmi6_src = load_source(repo_root, "scripts/build_all_61867_kmi6.py", git_ref)
    k6_src = load_source(repo_root, "scripts/build_k6_batch_618.py", git_ref)
    lpis_src = load_source(repo_root, "platform/O1/lpis_actrl.h", git_ref)
    cpuidle_not_excluded = 'VENDOR_AC_K3_EXCLUDE_UNITS = frozenset()' in kmi6_src
    cpuidle_has_walt = bool(re.search(r'"xr_cpuidle"[^\n]*CONFIG_XRING_SCHED_WALT=m', kmi6_src))
    xrse_has_macro = (
        '-DCONFIG_XRING_XRSE_BOOT_RETRY_RECORD=1' in k6_src
        and '-DCONFIG_MIEV_MODULE=1' in k6_src
        and '"CONFIG_XRING_XRSE_BOOT_RETRY_RECORD=y"' in k6_src
        and bool(re.search(r'#define\s+LPIS_ACTRL_SC_RSV_NS_20\s+0x07d0\b', lpis_src))
    )
    return {
        "R8C_CPUIDLE_WALT_MACRO": cpuidle_not_excluded and cpuidle_has_walt,
        "R8C_XRSE_RETRY_MACRO": xrse_has_macro,
    }


MODES = [
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-unused-variable", "-Werror", "-pthread"], {}),
    (
        "clang_asan_ubsan_lsan",
        [
            "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-unused-variable", "-Werror",
            "-fsanitize=address,undefined,leak", "-fno-sanitize-recover=all", "-pthread",
        ],
        {
            "ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1:abort_on_error=0",
            "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1",
        },
    ),
    (
        "clang_tsan",
        [
            "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-unused-variable", "-Werror",
            "-fsanitize=thread", "-fno-sanitize-recover=all", "-pthread",
        ],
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
    ap = argparse.ArgumentParser(description="Run R8 closure all-10 3-mode real-source tests & negative mutation")
    ap.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--tmp-dir", type=Path, required=True, help="NVMe scratch directory (never /tmp or /dev/shm)")
    ap.add_argument("--clang", default=shutil.which("clang") or "clang")
    ap.add_argument("--unpatched-git-ref", required=True, help="Pre-closure R8 0011 git ref for strict negative mutation")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    tmp_str = str(args.tmp_dir.resolve())
    if tmp_str.startswith(("/tmp/", "/dev/shm/")) or tmp_str in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to write scratch files to RAM disk (/tmp or /dev/shm).")

    repo_root = args.repo_root.resolve()
    work_dir = (args.tmp_dir / "host_r8_closure_all10_work").resolve()
    if work_dir.exists():
        shutil.rmtree(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)

    summary = {
        "runner": "run_fix_61867_r8_closure_tests.py",
        "unpatched_git_ref": args.unpatched_git_ref,
        "positive_runs": [],
        "negative_mutations": [],
        "macro_checks": {},
        "counts": {"pass": 0, "fail": 0, "skip": 0},
        "overall": "PENDING",
    }
    all_ok = True
    c_src = repo_root / "tests/host/test_fix_r8_closure_all10.c"

    # 1. Positive 3-mode runs on patched tree
    pos_dir = work_dir / "patched"
    pos_dir.mkdir(parents=True, exist_ok=True)
    pos_defs = write_extracted_incs(repo_root, pos_dir, None)
    for mode_name, cflags, extra_env in MODES:
        bin_path = pos_dir / f"r8_closure_{mode_name}"
        rc, out, err, dur = compile_and_run(args.clang, c_src, pos_dir, bin_path, cflags + pos_defs, extra_env)
        passed = (rc == 0) and ("R8_CLOSURE_ALL10_SUITE_PASS fd_delta=0" in out)
        rec = {
            "suite": "r8_closure_all10",
            "mode": mode_name,
            "status": "PASS" if passed else "FAIL",
            "returncode": rc,
            "duration_sec": round(dur, 3),
            "stdout_line": out.strip().splitlines()[-1] if out.strip() else "",
            "stderr_tail": err.strip().splitlines()[-10:] if err.strip() else [],
        }
        summary["positive_runs"].append(rec)
        summary["counts"]["pass" if passed else "fail"] += 1
        print(f"[POS] r8_closure_all10 {mode_name:22s} -> {rec['status']} (rc={rc}, {dur:.2f}s) {rec['stdout_line']}")
        if not passed:
            all_ok = False
            if err:
                print(err, file=sys.stderr)

    # 2. Strict negative mutation against unpatched R8 0011 baseline
    mut_dir = work_dir / "unpatched_mutation"
    mut_dir.mkdir(parents=True, exist_ok=True)
    mut_defs = write_extracted_incs(repo_root, mut_dir, args.unpatched_git_ref)
    mut_cflags = ["-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable", "-pthread"] + mut_defs
    bin_path = mut_dir / "r8_closure_mut"
    rc, out, err, dur = compile_and_run(args.clang, c_src, mut_dir, bin_path, mut_cflags, {})
    hit_tags = sorted(set(re.findall(r"^\[FAIL\]\s+([A-Z0-9_]+):", err, flags=re.MULTILINE)))
    expected_tags = [
        "R8C_WWAN_GPIO_DIR_INIT",
        "R8C_WWAN_PMIC_EN_TOGGLE",
        "R8C_WWAN_IRQ_WORK_LIFECYCLE",
        "R8C_WWAN_IRQ_SYMMETRIC_FREE",
        "R8C_SMMU_PGSIZE_BITMAP_INIT",
        "R8C_REGULATOR_IDEMPOTENT_ENABLE",
        "R8C_REGULATOR_ABORT_ENABLE_SEC",
        "R8C_REGULATOR_ABORT_ENABLE_NONSEC",
        "R8C_REGULATOR_ULLDO5_GUARD",
        "R8C_SPMI_DATA0_SLAVE_ID",
        "R8C_SPMI_FID_NONZERO_REJECT",
        "R8C_SPMI_BULK_FFA_WRITE",
        "R8C_SPMI_BULK_FFA_READ",
        "R8C_AUDIO_NO_DUP_DRIVER",
        "R8C_AUDIO_HW_SOC_BRIDGE",
        "R8C_SHUB_PROBE_RETRY_AND_CLEANUP",
        "R8C_SHUB_BLANK_UNBLANK_ASYNC",
        "R8C_SHUB_FIRQ_CALLBACK",
        "R8C_WLAN_BCP_LOCK_STABLE",
        "R8C_WLAN_BCP_STEP_DOWN",
        "R8C_MPAM_RO_CPBM_READBACK",
        "R8C_MPAM_RO_MBW_READBACK",
        "R8C_MPAM_PARTIDS_SHOW",
        "R8C_MPAM_QOS_ENABLE_RW",
        "R8C_MPAM_HIGH_QOS_PARTID_RW",
    ]
    missing_tags = [t for t in expected_tags if t not in hit_tags]
    has_fail_summary = "R8_CLOSURE_ALL10_SUITE_FAILED failures=" in out
    passed = (rc == EXPECTED_MUTATION_RC) and has_fail_summary and (len(missing_tags) == 0)
    rec = {
        "suite": "r8_closure_all10",
        "baseline_ref": args.unpatched_git_ref,
        "status": "PASS" if passed else "FAIL",
        "returncode": rc,
        "expected_returncode": EXPECTED_MUTATION_RC,
        "has_fail_summary": has_fail_summary,
        "hit_tags": hit_tags,
        "expected_tags": expected_tags,
        "missing_tags": missing_tags,
        "duration_sec": round(dur, 3),
        "stdout_line": out.strip().splitlines()[-1] if out.strip() else "",
    }
    summary["negative_mutations"].append(rec)
    summary["counts"]["pass" if passed else "fail"] += 1
    print(
        f"[MUT] r8_closure_all10 vs {args.unpatched_git_ref[:10]} -> {rec['status']} "
        f"(rc={rc}/42, hits={len(hit_tags)}, missing={len(missing_tags)}, {dur:.2f}s)"
    )
    if not passed:
        all_ok = False
        print(f"  missing_tags={missing_tags}\n  out={out}\n  err={err}", file=sys.stderr)

    # 3. 0020 A1 macro checks (positive on patched, negative on unpatched)
    m_pos = check_0020_macros(repo_root, None)
    m_mut = check_0020_macros(repo_root, args.unpatched_git_ref)
    macro_ok = all(m_pos.values()) and not any(m_mut.values())
    summary["macro_checks"] = {"patched": m_pos, "unpatched": m_mut, "status": "PASS" if macro_ok else "FAIL"}
    summary["counts"]["pass" if macro_ok else "fail"] += 1
    print(f"[MAC] 0020 xr_cpuidle+xrse macros -> {summary['macro_checks']['status']} (pos={m_pos}, mut={m_mut})")
    if not macro_ok:
        all_ok = False

    summary["overall"] = "PASS" if all_ok else "FAIL"
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    print(
        f"=== R8 CLOSURE ALL-10 HOST 3-MODE SUMMARY: overall={summary['overall']} "
        f"pass={summary['counts']['pass']} fail={summary['counts']['fail']} skip={summary['counts']['skip']} ==="
    )
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
