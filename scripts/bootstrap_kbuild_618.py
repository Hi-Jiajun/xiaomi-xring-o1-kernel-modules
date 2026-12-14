#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Bootstrap an isolated Linux 6.18 modules_prepare tree on NVMe.

Reuses the verified GKI hidden vendor_dlkm Kconfig alignment recipe
(CONFIG_CFG80211=m with NL80211_TESTMODE, CERTIFICATION_ONUS, REG_CELLULAR_HINTS,
DEFAULT_PS, CRDA_SUPPORT; DEBUGFS/WEXT/MAC80211 disabled; CONFIG_CFI=y;
CONFIG_MODVERSIONS=y; CONFIG_EXTENDED_MODVERSIONS=y) and sets up the sibling
workspace layout expected by xring-modules/xiaomi-modules Kbuild files.
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True


def build_env(clang_bin: Path) -> dict[str, str]:
    env = dict(os.environ)
    env["PATH"] = f"{clang_bin}:{env.get('PATH', '')}"
    env["LC_ALL"] = "C"
    env["TZ"] = "UTC"
    env["SOURCE_DATE_EPOCH"] = "1700000000"
    env["KBUILD_BUILD_TIMESTAMP"] = "Tue Nov 14 22:13:20 UTC 2023"
    env["KBUILD_BUILD_USER"] = "builder"
    env["KBUILD_BUILD_HOST"] = "dijun"
    env["KBUILD_GENDWARFKSYMS_STABLE"] = "1"
    return env


def setup_workspace_symlinks(ws_dir: Path, ksrc: Path, repo_root: Path) -> Path:
    ws_dir.mkdir(parents=True, exist_ok=True)
    links = {
        "common": ksrc.resolve(),
        "xring-modules": (repo_root / "xring-modules").resolve(),
        "xring-uapi": (repo_root / "xring-uapi").resolve(),
        "xiaomi-modules": (repo_root / "xiaomi-modules").resolve(),
        "graphics": (repo_root / "graphics").resolve(),
        "platform": (repo_root / "platform").resolve(),
        "sibling-recovered": (repo_root / "sibling-recovered").resolve(),
        "include": (repo_root / "include").resolve(),
    }
    for name, target in links.items():
        lp = ws_dir / name
        if lp.is_symlink() or lp.exists():
            lp.unlink()
        lp.symlink_to(target)

    # Synthesize Kleaf virtual include overlay:
    #   <dt-bindings/xring/platform-specific/...> -> platform/O1/...
    #   <linux/hwid.h> -> sibling-recovered/vili-r-oss/include/linux/hwid.h
    dt_inc = ws_dir / "xring_dt_inc"
    ps_parent = dt_inc / "dt-bindings/xring"
    ps_parent.mkdir(parents=True, exist_ok=True)
    ps_link = ps_parent / "platform-specific"
    if ps_link.is_symlink() or ps_link.exists():
        ps_link.unlink()
    ps_link.symlink_to((repo_root / "platform/O1").resolve())

    # Also map <dt-bindings/xring/common/...> -> platform/O1/common/... (used by x_sys_pm.c)
    cm_src = (repo_root / "platform/O1/common").resolve()
    if cm_src.is_dir():
        cm_link = ps_parent / "common"
        if cm_link.is_symlink() or cm_link.exists():
            cm_link.unlink()
        cm_link.symlink_to(cm_src)

    lin_dir = dt_inc / "linux"
    lin_dir.mkdir(parents=True, exist_ok=True)
    hwid_src = (repo_root / "sibling-recovered/vili-r-oss/include/linux/hwid.h").resolve()
    if hwid_src.is_file():
        hwid_link = lin_dir / "hwid.h"
        if hwid_link.is_symlink() or hwid_link.exists():
            hwid_link.unlink()
        hwid_link.symlink_to(hwid_src)

    # Linux 6.12+ moved <asm/unaligned.h> to <linux/unaligned.h>
    asm_dir = dt_inc / "asm"
    asm_dir.mkdir(parents=True, exist_ok=True)
    (asm_dir / "unaligned.h").write_text(
        "/* SPDX-License-Identifier: GPL-2.0-only */\n#include <linux/unaligned.h>\n",
        encoding="utf-8",
    )

    return ws_dir / "common"


