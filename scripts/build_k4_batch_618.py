#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Deterministic Clean R1 + Clean R2 Build & L2 Gate Orchestrator for K-4 Batch.

Builds all 4 K-4 core kernel modules on Linux 6.18.32-4k:
  - mitee.ko                  (MITEE TEE + FF-A memory_lend + ca_current_hash + 39 exports)
  - xr_mem_s1.ko              (Unified stage-1 heaps + 64B u64 sfd UAPI 0xc0405800..07)
  - mitee_dynamic_secmem.ko   (Independent ALLOC/FREE secure memory pool notifier)
  - xr_ufs.ko                 (XRING UFS 4.0 + JEDEC FBO/FBS 0x3B/0x3C + fastdiscard)

Builds cross-OS reproducible (R1 == R2) userspace FIEMAP trigger tool:
  - xr_ufs_fiemap-ohos-aarch64  (HarmonyOS NEXT musl PIE, BTI + PAC-B)
  - xr_ufs_fiemap-linux-aarch64 (glibc PIE, _FORTIFY_SOURCE=3)
  - xr_ufs_fiemap-linux-x86_64  (glibc PIE, _FORTIFY_SOURCE=3)

Builds isolated QEMU-only test modules into separate qemu_test_kos/ directory
(NEVER mixed into production k4_kos/).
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

RX_WARN = re.compile(r"(?:^|:\d+:\d+:\s*|\bmodpost:\s*)warning:", re.IGNORECASE | re.MULTILINE)

UFS_CORE_FILES = (
    "ufshcd.c",
    "ufs-sysfs.c",
    "ufs-mcq.c",
    "ufs-txeq.c",
    "ufs-debugfs.c",
    "ufs_bsg.c",
    "ufshcd-crypto.c",
    "ufshcd-pltfrm.c",
)

UFS_WRAPPER_TMPL = """// SPDX-License-Identifier: GPL-2.0-only
/* Staged build wrapper referencing read-only Linux 6.18.32 drivers/ufs/{src} */
#include <linux/export.h>
#include <linux/module.h>
#include <trace/hooks/ufshcd.h>
#undef EXPORT_SYMBOL
#define EXPORT_SYMBOL(sym)
#undef EXPORT_SYMBOL_GPL
#define EXPORT_SYMBOL_GPL(sym)
#undef EXPORT_SYMBOL_NS
#define EXPORT_SYMBOL_NS(sym, ns)
#undef EXPORT_SYMBOL_NS_GPL
#define EXPORT_SYMBOL_NS_GPL(sym, ns)
#undef trace_android_vh_ufs_use_threaded_intr
#define trace_android_vh_ufs_use_threaded_intr(hba, use_threaded) \\
	do {{ (void)(hba); (void)(use_threaded); }} while (0)
#undef trace_android_vh_ufs_mcq_cleanup
#define trace_android_vh_ufs_mcq_cleanup(hba, task_tag, start) \\
	do {{ (void)(hba); (void)(task_tag); (void)(start); }} while (0)
#undef module_init
#define module_init(fn) static int (*__maybe_unused __ufs_embed_init_##fn)(void) = (fn)
#undef module_exit
#define module_exit(fn) static void (*__maybe_unused __ufs_embed_exit_##fn)(void) = (fn)
#undef MODULE_AUTHOR
#define MODULE_AUTHOR(x)
#undef MODULE_DESCRIPTION
#define MODULE_DESCRIPTION(x)
#undef MODULE_SOFTDEP
#define MODULE_SOFTDEP(x)
#undef MODULE_LICENSE
#define MODULE_LICENSE(x)
{extra_compat}#include <{inc}>
"""

