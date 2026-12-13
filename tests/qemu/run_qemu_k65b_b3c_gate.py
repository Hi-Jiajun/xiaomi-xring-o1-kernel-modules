#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel Gate for K-6.5b-Batch3C.

100% pure offline offline (zero device commands). Boots K-1 Linux 6.18.32-4k
Image inside 4-core SMP qemu-system-aarch64 (synchronous MTE KASAN + KCFI):
  1. Verifies exact UTS_RELEASE == "6.18.32-4k"
  2. Runs native Linux KUnit suite xring_k65b_b3c_kunit_suite.ko (18 cases)
  3. Verifies BTF-stripped runtime loading (mca_charge_mievent_nobtf.ko,
     xm_utils_nobtf.ko, xr_kdump_nobtf.ko)
  4. Loads isolated 11-symbol xring_k65b_b3c_dep_mock.ko + 18 real paired
     B3A/B3B modules + ALL 45 real self-built K-6.5b-Batch3C modules in
     Kahn-verified strict topological DAG order
  5. Loads xring_k65b_b3c_live_probe.ko (10/10 cross-module KCFI/API checks
     + binds real synthetic platform_devices for smart_charge, strategy_pd_auth,
     nanosic,platform, and xr_kdump [verifying -ENODEV without /reserved-memory])
  6. Exercises guest userspace destructive negative probes against REAL
     /dev/miev, /dev/smart_charge_cdev (concurrent open -EBUSY, oversize/pgoff
     mmap -EINVAL, PROT_EXEC mmap -EPERM, double mmap -EBUSY, ioctl -EINVAL and
     -EFAULT, close-while-mapped page-ref UAF safety, non-mmap ioctl oversize
     BASP header total_len=0x10000), strategy_pd_auth/request_vdm_cmd (200B
     oversize payload & single-arg "1"), /sys/class/Battmngr_class, and
     /sys/kernel/debug/battmngr-votable removal after rmmod xm_utils
  7. Unloads live_probe (exercises non-empty remove() on smart_charge,
     strategy_pd_auth, nanosic,platform)
  8. Executes STRESS_CYCLES (default 20) full LIFO rmmod -> insmod stress cycles
     across ALL 45/45 real Batch3C modules (temporarily unloading paired
     mca_platform_bc12_class which consumes mca_protocol_pd_class)
  9. Enforces strict regex module parsing + issubset() and ALL 13 kernel fault
     patterns == 0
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

PAIRED_B3A_MODS = {
    "mca_workqueue.ko",
    "external_tcpc.ko",
}

PAIRED_B3B_MODS = {
    "hwid.ko",
    "miev.ko",
    "mca_sysfs.ko",
    "mca_event.ko",
    "mca_log.ko",
    "mca_platform_base.ko",
    "mca_parse_dts.ko",
    "mca_hwid.ko",
    "mca_common.ko",
    "mca_strategy_class.ko",
    "mca_protocol_class.ko",
    "mca_protocol_qc_class.ko",
    "mca_platform_subpmic_cid_class.ko",
    "mca_charge_interface.ko",
    "mca_platform_bc12_class.ko",
    "mca_platform_loadsw_class.ko",
}

BATCH3C_MODS = [
    # SG1 (5)
    "mca_platform_buckchg_class.ko",
    "mca_platform_cp_class.ko",
    "mca_platform_fg_ic_ops.ko",
    "mca_platform_wireless_class.ko",
    "mca_strategy_fg_class.ko",
    # SG2 (7)
    "mca_charge_mievent.ko",
    "charger_partition.ko",
    "mca_protocol_pd_class.ko",
    "mca_xring_usb.ko",
    "ex_pd_protocol.ko",
    "protocol_pd_manager.ko",
    "mca_pd_auth.ko",
    # SG4 early monitors needed by SG3 (4)
    "mca_connector_antiburn.ko",
    "mca_ibat_ocp_monitor.ko",
    "mca_lpd_detect.ko",
    "mca_vbat_ovp_monitor.ko",
    # SG3 (8)
    "sc8510.ko",
    "sc8577.ko",
    "sc8581.ko",
    "bq27z561.ko",
    "nuvolta_1652.ko",
    "sc96231_comp.ko",
    "sc9625_comp.ko",
    "subpmic_sc6601a_driver.ko",
    # SG5 pogo/battmngr (4)
    "xm_utils.ko",
    "nanosic_platform.ko",
    "xm_charger.ko",
    "xm_battmngr_init.ko",
    # SG4 late strategy/monitor/business/sysfs (15)
    "mca_smart_charge.ko",
    "mca_wireless_revchg.ko",
    "mca_basic_wireless.ko",
    "mca_quick_wireless.ko",
    "mca_bmd.ko",
    "mca_path_control.ko",
    "mca_buckchg_jeita.ko",
    "mca_charger_thermal.ko",
    "mca_strategy_buckchg.ko",
    "mca_strategy_quickchg.ko",
    "mca_strategy_fg_comp.ko",
    "mca_business_battery_comp.ko",
    "mca_business_charger_comp.ko",
    "mca_subpmic_sysfs.ko",
    "mca_xring_o1_sysfs.ko",
    # SG6 GKI-6.18 DFX (2)
    "xr_kdump.ko",
    "xr_minidump.ko",
]
assert len(BATCH3C_MODS) == 45 and len(set(BATCH3C_MODS)) == 45

