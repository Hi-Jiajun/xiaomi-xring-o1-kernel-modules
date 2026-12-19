#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Host 3-mode + 23-mutation runner for SGM37864 flash driver regression suite."""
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
from typing import Any

sys.dont_write_bytecode = True

REPO = Path(__file__).resolve().parents[2]
DEV_REL = "xring-modules/drivers/camera/cam_flash/xrisp_flash_sgm37864_dev.c"
CORE_REL = "xring-modules/drivers/camera/cam_flash/xrisp_flash_core.c"
TEST_C = Path(__file__).resolve().with_name("test_r8r10_sgm37864_flash.c")

MODES = [
    ("normal_wall_wextra_werror", ["-Wall", "-Wextra", "-Werror", "-pthread"]),
    (
        "asan_ubsan",
        [
            "-O1",
            "-g",
            "-fsanitize=address,undefined",
            "-fno-sanitize-recover=all",
            "-fno-omit-frame-pointer",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pthread",
        ],
    ),
    ("opt_O2", ["-O2", "-Wall", "-Wextra", "-Werror", "-pthread"]),
]

DEV_MACROS = [
    "FLASH_ENABLE_ADDR",
    "FLASH_REG_MIN_VALID",
    "FLASH_REG_MAN_VALID",
    "LED1_ENABLE",
    "LED2_ENABLE",
    "MODE_MASK",
    "TORCH_MODE",
    "FLASH_MODE",
    "FLASH_HWEN_READY_MIN_US",
    "FLASH_HWEN_READY_MAX_US",
    "FLASH_I2C_MAX_RETRIES",
    "FLASH_I2C_RETRY_MIN_US",
    "FLASH_I2C_RETRY_MAX_US",
]

CORE_MACROS = [
    "DEBUG_SINGLE_LED",
    "DEBUG_DOUBLE_LED",
    "DEBUG_LED1_FLAG",
    "DEBUG_LED2_FLAG",
]

DEV_FNS = [
    "flash_reg_is_transient_err",
    "flash_reg_read",
    "flash_reg_write",
    "xrisp_flash_is_powered",
    "xrisp_flash_power_up",
    "xrisp_flash_power_down",
    "flash_get_enable_reg",
    "xrisp_get_use_led_num",
    "flash_reg_valid",
    "xrisp_determ_led_num",
    "debug_get_torch_enable_num",
    "debug_torch_enable",
]

CORE_FNS = ["store_torch_enable"]

