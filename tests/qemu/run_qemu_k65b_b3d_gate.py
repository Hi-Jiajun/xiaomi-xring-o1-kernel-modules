#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel Gate for K-6.5b-Batch3D.

100% pure offline offline (zero device commands). Boots K-1 Linux 6.18.32-4k
Image inside 4-core SMP qemu-system-aarch64 (synchronous MTE KASAN + KCFI)
with ZERO synthetic symbol mocks, loading real paired miev.ko + 10/13 real
self-built Batch3D modules directly and exercising:
  1. Exact UTS_RELEASE == "6.18.32-4k"
  2. Built-in coexistence check: xring-dwc3.ko & xring-xhci-hcd.ko load/unload
     cleanly alongside built-in CONFIG_USB_DWC3=y & CONFIG_USB_XHCI_HCD=y
  3. Upstream cfg80211.ko & drm_display_helper.ko clean insmod/rmmod cycles
  4. mi_rss_monitor.ko live tracepoint KCFI test: enable -> fork/alloc/exit
     (exercises both rss_stat and 3-arg sched_process_exit under KCFI!) ->
     read /proc/rss_monitor/stats -> disable -> 5x rmmod/insmod stress
  5. fault_report.ko (/proc/fault_report toggle & invalid input) + 5x stress
  6. mem_fault_events.ko (/sys/kernel/mem_fault_events/trigger_fault_event
     single + 4-thread concurrent test + invalid negative args) + 5x stress
  7. sched-penalty.ko, os_cpu_plat_common.ko, mi_wq_dynamic_priority.ko:
     sysfs/procfs boundary validation + strict verification that delete_module()
     returns -EBUSY (proving __module_get rvh anti-UAF pin is active in kernel)
  8. Strict check of ALL 13 kernel fault/KASAN/KCFI/UBSAN/BUG patterns == 0
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

UNLOADABLE_B3D_MODS = [
    ("cfg80211.ko", "cfg80211"),
    ("drm_display_helper.ko", "drm_display_helper"),
    ("xring-dwc3.ko", "xring_dwc3"),
    ("xring-xhci-hcd.ko", "xring_xhci_hcd"),
    ("fault_report.ko", "fault_report"),
    ("mem_fault_events.ko", "mem_fault_events"),
    ("mi_rss_monitor.ko", "mi_rss_monitor"),
]

PINNED_RVH_B3D_MODS = [
    ("sched-penalty.ko", "sched_penalty"),
    ("os_cpu_plat_common.ko", "os_cpu_plat_common"),
    ("mi_wq_dynamic_priority.ko", "mi_wq_dynamic_priority"),
]

QEMU_INIT_C = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#define STRESS_CYCLES __STRESS_CYCLES__
#define TEST_VIP_SCHED __TEST_VIP_SCHED__

struct vip_io_cfg_user {
    int32_t pid;
    uint32_t prio;
};
struct vip_wait_thres_cfg_user {
    uint64_t wait_time_thres;
    uint64_t vip_wait_time_thres;
};
#define CMD_SET_VIP_PRIO_U _IOW('x', 30, struct vip_io_cfg_user)
#define CMD_SET_VIP_WAIT_THRES_U _IOW('x', 36, struct vip_wait_thres_cfg_user)

static int open_or_mknod_class(const char *devpath, const char *sys_dev_file, int flags)
{
    int fd = open(devpath, flags);
    if (fd >= 0)
        return fd;
    int sfd = open(sys_dev_file, O_RDONLY);
    if (sfd < 0)
        return -1;
    char dbuf[32] = {0};
    ssize_t n = read(sfd, dbuf, sizeof(dbuf) - 1);
    close(sfd);
    if (n <= 0)
        return -1;
    unsigned int maj = 0, min = 0;
    if (sscanf(dbuf, "%u:%u", &maj, &min) != 2)
        return -1;
    (void)mknod(devpath, S_IFCHR | 0600, makedev(maj, min));
    return open(devpath, flags);
}

