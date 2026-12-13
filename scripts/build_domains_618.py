#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Linux 6.18.32-4k Per-Domain & Full-Tree Out-of-Tree Build Orchestrator (K-2).

Supports:
  - --mode verified-core: Clean R1 + Clean R2 deterministic build of verified
    6.18.32-4k XRING O1 modules + K-2 KUnit self-test module, followed by full
    kcfi-ko-gate.py and abi-gate.py verification.
  - --mode audit-all: Automated per-directory 6.18.32-4k compilation audit across
    all xring-modules, xiaomi-modules, and sibling-recovered targets, producing a
    machine-readable compatibility matrix and exact 6.6->6.18 API delta inventory.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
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


def parse_o1_config_flags(repo: Path) -> dict[str, str]:
    flags: dict[str, str] = {}
    cfg_files = [
        repo / "configs/O1/O1_gki.fragment",
        repo / "configs/xiaomi/dijun/xiaomi_deconfig.dijun",
    ]
    for cf in cfg_files:
        if not cf.is_file():
            continue
        for ln in cf.read_text(encoding="utf-8", errors="replace").splitlines():
            ln = ln.split("#", 1)[0].strip()
            if not ln or "=" not in ln:
                continue
            k, v = ln.split("=", 1)
            k = k.strip()
            v = v.strip()
            if k.startswith("CONFIG_") and v in ("y", "m"):
                flags[k] = v
    return flags


def classify_domain(rel_dir: str) -> str:
    r = rel_dir.replace("\\", "/")
    if r.startswith("tests/kunit"):
        return "kunit-selftest"
    if "display/" in r or "graphics/" in r:
        return "domain1-display"
    if "video/" in r:
        return "domain2-vpu"
    if any(k in r for k in ("tee/", "xr_arm_ffa", "fbe", "xsp", "rpmb", "xrse", "heaps", "mem_adapter")):
        return "domain3-tee-secmem"
    if "audio" in r or "switch" in r:
        return "domain4-audio"
    if "pm_comm" in r or "drivers/pm" in r or "doze" in r or "lpctrl" in r:
        return "domain5-syspm"
    if "cpuidle" in r:
        return "domain6-cpuidle"
    if any(k in r for k in ("mpam", "dsu_pmu", "amu", "cpu_sched", "cpufreq", "perf/", "migt", "l3/", "dse")):
        return "domain7-mpam-sched"
    if any(k in r for k in ("sensorhub", "usb", "typec", "connectivity", "pci", "modem", "nfc", "ntag", "uwb", "camera", "gpu", "hpc", "npufreq")):
        return "domain8-sensorhub-usb-conn"
    if any(k in r for k in ("thermal", "mca", "hwid", "mi_", "miev", "cpq", "iorap", "xm_", "touch", "fingerprint", "consumerir", "keyboard", "vendor_stability")):
        return "domain9-thermal-mca"
    if "ufs" in r:
        return "domain10-ufs"
    return "base-core"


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
    return env


def discover_module_dirs(repo: Path) -> list[tuple[str, str, list[str]]]:
    """Discover buildable module directories from xring-modules/modules_list.bzl,
    xiaomi-modules, and sibling-recovered.
    Returns list of (domain, rel_dir, expected_ko_names).
    """
    dir_map: dict[str, list[str]] = {}
    bzl = repo / "xring-modules/modules_list.bzl"
    if bzl.is_file():
        txt = bzl.read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(r'"([^"]+\.ko)"', txt):
            rel_ko = m.group(1)
            if rel_ko.startswith(("drivers/gpu/drm/", "net/", "drivers/hwtracing/")):
                continue
            ko_name = Path(rel_ko).name
            parent = str(Path(rel_ko).parent)
            if rel_ko.startswith("mca/"):
                full_dir = f"xiaomi-modules/{parent}"
            elif rel_ko.startswith("hwid/"):
                full_dir = "sibling-recovered/vili-r-oss/drivers/misc"
            else:
                full_dir = f"xring-modules/{parent}"
            if (repo / full_dir).is_dir():
                dir_map.setdefault(full_dir, []).append(ko_name)

    # Also add connectivity & xiaomi-modules leaf Kbuild/Makefile dirs not in modules_list.bzl
    extra_roots = [
        repo / "xring-modules/drivers/connectivity",
        repo / "xiaomi-modules",
        repo / "sibling-recovered",
    ]
    for er in extra_roots:
        if not er.is_dir():
            continue
        for kb in sorted(er.rglob("Kbuild")):
            rel_d = str(kb.parent.relative_to(repo))
            if "makefile_example" in rel_d:
                continue
            txt = kb.read_text(encoding="utf-8", errors="replace")
            if re.search(r"obj-.*=\s*\S+\.o\b", txt):
                dir_map.setdefault(rel_d, [])

    out = []
    for d in sorted(dir_map):
        out.append((classify_domain(d), d, sorted(set(dir_map[d]))))
    return out