UFS_BSG_KMI6_COMPAT = """#include <linux/bsg-lib.h>
#include <uapi/scsi/scsi_bsg_ufs.h>
#ifdef bsg_setup_queue
/*
 * Linux 6.18.67+ Android KMI wrapper redirects 7-arg bsg_setup_queue() to
 * __bsg_setup_queue() (trimmed from GKI symbol list) while keeping 6-arg
 * bsg_setup_queue() (allocates SCSI_SENSE_BUFFERSIZE=96B) exported.
 * Route back to the KMI-exported 6-arg symbol and fail-closed on ARPMB
 * requests whose struct ufs_rpmb_reply (104B) exceeds job->reply_len.
 */
#undef bsg_setup_queue
static bsg_job_fn *xr_ufs_bsg_inner_fn;
static int xr_ufs_bsg_request_kmi6(struct bsg_job *job)
{
	bsg_job_fn *fn = READ_ONCE(xr_ufs_bsg_inner_fn);
	const struct ufs_bsg_request *req = job->request;

	if (!fn) {
		bsg_job_done(job, -EINVAL, 0);
		return 0;
	}
	if (job->request_len >= sizeof(*req) &&
	    req->msgcode == UPIU_TRANSACTION_ARPMB_CMD &&
	    job->reply_len < sizeof(struct ufs_rpmb_reply)) {
		if (job->reply && job->reply_len >= sizeof(struct ufs_bsg_reply)) {
			struct ufs_bsg_reply *rep = job->reply;

			memset(job->reply, 0, job->reply_len);
			rep->result = -E2BIG;
		}
		bsg_job_done(job, -E2BIG, 0);
		return 0;
	}
	return fn(job);
}
static inline struct request_queue *xr_bsg_setup_queue_kmi6(
	struct device *dev, const char *name, struct queue_limits *lim,
	bsg_job_fn *job_fn, bsg_timeout_fn *timeout, int dd_job_size,
	unsigned int reply_len)
{
	(void)reply_len;
	WRITE_ONCE(xr_ufs_bsg_inner_fn, job_fn);
	return (bsg_setup_queue)(dev, name, lim, xr_ufs_bsg_request_kmi6,
				 timeout, dd_job_size);
}
#define bsg_setup_queue(dev, name, lim, job_fn, timeout, dd_job_size, reply_len) \\
	xr_bsg_setup_queue_kmi6(dev, name, lim, job_fn, timeout, dd_job_size, reply_len)
#endif
"""

EXPECTED_MOCK_CRCS = {
    "mdr_register_exception": "0x5fd78d9b",
    "mdr_register_module_ops": "0xf23a48ca",
    "xring_derive_sw_secret": "0x4ffeb7ac",
    "xring_ice_evict_key": "0x8424943e",
    "xring_ice_program_key": "0x7f4c489d",
}


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def make_env(clang_bin: Path, tmp_dir: Path | None = None) -> dict[str, str]:
    env = dict(os.environ)
    env["PATH"] = f"{clang_bin}:{env.get('PATH', '')}"
    env["LC_ALL"] = "C"
    env["TZ"] = "UTC"
    env["SOURCE_DATE_EPOCH"] = "1700000000"
    env["KBUILD_BUILD_TIMESTAMP"] = "Tue Nov 14 22:13:20 UTC 2023"
    env["KBUILD_BUILD_USER"] = "builder"
    env["KBUILD_BUILD_HOST"] = "dijun"
    env["KBUILD_GENDWARFKSYMS_STABLE"] = "1"
    if tmp_dir is not None:
        tmp_dir.mkdir(parents=True, exist_ok=True)
        env["TMPDIR"] = str(tmp_dir)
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
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(
        "\n".join(merged[k] for k in sorted(merged)) + ("\n" if merged else ""),
        encoding="utf-8",
    )
    return out_path