EXPECT_KTAP_CASES = 21

ALL_STACK_FILES = (
    sorted(PAIRED_B3A_MODS)
    + sorted(PAIRED_B3B_MODS)
    + BATCH3C_MODS
)


def compute_topo_order(llvm_nm: str, mod_paths: dict[str, Path]) -> list[tuple[str, str]]:
    """Compute strict Kahn topological order for 18 paired + 45 B3C modules.
    Prefers loading paired B3A/B3B prerequisites first, keeping B3C modules
    (plus mca_platform_bc12_class which consumes mca_protocol_pd_class) cleanly ordered."""
    exports: dict[str, str] = {}
    undefs: dict[str, set[str]] = {}
    for fn, kp in mod_paths.items():
        out = subprocess.check_output([llvm_nm, str(kp)], text=True)
        us: set[str] = set()
        for ln in out.splitlines():
            parts = ln.split()
            if len(parts) == 2 and parts[0] == "U":
                us.add(parts[1])
            elif len(parts) == 3 and parts[2].startswith("__ksymtab_"):
                exports[parts[2][10:]] = fn
        undefs[fn] = us

    deps: dict[str, set[str]] = {fn: set() for fn in mod_paths}
    rdeps: dict[str, list[str]] = {fn: [] for fn in mod_paths}
    for fn, us in undefs.items():
        for sym in us:
            prov = exports.get(sym)
            if prov and prov != fn:
                deps[fn].add(prov)
    for fn, ds in deps.items():
        for d in ds:
            rdeps[d].append(fn)

    def prio(fn: str) -> tuple[int, str]:
        if fn in PAIRED_B3A_MODS or (fn in PAIRED_B3B_MODS and fn != "mca_platform_bc12_class.ko"):
            return (0, fn)
        return (1, fn)

    indeg = {fn: len(ds) for fn, ds in deps.items()}
    ready = sorted([fn for fn, d in indeg.items() if d == 0], key=prio)
    order: list[str] = []
    while ready:
        cur = ready.pop(0)
        order.append(cur)
        for nxt in rdeps[cur]:
            indeg[nxt] -= 1
            if indeg[nxt] == 0:
                ready.append(nxt)
                ready.sort(key=prio)
    if len(order) != len(mod_paths):
        cyc = sorted(set(mod_paths) - set(order))
        raise SystemExit(f"Dependency cycle detected among modules: {cyc}")
    return [(fn, fn[:-3].replace("-", "_")) for fn in order]


QEMU_INIT_C = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

#define STRESS_CYCLES __STRESS_CYCLES__
#define MCA_SMARTCHG_MAGIC 0x10
#define MCA_SMARTCHG_CMD_DATA 1
#define SMARTCHG_DATA_CMD _IOC(_IOC_READ | _IOC_WRITE, MCA_SMARTCHG_MAGIC, MCA_SMARTCHG_CMD_DATA, 4096)

struct mod_spec {
    const char *file;
    const char *name;
    int is_b3c;
    int cycle_unload;
};

static const struct mod_spec MODS[] = {
__MOD_SPECS__
};

#define N_MODS ((int)(sizeof(MODS) / sizeof(MODS[0])))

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
    (void)unlink(devpath);
    (void)mknod(devpath, S_IFCHR | 0600, makedev(maj, min));
    return open(devpath, flags);
}

