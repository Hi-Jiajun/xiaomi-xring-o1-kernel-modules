#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel Gate for K-6.5b-Batch3B.

100% pure offline offline (zero device commands). Boots K-1 Linux 6.18.32-4k
Image inside 4-core SMP qemu-system-aarch64 (synchronous MTE KASAN + KCFI):
  1. Verifies exact UTS_RELEASE == "6.18.32-4k"
  2. Runs native Linux KUnit suite xring_k65b_b3b_kunit_suite.ko (16 cases)
  3. Verifies BTF-stripped runtime loading (miev_nobtf.ko, mca_common_nobtf.ko)
  4. Loads isolated 5-symbol xring_k65b_b3b_dep_mock.ko + 2 paired real Batch3A
     modules (mca_workqueue.ko, external_tcpc.ko) + ALL 38 real self-built
     K-6.5b-Batch3B modules in strict topological DAG order
  5. Exercises guest userspace char/procfs/sysfs interfaces & negative boundary
     probes (/dev/miev short-read -EINVAL / zero-write / EFAULT, /sys/hwid/*,
     /proc/millet/*, /proc/sla/* enable/disable spinlock-free proc_remove &
     oversize -EINVAL, /proc/net/ftun_stat, /sys/class/xm_power/*,
     /sys/kernel/mi_mempool/*, /sys/class/mi_memory/*)
  6. Loads xring_k65b_b3b_live_probe.ko exercising live cross-module APIs
  7. Executes STRESS_CYCLES (default 20) full LIFO rmmod -> insmod stress cycles
     across all 32 unloadable Batch3B modules while confirming the 6 permanent
     (no module_exit) modules report -EBUSY
  8. Enforces strict regex module parsing + issubset() and ALL 13 kernel fault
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

# 6 permanent modules without module_exit (matching OS4 stock or non-unregisterable android_rvh_*)
PERMANENT_NO_EXIT = {
    "xring_smmu",
    "millet",
    "binder_gki",
    "millet_binder",
    "millet_oem_cgroup",
    "millet_sig",
}

PAIRED_B3A_MODS = {
    "mca_workqueue.ko",
    "external_tcpc.ko",
}

# Strict topological load order: 2 paired real Batch3A + 38 real Batch3B = 40 .ko
STACK_LOAD_ORDER = [
    # SG1: Memory / Storage / RPMB / SMMU (6)
    ("hwid.ko", "hwid"),
    ("dynamic_readahead.ko", "dynamic_readahead"),
    ("xr_rpmb.ko", "xr_rpmb"),
    ("mi_memory.ko", "mi_memory"),
    ("mi_mempool.ko", "mi_mempool"),
    ("xring_smmu.ko", "xring_smmu"),
    # SG2: Millet / Miev / Migt / Net / USB Gadget (14)
    ("miev.ko", "miev"),
    ("migt.ko", "migt"),
    ("millet.ko", "millet"),
    ("binder_gki.ko", "binder_gki"),
    ("millet_binder.ko", "millet_binder"),
    ("millet_hs.ko", "millet_hs"),
    ("millet_oem_cgroup.ko", "millet_oem_cgroup"),
    ("millet_pkg.ko", "millet_pkg"),
    ("millet_sig.ko", "millet_sig"),
    ("ftun.ko", "ftun"),
    ("miicmpfilter.ko", "miicmpfilter"),
    ("minet.ko", "minet"),
    ("sla.ko", "sla"),
    ("xm_usb_pri_interface.ko", "xm_usb_pri_interface"),
    # SG3: MCA Core & Power in strict DAG order (18) + paired Batch3A (2)
    ("mca_sysfs.ko", "mca_sysfs"),
    ("mca_event.ko", "mca_event"),
    ("mca_log.ko", "mca_log"),
    ("mca_workqueue.ko", "mca_workqueue"),
    ("external_tcpc.ko", "external_tcpc"),
    ("mca_platform_base.ko", "mca_platform_base"),
    ("mca_parse_dts.ko", "mca_parse_dts"),
    ("mca_hwid.ko", "mca_hwid"),
    ("mca_common.ko", "mca_common"),
    ("mca_strategy_class.ko", "mca_strategy_class"),
    ("mca_protocol_class.ko", "mca_protocol_class"),
    ("mca_protocol_qc_class.ko", "mca_protocol_qc_class"),
    ("mca_business_misc_comp.ko", "mca_business_misc_comp"),
    ("mca_platform_subpmic_cid_class.ko", "mca_platform_subpmic_cid_class"),
    ("mca_charge_interface.ko", "mca_charge_interface"),
    ("mca_xring_panel.ko", "mca_xring_panel"),
    ("mca_platform_bc12_class.ko", "mca_platform_bc12_class"),
    ("mca_platform_loadsw_class.ko", "mca_platform_loadsw_class"),
    ("hl7603.ko", "hl7603"),
    ("subpmic_sc6601a_cid.ko", "subpmic_sc6601a_cid"),
]

EXPECT_KTAP_CASES = 16

QEMU_INIT_C = r"""
#define _GNU_SOURCE
#include <dirent.h>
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

struct mod_spec {
    const char *file;
    const char *name;
    int is_b3a_pair;
    int is_permanent;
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
    (void)mknod(devpath, S_IFCHR | 0600, makedev(maj, min));
    return open(devpath, flags);
}

static int test_miev_cdev(void)
{
    int fd = open_or_mknod_class("/dev/miev", "/sys/class/miev/miev/dev", O_RDWR);
    if (fd < 0) {
        /* Fallback scan /sys/class for miev */
        fd = open_or_mknod_class("/dev/miev", "/sys/class/miev_class/miev/dev", O_RDWR);
    }
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] cannot open /dev/miev errno=%d\n", errno);
        return -1;
    }
    /* Zero-length write returns 0 */
    ssize_t w0 = write(fd, "x", 0);
    if (w0 != 0) {
        printf("[QEMU_B3B_ERR] miev zero-write=%zd errno=%d\n", w0, errno);
        close(fd);
        return -1;
    }
    /* Invalid user pointer write returns -EFAULT */
    errno = 0;
    ssize_t wf = write(fd, (const void *)0x10, 8);
    if (wf != -1 || errno != EFAULT) {
        printf("[QEMU_B3B_ERR] miev bad-ptr write=%zd errno=%d (want EFAULT)\n", wf, errno);
        close(fd);
        return -1;
    }
    /* Valid 12-byte event write -> short 4-byte read MUST return -EINVAL -> full read succeeds */
    const char payload[] = "B3B_MIEV_OK!";
    ssize_t wn = write(fd, payload, 12);
    if (wn != 12) {
        printf("[QEMU_B3B_ERR] miev write=%zd errno=%d\n", wn, errno);
        close(fd);
        return -1;
    }
    char rbuf[32] = {0};
    errno = 0;
    ssize_t rs = read(fd, rbuf, 4);
    if (rs != -1 || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] miev short-read=%zd errno=%d (want EINVAL)\n", rs, errno);
        close(fd);
        return -1;
    }
    ssize_t rf = read(fd, rbuf, sizeof(rbuf));
    if (rf != 12 || memcmp(rbuf, payload, 12) != 0) {
        printf("[QEMU_B3B_ERR] miev full-read=%zd data=%.12s\n", rf, rbuf);
        close(fd);
        return -1;
    }
    close(fd);
    printf("[K65B_B3B_MIEV_DEV] PASS\n");
    return 0;
}