def parse_symvers(path: Path) -> dict[str, tuple[str, str]]:
    res: dict[str, tuple[str, str]] = {}
    if not path.is_file():
        return res
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        cols = ln.split("\t")
        if len(cols) >= 3 and cols[0].startswith("0x"):
            res[cols[1]] = (cols[0].lower(), Path(cols[2]).name)
    return res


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
        f"-ffile-prefix-map={stage_root}=/k4_stage",
        f"-ffile-prefix-map={ws_dir}=/k4_ws",
        f"-ffile-prefix-map={repo}=/k4_src",
        f"-ffile-prefix-map={Path.home()}=/k4_ext",
        f"-fdebug-prefix-map={stage_root}=/k4_stage",
        f"-fdebug-prefix-map={ws_dir}=/k4_ws",
        f"-fdebug-prefix-map={repo}=/k4_src",
        "-fno-ident",
    ]
    cmd = [
        "make", "-C", str(common), f"O={kout}", f"M={mod_dir}",
        "ARCH=arm64", "LLVM=1", "LLVM_IAS=1", "LOCALVERSION=",
        f"KERNEL_SRC={common}", f"TOP={ws_dir}", f"ROOT_DIR={ws_dir}",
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
        "tail": "\n".join(p.stdout.splitlines()[-35:]) if not ok else "",
    }


def stage_mitee(repo: Path, stage: Path) -> Path:
    root = stage / "mitee_tree"
    mod = root / "xring-modules/drivers/tee/mitee/mitee"
    copy_tree_clean(repo / "xring-modules/drivers/tee/mitee/mitee", mod)
    copy_tree_clean(repo / "xring-modules/drivers/xr_arm_ffa", root / "xring-modules/drivers/xr_arm_ffa")
    copy_tree_clean(repo / "include", root / "include")
    return mod


def stage_xr_mem_s1(repo: Path, stage: Path) -> Path:
    root = stage / "xrmem_tree"
    for sub in (
        "xring-modules/drivers/xr_mem",
        "xring-modules/drivers/heaps",
        "xring-modules/drivers/mem_adapter",
        "xring-modules/drivers/smmu",
        "xring-modules/drivers/tee/mitee/mitee/tee",
        "xring-modules/include",
        "xring-uapi",
        "include",
    ):
        copy_tree_clean(repo / sub, root / sub)
    return root / "xring-modules/drivers/xr_mem"


def stage_secmem(repo: Path, stage: Path) -> Path:
    root = stage / "secmem_tree"
    mod = root / "xring-modules/drivers/tee/mitee_dynamic_secmem"
    copy_tree_clean(repo / "xring-modules/drivers/tee/mitee_dynamic_secmem", mod)
    copy_tree_clean(repo / "xring-modules/drivers/tee/mitee/mitee/tee",
                    root / "xring-modules/drivers/tee/mitee/mitee/tee")
    copy_tree_clean(repo / "xring-modules/include", root / "xring-modules/include")
    copy_tree_clean(repo / "include", root / "include")
    return mod


def stage_xr_ufs(repo: Path, stage: Path) -> Path:
    root = stage / "ufs_tree"
    mod = root / "xring-modules/drivers/ufs/xring-ufs"
    copy_tree_clean(repo / "xring-modules/drivers/ufs/xring-ufs", mod)
    copy_tree_clean(repo / "platform/O1", root / "platform/O1")
    copy_tree_clean(repo / "include", root / "include")
    core_dir = mod / "ufs_core"
    core_dir.mkdir(parents=True, exist_ok=True)
    for name in UFS_CORE_FILES:
        sub = "host" if name == "ufshcd-pltfrm.c" else "core"
        extra_compat = UFS_BSG_KMI6_COMPAT if name == "ufs_bsg.c" else ""
        (core_dir / name).write_text(
            UFS_WRAPPER_TMPL.format(src=f"{sub}/{name}", inc=name, extra_compat=extra_compat),
            encoding="utf-8",
        )
    return mod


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