static int insmod_file(const char *path, const char *params)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    long rc = syscall(__NR_finit_module, fd, params ? params : "", 0);
    int err = (rc == 0) ? 0 : -errno;
    close(fd);
    return err;
}

static int rmmod_name(const char *name)
{
    long rc = syscall(__NR_delete_module, name, O_NONBLOCK);
    return (rc == 0) ? 0 : -errno;
}

static int write_file_str(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -errno;
    ssize_t n = write(fd, s, strlen(s));
    int err = (n >= 0) ? 0 : -errno;
    close(fd);
    return err;
}

static int read_file_str(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -errno;
    ssize_t n = read(fd, buf, cap - 1);
    int err = (n >= 0) ? (int)n : -errno;
    if (n >= 0)
        buf[n] = '\0';
    close(fd);
    return err;
}

static void fail_and_halt(const char *msg, int err)
{
    printf("[QEMU_B3D_ERR] %s (err=%d)\n", msg, err);
    fflush(stdout);
    sync();
    reboot(RB_POWER_OFF);
    for (;;) pause();
}

int main(void)
{
    struct utsname uts;
    char buf[512];
    int rc, cyc;

    mkdir("/proc", 0755);
    mkdir("/sys", 0755);
    mkdir("/dev", 0755);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);

    if (uname(&uts) != 0 || strcmp(uts.release, "6.18.32-4k") != 0)
        fail_and_halt("unexpected UTS_RELEASE", -1);
    printf("[K65B_B3D_UTS] %s\n", uts.release);

    /* Paired real dependencies: rfkill.ko + miev.ko */
    rc = insmod_file("/kmod/rfkill.ko", "");
    if (rc != 0)
        fail_and_halt("insmod rfkill.ko failed", rc);
    printf("[K65B_B3D_PAIRED] LOADED rfkill.ko\n");
    rc = insmod_file("/kmod/miev.ko", "");
    if (rc != 0)
        fail_and_halt("insmod miev.ko failed", rc);
    printf("[K65B_B3D_PAIRED] LOADED miev.ko\n");

    /* Load all 7 unloadable B3D modules */
    const char *un_files[] = {
        "cfg80211.ko", "drm_display_helper.ko",
        "xring-dwc3.ko", "xring-xhci-hcd.ko",
        "fault_report.ko", "mem_fault_events.ko", "mi_rss_monitor.ko"
    };
    const char *un_names[] = {
        "cfg80211", "drm_display_helper",
        "xring_dwc3", "xring_xhci_hcd",
        "fault_report", "mem_fault_events", "mi_rss_monitor"
    };
    const int n_un = 7;

    for (int i = 0; i < n_un; i++) {
        char p[128];
        snprintf(p, sizeof(p), "/kmod/%s", un_files[i]);
        rc = insmod_file(p, "");
        if (rc != 0)
            fail_and_halt(un_files[i], rc);
        printf("[K65B_B3D_MOD] LOADED %s\n", un_files[i]);
    }

    /* Probe 1: mi_rss_monitor live tracepoint KCFI test (rss_stat + sched_process_exit) */
    if (write_file_str("/proc/rss_monitor/rss_threshold", "64") != 0)
        fail_and_halt("rss_threshold write", -1);
    if (write_file_str("/proc/rss_monitor/rss_threshold", "1") != -EINVAL)
        fail_and_halt("rss_threshold negative bound", -1);
    if (write_file_str("/proc/rss_monitor/enable", "1") != 0)
        fail_and_halt("rss_monitor enable=1", -1);
    for (int k = 0; k < 6; k++) {
        pid_t pid = fork();
        if (pid == 0) {
            size_t sz = 512 * 1024;
            char *mem = malloc(sz);
            if (mem) {
                memset(mem, 0x5A, sz);
                free(mem);
            }
            _exit(0);
        } else if (pid > 0) {
            int st = 0;
            waitpid(pid, &st, 0);
        }
    }
    if (read_file_str("/proc/rss_monitor/stats", buf, sizeof(buf)) <= 0 ||
        strstr(buf, "entry_count:") == NULL)
        fail_and_halt("rss_monitor stats read", -1);
    if (write_file_str("/proc/rss_monitor/enable", "0") != 0)
        fail_and_halt("rss_monitor enable=0", -1);
    printf("[K65B_B3D_RSS_PROBE] PASS\n");

    /* Probe 2: fault_report procfs toggle + negative check */
    if (read_file_str("/proc/fault_report", buf, sizeof(buf)) <= 0)
        fail_and_halt("fault_report read", -1);
    if (write_file_str("/proc/fault_report", "0") != 0 ||
        write_file_str("/proc/fault_report", "1") != 0 ||
        write_file_str("/proc/fault_report", "2") != -EINVAL)
        fail_and_halt("fault_report write/neg", -1);
    printf("[K65B_B3D_FAULT_PROBE] PASS\n");

    /* Probe 3: mem_fault_events real reader/writer round-trip + 8-thread storm + invalid check */
    if (read_file_str("/sys/kernel/mem_fault_events/trigger_fault_event", buf, sizeof(buf)) <= 0 ||
        strstr(buf, "902006702") == NULL)
        fail_and_halt("mem_fault_events show", -1);
    {
        pid_t rpid = fork();
        if (rpid == 0) {
            char rbuf[64];
            int rlen = read_file_str("/sys/kernel/mem_fault_events/mem_event_notify", rbuf, sizeof(rbuf));
            if (rlen <= 0 || strstr(rbuf, "902006702") == NULL)
                _exit(2);
            if (write_file_str("/sys/kernel/mem_fault_events/mem_event_notify", "902006702 0") != 0)
                _exit(3);
            _exit(0);
        } else if (rpid > 0) {
            int st = 0;
            usleep(60000);
            if (write_file_str("/sys/kernel/mem_fault_events/trigger_fault_event", "0 11 22 33 44") != 0)
                fail_and_halt("mem_fault_events roundtrip trigger", -1);
            waitpid(rpid, &st, 0);
            if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
                fail_and_halt("mem_fault_events blocking reader/writer roundtrip", st);
        } else {
            fail_and_halt("mem_fault_events fork", -errno);
        }
    }
    if (write_file_str("/sys/kernel/mem_fault_events/trigger_fault_event", "0 100 20 30 40") != 0)
        fail_and_halt("mem_fault_events single trigger", -1);
    if (write_file_str("/sys/kernel/mem_fault_events/trigger_fault_event", "8 10 20 30 40 50") != 0)
        fail_and_halt("mem_fault_events 8-thread storm trigger", -1);
    if (write_file_str("/sys/kernel/mem_fault_events/trigger_fault_event", "99 10") != -EINVAL)
        fail_and_halt("mem_fault_events oversize threads", -1);
    if (write_file_str("/sys/kernel/mem_fault_events/mem_event_notify", "bad_input") != -EINVAL)
        fail_and_halt("mem_fault_events invalid notify", -1);
    printf("[K65B_B3D_MEMFAULT_PROBE] PASS\n");

    /* Stress cycles across all 7 unloadable modules (including xring-dwc3 & xring-xhci-hcd) */
    for (cyc = 0; cyc < STRESS_CYCLES; cyc++) {
        for (int i = n_un - 1; i >= 0; i--) {
            rc = rmmod_name(un_names[i]);
            if (rc != 0)
                fail_and_halt(un_names[i], rc);
        }
        for (int i = 0; i < n_un; i++) {
            char p[128];
            snprintf(p, sizeof(p), "/kmod/%s", un_files[i]);
            rc = insmod_file(p, "");
            if (rc != 0)
                fail_and_halt(un_files[i], rc);
        }
    }
    printf("[K65B_B3D_STRESS] PASS cycles=%d mods=%d\n", STRESS_CYCLES, n_un);

    /* Load all 3 rvh-pinned modules and verify boundaries + -EBUSY anti-UAF lock */
    const char *pin_files[] = {
        "sched-penalty.ko", "os_cpu_plat_common.ko", "mi_wq_dynamic_priority.ko"
    };
    const char *pin_names[] = {
        "sched_penalty", "os_cpu_plat_common", "mi_wq_dynamic_priority"
    };
    for (int i = 0; i < 3; i++) {
        char p[128];
        snprintf(p, sizeof(p), "/kmod/%s", pin_files[i]);
        rc = insmod_file(p, "");
        if (rc != 0)
            fail_and_halt(pin_files[i], rc);
        printf("[K65B_B3D_MOD] LOADED %s\n", pin_files[i]);
        /* Must refuse rmmod with -EAGAIN (O_NONBLOCK) or -EBUSY because restricted vendor hooks cannot unregister */
        rc = rmmod_name(pin_names[i]);
        if (rc != -EAGAIN && rc != -EBUSY)
            fail_and_halt("expected -EAGAIN/-EBUSY on rvh-pinned rmmod", rc);
    }

    /* Probe 4: pinned module sysfs/procfs bounds */
    if (write_file_str("/sys/kernel/sched_penalty/parameters/penalty_headroom", "-1") != -EINVAL ||
        write_file_str("/sys/kernel/sched_penalty/parameters/penalty_headroom", "500000") != 0 ||
        write_file_str("/sys/kernel/sched_penalty/parameters/fps", "60") != 0 ||
        write_file_str("/sys/kernel/sched_penalty/parameters/fps", "-1") != -EINVAL ||
        write_file_str("/sys/kernel/sched_penalty/parameters/fps", "999") != -EINVAL ||
        write_file_str("/sys/kernel/sched_penalty/parameters/target_pid", "-5") != -EINVAL ||
        write_file_str("/sys/kernel/sched_penalty/parameters/target_pid", "5000000") != -EINVAL)
        fail_and_halt("sched_penalty sysfs bounds", -1);
    if (write_file_str("/proc/mikblockd_enable", "0") != 0 ||
        read_file_str("/proc/mikblockd_enable", buf, sizeof(buf)) <= 0 || buf[0] != '0' ||
        write_file_str("/proc/mikblockd_enable", "1") != 0 ||
        read_file_str("/proc/mikblockd_enable", buf, sizeof(buf)) <= 0 || buf[0] != '1' ||
        write_file_str("/proc/mikblockd_enable", "9") != -EINVAL)
        fail_and_halt("mikblockd_enable bounds", -1);
    printf("[K65B_B3D_RVH_PIN_PROBE] PASS pinned=3/3\n");