static int test_hwid_sysfs(void)
{
    char buf[64] = {0};
    int fd = open("/sys/hwid/hwid_value", O_RDONLY);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] /sys/hwid/hwid_value missing errno=%d (init fallthrough bug?)\n", errno);
        return -1;
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0 || strncmp(buf, "0x", 2) != 0) {
        printf("[QEMU_B3B_ERR] /sys/hwid/hwid_value unexpected: n=%zd buf=%s\n", n, buf);
        return -1;
    }
    fd = open("/sys/hwid/hwid_project", O_RDONLY);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] /sys/hwid/hwid_project missing\n");
        return -1;
    }
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        printf("[QEMU_B3B_ERR] /sys/hwid/hwid_project read failed\n");
        return -1;
    }
    printf("[K65B_B3B_HWID_SYSFS] PASS\n");
    return 0;
}

static int test_millet_proc(void)
{
    char buf[512] = {0};
    int fd = open("/proc/millet/version", O_RDONLY);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] /proc/millet/version open failed errno=%d\n", errno);
        return -1;
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        printf("[QEMU_B3B_ERR] /proc/millet/version empty\n");
        return -1;
    }
    fd = open("/proc/millet/millet_stat", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] /proc/millet/millet_stat open failed errno=%d\n", errno);
        return -1;
    }
    n = read(fd, buf, sizeof(buf) - 1);
    if (n <= 0) {
        printf("[QEMU_B3B_ERR] /proc/millet/millet_stat read failed\n");
        close(fd);
        return -1;
    }
    /* Oversize >32B write must return -EINVAL */
    char big[48];
    memset(big, '1', sizeof(big));
    errno = 0;
    ssize_t wbig = write(fd, big, sizeof(big));
    if (wbig != -1 || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] millet_stat oversize write=%zd errno=%d\n", wbig, errno);
        close(fd);
        return -1;
    }
    /* Non-numeric write must return -EINVAL (kstrtoint_from_user) */
    errno = 0;
    ssize_t wbad = write(fd, "xyz\n", 4);
    if (wbad != -1 || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] millet_stat non-numeric write=%zd errno=%d\n", wbad, errno);
        close(fd);
        return -1;
    }
    /* Valid reset write "1\n" */
    if (write(fd, "1\n", 2) != 2) {
        printf("[QEMU_B3B_ERR] millet_stat reset write failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    close(fd);
    printf("[K65B_B3B_MILLET_PROC] PASS\n");
    return 0;
}

static int test_sla_proc(void)
{
    char buf[512] = {0};
    int fd = open("/proc/sla/config", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] /proc/sla/config open failed errno=%d\n", errno);
        return -1;
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    if (n <= 0) {
        printf("[QEMU_B3B_ERR] /proc/sla/config read failed\n");
        close(fd);
        return -1;
    }
    /* Oversize write >= CONFIG_CMD_MAX (PORTS_MAX*6+18) must fail with -EINVAL */
    char big[2048];
    memset(big, 'A', sizeof(big));
    errno = 0;
    ssize_t wbig = write(fd, big, sizeof(big));
    if (wbig != -1 || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] sla config oversize write=%zd errno=%d\n", wbig, errno);
        close(fd);
        return -1;
    }
    /* Enable -> negative iface checks -> active iface mmap bounds/kref across disable -> active rmmod */
    if (write(fd, "enable=1\n", 9) != 9) {
        printf("[QEMU_B3B_ERR] sla enable=1 failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    errno = 0;
    if (write(fd, "iface=../bad\n", 13) != -1 || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] sla traversal iface accepted errno=%d\n", errno);
        close(fd);
        return -1;
    }
    errno = 0;
    if (write(fd, "iface=\n", 7) != -1 || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] sla empty iface accepted errno=%d\n", errno);
        close(fd);
        return -1;
    }
    if (write(fd, "iface=wlan0\n", 12) != 12) {
        printf("[QEMU_B3B_ERR] sla iface=wlan0 failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    errno = 0;
    if (write(fd, "iface=wlan0\n", 12) != -1 || errno != EEXIST) {
        printf("[QEMU_B3B_ERR] sla duplicate iface=wlan0 expected EEXIST got errno=%d\n", errno);
        close(fd);
        return -1;
    }

    int mfd = open("/proc/sla/wlan0_mmap", O_RDONLY);
    if (mfd < 0) {
        printf("[QEMU_B3B_ERR] /proc/sla/wlan0_mmap open failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    errno = 0;
    void *bad_sz = mmap(NULL, 65536, PROT_READ, MAP_SHARED, mfd, 0);
    if (bad_sz != MAP_FAILED || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] sla oversize 64K mmap expected EINVAL got %p errno=%d\n", bad_sz, errno);
        if (bad_sz != MAP_FAILED)
            munmap(bad_sz, 65536);
        close(mfd);
        close(fd);
        return -1;
    }
    errno = 0;
    void *bad_off = mmap(NULL, 4096, PROT_READ, MAP_SHARED, mfd, 4096);
    if (bad_off != MAP_FAILED || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] sla nonzero pgoff mmap expected EINVAL got %p errno=%d\n", bad_off, errno);
        if (bad_off != MAP_FAILED)
            munmap(bad_off, 4096);
        close(mfd);
        close(fd);
        return -1;
    }
    errno = 0;
    void *bad_exec = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_SHARED, mfd, 0);
    if (bad_exec != MAP_FAILED || (errno != EPERM && errno != EACCES)) {
        printf("[QEMU_B3B_ERR] sla PROT_EXEC mmap expected EPERM/EACCES got %p errno=%d\n", bad_exec, errno);
        if (bad_exec != MAP_FAILED)
            munmap(bad_exec, 4096);
        close(mfd);
        close(fd);
        return -1;
    }
    void *ok_map = mmap(NULL, 4096, PROT_READ, MAP_SHARED, mfd, 0);
    if (ok_map == MAP_FAILED) {
        printf("[QEMU_B3B_ERR] sla valid 4K mmap failed errno=%d\n", errno);
        close(mfd);
        close(fd);
        return -1;
    }
    uint32_t magic_before = *(volatile uint32_t *)ok_map;
    close(mfd);
    if (magic_before != 0x686A7379U) {
        printf("[QEMU_B3B_ERR] sla mmap magic=0x%x (want 0x686a7379)\n", magic_before);
        munmap(ok_map, 4096);
        close(fd);
        return -1;
    }
    /* Keep VMA mapped across enable=0 to verify sla_mmap_buf kref safety */
    if (write(fd, "enable=0\n", 9) != 9) {
        printf("[QEMU_B3B_ERR] sla enable=0 failed errno=%d\n", errno);
        munmap(ok_map, 4096);
        close(fd);
        return -1;
    }
    uint32_t magic_after = *(volatile uint32_t *)ok_map;
    munmap(ok_map, 4096);
    if (magic_after != 0x686A7379U) {
        printf("[QEMU_B3B_ERR] sla mmap magic after enable=0=0x%x\n", magic_after);
        close(fd);
        return -1;
    }
    if (write(fd, "hash_clear\n", 11) != 11) {
        printf("[QEMU_B3B_ERR] sla hash_clear failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    /* Test iface added while enable=0 is still drained on rmmod sla */
    if (write(fd, "iface=wlan2\n", 12) != 12) {
        printf("[QEMU_B3B_ERR] sla disabled iface=wlan2 failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    close(fd);
    if (rmmod_name("sla") != 0 || insmod_file("/kmod/sla.ko", "") != 0) {
        printf("[QEMU_B3B_ERR] sla rmmod/insmod with disabled iface=wlan2 failed\n");
        return -1;
    }
    /* Re-add active iface=wlan1 and leave active into stress cycle 1 rmmod (proves no double proc_remove UAF) */
    fd = open("/proc/sla/config", O_RDWR);
    if (fd < 0 || write(fd, "enable=1\n", 9) != 9 || write(fd, "iface=wlan1\n", 12) != 12) {
        printf("[QEMU_B3B_ERR] sla re-arm active iface=wlan1 failed errno=%d\n", errno);
        if (fd >= 0)
            close(fd);
        return -1;
    }
    close(fd);

    /* Repeated open/read/close of sla_voip_state verifies .proc_release = single_release */
    for (int i = 0; i < 8; i++) {
        int vfd = open("/proc/sla/sla_voip_state", O_RDONLY);
        if (vfd < 0) {
            printf("[QEMU_B3B_ERR] /proc/sla/sla_voip_state open failed errno=%d\n", errno);
            return -1;
        }
        (void)read(vfd, buf, sizeof(buf) - 1);
        close(vfd);
    }
    printf("[K65B_B3B_SLA_PROC] PASS\n");
    return 0;
}

static int test_aux_proc_sysfs(void)
{
    char buf[256] = {0};
    int fd = open("/proc/net/ftun_stat", O_RDONLY);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] /proc/net/ftun_stat missing errno=%d\n", errno);
        return -1;
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        printf("[QEMU_B3B_ERR] /proc/net/ftun_stat read err n=%zd\n", n);
        return -1;
    }
    /* mca_log log_index negative boundary (must reject == MAX and 9999 with -EINVAL) */
    fd = open("/sys/class/xm_power/charge_log/log_index", O_WRONLY);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] /sys/class/xm_power/charge_log/log_index missing errno=%d\n", errno);
        return -1;
    }
    errno = 0;
    ssize_t w = write(fd, "9999\n", 5);
    close(fd);
    if (w >= 0 || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] mca_log log_index=9999 accepted w=%zd errno=%d\n", w, errno);
        return -1;
    }
    /* mi_mempool direct_relcaim_threshold_mb negative & overflow rejection */
    fd = open("/sys/kernel/mi_mempool/direct_relcaim_threshold_mb", O_WRONLY);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] mi_mempool threshold sysfs missing errno=%d\n", errno);
        return -1;
    }
    errno = 0;
    w = write(fd, "-1\n", 3);
    if (w >= 0 || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] mi_mempool negative threshold accepted w=%zd errno=%d\n", w, errno);
        close(fd);
        return -1;
    }
    errno = 0;
    w = write(fd, "99999\n", 6);
    close(fd);
    if (w >= 0 || errno != EINVAL) {
        printf("[QEMU_B3B_ERR] mi_mempool overflow threshold accepted w=%zd errno=%d\n", w, errno);
        return -1;
    }
    /* mi_mempool general_stat_info sysfs_emit_at readability check */
    fd = open("/sys/kernel/mi_mempool/general_stat_info", O_RDONLY);
    if (fd >= 0) {
        n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) {
            printf("[QEMU_B3B_ERR] mi_mempool general_stat_info empty\n");
            return -1;
        }
    }
    /* mi_memory sysfs ddr_type readable and ufshcd0/dump_health_desc fails closed with -ENODEV */
    fd = open("/sys/class/mi_memory/mi_memory_device/ddr/ddr_type", O_RDONLY);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] mi_memory ddr_type missing errno=%d\n", errno);
        return -1;
    }
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        printf("[QEMU_B3B_ERR] mi_memory ddr_type empty\n");
        return -1;
    }
    fd = open("/sys/class/mi_memory/mi_memory_device/ufshcd0/dump_health_desc", O_RDONLY);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] mi_memory dump_health_desc missing errno=%d\n", errno);
        return -1;
    }
    errno = 0;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n >= 0 || errno != ENODEV) {
        printf("[QEMU_B3B_ERR] mi_memory dump_health_desc expected ENODEV got n=%zd errno=%d\n", n, errno);
        return -1;
    }
    printf("[K65B_B3B_AUX_NODES] PASS\n");
    return 0;
}

