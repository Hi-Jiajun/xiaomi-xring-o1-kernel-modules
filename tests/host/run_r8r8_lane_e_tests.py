#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Real-source 3-mode host test runner + mutation suite for FIX-R8-R8-LANE-E (#8 & #9)."""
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
    ("clang_normal", ["-O2", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-pthread"]),
    ("clang_asan_ubsan_lsan", ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-pthread"]),
    ("clang_tsan", ["-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-pthread"]),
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


def extract_case(src: str, label: str, next_label: str) -> str:
    s = src.find(label)
    e = src.find(next_label, s + 1)
    if s < 0 or e < 0:
        raise RuntimeError(f"Case slice {label}..{next_label} not found")
    return src[s:e] + "\n"


RELS = [
    "xiaomi-modules/mca/mca_business/business_charger/mca_business_charger.c",
    "xiaomi-modules/mca/mca_business/business_charger/mca_charger_usb_psy.c",
    "xiaomi-modules/mca/mca_business/business_charger/mca_charger_wireless_psy.c",
    "xiaomi-modules/mca/mca_strategy/strategy_wireless/mca_basic_wireless.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/tcpci.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/pd_dpm_core.c",
    "xiaomi-modules/mca/mca_protocol/protocol_pd/external_tcpc/protocol_pd_manager.c",
    "xring-modules/drivers/display/dpu/dp/dp_hpd.c",
    "xring-modules/drivers/display/dpu/dp/dp_display.c",
]


def prepare(files: dict[str, str], inc: Path) -> None:
    inc.mkdir(parents=True, exist_ok=True)
    specs = {
        "bus_chg.inc": (RELS[0], ["business_charger_wired_is_stale_for_wls", "business_charger_get_power_max", "business_charger_get_quick_charge_type"]),
        "usb_psy.inc": (RELS[1], ["usb_psy_get_prop"]),
        "wls_psy.inc": (RELS[2], ["wireless_psy_nominal_mv_for_power", "wireless_psy_read_max_w", "wireless_psy_read_target_mv", "wireless_psy_get_prop"]),
        "basic_wls.inc": (RELS[3], ["strategy_wireless_get_max_power", "strategy_wireless_update_quick_charge_type", "strategy_wireless_notify_power_changed"]),
        "tcpci_dp.inc": (RELS[4], ["tcpci_dp_configure"]),
        "pd_dpm_drs.inc": (RELS[5], ["pd_dpm_drs_change_role"]),
        "dp_hpd_lane_e.inc": (RELS[7], ["dp_hpd_handle_plug_in", "dp_hpd_handle_irq"]),
        "dp_disp_lane_e.inc": (RELS[8], ["dp_manage_power"]),
    }
    for out_name, (rel, fns) in specs.items():
        (inc / out_name).write_text("\n".join(extract_function(files[rel], fn) for fn in fns), encoding="utf-8")
    ppm = files[RELS[6]]
    ppm_body = (
        extract_case(ppm, "case TCP_NOTIFY_AMA_DP_STATE:", "case TCP_NOTIFY_AMA_DP_ATTENTION:")
        + extract_case(ppm, "case TCP_NOTIFY_AMA_DP_HPD_STATE:", "case TCP_NOTIFY_RECV_SRC_CAP:")
    )
    (inc / "ppm_dp_cases.inc").write_text(ppm_body, encoding="utf-8")


MUTATIONS: list[tuple[str, str, str, str]] = [
    ("M01_wls_imax_1000x_bug", RELS[2],
     "((u64)max_w * 1000000000ULL + ((u64)v_mv / 2ULL)) / (u64)v_mv;",
     "((u64)max_w * 1000000ULL + ((u64)v_mv / 2ULL)) / (u64)v_mv;"),
    ("M02_usb_vmax_no_scale", RELS[1],
     "val->intval = (bus_vol <= 30000) ? (bus_vol * 1000) : bus_vol;",
     "val->intval = bus_vol;"),
    ("M03_wls_no_epp_power", RELS[3],
     "max_power = info->proc_data.tx_max_power;",
     "max_power = 0;"),
    ("M04_wls_cold_skips_pmax", RELS[3],
     "\tinfo->proc_data.wireless_power.max_power = max_w;\n\tWRITE_ONCE(info->published_max_power, max_w);\n\tif (info->batt_cold || info->batt_overhot) {",
     "\tif (info->batt_cold || info->batt_overhot) {"),
    ("M05_tcpci_sw_usb_active1", RELS[4],
     "(tcp_noti.ama_dp_state.sel_config != SW_USB) ? 1 : 0;",
     "1;"),
    ("M06_drs_no_nak_recovery", RELS[5],
     "if (role == PD_ROLE_DFP && !pd_port->pe_data.modal_operation) {",
     "if (0 && role == PD_ROLE_DFP && !pd_port->pe_data.modal_operation) {"),
    ("M07_ppm_hpd_irq_overwrite", RELS[6],
     "mca_xr_usb_queue_dp_hpd(DP_HPD_EVENT_PLUG_IN);\n\t\t\tif (noti->ama_dp_hpd_state.irq)",
     "if (noti->ama_dp_hpd_state.irq)"),
    ("M08_ppm_pin_f_missing", RELS[6],
     "noti->ama_dp_state.pin_assignment == MODE_DP_PIN_F)",
     "0)"),
    ("M09_dp_hpd_no_retry_irq", RELS[7],
     "if (!display->status.is_training_done) {",
     "if (0 && !display->status.is_training_done) {"),
    ("M10_dp_hpd_double_vote", RELS[7],
     "dp_hpd_hardware_release(hpd);\n\t} else {",
     "dp_hpd_hardware_release(hpd); sys_state_doz2nor_vote(VOTER_DOZAP_DP);\n\t} else {"),
    ("M11_dp_off_no_fsa_reset", RELS[8],
     "rc = fsa4480_switch_event_set(event);\n\t\tif (rc)\n\t\t\tDP_ERROR(\"failed to reset fsa4480",
     "rc = 0; (void)event;\n\t\tif (rc)\n\t\t\tDP_ERROR(\"failed to reset fsa4480"),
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

    cpath = repo / "tests/host/test_r8r8_lane_e.c"
    files = {r: (repo / r).read_text(encoding="utf-8") for r in RELS}
    # Static source checks for non-extracted caller contexts
    ppm = files[RELS[6]]
    static_ok = (
        ppm.count("ppm->dp_hpd_high = false;") >= 5
        and "int value = 0;" in files[RELS[0]]
        and "struct tcp_notify tcp_noti = { 0 };" in files[RELS[4]]
        and files[RELS[4]].count("struct tcp_notify tcp_noti = { 0 };") == 4
        and "strategy_wireless_notify_power_changed(" in files[RELS[3]]
        and files[RELS[3]].count("strategy_wireless_notify_power_changed(") >= 5
    )
    print(f"[STATIC] lane_e_source_guards -> {'PASS' if static_ok else 'FAIL'}")

    inc = tmp / "inc"
    prepare(files, inc)
    runs: list[dict[str, Any]] = []
    ok = static_ok
    for mname, flags in MODES:
        rc, out, dt = compile_and_run(args.clang, cpath, inc, tmp / f"lane_e_{mname}", flags)
        passed = (rc == 0)
        ok = ok and passed
        last = out.strip().splitlines()[-1] if out.strip() else ""
        print(f"[POS] lane_e {mname:22s} -> {'PASS' if passed else 'FAIL'} (rc={rc}, {dt:.2f}s) {last}")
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
            print(f"[MUT] {mid:28s} -> {'KILLED' if killed else 'SURVIVED'} (rc={rc}, {dt:.2f}s)")
            if not killed:
                print(out)
            muts.append({"id": mid, "rc": rc, "killed": killed})

    summary = {
        "schema": "dijun-r8-r8-lane-e-host-tests/v1",
        "overall": "PASS" if ok else "FAIL",
        "static_ok": static_ok,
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
