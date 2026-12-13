#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel Gate for K-4 Batch.

100% offline (zero device commands). Boots K-1 Linux 6.18.32-4k Image inside
4-core SMP qemu-system-aarch64 (synchronous MTE KASAN + KCFI) and executes:
  1. Exact UTS_RELEASE == "6.18.32-4k";
  2. Native Linux KUnit KTAP regression (15/15 total):
       - xring_o1_kunit_suite.ko (K-2 contracts: pass:5 fail:0 skip:0 total:5)
       - xring_k3_kunit_suite.ko (K-3 batch cores: pass:5 fail:0 skip:0 total:5)
       - xring_k4_kunit_suite.ko (K-4 batch cores: pass:5 fail:0 skip:0 total:5)
  3. Negative zero-DT probe of unmodified mitee.ko (without mitee_disable=1):
     must fail cleanly without oops/warn/panic/leak.
  4. 20-cycle LIFO insmod -> rmmod stress on ALL 4 REAL self-built K-4 modules
     against QEMU-only xring_k4_dep_mock.ko (5 OS4-CRC-matched stubs):
       insmod: mitee.ko (mitee_disable=1) -> xr_mem_s1.ko ->
               mitee_dynamic_secmem.ko (allow_no_tee=1) -> xr_ufs.ko
       verify: /dev/mitee_dynamic_secmem & /sys/bus/platform/drivers/ufshcd-xring
       rmmod : xr_ufs -> mitee_dynamic_secmem -> xr_mem_s1 -> mitee
  5. Live exported symbol probe (xring_k4_live_probe.ko) exercising loaded
     production mitee, mitee_dynamic_secmem, xr_mem_s1, and xr_ufs APIs under
     MTE KASAN + KCFI.
  6. Live userspace xr_ufs_fiemap invocation inside Linux 6.18.32-4k guest
     (test-only static build of tools/xr_ufs_fiemap/xr_ufs_fiemap.c):
     verifies --version, empty file, O_NOFOLLOW symlink rejection, O_NONBLOCK
     FIFO rejection without blocking, and directory rejection.
  7. Hard kernel ring-buffer check: oops=0 bug=0 warn=0 cfi=0 kasan=0.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

QEMU_K4_INIT_C = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

static void mkdir_p(const char *path, mode_t mode)
{
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, mode);
            *p = '/';
        }
    }
    (void)mkdir(tmp, mode);
}

static void poweroff_clean(void)
{
    fflush(stdout);
    fflush(stderr);
    sync();
    usleep(50000);
    reboot(RB_POWER_OFF);
    for (;;)
        sleep(1);
}

static int insmod_params(const char *path, const char *params, int allow_fail)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (!allow_fail)
            printf("[QEMU_K4_ERR] open %s errno=%d\n", path, errno);
        return -errno;
    }
    long rc = syscall(__NR_finit_module, fd, params ? params : "", 0);
    int saved = errno;
    close(fd);
    if (rc != 0) {
        if (!allow_fail)
            printf("[QEMU_K4_ERR] finit_module %s params='%s' errno=%d\n",
                   path, params ? params : "", saved);
        return -saved;
    }
    return 0;
}

static int rmmod_clean(const char *name)
{
    long rc = syscall(__NR_delete_module, name, O_NONBLOCK);
    int saved = errno;
    if (rc != 0) {
        printf("[QEMU_K4_ERR] delete_module %s failed errno=%d\n", name, saved);
        return -1;
    }
    return 0;
}

static int path_is_mode(const char *p, mode_t type_mask)
{
    struct stat st;
    return stat(p, &st) == 0 && (st.st_mode & S_IFMT) == type_mask;
}

static int run_tool(const char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0)
        return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

static int count_substr(const char *hay, const char *needle)
{
    int cnt = 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += nlen)
        cnt++;
    return cnt;
}

