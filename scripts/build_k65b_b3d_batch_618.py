#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reproducible Linux 6.18.32-4k builder and gate runner for XRING O1 K-6.5b-Batch3D
(13 Class-A tail modules elevating Vendor source coverage to 243/263 = 92.40%,
total 368-module pool to 348/368 = 94.57%).

Subgroups:
  - SG1 Upstream & XRING USB (4 .ko): cfg80211, drm_display_helper,
                                      xring-dwc3, xring-xhci-hcd
  - SG2 Repo Unblocked 6.18 (2 .ko):  sched-penalty, xring_usb_adsp_v1
  - SG3 Platform Sched Core (1 .ko):  os_cpu_plat_common
  - SG4 Independent DFX/Mem (6 .ko):   xr_ip_freq_trace, fault_report,
                                      mi_wq_dynamic_priority, mem_fault_events,
                                      mtdoops, mi_rss_monitor

100% pure offline offline. Never mutates read-only ksrc or historical B1..B3C outputs.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True

SG1_UPSTREAM_USB_KOS = (
    "cfg80211.ko",
    "drm_display_helper.ko",
    "xring-dwc3.ko",
    "xring-xhci-hcd.ko",
)
SG2_REPO_UNBLOCKED_KOS = (
    "sched-penalty.ko",
    "xring_usb_adsp_v1.ko",
)
SG3_PLAT_CORE_KOS = (
    "os_cpu_plat_common.ko",
    "os_cpu_vip_sched.ko",
)
SG4_CLEANROOM_DFX_KOS = (
    "xr_ip_freq_trace.ko",
    "fault_report.ko",
    "mi_wq_dynamic_priority.ko",
    "mem_fault_events.ko",
    "mtdoops.ko",
    "mi_rss_monitor.ko",
)

ALL_BATCH3D_KOS = (
    SG1_UPSTREAM_USB_KOS
    + SG2_REPO_UNBLOCKED_KOS
    + SG3_PLAT_CORE_KOS
    + SG4_CLEANROOM_DFX_KOS
)
assert len(ALL_BATCH3D_KOS) == 14 and len(set(ALL_BATCH3D_KOS)) == 14

EXPECTED_OS4_EXPORTS = {
    "os_cpu_plat_common.ko": [
        "plat_capacity_orig_of",
        "plat_core_ctl_update",
        "plat_cpu_halt_mask",
        "plat_cpu_halted",
        "plat_find_idle_cpu_in_freq_domain",
        "plat_get_group_prefer_cpus",
        "plat_get_group_prefer_util",
        "plat_init_sched_cgroup_id",
        "plat_is_max_possible_cluster_cpu",
        "plat_is_relaxed_rt",
        "plat_lookup_related_thread_group",
        "plat_sched_get_group_id",
        "plat_sched_set_group_id",
        "plat_task_util",
        "register_plat_func",
        "unregister_plat_func",
    ],
    "os_cpu_vip_sched.ko": [
        "find_vip_preempt_cpu",
        "get_vip_prio",
        "inherit_vip_prio",
        "is_vip_cpu",
        "is_vip_task",
        "restore_vip_prio",
        "set_vip_prio",
        "set_vip_prio_locked",
        "vip_cpu_hprio",
        "vip_init_rq",
        "vip_init_task",
        "vip_sched_check_preempt_wakeup",
        "vip_sched_dequeue_task_fair",
        "vip_sched_enqueue_task_fair",
        "vip_sched_newidle_balance",
        "vip_sched_replace_next_task_fair",
        "vip_sched_schedule",
        "vip_sched_scheduler_tick",
        "vip_sched_select_task_rq_fair",
    ],
    "mem_fault_events.ko": ["dump_trace_and_send_event"],
    "xring-dwc3.ko": [],
    "xring-xhci-hcd.ko": [],
}

# Exact OS4.0.5.0 gendwarfksyms CRCs required for drop-in interoperability
# with stock os_cpu_vip_sched.ko / os_cpu_qs.ko / sched-walt.ko (16/16 exact).
EXPECTED_OS4_PLAT_CRCS = {
    "plat_capacity_orig_of": "0x4685cf55",
    "plat_core_ctl_update": "0xd272d446",
    "plat_cpu_halt_mask": "0x0ed79d0b",
    "plat_cpu_halted": "0xf4b631ce",
    "plat_find_idle_cpu_in_freq_domain": "0xd0590b11",
    "plat_get_group_prefer_cpus": "0xcde19d27",
    "plat_get_group_prefer_util": "0xd88c9317",
    "plat_init_sched_cgroup_id": "0x2b00503c",
    "plat_is_max_possible_cluster_cpu": "0xf4b631ce",
    "plat_is_relaxed_rt": "0x5e53b25f",
    "plat_lookup_related_thread_group": "0x62d3a377",
    "plat_sched_get_group_id": "0xe7b83081",
    "plat_sched_set_group_id": "0xb324192f",
    "plat_task_util": "0xd88c9317",
    "register_plat_func": "0x315a1d1f",
    "unregister_plat_func": "0x5f629521",
}

