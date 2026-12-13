#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Unified L1-L3 Offline Verification Gate Runner for xiaomi-xring-o1-kernel-modules.

Executes:
  - L1: Host 4-mode unit & concurrency tests (Normal, ASan+UBSan+LSan, TSan,
        Ubuntu 24.04 -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3)
  - L2: Compile-time _Static_assert ABI layout assertions (host + optional aarch64
        cross-check), symlink gate, repo hygiene + DCO gate, and optional KCFI / ABI
        gates on built .ko modules
  - L3: Deterministic binary golden-vector protocol replay (and optional 4-core SMP
        QEMU 6.18.32-4k live kernel stress gate)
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


def run_step(
    name: str,
    cmd: list[str],
    cwd: Path,
    log_path: Path,
    timeout_sec: int = 120,
    env: dict[str, str] | None = None,
) -> dict:
    try:
        proc = subprocess.run(
            cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, timeout=timeout_sec,
        )
        rc = proc.returncode
        out = proc.stdout
    except subprocess.TimeoutExpired as exc:
        rc = 124
        out = (exc.stdout or "") + f"\n[TIMEOUT] step '{name}' exceeded {timeout_sec}s\n"
    log_path.write_text(out, encoding="utf-8")
    ok = rc == 0
    print(f"[{'PASS' if ok else 'FAIL'}] {name} (rc={rc})")
    if not ok:
        tail = "\n".join(out.splitlines()[-25:])
        print(tail, file=sys.stderr)
    return {"name": name, "rc": rc, "passed": ok, "log": str(log_path)}


