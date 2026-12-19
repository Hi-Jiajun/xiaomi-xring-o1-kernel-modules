#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Unified 3-mode verbatim real-source host test & static invariant runner for
FIX-61867-R8-R6-KMODS-CRST-POWER-20261217 (bq27z561, sc8581, xrse, gic_routing, xr_firq).

Modes:
  1. clang_normal          (-O2 -g -Wall -Wextra -Werror -pthread)
  2. clang_asan_ubsan_lsan (-O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined,leak -fno-sanitize-recover=all -pthread)
  3. clang_tsan            (-O1 -g -Wall -Wextra -Werror -fsanitize=thread -fno-sanitize-recover=all -pthread)

Also checks strict static source invariants on the patched tree vs base commit
f86eb4d4dc26604df5b0f7a9e6fc17444d3b685f.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True

BQ_C = "xiaomi-modules/mca/mca_hardware_ic/fuelgauge_ic/bq27z561/bq27z561.c"
BQ_H = "xiaomi-modules/mca/mca_hardware_ic/fuelgauge_ic/bq27z561/inc/bq27z561.h"
SC_C = "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8581/sc8581.c"
SC_H = "xiaomi-modules/mca/mca_hardware_ic/charge_pump_ic/sc8581/inc/sc8581.h"
XRSE_C = "xring-modules/drivers/xrse/secboot/xrse_secboot_ca.c"
GIC_C = "xring-modules/drivers/cpu_sched/gic_routing/gic_routing.c"
FIRQ_C = "xring-modules/drivers/sensorhub/firq/firq.c"