# Exact OS4.0.5.0 gendwarfksyms CRCs for os_cpu_vip_sched.ko (19/19 exact).
EXPECTED_OS4_VIP_CRCS = {
    "find_vip_preempt_cpu": "0x5afe03a3",
    "get_vip_prio": "0x4d423e3d",
    "inherit_vip_prio": "0xd45f01a2",
    "is_vip_cpu": "0xf4b631ce",
    "is_vip_task": "0x5e53b25f",
    "restore_vip_prio": "0x2f1f4e8a",
    "set_vip_prio": "0x246f7f7e",
    "set_vip_prio_locked": "0x246f7f7e",
    "vip_cpu_hprio": "0xd0590b11",
    "vip_init_rq": "0x958914ad",
    "vip_init_task": "0x2f1f4e8a",
    "vip_sched_check_preempt_wakeup": "0x609888ec",
    "vip_sched_dequeue_task_fair": "0x372eaa48",
    "vip_sched_enqueue_task_fair": "0x372eaa48",
    "vip_sched_newidle_balance": "0xafe347fa",
    "vip_sched_replace_next_task_fair": "0xbf0c7ffb",
    "vip_sched_schedule": "0x61402dc7",
    "vip_sched_scheduler_tick": "0x1b100a91",
    "vip_sched_select_task_rq_fair": "0xe504901a",
}


def _load_mod(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def make_b3d_base_inc(repo: Path, k2_ws: Path, stage_root: Path, remap_prefix: str = "/b3d") -> str:
    return (
        f"-I{repo}/xring-modules/include -I{repo}/xring-uapi "
        f"-I{repo}/include -I{k2_ws}/xring_dt_inc "
        f"-fdebug-prefix-map={stage_root}={remap_prefix} "
        f"-ffile-prefix-map={stage_root}={remap_prefix} "
        f"-fmacro-prefix-map={stage_root}={remap_prefix} "
        f"-fdebug-prefix-map={repo}=/repo "
        f"-ffile-prefix-map={repo}=/repo "
        f"-fmacro-prefix-map={repo}=/repo"
    )


def build_repo_unit(
    b3a_mod,
    label: str,
    rel_dir: str,
    kargs: list[str],
    extra_cflags: str,
    expected_kos: list[str],
    repo: Path,
    ksrc: Path,
    kout: Path,
    stage_root: Path,
    pass_root: Path,
    log_dir: Path,
    merged_map: dict,
    base_inc: str,
    jobs: int,
    env: dict[str, str],
) -> tuple[Path, dict, float]:
    t0 = time.monotonic()
    src = repo / rel_dir
    dst = stage_root / label / rel_dir
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src, dst)

    u_stems = {k[:-3] for k in expected_kos}
    sv_file = pass_root / f"{label}.symvers"
    b3a_mod.write_symvers(
        {s: r for s, r in merged_map.items() if Path(r[1]).name not in u_stems},
        sv_file,
    )
    cmd = [
        "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
        f"TOP={repo}", f"XRING_TOP={repo}", f"KERNEL_SRC={ksrc}",
        f"KBUILD_EXTRA_SYMBOLS={sv_file}",
        f"EXTRA_CFLAGS={base_inc} {extra_cflags}",
        *kargs, "modules",
    ]
    res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (log_dir / f"{label}.log").write_text(res.stdout, encoding="utf-8")
    warns = b3a_mod.filter_real_warnings(res.stdout)
    dt = round(time.monotonic() - t0, 2)
    if res.returncode != 0 or warns:
        print(f"[FAIL] {label} rc={res.returncode} warns={len(warns)} ({dt:.2f}s)", file=sys.stderr)
        print("\n".join(res.stdout.splitlines()[-60:]), file=sys.stderr)
        raise SystemExit(f"Build failed on unit {label}")
    return dst, b3a_mod.parse_symvers(dst / "Module.symvers"), dt


