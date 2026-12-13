#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Clean Reproducible R1==R2 Builder & L2 Gate for XRING O1 K-5 Batch (6.18.32-4k).

100% offline offline (zero device commands). Builds all 5 production K-5 modules:
  1. xring_vpu_memmap.ko
  2. xring_vdec.ko
  3. xring_venc.ko
  4. xring_audio_hw_third.ko  (unified CS47L92 + xring_codec + CS35L41B/43/45 + CS40L26 + FS3001)
  5. xring_audio_asoc.ko      (ADSP + /dev/xring_audio_cal + IPC/MBX DT shells + ASoC)

Also builds isolated QEMU-only test modules (qemu_test_kos/, NEVER shipped in k5_kos/):
  - xring_o1_kunit_suite.ko (K-2)
  - xring_k3_kunit_suite.ko (K-3)
  - xring_k4_kunit_suite.ko (K-4)
  - xring_k5_kunit_suite.ko (K-5)
  - xring_k5_dep_mock.ko
  - xring_k5_live_probe.ko

Enforces:
  - 0 compiler/modpost warnings across every module
  - Clean R1 == R2 bit-exact SHA-256 (both unstripped and --strip-debug)
  - kcfi-ko-gate.py (.this_module==0x680, got_relocs=0, weak_undef=0, kcfi_mismatch=0)
  - Dual abi-gate.py against K-1 Module.symvers AND vmlinux-pure.symvers
  - check_k5_contracts.py --self-test (20/20 negative mutations caught) + full scan
  - Hosted aarch64-linux-gnu-gcc _Static_assert verification
  - Full stock OS4.0.5.0 .ko pool external consumer audit (exact / crc_delta / closed_missing)