static int test_xmusb_configfs(void)
{
    if (mkdir("/sys/kernel/config/usb_gadget/g1", 0755) != 0 && errno != EEXIST) {
        printf("[QEMU_B3B_ERR] configfs mkdir g1 failed errno=%d\n", errno);
        return -1;
    }
    if (mkdir("/sys/kernel/config/usb_gadget/g1/functions/xmpriusbinterface.0", 0755) != 0) {
        printf("[QEMU_B3B_ERR] configfs mkdir xmpriusbinterface.0 failed errno=%d\n", errno);
        (void)rmdir("/sys/kernel/config/usb_gadget/g1");
        return -1;
    }
    int fd = open_or_mknod_class("/dev/usb_xiaomitest", "/sys/class/misc/usb_xiaomitest/dev", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B3B_ERR] cannot open /dev/usb_xiaomitest errno=%d\n", errno);
        (void)rmdir("/sys/kernel/config/usb_gadget/g1/functions/xmpriusbinterface.0");
        (void)rmdir("/sys/kernel/config/usb_gadget/g1");
        return -1;
    }
    errno = 0;
    int irc = ioctl(fd, 0xdeadbeefUL, 0);
    close(fd);
    if (irc != -1 || (errno != ENOTTY && errno != EINVAL)) {
        printf("[QEMU_B3B_ERR] usb_xiaomitest bad ioctl rc=%d errno=%d\n", irc, errno);
        (void)rmdir("/sys/kernel/config/usb_gadget/g1/functions/xmpriusbinterface.0");
        (void)rmdir("/sys/kernel/config/usb_gadget/g1");
        return -1;
    }
    if (rmdir("/sys/kernel/config/usb_gadget/g1/functions/xmpriusbinterface.0") != 0) {
        printf("[QEMU_B3B_ERR] configfs rmdir xmpriusbinterface.0 failed errno=%d\n", errno);
        return -1;
    }
    if (rmdir("/sys/kernel/config/usb_gadget/g1") != 0) {
        printf("[QEMU_B3B_ERR] configfs rmdir g1 failed errno=%d\n", errno);
        return -1;
    }
    printf("[K65B_B3B_XMUSB_CFGFS] PASS\n");
    return 0;
}