MUTATIONS: list[tuple[str, str, list[tuple[str, str]]]] = [
    (
        "M01_power_up_drop_usleep",
        "dev",
        [("\t\tusleep_range(FLASH_HWEN_READY_MIN_US, FLASH_HWEN_READY_MAX_US);\n", "")],
    ),
    (
        "M02_power_up_sleep_every_call",
        "dev",
        [
            (
                "\t\tusleep_range(FLASH_HWEN_READY_MIN_US, FLASH_HWEN_READY_MAX_US);\n"
                "\t\tXRISP_PR_INFO(\"power up success\");\n"
                "\t} else {\n"
                "\t\tXRISP_PR_INFO(\"flash already power up, power_cnt = %d\", cnt);\n"
                "\t}",
                "\t\tXRISP_PR_INFO(\"power up success\");\n"
                "\t} else {\n"
                "\t\tusleep_range(FLASH_HWEN_READY_MIN_US, FLASH_HWEN_READY_MAX_US);\n"
                "\t\tXRISP_PR_INFO(\"flash already power up, power_cnt = %d\", cnt);\n"
                "\t}",
            )
        ],
    ),
    (
        "M03_power_up_leak_power_cnt",
        "dev",
        [
            (
                "\t\t\tatomic_dec(&flash_data->power_cnt);\n"
                "\t\t\tXRISP_PR_ERROR(\"pinctrl set default state failed\\n\");",
                "\t\t\tXRISP_PR_ERROR(\"pinctrl set default state failed\\n\");",
            )
        ],
    ),
    (
        "M04_power_up_drop_mutex",
        "dev",
        [
            (
                "\tmutex_lock(&flash_power_lock);\n\tif (atomic_read(&flash_data->power_cnt) < 0)",
                "\t(void)flash_power_lock;\n\tif (atomic_read(&flash_data->power_cnt) < 0)",
            ),
            (
                "\tmutex_unlock(&flash_power_lock);\n\treturn ret;\n}\n\nstatic int xrisp_flash_power_down",
                "\treturn ret;\n}\n\nstatic int xrisp_flash_power_down",
            ),
        ],
    ),
    (
        "M05_power_down_allow_negative",
        "dev",
        [("\tif (cnt <= 0 && !force_power_down_flag) {", "\tif (0 && cnt <= 0 && !force_power_down_flag) {")],
    ),
    (
        "M06_power_down_sleep_fail_clears_cnt",
        "dev",
        [
            (
                "\t\tif (ret < 0) {\n\t\t\tif (cnt < 0)\n\t\t\t\tatomic_set(&flash_data->power_cnt, 0);\n"
                "\t\t\tXRISP_PR_ERROR(\"pinctrl set sleep state failed\\n\");",
                "\t\tif (ret < 0) {\n\t\t\tatomic_set(&flash_data->power_cnt, 0);\n"
                "\t\t\tXRISP_PR_ERROR(\"pinctrl set sleep state failed\\n\");",
            )
        ],
    ),
    (
        "M07_reg_max_retries_1",
        "dev",
        [("#define FLASH_I2C_MAX_RETRIES     3", "#define FLASH_I2C_MAX_RETRIES     1")],
    ),
    (
        "M08_reg_read_retry_non_transient",
        "dev",
        [
            (
                "\t\tif (attempts >= FLASH_I2C_MAX_RETRIES ||\n\t\t    !flash_reg_is_transient_err(ret))\n"
                "\t\t\tbreak;\n\t\tusleep_range(FLASH_I2C_RETRY_MIN_US, FLASH_I2C_RETRY_MAX_US);\n"
                "\t}\n\tXRISP_PR_ERROR(\"read reg",
                "\t\tif (attempts >= FLASH_I2C_MAX_RETRIES)\n"
                "\t\t\tbreak;\n\t\tusleep_range(FLASH_I2C_RETRY_MIN_US, FLASH_I2C_RETRY_MAX_US);\n"
                "\t}\n\tXRISP_PR_ERROR(\"read reg",
            )
        ],
    ),
    (
        "M09_reg_read_drop_orig_ret_log",
        "dev",
        [
            (
                "\tXRISP_PR_ERROR(\"read reg 0x%x fail after %d attempt(s), ret=%d\\n\",\n\t\t       addr, attempts, ret);",
                "\t(void)addr; (void)attempts; (void)ret;\n\tXRISP_PR_ERROR(\"read reg fail\\n\");",
            )
        ],
    ),
    (
        "M10_reg_write_no_retry_sleep",
        "dev",
        [
            (
                "\t\tusleep_range(FLASH_I2C_RETRY_MIN_US, FLASH_I2C_RETRY_MAX_US);\n\t}\n\tXRISP_PR_ERROR(\"write reg",
                "\t}\n\tXRISP_PR_ERROR(\"write reg",
            )
        ],
    ),
    (
        "M11_reg_write_drop_non_transient",
        "dev",
        [
            (
                "\t\tif (attempts >= FLASH_I2C_MAX_RETRIES ||\n\t\t    !flash_reg_is_transient_err(ret))\n"
                "\t\t\tbreak;\n\t\tusleep_range(FLASH_I2C_RETRY_MIN_US, FLASH_I2C_RETRY_MAX_US);\n"
                "\t}\n\tXRISP_PR_ERROR(\"write reg",
                "\t\tif (attempts >= FLASH_I2C_MAX_RETRIES)\n"
                "\t\t\tbreak;\n\t\tusleep_range(FLASH_I2C_RETRY_MIN_US, FLASH_I2C_RETRY_MAX_US);\n"
                "\t}\n\tXRISP_PR_ERROR(\"write reg",
            )
        ],
    ),
    ("M12_torch_enable_keep_mode_mask", "dev", [("\tval &= ~MODE_MASK;\n", "")]),
    (
        "M13_torch_enable_always_torch_mode",
        "dev",
        [
            (
                "\tif (val & (LED1_ENABLE | LED2_ENABLE))\n\t\tval |= FIELD_PREP(MODE_MASK, TORCH_MODE);",
                "\tval |= FIELD_PREP(MODE_MASK, TORCH_MODE);",
            )
        ],
    ),
    (
        "M14_store_torch_ignore_powered",
        "core",
        [
            (
                "\t\tif (is_all_off && flash_core->ops->debug_leds_is_powered &&\n"
                "\t\t    !flash_core->ops->debug_leds_is_powered(dev)) {",
                "\t\tif (is_all_off) {",
            )
        ],
    ),
    (
        "M15_store_torch_ignore_all_off",
        "core",
        [
            (
                "\t\tif (is_all_off && flash_core->ops->debug_leds_is_powered &&\n"
                "\t\t    !flash_core->ops->debug_leds_is_powered(dev)) {",
                "\t\tif ((is_all_off || 1) && flash_core->ops->debug_leds_is_powered &&\n"
                "\t\t    !flash_core->ops->debug_leds_is_powered(dev)) {",
            )
        ],
    ),
    (
        "M16_store_torch_leak_reg_neg",
        "core",
        [("\tif (reg < 0) {\n\t\tret = -EINVAL;\n\t\tgoto free_m;\n\t}", "\tif (reg < 0)\n\t\treturn -EINVAL;")],
    ),
    (
        "M17_store_torch_drop_use_led1",
        "core",
        [
            (
                "\t\tif (!((arry[0] == DEBUG_LED1_FLAG && use_led1) ||\n\t\t      (arry[0] == DEBUG_LED2_FLAG && use_led2))) {",
                "\t\tif (!((arry[0] == DEBUG_LED1_FLAG) ||\n\t\t      (arry[0] == DEBUG_LED2_FLAG && use_led2))) {",
            )
        ],
    ),
    (
        "M18_store_torch_drop_use_led2",
        "core",
        [
            (
                "\t\tif (!((arry[0] == DEBUG_LED1_FLAG && use_led1) ||\n\t\t      (arry[0] == DEBUG_LED2_FLAG && use_led2))) {",
                "\t\tif (!((arry[0] == DEBUG_LED1_FLAG && use_led1) ||\n\t\t      (arry[0] == DEBUG_LED2_FLAG))) {",
            )
        ],
    ),
    (
        "M19_store_torch_relax_double_order",
        "core",
        [
            (
                "\t\tif (!(arry[0] == DEBUG_LED1_FLAG && arry[2] == DEBUG_LED2_FLAG &&\n\t\t      (use_led1 || use_led2))) {",
                "\t\tif (!((arry[0] == DEBUG_LED1_FLAG || arry[0] == DEBUG_LED2_FLAG) &&\n"
                "\t\t      (arry[2] == DEBUG_LED1_FLAG || arry[2] == DEBUG_LED2_FLAG) &&\n"
                "\t\t      (use_led1 || use_led2))) {",
            )
        ],
    ),
    (
        "M20_store_torch_double_allow_dup_led1",
        "core",
        [
            (
                "\t\tif (!(arry[0] == DEBUG_LED1_FLAG && arry[2] == DEBUG_LED2_FLAG &&\n\t\t      (use_led1 || use_led2))) {",
                "\t\tif (!(arry[0] == DEBUG_LED1_FLAG &&\n"
                "\t\t      (arry[2] == DEBUG_LED1_FLAG || arry[2] == DEBUG_LED2_FLAG) &&\n"
                "\t\t      (use_led1 || use_led2))) {",
            )
        ],
    ),
    (
        "M21_store_torch_truncate_extra_tokens",
        "core",
        [
            (
                "\t\tif (id < DEBUG_DOUBLE_LED) {\n\t\t\tarry[id++] = temp;\n\t\t} else {\n"
                "\t\t\tXRISP_PR_ERROR(\"too many input parameters\\n\");\n"
                "\t\t\tret = -EINVAL;\n\t\t\tgoto free_m;\n\t\t}",
                "\t\tif (id < DEBUG_DOUBLE_LED)\n\t\t\tarry[id++] = temp;\n\t\telse\n\t\t\tbreak;",
            )
        ],
    ),
    (
        "M22_store_torch_use_led_allow_zero",
        "core",
        [
            (
                "\tuse_led1 = flash_core->ops->debug_leds_get_use_num(dev, XRISP_FLASH_LED1) > 0;",
                "\tuse_led1 = flash_core->ops->debug_leds_get_use_num(dev, XRISP_FLASH_LED1) >= 0;",
            )
        ],
    ),
    (
        "M23_store_torch_reg0_and_allow_bad_id",
        "core",
        [
            ("\tint reg = -EINVAL;", "\tint reg = 0;"),
            (
                "\t\tif (!((arry[0] == DEBUG_LED1_FLAG && use_led1) ||\n\t\t      (arry[0] == DEBUG_LED2_FLAG && use_led2))) {",
                "\t\tif (!((arry[0] == DEBUG_LED1_FLAG && use_led1) ||\n\t\t      (arry[0] == DEBUG_LED2_FLAG && use_led2) || arry[0] == 3)) {",
            ),
        ],
    ),
]


