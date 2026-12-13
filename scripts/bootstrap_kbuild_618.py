#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Bootstrap an isolated Linux 6.18.32-4k modules_prepare tree on NVMe.

Reuses the verified GKI hidden vendor_dlkm Kconfig alignment recipe
(CONFIG_CFG80211=m with NL80211_TESTMODE, CERTIFICATION_ONUS, REG_CELLULAR_HINTS,
DEFAULT_PS, CRDA_SUPPORT; DEBUGFS/WEXT/MAC80211 disabled; CONFIG_CFI=y;
CONFIG_MODVERSIONS=y; CONFIG_EXTENDED_MODVERSIONS=y) and sets up the sibling
workspace layout expected by xring-modules/xiaomi-modules Kbuild files.
"""
from __future__ import annotations

import argparse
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


def main() -> int:
    ap = argparse.ArgumentParser(description="Bootstrap isolated 6.18.32-4k modules_prepare tree.")
    ap.add_argument("--repo-root", default=".", help="Path to xiaomi-xring-o1-kernel-modules root.")
    ap.add_argument("--ksrc", required=True, help="Read-only Linux 6.18.32 kernel source tree.")
    ap.add_argument("--clang-bin", required=True, help="Android Clang 22.0.1 bin directory.")
    ap.add_argument("--base-config", required=True, help="Base kernel .config (e.g. dijun-os4.0.5.0.config).")
    ap.add_argument("--ksym-whitelist", required=True, help="KMI unused ksyms whitelist path.")
    ap.add_argument("--vmlinux-symvers", required=True, help="vmlinux Module.symvers path.")
    ap.add_argument("--work-dir", required=True, help="NVMe working directory (never /tmp or /dev/shm).")
    ap.add_argument("--fresh", action="store_true", help="Rebuild kbuild_o from scratch.")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 8, help="Parallel make jobs.")
    args = ap.parse_args()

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
                "--set-str", "LOCALVERSION", "-4k",
                "--disable", "LOCALVERSION_AUTO",
                "--disable", "RUST",
                "--disable", "MODULE_SCMVERSION",
                "--set-str", "UNUSED_KSYMS_WHITELIST", str(Path(args.ksym_whitelist).resolve()),
                "--module", "CFG80211",
                "--enable", "NL80211_TESTMODE",
                "--enable", "CFG80211_CERTIFICATION_ONUS",
                "--enable", "CFG80211_REQUIRE_SIGNED_REGDB",
                "--enable", "CFG80211_USE_KERNEL_REGDB_KEYS",
                "--enable", "CFG80211_REG_CELLULAR_HINTS",
                "--enable", "CFG80211_DEFAULT_PS",
                "--enable", "CFG80211_CRDA_SUPPORT",
                "--disable", "CFG80211_DEBUGFS",
                "--disable", "CFG80211_WEXT",
                "--disable", "CFG80211_KUNIT_TEST",
                "--disable", "MAC80211",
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

    uts = (kout / "include/generated/utsrelease.h").read_text(encoding="utf-8").strip()
    print(f"KBUILD_618_READY common={common_link} kout={kout} uts={uts}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