int main(void)
{
    mkdir_p("/proc", 0755);
    mkdir_p("/sys", 0755);
    mkdir_p("/dev", 0755);
    mkdir_p("/run/fm", 0755);
    (void)mount("proc", "/proc", "proc", 0, NULL);
    (void)mount("sysfs", "/sys", "sysfs", 0, NULL);
    (void)mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    (void)mount("tmpfs", "/run/fm", "tmpfs", 0, NULL);
    mkdir_p("/sys/kernel/debug", 0755);
    (void)mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);

    struct utsname uts;
    memset(&uts, 0, sizeof(uts));
    uname(&uts);
    int uts_ok = (strcmp(uts.release, "6.18.32-4k") == 0);
    printf("[K4_UTS] release=%s ok=%d\n", uts.release, uts_ok);

    /* 1. Native KUnit KTAP (K-2 + K-3 + K-4 = 15/15) */
    int kunit_load_ok = 1;
    if (insmod_params("/kmod/kunit.ko", "enable=1", 0) != 0)
        kunit_load_ok = 0;
    const char *kunit_mods[3] = {
        "/kmod/xring_o1_kunit_suite.ko",
        "/kmod/xring_k3_kunit_suite.ko",
        "/kmod/xring_k4_kunit_suite.ko",
    };
    const char *kunit_names[3] = {
        "xring_o1_kunit_suite",
        "xring_k3_kunit_suite",
        "xring_k4_kunit_suite",
    };
    for (int i = 0; i < 3 && kunit_load_ok; i++) {
        if (insmod_params(kunit_mods[i], "", 0) != 0)
            kunit_load_ok = 0;
        else if (rmmod_clean(kunit_names[i]) != 0)
            kunit_load_ok = 0;
    }
    if (kunit_load_ok)
        (void)rmmod_clean("kunit");
    printf("[K4_KUNIT] load_cycle_ok=%d\n", kunit_load_ok);

    /* 2. Load QEMU-only dep mock (5 OS4-CRC-matched stubs: xr_dfx + fbe) */
    int mock_ok = (insmod_params("/kmod/xring_k4_dep_mock.ko", "", 0) == 0);

    /* 3. Negative zero-DT probe of mitee.ko without mitee_disable=1 */
    int mitee_neg_rc = mock_ok ? insmod_params("/kmod/mitee.ko", "", 1) : 0;
    int mitee_neg_ok = (mock_ok && mitee_neg_rc < 0);
    printf("[K4_MITEE_NEG] zero_dt_rc=%d ok=%d\n", mitee_neg_rc, mitee_neg_ok);

    /* 4. 20-cycle LIFO insmod/rmmod stress across all 4 REAL K-4 modules */
    int stress_ok = mock_ok;
    int dev_node_ok = 0;
    int ufs_drv_ok = 0;
    for (int cyc = 1; cyc <= 20 && stress_ok; cyc++) {
        if (insmod_params("/kmod/mitee.ko", "mitee_disable=1", 0) != 0) {
            stress_ok = 0; break;
        }
        if (insmod_params("/kmod/xr_mem_s1.ko", "", 0) != 0) {
            stress_ok = 0; break;
        }
        if (insmod_params("/kmod/mitee_dynamic_secmem.ko", "allow_no_tee=1", 0) != 0) {
            stress_ok = 0; break;
        }
        if (insmod_params("/kmod/xr_ufs.ko", "", 0) != 0) {
            stress_ok = 0; break;
        }
        if (cyc == 1) {
            dev_node_ok = path_is_mode("/dev/dynamic_secmem", S_IFCHR) ||
                          path_is_mode("/sys/class/dynamic_secmem/dynamic_secmem", S_IFDIR);
            ufs_drv_ok = path_is_mode("/sys/bus/platform/drivers/ufshcd-xring", S_IFDIR);
        }
        if (rmmod_clean("xr_ufs") != 0 ||
            rmmod_clean("mitee_dynamic_secmem") != 0 ||
            rmmod_clean("xr_mem_s1") != 0 ||
            rmmod_clean("mitee") != 0) {
            stress_ok = 0; break;
        }
    }
    printf("[K4_REAL_STRESS] ok=%d cycles=20 dev_secmem=%d ufs_drv=%d\n",
           stress_ok, dev_node_ok, ufs_drv_ok);

    /* 5. Live exported symbol probe across all 4 loaded production K-4 modules */
    int live_probe_ok = 0;
    if (stress_ok) {
        if (insmod_params("/kmod/mitee.ko", "mitee_disable=1", 0) == 0 &&
            insmod_params("/kmod/xr_mem_s1.ko", "", 0) == 0 &&
            insmod_params("/kmod/mitee_dynamic_secmem.ko", "allow_no_tee=1", 0) == 0 &&
            insmod_params("/kmod/xr_ufs.ko", "", 0) == 0) {
            if (insmod_params("/kmod/xring_k4_live_probe.ko", "", 0) == 0) {
                if (rmmod_clean("xring_k4_live_probe") == 0)
                    live_probe_ok = 1;
            }
            (void)rmmod_clean("xr_ufs");
            (void)rmmod_clean("mitee_dynamic_secmem");
            (void)rmmod_clean("xr_mem_s1");
            (void)rmmod_clean("mitee");
        }
    }
    if (mock_ok)
        (void)rmmod_clean("xring_k4_dep_mock");
    printf("[K4_LIVE_PROBE] ok=%d\n", live_probe_ok);

    /* 6. Guest userspace xr_ufs_fiemap security boundary tests on Linux 6.18.32-4k */
    int fiemap_ok = 0;
    {
        int efd = open("/run/fm/empty.bin", O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (efd >= 0) close(efd);
        (void)symlink("/run/fm/empty.bin", "/run/fm/link.bin");
        (void)mkfifo("/run/fm/pipe.fifo", 0600);
        (void)mkdir("/run/fm/sub", 0700);
        const char *const av_ver[] = { "/bin/xr_ufs_fiemap", "--version", NULL };
        const char *const av_emp[] = { "/bin/xr_ufs_fiemap", "--dry-run", "--json", "/run/fm/empty.bin", NULL };
        const char *const av_sym[] = { "/bin/xr_ufs_fiemap", "--dry-run", "/run/fm/link.bin", NULL };
        const char *const av_fif[] = { "/bin/xr_ufs_fiemap", "--dry-run", "/run/fm/pipe.fifo", NULL };
        const char *const av_dir[] = { "/bin/xr_ufs_fiemap", "--dry-run", "/run/fm/sub", NULL };
        const char *const av_bs[]  = { "/bin/xr_ufs_fiemap", "--block-size", "3000", "/run/fm/empty.bin", NULL };
        int r_ver = run_tool(av_ver);
        int r_emp = run_tool(av_emp);
        int r_sym = run_tool(av_sym);
        int r_fif = run_tool(av_fif);
        int r_dir = run_tool(av_dir);
        int r_bs  = run_tool(av_bs);
        fiemap_ok = (r_ver == 0 && r_emp == 0 && r_sym != 0 && r_fif != 0 && r_dir != 0 && r_bs == 2);
        printf("[K4_FIEMAP_GUEST] ok=%d ver=%d emp=%d sym=%d fif=%d dir=%d bs=%d\n",
               fiemap_ok, r_ver, r_emp, r_sym, r_fif, r_dir, r_bs);
    }

    /* 7. Inspect kernel ring buffer */
    int klog_ok = 0, oops = 0, bugs = 0, warns = 0, cfi = 0, kasan = 0;
    int kunit_k2_ok = 0, kunit_k3_ok = 0, kunit_k4_ok = 0;
    int ksz = klogctl(10 /* SYSLOG_ACTION_SIZE_BUFFER */, NULL, 0);
    if (ksz < 262144) ksz = 262144;
    char *kbuf = calloc(1, (size_t)ksz + 16);
    if (kbuf) {
        int n = klogctl(3 /* SYSLOG_ACTION_READ_ALL */, kbuf, ksz);
        if (n > 0) {
            kbuf[n] = '\0';
            klog_ok = 1;
            oops  = count_substr(kbuf, "Internal error: Oops") + count_substr(kbuf, "Unable to handle kernel");
            bugs  = count_substr(kbuf, "kernel BUG at") + count_substr(kbuf, "Kernel panic -");
            warns = count_substr(kbuf, "WARNING: CPU:");
            cfi   = count_substr(kbuf, "CFI failure");
            kasan = count_substr(kbuf, "BUG: KASAN:");
            int has_not_ok = (strstr(kbuf, "not ok ") != NULL);
            int t55 = count_substr(kbuf, "pass:5 fail:0 skip:0 total:5");
            if (!has_not_ok && t55 >= 3) {
                kunit_k2_ok = (strstr(kbuf, "ok 1 xring_o1_core_contracts") != NULL);
                kunit_k3_ok = (strstr(kbuf, "ok 1 xring_k3_batch_contracts") != NULL);
                kunit_k4_ok = (strstr(kbuf, "ok 1 xring_k4_batch") != NULL);
            }
            if (!strstr(kbuf, "K4_LIVE_PROBE_PASS"))
                live_probe_ok = 0;
        }
        free(kbuf);
    }

    if (uts_ok && klog_ok && oops == 0 && bugs == 0 && warns == 0 && cfi == 0 && kasan == 0 &&
        kunit_load_ok && kunit_k2_ok && kunit_k3_ok && kunit_k4_ok &&
        mitee_neg_ok && stress_ok && dev_node_ok && ufs_drv_ok && live_probe_ok && fiemap_ok) {
        printf("QEMU_K4_LIVE_GATE: uts=6.18.32-4k kunit_k2=PASS kunit_k3=PASS kunit_k4=PASS "
               "real_mods=4 mitee_neg=PASS live_probe=PASS fiemap_guest=PASS cycles=20 "
               "oops=0 bug=0 warn=0 cfi=0 kasan=0 result=ALL_PASS\n");
    } else {
        printf("QEMU_K4_LIVE_GATE: uts=%d klog=%d oops=%d bug=%d warn=%d cfi=%d kasan=%d "
               "kunit_ld=%d k2=%d k3=%d k4=%d mitee_neg=%d stress=%d dev=%d ufs_drv=%d "
               "live_probe=%d fiemap=%d result=FAIL\n",
               uts_ok, klog_ok, oops, bugs, warns, cfi, kasan,
               kunit_load_ok, kunit_k2_ok, kunit_k3_ok, kunit_k4_ok,
               mitee_neg_ok, stress_ok, dev_node_ok, ufs_drv_ok,
               live_probe_ok, fiemap_ok);
    }
    poweroff_clean();
    return 0;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 4-core SMP QEMU 6.18.32-4k live K-4 gate.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--image", required=True)
    ap.add_argument("--ko-dir", required=True, help="Production k4_kos directory.")
    ap.add_argument("--test-ko-dir", required=True, help="Test-only qemu_test_kos directory.")
    ap.add_argument("--kunit-ko", required=True)
    ap.add_argument("--bionic-cc", required=True)
    ap.add_argument("--qemu-bin-dir", default="", help="Optional cached qemu root dir (read-only).")
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--log-file", required=True)
    args = ap.parse_args()

    work = Path(args.work_dir).expanduser().resolve()
    if str(work).startswith(("/tmp/", "/dev/shm/")) or str(work) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to use RAM disk (/tmp or /dev/shm).")
    work.mkdir(parents=True, exist_ok=True)
    repo = Path(args.repo_root).expanduser().resolve()
    ko_dir = Path(args.ko_dir).expanduser().resolve()
    tko_dir = Path(args.test_ko_dir).expanduser().resolve()
    log_file = Path(args.log_file).expanduser().resolve()
    log_file.parent.mkdir(parents=True, exist_ok=True)
    bionic_cc = Path(args.bionic_cc).expanduser().resolve()
    if not bionic_cc.is_file():
        raise SystemExit(f"Missing --bionic-cc compiler: {bionic_cc}")

    init_c = work / "qemu_k4_init.c"
    init_bin = work / "qemu_k4_init"
    init_c.write_text(QEMU_K4_INIT_C, encoding="utf-8")
    subprocess.run([
        str(bionic_cc), "-static", "-O2", "-Wall", "-Wextra", "-Werror",
        "-mbranch-protection=standard", "-Wl,-z,force-bti,-z,relro,-z,now,-z,noexecstack",
        str(init_c), "-o", str(init_bin),
    ], check=True)

    # Test-only static guest build of tools/xr_ufs_fiemap/xr_ufs_fiemap.c (initramfs has no glibc .so)
    fm_static = work / "xr_ufs_fiemap_guest_static"
    subprocess.run([
        str(bionic_cc), "-static", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-macro-redefined", "-mbranch-protection=standard",
        f"-I{repo / 'include'}",
        str(repo / "tools/xr_ufs_fiemap/xr_ufs_fiemap.c"),
        "-Wl,-z,force-bti,-z,relro,-z,now,-z,noexecstack",
        "-o", str(fm_static),
    ], check=True)

    rfs = work / "qemu_rfs"
    if rfs.exists():
        shutil.rmtree(rfs)
    (rfs / "kmod").mkdir(parents=True)
    (rfs / "bin").mkdir(parents=True)
    shutil.copy2(init_bin, rfs / "init")
    (rfs / "init").chmod(0o755)
    shutil.copy2(fm_static, rfs / "bin/xr_ufs_fiemap")
    (rfs / "bin/xr_ufs_fiemap").chmod(0o755)

    for name in ("mitee.ko", "xr_mem_s1.ko", "mitee_dynamic_secmem.ko", "xr_ufs.ko"):
        src = ko_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing required production module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)

    for name in (
        "xring_o1_kunit_suite.ko",
        "xring_k3_kunit_suite.ko",
        "xring_k4_kunit_suite.ko",
        "xring_k4_dep_mock.ko",
        "xring_k4_live_probe.ko",
    ):
        src = tko_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing required test module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)

    shutil.copy2(Path(args.kunit_ko).expanduser().resolve(), rfs / "kmod/kunit.ko")

    cpio_path = work / "initramfs_k4.cpio"
    p_find = subprocess.Popen(["find", ".", "-print0"], cwd=rfs, stdout=subprocess.PIPE)
    with cpio_path.open("wb") as fo:
        subprocess.run(["cpio", "--null", "-o", "-H", "newc", "--quiet"],
                       cwd=rfs, stdin=p_find.stdout, stdout=fo, check=True)
    assert p_find.wait() == 0

    sys_qemu = shutil.which("qemu-system-aarch64")
    qenv = dict(os.environ)
    if sys_qemu:
        qexe = Path(sys_qemu)
    elif args.qemu_bin_dir:
        qroot = Path(args.qemu_bin_dir).expanduser().resolve()
        qexe = qroot / "usr/bin/qemu-system-aarch64"
        qenv["LD_LIBRARY_PATH"] = f"{qroot / 'usr/lib'}:/usr/lib"
    else:
        raise SystemExit("qemu-system-aarch64 not on PATH and --qemu-bin-dir not provided.")

    qproc = subprocess.run([
        str(qexe),
        "-M", "virt,gic-version=3,mte=on",
        "-cpu", "max,pauth-impdef=on,lpa2=off,sme=off",
        "-smp", "4",
        "-m", "2048",
        "-nic", "none",
        "-nographic",
        "-no-reboot",
        "-kernel", str(Path(args.image).expanduser().resolve()),
        "-initrd", str(cpio_path),
        "-append", "earlycon=pl011,0x09000000 console=ttyAMA0 loglevel=7 kunit.enable=1 rdinit=/init",
    ], env=qenv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", timeout=150)
    log_file.write_text(qproc.stdout, encoding="utf-8")

    for ln in qproc.stdout.splitlines():
        if any(t in ln for t in (
            "[K4_UTS]", "[K4_KUNIT]", "[K4_MITEE_NEG]", "[K4_REAL_STRESS]",
            "[K4_LIVE_PROBE]", "[K4_FIEMAP_GUEST]", "K4_LIVE_PROBE_PASS",
            "xring_o1_core_contracts", "xring_k3_batch_contracts", "xring_k4_batch",
            "# Totals:", "QEMU_K4_LIVE_GATE", "[QEMU_K4_ERR]",
        )):
            print(ln)

    fatal_markers = (
        "Internal error: Oops", "Unable to handle kernel", "CFI failure",
        "kernel BUG at", "BUG: KASAN:", "Kernel panic -", "WARNING: CPU:",
    )
    fatal_hits = [ln for ln in qproc.stdout.splitlines() if any(m in ln for m in fatal_markers)]
    if fatal_hits:
        print("\n".join(fatal_hits[:20]), file=sys.stderr)
        raise SystemExit(f"QEMU K-4 gate FAILED: {len(fatal_hits)} kernel fault/warn line(s)!")

    expect = (
        "QEMU_K4_LIVE_GATE: uts=6.18.32-4k kunit_k2=PASS kunit_k3=PASS kunit_k4=PASS "
        "real_mods=4 mitee_neg=PASS live_probe=PASS fiemap_guest=PASS cycles=20 "
        "oops=0 bug=0 warn=0 cfi=0 kasan=0 result=ALL_PASS"
    )
    if qproc.returncode != 0 or expect not in qproc.stdout:
        print("\n".join(qproc.stdout.splitlines()[-40:]), file=sys.stderr)
        raise SystemExit("QEMU K-4 live gate FAILED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