BASELINE_PRESETS: dict[str, dict[str, str]] = {
    "6.18.32-4k": {
        "kernel_version": "6.18.32",
        "kmi_generation": "0",
        "localversion": "-4k",
        "krelease": "6.18.32-4k",
        "clang_tag": "llvm",
    },
    "6.18-lts": {
        "kernel_version": "6.18.67",
        "kmi_generation": "6",
        "localversion": "-4k",
        "krelease": "6.18.67-4k",
        "clang_tag": "llvm",
    },
}

# Invariant wireless Kconfig lock: altering CFG80211 or NL80211_TESTMODE shifts
# cfg80211_ops / wiphy ABI offsets by 0x10 B on out-of-tree MT6639 builds.
REQUIRED_WIRELESS_KCONFIG: dict[str, str] = {
    "CONFIG_CFG80211": "m",
    "CONFIG_NL80211_TESTMODE": "y",
    "CONFIG_CFG80211_CERTIFICATION_ONUS": "y",
    "CONFIG_CFG80211_REQUIRE_SIGNED_REGDB": "y",
    "CONFIG_CFG80211_USE_KERNEL_REGDB_KEYS": "y",
    "CONFIG_CFG80211_REG_CELLULAR_HINTS": "y",
    "CONFIG_CFG80211_DEFAULT_PS": "y",
    "CONFIG_CFG80211_CRDA_SUPPORT": "y",
}

DISABLED_WIRELESS_KCONFIG: tuple[str, ...] = (
    "CONFIG_CFG80211_DEBUGFS",
    "CONFIG_CFG80211_WEXT",
    "CONFIG_CFG80211_KUNIT_TEST",
    "CONFIG_MAC80211",
)


def resolve_clang_bin_path(raw: str) -> Path:
    p = Path(raw).expanduser().resolve()
    if p.name == "bin":
        return p
    if (p / "bin").is_dir():
        return p / "bin"
    return p


