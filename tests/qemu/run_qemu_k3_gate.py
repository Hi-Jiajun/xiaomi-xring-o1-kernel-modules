#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel Gate for K-3 Batch.

100% offline (zero device commands). Boots K-1 Linux 6.18.32-4k Image inside
4-core SMP qemu-system-aarch64 (synchronous MTE KASAN + KCFI) and executes:
  1. Exact UTS_RELEASE == "6.18.32-4k";
  2. Native Linux KUnit KTAP regression:
       - xring_o1_kunit_suite.ko (K-2 contracts: pass:5 fail:0 skip:0 total:5)
       - xring_k3_kunit_suite.ko (K-3 batch cores: pass:5 fail:0 skip:0 total:5)
  3. 20-cycle insmod -> rmmod stress on REAL self-built K-3 + companion modules
     (verifying clean platform_driver registration/unregistration with zero DT
     MMIO hardware on QEMU virt):
       securelib, xr_timestamp, xr_vote_mng, xr_pm_comm, xring_sys_pm,
       l3_lp_ctrl, dsu_pmu, xring_amu, xring_mpam
  4. Unmodified production xr_cpuidle.ko against QEMU-only test mock
     xring_k3_walt_mock.ko (CRC 0x1a498f81 matching OS4.0.5.0 sched-walt.ko):
       - 20-cycle insmod(register_gov=0) -> sysfs /sys/devices/system/cpu/xring_idle -> rmmod
       - 1x live insmod(register_gov=1) -> verify xring_idle & self-pin prevents rmmod UAF
  5. Hard ring-buffer check: oops=0 bug=0 warn=0 cfi=0 kasan=0.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