MODES = [
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-pthread"]),
    (
        "clang_asan_ubsan_lsan",
        ["-O1", "-g", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=address,undefined,leak", "-fno-sanitize-recover=all", "-pthread"],
    ),
    (
        "clang_tsan",
        ["-O1", "-g", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=thread", "-fno-sanitize-recover=all", "-pthread"],
    ),
]


def load_source(repo: Path, rel: str, git_ref: str | None = None) -> str:
    if git_ref is None:
        return (repo / rel).read_text(encoding="utf-8", errors="replace")
    return subprocess.check_output(
        ["git", "-C", str(repo), "show", f"{git_ref}:{rel}"],
        text=True,
    )


def extract_function(src: str, func_name: str, required: bool = True) -> str:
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
        in_str = in_chr = in_lc = in_bc = False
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
                elif ch == "(":
                    paren += 1
                elif ch == ")":
                    paren -= 1
                    if paren == 0:
                        i += 1
                        break
            i += 1
        j = i
        while j < len(src) and src[j] in " \t\r\n":
            j += 1
        if j >= len(src) or src[j] != "{":
            continue
        brace = 0
        k = j
        in_str = in_chr = in_lc = in_bc = False
        while k < len(src):
            ch = src[k]
            nxt = src[k + 1] if k + 1 < len(src) else ""
            if in_lc:
                if ch == "\n":
                    in_lc = False
            elif in_bc:
                if ch == "*" and nxt == "/":
                    in_bc = False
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
                    in_lc = True
                    k += 1
                elif ch == "/" and nxt == "*":
                    in_bc = True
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
                        return src[pos : k + 1] + "\n"
            k += 1
    if required:
        raise RuntimeError(f"Function {func_name!r} not found")
    return ""


def write_extracted(repo: Path, inc_dir: Path, git_ref: str | None = None) -> None:
    bq_src = load_source(repo, BQ_C, git_ref)
    bq_fns = [
        "checksum", "fg_write_byte", "fg_read_byte", "fg_read_word", "fg_write_word",
        "fg_write_block", "fg_read_block", "fg_write_read_block",
        "fg_mac_read_block", "fg_mac_read_block_strict", "fg_mac_write_block",
        "fg_read_i2c_block_data", "fg_sha256_auth", "set_verify_digest", "bq_fg_shutdown",
    ]
    (inc_dir / "bq_extracted.inc").write_text(
        "\n".join(extract_function(bq_src, fn) for fn in bq_fns), encoding="utf-8"
    )

    sc_src = load_source(repo, SC_C, git_ref)
    sc_fns = [
        "cp_read_word", "cp_read_byte", "cp_write_byte", "cp_read_i2c_block_data",
        "cp_update_bits", "sc8581_get_int_stat", "sc8581_irq_handler", "sc8581_shutdown",
    ]
    (inc_dir / "sc_extracted.inc").write_text(
        "\n".join(extract_function(sc_src, fn) for fn in sc_fns), encoding="utf-8"
    )

    xrse_src = load_source(repo, XRSE_C, git_ref)
    if git_ref is None:
        xrse_fns = [
            "alloc_pages_exact_zeroed", "free_pages_exact_align",
            "secboot_alloc_shared_mem", "secboot_free_shared_mem", "xrse_secboot_verify_core",
        ]
        (inc_dir / "xrse_extracted.inc").write_text(
            "\n".join(extract_function(xrse_src, fn) for fn in xrse_fns), encoding="utf-8"
        )

    gic_src = load_source(repo, GIC_C, git_ref)
    (inc_dir / "gic_extracted.inc").write_text(
        extract_function(gic_src, "store_cpu_class"), encoding="utf-8"
    )

    firq_src = load_source(repo, FIRQ_C, git_ref)
    (inc_dir / "firq_extracted.inc").write_text(
        extract_function(firq_src, "firq_dev_init"), encoding="utf-8"
    )


def run_static_invariants(repo: Path, git_ref: str | None = None) -> dict[str, bool]:
    bq_c = load_source(repo, BQ_C, git_ref)
    bq_h = load_source(repo, BQ_H, git_ref)
    sc_c = load_source(repo, SC_C, git_ref)
    sc_h = load_source(repo, SC_H, git_ref)
    xrse_c = load_source(repo, XRSE_C, git_ref)
    gic_c = load_source(repo, GIC_C, git_ref)
    firq_c = load_source(repo, FIRQ_C, git_ref)

    sc_isr = extract_function(sc_c, "sc8581_int_isr")
    sc_shut = extract_function(sc_c, "sc8581_shutdown")
    sc_probe = extract_function(sc_c, "sc8581_probe")
    bq_shut = extract_function(bq_c, "bq_fg_shutdown")
    bq_auth = extract_function(bq_c, "fg_sha256_auth")
    gic_store = extract_function(gic_c, "store_cpu_class")
    firq_init = extract_function(firq_c, "firq_dev_init")

    p_adc = sc_shut.find("cp_enable_adc(bq, false)")
    p_flag = sc_shut.find("bq->shutdown = true")
    p_gpio = sc_shut.find("gpio_direction_output(bq->nlpm_gpio, 0)")

    p_minit = sc_probe.find("mutex_init(&bq->i2c_rw_lock)")
    p_cdata = sc_probe.find("i2c_set_clientdata(client, bq)")

    return {
        "BQ_STRUCT_FIELD": "bool shutdown_mode;" in bq_h,
        "BQ_SHUTDOWN_LOCK_I2C_RW": "mutex_lock(&bq->i2c_rw_lock)" in bq_shut and "bq->shutdown_mode = true" in bq_shut,
        "BQ_SHUTDOWN_NO_DATA_LOCK": "data_lock" not in bq_shut.replace("data_lock at +0x80", "").replace("data_lock ->", ""),
        "BQ_AUTH_PRE_POST_DELAY_MSG": (
            '"batt_auth blocked by shutdown\\n"' in bq_auth
            and '"batt_auth blocked by shutdown after delay\\n"' in bq_auth
            and "fg_log_err_ratelimited" in bq_auth
        ),
        "BQ_NO_ATOMIC_CTX": not re.search(r"\b(request_irq|spin_lock|tasklet_|hrtimer_)", bq_c),
        "SC_STRUCT_FIELDS": "bool shutdown;" in sc_h and "struct mutex i2c_rw_lock;" in sc_h,
        "SC_ISR_NO_I2C_NO_MUTEX": not re.search(r"\b(cp_read|cp_write|i2c_smbus|mutex_lock)", sc_isr),
        "SC_IRQ_HANDLER_DELAYED_WORK": "INIT_DELAYED_WORK(&bq->irq_handle_work, sc8581_irq_handler)" in sc_probe,
        "SC_NO_SPINLOCK": not re.search(r"\bspin_lock", sc_c),
        "SC_PROBE_MUTEX_BEFORE_CLIENTDATA": 0 <= p_minit < p_cdata,
        "SC_SHUTDOWN_ADC_THEN_FENCE_THEN_NLPM": 0 <= p_adc < p_flag < p_gpio,
        "XRSE_NO_KZALLOC_KFREE": not re.search(r"\b(kzalloc|kzalloc_page_align|kfree)\s*\(", xrse_c),
        "XRSE_USES_ALLOC_FREE_PAGES_EXACT": (
            "alloc_pages_exact(PAGE_ALIGN(size), flags | __GFP_ZERO)" in xrse_c
            and "free_pages_exact(ptr, PAGE_ALIGN(size))" in xrse_c
        ),
        "GIC_CPUS_LOCK_OUTSIDE_SPIN": (
            0 <= gic_store.find("cpus_read_lock();") < gic_store.find("spin_lock_irqsave(&gic_class_lock, flags);")
            and 0 <= gic_store.find("spin_unlock_irqrestore(&gic_class_lock, flags);") < gic_store.find("cpus_read_unlock();")
        ),
        "FIRQ_LOCAL_CH_NUM_CHECK": (
            "const int ch_num = g_firq_dev_chans->channel_num;" in firq_init
            and "if (ch_num <= 0 || ch_num > FIRQ_MAX_CHANNELS)" in firq_init
        ),
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", default=str(Path(__file__).resolve().parents[2]))
    ap.add_argument("--work-dir", default="")
    ap.add_argument("--json-out", default="")
    ap.add_argument("--base-ref", default="f86eb4d4dc26604df5b0f7a9e6fc17444d3b685f")
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    harness = repo / "tests/host/test_fix_r8_r6_crst_power.c"
    clang = shutil.which("clang")
    if not clang:
        raise SystemExit("clang not found on PATH")

    own_tmp = False
    if args.work_dir:
        work = Path(args.work_dir).resolve()
        work.mkdir(parents=True, exist_ok=True)
    else:
        work = Path(tempfile.mkdtemp(prefix="r8_r6_host_ut_"))
        own_tmp = True

    try:
        inc_pat = work / "inc_patched"
        inc_pat.mkdir(parents=True, exist_ok=True)
        write_extracted(repo, inc_pat, None)

        results: dict[str, object] = {"modes": [], "negative_mutations": [], "static": {}}
        modules = [
            ("bq27z561", "TEST_MOD_BQ"),
            ("sc8581", "TEST_MOD_SC"),
            ("xrse", "TEST_MOD_XRSE"),
            ("gic_routing", "TEST_MOD_GIC"),
            ("xr_firq", "TEST_MOD_FIRQ"),
        ]
        all_ok = True
        for mod_name, macro in modules:
            for mode_name, flags in MODES:
                t0 = time.monotonic()
                exe = work / f"ut_{mod_name}_{mode_name}"
                cc = subprocess.run(
                    [clang, f"-D{macro}=1", f"-I{inc_pat}", *flags, str(harness), "-o", str(exe)],
                    capture_output=True, text=True,
                )
                if cc.returncode != 0:
                    all_ok = False
                    rec = {"module": mod_name, "mode": mode_name, "ok": False, "stage": "compile", "stderr": cc.stderr[-2000:]}
                    results["modes"].append(rec)
                    print(f"[FAIL] {mod_name}/{mode_name} compile:\n{cc.stderr[-1000:]}", file=sys.stderr)
                    continue
                env = dict(os.environ)
                env["TSAN_OPTIONS"] = "halt_on_error=1:second_deadlock_stack=1"
                env["ASAN_OPTIONS"] = "detect_leaks=1:halt_on_error=1"
                env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
                rr = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=60)
                dt = round(time.monotonic() - t0, 2)
                ok = rr.returncode == 0
                if not ok:
                    all_ok = False
                line = rr.stdout.strip().splitlines()[-1] if rr.stdout.strip() else ""
                results["modes"].append({
                    "module": mod_name, "mode": mode_name, "ok": ok, "rc": rr.returncode,
                    "elapsed_sec": dt, "stdout": line, "stderr": rr.stderr[-1000:] if not ok else "",
                })
                tag = "PASS" if ok else "FAIL"
                print(f"[{tag}] {mod_name:11s} / {mode_name:22s} ({dt:4.2f}s) {line}")
                if not ok and rr.stderr:
                    print(rr.stderr[-1000:], file=sys.stderr)

        # Negative runtime mutations against base_ref for the 4 compile-compatible modules
        inc_base = work / "inc_base"
        inc_base.mkdir(parents=True, exist_ok=True)
        write_extracted(repo, inc_base, args.base_ref)
        for mod_name, macro in [("bq27z561", "TEST_MOD_BQ"), ("sc8581", "TEST_MOD_SC"),
                                ("gic_routing", "TEST_MOD_GIC"), ("xr_firq", "TEST_MOD_FIRQ")]:
            exe = work / f"mut_{mod_name}"
            mut_flags = [
                "-O1", "-g", "-DNEG_MUTATION=1", "-Wno-error", "-Wno-unused-function",
                "-Wno-unused-variable", "-pthread",
            ]
            if mod_name == "xr_firq":
                mut_flags.append("-fsanitize=address")
            cc = subprocess.run(
                [clang, f"-D{macro}=1", f"-I{inc_base}", *mut_flags, str(harness), "-o", str(exe)],
                capture_output=True, text=True,
            )
            if cc.returncode != 0:
                results["negative_mutations"].append({"module": mod_name, "ok": False, "stage": "compile"})
                all_ok = False
                continue
            try:
                rr = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
                rc_val: int | str = rr.returncode
                ok = rr.returncode != 0
            except subprocess.TimeoutExpired:
                rc_val = "TIMEOUT"
                ok = True
            if not ok:
                all_ok = False
            results["negative_mutations"].append({"module": mod_name, "ok": ok, "base_rc": rc_val})
            print(f"[{'PASS' if ok else 'FAIL'}] neg_mutation {mod_name:11s} base_rc={rc_val}", flush=True)

        # Static invariants positive vs base_ref negative
        pos = run_static_invariants(repo, None)
        neg = run_static_invariants(repo, args.base_ref)
        pos_fail = [k for k, v in pos.items() if not v]
        # Every new invariant except already-true context invariants (BQ_NO_ATOMIC_CTX, SC_ISR_NO_I2C_NO_MUTEX, SC_IRQ_HANDLER_DELAYED_WORK, SC_NO_SPINLOCK) must be False on base
        pre_true = {
            "BQ_NO_ATOMIC_CTX", "BQ_SHUTDOWN_NO_DATA_LOCK",
            "SC_ISR_NO_I2C_NO_MUTEX", "SC_IRQ_HANDLER_DELAYED_WORK", "SC_NO_SPINLOCK",
        }
        neg_unexpected = [k for k, v in neg.items() if v and k not in pre_true]
        static_ok = (not pos_fail) and (not neg_unexpected)
        if not static_ok:
            all_ok = False
        results["static"] = {
            "ok": static_ok, "positive_pass": sum(pos.values()), "positive_total": len(pos),
            "positive_fail": pos_fail, "negative_unexpected": neg_unexpected,
        }
        print(f"[{'PASS' if static_ok else 'FAIL'}] static_invariants pos={sum(pos.values())}/{len(pos)} "
              f"neg_unexpected={neg_unexpected}")

        if args.json_out:
            jp = Path(args.json_out)
            jp.parent.mkdir(parents=True, exist_ok=True)
            jp.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")

        return 0 if all_ok else 1
    finally:
        if own_tmp:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