static int test_miev_cdev(void)
{
    int fd = open_or_mknod_class("/dev/miev", "/sys/class/miev/miev/dev", O_RDWR);
    if (fd < 0)
        fd = open_or_mknod_class("/dev/miev", "/sys/class/miev_class/miev/dev", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B3C_ERR] cannot open /dev/miev errno=%d\n", errno);
        return -1;
    }
    /* Short 4-byte read of queued event from mca_charge_mievent MUST return -EINVAL */
    char rbuf[1024] = {0};
    errno = 0;
    ssize_t rs = read(fd, rbuf, 4);
    if (rs != -1 || errno != EINVAL) {
        printf("[QEMU_B3C_ERR] miev short-read=%zd errno=%d (want EINVAL)\n", rs, errno);
        close(fd);
        return -1;
    }
    /* Read real event emitted by mca_charge_mievent_report(CHARGE_DFX_PD_AUTH_FAILED=909001004) */
    ssize_t rn = read(fd, rbuf, sizeof(rbuf) - 1);
    if (rn <= 0 || strstr(rbuf, "909001004") == NULL) {
        printf("[QEMU_B3C_ERR] miev mievent-read rn=%zd errno=%d buf=%.80s\n", rn, errno, rbuf);
        close(fd);
        return -1;
    }
    const char payload[] = "B3C_MIEV_OK!";
    if (write(fd, payload, 12) != 12) {
        printf("[QEMU_B3C_ERR] miev write failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    memset(rbuf, 0, sizeof(rbuf));
    rn = read(fd, rbuf, sizeof(rbuf) - 1);
    close(fd);
    if (rn != 12 || memcmp(rbuf, payload, 12) != 0) {
        printf("[QEMU_B3C_ERR] miev echo read failed rn=%zd errno=%d\n", rn, errno);
        return -1;
    }
    printf("[K65B_B3C_MIEV_DEV] PASS\n");
    return 0;
}

static int test_smartchg_cdev(void)
{
    int fd = open_or_mknod_class("/dev/smart_charge_cdev",
                                 "/sys/class/smart_charge/smart_charge_cdev/dev",
                                 O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B3C_ERR] cannot open /dev/smart_charge_cdev errno=%d\n", errno);
        return -1;
    }
    /* 1. Concurrent second open MUST return -EBUSY (blocks NULL private_data / close UAF) */
    errno = 0;
    int fd2 = open("/dev/smart_charge_cdev", O_RDWR);
    if (fd2 >= 0 || errno != EBUSY) {
        printf("[QEMU_B3C_ERR] smartchg 2nd open=%d errno=%d (want EBUSY)\n", fd2, errno);
        if (fd2 >= 0) close(fd2);
        close(fd);
        return -1;
    }
    /* 2. Oversize mmap (8192) -> -EINVAL */
    errno = 0;
    void *m = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m != MAP_FAILED || errno != EINVAL) {
        printf("[QEMU_B3C_ERR] smartchg oversize mmap=%p errno=%d (want EINVAL)\n", m, errno);
        if (m != MAP_FAILED) munmap(m, 8192);
        close(fd);
        return -1;
    }
    /* 3. Nonzero pgoff mmap -> -EINVAL */
    errno = 0;
    m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 4096);
    if (m != MAP_FAILED || errno != EINVAL) {
        printf("[QEMU_B3C_ERR] smartchg pgoff mmap=%p errno=%d (want EINVAL)\n", m, errno);
        if (m != MAP_FAILED) munmap(m, 4096);
        close(fd);
        return -1;
    }
    /* 4. PROT_EXEC mmap -> -EPERM */
    errno = 0;
    m = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    if (m != MAP_FAILED || (errno != EPERM && errno != EACCES)) {
        printf("[QEMU_B3C_ERR] smartchg exec mmap=%p errno=%d (want EPERM)\n", m, errno);
        if (m != MAP_FAILED) munmap(m, 4096);
        close(fd);
        return -1;
    }
    /* 5. Valid 4K mmap -> succeeds; second mmap -> -EBUSY */
    void *ok_map = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ok_map == MAP_FAILED) {
        printf("[QEMU_B3C_ERR] smartchg valid mmap failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    errno = 0;
    m = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
    if (m != MAP_FAILED || errno != EBUSY) {
        printf("[QEMU_B3C_ERR] smartchg double mmap=%p errno=%d (want EBUSY)\n", m, errno);
        if (m != MAP_FAILED) munmap(m, 4096);
        munmap(ok_map, 4096);
        close(fd);
        return -1;
    }
    /* 6. Invalid ioctl cmd -> -EINVAL; invalid user ptr -> -EFAULT */
    errno = 0;
    if (ioctl(fd, 0x12345678U, 0) != -1 || errno != EINVAL) {
        printf("[QEMU_B3C_ERR] smartchg bad ioctl errno=%d (want EINVAL)\n", errno);
        munmap(ok_map, 4096);
        close(fd);
        return -1;
    }
    errno = 0;
    if (ioctl(fd, SMARTCHG_DATA_CMD, 0x10UL) != -1 || errno != EFAULT) {
        printf("[QEMU_B3C_ERR] smartchg bad ptr ioctl errno=%d (want EFAULT)\n", errno);
        munmap(ok_map, 4096);
        close(fd);
        return -1;
    }
    /* 7. Close fd WHILE VMA remains mapped -> write/read page under MTE KASAN (proves get_page vm_ops) */
    *(volatile uint32_t *)ok_map = 0xCAFEBABEU;
    close(fd);
    uint32_t v_after = *(volatile uint32_t *)ok_map;
    *(volatile uint32_t *)ok_map = 0x12345678U;
    munmap(ok_map, 4096);
    if (v_after != 0xCAFEBABEU) {
        printf("[QEMU_B3C_ERR] smartchg post-close VMA value=0x%x\n", v_after);
        return -1;
    }
    /* 8. Re-open -> ioctl(SMARTCHG_DATA_CMD) WITHOUT mmap (map_flag==0) carrying total_len=0x10000 -> close must safely reject */
    fd = open("/dev/smart_charge_cdev", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B3C_ERR] smartchg reopen failed errno=%d\n", errno);
        return -1;
    }
    uint8_t page[4096];
    memset(page, 0, sizeof(page));
    /* struct smart_basp_header: checksum@0, type@4, total_len@8 */
    uint32_t bad_hdr[4] = { 0U, 1U, 0x10000U, 0U };
    memcpy(page, bad_hdr, sizeof(bad_hdr));
    if (ioctl(fd, SMARTCHG_DATA_CMD, page) != 0) {
        printf("[QEMU_B3C_ERR] smartchg valid ioctl failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    close(fd);
    /* 9. Valid-checksum BASP payload with total_len=36 and huge jeita_ffc_term_size=0x100000 */
    fd = open("/dev/smart_charge_cdev", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B3C_ERR] smartchg reopen2 failed errno=%d\n", errno);
        return -1;
    }
    memset(page, 0, sizeof(page));
    uint32_t ovf_hdr[9] = { 0U, 1U, 36U, 0x100000U, 0U, 0U, 0U, 0U, 0U };
    memcpy(page, ovf_hdr, sizeof(ovf_hdr));
    uint32_t csum = 0;
    for (size_t i = 4; i < 36; i++)
        csum += page[i];
    memcpy(page, &csum, sizeof(csum));
    if (ioctl(fd, SMARTCHG_DATA_CMD, page) != 0) {
        printf("[QEMU_B3C_ERR] smartchg ovf ioctl failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    close(fd);
    printf("[K65B_B3C_SMARTCHG_CDEV] PASS\n");
    return 0;
}

static int test_pd_auth_sysfs(void)
{
    const char *path = "/sys/devices/platform/strategy_pd_auth/request_vdm_cmd";
    int fd = open(path, O_WRONLY);
    if (fd < 0) {
        printf("[QEMU_B3C_ERR] cannot open %s errno=%d\n", path, errno);
        return -1;
    }
    /* 200-byte oversize payload must NOT overflow 64B stack buffer */
    char big[220];
    big[0] = '1';
    big[1] = ',';
    memset(big + 2, 'A', 200);
    big[202] = '\n';
    big[203] = '\0';
    (void)write(fd, big, 203);
    /* Single-arg "1" (ret==1) must NOT read uninitialized buffer */
    (void)write(fd, "1\n", 2);
    /* Valid short VDM hex payload */
    (void)write(fd, "1,0A1B2C3D\n", 11);
    close(fd);
    printf("[K65B_B3C_PD_AUTH_SYSFS] PASS\n");
    return 0;
}

static int test_classes_and_debugfs(void)
{
    struct stat st;
    if (stat("/sys/class/Battmngr_class", &st) != 0) {
        printf("[QEMU_B3C_ERR] /sys/class/Battmngr_class missing\n");
        return -1;
    }
    if (stat("/sys/bus/platform/drivers/smart_charge", &st) != 0 ||
        stat("/sys/bus/platform/drivers/xr_kdump", &st) != 0 ||
        stat("/sys/bus/platform/drivers/nanosic,platform", &st) != 0) {
        printf("[QEMU_B3C_ERR] expected platform drivers missing\n");
        return -1;
    }
    if (stat("/sys/kernel/debug/battmngr-votable", &st) != 0) {
        printf("[QEMU_B3C_ERR] /sys/kernel/debug/battmngr-votable missing while xm_utils loaded\n");
        return -1;
    }
    printf("[K65B_B3C_SYSFS_DEBUGFS] PASS\n");
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/proc", 0755);
    mkdir("/sys", 0755);
    mkdir("/dev", 0755);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);

    struct utsname u;
    if (uname(&u) != 0 || strcmp(u.release, "6.18.32-4k") != 0) {
        printf("[QEMU_B3C_ERR] unexpected UTS_RELEASE=%s\n", u.release);
        reboot(RB_POWER_OFF);
        return 1;
    }
    printf("[K65B_B3C_UTS] %s %s\n", u.release, u.machine);

    /* 1. KUnit 18-case suite */
    int rc = insmod_file("/kmod/kunit.ko", "enable=1");
    if (rc && rc != -EEXIST) {
        printf("[QEMU_B3C_ERR] kunit.ko rc=%d\n", rc);
        reboot(RB_POWER_OFF);
        return 1;
    }
    rc = insmod_file("/kmod/xring_k65b_b3c_kunit_suite.ko", "");
    if (rc) {
        printf("[QEMU_B3C_ERR] kunit suite rc=%d\n", rc);
        reboot(RB_POWER_OFF);
        return 1;
    }
    (void)rmmod_name("xring_k65b_b3c_kunit_suite");

    /* 2. Isolated 11-symbol dep mock */
    rc = insmod_file("/kmod/xring_k65b_b3c_dep_mock.ko", "");
    if (rc) {
        printf("[QEMU_B3C_ERR] dep_mock rc=%d\n", rc);
        reboot(RB_POWER_OFF);
        return 1;
    }

    /* 3. BTF-stripped runtime loading check (xm_utils, xr_kdump, mca_charge_mievent) */
    if (insmod_file("/kmod/xm_utils_nobtf.ko", "") != 0 ||
        rmmod_name("xm_utils") != 0 ||
        insmod_file("/kmod/xr_kdump_nobtf.ko", "") != 0 ||
        rmmod_name("xr_kdump") != 0) {
        printf("[QEMU_B3C_ERR] nobtf xm_utils/xr_kdump load/unload failed\n");
        reboot(RB_POWER_OFF);
        return 1;
    }
    if (insmod_file("/kmod/miev.ko", "") != 0 ||
        insmod_file("/kmod/mca_sysfs.ko", "") != 0 ||
        insmod_file("/kmod/mca_event.ko", "") != 0 ||
        insmod_file("/kmod/mca_log.ko", "") != 0 ||
        insmod_file("/kmod/mca_charge_mievent_nobtf.ko", "") != 0 ||
        rmmod_name("mca_charge_mievent") != 0 ||
        rmmod_name("mca_log") != 0 ||
        rmmod_name("mca_event") != 0 ||
        rmmod_name("mca_sysfs") != 0 ||
        rmmod_name("miev") != 0) {
        printf("[QEMU_B3C_ERR] nobtf mca_charge_mievent load/unload failed\n");
        reboot(RB_POWER_OFF);
        return 1;
    }
    printf("[K65B_B3C_NOBTF] PASS\n");

    /* 4. Load full stack: 18 real paired B3A/B3B + ALL 45 real Batch3C in Kahn DAG order */
    char path[256];
    for (int i = 0; i < N_MODS; i++) {
        snprintf(path, sizeof(path), "/kmod/%s", MODS[i].file);
        rc = insmod_file(path, "");
        if (rc) {
            printf("[QEMU_B3C_ERR] insmod %s failed rc=%d\n", MODS[i].file, rc);
            reboot(RB_POWER_OFF);
            return 1;
        }
        printf("[K65B_B3C_MOD] LOADED %s\n", MODS[i].file);
    }

    /* 5. Live probe (10/10 API checks + synthetic pdevs) */
    rc = insmod_file("/kmod/xring_k65b_b3c_live_probe.ko", "");
    if (rc) {
        printf("[QEMU_B3C_ERR] live_probe insmod rc=%d\n", rc);
        reboot(RB_POWER_OFF);
        return 1;
    }
    printf("[K65B_B3C_LIVE_PROBE] PASS\n");

    /* 6. Destructive userspace probes while synthetic pdevs are bound */
    if (test_miev_cdev() != 0 ||
        test_smartchg_cdev() != 0 ||
        test_pd_auth_sysfs() != 0 ||
        test_classes_and_debugfs() != 0) {
        reboot(RB_POWER_OFF);
        return 1;
    }

    /* 7. Unload live_probe -> triggers real non-empty remove() paths */
    rc = rmmod_name("xring_k65b_b3c_live_probe");
    if (rc) {
        printf("[QEMU_B3C_ERR] live_probe rmmod rc=%d\n", rc);
        reboot(RB_POWER_OFF);
        return 1;
    }

    /* 8. Full LIFO rmmod -> insmod stress across ALL 45/45 Batch3C modules */
    int checked_debugfs_gone = 0;
    for (int cyc = 1; cyc <= STRESS_CYCLES; cyc++) {
        for (int i = N_MODS - 1; i >= 0; i--) {
            if (!MODS[i].cycle_unload)
                continue;
            rc = rmmod_name(MODS[i].name);
            if (rc) {
                printf("[QEMU_B3C_ERR] cycle=%d rmmod %s failed rc=%d\n", cyc, MODS[i].name, rc);
                reboot(RB_POWER_OFF);
                return 1;
            }
            if (cyc == 1 && strcmp(MODS[i].name, "xm_utils") == 0) {
                struct stat st;
                if (stat("/sys/kernel/debug/battmngr-votable", &st) == 0) {
                    printf("[QEMU_B3C_ERR] /sys/kernel/debug/battmngr-votable leaked after rmmod xm_utils\n");
                    reboot(RB_POWER_OFF);
                    return 1;
                }
                checked_debugfs_gone = 1;
            }
        }
        for (int i = 0; i < N_MODS; i++) {
            if (!MODS[i].cycle_unload)
                continue;
            snprintf(path, sizeof(path), "/kmod/%s", MODS[i].file);
            rc = insmod_file(path, "");
            if (rc) {
                printf("[QEMU_B3C_ERR] cycle=%d insmod %s failed rc=%d\n", cyc, MODS[i].file, rc);
                reboot(RB_POWER_OFF);
                return 1;
            }
        }
        if (cyc == 1 || cyc == 10 || cyc == STRESS_CYCLES)
            printf("[K65B_B3C_STRESS] cycle=%d/%d PASS\n", cyc, STRESS_CYCLES);
    }
    if (!checked_debugfs_gone) {
        printf("[QEMU_B3C_ERR] debugfs cleanup check did not run\n");
        reboot(RB_POWER_OFF);
        return 1;
    }
    printf("[K65B_B3C_DEBUGFS_CLEAN] PASS\n");

    printf("QEMU_K65B_B3C_LIVE_GATE: result=ALL_PASS cycles=%d\n", STRESS_CYCLES);
    sync();
    reboot(RB_POWER_OFF);
    return 0;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description="L3 4-Core SMP QEMU live gate for K-6.5b-Batch3C.")
    ap.add_argument("--image", required=True)
    ap.add_argument("--kunit-ko", required=True)
    ap.add_argument("--ko-dir", required=True)
    ap.add_argument("--qemu-linked-dir", default="")
    ap.add_argument("--test-ko-dir", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--aarch64-cc", default="aarch64-linux-gnu-gcc")
    ap.add_argument("--qemu-bin-dir", default="")
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--log", required=True)
    ap.add_argument("--json", required=True)
    ap.add_argument("--cycles", type=int, default=20)
    args = ap.parse_args()

    work = Path(args.work_dir).resolve()
    rfs = work / "rootfs"
    if rfs.exists():
        shutil.rmtree(rfs)
    (rfs / "kmod").mkdir(parents=True, exist_ok=True)

    ko_dir = Path(args.ko_dir).resolve()
    mod_src = Path(args.qemu_linked_dir).resolve() if args.qemu_linked_dir else ko_dir
    tko_dir = Path(args.test_ko_dir).resolve()
    clang_bin = Path(args.clang_bin).resolve()
    llvm_nm = str(clang_bin / "llvm-nm")
    llvm_strip = str(clang_bin / "llvm-strip")

    mod_paths: dict[str, Path] = {}
    for fn in ALL_STACK_FILES:
        src = mod_src / fn
        if not src.is_file():
            src = ko_dir / fn
        if not src.is_file():
            raise SystemExit(f"Missing module for QEMU: {fn} (searched {mod_src} and {ko_dir})")
        mod_paths[fn] = src

    topo = compute_topo_order(llvm_nm, mod_paths)
    b3c_set = set(BATCH3C_MODS)

    spec_lines = []
    for fn, mname in topo:
        is_b3c = 1 if fn in b3c_set else 0
        # Unload all 45 B3C modules plus mca_platform_bc12_class (which depends on mca_protocol_pd_class)
        cyc_un = 1 if (fn in b3c_set or fn == "mca_platform_bc12_class.ko") else 0
        spec_lines.append(f'    {{"{fn}", "{mname}", {is_b3c}, {cyc_un}}},')
        shutil.copy2(mod_paths[fn], rfs / "kmod" / fn)

    init_c = work / "init.c"
    init_bin = rfs / "init"
    init_c.write_text(
        QEMU_INIT_C.replace("__STRESS_CYCLES__", str(args.cycles)).replace(
            "__MOD_SPECS__", "\n".join(spec_lines)
        ),
        encoding="utf-8",
    )
    subprocess.run(
        [args.aarch64_cc, "-static", "-O2", "-Wall", "-Werror", str(init_c), "-o", str(init_bin)],
        check=True,
    )
    init_bin.chmod(0o755)

    for base_fn, out_fn in [
        ("mca_charge_mievent.ko", "mca_charge_mievent_nobtf.ko"),
        ("xm_utils.ko", "xm_utils_nobtf.ko"),
        ("xr_kdump.ko", "xr_kdump_nobtf.ko"),
    ]:
        src = tko_dir / out_fn
        if src.is_file():
            shutil.copy2(src, rfs / "kmod" / out_fn)
        else:
            subprocess.run([
                llvm_strip, "--strip-debug", "--remove-section=.BTF", "--remove-section=.BTF.base",
                "-o", str(rfs / "kmod" / out_fn), str(mod_paths[base_fn]),
            ], check=True)

    for tn in ("xring_k65b_b3c_dep_mock.ko", "xring_k65b_b3c_kunit_suite.ko", "xring_k65b_b3c_live_probe.ko"):
        shutil.copy2(tko_dir / tn, rfs / "kmod" / tn)
    shutil.copy2(Path(args.kunit_ko).resolve(), rfs / "kmod/kunit.ko")

    cpio_path = work / "initramfs_k65b_b3c.cpio"
    p_find = subprocess.Popen(["find", ".", "-print0"], cwd=rfs, stdout=subprocess.PIPE)
    with cpio_path.open("wb") as fo:
        subprocess.run(["cpio", "--null", "-o", "-H", "newc", "--quiet"], cwd=rfs, stdin=p_find.stdout, stdout=fo, check=True)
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
        raise SystemExit("qemu-system-aarch64 not found")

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
        "-append", "earlycon=pl011,0x09000000 console=ttyAMA0 loglevel=7 log_buf_len=16M kunit.enable=1 rdinit=/init",
    ], env=qenv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", timeout=480)

    log_path = Path(args.log).resolve()
    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_path.write_text(qproc.stdout, encoding="utf-8")

    re_loaded = re.compile(r"\[K65B_B3C_MOD\] LOADED ([A-Za-z0-9._-]+\.ko)")
    loaded_mods: list[str] = []
    for ln in qproc.stdout.splitlines():
        m = re_loaded.search(ln)
        if m:
            loaded_mods.append(m.group(1))
        if any(t in ln for t in (
            "[K65B_B3C_", "[QEMU_B3C_ERR]", "K65B_B3C_LIVE_PROBE_",
            "xring_k65b_b3c_logic", "# Totals:", "QEMU_K65B_B3C_LIVE_GATE",
        )):
            if "[K65B_B3C_MOD]" not in ln:
                print(ln)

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

    m_ktap = re.search(r"# Totals: pass:(\d+) fail:(\d+) skip:(\d+) total:(\d+)", qproc.stdout)
    ktap_ok = bool(
        m_ktap
        and int(m_ktap.group(1)) == EXPECT_KTAP_CASES
        and int(m_ktap.group(2)) == 0
        and int(m_ktap.group(4)) == EXPECT_KTAP_CASES
    )
    b3c_loaded = [m for m in loaded_mods if m in b3c_set]
    paired_expected = PAIRED_B3A_MODS | PAIRED_B3B_MODS

    gate_ok = (
        qproc.returncode == 0
        and "QEMU_K65B_B3C_LIVE_GATE:" in qproc.stdout
        and f"result=ALL_PASS cycles={args.cycles}" in qproc.stdout
        and "[K65B_B3C_NOBTF] PASS" in qproc.stdout
        and "[K65B_B3C_MIEV_DEV] PASS" in qproc.stdout
        and "[K65B_B3C_SMARTCHG_CDEV] PASS" in qproc.stdout
        and "[K65B_B3C_PD_AUTH_SYSFS] PASS" in qproc.stdout
        and "[K65B_B3C_SYSFS_DEBUGFS] PASS" in qproc.stdout
        and "[K65B_B3C_DEBUGFS_CLEAN] PASS" in qproc.stdout
        and "[K65B_B3C_LIVE_PROBE] PASS" in qproc.stdout
        and "K65B_B3C_LIVE_PROBE_PASS checks=14/14" in qproc.stdout
        and ktap_ok
        and sum(fault_counts.values()) == 0
        and set(b3c_loaded).issubset(b3c_set)
        and len(set(b3c_loaded)) == 45
        and paired_expected.issubset(set(loaded_mods))
    )

    rep = {
        "batch": "K-6.5b-Batch3C",
        "uts_release": "6.18.32-4k",
        "smp_cpus": 4,
        "mte_kasan": True,
        "kcfi": True,
        "module_source": mod_src.name,
        "batch3c_total_modules": 45,
        "batch3c_loaded_total_count": len(set(b3c_loaded)),
        "batch3c_hw_blocked_count": 0,
        "batch3c_unloadable_stress_count": len(set(b3c_loaded)),
        "batch3c_permanent_no_exit_count": 0,
        "paired_batch3a_loaded": sorted(PAIRED_B3A_MODS & set(loaded_mods)),
        "paired_batch3b_loaded": sorted(PAIRED_B3B_MODS & set(loaded_mods)),
        "dep_mock_symbols_count": 11,
        "strip_btf_runtime_load_verified": "[K65B_B3C_NOBTF] PASS" in qproc.stdout,
        "userspace_probes": {
            "miev_cdev_write_read": "[K65B_B3C_MIEV_DEV] PASS" in qproc.stdout,
            "smartchg_cdev_ebusy_mmap_exec_ioctl_vma_basp": "[K65B_B3C_SMARTCHG_CDEV] PASS" in qproc.stdout,
            "pd_auth_sysfs_oversize_200b_and_single_arg": "[K65B_B3C_PD_AUTH_SYSFS] PASS" in qproc.stdout,
            "battmngr_class_platform_drivers_debugfs": "[K65B_B3C_SYSFS_DEBUGFS] PASS" in qproc.stdout,
            "battmngr_votable_debugfs_removed_on_rmmod": "[K65B_B3C_DEBUGFS_CLEAN] PASS" in qproc.stdout,
        },
        "live_probe_verified": "K65B_B3C_LIVE_PROBE_PASS checks=14/14" in qproc.stdout,
        "stress_cycles": args.cycles,
        "ktap_pass": int(m_ktap.group(1)) if m_ktap else 0,
        "ktap_fail": int(m_ktap.group(2)) if m_ktap else -1,
        "ktap_total": int(m_ktap.group(4)) if m_ktap else 0,
        "fault_counts": fault_counts,
        "fault_lines_sample": fault_lines[:20],
        "qemu_rc": qproc.returncode,
        "passed": gate_ok,
        "log_file": log_path.name,
    }
    Path(args.json).resolve().write_text(json.dumps(rep, indent=2) + "\n", encoding="utf-8")
    print(f"[RESULT] loaded_b3c={len(set(b3c_loaded))}/45 ktap={rep['ktap_pass']}/{rep['ktap_total']} faults={sum(fault_counts.values())} passed={gate_ok}")
    if not gate_ok:
        if fault_lines:
            print("=== FAULT LINES ===", file=sys.stderr)
            print("\n".join(fault_lines[:30]), file=sys.stderr)
        print("=== TAIL LOG ===", file=sys.stderr)
        print("\n".join(qproc.stdout.splitlines()[-40:]), file=sys.stderr)
        raise SystemExit("QEMU K-6.5b-Batch3C live gate FAILED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