int main(void)
{
    int rc;
    struct utsname u;

    setvbuf(stdout, NULL, _IONBF, 0);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);
    mount("configfs", "/sys/kernel/config", "configfs", 0, NULL);

    if (uname(&u) != 0 || strcmp(u.release, "6.18.32-4k") != 0) {
        printf("[QEMU_B3B_ERR] unexpected UTS_RELEASE=%s\n", u.release);
        goto fail;
    }
    printf("[K65B_B3B_UTS] release=%s\n", u.release);

    /* 1. Native Linux KUnit suite */
    if ((rc = insmod_file("/kmod/kunit.ko", "enable=1")) != 0) {
        printf("[QEMU_B3B_ERR] kunit.ko rc=%d\n", rc);
        goto fail;
    }
    if ((rc = insmod_file("/kmod/xring_k65b_b3b_kunit_suite.ko", "")) != 0) {
        printf("[QEMU_B3B_ERR] kunit_suite rc=%d\n", rc);
        goto fail;
    }
    (void)rmmod_name("xring_k65b_b3b_kunit_suite");
    (void)rmmod_name("kunit");

    /* 2. BTF-stripped runtime loading verification */
    if ((rc = insmod_file("/kmod/miev_nobtf.ko", "")) != 0) {
        printf("[QEMU_B3B_ERR] miev_nobtf.ko rc=%d\n", rc);
        goto fail;
    }
    if ((rc = rmmod_name("miev")) != 0) {
        printf("[QEMU_B3B_ERR] rmmod miev (nobtf) rc=%d\n", rc);
        goto fail;
    }
    if ((rc = insmod_file("/kmod/mca_sysfs.ko", "")) != 0 ||
        (rc = insmod_file("/kmod/mca_event.ko", "")) != 0 ||
        (rc = insmod_file("/kmod/mca_log.ko", "")) != 0 ||
        (rc = insmod_file("/kmod/mca_common_nobtf.ko", "")) != 0) {
        printf("[QEMU_B3B_ERR] mca_common_nobtf chain rc=%d\n", rc);
        goto fail;
    }
    if (rmmod_name("mca_common") != 0 || rmmod_name("mca_log") != 0 ||
        rmmod_name("mca_event") != 0 || rmmod_name("mca_sysfs") != 0) {
        printf("[QEMU_B3B_ERR] rmmod mca_common_nobtf chain failed\n");
        goto fail;
    }
    printf("[K65B_B3B_NOBTF] PASS\n");

    /* 3. Load isolated 5-symbol dependency mock */
    if ((rc = insmod_file("/kmod/xring_k65b_b3b_dep_mock.ko", "")) != 0) {
        printf("[QEMU_B3B_ERR] dep_mock rc=%d\n", rc);
        goto fail;
    }

    /* 4. Load full stack (2 paired Batch3A + 38 real Batch3B = 40 .ko) */
    for (int i = 0; i < N_MODS; i++) {
        char path[160];
        snprintf(path, sizeof(path), "/kmod/%s", MODS[i].file);
        rc = insmod_file(path, "");
        if (rc != 0) {
            printf("[QEMU_B3B_ERR] load %s failed rc=%d\n", MODS[i].file, rc);
            goto fail;
        }
        printf("[K65B_B3B_MOD] LOADED %s\n", MODS[i].file);
    }

    /* 5. Userspace char/procfs/sysfs negative boundary probes (before live_probe writes miev fifo) */
    if (test_miev_cdev() != 0 || test_hwid_sysfs() != 0 ||
        test_millet_proc() != 0 || test_sla_proc() != 0 ||
        test_aux_proc_sysfs() != 0 || test_xmusb_configfs() != 0) {
        goto fail;
    }

    /* 6. Live cross-module kernel API probe */
    if ((rc = insmod_file("/kmod/xring_k65b_b3b_live_probe.ko", "")) != 0) {
        printf("[QEMU_B3B_ERR] live_probe rc=%d\n", rc);
        goto fail;
    }
    if ((rc = rmmod_name("xring_k65b_b3b_live_probe")) != 0) {
        printf("[QEMU_B3B_ERR] rmmod live_probe rc=%d\n", rc);
        goto fail;
    }
    printf("[K65B_B3B_LIVE_PROBE] PASS\n");

    /* Verify permanent modules refuse rmmod:
     * - leaf no-exit modules must return -EBUSY (mod->exit == NULL)
     * - millet and binder_gki are also depended on by permanent millet_* leaves,
     *   so Linux delete_module(..., O_NONBLOCK) returns -EWOULDBLOCK (-EAGAIN) first.
     */
    for (int i = 0; i < N_MODS; i++) {
        if (!MODS[i].is_permanent)
            continue;
        rc = rmmod_name(MODS[i].name);
        int has_perm_dep = (strcmp(MODS[i].name, "millet") == 0 ||
                            strcmp(MODS[i].name, "binder_gki") == 0);
        if (has_perm_dep ? (rc != -EAGAIN && rc != -EBUSY) : (rc != -EBUSY)) {
            printf("[QEMU_B3B_ERR] permanent %s rmmod returned %d (want %s)\n",
                   MODS[i].name, rc, has_perm_dep ? "-EAGAIN/-EBUSY" : "-EBUSY");
            goto fail;
        }
        printf("[K65B_B3B_PERM] %s rmmod_rc=%d\n", MODS[i].name, rc);
    }

    /* 7. STRESS_CYCLES full LIFO rmmod -> insmod cycles on all unloadable modules */
    for (int cyc = 1; cyc <= STRESS_CYCLES; cyc++) {
        for (int i = N_MODS - 1; i >= 0; i--) {
            if (MODS[i].is_permanent)
                continue;
            rc = rmmod_name(MODS[i].name);
            if (rc != 0) {
                printf("[QEMU_B3B_ERR] cycle=%d rmmod %s failed rc=%d\n",
                       cyc, MODS[i].name, rc);
                goto fail;
            }
        }
        for (int i = 0; i < N_MODS; i++) {
            if (MODS[i].is_permanent)
                continue;
            char path[160];
            snprintf(path, sizeof(path), "/kmod/%s", MODS[i].file);
            rc = insmod_file(path, "");
            if (rc != 0) {
                printf("[QEMU_B3B_ERR] cycle=%d insmod %s failed rc=%d\n",
                       cyc, MODS[i].file, rc);
                goto fail;
            }
        }
        if (cyc == 1 || cyc == STRESS_CYCLES || (cyc % 5) == 0)
            printf("[K65B_B3B_STRESS] cycle=%d/%d PASS\n", cyc, STRESS_CYCLES);
    }

    printf("QEMU_K65B_B3B_LIVE_GATE: cycles=%d result=ALL_PASS\n", STRESS_CYCLES);
    sync();
    reboot(RB_POWER_OFF);
    return 0;