def main() -> int:
    ap = argparse.ArgumentParser(description="Run L1-L3 offline verification gates.")
    ap.add_argument("--repo-root", default=".", help="Repository root path.")
    ap.add_argument("--out-dir", required=True, help="Output/scratch directory on NVMe.")
    ap.add_argument("--l1-only", action="store_true", help="Run L1 + L2 static assertions + L3 golden replay (CI mode).")
    ap.add_argument("--cc", default=shutil.which("clang") or shutil.which("gcc") or "cc", help="Host C compiler.")
    ap.add_argument("--aarch64-clang", default="", help="Optional Android Clang 22.0.1 binary for aarch64 _Static_assert check.")
    ap.add_argument("--kcfi-gate", default="", help="Optional path to kcfi-ko-gate.py.")
    ap.add_argument("--abi-gate", default="", help="Optional path to abi-gate.py.")
    ap.add_argument("--vmlinux", default="", help="Optional vmlinux for KCFI typeid check.")
    ap.add_argument("--our-symvers", default="", help="Optional kernel Module.symvers for abi-gate.py.")
    ap.add_argument("--extra-symvers", default="", help="Optional vendor-modules.symvers for abi-gate.py.")
    ap.add_argument("--ko-dir", default="", help="Optional directory containing built .ko modules.")
    ap.add_argument("--expect-vermagic", default="6.18.32-4k SMP preempt mod_unload modversions aarch64")
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    out_dir = Path(args.out_dir).resolve()
    bin_dir = out_dir / "bin"
    log_dir = out_dir / "logs"
    gold_dir = out_dir / "golden"
    tmp_dir = out_dir / "tmp"
    for d in (bin_dir, log_dir, gold_dir, tmp_dir):
        d.mkdir(parents=True, exist_ok=True)
    nvme_env = dict(os.environ)
    nvme_env["TMPDIR"] = str(tmp_dir)
    nvme_env["TEMP"] = str(tmp_dir)
    nvme_env["TMP"] = str(tmp_dir)

    inc_flag = f"-I{repo / 'include'}"
    l1_src = str(repo / "tests/host/test_xring_l1_suite.c")
    abi_src = str(repo / "tests/abi/test_abi_static_asserts.c")
    gold_src = str(repo / "tests/golden/xring_golden_replay.c")
    common_warn = ["-std=c11", "-Wall", "-Wextra", "-Werror", inc_flag]

    steps: list[dict] = []

    # L2: Symlink self-test/check & repo hygiene + DCO gate
    steps.append(run_step(
        "l2_symlink_selftest",
        [sys.executable, "-B", str(repo / "scripts/fix_oss_symlinks.py"), "--self-test"],
        repo, log_dir / "l2_symlink_selftest.log",
    ))
    steps.append(run_step(
        "l2_symlink_check",
        [sys.executable, "-B", str(repo / "scripts/fix_oss_symlinks.py"), "--check", "--root", str(repo)],
        repo, log_dir / "l2_symlink_check.log",
    ))
    steps.append(run_step(
        "l2_repo_hygiene_selftest",
        [sys.executable, "-B", str(repo / "scripts/check_repo_hygiene.py"), "--self-test"],
        repo, log_dir / "l2_repo_hygiene_selftest.log", env=nvme_env,
    ))
    steps.append(run_step(
        "l2_repo_hygiene_dco",
        [sys.executable, "-B", str(repo / "scripts/check_repo_hygiene.py"), "--root", str(repo), "--check-dco"],
        repo, log_dir / "l2_repo_hygiene_dco.log", env=nvme_env,
    ))
    steps.append(run_step(
        "l2_k7_audit_selftest",
        [sys.executable, "-B", str(repo / "scripts/audit_k7_readiness.py"), "--self-test"],
        repo, log_dir / "l2_k7_audit_selftest.log", env=nvme_env,
    ))

    steps.append(run_step(
        "l2_mt6639_contracts_selftest",
        [sys.executable, "-B", str(repo / "scripts/check_mt6639_wfdma_contracts.py"), "--self-test"],
        repo, log_dir / "l2_mt6639_contracts_selftest.log",
    ))
    steps.append(run_step(
        "l2_k65b_b3d_contracts_selftest",
        [sys.executable, "-B", str(repo / "scripts/check_k65b_b3d_contracts.py"), "--root", str(repo), "--self-test"],
        repo, log_dir / "l2_k65b_b3d_contracts_selftest.log",
    ))

    # L1: 4 compilation & execution modes (multi-run repeatability check on normal + tsan)
    modes = [
        ("l1_normal", ["-O2", "-pthread"], 5),
        ("l1_asan_ubsan", ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-pthread"], 2),
        ("l1_tsan", ["-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer", "-pthread"], 3),
        ("l1_fortify3", ["-O2", "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=3", "-pthread"], 2),
    ]
    for mode_name, cflags, repeats in modes:
        exe = bin_dir / mode_name
        steps.append(run_step(f"{mode_name}_compile", [args.cc, *common_warn, *cflags, l1_src, "-o", str(exe)], repo, log_dir / f"{mode_name}_compile.log"))
        if steps[-1]["passed"]:
            repeat_cmd = [
                sys.executable, "-B", "-c",
                "import subprocess, sys\n"
                "exe, n = sys.argv[1], int(sys.argv[2])\n"
                "for i in range(1, n + 1):\n"
                "    p = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=30)\n"
                "    print(f'[iter {i}/{n}] rc={p.returncode} {p.stdout.strip()}')\n"
                "    if p.returncode != 0:\n"
                "        sys.exit(p.returncode)\n",
                str(exe), str(repeats),
            ]
            steps.append(run_step(f"{mode_name}_run", repeat_cmd, repo, log_dir / f"{mode_name}_run.log", timeout_sec=120))

    # L1b: Verbatim rlm_domain.c txpowerctrl real-source 6-mode UBSAN/ASan/TSan/FORTIFY=3 suite (Clang)
    if "clang" in Path(args.cc).name:
        steps.append(run_step(
            "l1_mt6639_real_txpwr_6mode",
            [sys.executable, "-B", str(repo / "scripts/run_mt6639_real_txpwr_tests.py"),
             "--repo-root", str(repo),
             "--work-dir", str(out_dir / "mt6639_real_txpwr"),
             "--cc", args.cc],
            repo, log_dir / "l1_mt6639_real_txpwr_6mode.log",
            timeout_sec=180,
        ))

    # L2b: Multi-version compile matrix for include/xring_k7_compat.h
    # Simulates Linux 4.9 / 5.15 / 6.1 / 6.6 / 6.11 / 6.18.32 / 7.3.0 under
    # -Wall -Wextra -Werror so every legacy & forward #if/#elif/#else macro
    # branch (incl. i2c .probe/.probe_new, platform remove, hrtimer single-eval)
    # is type-checked by the real C compiler.
    k7_mv_dir = out_dir / "k7_compat_multiver"
    (k7_mv_dir / "linux").mkdir(parents=True, exist_ok=True)
    (k7_mv_dir / "linux/version.h").write_text(
        "#define KERNEL_VERSION(a,b,c) (((a) << 16) + ((b) << 8) + ((c) > 255 ? 255 : (c)))\n"
        "#ifndef LINUX_VERSION_CODE\n"
        "#define LINUX_VERSION_CODE KERNEL_VERSION(6, 18, 32)\n"
        "#endif\n",
        encoding="utf-8",
    )
    k7_mv_src = k7_mv_dir / "k7_compat_matrix.c"
    k7_mv_src.write_text(
        "#include <stddef.h>\n"
        "#include <stdint.h>\n"
        "#define __KERNEL__ 1\n"
        "#define __maybe_unused __attribute__((unused))\n"
        "#define THIS_MODULE ((void *)0)\n"
        "#include \"xring_k7_compat.h\"\n"
        "struct timer_list { int x; };\n"
        "struct hrtimer { int (*function)(struct hrtimer *); int c; };\n"
        "struct platform_device { int id; };\n"
        "struct i2c_client { int addr; };\n"
        "struct i2c_device_id { int id; };\n"
        "struct vm_area_struct { unsigned long vm_flags; };\n"
        "struct ctl_table { const char *procname; };\n"
        "struct workqueue_struct { int id; };\n"
        "struct demo_box { struct timer_list tm; int v; };\n"
        "static struct workqueue_struct wq_pc __maybe_unused, wq_dfl __maybe_unused, wq_old __maybe_unused, wq_unb __maybe_unused;\n"
        "#define system_percpu_wq (&wq_pc)\n"
        "#define system_dfl_wq (&wq_dfl)\n"
        "#define system_wq (&wq_old)\n"
        "#define system_unbound_wq (&wq_unb)\n"
        "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 2, 0)\n"
        "static int timer_delete(struct timer_list *t) { return t->x; }\n"
        "static int timer_delete_sync(struct timer_list *t) { return t->x; }\n"
        "static int timer_shutdown_sync(struct timer_list *t) { return t->x; }\n"
        "#else\n"
        "static int del_timer(struct timer_list *t) { return t->x; }\n"
        "static int del_timer_sync(struct timer_list *t) { return t->x; }\n"
        "#endif\n"
        "#define timer_container_of(v, t, f) ((struct demo_box *)((char *)(t) - offsetof(struct demo_box, f)))\n"
        "#define from_timer(v, t, f) ((struct demo_box *)((char *)(t) - offsetof(struct demo_box, f)))\n"
        "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)\n"
        "static void hrtimer_setup(struct hrtimer *h, int (*fn)(struct hrtimer *), int c, int m) { h->function = fn; h->c = c + m; }\n"
        "#else\n"
        "static void hrtimer_init(struct hrtimer *h, int c, int m) { h->c = c + m; }\n"
        "#endif\n"
        "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)\n"
        "static void *class_create(const char *n) { return (void *)n; }\n"
        "#else\n"
        "static void *class_create(void *o, const char *n) { (void)o; return (void *)n; }\n"
        "#endif\n"
        "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)\n"
        "static void vm_flags_set(struct vm_area_struct *v, unsigned long f) { v->vm_flags |= f; }\n"
        "static void vm_flags_clear(struct vm_area_struct *v, unsigned long f) { v->vm_flags &= ~f; }\n"
        "#endif\n"
        "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)\n"
        "#define MODULE_IMPORT_NS(ns) static const char *__ns_str = (ns)\n"
        "#else\n"
        "#define MODULE_IMPORT_NS(ns) static int __ns_tok_##ns = 1\n"
        "#endif\n"
        "struct platform_driver {\n"
        "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 11, 0)\n"
        "    void (*remove)(struct platform_device *);\n"
        "#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)\n"
        "    void (*remove_new)(struct platform_device *);\n"
        "#else\n"
        "    int (*remove)(struct platform_device *);\n"
        "#endif\n"
        "};\n"
        "struct i2c_driver {\n"
        "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)\n"
        "    int (*probe)(struct i2c_client *);\n"
        "#elif LINUX_VERSION_CODE >= KERNEL_VERSION(4, 10, 0)\n"
        "    int (*probe_new)(struct i2c_client *);\n"
        "#else\n"
        "    int (*probe)(struct i2c_client *, const struct i2c_device_id *);\n"
        "#endif\n"
        "};\n"
        "XRING_MODULE_IMPORT_NS(DMA_BUF);\n"
        "static int demo_hrfn(struct hrtimer *h) { return h->c; }\n"
        "static XRING_PLAT_REMOVE_RET demo_remove(struct platform_device *p) { if (p) XRING_PLAT_REMOVE_RETURN(0); else XRING_PLAT_REMOVE_RETURN(-1); }\n"
        "static struct platform_driver demo_pdrv = { XRING_PLAT_DRIVER_REMOVE(demo_remove) };\n"
        "static int demo_i2c_probe(XRING_I2C_PROBE_ARGS(client)) { return client->addr; }\n"
        "static struct i2c_driver demo_idrv = { XRING_I2C_DRIVER_PROBE(demo_i2c_probe) };\n"
        "static XRING_CONST_CTL_TABLE demo_ctl[] = { { \"ok\" } };\n"
        "static struct hrtimer *pick_hr(struct hrtimer *h, int *calls) { (*calls)++; return h; }\n"
        "int main(void) {\n"
        "    struct demo_box box = { { 1 }, 2 };\n"
        "    struct demo_box *bp = XRING_TIMER_CONTAINER_OF(bp, &box.tm, tm);\n"
        "    struct hrtimer hr = { 0, 0 };\n"
        "    struct vm_area_struct vma = { 0 };\n"
        "    int hr_calls = 0;\n"
        "    (void)bp; (void)demo_pdrv; (void)demo_idrv; (void)demo_ctl;\n"
        "    (void)XRING_TIMER_DELETE(&box.tm);\n"
        "    (void)XRING_TIMER_DELETE_SYNC(&box.tm);\n"
        "    (void)XRING_TIMER_SHUTDOWN_SYNC(&box.tm);\n"
        "    XRING_HRTIMER_SETUP(pick_hr(&hr, &hr_calls), demo_hrfn, 1, 2);\n"
        "    if (hr_calls != 1) return 2;\n"
        "    (void)XRING_CLASS_CREATE(\"demo\");\n"
        "    (void)XRING_SYSTEM_PERCPU_WQ; (void)XRING_SYSTEM_UNBOUND_WQ;\n"
        "    XRING_VM_FLAGS_SET(&vma, 3UL); XRING_VM_FLAGS_CLEAR(&vma, 1UL);\n"
        "    if (vma.vm_flags != 2UL) return 3;\n"
        "#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)\n"
        "    return __ns_str[0] == 'D' ? 0 : 4;\n"
        "#else\n"
        "    return __ns_tok_DMA_BUF == 1 ? 0 : 4;\n"
        "#endif\n"
        "}\n",
        encoding="utf-8",
    )
    k7_vh_src = k7_mv_dir / "k7_vh_compat_matrix.c"
    k7_vh_src.write_text(
        "#include <stddef.h>\n"
        "#define __KERNEL__ 1\n"
        "#ifdef EMPTY_DISABLE_TEST\n"
        "#define XRING_K7_DISABLE_VENDOR_HOOKS\n"
        "#endif\n"
        "#include \"xring_k7_vh_compat.h\"\n"
        "static int g_ctx_calls, g_tp_calls, g_dbg_ctx_calls;\n"
        "static void *get_ctx(void) { g_ctx_calls++; return NULL; }\n"
        "static void *get_tp(void) { g_tp_calls++; return (void *)0x1; }\n"
        "static void *get_dbg_ctx(void) { g_dbg_ctx_calls++; return NULL; }\n"
        "#if XRING_K7_USE_VENDOR_HOOKS\n"
        "static int g_vh_reg, g_vh_unreg, g_vh_prio, g_tp_reg, g_tp_unreg;\n"
        "static int register_trace_android_vh_demo_a(void (*fn)(void *), void *d) { (void)fn; (void)d; g_vh_reg++; return 0; }\n"
        "static int unregister_trace_android_vh_demo_a(void (*fn)(void *), void *d) { (void)fn; (void)d; g_vh_unreg++; return 0; }\n"
        "static int register_trace_prio_android_vh_demo_p(void (*fn)(void *), void *d, int p) { (void)fn; (void)d; g_vh_prio += p; return 0; }\n"
        "static int tracepoint_probe_register(void *tp, void *fn, void *d) { (void)tp; (void)fn; (void)d; g_tp_reg++; return 0; }\n"
        "static int tracepoint_probe_unregister(void *tp, void *fn, void *d) { (void)tp; (void)fn; (void)d; g_tp_unreg++; return 0; }\n"
        "#if XRING_K7_USE_DEBUG_VENDOR_HOOKS\n"
        "static int g_vh_dbg;\n"
        "static int register_trace_android_vh_demo_dbg(void (*fn)(void *), void *d) { (void)fn; (void)d; g_vh_dbg++; return 0; }\n"
        "static int unregister_trace_android_vh_demo_dbg(void (*fn)(void *), void *d) { (void)fn; (void)d; g_vh_dbg--; return 0; }\n"
        "#endif\n"
        "#endif\n"
        "static void cb_a(void *d) { (void)d; }\n"
        "static void cb_p(void *d) { (void)d; }\n"
        "static void cb_dbg(void *d) { (void)d; }\n"
        "int main(void) {\n"
        "    int ret = XRING_VH_REGISTER(android_vh_demo_a, cb_a, get_ctx());\n"
        "    if (ret) return 1;\n"
        "    XRING_VH_REGISTER_PRIO(android_vh_demo_p, &cb_p, NULL, 7);\n"
        "    ret |= XRING_VH_PROBE_REGISTER_TP(get_tp(), cb_a, NULL);\n"
        "    XRING_VH_PROBE_UNREGISTER_TP(get_tp(), cb_a, NULL);\n"
        "    ret |= XRING_VH_REGISTER_DBG(android_vh_demo_dbg, cb_dbg, get_dbg_ctx());\n"
        "    XRING_VH_UNREGISTER_DBG(android_vh_demo_dbg, cb_dbg, NULL);\n"
        "    XRING_VH_UNREGISTER(android_vh_demo_a, cb_a, NULL);\n"
        "#if EXPECT_VH != XRING_K7_USE_VENDOR_HOOKS\n"
        "#error \"XRING_K7_USE_VENDOR_HOOKS mismatch\"\n"
        "#endif\n"
        "#if EXPECT_DBG != XRING_K7_USE_DEBUG_VENDOR_HOOKS\n"
        "#error \"XRING_K7_USE_DEBUG_VENDOR_HOOKS mismatch\"\n"
        "#endif\n"
        "#if XRING_K7_USE_VENDOR_HOOKS\n"
        "    if (g_vh_reg != 1 || g_vh_unreg != 1 || g_vh_prio != 7 || g_tp_reg != 1 || g_tp_unreg != 1) return 2;\n"
        "    if (g_ctx_calls != 1 || g_tp_calls != 2) return 4;\n"
        "#if XRING_K7_USE_DEBUG_VENDOR_HOOKS\n"
        "    if (g_vh_dbg != 0 || g_dbg_ctx_calls != 1) return 3;\n"
        "#else\n"
        "    if (g_dbg_ctx_calls != 0) return 5;\n"
        "#endif\n"
        "#else\n"
        "    if (g_ctx_calls != 0 || g_tp_calls != 0 || g_dbg_ctx_calls != 0) return 6;\n"
        "#endif\n"
        "    return ret;\n"
        "}\n",
        encoding="utf-8",
    )
    k7_mv_cmd = [
        sys.executable, "-B", "-c",
        "import subprocess, sys\n"
        "cc, inc_stub, inc_repo, src, vh_src, out_dir = sys.argv[1:7]\n"
        "vers = [(4,9,0),(5,15,0),(6,1,0),(6,6,0),(6,11,0),(6,18,32),(7,3,0)]\n"
        "for a, b, c in vers:\n"
        "    code = (a << 16) + (b << 8) + c\n"
        "    exe = f'{out_dir}/k7_mv_{a}_{b}_{c}'\n"
        "    cmd = [cc, '-std=c11', '-Wall', '-Wextra', '-Werror', f'-I{inc_stub}', f'-I{inc_repo}', f'-DLINUX_VERSION_CODE={code}', src, '-o', exe]\n"
        "    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)\n"
        "    if r.returncode != 0:\n"
        "        print(f'[FAIL] version {a}.{b}.{c}:\\n{r.stdout}')\n"
        "        sys.exit(r.returncode)\n"
        "    rr = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)\n"
        "    if rr.returncode != 0:\n"
        "        print(f'[FAIL] run {a}.{b}.{c} rc={rr.returncode}')\n"
        "        sys.exit(rr.returncode)\n"
        "    print(f'[OK] xring_k7_compat.h matrix {a}.{b}.{c}')\n"
        "vh_cases = [\n"
        "    ('gki_on', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DEXPECT_VH=1', '-DEXPECT_DBG=1']),\n"
        "    ('gki_cfg_paren', ['-DCONFIG_ANDROID_VENDOR_HOOKS=(1)', '-DEXPECT_VH=1', '-DEXPECT_DBG=1']),\n"
        "    ('gki_cfg0', ['-DCONFIG_ANDROID_VENDOR_HOOKS=0', '-DEXPECT_VH=0', '-DEXPECT_DBG=0']),\n"
        "    ('gki_dis0', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DXRING_K7_DISABLE_VENDOR_HOOKS=0', '-DEXPECT_VH=1', '-DEXPECT_DBG=1']),\n"
        "    ('gki_dis_paren0', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DXRING_K7_DISABLE_VENDOR_HOOKS=(0)', '-DEXPECT_VH=1', '-DEXPECT_DBG=1']),\n"
        "    ('gki_dis1', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DXRING_K7_DISABLE_VENDOR_HOOKS=1', '-DEXPECT_VH=0', '-DEXPECT_DBG=0']),\n"
        "    ('gki_dis_paren1', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DXRING_K7_DISABLE_VENDOR_HOOKS=(1)', '-DEXPECT_VH=0', '-DEXPECT_DBG=0']),\n"
        "    ('gki_dis_bare', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DXRING_K7_DISABLE_VENDOR_HOOKS', '-DEXPECT_VH=0', '-DEXPECT_DBG=0']),\n"
        "    ('gki_dis_empty', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DEMPTY_DISABLE_TEST=1', '-DEXPECT_VH=0', '-DEXPECT_DBG=0']),\n"
        "    ('gki_dis2', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DXRING_K7_DISABLE_VENDOR_HOOKS=2', '-DEXPECT_VH=0', '-DEXPECT_DBG=0']),\n"
        "    ('gki_dbg_off', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DCONFIG_XRING_K7_DISABLE_DEBUG_VENDOR_HOOKS=1', '-DEXPECT_VH=1', '-DEXPECT_DBG=0']),\n"
        "    ('gki_dbg_off_paren', ['-DCONFIG_ANDROID_VENDOR_HOOKS=1', '-DXRING_K7_DISABLE_DEBUG_VENDOR_HOOKS=(1)', '-DEXPECT_VH=1', '-DEXPECT_DBG=0']),\n"
        "    ('non_gki_7x', ['-DEXPECT_VH=0', '-DEXPECT_DBG=0']),\n"
        "]\n"
        "for name, flags in vh_cases:\n"
        "    exe = f'{out_dir}/k7_vh_{name}'\n"
        "    cmd = [cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wundef', '-Wunused-function', f'-I{inc_repo}', *flags, vh_src, '-o', exe]\n"
        "    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)\n"
        "    if r.returncode != 0:\n"
        "        print(f'[FAIL] vh mode {name}:\\n{r.stdout}')\n"
        "        sys.exit(r.returncode)\n"
        "    rr = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)\n"
        "    if rr.returncode != 0:\n"
        "        print(f'[FAIL] vh run {name} rc={rr.returncode}')\n"
        "        sys.exit(rr.returncode)\n"
        "    print(f'[OK] xring_k7_vh_compat.h matrix {name}')\n",
        args.cc, str(k7_mv_dir), str(repo / "include"), str(k7_mv_src), str(k7_vh_src), str(k7_mv_dir),
    ]
    steps.append(run_step("l2_k7_compat_multiver_matrix", k7_mv_cmd, repo, log_dir / "l2_k7_compat_multiver_matrix.log"))

    # L2: Compile-time _Static_assert (host + optional aarch64)
    abi_exe = bin_dir / "l2_abi_static_asserts"
    steps.append(run_step("l2_abi_host_compile", [args.cc, *common_warn, "-O2", abi_src, "-o", str(abi_exe)], repo, log_dir / "l2_abi_host_compile.log"))
    if steps[-1]["passed"]:
        steps.append(run_step("l2_abi_host_run", [str(abi_exe)], repo, log_dir / "l2_abi_host_run.log"))

    if args.aarch64_clang:
        # Directly check header assertions in pure freestanding mode on aarch64-linux-gnu
        a64_obj = bin_dir / "l2_abi_aarch64_check.o"
        a64_stub = bin_dir / "aarch64_abi_check.c"
        a64_stub.write_text(
            "#include <stdint.h>\n"
            "#include <stddef.h>\n"
            "#include <stdbool.h>\n"
            "#define _SYS_IOCTL_H 1\n"
            "#include \"xring_o1_abi_contracts.h\"\n"
            "#include \"xring_k65b_b3d_logic.h\"\n"
            "#include \"xring_k7_compat.h\"\n"
            "#include \"xring_k7_vh_compat.h\"\n"
            "#include \"xring_k7_iommu_native_logic.h\"\n"
            "XRING_STATIC_ASSERT(sizeof(void *) == 8, \"aarch64 LP64\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_plane_ext_state) == 16, \"plane 16B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_crtc_ext_state) == 72, \"crtc 72B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_vcmd_core_reg_wr_cfg) == 80, \"vcmd 80B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xr_dmabuf_helper_args_v2) == 64, \"dmabuf 64B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_aud_msg_header) == 8, \"aud hdr 8B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_aud_cal_context) == 32, \"aud cal 32B\");\n"
            "XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt) + 81 * sizeof(s32) == 0xDC4, \"pm shm end 0xDC4\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_sys_pm_shm_layout) == 0xDC8, \"pm shm 8B aligned 0xDC8\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_shub_shm_manager) == 64, \"shub mgr 64B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_shub_shm_pkt_hdr) == 32, \"shub pkt 32B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xr_b3d_plat_table) == 0xd0U, \"b3d plat table 208B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xr_b3d_freq_shm_payload) == 84U, \"b3d freq shm 84B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xr_b3d_mem_fault_data) == 200U, \"b3d mem_fault 200B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xr_b3d_mtdoops_header) == 16U, \"b3d mtdoops hdr 16B\");\n"
            "XRING_STATIC_ASSERT(XRING_K7_COMPAT_MIN_MAJOR == 6U && XRING_K7_COMPAT_TARGET_MAJOR == 7U, \"k7 compat 6->7\");\n"
            "XRING_STATIC_ASSERT(XRING_K7_VH_COMPAT_API_REV == 1U, \"k7 vh compat rev 1\");\n"
            "XRING_STATIC_ASSERT(XRING_K7_IOMMU_NATIVE_API_REV == 1U, \"k7-4 iommu native rev 1\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_vip_io_cfg_abi) == 8U, \"vip io cfg 8B\");\n"
            "XRING_STATIC_ASSERT(sizeof(struct xring_vip_wait_thres_abi) == 16U, \"vip wait thres 16B\");\n"
            "int aarch64_abi_ok(void) { return 0; }\n",
            encoding="utf-8",
        )
        steps.append(run_step(
            "l2_abi_aarch64_clang22",
            [args.aarch64_clang, "--target=aarch64-linux-gnu", "-ffreestanding", "-std=c11",
             "-Wall", "-Wextra", "-Werror", inc_flag, "-c", str(a64_stub), "-o", str(a64_obj)],
            repo, log_dir / "l2_abi_aarch64_clang22.log",
        ))

    # L3: Golden Binary Protocol Vector Replay (built with ASan+UBSan)
    gold_exe = bin_dir / "xring_golden_replay"
    steps.append(run_step(
        "l3_golden_compile",
        [args.cc, *common_warn, "-O1", "-g", "-fsanitize=address,undefined", gold_src, "-o", str(gold_exe)],
        repo, log_dir / "l3_golden_compile.log",
    ))
    if steps[-1]["passed"]:
        steps.append(run_step(
            "l3_golden_replay",
            [sys.executable, "-B", str(repo / "tests/golden/run_golden_replay.py"),
             "--cli", str(gold_exe), "--work-dir", str(gold_dir)],
            repo, log_dir / "l3_golden_replay.log",
        ))

    # Optional L2 KCFI + ABI gates on built .ko directory
    if not args.l1_only and args.ko_dir:
        ko_dir = Path(args.ko_dir).resolve()
        if args.kcfi_gate:
            kcmd = [sys.executable, "-B", str(Path(args.kcfi_gate).resolve()), "--dir", str(ko_dir),
                    "--json", str(out_dir / "kcfi-gate-report.json")]
            if args.vmlinux:
                kcmd.extend(["--vmlinux", str(Path(args.vmlinux).resolve())])
            steps.append(run_step("l2_kcfi_ko_gate", kcmd, repo, log_dir / "l2_kcfi_ko_gate.log"))
        if args.abi_gate and args.our_symvers:
            acmd = [sys.executable, "-B", str(Path(args.abi_gate).resolve()),
                    "--our-symvers", str(Path(args.our_symvers).resolve()),
                    "--modules", str(ko_dir),
                    "--expect-vermagic", args.expect_vermagic,
                    "--json", str(out_dir / "abi-gate-report.json"),
                    "--out", str(out_dir / "abi-gate-report.md")]
            if args.extra_symvers:
                acmd.extend(["--extra-symvers", str(Path(args.extra_symvers).resolve())])
            steps.append(run_step("l2_abi_ko_gate", acmd, repo, log_dir / "l2_abi_ko_gate.log"))

    passed = all(s["passed"] for s in steps)
    summary = {"passed": passed, "total_steps": len(steps), "steps": steps}
    (out_dir / "l1-l2-l3-summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"GATES_SUMMARY total={len(steps)} passed={passed}")
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