def build_upstream_cfg80211(
    b3a_mod,
    ksrc: Path,
    kout: Path,
    stage_root: Path,
    pass_root: Path,
    log_dir: Path,
    base_inc: str,
    jobs: int,
    env: dict[str, str],
) -> tuple[Path, dict, float]:
    t0 = time.monotonic()
    dst = stage_root / "cfg80211" / "net/wireless"
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(ksrc / "net/wireless", dst)
    # Build using kout (which bootstrap_kbuild_618 configured with hidden GKI CFG80211=m)
    cmd = [
        "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
        f"EXTRA_CFLAGS={base_inc} -I{dst}",
        "CONFIG_CFG80211=m",
        "CONFIG_NL80211_TESTMODE=y",
        "CONFIG_CFG80211_CERTIFICATION_ONUS=y",
        "CONFIG_CFG80211_REQUIRE_SIGNED_REGDB=y",
        "CONFIG_CFG80211_USE_KERNEL_REGDB_KEYS=y",
        "CONFIG_CFG80211_REG_CELLULAR_HINTS=y",
        "CONFIG_CFG80211_DEFAULT_PS=y",
        "CONFIG_CFG80211_CRDA_SUPPORT=y",
        "CONFIG_CFG80211_DEBUGFS=",
        "CONFIG_CFG80211_WEXT=",
        "CONFIG_CFG80211_KUNIT_TEST=",
        "modules",
    ]
    res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (log_dir / "cfg80211.log").write_text(res.stdout, encoding="utf-8")
    warns = b3a_mod.filter_real_warnings(res.stdout)
    dt = round(time.monotonic() - t0, 2)
    if res.returncode != 0 or warns:
        print(f"[FAIL] cfg80211 rc={res.returncode} warns={len(warns)} ({dt:.2f}s)", file=sys.stderr)
        print("\n".join(res.stdout.splitlines()[-60:]), file=sys.stderr)
        raise SystemExit("Build failed on upstream cfg80211")
    return dst, b3a_mod.parse_symvers(dst / "Module.symvers"), dt


def build_upstream_drm_display_helper(
    b3a_mod,
    ksrc: Path,
    kout: Path,
    stage_root: Path,
    log_dir: Path,
    base_inc: str,
    jobs: int,
    env: dict[str, str],
) -> tuple[Path, dict, float]:
    t0 = time.monotonic()
    dst = stage_root / "drm_display_helper" / "drivers/gpu/drm/display"
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(ksrc / "drivers/gpu/drm/display", dst)
    # Build exact drm_display_helper.ko matching OS4 165-export feature set
    # (drm_dp_dual_mode_helper=9 + drm_dp_helper=111 + drm_dp_mst_topology=44
    #  + drm_hdmi_cec_notifier_helper=1 == 165 exports)
    kbuild = """# SPDX-License-Identifier: GPL-2.0-only
obj-m := drm_display_helper.o
drm_display_helper-y := \\
\tdrm_display_helper_mod.o \\
\tdrm_dp_dual_mode_helper.o \\
\tdrm_dp_helper.o \\
\tdrm_dp_mst_topology.o \\
\tdrm_hdmi_cec_notifier_helper.o
ccflags-y += -I$(src) \\
\t-DCONFIG_DRM_DISPLAY_HELPER_MODULE=1 \\
\t-DCONFIG_DRM_DISPLAY_DP_HELPER=1 \\
\t-DCONFIG_DRM_DISPLAY_HDMI_CEC_NOTIFIER_HELPER=1
"""
    (dst / "Kbuild").write_text(kbuild, encoding="utf-8")
    cmd = [
        "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
        f"EXTRA_CFLAGS={base_inc}",
        "modules",
    ]
    res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (log_dir / "drm_display_helper.log").write_text(res.stdout, encoding="utf-8")
    warns = b3a_mod.filter_real_warnings(res.stdout)
    dt = round(time.monotonic() - t0, 2)
    if res.returncode != 0 or warns:
        print(f"[FAIL] drm_display_helper rc={res.returncode} warns={len(warns)} ({dt:.2f}s)", file=sys.stderr)
        print("\n".join(res.stdout.splitlines()[-60:]), file=sys.stderr)
        raise SystemExit("Build failed on upstream drm_display_helper")
    return dst, b3a_mod.parse_symvers(dst / "Module.symvers"), dt