QEMU_K3_INIT_C = r"""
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

static int insmod_params(const char *path, const char *params)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        printf("[QEMU_K3_ERR] open %s errno=%d\n", path, errno);
        return -1;
    }
    long rc = syscall(__NR_finit_module, fd, params ? params : "", 0);
    int saved = errno;
    close(fd);
    if (rc != 0) {
        printf("[QEMU_K3_ERR] finit_module %s params='%s' errno=%d\n",
               path, params ? params : "", saved);
        return -1;
    }
    return 0;
}

static int rmmod_expect(const char *name, int expect_busy)
{
    long rc = syscall(__NR_delete_module, name, O_NONBLOCK);
    int saved = errno;
    if (expect_busy) {
        if (rc != 0 && (saved == EWOULDBLOCK || saved == EBUSY || saved == EAGAIN))
            return 0;
        printf("[QEMU_K3_ERR] delete_module %s expected busy, got rc=%ld errno=%d\n",
               name, rc, saved);
        return -1;
    }
    if (rc != 0) {
        printf("[QEMU_K3_ERR] delete_module %s failed errno=%d\n", name, saved);
        return -1;
    }
    return 0;
}

static int dir_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static ssize_t read_text_file(const char *p, char *buf, size_t cap)
{
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    size_t total = 0;
    while (total + 1 < cap) {
        ssize_t n = read(fd, buf + total, cap - 1 - total);
        if (n < 0) {
            int e = errno;
            close(fd);
            return -e;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    buf[total] = '\0';
    close(fd);
    return (ssize_t)total;
}

static int write_text_file(const char *p, const char *s)
{
    int fd = open(p, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    size_t len = strlen(s);
    ssize_t n = write(fd, s, len);
    int e = errno;
    close(fd);
    if (n != (ssize_t)len)
        return (n < 0) ? -e : -EIO;
    return 0;
}

int main(void)
{
    mkdir_p("/proc", 0755);
    mkdir_p("/sys", 0755);
    mkdir_p("/dev", 0755);
    (void)mount("proc", "/proc", "proc", 0, NULL);
    (void)mount("sysfs", "/sys", "sysfs", 0, NULL);
    (void)mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mkdir_p("/sys/kernel/debug", 0755);
    (void)mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);

    struct utsname u;
    if (uname(&u) != 0 || strcmp(u.release, "6.18.32-4k") != 0) {
        printf("[K3_UTS] FAIL release=%s\n", u.release);
        poweroff_clean();
    }
    printf("[K3_UTS] release=%s result=PASS\n", u.release);

    /* 1. Native KUnit KTAP: K-2 regression + K-3 batch suite */
    if (insmod_params("/kmod/kunit.ko", "enable=1") != 0)
        poweroff_clean();
    if (insmod_params("/kmod/xring_o1_kunit_suite.ko", "") != 0)
        poweroff_clean();
    if (insmod_params("/kmod/xring_k3_kunit_suite.ko", "") != 0)
        poweroff_clean();
    if (rmmod_expect("xring_k3_kunit_suite", 0) != 0)
        poweroff_clean();
    if (rmmod_expect("xring_o1_kunit_suite", 0) != 0)
        poweroff_clean();
    if (rmmod_expect("kunit", 0) != 0)
        poweroff_clean();
    printf("[K3_KUNIT] k2_and_k3_suites=LOADED_EXECUTED_UNLOADED\n");

    /* 2. 20-cycle insmod/rmmod stress on 9 real production K-3 + companion modules */
    static const char * const load_seq[] = {
        "/kmod/securelib.ko",
        "/kmod/xr_timestamp.ko",
        "/kmod/xr_vote_mng.ko",
        "/kmod/xr_pm_comm.ko",
        "/kmod/xring_sys_pm.ko",
        "/kmod/l3_lp_ctrl.ko",
        "/kmod/dsu_pmu.ko",
        "/kmod/xring_amu.ko",
        "/kmod/xring_mpam.ko",
    };
    static const char * const unload_seq[] = {
        "xring_mpam",
        "xring_amu",
        "dsu_pmu",
        "l3_lp_ctrl",
        "xring_sys_pm",
        "xr_pm_comm",
        "xr_vote_mng",
        "xr_timestamp",
        "securelib",
    };
    const int cycles = 20;
    for (int c = 1; c <= cycles; c++) {
        for (size_t i = 0; i < sizeof(load_seq) / sizeof(load_seq[0]); i++) {
            if (insmod_params(load_seq[i], "") != 0)
                poweroff_clean();
        }
        /* Verify driver nodes actually registered in /sys/bus/platform/drivers */
        static const char * const drv_dirs[] = {
            "/sys/bus/platform/drivers/x_sys_pm",
            "/sys/bus/platform/drivers/l3_lp_ctrl",
            "/sys/bus/platform/drivers/arm_dsu_pmu",
            "/sys/bus/platform/drivers/arm_amu",
            "/sys/bus/platform/drivers/mpam",
        };
        for (size_t d = 0; d < sizeof(drv_dirs) / sizeof(drv_dirs[0]); d++) {
            if (!dir_exists(drv_dirs[d])) {
                printf("[QEMU_K3_ERR] cycle %d missing %s\n", c, drv_dirs[d]);
                poweroff_clean();
            }
        }
        for (size_t i = 0; i < sizeof(unload_seq) / sizeof(unload_seq[0]); i++) {
            if (rmmod_expect(unload_seq[i], 0) != 0)
                poweroff_clean();
        }
    }
    printf("[K3_REAL_STRESS] cycles=%d modules=9 platform_drivers=PASS\n", cycles);

    /* 2b. Live debugfs/aws_show exerciser on unmodified production xring_sys_pm.ko */
    int syspm_live_ok = 0;
    if (insmod_params("/kmod/securelib.ko", "") != 0 ||
        insmod_params("/kmod/xr_timestamp.ko", "") != 0 ||
        insmod_params("/kmod/xr_vote_mng.ko", "") != 0 ||
        insmod_params("/kmod/xr_pm_comm.ko", "") != 0 ||
        insmod_params("/kmod/xring_sys_pm.ko", "") != 0 ||
        insmod_params("/kmod/xring_k3_syspm_probe.ko", "") != 0)
        poweroff_clean();
    {
        char fbuf[4096];
        ssize_t n_aws1 = read_text_file("/sys/kernel/debug/x_sys_pm/active_wakeup_sources", fbuf, sizeof(fbuf));
        int has_ws_on = (n_aws1 > 0 && strstr(fbuf, "x_sys_pm_wksrc") != NULL && strstr(fbuf, "\t-") == NULL);
        ssize_t n_wk1 = read_text_file("/sys/kernel/debug/x_sys_pm/wksrc", fbuf, sizeof(fbuf));
        int wk_is_1 = (n_wk1 > 0 && fbuf[0] == '1');
        int bad_wk_rc = write_text_file("/sys/kernel/debug/x_sys_pm/wksrc", "2\n");
        int relax_rc = write_text_file("/sys/kernel/debug/x_sys_pm/wksrc", "0\n");
        ssize_t n_aws0 = read_text_file("/sys/kernel/debug/x_sys_pm/active_wakeup_sources", fbuf, sizeof(fbuf));
        int has_ws_off = (n_aws0 > 0 && strstr(fbuf, "x_sys_pm_wksrc") == NULL);
        ssize_t n_wi = read_text_file("/sys/kernel/debug/x_sys_pm/wakeup_info", fbuf, sizeof(fbuf));
        int wi_ok = (n_wi > 0 && strstr(fbuf, "sys_pm shmem unmapped") != NULL);
        ssize_t n_shm = read_text_file("/sys/kernel/debug/x_sys_pm/shmem", fbuf, sizeof(fbuf));
        int shm_enodev = (n_shm == -ENODEV);
        int bad_th_rc = write_text_file("/sys/kernel/debug/x_sys_pm/threshold_us", "0\n");
        int set_th_rc = write_text_file("/sys/kernel/debug/x_sys_pm/threshold_us", "50000\n");
        ssize_t n_th = read_text_file("/sys/kernel/debug/x_sys_pm/threshold_us", fbuf, sizeof(fbuf));
        int th_ok = (bad_th_rc == -EINVAL && set_th_rc == 0 && n_th > 0 && strncmp(fbuf, "50000", 5) == 0);
        if (rmmod_expect("xring_k3_syspm_probe", 0) != 0)
            poweroff_clean();
        int dbg_gone = !dir_exists("/sys/kernel/debug/x_sys_pm");
        syspm_live_ok = (has_ws_on && wk_is_1 && bad_wk_rc == -EINVAL && relax_rc == 0 &&
                         has_ws_off && wi_ok && shm_enodev && th_ok && dbg_gone);
        printf("[K3_SYSPM_LIVE] aws_on=%d wk1=%d bad_wk=%d aws_off=%d wi=%d shm_enodev=%d th=%d dbg_gone=%d ok=%d\n",
               has_ws_on, wk_is_1, bad_wk_rc, has_ws_off, wi_ok, shm_enodev, th_ok, dbg_gone, syspm_live_ok);
    }
    if (rmmod_expect("xring_sys_pm", 0) != 0 ||
        rmmod_expect("xr_pm_comm", 0) != 0 ||
        rmmod_expect("xr_vote_mng", 0) != 0 ||
        rmmod_expect("xr_timestamp", 0) != 0 ||
        rmmod_expect("securelib", 0) != 0)
        poweroff_clean();

    /* 3. Unmodified xr_cpuidle.ko with QEMU-only walt mock (CRC 0x1a498f81) */
    if (insmod_params("/kmod/xring_k3_walt_mock.ko", "mock_arrival_delta_us=400") != 0)
        poweroff_clean();
    for (int c = 1; c <= cycles; c++) {
        if (insmod_params("/kmod/xr_cpuidle.ko", "register_gov=0") != 0)
            poweroff_clean();
        if (!dir_exists("/sys/devices/system/cpu/xring_idle") ||
            !dir_exists("/sys/bus/platform/drivers/domain-idle-gov")) {
            printf("[QEMU_K3_ERR] cycle %d xr_cpuidle sysfs/driver missing\n", c);
            poweroff_clean();
        }
        if (rmmod_expect("xr_cpuidle", 0) != 0)
            poweroff_clean();
    }
    /* Load once with default register_gov=1 and confirm UAF-prevention pin blocks rmmod */
    if (insmod_params("/kmod/xr_cpuidle.ko", "register_gov=1") != 0)
        poweroff_clean();
    if (!dir_exists("/sys/devices/system/cpu/xring_idle") ||
        !dir_exists("/sys/bus/platform/drivers/domain-idle-gov")) {
        printf("[QEMU_K3_ERR] xr_cpuidle register_gov=1 sysfs missing\n");
        poweroff_clean();
    }
    char gbuf[256] = {0};
    int gfd = open("/sys/devices/system/cpu/cpuidle/available_governors", O_RDONLY);
    int teo_listed = 0;
    if (gfd >= 0) {
        ssize_t n = read(gfd, gbuf, sizeof(gbuf) - 1);
        close(gfd);
        if (n > 0) {
            gbuf[n] = '\0';
            for (char *p = gbuf; *p; p++)
                if (*p == '\n') *p = ' ';
            teo_listed = (strstr(gbuf, "xr_teo") != NULL);
        }
    }
    char cur_gov[64] = {0};
    int gov_switch_ok = 0;
    if (read_text_file("/sys/devices/system/cpu/cpuidle/current_governor", cur_gov, sizeof(cur_gov)) > 0) {
        int is_xr1 = (strncmp(cur_gov, "xr_teo", 6) == 0);
        int sw_teo = (write_text_file("/sys/devices/system/cpu/cpuidle/current_governor", "teo") == 0);
        char cur2[64] = {0};
        int is_teo = (read_text_file("/sys/devices/system/cpu/cpuidle/current_governor", cur2, sizeof(cur2)) > 0 &&
                      strncmp(cur2, "teo", 3) == 0);
        int sw_xr = (write_text_file("/sys/devices/system/cpu/cpuidle/current_governor", "xr_teo") == 0);
        char cur3[64] = {0};
        int is_xr2 = (read_text_file("/sys/devices/system/cpu/cpuidle/current_governor", cur3, sizeof(cur3)) > 0 &&
                      strncmp(cur3, "xr_teo", 6) == 0);
        gov_switch_ok = (is_xr1 && sw_teo && is_teo && sw_xr && is_xr2);
    }
    if (rmmod_expect("xr_cpuidle", 1) != 0)
        poweroff_clean();
    printf("[K3_CPUIDLE] cycles_nogov=%d live_gov=LOADED pin_guard=PASS available_gov='%s' teo_listed=%d gov_switch_ok=%d\n",
           cycles, gbuf, teo_listed, gov_switch_ok);

    /* 4. Check kernel ring buffer for any fault + both KUnit KTAP summaries */
    size_t kcap = 2 * 1024 * 1024;
    char *kbuf = calloc(1, kcap);
    int klog_ok = 0, oops = 0, bugs = 0, warns = 0, cfi = 0, kasan = 0;
    int kunit_k2_ok = 0, kunit_k3_ok = 0;
    if (kbuf) {
        int kn = klogctl(3, kbuf, (int)kcap - 1);
        if (kn > 0) {
            klog_ok = 1;
            kbuf[kn] = '\0';
            if (strstr(kbuf, "Internal error: Oops") || strstr(kbuf, "Unable to handle kernel"))
                oops = 1;
            if (strstr(kbuf, "CFI failure"))
                cfi = 1;
            if (strstr(kbuf, "kernel BUG at") || strstr(kbuf, "BUG: "))
                bugs = 1;
            if (strstr(kbuf, "WARNING: CPU:"))
                warns = 1;
            if (strstr(kbuf, "BUG: KASAN:"))
                kasan = 1;
            const char *not_ok = strstr(kbuf, "not ok ");
            int totals_5_5 = 0;
            int totals_6_6 = 0;
            for (const char *tp = kbuf; (tp = strstr(tp, "pass:5 fail:0 skip:0 total:5")) != NULL; tp += 28)
                totals_5_5++;
            for (const char *tp = kbuf; (tp = strstr(tp, "pass:6 fail:0 skip:0 total:6")) != NULL; tp += 28)
                totals_6_6++;
            if (!not_ok && totals_5_5 >= 1 &&
                strstr(kbuf, "ok 1 xring_o1_core_contracts") != NULL)
                kunit_k2_ok = 1;
            if (!not_ok && totals_6_6 >= 1 &&
                strstr(kbuf, "ok 1 xring_k3_batch_contracts") != NULL)
                kunit_k3_ok = 1;
        }
        free(kbuf);
    }

    if (klog_ok && oops == 0 && bugs == 0 && warns == 0 && cfi == 0 && kasan == 0 &&
        kunit_k2_ok && kunit_k3_ok && syspm_live_ok && teo_listed && gov_switch_ok) {
        printf("QEMU_K3_LIVE_GATE: uts=6.18.32-4k kunit_k2=PASS kunit_k3=PASS real_mods=9 syspm_live=PASS cpuidle_live=PASS cycles=20 oops=0 bug=0 warn=0 cfi=0 kasan=0 result=ALL_PASS\n");
    } else {
        printf("QEMU_K3_LIVE_GATE: klog_ok=%d oops=%d bug=%d warn=%d cfi=%d kasan=%d kunit_k2=%d kunit_k3=%d syspm_live=%d teo_listed=%d gov_switch=%d result=FAIL\n",
               klog_ok, oops, bugs, warns, cfi, kasan, kunit_k2_ok, kunit_k3_ok, syspm_live_ok, teo_listed, gov_switch_ok);
    }
    poweroff_clean();
    return 0;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 4-core SMP QEMU 6.18.32-4k live K-3 gate.")
    ap.add_argument("--image", required=True)
    ap.add_argument("--ko-dir", required=True, help="Production k3_kos directory.")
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
    ko_dir = Path(args.ko_dir).expanduser().resolve()
    tko_dir = Path(args.test_ko_dir).expanduser().resolve()
    log_file = Path(args.log_file).expanduser().resolve()
    log_file.parent.mkdir(parents=True, exist_ok=True)
    bionic_cc = Path(args.bionic_cc).expanduser().resolve()
    if not bionic_cc.is_file():
        raise SystemExit(f"Missing --bionic-cc compiler: {bionic_cc}")

    init_c = work / "qemu_k3_init.c"
    init_bin = work / "qemu_k3_init"
    init_c.write_text(QEMU_K3_INIT_C, encoding="utf-8")
    subprocess.run([
        str(bionic_cc), "-static", "-O2", "-Wall", "-Wextra", "-Werror",
        "-mbranch-protection=standard", "-Wl,-z,force-bti,-z,relro,-z,now,-z,noexecstack",
        str(init_c), "-o", str(init_bin),
    ], check=True)

    rfs = work / "qemu_rfs"
    if rfs.exists():
        shutil.rmtree(rfs)
    (rfs / "kmod").mkdir(parents=True)
    shutil.copy2(init_bin, rfs / "init")
    (rfs / "init").chmod(0o755)

    req_prod = (
        "securelib.ko", "xr_timestamp.ko", "xr_vote_mng.ko", "xr_pm_comm.ko",
        "xring_sys_pm.ko", "l3_lp_ctrl.ko", "dsu_pmu.ko", "xring_amu.ko",
        "xring_mpam.ko", "xr_cpuidle.ko",
    )
    for name in req_prod:
        src = ko_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing required production module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)

    req_test = (
        "xring_o1_kunit_suite.ko",
        "xring_k3_kunit_suite.ko",
        "xring_k3_walt_mock.ko",
        "xring_k3_syspm_probe.ko",
    )
    for name in req_test:
        src = tko_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing required test module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)

    kunit_src = Path(args.kunit_ko).resolve()
    if not kunit_src.is_file():
        raise SystemExit(f"Missing kunit.ko: {kunit_src}")
    shutil.copy2(kunit_src, rfs / "kmod/kunit.ko")

    cpio_path = work / "initramfs_k3.cpio"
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
        qroot = Path(args.qemu_bin_dir).resolve()
        qexe = qroot / "usr/bin/qemu-system-aarch64"
        qenv["LD_LIBRARY_PATH"] = f"{qroot / 'usr/lib'}:/usr/lib"
    else:
        raise SystemExit("qemu-system-aarch64 not on PATH and --qemu-bin-dir not provided.")

    if not qexe.is_file():
        raise SystemExit(f"qemu binary not found: {qexe}")

    qproc = subprocess.run([
        str(qexe),
        "-M", "virt,gic-version=3,mte=on",
        "-cpu", "max,pauth-impdef=on,lpa2=off,sme=off",
        "-smp", "4",
        "-m", "2048",
        "-nic", "none",
        "-nographic",
        "-no-reboot",
        "-kernel", str(Path(args.image).resolve()),
        "-initrd", str(cpio_path),
        "-append", "earlycon=pl011,0x09000000 console=ttyAMA0 loglevel=7 kunit.enable=1 rdinit=/init",
    ], env=qenv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", timeout=120)
    log_file.write_text(qproc.stdout, encoding="utf-8")

    for ln in qproc.stdout.splitlines():
        if any(t in ln for t in (
            "[K3_UTS]", "[K3_KUNIT]", "[K3_REAL_STRESS]", "[K3_SYSPM_LIVE]", "[K3_CPUIDLE]",
            "xring_o1_core_contracts", "xring_k3_batch_contracts",
            "# Totals:", "QEMU_K3_LIVE_GATE", "[QEMU_K3_ERR]",
        )):
            print(ln)

    fatal_markers = (
        "Internal error: Oops", "Unable to handle kernel", "CFI failure",
        "kernel BUG at", "BUG: KASAN:", "Kernel panic -", "WARNING: CPU:",
    )
    fatal_hits = [ln for ln in qproc.stdout.splitlines() if any(m in ln for m in fatal_markers)]
    if fatal_hits:
        print("\n".join(fatal_hits[:20]), file=sys.stderr)
        raise SystemExit(f"QEMU K-3 gate FAILED: {len(fatal_hits)} kernel fault/warn line(s)!")

    expect = (
        "QEMU_K3_LIVE_GATE: uts=6.18.32-4k kunit_k2=PASS kunit_k3=PASS "
        "real_mods=9 syspm_live=PASS cpuidle_live=PASS cycles=20 oops=0 bug=0 warn=0 cfi=0 kasan=0 result=ALL_PASS"
    )
    if qproc.returncode != 0 or expect not in qproc.stdout:
        print("\n".join(qproc.stdout.splitlines()[-40:]), file=sys.stderr)
        raise SystemExit("QEMU K-3 live gate FAILED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