def classify_error(log_text: str) -> str:
    err_lines = [
        ln for ln in log_text.splitlines()
        if ("fatal error:" in ln.lower() or ": error:" in ln.lower() or "ERROR: modpost:" in ln)
    ]
    focus = "\n".join(err_lines) if err_lines else log_text
    if "file not found" in focus or "no such file or directory" in focus.lower():
        return "missing_header_or_path"
    if "-Wcast-function-type-strict" in focus:
        return "kcfi_strict_func_cast"
    if "incompatible function pointer" in focus or "incompatible pointer type" in focus:
        return "api_signature_618"
    if "too many arguments" in focus or "too few arguments" in focus:
        return "api_arity_618"
    if (
        "undeclared identifier" in focus
        or "undeclared function" in focus
        or "implicit declaration" in focus
        or "no member named" in focus
        or "incomplete definition of type" in focus
    ):
        return "api_delta_618"
    if "ERROR: modpost:" in focus or "ERROR: modpost:" in log_text:
        return "modpost_symbol_or_ns"
    return "other_compile_error"


def merge_symvers_local_first(base_symvers: Path | None, local_symvers_paths: list[Path], out_path: Path) -> Path:
    """Merge vendor-modules.symvers with locally built Module.symvers so locally
    built provider module CRCs take deterministic precedence over vendor CRCs.
    """
    merged: dict[str, str] = {}
    if base_symvers and base_symvers.is_file():
        for ln in base_symvers.read_text(encoding="utf-8", errors="replace").splitlines():
            cols = ln.split("\t")
            if len(cols) >= 3 and cols[0].startswith("0x"):
                merged[cols[1]] = ln
    for lp in sorted(local_symvers_paths):
        if not lp.is_file():
            continue
        for ln in lp.read_text(encoding="utf-8", errors="replace").splitlines():
            cols = ln.split("\t")
            if len(cols) >= 3 and cols[0].startswith("0x"):
                merged[cols[1]] = ln
    out_path.write_text("\n".join(merged[k] for k in sorted(merged)) + "\n", encoding="utf-8")
    return out_path