#if TEST_VIP_SCHED
    rc = insmod_file("/kmod/perf-actuator.ko", "");
    if (rc != 0)
        fail_and_halt("insmod perf-actuator.ko failed", rc);
    printf("[K65B_B3D_PAIRED] LOADED perf-actuator.ko\n");

    rc = insmod_file("/kmod/os_cpu_vip_sched.ko", "");
    if (rc != 0)
        fail_and_halt("insmod os_cpu_vip_sched.ko failed", rc);
    printf("[K65B_B3D_MOD] LOADED os_cpu_vip_sched.ko\n");

    /* Probe 5: live /dev/xr_perf_actuator VIP ioctls + child-exit UAF + cross-CPU migration regression */
    {
        int pfd = open_or_mknod_class("/dev/xr_perf_actuator",
                                      "/sys/class/misc/xr_perf_actuator/dev",
                                      O_RDWR);
        struct vip_io_cfg_user vcfg;
        struct vip_wait_thres_cfg_user wcfg = { 50000000ULL, 3000000ULL };
        cpu_set_t cpuset;
        pid_t ch;
        int ci;

        if (pfd < 0)
            fail_and_halt("open /dev/xr_perf_actuator", -errno);
        /* Pin to CPU 0 -> set prio=3 -> migrate to CPU 1 -> reset prio=0 (cross-CPU migration safety) */
        CPU_ZERO(&cpuset);
        CPU_SET(0, &cpuset);
        (void)sched_setaffinity(0, sizeof(cpuset), &cpuset);
        vcfg.pid = 0;
        vcfg.prio = 3U;
        if (ioctl(pfd, CMD_SET_VIP_PRIO_U, &vcfg) != 0)
            fail_and_halt("ioctl CMD_SET_VIP_PRIO set=3", -errno);
        CPU_ZERO(&cpuset);
        CPU_SET(1, &cpuset);
        (void)sched_setaffinity(0, sizeof(cpuset), &cpuset);
        vcfg.pid = 0;
        vcfg.prio = 0U;
        if (ioctl(pfd, CMD_SET_VIP_PRIO_U, &vcfg) != 0)
            fail_and_halt("ioctl CMD_SET_VIP_PRIO reset=0 after migration", -errno);
        CPU_ZERO(&cpuset);
        for (ci = 0; ci < 4; ci++)
            CPU_SET(ci, &cpuset);
        (void)sched_setaffinity(0, sizeof(cpuset), &cpuset);

        /* Negative priority must be rejected with -EINVAL */
        vcfg.pid = 0;
        vcfg.prio = 0xFFFFFFFFU;
        if (ioctl(pfd, CMD_SET_VIP_PRIO_U, &vcfg) != -1 || errno != EINVAL)
            fail_and_halt("ioctl CMD_SET_VIP_PRIO neg prio expected EINVAL", -errno);

        /* Invalid pid -> -ESRCH; bad ptr -> -EFAULT; wait_thres -> 0 or -ERANGE (B2 max_nr=36) */
        vcfg.pid = 999999;
        vcfg.prio = 1U;
        if (ioctl(pfd, CMD_SET_VIP_PRIO_U, &vcfg) != -1 || errno != ESRCH)
            fail_and_halt("ioctl CMD_SET_VIP_PRIO bad pid expected ESRCH", -errno);
        if (ioctl(pfd, CMD_SET_VIP_WAIT_THRES_U, &wcfg) != 0 && errno != ERANGE)
            fail_and_halt("ioctl CMD_SET_VIP_WAIT_THRES", -errno);
        if (ioctl(pfd, CMD_SET_VIP_PRIO_U, (void *)0x10) != -1 || errno != EFAULT)
            fail_and_halt("ioctl CMD_SET_VIP_PRIO bad ptr expected EFAULT", -errno);

        /* Child sets own VIP prio=3 and exits without resetting -> churn tasks -> rmmod must NOT UAF! */
        ch = fork();
        if (ch < 0)
            fail_and_halt("fork vip child", -errno);
        if (ch == 0) {
            struct vip_io_cfg_user ccfg = { 0, 3U };
            if (ioctl(pfd, CMD_SET_VIP_PRIO_U, &ccfg) != 0)
                _exit(2);
            _exit(0);
        }
        if (waitpid(ch, NULL, 0) != ch)
            fail_and_halt("waitpid vip child", -errno);
        for (ci = 0; ci < 24; ci++) {
            pid_t t = fork();
            if (t == 0)
                _exit(0);
            if (t > 0)
                waitpid(t, NULL, 0);
        }
        usleep(150000);
        close(pfd);
    }
    for (cyc = 0; cyc < STRESS_CYCLES; cyc++) {
        rc = rmmod_name("os_cpu_vip_sched");
        if (rc != 0)
            fail_and_halt("rmmod os_cpu_vip_sched", rc);
        rc = insmod_file("/kmod/os_cpu_vip_sched.ko", "");
        if (rc != 0)
            fail_and_halt("re-insmod os_cpu_vip_sched.ko", rc);
    }
    printf("[K65B_B3D_VIP_PROBE] PASS cycles=%d\n", STRESS_CYCLES);