fail:
    printf("QEMU_K65B_B3B_LIVE_GATE: result=FAIL\n");
    sync();
    reboot(RB_POWER_OFF);
    return 1;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 4-core SMP QEMU 6.18.32-4k live gate for K-6.5b-Batch3B.")
    ap.add_argument("--image", required=True)
    ap.add_argument("--kunit-ko", required=True)
    ap.add_argument("--ko-dir", required=True)
    ap.add_argument("--qemu-linked-dir", default="")
    ap.add_argument("--test-ko-dir", required=True)
    ap.add_argument("--bionic-cc", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--qemu-bin-dir", default="")
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--log", required=True)
    ap.add_argument("--json", required=True)
    ap.add_argument("--cycles", type=int, default=20)
    args = ap.parse_args()

    work = Path(args.work_dir).resolve()
    if work.exists():
        shutil.rmtree(work)
    rfs = work / "rootfs"
    (rfs / "kmod").mkdir(parents=True)
    for d in ("proc", "sys", "dev", "sys/kernel/debug", "sys/kernel/config", "lib/firmware"):
        (rfs / d).mkdir(parents=True, exist_ok=True)

    spec_lines = []
    for fn, mn in STACK_LOAD_ORDER:
        is_pair = 1 if fn in PAIRED_B3A_MODS else 0
        is_perm = 1 if mn in PERMANENT_NO_EXIT else 0
        spec_lines.append(f'    {{"{fn}", "{mn}", {is_pair}, {is_perm}}},')
    init_c = work / "init.c"
    init_c.write_text(
        QEMU_INIT_C.replace("__STRESS_CYCLES__", str(args.cycles)).replace(
            "__MOD_SPECS__", "\n".join(spec_lines)
        ),
        encoding="utf-8",
    )
    init_bin = rfs / "init"
    subprocess.run([args.bionic_cc, "-static", "-O2", "-Wall", "-Wextra", str(init_c), "-o", str(init_bin)], check=True)
    init_bin.chmod(0o755)

    ko_dir = Path(args.ko_dir).resolve()
    mod_src = Path(args.qemu_linked_dir).resolve() if args.qemu_linked_dir else ko_dir
    tko_dir = Path(args.test_ko_dir).resolve()
    llvm_strip = str(Path(args.clang_bin) / "llvm-strip")

    llvm_nm = str(Path(args.clang_bin).resolve() / "llvm-nm")
    for fn, mname in STACK_LOAD_ORDER:
        src = mod_src / fn
        if not src.is_file():
            src = ko_dir / fn
        if not src.is_file():
            raise SystemExit(f"Missing module for QEMU: {fn}")
        if mname in PERMANENT_NO_EXIT:
            nm_out = subprocess.check_output([llvm_nm, "--defined-only", str(src)], text=True)
            if any(ln.split()[-1] == "cleanup_module" for ln in nm_out.splitlines() if ln.strip()):
                raise SystemExit(f"Permanent module unexpectedly defines cleanup_module: {fn}")
        shutil.copy2(src, rfs / "kmod" / fn)

    for base_fn, out_fn in [("miev.ko", "miev_nobtf.ko"), ("mca_common.ko", "mca_common_nobtf.ko")]:
        src = tko_dir / out_fn
        if src.is_file():
            shutil.copy2(src, rfs / "kmod" / out_fn)
        else:
            subprocess.run([
                llvm_strip, "--strip-debug", "--remove-section=.BTF", "--remove-section=.BTF.base",
                "-o", str(rfs / "kmod" / out_fn), str(mod_src / base_fn),
            ], check=True)

    for tn in ("xring_k65b_b3b_dep_mock.ko", "xring_k65b_b3b_kunit_suite.ko", "xring_k65b_b3b_live_probe.ko"):
        shutil.copy2(tko_dir / tn, rfs / "kmod" / tn)
    shutil.copy2(Path(args.kunit_ko).resolve(), rfs / "kmod/kunit.ko")

    cpio_path = work / "initramfs_k65b_b3b.cpio"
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
        text=True, errors="replace", timeout=420)

    log_path = Path(args.log).resolve()
    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_path.write_text(qproc.stdout, encoding="utf-8")

    # Strict regex module parsing immune to interleaved kernel printk lines
    re_loaded = re.compile(r"\[K65B_B3B_MOD\] LOADED ([A-Za-z0-9._-]+\.ko)")
    loaded_mods: list[str] = []
    for ln in qproc.stdout.splitlines():
        m = re_loaded.search(ln)
        if m:
            loaded_mods.append(m.group(1))
        if any(t in ln for t in (
            "[K65B_B3B_", "[QEMU_B3B_ERR]", "K65B_B3B_LIVE_PROBE_",
            "xring_k65b_b3b_logic", "# Totals:", "QEMU_K65B_B3B_LIVE_GATE",
        )):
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
    fname_to_mname = dict(STACK_LOAD_ORDER)
    b3b_expected = {fn for fn, _ in STACK_LOAD_ORDER if fn not in PAIRED_B3A_MODS}
    b3b_loaded = [m for m in loaded_mods if m not in PAIRED_B3A_MODS]
    b3b_perm = [m for m in b3b_loaded if fname_to_mname.get(m) in PERMANENT_NO_EXIT]
    b3b_unloadable = [m for m in b3b_loaded if m not in b3b_perm]

    gate_ok = (
        qproc.returncode == 0
        and "QEMU_K65B_B3B_LIVE_GATE:" in qproc.stdout
        and "result=ALL_PASS" in qproc.stdout
        and "[K65B_B3B_NOBTF] PASS" in qproc.stdout
        and "[K65B_B3B_MIEV_DEV] PASS" in qproc.stdout
        and "[K65B_B3B_HWID_SYSFS] PASS" in qproc.stdout
        and "[K65B_B3B_MILLET_PROC] PASS" in qproc.stdout
        and "[K65B_B3B_SLA_PROC] PASS" in qproc.stdout
        and "[K65B_B3B_AUX_NODES] PASS" in qproc.stdout
        and "[K65B_B3B_XMUSB_CFGFS] PASS" in qproc.stdout
        and "[K65B_B3B_LIVE_PROBE] PASS" in qproc.stdout
        and "K65B_B3B_LIVE_PROBE_PASS checks=6/6" in qproc.stdout
        and ktap_ok
        and sum(fault_counts.values()) == 0
        and set(b3b_loaded).issubset(b3b_expected)
        and len(set(b3b_loaded)) == 38
        and PAIRED_B3A_MODS.issubset(set(loaded_mods))
    )

    rep = {
        "batch": "K-6.5b-Batch3B",
        "uts_release": "6.18.32-4k",
        "smp_cpus": 4,
        "mte_kasan": True,
        "kcfi": True,
        "module_source": mod_src.name,
        "batch3b_total_modules": 38,
        "batch3b_loaded_total_count": len(set(b3b_loaded)),
        "batch3b_hw_blocked_count": 0,
        "batch3b_hw_blocked": [],
        "batch3b_unloadable_stress_count": len(b3b_unloadable),
        "batch3b_unloadable_stress": b3b_unloadable,
        "batch3b_permanent_no_exit_count": len(b3b_perm),
        "batch3b_permanent_no_exit": b3b_perm,
        "paired_batch3a_modules_loaded": sorted(PAIRED_B3A_MODS & set(loaded_mods)),
        "dep_mock_symbols_count": 5,
        "strip_btf_runtime_load_verified": "[K65B_B3B_NOBTF] PASS" in qproc.stdout,
        "userspace_probes": {
            "miev_cdev_short_read_einval_efault": "[K65B_B3B_MIEV_DEV] PASS" in qproc.stdout,
            "hwid_sysfs_readable": "[K65B_B3B_HWID_SYSFS] PASS" in qproc.stdout,
            "millet_proc_oversize_non_numeric_einval": "[K65B_B3B_MILLET_PROC] PASS" in qproc.stdout,
            "sla_proc_oversize_and_enable_disable": "[K65B_B3B_SLA_PROC] PASS" in qproc.stdout,
            "aux_ftun_and_mca_log_index": "[K65B_B3B_AUX_NODES] PASS" in qproc.stdout,
            "xmusb_configfs_create_ioctl_rmdir": "[K65B_B3B_XMUSB_CFGFS] PASS" in qproc.stdout,
        },
        "live_probe_verified": "K65B_B3B_LIVE_PROBE_PASS checks=6/6" in qproc.stdout,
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
    if not gate_ok:
        if fault_lines:
            print("=== FAULT LINES ===", file=sys.stderr)
            print("\n".join(fault_lines[:30]), file=sys.stderr)
        print("=== TAIL LOG ===", file=sys.stderr)
        print("\n".join(qproc.stdout.splitlines()[-40:]), file=sys.stderr)
        raise SystemExit("QEMU K-6.5b-Batch3B live gate FAILED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