def build_one_dir(
    ws_dir: Path,
    kout: Path,
    repo: Path,
    rel_dir: str,
    stage_dir: Path,
    clang_bin: Path,
    extra_symvers: Path | None,
    config_flags: dict[str, str],
    extra_make_vars: list[str] | None = None,
    jobs: int = 4,
    clean_first: bool = True,
    use_compat_hdr: bool = True,
    chain_stage_symvers: bool = False,
) -> dict:
    """Build one module directory in an isolated copy under stage_dir so parallel
    builds never pollute the Git working tree.
    """
    src_orig = repo / rel_dir
    mod_stage = stage_dir / rel_dir.replace("/", "__")
    if clean_first and mod_stage.exists():
        shutil.rmtree(mod_stage)
    if not mod_stage.exists():
        shutil.copytree(src_orig, mod_stage, symlinks=True)
        # Fix relative symlinks inside copied leaf dir to point cleanly to original repo targets
        for p in list(mod_stage.rglob("*")):
            if p.is_symlink() and not p.exists():
                orig_p = src_orig / p.relative_to(mod_stage)
                if orig_p.exists():
                    p.unlink()
                    p.symlink_to(orig_p.resolve())

    common_dir = ws_dir / "common"
    env = make_env(clang_bin)
    inc_flags = [
        f"-I{ws_dir / 'xring_dt_inc'}",
        f"-I{ws_dir / 'xring-uapi'}",
        f"-I{ws_dir / 'xring-modules/include'}",
        f"-I{ws_dir / 'xring-modules/include/soc/xring/securelib'}",
        f"-I{ws_dir / 'xring-modules/include/inc'}",
        f"-I{ws_dir / 'xring-modules/drivers/xsp'}",
        f"-I{ws_dir / 'xring-modules/drivers/video/include'}",
        f"-I{ws_dir / 'xring-modules/drivers/tee/mitee/mitee/tee'}",
        f"-I{ws_dir / 'xring-modules/drivers/clk'}",
        f"-I{ws_dir / 'xring-modules/drivers/xr_arm_ffa'}",
        f"-I{ws_dir / 'xring-modules/drivers/sensorhub/firq'}",
        f"-I{ws_dir / 'xring-modules/drivers/display/dpu/dksm'}",
        f"-I{ws_dir / 'xring-modules/drivers/cpu_sched/mpam/include'}",
        f"-I{ws_dir / 'xring-modules/drivers/connectivity/connfem/include'}",
        f"-I{ws_dir / 'xring-modules/drivers/connectivity/conninfra/base/include'}",
        f"-I{ws_dir / 'xiaomi-modules/mca'}",
        f"-I{ws_dir / 'platform/O1'}",
        f"-I{ws_dir / 'platform/O1/common/mdr/include'}",
        f"-I{ws_dir / 'platform/O1/common/ddr/include'}",
        f"-I{ws_dir / 'include'}",
        f"-ffile-prefix-map={stage_dir}=.",
        f"-ffile-prefix-map={ws_dir}=.",
        "-fno-ident",
    ]
    if use_compat_hdr:
        inc_flags.append("-Wno-missing-prototypes")
        inc_flags.append(f"-include {ws_dir / 'include/xring_kcompat_618.h'}")

    cmd = [
        "make", "-C", str(common_dir), f"O={kout}", f"M={mod_stage}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
        f"KERNEL_SRC={common_dir}",
        f"TOP={ws_dir}",
        f"ROOT_DIR={ws_dir}",
        f"EXTRA_CFLAGS={' '.join(inc_flags)}",
        f"-j{jobs}",
    ]
    sym_list = []
    if extra_symvers and extra_symvers.is_file():
        sym_list.append(str(extra_symvers))
    # Only chain stage Module.symvers in deterministic serial mode (never concurrently)
    if chain_stage_symvers:
        for prev_sv in sorted(stage_dir.glob("*/Module.symvers")):
            if prev_sv.parent != mod_stage and prev_sv.stat().st_size > 0:
                sym_list.append(str(prev_sv))
    if sym_list:
        cmd.append(f"KBUILD_EXTRA_SYMBOLS={' '.join(sym_list)}")

    # Pass relevant CONFIG_* flags referenced in Kbuild/Makefile
    kb_text = ""
    for fn in ("Kbuild", "Makefile"):
        fp = mod_stage / fn
        if fp.is_file():
            kb_text += fp.read_text(encoding="utf-8", errors="replace") + "\n"
    for ck in sorted(set(re.findall(r"\bCONFIG_[A-Z0-9_]+\b", kb_text))):
        if ck in config_flags:
            cmd.append(f"{ck}={config_flags[ck]}")
        elif re.search(rf"obj-\$\({ck}\)", kb_text):
            cmd.append(f"{ck}=m")

    if extra_make_vars:
        cmd.extend(extra_make_vars)
    cmd.append("modules")

    t0 = time.monotonic()
    proc = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    dt = round(time.monotonic() - t0, 2)
    built_kos = sorted(mod_stage.rglob("*.ko"))
    # Filter out intermediate .mod or empty
    ko_list = [str(p) for p in built_kos]
    ok = (proc.returncode == 0) and (len(ko_list) > 0)
    err_cat = "none" if ok else ("zero_ko_emitted" if proc.returncode == 0 else classify_error(proc.stdout))
    first_err = ""
    if not ok:
        for ln in proc.stdout.splitlines():
            if "error:" in ln.lower() or "ERROR:" in ln or "fatal error:" in ln.lower():
                first_err = ln.strip()[:200]
                break
        if not first_err:
            lines = [l.strip() for l in proc.stdout.splitlines() if l.strip()]
            first_err = lines[-1][:200] if lines else "unknown"

    return {
        "rel_dir": rel_dir,
        "domain": classify_domain(rel_dir),
        "rc": proc.returncode,
        "ok": ok,
        "ko_count": len(ko_list),
        "kos": ko_list,
        "ko_names": [Path(k).name for k in ko_list],
        "elapsed_sec": dt,
        "error_category": err_cat,
        "first_error": first_err,
        "log_tail": "\n".join(proc.stdout.splitlines()[-30:]),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Build XRING O1 modules on Linux 6.18.32-4k.")
    ap.add_argument("--repo-root", default=".", help="Repository root.")
    ap.add_argument("--work-dir", required=True, help="Bootstrapped K-2 work dir (contains k2_ws/ and kbuild_618_o/).")
    ap.add_argument("--out-dir", required=True, help="Output directory for .ko artifacts and reports.")
    ap.add_argument("--clang-bin", required=True, help="Android Clang 22.0.1 bin dir.")
    ap.add_argument("--vmlinux", default="", help="vmlinux for kcfi-ko-gate.py.")
    ap.add_argument("--our-symvers", default="", help="Kernel Module.symvers for abi-gate.py.")
    ap.add_argument("--extra-symvers", default="", help="vendor-modules.symvers path.")
    ap.add_argument("--kcfi-gate", default="", help="kcfi-ko-gate.py path.")
    ap.add_argument("--abi-gate", default="", help="abi-gate.py path.")
    ap.add_argument("--mode", choices=("verified-core", "audit-all"), default="verified-core")
    ap.add_argument("--repro", action="store_true", help="Run Clean R1 + Clean R2 bit-for-bit check in verified-core mode.")
    ap.add_argument("--workers", type=int, default=max(1, (os.cpu_count() or 8) // 2))
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    work = Path(args.work_dir).resolve()
    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    ws_dir = work / "k2_ws"
    kout = work / "kbuild_618_o"
    clang_bin = Path(args.clang_bin).resolve()
    extra_symvers = Path(args.extra_symvers).resolve() if args.extra_symvers else None
    config_flags = parse_o1_config_flags(repo)

    if args.mode == "verified-core":
        # Curated 100%-green verified 6.18.32-4k hardware-independent + SoC core modules
        targets = [
            ("tests/kunit", []),
            ("xring-modules/helloworld", ["CONFIG_HELLO_SAMPLE=m"]),
            ("xring-modules/helloworld_dep", ["CONFIG_HELLO_DEP_SAMPLE=m"]),
            ("xring-modules/secure/securelib", ["CONFIG_SECURE_LIB=m"]),
            ("xring-modules/drivers/ab_slot", ["CONFIG_XRING_AB_SLOT_BOOTABLE_CTRL=m"]),
            ("xring-modules/drivers/efuse", ["CONFIG_XRING_EFUSE=m"]),
            ("xring-modules/drivers/atf_shmem", ["CONFIG_XRING_ATF_SHMEM=m"]),
            ("xring-modules/drivers/xrcrypto", ["CONFIG_XRING_CRYPTO=m"]),
            ("xring-modules/drivers/timer", ["CONFIG_XRING_TIMER=m"]),
            ("xring-modules/drivers/bootup_track", ["CONFIG_XRING_BOOTUP_TRACK_STAGE1=m", "CONFIG_XRING_BOOTUP_TRACK_STAGE2=m"]),
        ]
        passes = ["r1", "r2"] if args.repro else ["r1"]
        pass_hashes: dict[str, dict[str, str]] = {}
        final_ko_dir = out_dir / "verified_kos"
        if final_ko_dir.exists():
            shutil.rmtree(final_ko_dir)
        final_ko_dir.mkdir(parents=True, exist_ok=True)
        llvm_strip = clang_bin / "llvm-strip"
        build_records = []

        for p_name in passes:
            stage = work / "stage_repro_canonical"
            if stage.exists():
                shutil.rmtree(stage)
            stage.mkdir(parents=True, exist_ok=True)
            pass_hashes[p_name] = {}
            for rel_d, extra_v in targets:
                if not (repo / rel_d).is_dir():
                    continue
                res = build_one_dir(
                    ws_dir, kout, repo, rel_d, stage, clang_bin, extra_symvers,
                    config_flags, extra_make_vars=extra_v, jobs=os.cpu_count() or 8,
                    use_compat_hdr=(rel_d != "tests/kunit"),
                    chain_stage_symvers=True,
                )
                if p_name == "r1":
                    build_records.append(res)
                if res["ok"]:
                    for ko_s in res["kos"]:
                        kp = Path(ko_s)
                        stripped = stage / f"{kp.name}.stripped"
                        subprocess.run([str(llvm_strip), "--strip-debug", str(kp), "-o", str(stripped)], check=True)
                        pass_hashes[p_name][kp.name] = sha256_file(stripped)
                        if p_name == "r1":
                            shutil.copy2(stripped, final_ko_dir / kp.name)
                print(f"[{p_name.upper()} {'PASS' if res['ok'] else 'FAIL'}] {rel_d:<40} kos={res['ko_names']} ({res['elapsed_sec']}s)")
                if not res["ok"]:
                    print(f"    ERR({res['error_category']}): {res['first_error']}")

        repro_ok = True
        repro_mismatches = []
        if args.repro:
            for kname in sorted(set(pass_hashes["r1"]) | set(pass_hashes["r2"])):
                h1 = pass_hashes["r1"].get(kname)
                h2 = pass_hashes["r2"].get(kname)
                if h1 != h2:
                    repro_ok = False
                    repro_mismatches.append({"ko": kname, "r1": h1, "r2": h2})

        # Run KCFI & ABI gates on all compiled verified .ko modules
        kcfi_ok = True
        abi_ok = True
        if args.kcfi_gate and list(final_ko_dir.glob("*.ko")):
            kcmd = [sys.executable, "-B", args.kcfi_gate, "--dir", str(final_ko_dir),
                    "--json", str(out_dir / "k2-verified-kcfi-gate.json")]
            if args.vmlinux:
                kcmd.extend(["--vmlinux", args.vmlinux])
            kp = subprocess.run(kcmd, capture_output=True, text=True)
            (out_dir / "k2-verified-kcfi-gate.log").write_text(kp.stdout + kp.stderr, encoding="utf-8")
            kcfi_ok = kp.returncode == 0
            print(kp.stdout.strip())
        if args.abi_gate and args.our_symvers and list(final_ko_dir.glob("*.ko")):
            acmd = [sys.executable, "-B", args.abi_gate,
                    "--our-symvers", args.our_symvers,
                    "--modules", str(final_ko_dir),
                    "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
                    "--json", str(out_dir / "k2-verified-abi-gate.json"),
                    "--out", str(out_dir / "k2-verified-abi-gate.md")]
            if extra_symvers:
                acmd.extend(["--extra-symvers", str(extra_symvers)])
            ap_proc = subprocess.run(acmd, capture_output=True, text=True)
            (out_dir / "k2-verified-abi-gate.log").write_text(ap_proc.stdout + ap_proc.stderr, encoding="utf-8")
            abi_ok = ap_proc.returncode == 0
            print(ap_proc.stdout.strip())

        passed_cnt = sum(1 for r in build_records if r["ok"])
        summary = {
            "mode": "verified-core",
            "targets_attempted": len(build_records),
            "targets_passed": passed_cnt,
            "ko_built_count": len(pass_hashes["r1"]),
            "repro_checked": args.repro,
            "repro_passed": repro_ok,
            "repro_mismatches": repro_mismatches,
            "kcfi_gate_passed": kcfi_ok,
            "abi_gate_passed": abi_ok,
            "ko_sha256": pass_hashes["r1"],
            "records": build_records,
        }
        (out_dir / "k2-verified-core-report.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        print(f"K2_VERIFIED_CORE_SUMMARY targets={passed_cnt}/{len(build_records)} kos={len(pass_hashes['r1'])} repro={repro_ok} kcfi={kcfi_ok} abi={abi_ok}")
        return 0 if (passed_cnt == len(build_records) and repro_ok and kcfi_ok and abi_ok) else 1

    # mode == audit-all
    discovered = discover_module_dirs(repo)
    stage_all = work / "stage_audit_all"
    if stage_all.exists():
        shutil.rmtree(stage_all)
    stage_all.mkdir(parents=True, exist_ok=True)
    all_kos_dir = out_dir / "audit_all_kos"
    if all_kos_dir.exists():
        shutil.rmtree(all_kos_dir)
    all_kos_dir.mkdir(parents=True, exist_ok=True)
    llvm_strip = clang_bin / "llvm-strip"

    print(f"[INFO] Auditing {len(discovered)} module directories across 10+ domains with workers={args.workers} ...", flush=True)
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
        futs = {
            ex.submit(
                build_one_dir, ws_dir, kout, repo, rel_d, stage_all, clang_bin,
                extra_symvers, config_flags, None, 2, True, True, False,
            ): (dom, rel_d, exp_kos)
            for dom, rel_d, exp_kos in discovered
        }
        for fut in concurrent.futures.as_completed(futs):
            dom, rel_d, exp_kos = futs[fut]
            r = fut.result()
            r["expected_kos"] = exp_kos
            results.append(r)

    # Deterministic Pass 2: merge locally exported Module.symvers with precedence over
    # vendor-modules.symvers so consumer/provider pairs built in the same tree share exact CRCs.
    local_svs = [
        stage_all / r["rel_dir"].replace("/", "__") / "Module.symvers"
        for r in results if r["ok"]
    ]
    merged_sv = merge_symvers_local_first(extra_symvers, local_svs, work / "audit_all_merged.symvers")
    local_exports: dict[str, str] = {}
    for sv in local_svs:
        if sv.is_file():
            for ln in sv.read_text(encoding="utf-8", errors="replace").splitlines():
                cols = ln.split("\t")
                if len(cols) >= 3 and cols[0].startswith("0x"):
                    local_exports[cols[1]] = cols[0].lower()

    # Check if any built module references a locally exported symbol (rebuild deterministically in waves)
    for _wave in range(3):
        # Collect dirs whose built .ko exist and re-link via merged_sv if abi-gate reports mod_crc_mismatch
        for p_old in all_kos_dir.glob("*.ko"):
            p_old.unlink()
        ko_to_dir: dict[str, str] = {}
        for r in results:
            if r["ok"]:
                for ko_s in r["kos"]:
                    kp = Path(ko_s)
                    dst = all_kos_dir / kp.name
                    subprocess.run([str(llvm_strip), "--strip-debug", str(kp), "-o", str(dst)], check=True)
                    ko_to_dir[kp.name] = r["rel_dir"]
        if not (args.abi_gate and args.our_symvers and ko_to_dir):
            break
        probe_json = work / "audit_probe_abi.json"
        subprocess.run(
            [sys.executable, "-B", args.abi_gate,
             "--our-symvers", args.our_symvers,
             "--modules", str(all_kos_dir),
             "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
             "--json", str(probe_json),
             "--out", str(work / "audit_probe_abi.md"),
             *(["--extra-symvers", str(merged_sv)] if merged_sv.is_file() else [])],
            capture_output=True, text=True,
        )
        if not probe_json.is_file():
            break
        pdata = json.loads(probe_json.read_text(encoding="utf-8"))
        mism = pdata.get("module_crc_mismatch", [])
        if not mism:
            break
        dirty_dirs = set()
        for item in mism:
            mod_id = item.get("module", "") if isinstance(item, dict) else str(item)
            kname = mod_id.split(":", 1)[-1].split(":")[0]
            if kname in ko_to_dir:
                dirty_dirs.add(ko_to_dir[kname])
        if not dirty_dirs:
            break
        for r in results:
            if r["rel_dir"] in dirty_dirs:
                nr = build_one_dir(
                    ws_dir, kout, repo, r["rel_dir"], stage_all, clang_bin,
                    merged_sv, config_flags, None, os.cpu_count() or 8, True, True, False,
                )
                nr["expected_kos"] = r["expected_kos"]
                r.update(nr)
        local_svs = [
            stage_all / r["rel_dir"].replace("/", "__") / "Module.symvers"
            for r in results if r["ok"]
        ]
        merged_sv = merge_symvers_local_first(extra_symvers, local_svs, work / "audit_all_merged.symvers")

    results.sort(key=lambda x: (x["domain"], x["rel_dir"]))

    # Run KCFI & ABI gates on EVERY .ko built during full-tree audit
    kcfi_json = out_dir / "k2-audit-all-kcfi.json"
    abi_json = out_dir / "k2-audit-all-abi.json"
    kcfi_summary = {}
    abi_summary = {}
    built_kos = sorted(all_kos_dir.glob("*.ko"))
    if args.kcfi_gate and built_kos:
        kcmd = [sys.executable, "-B", args.kcfi_gate, "--dir", str(all_kos_dir), "--json", str(kcfi_json)]
        if args.vmlinux:
            kcmd.extend(["--vmlinux", args.vmlinux])
        subprocess.run(kcmd, capture_output=True, text=True)
        if kcfi_json.is_file():
            kcfi_summary = json.loads(kcfi_json.read_text(encoding="utf-8"))
    if args.abi_gate and args.our_symvers and built_kos:
        acmd = [sys.executable, "-B", args.abi_gate,
                "--our-symvers", args.our_symvers,
                "--modules", str(all_kos_dir),
                "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
                "--json", str(abi_json),
                "--out", str(out_dir / "k2-audit-all-abi.md")]
        if extra_symvers:
            acmd.extend(["--extra-symvers", str(extra_symvers)])
        subprocess.run(acmd, capture_output=True, text=True)
        if abi_json.is_file():
            abi_summary = json.loads(abi_json.read_text(encoding="utf-8"))

    by_domain: dict[str, dict] = {}
    by_err: dict[str, int] = {}
    for r in results:
        d = by_domain.setdefault(r["domain"], {"dirs_total": 0, "dirs_ok": 0, "kos_built": 0})
        d["dirs_total"] += 1
        if r["ok"]:
            d["dirs_ok"] += 1
            d["kos_built"] += r["ko_count"]
        else:
            by_err[r["error_category"]] = by_err.get(r["error_category"], 0) + 1

    audit_report = {
        "mode": "audit-all",
        "dirs_total": len(results),
        "dirs_ok": sum(1 for r in results if r["ok"]),
        "unique_kos_built": len(built_kos),
        "by_domain": by_domain,
        "error_buckets": by_err,
        "kcfi_gate": {"total": kcfi_summary.get("total", 0), "failed": kcfi_summary.get("failed", -1), "passed": kcfi_summary.get("passed", False)},
        "abi_gate": {
            "modules": abi_summary.get("modules", 0),
            "kernel_crc_mismatch": len(abi_summary.get("kernel_crc_mismatch", [])),
            "module_crc_mismatch": len(abi_summary.get("module_crc_mismatch", [])),
            "unresolved_mods": len(abi_summary.get("unresolved", {})),
            "vermagic_mismatch": len(abi_summary.get("vermagic_mismatch", [])),
            "passed": abi_summary.get("passed", False),
        },
        "records": [{k: v for k, v in r.items() if k != "log_tail"} for r in results],
    }
    (out_dir / "k2-fulltree-audit-matrix.json").write_text(json.dumps(audit_report, indent=2) + "\n", encoding="utf-8")

    md = ["# K-2 Linux 6.18.32-4k Full-Tree / Per-Domain Build Matrix\n"]
    md.append(f"- Audited module directories: **{audit_report['dirs_total']}** | Compiled cleanly on 6.18.32-4k: **{audit_report['dirs_ok']}** | Unique `.ko` artifacts built: **{audit_report['unique_kos_built']}**")
    md.append(f"- KCFI gate (`kcfi-ko-gate.py`): total={audit_report['kcfi_gate']['total']}, failed={audit_report['kcfi_gate']['failed']}")
    md.append(f"- ABI gate (`abi-gate.py`): modules={audit_report['abi_gate']['modules']}, kern_crc_mismatch={audit_report['abi_gate']['kernel_crc_mismatch']}, mod_crc_mismatch={audit_report['abi_gate']['module_crc_mismatch']}, unresolved_mods={audit_report['abi_gate']['unresolved_mods']}, vermagic_mismatch={audit_report['abi_gate']['vermagic_mismatch']}\n")
    md.append("## Per-Domain Summary\n")
    md.append("| Domain | Directories | Built OK | `.ko` Built |")
    md.append("| :--- | ---: | ---: | ---: |")
    for dom, st in sorted(by_domain.items()):
        md.append(f"| `{dom}` | {st['dirs_total']} | {st['dirs_ok']} | {st['kos_built']} |")
    md.append("\n## 6.6 -> 6.18 Remaining Delta Buckets (Input to K-3..K-6)\n")
    md.append("| Category | Directory Count |")
    md.append("| :--- | ---: |")
    for cat, cnt in sorted(by_err.items(), key=lambda kv: -kv[1]):
        md.append(f"| `{cat}` | {cnt} |")
    (out_dir / "K2-FULLTREE-618-BUILD-MATRIX.md").write_text("\n".join(md) + "\n", encoding="utf-8")

    print(f"K2_AUDIT_ALL_SUMMARY dirs_ok={audit_report['dirs_ok']}/{audit_report['dirs_total']} kos={audit_report['unique_kos_built']} kcfi_failed={audit_report['kcfi_gate']['failed']} abi_kern_mismatch={audit_report['abi_gate']['kernel_crc_mismatch']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
