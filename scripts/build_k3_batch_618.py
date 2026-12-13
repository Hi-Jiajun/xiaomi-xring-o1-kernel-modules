#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Deterministic Clean R1 + Clean R2 Build & L2 Gate Orchestrator for K-3 Batch.

Builds the 4 K-3 core drivers + 7 open-source companions on Linux 6.18.32-4k:
  Core K-3 batch:
    - xring_sys_pm.ko             (xring-modules/drivers/pm)
    - xr_cpuidle.ko               (xring-modules/drivers/cpuidle)
    - xring_mpam.ko               (xring-modules/drivers/cpu_sched/mpam)
    - wlan_drv_gen4m_eap_6639.ko  (xring-modules/drivers/connectivity/wlan/core/gen4m)
  Open-source runtime/telemetry companions:
    - securelib.ko, xr_timestamp.ko, xr_vote_mng.ko, xr_pm_comm.ko
    - l3_lp_ctrl.ko, dsu_pmu.ko, xring_amu.ko
  Plus test-only KUnit & QEMU modules in separate qemu_test_kos/ directory.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def make_env(clang_bin: Path) -> dict[str, str]:
    env = dict(os.environ)
    env["PATH"] = f"{clang_bin}:{env.get('PATH', '')}"
    env["LC_ALL"] = "C"
    env["TZ"] = "UTC"
    env["SOURCE_DATE_EPOCH"] = "1700000000"
    env["KBUILD_BUILD_TIMESTAMP"] = "Tue Nov 14 22:13:20 UTC 2023"
    env["KBUILD_BUILD_USER"] = "builder"
    env["KBUILD_BUILD_HOST"] = "dijun"
    env["KBUILD_GENDWARFKSYMS_STABLE"] = "1"
    env["DRIVER_BUILD_DATE"] = "20231114221320"
    return env


def merge_symvers(paths: list[Path], out_path: Path) -> Path:
    merged: dict[str, str] = {}
    for p in paths:
        if not p or not p.is_file():
            continue
        for ln in p.read_text(encoding="utf-8", errors="replace").splitlines():
            cols = ln.split("\t")
            if len(cols) >= 3 and cols[0].startswith("0x"):
                merged[cols[1]] = ln
    out_path.write_text(
        "\n".join(merged[k] for k in sorted(merged)) + ("\n" if merged else ""),
        encoding="utf-8",
    )
    return out_path


def stage_copy(src: Path, dst: Path) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst, symlinks=True)
    for p in list(dst.rglob("*")):
        if p.is_symlink() and not p.exists():
            orig = src / p.relative_to(dst)
            if orig.exists():
                p.unlink()
                p.symlink_to(orig.resolve())


def build_std_module(
    ws_dir: Path,
    kout: Path,
    repo: Path,
    rel_dir: str,
    stage: Path,
    clang_bin: Path,
    extra_symvers: Path,
    extra_vars: list[str],
    jobs: int,
    use_compat_hdr: bool,
    log_path: Path,
) -> dict:
    src_orig = repo / rel_dir
    mod_stage = stage / rel_dir.replace("/", "__")
    stage_copy(src_orig, mod_stage)
    common = ws_dir / "common"
    env = make_env(clang_bin)
    inc_flags = [
        f"-I{ws_dir / 'xring_dt_inc'}",
        f"-I{ws_dir / 'xring-uapi'}",
        f"-I{ws_dir / 'xring-modules/include'}",
        f"-I{ws_dir / 'xring-modules/include/soc/xring/securelib'}",
        f"-I{ws_dir / 'xring-modules/include/inc'}",
        f"-I{ws_dir / 'xring-modules/drivers/cpu_sched/mpam/include'}",
        f"-I{ws_dir / 'platform/O1'}",
        f"-I{ws_dir / 'include'}",
        f"-ffile-prefix-map={stage}=.",
        f"-ffile-prefix-map={ws_dir}=.",
        "-fno-ident",
    ]
    if use_compat_hdr:
        inc_flags.append("-Wno-missing-prototypes")
        inc_flags.append(f"-include {ws_dir / 'include/xring_kcompat_618.h'}")

    cmd = [
        "make", "-C", str(common), f"O={kout}", f"M={mod_stage}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
        f"KERNEL_SRC={common}", f"TOP={ws_dir}", f"ROOT_DIR={ws_dir}",
        f"EXTRA_CFLAGS={' '.join(inc_flags)}",
        f"KBUILD_EXTRA_SYMBOLS={extra_symvers}",
        *extra_vars,
        f"-j{jobs}", "modules",
    ]
    t0 = time.monotonic()
    proc = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    dt = round(time.monotonic() - t0, 2)
    log_path.write_text(proc.stdout, encoding="utf-8")
    kos = sorted(mod_stage.rglob("*.ko"))
    ok = (proc.returncode == 0) and (len(kos) > 0)
    return {
        "rel_dir": rel_dir,
        "rc": proc.returncode,
        "ok": ok,
        "kos": [str(k) for k in kos],
        "ko_names": [k.name for k in kos],
        "symvers": str(mod_stage / "Module.symvers"),
        "elapsed_sec": dt,
        "log": str(log_path),
        "tail": "\n".join(proc.stdout.splitlines()[-30:]) if not ok else "",
    }