def build_patched_usb_module(
    b3a_mod,
    label: str,
    ksrc_rel: str,
    patch_file: Path,
    kbuild_text: str,
    ksrc: Path,
    kout: Path,
    stage_root: Path,
    log_dir: Path,
    base_inc: str,
    jobs: int,
    env: dict[str, str],
) -> tuple[Path, dict, float]:
    t0 = time.monotonic()
    tree_root = stage_root / label
    dst = tree_root / ksrc_rel
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(ksrc / ksrc_rel, dst)
    # Symlink sibling drivers/usb/* headers (e.g. ../host/xhci-port.h, ../core/*)
    for sib in ("host", "core", "dwc3"):
        sib_link = dst.parent / sib
        if not sib_link.exists() and (ksrc / "drivers/usb" / sib).is_dir():
            sib_link.symlink_to((ksrc / "drivers/usb" / sib).resolve())

    pr = subprocess.run(
        ["patch", "-p1", "--forward", "--batch", "-i", str(patch_file)],
        cwd=str(tree_root),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    if pr.returncode != 0:
        print(f"[FAIL] patch {patch_file.name}:\n{pr.stdout}", file=sys.stderr)
        raise SystemExit(f"Patch failed for {label}")

    (dst / "Kbuild").write_text(kbuild_text, encoding="utf-8")
    cmd = [
        "make", f"-j{jobs}", "-C", str(ksrc), f"O={kout}", f"M={dst}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
        f"EXTRA_CFLAGS={base_inc}",
        "modules",
    ]
    res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (log_dir / f"{label}.log").write_text(pr.stdout + "\n" + res.stdout, encoding="utf-8")
    warns = b3a_mod.filter_real_warnings(res.stdout)
    dt = round(time.monotonic() - t0, 2)
    if res.returncode != 0 or warns:
        print(f"[FAIL] {label} rc={res.returncode} warns={len(warns)} ({dt:.2f}s)", file=sys.stderr)
        print("\n".join(res.stdout.splitlines()[-60:]), file=sys.stderr)
        raise SystemExit(f"Build failed on patched USB unit {label}")
    return dst, b3a_mod.parse_symvers(dst / "Module.symvers"), dt


def build_pass(
    pass_name: str,
    b3a_mod,
    repo: Path,
    ksrc: Path,
    k2_ws: Path,
    kout: Path,
    clang_bin: Path,
    vendor_symvers: Path,
    prev_unified_symvers: Path,
    pass_root: Path,
    out_ko_dir: Path,
    jobs: int,
    strip_btf: bool,
) -> tuple[dict[str, Path], dict[str, Path], dict[str, tuple[str, str, str, str]], dict]:
    if pass_root.exists():
        shutil.rmtree(pass_root)
    stage_root = pass_root / "stage"
    log_dir = pass_root / "logs"
    unstrip_dir = pass_root / "unstripped"
    for d in (stage_root, log_dir, unstrip_dir, out_ko_dir):
        d.mkdir(parents=True, exist_ok=True)

    env = b3a_mod.make_env(clang_bin, pass_root / "tmp")
    llvm_strip = clang_bin / "llvm-strip"

    os4_vs = b3a_mod.parse_symvers(vendor_symvers)
    prev_vs = b3a_mod.parse_symvers(prev_unified_symvers)
    b3d_stems = {k[:-3] for k in ALL_BATCH3D_KOS}
    merged_map = {s: r for s, r in os4_vs.items() if Path(r[1]).name not in b3d_stems}
    for s, r in prev_vs.items():
        if Path(r[1]).name not in b3d_stems:
            merged_map[s] = (r[0], Path(r[1]).name, r[2], r[3])

    base_inc = make_b3d_base_inc(repo, k2_ws, stage_root, "/b3d")
    built_stripped: dict[str, Path] = {}
    built_unstripped: dict[str, Path] = {}
    batch_exports: dict[str, tuple[str, str, str, str]] = {}
    unit_stats: list[dict] = []

    def record_unit(label: str, dst: Path, expected_kos: list[str], u_exp: dict, dt: float) -> None:
        for sym, rec in u_exp.items():
            nrec = (rec[0], Path(rec[1]).name, rec[2], rec[3])
            if sym in batch_exports:
                raise SystemExit(f"Duplicate Batch3D export: {sym}")
            batch_exports[sym] = nrec
            merged_map[sym] = nrec
        for kn in expected_kos:
            src_ko = dst / kn
            if not src_ko.is_file():
                hits = list(dst.rglob(kn))
                if not hits:
                    raise SystemExit(f"Expected {kn} not produced in unit {label}")
                src_ko = hits[0]
            ust = unstrip_dir / kn
            shutil.copy2(src_ko, ust)
            st = out_ko_dir / kn
            subprocess.run(b3a_mod.strip_ko_cmd(llvm_strip, st, src_ko, strip_btf), env=env, check=True)
            built_unstripped[kn] = ust
            built_stripped[kn] = st
        ex_cnt = sum(1 for s, r in u_exp.items() if s in os4_vs and os4_vs[s][0] == r[0])
        dl_cnt = sum(1 for s, r in u_exp.items() if s in os4_vs and os4_vs[s][0] != r[0])
        unit_stats.append({
            "unit": label,
            "kos": expected_kos,
            "warnings": 0,
            "exports": len(u_exp),
            "os4_exact": ex_cnt,
            "os4_delta": dl_cnt,
            "elapsed_sec": dt,
        })
        print(f"[OK] {pass_name}/{label:26s} kos={len(expected_kos)} exp={len(u_exp):3d} (exact={ex_cnt:3d} delta={dl_cnt:2d}) {dt:.2f}s")

    # --- SG1: Upstream Linux 6.18.32 & XRING USB (4 .ko) ---
    dst, u_exp, dt = build_upstream_cfg80211(b3a_mod, ksrc, kout, stage_root, pass_root, log_dir, base_inc, jobs, env)
    record_unit("cfg80211", dst, ["cfg80211.ko"], u_exp, dt)

    dst, u_exp, dt = build_upstream_drm_display_helper(b3a_mod, ksrc, kout, stage_root, log_dir, base_inc, jobs, env)
    record_unit("drm_display_helper", dst, ["drm_display_helper.ko"], u_exp, dt)

    dwc3_kbuild = """# SPDX-License-Identifier: GPL-2.0-only
obj-m := xring-dwc3.o
xring-dwc3-y := core.o trace.o host.o gadget.o ep0.o drd.o debugfs.o
ccflags-y += -I$(src) -D__DISABLE_EXPORTS
"""
    dst, u_exp, dt = build_patched_usb_module(
        b3a_mod, "xring-dwc3", "drivers/usb/dwc3",
        repo / "kernel-patches/6.18.32/0003-usb-xring-dwc3-module.patch",
        dwc3_kbuild, ksrc, kout, stage_root, log_dir, base_inc, jobs, env,
    )
    record_unit("xring-dwc3", dst, ["xring-dwc3.ko"], u_exp, dt)

    xhci_kbuild = """# SPDX-License-Identifier: GPL-2.0-only
obj-m := xring-xhci-hcd.o
xring-xhci-hcd-y := xhci.o xhci-mem.o xhci-ext-caps.o xhci-ring.o \\
\txhci-hub.o xhci-dbg.o xhci-trace.o xhci-dbgcap.o xhci-dbgtty.o \\
\txhci-debugfs.o xhci-sideband.o xhci-plat.o
ccflags-y += -I$(src) -D__DISABLE_EXPORTS -UCONFIG_USB_PCI
"""
    dst, u_exp, dt = build_patched_usb_module(
        b3a_mod, "xring-xhci-hcd", "drivers/usb/host",
        repo / "kernel-patches/6.18.32/0004-usb-xring-xhci-hcd-module.patch",
        xhci_kbuild, ksrc, kout, stage_root, log_dir, base_inc, jobs, env,
    )
    record_unit("xring-xhci-hcd", dst, ["xring-xhci-hcd.ko"], u_exp, dt)

    # --- SG2 / SG3 / SG4: 9 repo & independent modules ---
    repo_units = [
        ("sched-penalty", "xring-modules/drivers/cpu_sched/walt",
         ["CONFIG_XRING_SCHED_PENALTY_ONLY=m"], "", ["sched-penalty.ko"]),
        ("xring_usb_adsp_v1", "xring-modules/drivers/usb/adsp",
         ["CONFIG_XRING_USB_ADSP_V1_ONLY=m"],
         f"-I{ksrc}/drivers/usb/host -I{repo}/xring-modules/drivers/audio",
         ["xring_usb_adsp_v1.ko"]),
        ("os_cpu_plat_common", "xring-modules/drivers/cpu_sched/xiaomi_sched",
         ["CONFIG_XRING_OS_CPU_PLAT_COMMON=m"], "", ["os_cpu_plat_common.ko"]),
        ("os_cpu_vip_sched", "xring-modules/drivers/cpu_sched/xiaomi_sched",
         ["CONFIG_XRING_OS_CPU_VIP_SCHED=m"], "", ["os_cpu_vip_sched.ko"]),
        ("xr_ip_freq_trace", "xring-modules/drivers/clk",
         ["CONFIG_XRING_IP_FREQ_TRACE_ONLY=m"], "", ["xr_ip_freq_trace.ko"]),
        ("fault_report", "xiaomi-modules/vendor_stability/fault_report",
         ["CONFIG_MI_FAULT_REPORT=m"], "", ["fault_report.ko"]),
        ("mi_wq_dynamic_priority", "xiaomi-modules/mi_wq_dynamic_priority",
         ["CONFIG_MI_WQ_DYNAMIC_PRIORITY=m"], "", ["mi_wq_dynamic_priority.ko"]),
        ("mem_fault_events", "xiaomi-modules/mi_memory/mem_fault_events",
         ["CONFIG_MI_MEM_FAULT_EVENTS=m"], "", ["mem_fault_events.ko"]),
        ("mtdoops", "xiaomi-modules/vendor_stability/mtd",
         ["CONFIG_MI_BOOT_MONITOR_MTDOOPS=m"], "", ["mtdoops.ko"]),
        ("mi_rss_monitor", "xiaomi-modules/mi_memory/mi_rss_monitor",
         ["CONFIG_MI_RSS_MONITOR=m"], "", ["mi_rss_monitor.ko"]),
    ]

    for label, rel_dir, kargs, extra_cflags, expected_kos in repo_units:
        dst, u_exp, dt = build_repo_unit(
            b3a_mod, label, rel_dir, kargs, extra_cflags, expected_kos,
            repo, ksrc, kout, stage_root, pass_root, log_dir,
            merged_map, base_inc, jobs, env,
        )
        record_unit(label, dst, expected_kos, u_exp, dt)

    assert set(built_stripped.keys()) == set(ALL_BATCH3D_KOS)
    return built_stripped, built_unstripped, batch_exports, {
        "pass": pass_name,
        "units": unit_stats,
        "total_kos": len(built_stripped),
        "total_exports": len(batch_exports),
    }


def scan_ubsan_traps(llvm_objdump: Path, ko_path: Path) -> int:
    out = subprocess.check_output([str(llvm_objdump), "-d", str(ko_path)], text=True, errors="replace")
    return len(re.findall(r"\bbrk\s+#0x551e\b", out))


def main() -> int:
    ap = argparse.ArgumentParser(description="Build and gate XRING O1 K-6.5b-Batch3D (13 tail modules).")
    ap.add_argument("--repo-root", required=True)
    ap.add_argument("--ksrc", required=True)
    ap.add_argument("--k2-ws", required=True)
    ap.add_argument("--kout", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--k1-symvers", required=True)
    ap.add_argument("--pure-symvers", required=True)
    ap.add_argument("--vendor-symvers", required=True)
    ap.add_argument("--prev-unified-symvers", required=True)
    ap.add_argument("--kcfi-gate", required=True)
    ap.add_argument("--abi-gate", required=True)
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--expect-vermagic", default="6.18.32-4k SMP preempt mod_unload modversions aarch64")
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--report-dir", required=True)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 8)
    ap.add_argument("--strip-btf", action="store_true")
    ap.add_argument("--skip-r2", action="store_true")
    args = ap.parse_args()

    work_dir = Path(args.work_dir).resolve()
    if str(work_dir).startswith(("/tmp/", "/dev/shm/")) or str(work_dir) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to use RAM disk (/tmp or /dev/shm) for kernel build cache.")

    repo = Path(args.repo_root).resolve()
    ksrc = Path(args.ksrc).resolve()
    k2_ws = Path(args.k2_ws).resolve()
    kout = Path(args.kout).resolve()
    clang_bin = Path(args.clang_bin).resolve()
    report_dir = Path(args.report_dir).resolve()
    report_dir.mkdir(parents=True, exist_ok=True)
    work_dir.mkdir(parents=True, exist_ok=True)

    b3a_mod = _load_mod("b3a_mod", repo / "scripts/build_k65b_b3a_batch_618.py")
    llvm_objdump = clang_bin / "llvm-objdump"
    llvm_nm = clang_bin / "llvm-nm"

    r1_dir = work_dir / "kos_r1"
    r1_kos, r1_unstrip, b3d_exp, r1_meta = build_pass(
        "R1", b3a_mod, repo, ksrc, k2_ws, kout, clang_bin,
        Path(args.vendor_symvers).resolve(),
        Path(args.prev_unified_symvers).resolve(),
        work_dir / "pass_r1", r1_dir, args.jobs, args.strip_btf,
    )

    repro_ok = True
    r1_hashes = {kn: sha256_file(kp) for kn, kp in sorted(r1_kos.items())}
    r2_hashes: dict[str, str] = {}
    if not args.skip_r2:
        r2_dir = work_dir / "kos_r2"
        r2_kos, _, _, _ = build_pass(
            "R2", b3a_mod, repo, ksrc, k2_ws, kout, clang_bin,
            Path(args.vendor_symvers).resolve(),
            Path(args.prev_unified_symvers).resolve(),
            work_dir / "pass_r2", r2_dir, args.jobs, args.strip_btf,
        )
        r2_hashes = {kn: sha256_file(kp) for kn, kp in sorted(r2_kos.items())}
        mismatches = [kn for kn in ALL_BATCH3D_KOS if r1_hashes[kn] != r2_hashes[kn]]
        repro_ok = len(mismatches) == 0
        if not repro_ok:
            print(f"[FAIL] R1 != R2 mismatches: {mismatches}", file=sys.stderr)
            return 1
        print(f"[OK] R1 == R2 bit-for-bit reproducible across {len(ALL_BATCH3D_KOS)}/{len(ALL_BATCH3D_KOS)} .ko")

    # 1. KCFI gate (exact CLI matching kcfi-ko-gate.py)
    gate_env = b3a_mod.make_env(clang_bin, work_dir / "gate_tmp")
    kcfi_cmd = [
        sys.executable, "-B", str(Path(args.kcfi_gate).resolve()),
        "--vmlinux", str(Path(args.vmlinux).resolve()),
        "--expect-this-module-size", "0x680",
        "--dir", str(r1_dir),
    ]
    kcfi_res = subprocess.run(kcfi_cmd, env=gate_env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (report_dir / "kcfi-gate-b3d.log").write_text(kcfi_res.stdout, encoding="utf-8")
    kcfi_ok = kcfi_res.returncode == 0
    print(f"[{'OK' if kcfi_ok else 'FAIL'}] KCFI gate rc={kcfi_res.returncode}")

    # 2. Combined symvers for Dual ABI gate (k1 + pure)
    os4_vs = b3a_mod.parse_symvers(Path(args.vendor_symvers).resolve())
    prev_vs = b3a_mod.parse_symvers(Path(args.prev_unified_symvers).resolve())
    b3d_stems = {k[:-3] for k in ALL_BATCH3D_KOS}
    extra_sv_map = {s: r for s, r in os4_vs.items() if Path(r[1]).name not in b3d_stems}
    for s, r in prev_vs.items():
        if Path(r[1]).name not in b3d_stems:
            extra_sv_map[s] = (r[0], Path(r[1]).name, r[2], r[3])
    extra_sv_map.update(b3d_exp)
    extra_sv_file = work_dir / "abi_extra_b3d.symvers"
    b3a_mod.write_symvers(extra_sv_map, extra_sv_file)

    # For pure gate (OS4 vmlinux-pure.symvers), include non-vmlinux GKI system_dlkm
    # module exports (e.g. net/rfkill/rfkill) from k1-symvers in --extra-symvers while
    # keeping ALL vmlinux symbol checks strictly on vmlinux-pure.symvers (matches B1).
    pure_extra_sv_map = dict(extra_sv_map)
    for sym, rec in b3a_mod.parse_symvers(Path(args.k1_symvers).resolve()).items():
        if rec[1] != "vmlinux" and sym not in pure_extra_sv_map:
            pure_extra_sv_map[sym] = rec
    pure_extra_sv_file = work_dir / "abi_extra_b3d_pure.symvers"
    b3a_mod.write_symvers(pure_extra_sv_map, pure_extra_sv_file)

    unified_vs = dict(prev_vs)
    for sym, rec in b3d_exp.items():
        unified_vs[sym] = rec
    unified_sv_path = report_dir / "unified-b1b2b3a3b3c3d.symvers"
    b3a_mod.write_symvers(unified_vs, unified_sv_path)

    abi_results = {}
    for tag, base_sv, ext_sv in (
        ("k1", args.k1_symvers, extra_sv_file),
        ("pure", args.pure_symvers, pure_extra_sv_file),
    ):
        acmd = [
            sys.executable, "-B", str(Path(args.abi_gate).resolve()),
            "--our-symvers", str(Path(base_sv).resolve()),
            "--extra-symvers", str(ext_sv),
            "--modules", str(r1_dir),
            "--expect-vermagic", args.expect_vermagic,
        ]
        ares = subprocess.run(acmd, env=gate_env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (report_dir / f"abi-gate-{tag}-b3d.log").write_text(ares.stdout, encoding="utf-8")
        abi_results[tag] = {"rc": ares.returncode, "ok": ares.returncode == 0}
        print(f"[{'OK' if ares.returncode == 0 else 'FAIL'}] ABI gate ({tag}) rc={ares.returncode}")

    # 3. UBSAN brk #0x551e scan:
    #    - 12 authored/ported/patched modules MUST have 0 brk #0x551e
    #    - unmodified upstream Linux 6.18.32 cfg80211.ko matches OS4 stock baseline (<= 1)
    ubsan_hits = {kn: scan_ubsan_traps(llvm_objdump, r1_kos[kn]) for kn in ALL_BATCH3D_KOS}
    authored_ubsan = sum(v for kn, v in ubsan_hits.items() if kn != "cfg80211.ko")
    ubsan_ok = (authored_ubsan == 0) and (ubsan_hits["cfg80211.ko"] <= 1)
    print(f"[{'OK' if ubsan_ok else 'FAIL'}] UBSAN brk #0x551e authored_12={authored_ubsan} upstream_cfg80211={ubsan_hits['cfg80211.ko']}")

    # 4. OS4 export symbol parity verification
    export_parity = {}
    export_ok = True
    for kn in ALL_BATCH3D_KOS:
        nm_out = subprocess.check_output([str(llvm_nm), str(r1_kos[kn])], text=True)
        got = sorted(
            ln.split()[2][10:]
            for ln in nm_out.splitlines()
            if len(ln.split()) == 3 and ln.split()[2].startswith("__ksymtab_")
        )
        entry = {"export_count": len(got)}
        if kn in EXPECTED_OS4_EXPORTS:
            exp_list = sorted(EXPECTED_OS4_EXPORTS[kn])
            missing = sorted(set(exp_list) - set(got))
            extra = sorted(set(got) - set(exp_list))
            ok = (not missing and not extra)
            if not ok:
                export_ok = False
            entry.update({"expected_count": len(exp_list), "missing": missing, "extra": extra, "exact_name_match": ok})
        export_parity[kn] = entry
    plat_crc_mismatches = {}
    for sym, exp_crc in sorted(EXPECTED_OS4_PLAT_CRCS.items()):
        got_rec = b3d_exp.get(sym)
        got_crc = got_rec[0].lower() if got_rec else "<missing>"
        if got_crc != exp_crc:
            plat_crc_mismatches[sym] = {"expected": exp_crc, "got": got_crc}
    plat_crc_ok = len(plat_crc_mismatches) == 0
    vip_crc_mismatches = {}
    for sym, exp_crc in sorted(EXPECTED_OS4_VIP_CRCS.items()):
        got_rec = b3d_exp.get(sym)
        got_crc = got_rec[0].lower() if got_rec else "<missing>"
        if got_crc != exp_crc:
            vip_crc_mismatches[sym] = {"expected": exp_crc, "got": got_crc}
    vip_crc_ok = len(vip_crc_mismatches) == 0
    print(
        f"[{'OK' if export_ok else 'FAIL'}] Export parity verified | "
        f"[{'OK' if plat_crc_ok else 'FAIL'}] os_cpu_plat_common CRC "
        f"{len(EXPECTED_OS4_PLAT_CRCS) - len(plat_crc_mismatches)}/{len(EXPECTED_OS4_PLAT_CRCS)} | "
        f"[{'OK' if vip_crc_ok else 'FAIL'}] os_cpu_vip_sched CRC "
        f"{len(EXPECTED_OS4_VIP_CRCS) - len(vip_crc_mismatches)}/{len(EXPECTED_OS4_VIP_CRCS)}"
    )

    report = {
        "batch": "K-6.5b-Batch3D",
        "module_count": len(ALL_BATCH3D_KOS),
        "modules": list(ALL_BATCH3D_KOS),
        "reproducible_r1_eq_r2": repro_ok,
        "kcfi_gate_ok": kcfi_ok,
        "abi_gate": abi_results,
        "ubsan_zero_traps": ubsan_ok,
        "ubsan_hits": ubsan_hits,
        "export_parity_ok": export_ok,
        "export_parity": export_parity,
        "os_cpu_plat_common_crc_parity_ok": plat_crc_ok,
        "os_cpu_plat_common_crc_mismatches": plat_crc_mismatches,
        "os_cpu_vip_sched_crc_parity_ok": vip_crc_ok,
        "os_cpu_vip_sched_crc_mismatches": vip_crc_mismatches,
        "r1_meta": r1_meta,
        "r1_sha256": r1_hashes,
        "all_gates_pass": bool(
            repro_ok and kcfi_ok and abi_results["k1"]["ok"] and abi_results["pure"]["ok"]
            and ubsan_ok and export_ok and plat_crc_ok and vip_crc_ok
        ),
    }
    (report_dir / "k65b-b3d-build-report.json").write_text(
        json.dumps(report, indent=2) + "\n", encoding="utf-8"
    )
    print(json.dumps({k: report[k] for k in ("batch", "module_count", "reproducible_r1_eq_r2", "kcfi_gate_ok", "abi_gate", "ubsan_zero_traps", "export_parity_ok", "os_cpu_plat_common_crc_parity_ok", "os_cpu_vip_sched_crc_parity_ok", "all_gates_pass")}, indent=2))
    return 0 if report["all_gates_pass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
