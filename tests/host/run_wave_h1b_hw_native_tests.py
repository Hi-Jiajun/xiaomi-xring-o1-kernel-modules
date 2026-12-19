#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode host test runner + mutation suite for Wave H1-B kernel fixes."""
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
from typing import Any

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
sys.dont_write_bytecode = True

MODES: list[tuple[str, list[str]]] = [
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter", "-pthread"]),
    ("clang_asan_ubsan_lsan", ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter", "-pthread"]),
    ("clang_tsan", ["-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter", "-pthread"]),
]


def extract_function(src: str, name: str) -> str:
    pat = re.compile(rf"^[a-zA-Z_][^\n;]*\b{re.escape(name)}\s*\(", re.M)
    for m in pat.finditer(src):
        pos = m.start()
        paren = 0
        i = m.end() - 1
        while i < len(src):
            if src[i] == "(":
                paren += 1
            elif src[i] == ")":
                paren -= 1
                if paren == 0:
                    break
            i += 1
        j = i + 1
        while j < len(src) and src[j] in " \t\r\n":
            j += 1
        if j >= len(src) or src[j] != "{":
            continue
        depth = 0
        k = j
        in_str = ""
        in_lc = False
        in_bc = False
        while k < len(src):
            c = src[k]
            nxt = src[k + 1] if k + 1 < len(src) else ""
            if in_lc:
                if c == "\n":
                    in_lc = False
                k += 1
                continue
            if in_bc:
                if c == "*" and nxt == "/":
                    in_bc = False
                    k += 2
                    continue
                k += 1
                continue
            if in_str:
                if c == "\\":
                    k += 2
                    continue
                if c == in_str:
                    in_str = ""
                k += 1
                continue
            if c == "/" and nxt == "/":
                in_lc = True
                k += 2
                continue
            if c == "/" and nxt == "*":
                in_bc = True
                k += 2
                continue
            if c in ('"', "'"):
                in_str = c
                k += 1
                continue
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    return src[pos : k + 1] + "\n"
            k += 1
    raise RuntimeError(f"Function {name} not found")


RELS = [
    "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_wireless_revchg.c",
    "xring-modules/switch/fsa4480-i2c.c",
    "xring-modules/drivers/pmic/pmic_rtc.c",
    "xring-modules/drivers/rtc/dw_apb_rtc.c",
]


def prepare(files: dict[str, str], inc: Path) -> None:
    inc.mkdir(parents=True, exist_ok=True)
    specs = {
        "revchg_real.inc": (RELS[0], [
            "mca_wireless_rev_enable_reverse_charge_locked",
            "mca_wireless_rev_enable_reverse_charge",
            "mca_wireless_rev_switch_reverse_boost_src",
            "mca_wireless_rev_charge_config_work",
            "mca_wireless_enable_tx_work",
            "mca_wireless_reverse_chg_handler",
            "mca_wireless_usbin_rev_disable_voter_cb",
            "mca_wireless_rev_process_event",
        ]),
        "fsa4480_lpd_real.inc": (RELS[1], [
            "mca_set_lpd_enable",
            "mca_get_lpd_enable",
            "mca_get_lpd_trigger_status",
            "mca_check_lpd_ovp",
            "fsa4480_report_lpd_uevent",
            "mca_get_pin_val",
            "mca_lpd_get_reg",
            "mca_get_lpd_event_cb",
            "fsa4480_irq_handler",
            "fsa4480_remove",
        ]),
        "pmic_rtc_real.inc": (RELS[2], [
            "pmic_rtc_alarm_irq_enable",
            "pmic_rtc_getalarm",
            "pmic_rtc_poweroffalarm_enable",
            "pmic_rtc_setalarm",
            "pmic_rtc_getwkalarm",
            "pmic_rtc_setwkalarm",
            "pmic_rtc_settime",
            "pmic_rtc_gettime",
        ]),
        "dw_apb_rtc_real.inc": (RELS[3], [
            "dw_rtc_alarm_irq_csr_set_locked",
            "dw_rtc_read_alarm",
            "dw_rtc_alarm_irq_enable",
            "dw_rtc_set_alarm",
        ]),
    }
    for out_name, (rel, fns) in specs.items():
        (inc / out_name).write_text("\n".join(extract_function(files[rel], fn) for fn in fns), encoding="utf-8")


MUTATIONS: list[tuple[str, str, str, str]] = [
    ("M01_revchg_no_force_stop_reject", RELS[0],
     "if (info->force_stop) {\n\t\t\tinfo->proc_data.reverse_chg_sts = REVERSE_STATE_ENDTRANS;",
     "if (0 && info->force_stop) {\n\t\t\tinfo->proc_data.reverse_chg_sts = REVERSE_STATE_ENDTRANS;"),
    ("M02_revchg_pmic_boost_ignores_stop", RELS[0],
     "if (info->force_stop && info->proc_data.reverse_chg_en) {",
     "if (info->rev_boost_src == CHARGER_ADAPTER && info->force_stop && info->proc_data.reverse_chg_en) {"),
    ("M03_revchg_no_fod_uevent", RELS[0],
     '"POWER_SUPPLY_REVERSE_FOD=1"',
     '"POWER_SUPPLY_REVERSE_FOD_DISABLED=1"'),
    ("M04_fsa4480_no_lpd_uevent", RELS[1],
     '\tif (notify_lpd) {\n\t\tint lpd_status = 1;\n\n\t\tmca_event_block_notify(MCA_EVENT_TYPE_HW_INFO,\n\t\t\tMCA_EVENT_LPD_STATUS_CHANGE, &lpd_status);\n\t\tfsa4480_report_lpd_uevent(1);\n\t}',
     '\tif (notify_lpd) {\n\t\tint lpd_status = 1;\n\n\t\tmca_event_block_notify(MCA_EVENT_TYPE_HW_INFO,\n\t\t\tMCA_EVENT_LPD_STATUS_CHANGE, &lpd_status);\n\t\t/* dropped */\n\t}'),
    ("M05_fsa4480_no_spurious_filter", RELS[1],
     "if (!int_status_reg_18) {",
     "if (0 && !int_status_reg_18) {"),
    ("M06_pmic_rtc_spinlock_leak", RELS[2],
     'dev_err(rtc_dev->rtc_dev, "read alarm_cfg2_en register failed\\n");\n\t\tgoto rtc_rw_fail;',
     'dev_err(rtc_dev->rtc_dev, "read alarm_cfg2_en register failed\\n");\n\t\treturn ret;'),
    ("M07_dw_rtc_ignores_enabled_0", RELS[3],
     "if (!alrm->enabled) {",
     "if (0 && !alrm->enabled) {"),
    ("M08_dw_rtc_range_overflow", RELS[3],
     "if (alarm_sec64 < 0 || alarm_sec64 >= (time64_t)U32_MAX)",
     "if (0 && alarm_sec64 < 0)"),
    ("M09_dw_rtc_rstat_wrong_mask", RELS[3],
     "readl(pdata->csr_base + DW_APB_RTC_RSTAT) & RTC_RSTAT_ACTIVE",
     "readl(pdata->csr_base + DW_APB_RTC_RSTAT) & RTC_CCR_MASK"),
    ("M10_pmic_rtc_default_sentinel_en", RELS[2],
     "alarm->enabled = ((reg & PMIC_RTC_ALARM_EN) && secs != ALARM_DEFAULT_VALUE) ? 1 : 0;",
     "alarm->enabled = (reg & PMIC_RTC_ALARM_EN) ? 1 : 0;"),
    ("M11_fsa4480_sysfs_drops_cor", RELS[1],
     "fsa_priv->lpd_active = true;\n\t\t\t\tnewly_latched = true;",
     "newly_latched = false;"),
    ("M12_revchg_cc_short_voter_alias", RELS[0],
     'mca_vote(info->usbin_rev_disable_voter, "cc_short_vbus", true, value);',
     'mca_vote(info->usbin_rev_disable_voter, "antiburn", true, value);'),
    ("M13_pmic_rtc_ignore_irq_en_err", RELS[2],
     "ret = pmic_rtc_alarm_irq_enable(PMIC_RTC_ENABLE);\n\tif (ret)\n\t\treturn ret;\n\tspin_lock_irqsave(&rtc_dev->ctrl_reg_lock, irq_flags);\n\tret = pmic_rtc_read(rtc_dev, TOP_REG_SW_ALARM_CFG2_EN",
     "pmic_rtc_alarm_irq_enable(PMIC_RTC_ENABLE);\n\tspin_lock_irqsave(&rtc_dev->ctrl_reg_lock, irq_flags);\n\tret = pmic_rtc_read(rtc_dev, TOP_REG_SW_ALARM_CFG2_EN"),
    ("M14_fsa4480_remove_no_disable_irq", RELS[1],
     "\t\t\tdisable_irq(fsa_priv->lpd_irq);",
     "\t\t\t/* disable_irq removed */"),
    ("M15_fsa4480_remove_no_disable_irq_wake", RELS[1],
     "\t\t\tdisable_irq_wake(fsa_priv->lpd_irq);",
     "\t\t\t/* disable_irq_wake removed */"),
    ("M16_fsa4480_trigger_uses_global_deref", RELS[1],
     "ret = regmap_read(fsa_priv->regmap, FSA4480_SYS_FLG, &lpd_trigger_reg);",
     "ret = regmap_read(globol_priv_data->regmap, FSA4480_SYS_FLG, &lpd_trigger_reg);"),
    ("M17_pmic_rtc_allows_sentinel_0xffffffff", RELS[2],
     "if (secs64 < 0 || secs64 >= (time64_t)ALARM_DEFAULT_VALUE)",
     "if (secs64 < 0 || secs64 > (time64_t)U32_MAX)"),
    ("M18_revchg_cfg_work_entry_ignores_faults", RELS[0],
     '\tif (!info->proc_data.user_reverse_chg || !info->proc_data.reverse_chg_en ||\n\t\tinfo->force_stop || info->proc_data.reverse_fod) {\n\t\tmca_log_info("reverse_chg aborted before config',
     '\tif (!info->proc_data.reverse_chg_en) {\n\t\tmca_log_info("reverse_chg aborted before config'),
    ("M19_revchg_cfg_work_post_ignores_faults", RELS[0],
     '\tif (!info->proc_data.user_reverse_chg || !info->proc_data.reverse_chg_en ||\n\t\tinfo->force_stop || info->proc_data.reverse_fod) {\n\t\tmca_log_err("reverse_chg aborted after config',
     '\tif (!info->proc_data.user_reverse_chg) {\n\t\tmca_log_err("reverse_chg aborted after config'),
    ("M20_revchg_close_no_cancel_cfg_work", RELS[0],
     "\t\t\t/* Non-sync cancel: reverse_charge_config_work itself calls this path. */\n\t\t\tcancel_delayed_work(&info->reverse_charge_config_work);",
     "\t\t\t/* Non-sync cancel removed */"),
    ("M21_revchg_fod_no_clear_user_revchg", RELS[0],
     "\tcase RTX_INT_FOD:\n\t\tmutex_lock(&info->rev_lock);\n\t\tinfo->proc_data.reverse_fod = true;\n\t\tinfo->proc_data.user_reverse_chg = false;",
     "\tcase RTX_INT_FOD:\n\t\tmutex_lock(&info->rev_lock);\n\t\tinfo->proc_data.reverse_fod = true;\n\t\t/* user_reverse_chg left stale */"),
    ("M22_revchg_force_stop_no_clear_user_revchg", RELS[0],
     "\tif (info->force_stop) {\n\t\tinfo->rev_cfg_seq++;\n\t\tinfo->proc_data.user_reverse_chg = false;\n\t\tcancel_delayed_work(&info->reverse_charge_config_work);\n\t\tcancel_delayed_work(&info->enable_tx_work);\n\t}",
     "\tif (info->force_stop) {\n\t\t/* user_reverse_chg left stale */\n\t\tcancel_delayed_work(&info->reverse_charge_config_work);\n\t}"),
    ("M23_revchg_cfg_work_no_aba_seq_check", RELS[0],
     "\tif (info->rev_cfg_seq != cfg_seq) {",
     "\tif (0 && info->rev_cfg_seq != cfg_seq) {"),
    ("M24_revchg_switch_src_flips_user_true", RELS[0],
     "\t\tinfo->proc_data.reverse_chg_en = false;\n\t\tinfo->proc_data.user_reverse_chg = false;\n\t\tinfo->is_switching = false;\n\t\tabort_stopped = true;",
     "\t\tinfo->proc_data.reverse_chg_en = false;\n\t\tinfo->proc_data.user_reverse_chg = true;\n\t\tinfo->is_switching = false;\n\t\tabort_stopped = true;"),
    ("M25_revchg_enable_tx_work_clears_fod", RELS[0],
     "\tif (!info->proc_data.user_reverse_chg || info->force_stop ||\n\t\tinfo->proc_data.reverse_fod) {",
     "\tif (0 && !info->proc_data.user_reverse_chg) {"),
]


def compile_and_run(clang: str, src: Path, inc: Path, bin_p: Path, flags: list[str]) -> tuple[int, str, float]:
    t0 = time.monotonic()
    cp = subprocess.run([clang, "-std=gnu11", *flags, f"-I{inc}", str(src), "-o", str(bin_p)],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if cp.returncode != 0:
        return 100 + cp.returncode, cp.stdout, time.monotonic() - t0
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1:halt_on_error=1"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    env["TSAN_OPTIONS"] = "halt_on_error=1:second_deadlock_stack=1"
    rp = subprocess.run([str(bin_p)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env, timeout=60)
    return rp.returncode, rp.stdout, time.monotonic() - t0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--tmp-dir", type=Path, required=True)
    ap.add_argument("--clang", default=shutil.which("clang") or "clang")
    ap.add_argument("--mutation-check", action="store_true")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()
    repo = args.repo.resolve()
    tmp = args.tmp_dir.resolve()
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)

    cpath = repo / "tests/host/test_wave_h1b_hw_native.c"
    files = {r: (repo / r).read_text(encoding="utf-8") for r in RELS}
    inc = tmp / "inc"
    prepare(files, inc)
    runs: list[dict[str, Any]] = []
    ok = True
    for mname, flags in MODES:
        rc, out, dt = compile_and_run(args.clang, cpath, inc, tmp / f"h1b_{mname}", flags)
        passed = (rc == 0)
        ok = ok and passed
        last = out.strip().splitlines()[-1] if out.strip() else ""
        print(f"[POS] wave_h1b {mname:22s} -> {'PASS' if passed else 'FAIL'} (rc={rc}, {dt:.2f}s) {last}")
        if not passed:
            print(out)
        runs.append({"mode": mname, "rc": rc, "elapsed_s": round(dt, 3), "pass": passed, "summary": last})

    muts: list[dict[str, Any]] = []
    if args.mutation_check:
        for mid, rel, old, new in MUTATIONS:
            mf = dict(files)
            cnt = mf[rel].count(old)
            assert cnt == 1, f"{mid} matched {cnt} times in {rel}"
            mf[rel] = mf[rel].replace(old, new, 1)
            minc = tmp / "mut" / mid
            prepare(mf, minc)
            rc, out, dt = compile_and_run(args.clang, cpath, minc, tmp / f"mut_{mid}", MODES[0][1])
            killed = (rc == 42)
            ok = ok and killed
            print(f"[MUT] {mid:34s} -> {'KILLED' if killed else 'SURVIVED'} (rc={rc}, {dt:.2f}s)")
            if not killed:
                print(out)
            muts.append({"id": mid, "rc": rc, "killed": killed})

    summary = {
        "schema": "dijun-wave-h1b-kmod-host-tests/v1",
        "overall": "PASS" if ok else "FAIL",
        "runs_passed": sum(1 for r in runs if r["pass"]),
        "runs_total": len(runs),
        "mutations_killed": sum(1 for m in muts if m["killed"]),
        "mutations_total": len(muts),
        "runs": runs,
        "mutations": muts,
    }
    print(f"OVERALL={summary['overall']} runs={summary['runs_passed']}/{summary['runs_total']} mutations={summary['mutations_killed']}/{summary['mutations_total']}")
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