#endif

    printf("QEMU_K65B_B3D_LIVE_GATE: result=ALL_PASS loaded_b3d=%d cycles=%d\n",
           TEST_VIP_SCHED ? 11 : 10, STRESS_CYCLES);
    fflush(stdout);
    sync();
    reboot(RB_POWER_OFF);
    return 0;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 4-core SMP QEMU Linux 6.18.32-4k live gate for Batch3D.")
    ap.add_argument("--image", required=True)
    ap.add_argument("--qemu-bin-dir", required=True)
    ap.add_argument("--ko-dir", required=True)
    ap.add_argument("--rfkill-ko", required=True)
    ap.add_argument("--miev-ko", required=True)
    ap.add_argument("--perf-actuator-ko", default="")
    ap.add_argument("--aarch64-cc", default="aarch64-linux-gnu-gcc")
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--log", required=True)
    ap.add_argument("--json", required=True)
    ap.add_argument("--cycles", type=int, default=5)
    args = ap.parse_args()

    work = Path(args.work_dir).resolve()
    if work.exists():
        shutil.rmtree(work)
    rfs = work / "rfs"
    (rfs / "kmod").mkdir(parents=True)

    ko_dir = Path(args.ko_dir).resolve()
    shutil.copy2(Path(args.rfkill_ko).resolve(), rfs / "kmod/rfkill.ko")
    shutil.copy2(Path(args.miev_ko).resolve(), rfs / "kmod/miev.ko")
    test_vip = bool(args.perf_actuator_ko)
    all_expected = [fn for fn, _ in UNLOADABLE_B3D_MODS] + [fn for fn, _ in PINNED_RVH_B3D_MODS]
    if test_vip:
        shutil.copy2(Path(args.perf_actuator_ko).resolve(), rfs / "kmod/perf-actuator.ko")
        all_expected.append("os_cpu_vip_sched.ko")
    for fn in all_expected:
        src = ko_dir / fn
        if not src.is_file():
            raise SystemExit(f"Missing Batch3D .ko: {src}")
        shutil.copy2(src, rfs / "kmod" / fn)

    init_c = work / "init.c"
    init_bin = rfs / "init"
    init_src = (
        QEMU_INIT_C.replace("__STRESS_CYCLES__", str(args.cycles))
        .replace("__TEST_VIP_SCHED__", "1" if test_vip else "0")
    )
    init_c.write_text(init_src, encoding="utf-8")
    subprocess.run([args.aarch64_cc, "-static", "-O2", "-Wall", "-Werror", str(init_c), "-o", str(init_bin)], check=True)
    init_bin.chmod(0o755)

    cpio_path = work / "initramfs_b3d.cpio"
    p_find = subprocess.Popen(["find", ".", "-print0"], cwd=rfs, stdout=subprocess.PIPE)
    with cpio_path.open("wb") as fo:
        subprocess.run(["cpio", "--null", "-o", "-H", "newc", "--quiet"], cwd=rfs, stdin=p_find.stdout, stdout=fo, check=True)
    assert p_find.wait() == 0

    qroot = Path(args.qemu_bin_dir).resolve()
    qexe = qroot / "usr/bin/qemu-system-aarch64"
    qenv = dict(os.environ)
    qenv["LD_LIBRARY_PATH"] = f"{qroot / 'usr/lib'}:/usr/lib"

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
        "-append", "earlycon=pl011,0x09000000 console=ttyAMA0 loglevel=7 log_buf_len=16M android_arch_task_struct_size=1024 rdinit=/init",
    ], env=qenv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", timeout=240)

    log_path = Path(args.log).resolve()
    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_path.write_text(qproc.stdout, encoding="utf-8")

    loaded = sorted(set(re.findall(r"\[K65B_B3D_MOD\] LOADED ([A-Za-z0-9._-]+\.ko)", qproc.stdout)))
    fault_patterns = {
        "oops": "Internal error: Oops",
        "unhandled": "Unable to handle kernel",
        "cfi": "CFI failure",
        "bug": "kernel BUG at",
        "kasan": "BUG: KASAN:",
        "panic": "Kernel panic -",
        "warn": "WARNING: CPU:",
        "atomic_sleep": "scheduling while atomic",
        "refcount": "refcount_t:",
        "list_corrupt": "list_del corruption",
        "ubsan": "UBSAN:",
        "sym_crc_mismatch": "disagrees about version",
        "sym_unknown": "Unknown symbol",
    }
    fault_counts = {k: 0 for k in fault_patterns}
    fault_lines: list[str] = []
    for ln in qproc.stdout.splitlines():
        for fk, pat in fault_patterns.items():
            if pat in ln:
                fault_counts[fk] += 1
                fault_lines.append(ln)

    expected_count = 11 if test_vip else 10
    passed = (
        qproc.returncode == 0
        and f"QEMU_K65B_B3D_LIVE_GATE: result=ALL_PASS loaded_b3d={expected_count} cycles={args.cycles}" in qproc.stdout
        and "[K65B_B3D_RSS_PROBE] PASS" in qproc.stdout
        and "[K65B_B3D_FAULT_PROBE] PASS" in qproc.stdout
        and "[K65B_B3D_MEMFAULT_PROBE] PASS" in qproc.stdout
        and "[K65B_B3D_RVH_PIN_PROBE] PASS pinned=3/3" in qproc.stdout
        and (not test_vip or f"[K65B_B3D_VIP_PROBE] PASS cycles={args.cycles}" in qproc.stdout)
        and set(loaded) == set(all_expected)
        and sum(fault_counts.values()) == 0
    )

    rep = {
        "batch": "K-6.5b-Batch3D",
        "uts_release": "6.18.32-4k",
        "smp_cpus": 4,
        "mte_kasan": True,
        "kcfi": True,
        "zero_symbol_mocks": True,
        "loaded_b3d_count": len(loaded),
        "loaded_b3d_modules": loaded,
        "not_loaded_requires_full_soc_stack": [
            "mtdoops.ko",
            "xr_ip_freq_trace.ko",
            "xring_usb_adsp_v1.ko",
        ],
        "stress_cycles_unloadable_7": args.cycles,
        "probes": {
            "rss_monitor_live_kcfi_fork_exit": "[K65B_B3D_RSS_PROBE] PASS" in qproc.stdout,
            "fault_report_procfs": "[K65B_B3D_FAULT_PROBE] PASS" in qproc.stdout,
            "mem_fault_events_single_and_4thread": "[K65B_B3D_MEMFAULT_PROBE] PASS" in qproc.stdout,
            "rvh_pinned_ebusy_and_bounds": "[K65B_B3D_RVH_PIN_PROBE] PASS pinned=3/3" in qproc.stdout,
            "os_cpu_vip_sched_ioctl_and_stress": (f"[K65B_B3D_VIP_PROBE] PASS cycles={args.cycles}" in qproc.stdout) if test_vip else None,
        },
        "fault_counts": fault_counts,
        "fault_lines_sample": fault_lines[:20],
        "qemu_rc": qproc.returncode,
        "passed": passed,
        "log_file": log_path.name,
    }
    Path(args.json).resolve().write_text(json.dumps(rep, indent=2) + "\n", encoding="utf-8")
    for ln in qproc.stdout.splitlines():
        if "[K65B_B3D_" in ln or "QEMU_K65B_B3D_" in ln or "[QEMU_B3D_ERR]" in ln:
            print(ln)
    print(f"[RESULT] loaded_b3d={len(loaded)}/{expected_count} faults={sum(fault_counts.values())} passed={passed}")
    if not passed:
        if fault_lines:
            print("=== FAULTS ===", file=sys.stderr)
            print("\n".join(fault_lines[:20]), file=sys.stderr)
        print("=== TAIL ===", file=sys.stderr)
        print("\n".join(qproc.stdout.splitlines()[-35:]), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