"""
from __future__ import annotations

import argparse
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

RX_WARN = re.compile(r"(?:^|\s)(?:warning|WARNING):", re.M)

K5_BUILT_MOD_NAMES = {
    "xring_vpu_memmap",
    "xring_vdec",
    "xring_venc",
    "xring_audio_hw_third",
    "xring_audio_asoc",
}

K5_STOCK_MOD_NAMES = K5_BUILT_MOD_NAMES | {
    "xring_audio_hw_soc",
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def make_env(clang_bin: Path, tmp_dir: Path) -> dict[str, str]:
    tmp_dir.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env["PATH"] = f"{clang_bin}:{env.get('PATH', '')}"
    env["LC_ALL"] = "C"
    env["TZ"] = "UTC"
    env["KBUILD_BUILD_TIMESTAMP"] = "Thu Jan 01 00:00:00 UTC 1970"
    env["KBUILD_BUILD_USER"] = "xring"
    env["KBUILD_BUILD_HOST"] = "xring-o1"
    env["SOURCE_DATE_EPOCH"] = "0"
    env["ZERO_AR_DATE"] = "1"
    env["KBUILD_GENDWARFKSYMS_STABLE"] = "1"
    env["TMPDIR"] = str(tmp_dir)
    env["TEMP"] = str(tmp_dir)
    env["TMP"] = str(tmp_dir)
    return env


def parse_symvers(path: Path) -> dict[str, tuple[str, str, str, str]]:
    out: dict[str, tuple[str, str, str, str]] = {}
    if not path.is_file():
        return out
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = ln.split("\t")
        if len(parts) < 4:
            parts = ln.split()
        if len(parts) >= 4:
            crc, sym, mod, etype = parts[0].strip(), parts[1].strip(), parts[2].strip(), parts[3].strip()
            ns = parts[4].strip() if len(parts) >= 5 else ""
            out[sym] = (crc.lower(), mod, etype, ns)
    return out


def merge_symvers(paths: list[Path], dst: Path) -> Path:
    merged: dict[str, tuple[str, str, str, str]] = {}
    for p in paths:
        for sym, rec in parse_symvers(p).items():
            merged[sym] = rec
    lines = []
    for sym in sorted(merged):
        crc, mod, etype, ns = merged[sym]
        lines.append(f"{crc}\t{sym}\t{mod}\t{etype}\t{ns}")
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text("\n".join(lines) + ("\n" if lines else ""), encoding="utf-8")
    return dst


def copy_tree_clean(src: Path, dst: Path) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src, dst, symlinks=True)


def run_kbuild(
    common: Path,
    kout: Path,
    mod_dir: Path,
    ws_dir: Path,
    stage_root: Path,
    repo: Path,
    clang_bin: Path,
    extra_symvers: Path,
    extra_cflags: list[str],
    extra_vars: list[str],
    jobs: int,
    log_path: Path,
    label: str,
) -> dict:
    env = make_env(clang_bin, stage_root / "_tmp")
    base_flags = [
        f"-I{ws_dir / 'xring_dt_inc'}",
        f"-I{ws_dir / 'xring-uapi'}",
        f"-I{ws_dir / 'xring-modules/include'}",
        f"-I{ws_dir / 'platform/O1'}",
        f"-I{ws_dir / 'include'}",
        *extra_cflags,
        f"-ffile-prefix-map={stage_root}=/k5_stage",
        f"-ffile-prefix-map={ws_dir}=/k5_ws",
        f"-ffile-prefix-map={repo}=/k5_src",
        f"-ffile-prefix-map={Path.home()}=/k5_ext",
        f"-fdebug-prefix-map={stage_root}=/k5_stage",
        f"-fdebug-prefix-map={ws_dir}=/k5_ws",
        f"-fdebug-prefix-map={repo}=/k5_src",
        f"-fdebug-prefix-map={Path.home()}=/k5_ext",
        "-fno-ident",
    ]
    cmd = [
        "make", "-C", str(common), f"O={kout}", f"M={mod_dir}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
        f"KERNEL_SRC={common}", f"XRING_TOP={repo}", f"TOP={ws_dir}", f"ROOT_DIR={ws_dir}",
        f"EXTRA_CFLAGS={' '.join(base_flags)}",
        f"KBUILD_EXTRA_SYMBOLS={extra_symvers}",
        *extra_vars,
        f"-j{jobs}", "modules",
    ]
    t0 = time.monotonic()
    p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    dt = round(time.monotonic() - t0, 2)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_path.write_text(p.stdout, encoding="utf-8")
    warn_lines = [ln for ln in p.stdout.splitlines() if RX_WARN.search(ln)]
    kos = sorted(mod_dir.glob("*.ko"))
    ok = (p.returncode == 0) and (len(kos) > 0) and (len(warn_lines) == 0)
    return {
        "label": label,
        "rc": p.returncode,
        "ok": ok,
        "warnings": len(warn_lines),
        "warn_sample": warn_lines[:10],
        "kos": [str(k) for k in kos],
        "ko_names": [k.name for k in kos],
        "symvers": str(mod_dir / "Module.symvers"),
        "elapsed_sec": dt,
        "log": str(log_path),
        "tail": "\n".join(p.stdout.splitlines()[-40:]) if not ok else "",
    }


def stage_video(repo: Path, stage: Path) -> Path:
    root = stage / "video_tree"
    for sub in (
        "xring-modules/drivers/video/xring_vpu_memmap",
        "xring-modules/drivers/video/vdec",
        "xring-modules/drivers/video/venc",
        "xring-modules/drivers/video/include",
    ):
        copy_tree_clean(repo / sub, root / sub)
    return root / "xring-modules/drivers/video"


def stage_audio(repo: Path, stage: Path) -> Path:
    root = stage / "audio_tree"
    copy_tree_clean(repo / "xring-modules/drivers/audio", root / "xring-modules/drivers/audio")
    return root / "xring-modules/drivers/audio"


def stage_test_kunit(repo: Path, stage: Path, rel_dir: str) -> Path:
    root = stage / f"t_{rel_dir.replace('/', '_')}"
    mod = root / rel_dir
    copy_tree_clean(repo / rel_dir, mod)
    copy_tree_clean(repo / "include", root / "include")
    copy_tree_clean(repo / "xring-modules/include", root / "xring-modules/include")
    if rel_dir == "tests/kunit_k4":
        copy_tree_clean(repo / "xring-modules/drivers/tee/mitee/mitee/tee",
                        root / "xring-modules/drivers/tee/mitee/mitee/tee")
        copy_tree_clean(repo / "xring-modules/drivers/ufs/xring-ufs",
                        root / "xring-modules/drivers/ufs/xring-ufs")
    return mod


def audit_stock_pool_consumers(
    local_sv: Path,
    vendor_sv: Path,
    pool_dirs: list[Path],
    llvm_bin: Path,
    out_json: Path,
) -> dict:
    ours = parse_symvers(local_sv)
    vendor = parse_symvers(vendor_sv)
    stock_k5_syms: dict[str, tuple[str, str]] = {}
    for sym, (crc, mod, _, _) in vendor.items():
        mstem = Path(mod).stem
        if mstem in K5_STOCK_MOD_NAMES:
            stock_k5_syms[sym] = (crc, mstem)

    nm_bin = str(llvm_bin / "llvm-nm")
    consumers: dict[str, list[str]] = {}
    scanned_kos = 0
    unique_ext_names: set[str] = set()
    unique_k5_names: set[str] = set()
    for d in pool_dirs:
        if not d.is_dir():
            continue
        for ko in sorted(d.rglob("*.ko")):
            if ko.stem in K5_STOCK_MOD_NAMES:
                unique_k5_names.add(ko.name)
                continue
            scanned_kos += 1
            unique_ext_names.add(ko.name)
            out = subprocess.check_output([nm_bin, "-u", str(ko)], text=True, stderr=subprocess.DEVNULL)
            for ln in out.splitlines():
                parts = ln.split()
                if len(parts) >= 2 and parts[0] == "U" and parts[1] in stock_k5_syms:
                    consumers.setdefault(parts[1], []).append(ko.name)

    exact, delta, missing = [], [], []
    for sym in sorted(consumers):
        scrc, smod = stock_k5_syms[sym]
        clist = sorted(set(consumers[sym]))
        if sym not in ours:
            missing.append({"sym": sym, "stock_mod": smod, "os4_crc": scrc, "consumers": clist})
        elif ours[sym][0] == scrc:
            exact.append({"sym": sym, "mod": ours[sym][1], "crc": scrc, "consumers": clist})
        else:
            delta.append({
                "sym": sym, "mod": ours[sym][1],
                "our_crc": ours[sym][0], "os4_crc": scrc,
                "consumers": clist,
            })

    # Check export collisions between our built K-5 modules and all non-built stock modules
    # (specifically including stock xring_audio_hw_soc.ko which owns aud_log_* / aud_dbg_trace).
    export_collisions: list[dict] = []
    for sym, (our_crc, our_mod, _, _) in sorted(ours.items()):
        vrec = vendor.get(sym)
        if not vrec:
            continue
        vcrc, vmod, _, _ = vrec
        vstem = Path(vmod).stem
        if vstem not in K5_BUILT_MOD_NAMES:
            export_collisions.append({
                "sym": sym,
                "our_mod": our_mod,
                "our_crc": our_crc,
                "stock_mod": vstem,
                "stock_crc": vcrc,
            })

    summary = {
        "scanned_stock_ko_files": scanned_kos,
        "unique_stock_kos": len(unique_ext_names),
        "unique_k5_stock_kos": len(unique_k5_names),
        "total_pool_unique_kos": len(unique_ext_names) + len(unique_k5_names),
        "scanned_stock_kos": len(unique_ext_names),
        "stock_k5_total_exports": len(stock_k5_syms),
        "our_k5_total_exports": len(ours),
        "consumed_k5_symbols": len(consumers),
        "exact_crc_match": len(exact),
        "closed_struct_crc_delta": len(delta),
        "closed_source_missing_exports": len(missing),
        "export_collision_count": len(export_collisions),
        "export_collisions": export_collisions,
        "exact": exact,
        "delta": delta,
        "missing": missing,
        "notes": [
            "xring_audio_hw_soc.ko (xr_i2s_* / xr_audif_* / aud_log_* / aud_dbg_trace) remains stock; xring_audio_asoc.ko consumes external aud_log_* / aud_dbg_trace exports from xring_audio_hw_soc.ko with zero export collisions.",
            "Non-o2s codecs in stock OS4 xring_audio_hw_third.ko (aw85xxx, aw882xx, tfa98xx, tlv320aic3x, tef668x, tas5411, sia91xx, haptic_hv) are absent from dijun-v-oss and not present on dijun (o2s) hardware.",
            "xring_vpu_v4l2.ko is absent from stock OS4.0.5.0 vendor_dlkm (omitted).",
        ],
    }
    out_json.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return summary


def patch_qemu_mock_crcs_if_needed(
    mock_ko: Path,
    mock_sv_path: Path,
    vendor_sv_path: Path,
    report_json: Path,
) -> dict:
    """Compare QEMU-only xring_k5_dep_mock.ko __kcrctab CRCs against OS4 vendor-modules.symvers.

    Production k5_kos/*.ko are NEVER modified. For the isolated QEMU-only test mock,
    report exact vs delta CRCs transparently.
    """
    m_sv = parse_symvers(mock_sv_path)
    v_sv = parse_symvers(vendor_sv_path)
    exact, delta = [], []
    for sym in sorted(m_sv):
        mcrc = m_sv[sym][0]
        vcrc = v_sv.get(sym, ("MISSING", "", "", ""))[0]
        if mcrc == vcrc:
            exact.append({"sym": sym, "crc": mcrc})
        else:
            delta.append({"sym": sym, "mock_crc": mcrc, "os4_crc": vcrc})
    info = {"mock_ko": str(mock_ko), "total": len(m_sv), "exact": len(exact), "delta": len(delta),
            "exact_list": exact, "delta_list": delta}
    report_json.write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    return info


def main() -> int:
    ap = argparse.ArgumentParser(description="Build & L2-verify XRING O1 K-5 batch on Linux 6.18.32-4k.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--work-dir", required=True, help="Existing bootstrap_kbuild_618.py workspace on NVMe.")
    ap.add_argument("--out-dir", required=True, help="Destination artifact directory on NVMe.")
    ap.add_argument("--clang-bin", required=True, help="Kernel Clang 22 bin directory.")
    ap.add_argument("--our-symvers", required=True, help="K-1 kernel Module.symvers.")
    ap.add_argument("--pure-symvers", default="", help="Pure GKI vmlinux-pure.symvers.")
    ap.add_argument("--vendor-symvers", required=True, help="OS4.0.5.0 vendor-modules.symvers.")
    ap.add_argument("--vmlinux", required=True, help="K-1 vmlinux for kcfi-ko-gate.py.")
    ap.add_argument("--kcfi-gate", required=True, help="Path to kcfi-ko-gate.py.")
    ap.add_argument("--abi-gate", required=True, help="Path to abi-gate.py.")
    ap.add_argument("--pool-dir", action="append", default=[], help="Stock OS4 module pool dirs (read-only).")
    ap.add_argument("--jobs", type=int, default=8, help="Parallel make jobs (default: 8).")
    ap.add_argument("--repro", action="store_true", help="Run Clean R1 + Clean R2 bit-exact reproducibility.")
    args = ap.parse_args()

    for label, pstr in (("work-dir", args.work_dir), ("out-dir", args.out_dir)):
        pr = str(Path(pstr).expanduser().resolve())
        if pr.startswith(("/tmp/", "/dev/shm/")) or pr in ("/tmp", "/dev/shm"):
            raise SystemExit(f"Refusing RAM disk for --{label}: {pr}")

    repo = Path(args.repo_root).expanduser().resolve()
    work_dir = Path(args.work_dir).expanduser().resolve()
    ws_dir = work_dir / "k2_ws"
    kout = work_dir / "kbuild_618_o"
    common = ws_dir / "common"
    out_dir = Path(args.out_dir).expanduser().resolve()
    clang_bin = Path(args.clang_bin).expanduser().resolve()
    llvm_strip = clang_bin / "llvm-strip"
    vendor_sv = Path(args.vendor_symvers).expanduser().resolve()

    ko_dir = out_dir / "k5_kos"
    unstr_dir = out_dir / "k5_kos_unstripped"
    test_ko_dir = out_dir / "qemu_test_kos"
    log_dir = out_dir / "logs"
    for d in (ko_dir, unstr_dir, test_ko_dir, log_dir):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True, exist_ok=True)

    passes = ["r1", "r2"] if args.repro else ["r1"]
    ko_hash_raw: dict[str, dict[str, str]] = {p: {} for p in passes}
    ko_hash_str: dict[str, dict[str, str]] = {p: {} for p in passes}
    r1_records: list[dict] = []
    all_built_ok = True
    local_k5_sv = out_dir / "k5-local-exports.symvers"
    merged_extra_sv = out_dir / "k5-merged-extra.symvers"
    mock_crc_info: dict = {}

    for p_name in passes:
        stage = work_dir / "stage_k5_canonical"
        if stage.exists():
            shutil.rmtree(stage)
        stage.mkdir(parents=True)

        video_root = stage_video(repo, stage)
        audio_root = stage_audio(repo, stage)
        built_svs: list[Path] = []
        plan = [
            ("xring_vpu_memmap", video_root / "xring_vpu_memmap", [], []),
            ("xring_vdec", video_root / "vdec", [], []),
            ("xring_venc", video_root / "venc", [], []),
            ("xring_audio_hw_third", audio_root / "asoc/codec", [], []),
            ("xring_audio_asoc", audio_root, [], ["XRING_AUDIO_SKIP_THIRD=1", "CONFIG_XRING_AUDIO=m"]),
        ]
        for label, mod_dir, ecf, evars in plan:
            active_sv = merge_symvers([vendor_sv, *built_svs], stage / f"active_{label}.symvers")
            res = run_kbuild(
                common, kout, mod_dir, ws_dir, stage, repo, clang_bin,
                active_sv, ecf, evars, args.jobs,
                log_dir / f"build_{p_name}_{label}.log", label,
            )
            if p_name == "r1":
                r1_records.append(res)
            if res["ok"]:
                svp = Path(res["symvers"])
                if svp.is_file() and svp.stat().st_size > 0:
                    built_svs.append(svp)
                for ks in res["kos"]:
                    kp = Path(ks)
                    sp = stage / f"{kp.name}.stripped"
                    subprocess.run([str(llvm_strip), "--strip-debug", str(kp), "-o", str(sp)], check=True)
                    ko_hash_raw[p_name][kp.name] = sha256_file(kp)
                    ko_hash_str[p_name][kp.name] = sha256_file(sp)
                    if p_name == "r1":
                        shutil.copy2(sp, ko_dir / kp.name)
                        shutil.copy2(kp, unstr_dir / f"{kp.stem}.unstripped.ko")
            else:
                all_built_ok = False
            print(f"[{p_name.upper()} {'PASS' if res['ok'] else 'FAIL'}] {label:<24} kos={res['ko_names']} warn={res['warnings']} ({res['elapsed_sec']}s)")
            if not res["ok"]:
                print(res["tail"], file=sys.stderr)

        if p_name == "r1" and all_built_ok:
            merge_symvers(built_svs, local_k5_sv)
            merge_symvers([vendor_sv, *built_svs], merged_extra_sv)

            # Build isolated QEMU-only test modules (KUnit K-2/K-3/K-4/K-5 + dep mock + live probe)
            for t_rel in ("tests/kunit", "tests/kunit_k3", "tests/kunit_k4", "tests/kunit_k5"):
                t_mod = stage_test_kunit(repo, stage, t_rel)
                tres = run_kbuild(
                    common, kout, t_mod, ws_dir, stage, repo, clang_bin,
                    merged_extra_sv, [], [], args.jobs,
                    log_dir / f"build_r1_{t_rel.replace('/', '_')}.log", t_rel,
                )
                if tres["ok"]:
                    for ks in tres["kos"]:
                        kp = Path(ks)
                        subprocess.run([str(llvm_strip), "--strip-debug", str(kp),
                                        "-o", str(test_ko_dir / kp.name)], check=True)
                    if t_rel == "tests/kunit_k5":
                        mock_sv = out_dir / "k5-dep-mock.symvers"
                        shutil.copy2(tres["symvers"], mock_sv)
                        mock_crc_info = patch_qemu_mock_crcs_if_needed(
                            test_ko_dir / "xring_k5_dep_mock.ko",
                            mock_sv, vendor_sv, out_dir / "k5-dep-mock-crc.json",
                        )
                        print(f"[INFO] k5_dep_mock CRC parity vs OS4: total={mock_crc_info['total']} "
                              f"exact={mock_crc_info['exact']} delta={mock_crc_info['delta']}")
                else:
                    all_built_ok = False
                    print(tres["tail"], file=sys.stderr)
                print(f"[R1 {'PASS' if tres['ok'] else 'FAIL'}] {t_rel:<24} kos={tres['ko_names']} warn={tres['warnings']} ({tres['elapsed_sec']}s)")

            # If any mock symbol has a K-1 DWARF CRC delta vs OS4 vendor-modules.symvers,
            # also produce QEMU-linked copies inside qemu_test_kos/qemu_linked/ while keeping
            # production k5_kos/ 100% OS4-symvers-linked (never mutating k5_kos/).
            if all_built_ok and mock_crc_info.get("delta", 0) > 0:
                ql_dir = test_ko_dir / "qemu_linked"
                ql_dir.mkdir(parents=True, exist_ok=True)
                mock_sv = out_dir / "k5-dep-mock.symvers"
                q_stage = work_dir / "stage_k5_qemu_mocklink"
                if q_stage.exists():
                    shutil.rmtree(q_stage)
                q_stage.mkdir(parents=True)
                qv_root = stage_video(repo, q_stage)
                qa_root = stage_audio(repo, q_stage)
                q_svs: list[Path] = [mock_sv]
                for label, mod_dir, ecf, evars in [
                    ("xring_vpu_memmap", qv_root / "xring_vpu_memmap", [], []),
                    ("xring_vdec", qv_root / "vdec", [], []),
                    ("xring_venc", qv_root / "venc", [], []),
                    ("xring_audio_hw_third", qa_root / "asoc/codec", [], []),
                    ("xring_audio_asoc", qa_root, [], ["XRING_AUDIO_SKIP_THIRD=1", "CONFIG_XRING_AUDIO=m"]),
                ]:
                    q_act = merge_symvers([vendor_sv, *q_svs], q_stage / f"q_{label}.symvers")
                    qres = run_kbuild(
                        common, kout, mod_dir, ws_dir, q_stage, repo, clang_bin,
                        q_act, ecf, evars, args.jobs,
                        log_dir / f"build_qemu_link_{label}.log", f"qemu_{label}",
                    )
                    if not qres["ok"]:
                        all_built_ok = False
                        print(qres["tail"], file=sys.stderr)
                        break
                    svp = Path(qres["symvers"])
                    if svp.is_file() and svp.stat().st_size > 0:
                        q_svs.append(svp)
                    for ks in qres["kos"]:
                        kp = Path(ks)
                        subprocess.run([str(llvm_strip), "--strip-debug", str(kp),
                                        "-o", str(ql_dir / kp.name)], check=True)
                print(f"[INFO] built qemu_test_kos/qemu_linked/ against K-1 mock CRCs (delta={mock_crc_info['delta']})")

    repro_ok = all_built_ok and (len(ko_hash_str["r1"]) == 5)
    repro_diffs: list[dict] = []
    if args.repro:
        if len(ko_hash_str["r1"]) != 5 or len(ko_hash_str["r2"]) != 5:
            repro_ok = False
        for kname in sorted(set(ko_hash_str["r1"]) | set(ko_hash_str["r2"])):
            if (ko_hash_str["r1"].get(kname) != ko_hash_str["r2"].get(kname) or
                    ko_hash_raw["r1"].get(kname) != ko_hash_raw["r2"].get(kname)):
                repro_ok = False
                repro_diffs.append({
                    "artifact": kname,
                    "str_r1": ko_hash_str["r1"].get(kname), "str_r2": ko_hash_str["r2"].get(kname),
                    "raw_r1": ko_hash_raw["r1"].get(kname), "raw_r2": ko_hash_raw["r2"].get(kname),
                })
        print(f"[{'PASS' if repro_ok else 'FAIL'}] clean_r1_eq_r2 kos={len(ko_hash_str['r1'])} diffs={len(repro_diffs)}")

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

    pool_summary: dict = {}
    if all_built_ok:
        gates_ok &= run_gate(
            "kcfi_ko_gate",
            [sys.executable, "-B", str(Path(args.kcfi_gate).expanduser().resolve()),
             "--dir", str(ko_dir),
             "--vmlinux", str(Path(args.vmlinux).expanduser().resolve()),
             "--json", str(out_dir / "k5-kcfi-gate.json")],
            log_dir / "l2_k5_kcfi_gate.log",
        )
        gates_ok &= run_gate(
            "abi_gate_k1_symvers",
            [sys.executable, "-B", str(Path(args.abi_gate).expanduser().resolve()),
             "--our-symvers", str(Path(args.our_symvers).expanduser().resolve()),
             "--extra-symvers", str(merged_extra_sv),
             "--modules", str(ko_dir),
             "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
             "--json", str(out_dir / "k5-abi-gate-k1.json"),
             "--out", str(out_dir / "k5-abi-gate-k1.md")],
            log_dir / "l2_k5_abi_gate_k1.log",
        )
        if args.pure_symvers and Path(args.pure_symvers).expanduser().is_file():
            gates_ok &= run_gate(
                "abi_gate_pure_symvers",
                [sys.executable, "-B", str(Path(args.abi_gate).expanduser().resolve()),
                 "--our-symvers", str(Path(args.pure_symvers).expanduser().resolve()),
                 "--extra-symvers", str(merged_extra_sv),
                 "--modules", str(ko_dir),
                 "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
                 "--json", str(out_dir / "k5-abi-gate-pure.json"),
                 "--out", str(out_dir / "k5-abi-gate-pure.md")],
                log_dir / "l2_k5_abi_gate_pure.log",
            )
        gates_ok &= run_gate(
            "k5_contracts_selftest",
            [sys.executable, "-B", str(repo / "scripts/check_k5_contracts.py"),
             "--repo-root", str(repo),
             "--tmp-dir", str(work_dir / "contract_tmp"),
             "--self-test"],
            log_dir / "l2_k5_contracts_selftest.log",
        )
        gates_ok &= run_gate(
            "k5_contracts_full",
            [sys.executable, "-B", str(repo / "scripts/check_k5_contracts.py"),
             "--repo-root", str(repo),
             "--ko-dir", str(ko_dir),
             "--local-symvers", str(local_k5_sv),
             "--our-symvers", str(Path(args.our_symvers).expanduser().resolve()),
             "--llvm-bin", str(clang_bin),
             "--json", str(out_dir / "k5-contracts-report.json")],
            log_dir / "l2_k5_contracts_full.log",
        )
        a64_abi_bin = work_dir / "l2_abi_k5_aarch64"
        gates_ok &= run_gate(
            "abi_static_asserts_aarch64_hosted",
            ["/usr/bin/aarch64-linux-gnu-gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
             f"-I{repo / 'include'}", str(repo / "tests/abi/test_abi_static_asserts.c"),
             "-o", str(a64_abi_bin)],
            log_dir / "l2_k5_abi_static_aarch64.log",
        )
        if args.pool_dir:
            pool_summary = audit_stock_pool_consumers(
                local_k5_sv, vendor_sv,
                [Path(d).expanduser().resolve() for d in args.pool_dir],
                clang_bin, out_dir / "k5-stock-pool-audit.json",
            )
            print(
                f"[INFO] stock_pool_audit unique={pool_summary['unique_stock_kos']} "
                f"raw_files={pool_summary['scanned_stock_ko_files']} "
                f"total_unique={pool_summary['total_pool_unique_kos']} "
                f"consumed={pool_summary['consumed_k5_symbols']} "
                f"exact={pool_summary['exact_crc_match']} "
                f"crc_delta={pool_summary['closed_struct_crc_delta']} "
                f"closed_missing={pool_summary['closed_source_missing_exports']} "
                f"export_collisions={pool_summary['export_collision_count']}"
            )
            if pool_summary["export_collision_count"] != 0:
                print(
                    f"[FAIL] K-5 export collisions against non-built stock modules: {pool_summary['export_collisions']}",
                    file=sys.stderr,
                )
                gates_ok = False
                gate_results["stock_export_zero_collision"] = False
            else:
                gate_results["stock_export_zero_collision"] = True

    summary = {
        "passed": gates_ok,
        "all_built_ok": all_built_ok,
        "repro_checked": args.repro,
        "repro_ok": repro_ok,
        "repro_diffs": repro_diffs,
        "ko_sha256_stripped": ko_hash_str["r1"],
        "ko_sha256_unstripped": ko_hash_raw["r1"],
        "mock_crc_summary": {
            k: mock_crc_info[k] for k in ("total", "exact", "delta")
        } if mock_crc_info else {},
        "gates": gate_results,
        "stock_pool_audit_counts": {
            k: pool_summary[k] for k in (
                "unique_stock_kos", "scanned_stock_ko_files", "total_pool_unique_kos",
                "consumed_k5_symbols", "exact_crc_match",
                "closed_struct_crc_delta", "closed_source_missing_exports",
                "export_collision_count",
            )
        } if pool_summary else {},
        "modules": r1_records,
    }
    (out_dir / "k5-build-summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"K5_BATCH_SUMMARY passed={gates_ok} kos={len(ko_hash_str['r1'])} repro={repro_ok}")
    return 0 if gates_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