def build_fiemap_round(
    repo: Path,
    rd: Path,
    ohos_llvm_root: Path,
    ohos_sysroot: Path,
    log_dir: Path,
    p_name: str,
) -> dict[str, Path]:
    src_dir = repo / "tools/xr_ufs_fiemap"
    inc_dir = repo / "include"
    obj_d = rd / "obj"
    bin_d = rd / "bin"
    obj_d.mkdir(parents=True, exist_ok=True)
    bin_d.mkdir(parents=True, exist_ok=True)
    env = make_env(ohos_llvm_root / "bin", rd / "tmp")

    clang_ohos = ohos_llvm_root / "bin/clang"
    strip_bin = ohos_llvm_root / "bin/llvm-strip"
    clang_inc = next((ohos_llvm_root / "lib/clang").glob("*/include"))
    musl_inc = ohos_sysroot / "usr/include"
    musl_arch_inc = musl_inc / "aarch64-linux-ohos"
    libc_so = ohos_sysroot / "usr/lib/aarch64-linux-ohos/libc.so"
    builtins = ohos_llvm_root / "lib/clang/18/lib/linux/libclang_rt.builtins-aarch64.a"
    if not builtins.is_file():
        builtins = next((ohos_llvm_root / "lib/clang").rglob("libclang_rt.builtins-aarch64.a"))

    pmaps = [
        f"-ffile-prefix-map={rd}=/k4_fiemap_bld",
        f"-ffile-prefix-map={repo}=/k4_fiemap_src",
        f"-ffile-prefix-map={Path.home()}=/k4_fiemap_ext",
        "-fno-ident", "-g0",
    ]
    logs: list[str] = []

    def run_c(cmd: list[str | Path]) -> None:
        p = subprocess.run([str(c) for c in cmd], env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if p.stdout:
            logs.append(p.stdout)
        if p.returncode != 0:
            (log_dir / f"build_{p_name}_fiemap.log").write_text("\n".join(logs), encoding="utf-8")
            raise RuntimeError(f"fiemap command failed rc={p.returncode}: {cmd[0]}\n{p.stdout}")

    # 1. ohos-aarch64 (HarmonyOS NEXT musl PIE, BTI + PAC-B, zero external CRT)
    ohos_cf = [
        clang_ohos, "--target=aarch64-linux-ohos",
        "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-macro-redefined",
        "-ffunction-sections", "-fdata-sections",
        "-mbranch-protection=pac-ret+b-key+bti", "-fno-emulated-tls",
        "-D__OHOS__=1", "-D_GNU_SOURCE", "-DNDEBUG",
        "-nostdinc", f"-isystem{clang_inc}", f"-isystem{musl_arch_inc}", f"-isystem{musl_inc}",
        f"-I{inc_dir}", *pmaps, "-fPIE",
    ]
    o_crt = obj_d / "ohos_crt_start.o"
    o_main = obj_d / "ohos_xr_ufs_fiemap.o"
    o_bin = bin_d / "xr_ufs_fiemap-ohos-aarch64"
    run_c([*ohos_cf, "-c", src_dir / "ohos_crt_start.c", "-o", o_crt])
    run_c([*ohos_cf, "-c", src_dir / "xr_ufs_fiemap.c", "-o", o_main])
    run_c([
        clang_ohos, "--target=aarch64-linux-ohos", "-fuse-ld=lld", "-nostdlib", "-pie",
        "-Wl,-e,_start", "-Wl,--dynamic-linker=/lib/ld-musl-aarch64.so.1",
        "-Wl,--gc-sections", "-Wl,-z,max-page-size=4096",
        "-Wl,-z,defs,-z,relro,-z,now,-z,noexecstack,-z,force-bti",
        "-Wl,--build-id=none",
        o_crt, o_main, libc_so, builtins, "-o", o_bin,
    ])
    run_c([strip_bin, "--strip-unneeded", o_bin])
    o_bin.chmod(0o755)

    # 2. linux-aarch64 (glibc PIE, _FORTIFY_SOURCE=3)
    a_obj = obj_d / "la64_xr_ufs_fiemap.o"
    a_bin = bin_d / "xr_ufs_fiemap-linux-aarch64"
    run_c([
        "/usr/bin/aarch64-linux-gnu-gcc",
        "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=3",
        "-ffunction-sections", "-fdata-sections", "-fPIE",
        f"-I{inc_dir}", *pmaps, "-c", src_dir / "xr_ufs_fiemap.c", "-o", a_obj,
    ])
    run_c([
        "/usr/bin/aarch64-linux-gnu-gcc", "-pie",
        "-Wl,--gc-sections", "-Wl,-z,relro,-z,now,-z,noexecstack",
        "-Wl,--as-needed", "-Wl,--build-id=none",
        a_obj, "-o", a_bin,
    ])
    run_c([strip_bin, "--strip-unneeded", a_bin])
    a_bin.chmod(0o755)

    # 3. linux-x86_64 (glibc PIE, _FORTIFY_SOURCE=3)
    x_obj = obj_d / "lx64_xr_ufs_fiemap.o"
    x_bin = bin_d / "xr_ufs_fiemap-linux-x86_64"
    run_c([
        "/usr/bin/clang",
        "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=3",
        "-ffunction-sections", "-fdata-sections", "-fPIE",
        f"-I{inc_dir}", *pmaps, "-c", src_dir / "xr_ufs_fiemap.c", "-o", x_obj,
    ])
    run_c([
        "/usr/bin/clang", "-pie",
        "-Wl,--gc-sections", "-Wl,-z,relro,-z,now,-z,noexecstack",
        "-Wl,--as-needed", "-Wl,--build-id=none",
        x_obj, "-o", x_bin,
    ])
    run_c([strip_bin, "--strip-unneeded", x_bin])
    x_bin.chmod(0o755)

    (log_dir / f"build_{p_name}_fiemap.log").write_text("\n".join(logs) or "0 warnings, 0 errors\n", encoding="utf-8")
    return {o_bin.name: o_bin, a_bin.name: a_bin, x_bin.name: x_bin}


def audit_stock_pool_consumers(
    k4_symvers: Path,
    vendor_symvers: Path,
    pool_dirs: list[Path],
    llvm_bin: Path,
    out_json: Path,
) -> dict:
    """Transparent audit of how stock OS4 modules consume K-4 exported symbols."""
    ours = parse_symvers(k4_symvers)
    vendor = parse_symvers(vendor_symvers)
    k4_mod_names = {"mitee", "mitee_dynamic_secmem", "xr_mem_s1", "xr_ufs"}
    stock_k4_syms = {s: (crc, m) for s, (crc, m) in vendor.items() if m in k4_mod_names}

    mod_info_bin = str(llvm_bin / "llvm-nm")
    consumers: dict[str, list[str]] = {}
    scanned_kos = 0
    for d in pool_dirs:
        if not d.is_dir():
            continue
        for ko in sorted(d.rglob("*.ko")):
            if ko.stem in k4_mod_names:
                continue
            scanned_kos += 1
            out = subprocess.check_output([mod_info_bin, "-u", str(ko)], text=True, stderr=subprocess.DEVNULL)
            for ln in out.splitlines():
                parts = ln.split()
                if len(parts) >= 2 and parts[0] == "U" and parts[1] in stock_k4_syms:
                    consumers.setdefault(parts[1], []).append(ko.name)

    exact, delta, missing = [], [], []
    for sym in sorted(consumers):
        scrc, smod = stock_k4_syms[sym]
        clist = sorted(set(consumers[sym]))
        if sym not in ours:
            missing.append({"sym": sym, "stock_mod": smod, "os4_crc": scrc, "consumers": clist})
        elif ours[sym][0] == scrc:
            exact.append({"sym": sym, "mod": ours[sym][1], "crc": scrc, "consumers": clist})
        else:
            delta.append({
                "sym": sym, "mod": ours[sym][1], "our_crc": ours[sym][0],
                "os4_crc": scrc, "consumers": clist,
            })

    summary = {
        "scanned_stock_kos": scanned_kos,
        "consumed_k4_symbols": len(consumers),
        "exact_crc_match": len(exact),
        "closed_struct_crc_delta": len(delta),
        "closed_source_missing_exports": len(missing),
        "exact": exact,
        "delta": delta,
        "missing": missing,
    }
    out_json.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return summary


def main() -> int:
    ap = argparse.ArgumentParser(description="Build & L2-verify XRING O1 K-4 batch on Linux 6.18.32-4k.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--work-dir", required=True, help="Existing bootstrap_kbuild_618.py workspace on NVMe.")
    ap.add_argument("--out-dir", required=True, help="Destination artifact directory on NVMe.")
    ap.add_argument("--clang-bin", required=True, help="Kernel Clang 22 bin directory.")
    ap.add_argument("--ohos-llvm-root", required=True, help="OHOS Clang 18 (llvm) root directory.")
    ap.add_argument("--ohos-sysroot", required=True, help="OpenHarmony native sysroot directory.")
    ap.add_argument("--our-symvers", required=True, help="K-1 kernel Module.symvers.")
    ap.add_argument("--pure-symvers", default="", help="Pure GKI vmlinux-pure.symvers.")
    ap.add_argument("--vendor-symvers", required=True, help="OS4.0.5.0 vendor-modules.symvers.")
    ap.add_argument("--vmlinux", required=True, help="K-1 vmlinux for kcfi-ko-gate.py.")
    ap.add_argument("--kcfi-gate", required=True, help="Path to kcfi-ko-gate.py.")
    ap.add_argument("--abi-gate", required=True, help="Path to abi-gate.py.")
    ap.add_argument("--pool-dir", action="append", default=[], help="Stock OS4 module pool dirs (read-only).")
    ap.add_argument("--jobs", type=int, default=4, help="Parallel make jobs (default: 4).")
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

    ko_dir = out_dir / "k4_kos"
    unstr_dir = out_dir / "k4_kos_unstripped"
    test_ko_dir = out_dir / "qemu_test_kos"
    fiemap_dir = out_dir / "fiemap_bins"
    log_dir = out_dir / "logs"
    for d in (ko_dir, unstr_dir, test_ko_dir, fiemap_dir, log_dir):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True, exist_ok=True)

    passes = ["r1", "r2"] if args.repro else ["r1"]
    ko_hash_raw: dict[str, dict[str, str]] = {p: {} for p in passes}
    ko_hash_str: dict[str, dict[str, str]] = {p: {} for p in passes}
    fm_hash: dict[str, dict[str, str]] = {p: {} for p in passes}
    r1_records: list[dict] = []
    all_built_ok = True
    local_k4_sv = out_dir / "k4-local-exports.symvers"
    merged_extra_sv = out_dir / "k4-merged-extra.symvers"

    for p_name in passes:
        # Delete & recreate canonical stage path each pass (matches build_k3_batch_618.py)
        # so kernel Kbuild DW_AT_comp_dir / .note.gnu.build-id SHA-1 are 100% clean R1 == R2.
        stage = work_dir / "stage_k4_canonical"
        if stage.exists():
            shutil.rmtree(stage)
        stage.mkdir(parents=True)

        built_svs: list[Path] = []
        plan = [
            ("mitee", stage_mitee(repo, stage), [], []),
            ("xr_mem_s1", stage_xr_mem_s1(repo, stage), [], []),
            ("mitee_dynamic_secmem", stage_secmem(repo, stage),
             [f"-I{stage / 'secmem_tree/xring-modules/drivers/tee/mitee/mitee/tee'}"], []),
            ("xr_ufs", stage_xr_ufs(repo, stage), [],
             ["CONFIG_XRING_UFS=m", "CONFIG_XRING_UFS_CRYPTO=y",
              "CONFIG_XRING_UFS_RPMB=y", "CONFIG_XRING_UFS_EMBED_CORE=y"]),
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

        # Build 3-target cross-OS xr_ufs_fiemap CLI
        try:
            fbins = build_fiemap_round(
                repo, stage / "fiemap_build",
                Path(args.ohos_llvm_root).expanduser().resolve(),
                Path(args.ohos_sysroot).expanduser().resolve(),
                log_dir, p_name,
            )
            for bname, bp in sorted(fbins.items()):
                fm_hash[p_name][bname] = sha256_file(bp)
                if p_name == "r1":
                    shutil.copy2(bp, fiemap_dir / bname)
            print(f"[{p_name.upper()} PASS] xr_ufs_fiemap            bins={sorted(fbins.keys())}")
        except Exception as exc:
            all_built_ok = False
            print(f"[{p_name.upper()} FAIL] xr_ufs_fiemap: {exc}", file=sys.stderr)

        if p_name == "r1" and all_built_ok:
            merge_symvers(built_svs, local_k4_sv)
            merge_symvers([vendor_sv, *built_svs], merged_extra_sv)

            # Build isolated QEMU-only test modules (KUnit K-2/K-3/K-4 + dep mock + live probe)
            for t_rel in ("tests/kunit", "tests/kunit_k3", "tests/kunit_k4"):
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
                    if t_rel == "tests/kunit_k4":
                        shutil.copy2(tres["symvers"], out_dir / "k4-dep-mock.symvers")
                        m_sv = parse_symvers(Path(tres["symvers"]))
                        for sym, want in EXPECTED_MOCK_CRCS.items():
                            got = m_sv.get(sym, ("MISSING", ""))[0]
                            if got != want:
                                all_built_ok = False
                                print(f"[R1 FAIL] mock CRC {sym}: got={got} expected={want}", file=sys.stderr)
                else:
                    all_built_ok = False
                    print(tres["tail"], file=sys.stderr)
                print(f"[R1 {'PASS' if tres['ok'] else 'FAIL'}] {t_rel:<24} kos={tres['ko_names']} warn={tres['warnings']} ({tres['elapsed_sec']}s)")

    # Reproducibility R1 == R2 verification (unstripped + stripped .ko + 3 FIEMAP binaries)
    repro_ok = True
    repro_diffs: list[dict] = []
    if args.repro:
        for kname in sorted(set(ko_hash_str["r1"]) | set(ko_hash_str["r2"])):
            if (ko_hash_str["r1"].get(kname) != ko_hash_str["r2"].get(kname) or
                    ko_hash_raw["r1"].get(kname) != ko_hash_raw["r2"].get(kname)):
                repro_ok = False
                repro_diffs.append({
                    "artifact": kname,
                    "str_r1": ko_hash_str["r1"].get(kname), "str_r2": ko_hash_str["r2"].get(kname),
                    "raw_r1": ko_hash_raw["r1"].get(kname), "raw_r2": ko_hash_raw["r2"].get(kname),
                })
        for bname in sorted(set(fm_hash["r1"]) | set(fm_hash["r2"])):
            if fm_hash["r1"].get(bname) != fm_hash["r2"].get(bname):
                repro_ok = False
                repro_diffs.append({
                    "artifact": bname,
                    "r1": fm_hash["r1"].get(bname), "r2": fm_hash["r2"].get(bname),
                })
        print(f"[{'PASS' if repro_ok else 'FAIL'}] clean_r1_eq_r2 kos={len(ko_hash_str['r1'])} fiemap={len(fm_hash['r1'])} diffs={len(repro_diffs)}")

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
             "--json", str(out_dir / "k4-kcfi-gate.json")],
            log_dir / "l2_k4_kcfi_gate.log",
        )
        gates_ok &= run_gate(
            "abi_gate_k1_symvers",
            [sys.executable, "-B", str(Path(args.abi_gate).expanduser().resolve()),
             "--our-symvers", str(Path(args.our_symvers).expanduser().resolve()),
             "--extra-symvers", str(merged_extra_sv),
             "--modules", str(ko_dir),
             "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
             "--json", str(out_dir / "k4-abi-gate-k1.json"),
             "--out", str(out_dir / "k4-abi-gate-k1.md")],
            log_dir / "l2_k4_abi_gate_k1.log",
        )
        if args.pure_symvers and Path(args.pure_symvers).expanduser().is_file():
            gates_ok &= run_gate(
                "abi_gate_pure_symvers",
                [sys.executable, "-B", str(Path(args.abi_gate).expanduser().resolve()),
                 "--our-symvers", str(Path(args.pure_symvers).expanduser().resolve()),
                 "--extra-symvers", str(merged_extra_sv),
                 "--modules", str(ko_dir),
                 "--expect-vermagic", "6.18.32-4k SMP preempt mod_unload modversions aarch64",
                 "--json", str(out_dir / "k4-abi-gate-pure.json"),
                 "--out", str(out_dir / "k4-abi-gate-pure.md")],
                log_dir / "l2_k4_abi_gate_pure.log",
            )
        gates_ok &= run_gate(
            "k4_contracts_selftest",
            [sys.executable, "-B", str(repo / "scripts/check_k4_contracts.py"),
             "--repo-root", str(repo),
             "--tmp-dir", str(work_dir / "contract_tmp"),
             "--self-test"],
            log_dir / "l2_k4_contracts_selftest.log",
        )
        gates_ok &= run_gate(
            "k4_contracts_full",
            [sys.executable, "-B", str(repo / "scripts/check_k4_contracts.py"),
             "--repo-root", str(repo),
             "--tmp-dir", str(work_dir / "contract_tmp"),
             "--local-symvers", str(local_k4_sv),
             "--vendor-symvers", str(vendor_sv),
             "--fiemap-dir", str(fiemap_dir),
             "--llvm-bin", str(clang_bin),
             "--json", str(out_dir / "k4-contracts-report.json")],
            log_dir / "l2_k4_contracts_full.log",
        )
        # Hosted aarch64 cross _Static_assert check including xring_k4_logic.h
        a64_abi_bin = work_dir / "l2_abi_k4_aarch64"
        gates_ok &= run_gate(
            "abi_static_asserts_aarch64_hosted",
            ["/usr/bin/aarch64-linux-gnu-gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
             f"-I{repo / 'include'}", str(repo / "tests/abi/test_abi_static_asserts.c"),
             "-o", str(a64_abi_bin)],
            log_dir / "l2_k4_abi_static_aarch64.log",
        )
        if args.pool_dir:
            pool_summary = audit_stock_pool_consumers(
                local_k4_sv, vendor_sv,
                [Path(d).expanduser().resolve() for d in args.pool_dir],
                clang_bin, out_dir / "k4-stock-pool-audit.json",
            )
            print(
                f"[INFO] stock_pool_audit scanned={pool_summary['scanned_stock_kos']} "
                f"consumed={pool_summary['consumed_k4_symbols']} "
                f"exact={pool_summary['exact_crc_match']} "
                f"crc_delta={pool_summary['closed_struct_crc_delta']} "
                f"closed_missing={pool_summary['closed_source_missing_exports']}"
            )

    summary = {
        "passed": gates_ok,
        "all_built_ok": all_built_ok,
        "repro_checked": args.repro,
        "repro_ok": repro_ok,
        "repro_diffs": repro_diffs,
        "ko_sha256_stripped": ko_hash_str["r1"],
        "ko_sha256_unstripped": ko_hash_raw["r1"],
        "fiemap_sha256": fm_hash["r1"],
        "gates": gate_results,
        "stock_pool_audit_counts": {
            k: pool_summary[k] for k in (
                "scanned_stock_kos", "consumed_k4_symbols", "exact_crc_match",
                "closed_struct_crc_delta", "closed_source_missing_exports",
            )
        } if pool_summary else {},
        "modules": r1_records,
    }
    (out_dir / "k4-build-summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"K4_BATCH_SUMMARY passed={gates_ok} kos={len(ko_hash_str['r1'])} fiemap={len(fm_hash['r1'])} repro={repro_ok}")
    return 0 if gates_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