def build_gen4m_module(
    ws_dir: Path,
    kout: Path,
    repo: Path,
    stage: Path,
    clang_bin: Path,
    extra_symvers: Path,
    jobs: int,
    cn_6g_ext_default: int,
    log_path: Path,
) -> dict:
    src_root = stage / "gen4m_src"
    if src_root.exists():
        shutil.rmtree(src_root)
    (src_root / "xring-modules/drivers/connectivity/wlan/core").mkdir(parents=True)
    for sub in (
        "xring-modules/include",
        "xring-modules/drivers/connectivity/connfem",
        "xring-modules/drivers/connectivity/conninfra",
        "xring-modules/drivers/connectivity/wlan/adaptor",
        "xring-modules/drivers/connectivity/wlan/core/gen4m",
    ):
        if sub.endswith("gen4m"):
            stage_copy(repo / sub, src_root / sub)
        else:
            (src_root / sub).symlink_to((repo / sub).resolve())

    gen4m = src_root / "xring-modules/drivers/connectivity/wlan/core/gen4m"
    common = ws_dir / "common"
    env = make_env(clang_bin)
    cmd = [
        "make", "-C", str(common), f"O={kout}", f"M={gen4m}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
        f"KBUILD_EXTRA_SYMBOLS={extra_symvers}",
        "TARGET_BUILD_VARIANT=user",
        "SEGMENT=SP",
        "MODULE_NAME=wlan_drv_gen4m_eap_6639",
        f"TOP={src_root}",
        f"ROOT_DIR={src_root}",
        f"CONFIG_MTK_WIFI_CONNV3_PATH={src_root / 'xring-modules/drivers/connectivity/conninfra'}",
        f"CFG_SUPPORT_CN_6G_EXT={cn_6g_ext_default}",
        f"DRIVER_BUILD_DATE={env['DRIVER_BUILD_DATE']}",
        f"-j{jobs}", "modules",
    ]
    t0 = time.monotonic()
    proc = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    dt = round(time.monotonic() - t0, 2)
    log_path.write_text(proc.stdout, encoding="utf-8")
    ko = gen4m / "wlan_drv_gen4m_eap_6639.ko"
    ok = (proc.returncode == 0) and ko.is_file()
    warn_lines = [ln for ln in proc.stdout.splitlines() if ": warning:" in ln]
    return {
        "rel_dir": "xring-modules/drivers/connectivity/wlan/core/gen4m",
        "rc": proc.returncode,
        "ok": ok,
        "kos": [str(ko)] if ok else [],
        "ko_names": [ko.name] if ok else [],
        "symvers": str(gen4m / "Module.symvers"),
        "warnings": len(warn_lines),
        "elapsed_sec": dt,
        "log": str(log_path),
        "tail": "\n".join(proc.stdout.splitlines()[-30:]) if not ok else "",
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Build & verify K-3 Linux 6.18.32-4k batch.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--work-dir", required=True, help="Bootstrapped kbuild dir on NVMe.")
    ap.add_argument("--out-dir", required=True, help="Output dir for .ko artifacts & reports.")
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--our-symvers", required=True)
    ap.add_argument("--pure-symvers", default="")
    ap.add_argument("--extra-symvers", required=True, help="OS4.0.5.0 vendor-modules.symvers.")
    ap.add_argument("--kcfi-gate", required=True)
    ap.add_argument("--abi-gate", required=True)
    ap.add_argument("--stock-gen4m", default="")
    ap.add_argument("--stock-vdlkm-dir", default="")
    ap.add_argument("--stock-vboot-dir", default="")
    ap.add_argument("--stock-sdlkm-dir", default="")
    ap.add_argument("--repro", action="store_true", help="Run Clean R1 + Clean R2 check.")
    ap.add_argument("--verify-cn-ext0", action="store_true", help="Also build CFG_SUPPORT_CN_6G_EXT=0 scratch fallback variant and verify default==0.")
    ap.add_argument("--verify-cn-ext1", action="store_true", help="Legacy alias for --verify-cn-ext0 (verifies opt-out fallback alongside v4.1 default==1).")
    ap.add_argument("--skip-gen4m", action="store_true", help="Skip gen4m (quick iteration only).")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 8)
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    work = Path(args.work_dir).resolve()
    if str(work).startswith(("/tmp/", "/dev/shm/")) or str(work) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to write build scratch into RAM disk (/tmp or /dev/shm).")
    out_dir = Path(args.out_dir).resolve()
    log_dir = out_dir / "logs"
    ko_dir = out_dir / "k3_kos"
    unstr_dir = work / "unstripped_r1"
    test_ko_dir = out_dir / "qemu_test_kos"
    for d in (out_dir, log_dir, ko_dir, unstr_dir, test_ko_dir):
        d.mkdir(parents=True, exist_ok=True)
    for p in list(ko_dir.glob("*.ko")) + list(test_ko_dir.glob("*.ko")):
        p.unlink()

    ws_dir = work / "k2_ws"
    kout = work / "kbuild_618_o"
    clang_bin = Path(args.clang_bin).resolve()
    llvm_strip = clang_bin / "llvm-strip"
    vendor_sv = Path(args.extra_symvers).resolve()

    prod_targets = [
        ("xring-modules/secure/securelib", ["CONFIG_SECURE_LIB=m"], True),
        ("xring-modules/drivers/timestamp", ["CONFIG_XRING_TIMESTAMP=m"], True),
        ("xring-modules/drivers/vote_mng", ["CONFIG_XRING_VOTE_MNG=m"], True),
        ("xring-modules/drivers/pm_comm", ["CONFIG_XRING_PM_COMM=m"], True),
        ("xring-modules/drivers/pm", ["CONFIG_XRING_SYS_PM=m"], False),
        ("xring-modules/drivers/l3/l3_lp_ctrl", ["CONFIG_XRING_L3_LP_CTRL=m"], True),
        ("xring-modules/drivers/cpuidle", ["CONFIG_XRING_CPUIDLE=m"], False),
        ("xring-modules/drivers/dsu_pmu", ["CONFIG_XRING_DSU_PMU=m", "CONFIG_XRING_DSU_PMU_EVENT_COUNTER_64BITS=y"], True),
        ("xring-modules/drivers/cpu_sched/amu", ["CONFIG_XRING_AMU=m"], True),
        ("xring-modules/drivers/cpu_sched/mpam", ["CONFIG_XRING_MPAM=m"], False),
    ]

    passes = ["r1", "r2"] if args.repro else ["r1"]
    pass_hashes_str: dict[str, dict[str, str]] = {}
    pass_hashes_raw: dict[str, dict[str, str]] = {}
    r1_records: list[dict] = []
    local_exports_sv = out_dir / "k3-local-exports.symvers"
    all_built_ok = True

    for p_name in passes:
        stage = work / "stage_k3_canonical"
        if stage.exists():
            shutil.rmtree(stage)
        stage.mkdir(parents=True)
        pass_hashes_str[p_name] = {}
        pass_hashes_raw[p_name] = {}
        built_svs: list[Path] = []

        for rel_d, evars, compat in prod_targets:
            merged_sv = merge_symvers([vendor_sv, *built_svs], stage / "active.symvers")
            slug = rel_d.replace("/", "_")
            res = build_std_module(
                ws_dir, kout, repo, rel_d, stage, clang_bin,
                merged_sv, evars, args.jobs, compat,
                log_dir / f"build_{p_name}_{slug}.log",
            )
            if p_name == "r1":
                r1_records.append(res)
            if res["ok"]:
                svp = Path(res["symvers"])
                if svp.is_file() and svp.stat().st_size > 0:
                    built_svs.append(svp)
                for ks in res["kos"]:
                    kp = Path(ks)
                    st_p = stage / f"{kp.name}.stripped"
                    subprocess.run([str(llvm_strip), "--strip-debug", str(kp), "-o", str(st_p)], check=True)
                    pass_hashes_raw[p_name][kp.name] = sha256_file(kp)
                    pass_hashes_str[p_name][kp.name] = sha256_file(st_p)
                    if p_name == "r1":
                        shutil.copy2(st_p, ko_dir / kp.name)
                        shutil.copy2(kp, unstr_dir / f"{kp.stem}.unstripped.ko")
            else:
                all_built_ok = False
            print(f"[{p_name.upper()} {'PASS' if res['ok'] else 'FAIL'}] {rel_d:<42} kos={res['ko_names']} ({res['elapsed_sec']}s)")
            if not res["ok"]:
                print(res["tail"], file=sys.stderr)

        if not args.skip_gen4m:
            gres = build_gen4m_module(
                ws_dir, kout, repo, stage, clang_bin, vendor_sv,
                args.jobs, 1, log_dir / f"build_{p_name}_gen4m.log",
            )
            if p_name == "r1":
                r1_records.append(gres)
            if gres["ok"]:
                kp = Path(gres["kos"][0])
                st_p = stage / f"{kp.name}.stripped"
                subprocess.run([str(llvm_strip), "--strip-debug", str(kp), "-o", str(st_p)], check=True)
                pass_hashes_raw[p_name][kp.name] = sha256_file(kp)
                pass_hashes_str[p_name][kp.name] = sha256_file(st_p)
                if p_name == "r1":
                    shutil.copy2(st_p, ko_dir / kp.name)
                    shutil.copy2(kp, unstr_dir / f"{kp.stem}.unstripped.ko")
            else:
                all_built_ok = False
            print(f"[{p_name.upper()} {'PASS' if gres['ok'] else 'FAIL'}] gen4m (user, v4.1 cn_6ghz_ext=1)           kos={gres['ko_names']} warn={gres.get('warnings', 0)} ({gres['elapsed_sec']}s)")
            if not gres["ok"]:
                print(gres["tail"], file=sys.stderr)

        if p_name == "r1":
            merge_symvers(built_svs, local_exports_sv)
            # Also build KUnit + QEMU test-only modules into separate qemu_test_kos/
            tres = build_std_module(
                ws_dir, kout, repo, "tests/kunit", stage, clang_bin,
                vendor_sv, [], args.jobs, False, log_dir / "build_r1_tests_kunit.log",
            )
            if tres["ok"]:
                for ks in tres["kos"]:
                    kp = Path(ks)
                    st_p = test_ko_dir / kp.name
                    subprocess.run([str(llvm_strip), "--strip-debug", str(kp), "-o", str(st_p)], check=True)
            else:
                all_built_ok = False
                print(tres["tail"], file=sys.stderr)
            print(f"[R1 {'PASS' if tres['ok'] else 'FAIL'}] tests/kunit (test-only)                    kos={tres['ko_names']} ({tres['elapsed_sec']}s)")
            tk3_sv = merge_symvers([vendor_sv, *built_svs], stage / "tk3.symvers")
            tk3 = build_std_module(
                ws_dir, kout, repo, "tests/kunit_k3", stage, clang_bin,
                tk3_sv, [], args.jobs, False, log_dir / "build_r1_tests_kunit_k3.log",
            )
            if tk3["ok"]:
                for ks in tk3["kos"]:
                    kp = Path(ks)
                    subprocess.run([str(llvm_strip), "--strip-debug", str(kp), "-o", str(test_ko_dir / kp.name)], check=True)
                mock_sv = Path(tk3["symvers"])
                if mock_sv.is_file():
                    shutil.copy2(mock_sv, out_dir / "k3-walt-mock.symvers")
            else:
                all_built_ok = False
                print(tk3["tail"], file=sys.stderr)
            print(f"[R1 {'PASS' if tk3['ok'] else 'FAIL'}] tests/kunit_k3 (test-only)                 kos={tk3['ko_names']} ({tk3['elapsed_sec']}s)")
            for extra_rel, extra_v in (
                ("xring-modules/helloworld", ["CONFIG_HELLO_SAMPLE=m"]),
                ("xring-modules/helloworld_dep", ["CONFIG_HELLO_DEP_SAMPLE=m"]),
            ):
                msv = merge_symvers([vendor_sv, *built_svs, stage / "xring-modules__helloworld/Module.symvers"], stage / "test.symvers")
                hres = build_std_module(
                    ws_dir, kout, repo, extra_rel, stage, clang_bin,
                    msv, extra_v, args.jobs, True, log_dir / f"build_r1_{extra_rel.replace('/', '_')}.log",
                )
                if hres["ok"]:
                    for ks in hres["kos"]:
                        kp = Path(ks)
                        subprocess.run([str(llvm_strip), "--strip-debug", str(kp), "-o", str(test_ko_dir / kp.name)], check=True)

    repro_ok = True
    repro_mismatches = []
    if args.repro:
        for kname in sorted(set(pass_hashes_str["r1"]) | set(pass_hashes_str["r2"])):
            s1, s2 = pass_hashes_str["r1"].get(kname), pass_hashes_str["r2"].get(kname)
            u1, u2 = pass_hashes_raw["r1"].get(kname), pass_hashes_raw["r2"].get(kname)
            if s1 != s2 or u1 != u2:
                repro_ok = False
                repro_mismatches.append({"ko": kname, "str_r1": s1, "str_r2": s2, "raw_r1": u1, "raw_r2": u2})

    # L2 gates on production k3_kos/
    gates_ok = all_built_ok and repro_ok
    gate_results: dict[str, bool] = {}

    def run_gate(name: str, cmd: list[str], log_file: Path) -> bool:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        log_file.write_text(p.stdout, encoding="utf-8")
        ok = p.returncode == 0
        gate_results[name] = ok
        print(f"[{'PASS' if ok else 'FAIL'}] {name} (rc={p.returncode})")
        if not ok:
            print("\n".join(p.stdout.splitlines()[-30:]), file=sys.stderr)
        return ok

    if all_built_ok:
        gates_ok &= run_gate(
            "kcfi_ko_gate",
            [sys.executable, "-B", args.kcfi_gate, "--dir", str(ko_dir),
             "--vmlinux", args.vmlinux, "--json", str(out_dir / "k3-kcfi-gate.json")],
            log_dir / "l2_k3_kcfi_gate.log",
        )
        gates_ok &= run_gate(
            "abi_gate_k1_symvers",
            [sys.executable, "-B", args.abi_gate,
             "--our-symvers", args.our_symvers,
             "--extra-symvers", str(vendor_sv),
             "--modules", str(ko_dir),
             "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
             "--json", str(out_dir / "k3-abi-gate-k1.json"),
             "--out", str(out_dir / "k3-abi-gate-k1.md")],
            log_dir / "l2_k3_abi_gate_k1.log",
        )
        if args.pure_symvers and Path(args.pure_symvers).is_file():
            gates_ok &= run_gate(
                "abi_gate_pure_symvers",
                [sys.executable, "-B", args.abi_gate,
                 "--our-symvers", args.pure_symvers,
                 "--extra-symvers", str(vendor_sv),
                 "--modules", str(ko_dir),
                 "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
                 "--json", str(out_dir / "k3-abi-gate-pure.json"),
                 "--out", str(out_dir / "k3-abi-gate-pure.md")],
                log_dir / "l2_k3_abi_gate_pure.log",
            )
        gates_ok &= run_gate(
            "mpam_trm_102547_gate",
            [sys.executable, "-B", str(repo / "scripts/check_mpam_trm_102547.py"),
             "--self-test",
             "--src-dir", str(repo / "xring-modules/drivers/cpu_sched/mpam/src"),
             "--ko", str(ko_dir / "xring_mpam.ko"),
             "--clang-bin", str(clang_bin),
             "--json", str(out_dir / "k3-mpam-trm-102547.json")],
            log_dir / "l2_k3_mpam_trm_102547.log",
        )
        cn_ext0_ko_path = ""
        if not args.skip_gen4m and (args.verify_cn_ext0 or args.verify_cn_ext1):
            ext0_stage = work / "stage_gen4m_cn_ext0"
            if ext0_stage.exists():
                shutil.rmtree(ext0_stage)
            ext0_stage.mkdir(parents=True)
            ext0_res = build_gen4m_module(
                ws_dir, kout, repo, ext0_stage, clang_bin, vendor_sv,
                args.jobs, 0, log_dir / "build_scratch_gen4m_cn_ext0.log",
            )
            gate_results["gen4m_cn_ext0_build"] = ext0_res["ok"] and ext0_res.get("warnings", 0) == 0
            gates_ok &= gate_results["gen4m_cn_ext0_build"]
            print(f"[{'PASS' if gate_results['gen4m_cn_ext0_build'] else 'FAIL'}] gen4m (scratch CFG_SUPPORT_CN_6G_EXT=0) warn={ext0_res.get('warnings', 0)} ({ext0_res['elapsed_sec']}s)")
            if ext0_res["ok"]:
                cn_ext0_ko_path = ext0_res["kos"][0]
            else:
                print(ext0_res["tail"], file=sys.stderr)
        if not args.skip_gen4m:
            acmd = [
                sys.executable, "-B", str(repo / "scripts/verify_k3_pahole_and_regdom.py"),
                "--vmlinux", args.vmlinux,
                "--ko-dir", str(ko_dir),
                "--unstripped-dir", str(unstr_dir),
                "--clang-bin", str(clang_bin),
                "--vendor-symvers", str(vendor_sv),
                "--local-symvers", str(local_exports_sv),
                "--json", str(out_dir / "k3-binary-audit.json"),
            ]
            if args.stock_gen4m:
                acmd.extend(["--stock-gen4m", args.stock_gen4m])
            if cn_ext0_ko_path:
                acmd.extend(["--cn-ext0-ko", cn_ext0_ko_path])
            gates_ok &= run_gate("k3_pahole_regdom_crc_audit", acmd, log_dir / "l2_k3_binary_audit.log")

        # Optional full-device stock module pool replacement ABI check
        if args.stock_vdlkm_dir and Path(args.stock_vdlkm_dir).is_dir():
            pool_dir = work / "fullpool_replaced"
            if pool_dir.exists():
                shutil.rmtree(pool_dir)
            for tag, src_d in (
                ("vendor_dlkm", args.stock_vdlkm_dir),
                ("vendor_boot", args.stock_vboot_dir),
                ("system_dlkm", args.stock_sdlkm_dir),
            ):
                if not src_d or not Path(src_d).is_dir():
                    continue
                dst_t = pool_dir / tag
                dst_t.mkdir(parents=True, exist_ok=True)
                seen_names = set()
                for kp in sorted(Path(src_d).rglob("*.ko")):
                    if "flatten" in kp.parts or kp.name in seen_names:
                        continue
                    seen_names.add(kp.name)
                    # Replace any matching module with our self-built K-3 module
                    ours = ko_dir / kp.name
                    if ours.is_file():
                        shutil.copy2(ours, dst_t / kp.name)
                    else:
                        (dst_t / kp.name).symlink_to(kp.resolve())
            mod_args = []
            for tag in ("vendor_dlkm", "vendor_boot", "system_dlkm"):
                td = pool_dir / tag
                if td.is_dir():
                    mod_args.extend(["--moddir", f"{tag}={td}"])
            gates_ok &= run_gate(
                "abi_gate_fullpool_replace",
                [sys.executable, "-B", args.abi_gate,
                 "--our-symvers", args.our_symvers,
                 *mod_args,
                 "--allow-dead-module", "system_dlkm:rust_binder.ko",
                 "--json", str(out_dir / "k3-abi-gate-fullpool.json"),
                 "--out", str(out_dir / "k3-abi-gate-fullpool.md")],
                log_dir / "l2_k3_abi_gate_fullpool.log",
            )

    summary = {
        "station": "K-3",
        "all_built_ok": all_built_ok,
        "repro_checked": args.repro,
        "repro_passed": repro_ok,
        "repro_mismatches": repro_mismatches,
        "ko_count": len(pass_hashes_str["r1"]),
        "ko_sha256_stripped": pass_hashes_str["r1"],
        "ko_sha256_unstripped": pass_hashes_raw["r1"],
        "gates": gate_results,
        "passed": gates_ok,
        "records": [{k: v for k, v in r.items() if k != "tail"} for r in r1_records],
    }
    (out_dir / "k3-build-report.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"K3_BUILD_SUMMARY kos={len(pass_hashes_str['r1'])} repro={repro_ok} gates={gate_results} passed={gates_ok}")
    return 0 if gates_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