def parse_kconfig_values(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for raw_ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        ln = raw_ln.strip()
        if not ln:
            continue
        if ln.startswith("# ") and ln.endswith(" is not set"):
            sym = ln[2:-len(" is not set")].strip()
            values[sym] = "n"
            continue
        if ln.startswith("#") or "=" not in ln:
            continue
        sym, val = ln.split("=", 1)
        sym = sym.strip()
        val = val.strip()
        if len(val) >= 2 and val.startswith('"') and val.endswith('"'):
            val = val[1:-1]
        values[sym] = val
    return values


def verify_wireless_kconfig(
    config_path: Path,
    auto_conf_path: Path | None = None,
) -> dict[str, str]:
    if not config_path.is_file():
        raise ValueError(f"Missing kernel .config for wireless Kconfig guard: {config_path}")
    cfg = parse_kconfig_values(config_path)
    errors: list[str] = []
    verified: dict[str, str] = {}
    for sym, expected in REQUIRED_WIRELESS_KCONFIG.items():
        actual = cfg.get(sym, "<missing>")
        if actual != expected:
            errors.append(f"{sym}={actual} (expected {expected})")
        verified[sym] = actual
    for sym in DISABLED_WIRELESS_KCONFIG:
        actual = cfg.get(sym, "n")
        if actual != "n":
            errors.append(f"{sym}={actual} (must be disabled)")
        verified[sym] = actual

    if auto_conf_path is not None and auto_conf_path.is_file():
        ac = parse_kconfig_values(auto_conf_path)
        for sym in ("CONFIG_CFG80211", "CONFIG_NL80211_TESTMODE"):
            expected = REQUIRED_WIRELESS_KCONFIG[sym]
            actual = ac.get(sym, "<missing>")
            if actual != expected:
                errors.append(f"auto.conf:{sym}={actual} (expected {expected})")
        for sym in DISABLED_WIRELESS_KCONFIG:
            actual = ac.get(sym, "n")
            if actual != "n":
                errors.append(f"auto.conf:{sym}={actual} (must be disabled)")

    if errors:
        raise ValueError("Wireless Kconfig guard failed: " + "; ".join(errors))
    return verified


def _wireless_scripts_config_args() -> list[str]:
    out: list[str] = []
    for sym, val in REQUIRED_WIRELESS_KCONFIG.items():
        short = sym[len("CONFIG_"):] if sym.startswith("CONFIG_") else sym
        if val == "m":
            out.extend(["--module", short])
        elif val == "y":
            out.extend(["--enable", short])
    for sym in DISABLED_WIRELESS_KCONFIG:
        short = sym[len("CONFIG_"):] if sym.startswith("CONFIG_") else sym
        out.extend(["--disable", short])
    return out


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Bootstrap isolated Linux 6.18 modules_prepare tree.")
    ap.add_argument("--repo-root", default=".", help="Path to kernel-modules repository root.")
    ap.add_argument("--baseline", choices=sorted(BASELINE_PRESETS.keys()), default="6.18.32-4k",
                    help="Target kernel/KMI baseline preset (default: 6.18.32-4k).")
    ap.add_argument("--ksrc", "--kernel-src", dest="ksrc", default=None,
                    help="Read-only Linux 6.18 kernel source tree.")
    ap.add_argument("--clang-bin", "--clang-dir", dest="clang_bin", default=None,
                    help="Android Clang bin directory (or toolchain root containing bin/).")
    ap.add_argument("--base-config", default=None, help="Base kernel .config.")
    ap.add_argument("--ksym-whitelist", default=None, help="KMI unused ksyms whitelist path.")
    ap.add_argument("--vmlinux-symvers", default=None, help="vmlinux Module.symvers path.")
    ap.add_argument("--work-dir", default=None, help="NVMe working directory (never /tmp or /dev/shm).")
    ap.add_argument("--localversion", default=None, help="Override CONFIG_LOCALVERSION (default preset -4k).")
    ap.add_argument("--krelease", default=None, help="Expected UTS_RELEASE (e.g. 6.18.32-4k or 6.18.67-4k).")
    ap.add_argument("--allow-krelease-mismatch", action="store_true",
                    help="Allow utsrelease mismatch against --krelease.")
    ap.add_argument("--fresh", action="store_true", help="Rebuild kbuild_o from scratch.")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 8, help="Parallel make jobs.")
    ap.add_argument("--print-config", action="store_true", help="Print resolved JSON config and exit.")
    return ap.parse_args(argv)