def extract_macro(src: str, name: str) -> str:
    m = re.search(rf"^#define\s+{re.escape(name)}\b[^\n]*$", src, re.M)
    if not m:
        raise RuntimeError(f"Macro {name} not found")
    return m.group(0)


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


def prepare_incs(dev_src: str, core_src: str, inc_dir: Path) -> None:
    inc_dir.mkdir(parents=True, exist_ok=True)
    dev_lines = [extract_macro(dev_src, m) for m in DEV_MACROS]
    dev_lines.append("")
    dev_lines.append("static DEFINE_MUTEX(flash_power_lock);")
    dev_lines.append("")
    dev_lines.extend(extract_function(dev_src, fn) for fn in DEV_FNS)
    (inc_dir / "flash_dev.inc").write_text("\n".join(dev_lines) + "\n", encoding="utf-8")

    core_lines = [extract_macro(core_src, m) for m in CORE_MACROS]
    core_lines.append("")
    core_lines.extend(extract_function(core_src, fn) for fn in CORE_FNS)
    (inc_dir / "flash_core.inc").write_text("\n".join(core_lines) + "\n", encoding="utf-8")


def run_one(clang: str, inc_dir: Path, bin_p: Path, flags: list[str]) -> tuple[int, str, float]:
    t0 = time.monotonic()
    cp = subprocess.run(
        [clang, "-std=gnu11", *flags, f"-I{inc_dir}", str(TEST_C), "-o", str(bin_p)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    if cp.returncode != 0:
        return 100 + cp.returncode, cp.stdout, time.monotonic() - t0
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1:halt_on_error=1"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    rp = subprocess.run(
        [str(bin_p)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        env=env,
        timeout=30,
    )
    return rp.returncode, rp.stdout, time.monotonic() - t0


def run_suite(work: Path, clang: str, json_out: Path | None) -> int:
    dev_src = (REPO / DEV_REL).read_text(encoding="utf-8")
    core_src = (REPO / CORE_REL).read_text(encoding="utf-8")
    inc = work / "inc"
    prepare_incs(dev_src, core_src, inc)

    runs: list[dict[str, Any]] = []
    ok = True
    for mname, flags in MODES:
        rc, out, dt = run_one(clang, inc, work / f"test_{mname}", flags)
        passed = rc == 0
        ok = ok and passed
        print(f"[3MODE] {mname:28s} -> {'PASS' if passed else 'FAIL'} (rc={rc}, {dt:.2f}s)")
        if not passed:
            print(out)
        runs.append({"mode": mname, "rc": rc, "pass": passed, "elapsed_s": round(dt, 3)})

    muts: list[dict[str, Any]] = []
    for mid, target, repls in MUTATIONS:
        m_dev = dev_src
        m_core = core_src
        for old, new in repls:
            if target == "dev":
                cnt = m_dev.count(old)
                if cnt != 1:
                    raise RuntimeError(f"{mid}: dev pattern matched {cnt} times")
                m_dev = m_dev.replace(old, new, 1)
            else:
                cnt = m_core.count(old)
                if cnt != 1:
                    raise RuntimeError(f"{mid}: core pattern matched {cnt} times")
                m_core = m_core.replace(old, new, 1)

        minc = work / "mut" / mid
        prepare_incs(m_dev, m_core, minc)
        rc, out, dt = run_one(clang, minc, work / f"mut_{mid}", MODES[0][1])
        killed = rc == 42
        ok = ok and killed
        print(f"[MUT]   {mid:38s} -> {'KILLED' if killed else 'SURVIVED'} (rc={rc}, {dt:.2f}s)")
        if not killed:
            print(out)
        muts.append({"id": mid, "rc": rc, "killed": killed, "elapsed_s": round(dt, 3)})

    summary = {
        "overall": "PASS" if ok else "FAIL",
        "runs_passed": sum(1 for r in runs if r["pass"]),
        "runs_total": len(runs),
        "mutations_killed": sum(1 for m in muts if m["killed"]),
        "mutations_total": len(muts),
        "runs": runs,
        "mutations": muts,
    }
    print(
        f"OVERALL={summary['overall']} "
        f"runs={summary['runs_passed']}/{summary['runs_total']} "
        f"mutations={summary['mutations_killed']}/{summary['mutations_total']}"
    )
    if json_out:
        json_out.parent.mkdir(parents=True, exist_ok=True)
        json_out.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description="Run SGM37864 flash host 3-mode + mutation suite")
    ap.add_argument("--clang", default=shutil.which("clang") or "clang")
    ap.add_argument("--tmp-dir", type=Path, default=None)
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    env_tmp = os.environ.get("FLASH_HOST_TEST_TMP")
    chosen = args.tmp_dir if args.tmp_dir is not None else (Path(env_tmp) if env_tmp else None)
    if chosen is not None:
        work = chosen.resolve()
        if work.exists():
            shutil.rmtree(work)
        work.mkdir(parents=True)
        return run_suite(work, args.clang, args.json_out)

    with tempfile.TemporaryDirectory(prefix="sgm37864_flash_ut_") as td:
        return run_suite(Path(td), args.clang, args.json_out)


if __name__ == "__main__":
    raise SystemExit(main())