def resolve_bootstrap_config(args: argparse.Namespace) -> dict[str, object]:
    preset = BASELINE_PRESETS[args.baseline]
    localversion = args.localversion if args.localversion is not None else preset["localversion"]
    if args.krelease is not None:
        krelease = args.krelease
    elif args.localversion is not None:
        krelease = f"{preset['kernel_version']}{localversion}"
    else:
        krelease = preset["krelease"]

    if args.work_dir:
        work_str = str(Path(args.work_dir).expanduser().resolve())
        if work_str.startswith(("/tmp/", "/dev/shm/")) or work_str in ("/tmp", "/dev/shm"):
            raise SystemExit("Refusing to use RAM disk (/tmp or /dev/shm) for kernel build cache.")

    return {
        "baseline": args.baseline,
        "kernel_version": preset["kernel_version"],
        "kmi_generation": int(preset["kmi_generation"]),
        "clang_tag_expected": preset["clang_tag"],
        "localversion": localversion,
        "krelease": krelease,
        "ksrc": str(Path(args.ksrc).expanduser().resolve()) if args.ksrc else "",
        "clang_bin": str(resolve_clang_bin_path(args.clang_bin)) if args.clang_bin else "",
        "base_config": str(Path(args.base_config).expanduser().resolve()) if args.base_config else "",
        "ksym_whitelist": str(Path(args.ksym_whitelist).expanduser().resolve()) if args.ksym_whitelist else "",
        "vmlinux_symvers": str(Path(args.vmlinux_symvers).expanduser().resolve()) if args.vmlinux_symvers else "",
        "work_dir": str(Path(args.work_dir).expanduser().resolve()) if args.work_dir else "",
        "required_wireless_kconfig": dict(REQUIRED_WIRELESS_KCONFIG),
        "disabled_wireless_kconfig": list(DISABLED_WIRELESS_KCONFIG),
        "jobs": int(args.jobs),
    }


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    cfg = resolve_bootstrap_config(args)
    if args.print_config:
        print(json.dumps(cfg, indent=2, sort_keys=True))
        return 0
    missing = [
        flag for attr, flag in (
            ("ksrc", "--ksrc/--kernel-src"),
            ("clang_bin", "--clang-bin/--clang-dir"),
            ("base_config", "--base-config"),
            ("ksym_whitelist", "--ksym-whitelist"),
            ("vmlinux_symvers", "--vmlinux-symvers"),
            ("work_dir", "--work-dir"),
        )
        if not getattr(args, attr)
    ]
    if missing:
        raise SystemExit(f"Missing required arguments: {', '.join(missing)}")
    args.ksrc = str(cfg["ksrc"])
    args.clang_bin = str(cfg["clang_bin"])
    args.base_config = str(cfg["base_config"])
    args.ksym_whitelist = str(cfg["ksym_whitelist"])
    args.vmlinux_symvers = str(cfg["vmlinux_symvers"])
    args.work_dir = str(cfg["work_dir"])

    work = Path(args.work_dir).resolve()
    if str(work).startswith(("/tmp/", "/dev/shm/")) or str(work) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to use RAM disk (/tmp or /dev/shm) for kernel build cache.")

    repo_root = Path(args.repo_root).resolve()
    ksrc = Path(args.ksrc).resolve()
    clang_bin = Path(args.clang_bin).resolve()
    kout = work / "kbuild_618_o"
    ws_dir = work / "k2_ws"
    logs_dir = work / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)

    common_link = setup_workspace_symlinks(ws_dir, ksrc, repo_root)

    if args.fresh and kout.exists():
        shutil.rmtree(kout)

    need_prep = (
        args.fresh
        or not (kout / "Module.symvers").is_file()
        or not (kout / "include/generated/utsrelease.h").is_file()
    )
    env = build_env(clang_bin)

    if need_prep:
        kout.mkdir(parents=True, exist_ok=True)
        shutil.copy2(args.base_config, kout / ".config")
        cfg_script = str(ksrc / "scripts/config")
        subprocess.run(
            [
                cfg_script, "--file", str(kout / ".config"),
                "--set-str", "LOCALVERSION", str(cfg["localversion"]),
                "--disable", "LOCALVERSION_AUTO",
                "--disable", "RUST",
                "--disable", "MODULE_SCMVERSION",
                "--set-str", "UNUSED_KSYMS_WHITELIST", str(Path(args.ksym_whitelist).resolve()),
                *_wireless_scripts_config_args(),
            ],
            env=env,
            check=True,
        )
        with (logs_dir / "olddefconfig.log").open("w", encoding="utf-8") as lf:
            subprocess.run(
                ["make", "-C", str(common_link), f"O={kout}", "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                 "LOCALVERSION=", "olddefconfig"],
                env=env, stdout=lf, stderr=subprocess.STDOUT, check=True,
            )
        with (logs_dir / "modules_prepare.log").open("w", encoding="utf-8") as lf:
            subprocess.run(
                ["make", "-C", str(common_link), f"O={kout}", "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
                 "LOCALVERSION=", f"-j{args.jobs}", "modules_prepare"],
                env=env, stdout=lf, stderr=subprocess.STDOUT, check=True,
            )
        shutil.copy2(args.vmlinux_symvers, kout / "Module.symvers")

    verify_wireless_kconfig(kout / ".config", kout / "include/config/auto.conf")
    uts = (kout / "include/generated/utsrelease.h").read_text(encoding="utf-8").strip()
    expected_uts = str(cfg["krelease"])
    if not args.allow_krelease_mismatch and f'"{expected_uts}"' not in uts:
        raise RuntimeError(f"UTS_RELEASE mismatch: got {uts!r}, expected {expected_uts!r}")
    print(f"KBUILD_618_READY baseline={cfg['baseline']} common={common_link} kout={kout} uts={uts}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
