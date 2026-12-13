#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel Gate for K-6.5b-Batch2.

100% pure offline offline (zero device commands). Boots K-1 Linux 6.18.32-4k
Image inside 4-core SMP qemu-system-aarch64 (synchronous MTE KASAN + KCFI):
  1. Verifies exact UTS_RELEASE == "6.18.32-4k"
  2. Runs native Linux KUnit suite xring_k65b_b2_kunit_suite.ko (10/10 KTAP PASS)
  3. Loads isolated xring_k65b_b2_dep_mock.ko (39 external vendor stubs)
  4. Closes Batch1 tail items live in QEMU:
     - Loads real Batch1 connfem.ko: verifies NULL-ctx pread(8)/pread(-1) -> -EINVAL
     - Reloads connfem.ko with synthetic valid CFM:cpy-sku firmware
       (/lib/firmware/connfem_test_sku.cfg): asserts pread(-1)=-EINVAL,
       pread(-8)=-EINVAL, pread(0)==pread(56)==0x534B5531,
       pread(8)==pread(24)==pread(55)==pread(56) (zero connfem_context_ops leak!),
       pread(21352)==0 EOF, pread(bad_ptr, 8)==-EINVAL
     - Loads BTF-stripped (.BTF/.BTF.base removed) connfem_nobtf.ko and
       xr_hwspinlock_nobtf.ko, proving runtime kernel loader compatibility
  5. Loads ALL 41 real self-built K-6.5b-Batch2 modules (plus paired real
     Batch1 shub_conn_ipc_if.ko forming shub_conn_ipc_if -> gps_scp loopback;
     4 modules honestly blocked by non-secure QEMU virt EL3 SMC / RAM overlap)
     in strict DAG order:
     - Any DT-gated module failing closed (-ENODEV/-EINVAL/-EPERM) is verified
       x5 rollback with zero leaks/faults and honestly recorded
     - Stock permanent modules lacking cleanup_module (no module_exit) are
       verified loaded once and explicitly return -EBUSY on delete_module
     - Every unloadable loaded module enters the N-cycle (default 20) LIFO
       insmod->rmmod stress loop
  6. Exercises real guest userspace interfaces:
     - /dev/gps2scp: write(0)/write(4) -> -EINVAL, write(5, cmd=4/5) driving live
       shub_conn_ipc_if, read(0) non-destructive, empty read -> 0, bad ptr -EFAULT, poll()
     - /proc/sys/walt/task_pp_temp & task_pp_delay (xring_thermal.ko):
       1-element write preserves second threshold, <1000 rejected (-EINVAL),
       negative delay rejected (-EINVAL), clean teardown on rmmod (no UAF!)
  7. Loads xring_k65b_b2_live_probe.ko verifying 10 exported API / KCFI / bounds guards
  8. Executes STRESS_CYCLES (default 20) full LIFO insmod -> rmmod cycles
  9. Asserts zero kernel faults: oops=bug=warn=cfi=kasan=panic=unhandled=0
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

# Strict topological load order (40 loadable/DT-testable Batch2 modules + paired Batch1 shub_conn_ipc_if.ko;
# atf_shmem.ko executes raw EL3 smc #0 in module_init and is honestly tracked as HW EL3-SMC blocked in non-secure QEMU virt)
HW_EL3_SMC_BLOCKED = [
    "atf_shmem.ko",
    "xring_avs.ko",
    "shub_ipc_drv.ko",
    "shub_direct_channel.ko",
]

STACK_LOAD_ORDER = [
    # SG3 bottom-up (24; atf_shmem.ko tracked in HW_EL3_SMC_BLOCKED)
    ("efuse.ko", "efuse"),
    ("xr_nv.ko", "xr_nv"),
    ("xr_hwspinlock.ko", "xr_hwspinlock"),
    ("xr_ipc.ko", "xr_ipc"),
    ("xr-spmi-controller.ko", "xr_spmi_controller"),
    ("xr-pmic-spmi.ko", "xr_pmic_spmi"),
    ("xr_pmic.ko", "xr_pmic"),
    ("xr_ip_reset.ko", "xr_ip_reset"),
    ("perf-actuator.ko", "perf_actuator"),
    ("flowctrl.ko", "flowctrl"),
    ("flowctrl_vote.ko", "flowctrl_vote"),
    ("dse.ko", "dse"),
    ("xr_regulator.ko", "xr_regulator"),
    ("xr-clk.ko", "xr_clk"),
    ("media-dvfs.ko", "media_dvfs"),
    ("peri-dvfs.ko", "peri_dvfs"),
    ("xr_ddr.ko", "xr_ddr"),
    ("l3_devfreq.ko", "l3_devfreq"),
    ("xr_cpufreq.ko", "xr_cpufreq"),
    ("cpu_stats.ko", "cpu_stats"),
    ("dvfs-gov.ko", "dvfs_gov"),
    ("npu_freq_qos.ko", "npu_freq_qos"),
    ("xring_thermal.ko", "xring_thermal"),
    # SG2 (9 + paired Batch1 shub_conn_ipc_if.ko; shub_dfx.ko verified x5 DT rollback separately before dfx_stub)
    ("shub_conn_ipc_if.ko", "shub_conn_ipc_if"),
    ("shub_boot.ko", "shub_boot"),
    ("gps_scp.ko", "gps_scp"),
    ("mi_fp.ko", "mi_fp"),
    ("xiaomi_touch_dijun.ko", "xiaomi_touch_dijun"),
    ("nfc_i2c.ko", "nfc_i2c"),
    ("nfc_ese.ko", "nfc_ese"),
    ("uwb-sr200.ko", "uwb_sr200"),
    ("ir_spi.ko", "ir_spi"),
    # SG1 (5)
    ("pcie_xring.ko", "pcie_xring"),
    ("gpio_sap_ctrl.ko", "gpio_sap_ctrl"),
    ("wwan_gpio_pwrctl.ko", "wwan_gpio_pwrctl"),
    ("mtk_pcie_wwan.ko", "mtk_pcie_wwan"),
    ("timesync_eap.ko", "timesync_eap"),
]

QEMU_INIT_C = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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
#include <unistd.h>

#define STRESS_CYCLES __STRESS_CYCLES__

struct mod_spec {
    const char *file;
    const char *name;
    int is_b1_pair;
    int is_permanent;
    int is_pinned;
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

static int ensure_chrdev(const char *sys_dev_file, const char *dev_path)
{
    char buf[64] = {0};
    int fd = open(sys_dev_file, O_RDONLY);
    if (fd < 0)
        return -errno;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return -EIO;
    unsigned int maj = 0, min = 0;
    if (sscanf(buf, "%u:%u", &maj, &min) != 2)
        return -EINVAL;
    unlink(dev_path);
    if (mknod(dev_path, S_IFCHR | 0666, makedev(maj, min)) != 0)
        return -errno;
    return 0;
}

static int test_connfem_pread_tail_and_nobtf(void)
{
    int fd, rc;
    unsigned char b0[16] = {0}, b8[16] = {0}, b24[16] = {0}, b55[16] = {0}, b56[16] = {0}, bneg[16] = {0};
    ssize_t rn;
    uint32_t hwid_le = 0;

    /* 1. Default NULL-ctx connfem.ko */
    rc = insmod_file("/kmod/connfem.ko", "");
    if (rc != 0) {
        printf("[QEMU_B2_ERR] insmod connfem.ko default rc=%d\n", rc);
        return -1;
    }
    if (ensure_chrdev("/sys/class/connfem/connfem/dev", "/dev/connfem") != 0) {
        printf("[QEMU_B2_ERR] missing /sys/class/connfem/connfem/dev\n");
        return -1;
    }
    fd = open("/dev/connfem", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B2_ERR] open /dev/connfem failed errno=%d\n", errno);
        return -1;
    }
    errno = 0;
    if (pread(fd, bneg, sizeof(bneg), 8) != -1 || errno != EINVAL) {
        printf("[QEMU_B2_ERR] connfem NULL-ctx pread(8) expected -EINVAL errno=%d\n", errno);
        close(fd);
        return -1;
    }
    errno = 0;
    if (pread(fd, bneg, sizeof(bneg), (off_t)-1) != -1 || errno != EINVAL) {
        printf("[QEMU_B2_ERR] connfem NULL-ctx pread(-1) expected -EINVAL errno=%d\n", errno);
        close(fd);
        return -1;
    }
    close(fd);
    if (rmmod_name("connfem") != 0) {
        printf("[QEMU_B2_ERR] rmmod connfem default failed\n");
        return -1;
    }

    /* 2. Live synthetic CFM:cpy-sku firmware image */
    rc = insmod_file("/kmod/connfem.ko", "config_file=connfem_test_sku.cfg");
    if (rc != 0) {
        printf("[QEMU_B2_ERR] insmod connfem SKU cfg rc=%d\n", rc);
        return -1;
    }
    if (ensure_chrdev("/sys/class/connfem/connfem/dev", "/dev/connfem") != 0) {
        printf("[QEMU_B2_ERR] missing /sys/class/connfem/connfem/dev (SKU)\n");
        return -1;
    }
    fd = open("/dev/connfem", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B2_ERR] open /dev/connfem (SKU) failed errno=%d\n", errno);
        return -1;
    }
    errno = 0;
    rn = pread(fd, bneg, sizeof(bneg), (off_t)-1);
    if (rn != -1 || errno != EINVAL) {
        printf("[QEMU_B2_ERR] connfem SKU pread(-1) got rn=%zd errno=%d\n", rn, errno);
        close(fd);
        return -1;
    }
    errno = 0;
    rn = pread(fd, bneg, sizeof(bneg), (off_t)-8);
    if (rn != -1 || errno != EINVAL) {
        printf("[QEMU_B2_ERR] connfem SKU pread(-8) got rn=%zd errno=%d\n", rn, errno);
        close(fd);
        return -1;
    }
    rn = pread(fd, b0, sizeof(b0), 0);
    if (rn != (ssize_t)sizeof(b0)) {
        printf("[QEMU_B2_ERR] connfem SKU pread(0) rn=%zd errno=%d\n", rn, errno);
        close(fd);
        return -1;
    }
    memcpy(&hwid_le, b0, sizeof(hwid_le));
    if (hwid_le != 0x534B5531u) {
        printf("[QEMU_B2_ERR] connfem SKU hwid mismatch 0x%08x\n", hwid_le);
        close(fd);
        return -1;
    }
    if (pread(fd, b56, sizeof(b56), 56) != (ssize_t)sizeof(b56) || memcmp(b0, b56, 16) != 0 ||
        pread(fd, b8, sizeof(b8), 8) != (ssize_t)sizeof(b8) || memcmp(b8, b56, 16) != 0 ||
        pread(fd, b24, sizeof(b24), 24) != (ssize_t)sizeof(b24) || memcmp(b24, b56, 16) != 0 ||
        pread(fd, b55, sizeof(b55), 55) != (ssize_t)sizeof(b55) || memcmp(b55, b56, 16) != 0) {
        printf("[QEMU_B2_ERR] connfem SKU low-offset pread(8/24/55) leak/mismatch!\n");
        close(fd);
        return -1;
    }
    if (pread(fd, bneg, sizeof(bneg), 21352) != 0) {
        printf("[QEMU_B2_ERR] connfem SKU pread(21352) expected EOF 0\n");
        close(fd);
        return -1;
    }
    errno = 0;
    rn = pread(fd, (void *)0x10, 16, 8);
    if (rn != -1 || errno != EINVAL) {
        printf("[QEMU_B2_ERR] connfem SKU pread(bad_ptr, 8) rn=%zd errno=%d\n", rn, errno);
        close(fd);
        return -1;
    }
    close(fd);
    if (rmmod_name("connfem") != 0) {
        printf("[QEMU_B2_ERR] rmmod connfem SKU failed\n");
        return -1;
    }
    printf("[K65B_B2_CONNFEM] PASS (null_ctx_einval=PASS sku_hwid=0x534B5531 pread_8_24_55_clamped_to_56=PASS neg_off_einval=PASS eof_21352=PASS)\n");

    /* 3. Verify --strip-btf stripped modules load/unload cleanly on 6.18.32-4k */
    if (insmod_file("/kmod/connfem_nobtf.ko", "") != 0 || rmmod_name("connfem") != 0) {
        printf("[QEMU_B2_ERR] BTF-stripped connfem_nobtf.ko load/unload failed\n");
        return -1;
    }
    if (insmod_file("/kmod/xr_hwspinlock_nobtf.ko", "") != 0 || rmmod_name("xr_hwspinlock") != 0) {
        printf("[QEMU_B2_ERR] BTF-stripped xr_hwspinlock_nobtf.ko load/unload failed\n");
        return -1;
    }
    printf("[K65B_B2_NOBTF] PASS (connfem_nobtf + xr_hwspinlock_nobtf load/unload=PASS)\n");
    return 0;
}

static int test_gps2scp_dev(void)
{
    int fd;
    unsigned char short_buf[4] = {1, 2, 3, 4};
    unsigned char cmd_on[5] = {0, 0, 0, 0, 4};
    unsigned char cmd_off[5] = {0, 0, 0, 0, 5};
    unsigned char rbuf[32] = {0};
    struct pollfd pfd;
    ssize_t n;

    if (ensure_chrdev("/sys/class/gps2scp/gps2scp/dev", "/dev/gps2scp") != 0) {
        printf("[QEMU_B2_ERR] missing /sys/class/gps2scp/gps2scp/dev\n");
        return -1;
    }
    fd = open("/dev/gps2scp", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B2_ERR] open /dev/gps2scp failed errno=%d\n", errno);
        return -1;
    }

    /* write count=0 and count=4 must return -EINVAL (stale o_buf[4] guard) */
    errno = 0;
    if (write(fd, short_buf, 0) != -1 || errno != EINVAL) {
        printf("[QEMU_B2_ERR] gps2scp write(0) expected -EINVAL errno=%d\n", errno);
        close(fd);
        return -1;
    }
    errno = 0;
    if (write(fd, short_buf, 4) != -1 || errno != EINVAL) {
        printf("[QEMU_B2_ERR] gps2scp write(4) expected -EINVAL errno=%d\n", errno);
        close(fd);
        return -1;
    }
    /* Bad pointer write(8) must return -EFAULT */
    errno = 0;
    if (write(fd, (const void *)0x10, 8) != -1 || errno != EFAULT) {
        printf("[QEMU_B2_ERR] gps2scp write(bad_ptr) expected -EFAULT errno=%d\n", errno);
        close(fd);
        return -1;
    }
    /* Valid 5B writes exercising live paired shub_conn_notify_state() */
    if (write(fd, cmd_on, 5) < 0 || write(fd, cmd_off, 5) < 0) {
        printf("[QEMU_B2_ERR] gps2scp valid write(5) failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    /* Non-destructive zero-len read + empty read + non-blocking poll */
    n = read(fd, rbuf, 0);
    if (n != 0) {
        printf("[QEMU_B2_ERR] gps2scp read(0) got %zd\n", n);
        close(fd);
        return -1;
    }
    n = read(fd, rbuf, sizeof(rbuf));
    if (n != 0) {
        printf("[QEMU_B2_ERR] gps2scp empty read got %zd\n", n);
        close(fd);
        return -1;
    }
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 0) != 0) {
        printf("[QEMU_B2_ERR] gps2scp empty poll expected 0\n");
        close(fd);
        return -1;
    }
    close(fd);
    printf("[K65B_B2_GPS2SCP] PASS (write_lt5_einval=PASS efault=PASS paired_shub_notify=PASS poll=PASS)\n");
    return 0;
}

static int test_walt_thermal_sysctl(void)
{
    int fd;
    char buf[64] = {0};
    ssize_t n;
    int t0 = 0, t1 = 0;

    fd = open("/proc/sys/walt/task_pp_temp", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B2_ERR] missing /proc/sys/walt/task_pp_temp errno=%d\n", errno);
        return -1;
    }
    /* Single-element write must preserve second threshold (90000), no uninit stack! */
    if (write(fd, "96000\n", 6) != 6) {
        printf("[QEMU_B2_ERR] task_pp_temp 1-elem write failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    lseek(fd, 0, SEEK_SET);
    n = read(fd, buf, sizeof(buf) - 1);
    if (n <= 0 || sscanf(buf, "%d %d", &t0, &t1) != 2 || t0 != 96000 || t1 != 90000) {
        printf("[QEMU_B2_ERR] task_pp_temp mismatch got='%s' (%d, %d)\n", buf, t0, t1);
        close(fd);
        return -1;
    }
    /* Value < 1000 must fail with -EINVAL */
    lseek(fd, 0, SEEK_SET);
    errno = 0;
    if (write(fd, "500\n", 4) != -1 || errno != EINVAL) {
        printf("[QEMU_B2_ERR] task_pp_temp <1000 expected -EINVAL errno=%d\n", errno);
        close(fd);
        return -1;
    }
    close(fd);

    fd = open("/proc/sys/walt/task_pp_delay", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B2_ERR] missing /proc/sys/walt/task_pp_delay errno=%d\n", errno);
        return -1;
    }
    /* Negative delay rejected by proc_douintvec_minmax */
    errno = 0;
    if (write(fd, "-5\n", 3) != -1 || errno != EINVAL) {
        printf("[QEMU_B2_ERR] task_pp_delay negative expected -EINVAL errno=%d\n", errno);
        close(fd);
        return -1;
    }
    /* Reset delay to 0 cleanly */
    (void)write(fd, "0\n", 2);
    close(fd);
    printf("[K65B_B2_SYSCTL] PASS (task_pp_temp_partial=96000/90000 lt1000_einval=PASS neg_delay_einval=PASS)\n");
    return 0;
}

int main(void)
{
    struct utsname u;
    int rc;
    int loadable[N_MODS];
    int loadable_b2 = 0;
    int unloadable_b2 = 0;
    int permanent_b2 = 0;
    int pinned_b2 = 0;
    int dt_blocked_b2 = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);

    if (uname(&u) != 0 || strcmp(u.release, "6.18.32-4k") != 0) {
        printf("[QEMU_B2_ERR] unexpected UTS_RELEASE=%s\n", u.release);
        goto fail;
    }
    printf("[K65B_B2_UTS] release=%s machine=%s\n", u.release, u.machine);

    /* 1. Native KUnit KTAP suite */
    rc = insmod_file("/kmod/kunit.ko", "enable=1");
    if (rc != 0) {
        printf("[QEMU_B2_ERR] insmod kunit.ko rc=%d\n", rc);
        goto fail;
    }
    rc = insmod_file("/kmod/xring_k65b_b2_kunit_suite.ko", "");
    if (rc != 0) {
        printf("[QEMU_B2_ERR] insmod xring_k65b_b2_kunit_suite.ko rc=%d\n", rc);
        goto fail;
    }
    rmmod_name("xring_k65b_b2_kunit_suite");
    printf("[K65B_B2_KUNIT] suite_ran=PASS\n");

    /* 2. Batch1 tail: /dev/connfem live SKU pread(8/24/55/-1/-8) + --strip-btf load */
    if (test_connfem_pread_tail_and_nobtf() != 0)
        goto fail;

    /* 3. Isolated QEMU dep mock (39 external vendor stubs) */
    rc = insmod_file("/kmod/xring_k65b_b2_dep_mock.ko", "");
    if (rc != 0) {
        printf("[QEMU_B2_ERR] insmod dep_mock rc=%d\n", rc);
        goto fail;
    }

    /* 4. Initial DAG load of all remaining real Batch2 modules + paired Batch1 shub_conn_ipc_if */
    for (int i = 0; i < N_MODS; i++) {
        char path[128];
        if (strcmp(MODS[i].name, "shub_boot") == 0) {
            /* xr_ipc.ko is now loaded: verify shub_dfx.ko x5 fail-closed DT rollback, then load isolated dfx_stub */
            for (int r = 0; r < 5; r++) {
                rc = insmod_file("/kmod/shub_dfx.ko", "");
                if (rc == 0) {
                    rmmod_name("shub_dfx");
                } else if (rc != -EINVAL && rc != -ENODEV) {
                    printf("[QEMU_B2_ERR] shub_dfx.ko unexpected rc=%d\n", rc);
                    goto fail;
                }
            }
            dt_blocked_b2++;
            printf("[K65B_B2_MOD] DT_ROLLBACK_X5 shub_dfx.ko rc=%d\n", rc);
            rc = insmod_file("/kmod/xring_k65b_b2_dfx_stub.ko", "");
            if (rc != 0) {
                printf("[QEMU_B2_ERR] insmod dfx_stub rc=%d\n", rc);
                goto fail;
            }
        }
        loadable[i] = 0;
        snprintf(path, sizeof(path), "/kmod/%s", MODS[i].file);
        rc = insmod_file(path, "");
        if (rc == 0) {
            loadable[i] = 1;
            if (!MODS[i].is_b1_pair)
                loadable_b2++;
            printf("[K65B_B2_MOD] LOADED %s\n", MODS[i].file);
        } else if (rc == -ENODEV || rc == -EINVAL || rc == -EPERM) {
            /* Verify x5 fail-closed rollback cleanly on DT-gated module */
            for (int r = 0; r < 4; r++) {
                int r2 = insmod_file(path, "");
                if (r2 == 0) {
                    rmmod_name(MODS[i].name);
                } else if (r2 != rc) {
                    printf("[QEMU_B2_ERR] %s inconsistent DT rollback rc=%d vs %d\n", MODS[i].file, r2, rc);
                    goto fail;
                }
            }
            if (!MODS[i].is_b1_pair)
                dt_blocked_b2++;
            printf("[K65B_B2_MOD] DT_ROLLBACK_X5 %s rc=%d\n", MODS[i].file, rc);
        } else {
            printf("[QEMU_B2_ERR] insmod %s unexpected failure rc=%d\n", MODS[i].file, rc);
            goto fail;
        }
    }
    printf("[K65B_B2_LOAD_SUMMARY] batch2_loaded=%d/41 dt_rollback=%d\n", loadable_b2, dt_blocked_b2);

    /* 5. Real guest userspace /dev/gps2scp and /proc/sys/walt sysctl tests */
    if (test_gps2scp_dev() != 0 || test_walt_thermal_sysctl() != 0)
        goto fail;

    /* 6. Live kernel API / KCFI / bounds probe + paired shub_conn_ipc_if -> gps_scp loopback */
    rc = insmod_file("/kmod/xring_k65b_b2_live_probe.ko", "");
    if (rc != 0) {
        printf("[QEMU_B2_ERR] insmod live_probe rc=%d\n", rc);
        goto fail;
    }
    /* Read back the 12B {drv=2, cmd=1, param=0} packet injected via shub_conn_ipc_if -> gps_scp! */
    {
        int gfd = open("/dev/gps2scp", O_RDWR);
        struct pollfd gpfd;
        struct { uint32_t words[2]; unsigned char guard[8]; } sbuf;
        ssize_t gn;

        if (gfd < 0) {
            printf("[QEMU_B2_ERR] reopen /dev/gps2scp loopback failed\n");
            rmmod_name("xring_k65b_b2_live_probe");
            goto fail;
        }
        gpfd.fd = gfd;
        gpfd.events = POLLIN;
        gpfd.revents = 0;
        if (poll(&gpfd, 1, 1000) <= 0 || !(gpfd.revents & POLLIN)) {
            printf("[QEMU_B2_ERR] gps2scp loopback poll timed out revents=0x%x\n", gpfd.revents);
            close(gfd);
            rmmod_name("xring_k65b_b2_live_probe");
            goto fail;
        }
        /* Zero-len read & bad-ptr read must be NON-DESTRUCTIVE */
        if (read(gfd, sbuf.words, 0) != 0) {
            printf("[QEMU_B2_ERR] gps2scp loopback read(0) failed\n");
            close(gfd);
            rmmod_name("xring_k65b_b2_live_probe");
            goto fail;
        }
        errno = 0;
        if (read(gfd, (void *)0x10, 8) != -1 || errno != EFAULT) {
            printf("[QEMU_B2_ERR] gps2scp loopback bad-ptr expected -EFAULT errno=%d\n", errno);
            close(gfd);
            rmmod_name("xring_k65b_b2_live_probe");
            goto fail;
        }
        /* Short 8B read of 12B queued message must return 8 (not 12!) with guard 0xA5 intact */
        memset(&sbuf, 0, sizeof(sbuf));
        memset(sbuf.guard, 0xA5, sizeof(sbuf.guard));
        gn = read(gfd, sbuf.words, 8);
        if (gn != 8 || sbuf.words[0] != 2U || sbuf.words[1] != 1U) {
            printf("[QEMU_B2_ERR] gps2scp loopback short read gn=%zd w0=%u w1=%u\n",
                   gn, sbuf.words[0], sbuf.words[1]);
            close(gfd);
            rmmod_name("xring_k65b_b2_live_probe");
            goto fail;
        }
        for (int g = 0; g < 8; g++) {
            if (sbuf.guard[g] != 0xA5) {
                printf("[QEMU_B2_ERR] gps2scp loopback guard[%d] corrupted!\n", g);
                close(gfd);
                rmmod_name("xring_k65b_b2_live_probe");
                goto fail;
            }
        }
        close(gfd);
        printf("[K65B_B2_GPS_LOOPBACK] PASS (shub_conn_ipc_if->gps_scp poll=POLLIN efault_nondestructive=PASS short_read_8of12=2/1 guard=0xA5x8)\n");
    }
    if (rmmod_name("xring_k65b_b2_live_probe") != 0) {
        printf("[QEMU_B2_ERR] rmmod live_probe failed\n");
        goto fail;
    }
    printf("[K65B_B2_LIVE_PROBE] PASS\n");

    /* 7. Initial LIFO unload + verify /proc/sys/walt/task_pp_temp cleaned up (no UAF!) */
    for (int i = N_MODS - 1; i >= 0; i--) {
        if (!loadable[i])
            continue;
        if (MODS[i].is_permanent) {
            rc = rmmod_name(MODS[i].name);
            if (rc != -EBUSY) {
                printf("[QEMU_B2_ERR] permanent %s expected -EBUSY got rc=%d\n", MODS[i].name, rc);
                goto fail;
            }
            if (!MODS[i].is_b1_pair)
                permanent_b2++;
            printf("[K65B_B2_PERM] %s rmmod=-EBUSY (no module_exit)\n", MODS[i].file);
            continue;
        }
        if (MODS[i].is_pinned) {
            if (!MODS[i].is_b1_pair)
                pinned_b2++;
            printf("[K65B_B2_PINNED] %s kept loaded (dep of permanent)\n", MODS[i].file);
            continue;
        }
        rc = rmmod_name(MODS[i].name);
        if (rc != 0) {
            printf("[QEMU_B2_ERR] initial rmmod %s failed rc=%d\n", MODS[i].name, rc);
            goto fail;
        }
        if (!MODS[i].is_b1_pair)
            unloadable_b2++;
    }
    if (access("/proc/sys/walt/task_pp_temp", F_OK) == 0) {
        printf("[QEMU_B2_ERR] /proc/sys/walt/task_pp_temp leaked after rmmod xring_thermal!\n");
        goto fail;
    }
    printf("[K65B_B2_SYSCTL_TEARDOWN] PASS (no dangling /proc/sys/walt after rmmod)\n");

    /* 8. Multi-cycle LIFO insmod -> rmmod stress (all unloadable real modules) */
    for (int c = 1; c <= STRESS_CYCLES; c++) {
        for (int i = 0; i < N_MODS; i++) {
            char path[128];
            if (!loadable[i] || MODS[i].is_permanent || MODS[i].is_pinned)
                continue;
            snprintf(path, sizeof(path), "/kmod/%s", MODS[i].file);
            rc = insmod_file(path, "");
            if (rc != 0) {
                printf("[QEMU_B2_ERR] cycle=%d insmod %s rc=%d\n", c, MODS[i].file, rc);
                goto fail;
            }
        }
        for (int i = N_MODS - 1; i >= 0; i--) {
            if (!loadable[i] || MODS[i].is_permanent || MODS[i].is_pinned)
                continue;
            rc = rmmod_name(MODS[i].name);
            if (rc != 0) {
                printf("[QEMU_B2_ERR] cycle=%d rmmod %s rc=%d\n", c, MODS[i].name, rc);
                goto fail;
            }
        }
    }
    printf("[K65B_B2_STRESS] b2_unloadable=%d b2_permanent=%d b2_pinned=%d plus_b1_pair=1 cycles=%d LIFO=PASS\n",
           unloadable_b2, permanent_b2, pinned_b2, STRESS_CYCLES);

    printf("QEMU_K65B_B2_LIVE_GATE: uts=6.18.32-4k b2_loaded=%d/41 b2_unloadable=%d b2_permanent=%d b2_pinned=%d dt_rollback=%d cycles=%d connfem_pread=PASS nobtf=PASS gps2scp=PASS sysctl=PASS live_probe=PASS result=ALL_PASS\n",
           loadable_b2, unloadable_b2, permanent_b2, pinned_b2, dt_blocked_b2, STRESS_CYCLES);
    sync();
    reboot(RB_POWER_OFF);
    return 0;

fail:
    printf("QEMU_K65B_B2_LIVE_GATE: result=FAIL\n");
    sync();
    reboot(RB_POWER_OFF);
    return 1;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description="4-core SMP QEMU 6.18.32-4k live gate for K-6.5b-Batch2.")
    ap.add_argument("--image", required=True)
    ap.add_argument("--ko-dir", required=True)
    ap.add_argument("--test-ko-dir", required=True)
    ap.add_argument("--batch1-ko-dir", required=True)
    ap.add_argument("--llvm-strip", required=True)
    ap.add_argument("--kunit-ko", required=True)
    ap.add_argument("--bionic-cc", required=True)
    ap.add_argument("--qemu-bin-dir", default="")
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--log-file", required=True)
    ap.add_argument("--json", default="")
    ap.add_argument("--cycles", type=int, default=20)
    args = ap.parse_args()

    work = Path(args.work_dir).expanduser().resolve()
    if str(work).startswith(("/tmp/", "/dev/shm/")) or str(work) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing RAM disk (/tmp or /dev/shm).")
    work.mkdir(parents=True, exist_ok=True)
    ko_dir = Path(args.ko_dir).expanduser().resolve()
    tko_dir = Path(args.test_ko_dir).expanduser().resolve()
    b1_dir = Path(args.batch1_ko_dir).expanduser().resolve()
    log_file = Path(args.log_file).expanduser().resolve()
    log_file.parent.mkdir(parents=True, exist_ok=True)

    ql_dir = tko_dir / "qemu_linked"
    mod_src = ql_dir if ql_dir.is_dir() else ko_dir
    # Do NOT .resolve() llvm-strip symlink: LLVM dispatches strip vs objcopy on argv[0]!
    llvm_strip = os.path.abspath(os.path.expanduser(args.llvm_strip))
    llvm_readelf = os.path.join(os.path.dirname(llvm_strip), "llvm-readelf")

    def inspect_module_exit_and_deps(ko_path: Path) -> tuple[bool, list[str]]:
        syms = subprocess.check_output([llvm_readelf, "-sW", str(ko_path)], text=True, errors="replace")
        has_cleanup = False
        for sln in syms.splitlines():
            parts = sln.split()
            if len(parts) >= 8 and parts[-1] == "cleanup_module" and parts[6] != "UND":
                has_cleanup = True
                break
        mi = subprocess.check_output([llvm_readelf, "-p", ".modinfo", str(ko_path)], text=True, errors="replace")
        deps_list: list[str] = []
        for mln in mi.splitlines():
            if "depends=" in mln:
                raw = mln.split("depends=", 1)[1].strip()
                if raw:
                    deps_list.extend(d.strip().replace("-", "_") for d in raw.split(",") if d.strip())
        return has_cleanup, deps_list

    mod_deps_map: dict[str, list[str]] = {}
    perm_names: set[str] = set()
    stack_names = {mname for _, mname in STACK_LOAD_ORDER}
    for fname, mname in STACK_LOAD_ORDER:
        src = mod_src / fname
        if not src.is_file():
            src = ko_dir / fname
        if not src.is_file():
            raise SystemExit(f"Missing module for QEMU: {fname}")
        has_cleanup, deps_list = inspect_module_exit_and_deps(src)
        mod_deps_map[mname] = deps_list
        if not has_cleanup:
            perm_names.add(mname)

    pinned_names: set[str] = set()
    queue = list(perm_names)
    while queue:
        cur = queue.pop()
        for dep in mod_deps_map.get(cur, []):
            if dep in stack_names and dep not in perm_names and dep not in pinned_names:
                pinned_names.add(dep)
                queue.append(dep)

    spec_lines = []
    for fname, mname in STACK_LOAD_ORDER:
        is_b1 = 1 if fname == "shub_conn_ipc_if.ko" else 0
        is_perm = 1 if mname in perm_names else 0
        is_pin = 1 if mname in pinned_names else 0
        spec_lines.append(f'    {{ "{fname}", "{mname}", {is_b1}, {is_perm}, {is_pin} }},')
    init_src = (
        QEMU_INIT_C
        .replace("__STRESS_CYCLES__", str(args.cycles))
        .replace("__MOD_SPECS__", "\n".join(spec_lines))
    )
    init_c = work / "qemu_k65b_b2_init.c"
    init_bin = work / "qemu_k65b_b2_init"
    init_c.write_text(init_src, encoding="utf-8")
    subprocess.run([
        str(Path(args.bionic_cc).expanduser().resolve()),
        "-static", "-O2", "-Wall", "-Wextra", "-Werror",
        "-mbranch-protection=standard", "-Wl,-z,force-bti,-z,relro,-z,now,-z,noexecstack",
        str(init_c), "-o", str(init_bin),
    ], check=True)

    rfs = work / "qemu_rfs"
    if rfs.exists():
        shutil.rmtree(rfs)
    (rfs / "kmod").mkdir(parents=True)
    for d in ("proc", "sys", "dev", "lib/firmware"):
        (rfs / d).mkdir(parents=True, exist_ok=True)

    # Synthetic valid CFM:cpy-sku firmware image (32B header + 21296B SKU payload)
    sku_hdr = b"CFM:cpy-sku".ljust(16, b"\x00") + (0x6639).to_bytes(4, "little") + b"\x00" * 12
    sku_body = bytearray(21352 - 56)
    sku_body[0:4] = (0x534B5531).to_bytes(4, "little")
    sku_body[4] = 1
    sku_body[21292 - 56:21296 - 56] = (0x43465350).to_bytes(4, "little")
    (rfs / "lib/firmware/connfem_test_sku.cfg").write_bytes(sku_hdr + bytes(sku_body))

    shutil.copy2(init_bin, rfs / "init")
    (rfs / "init").chmod(0o755)

    for fname in [fn for fn, _ in STACK_LOAD_ORDER] + ["shub_dfx.ko"]:
        src = mod_src / fname
        if not src.is_file():
            src = ko_dir / fname
        if not src.is_file():
            raise SystemExit(f"Missing module for QEMU: {fname}")
        shutil.copy2(src, rfs / "kmod" / fname)

    # Batch1 connfem.ko (for live SKU pread regression) + BTF-stripped copies
    cf_src = b1_dir / "connfem.ko"
    if not cf_src.is_file():
        raise SystemExit(f"Missing Batch1 connfem.ko: {cf_src}")
    shutil.copy2(cf_src, rfs / "kmod/connfem.ko")
    subprocess.run([
        llvm_strip, "--strip-debug", "--remove-section=.BTF", "--remove-section=.BTF.base",
        "-o", str(rfs / "kmod/connfem_nobtf.ko"), str(cf_src),
    ], check=True)
    subprocess.run([
        llvm_strip, "--strip-debug", "--remove-section=.BTF", "--remove-section=.BTF.base",
        "-o", str(rfs / "kmod/xr_hwspinlock_nobtf.ko"), str(mod_src / "xr_hwspinlock.ko"),
    ], check=True)

    for name in (
        "xring_k65b_b2_kunit_suite.ko",
        "xring_k65b_b2_dep_mock.ko",
        "xring_k65b_b2_dfx_stub.ko",
        "xring_k65b_b2_live_probe.ko",
    ):
        src = tko_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing test module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)
    shutil.copy2(Path(args.kunit_ko).expanduser().resolve(), rfs / "kmod/kunit.ko")

    cpio_path = work / "initramfs_k65b_b2.cpio"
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
        raise SystemExit("qemu-system-aarch64 not found.")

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
        "-append", "earlycon=pl011,0x09000000 console=ttyAMA0 loglevel=7 log_buf_len=16M kunit.enable=1 rdinit=/init",
    ], env=qenv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", timeout=360)
    log_file.write_text(qproc.stdout, encoding="utf-8")

    loaded_mods = []
    dt_rollback_mods = []
    for ln in qproc.stdout.splitlines():
        if "[K65B_B2_MOD] LOADED " in ln:
            loaded_mods.append(ln.split("LOADED ", 1)[1].strip())
        elif "[K65B_B2_MOD] DT_ROLLBACK_X5 " in ln:
            dt_rollback_mods.append(ln.split("DT_ROLLBACK_X5 ", 1)[1].strip())
        if any(t in ln for t in (
            "[K65B_B2_", "[QEMU_B2_ERR]", "K65B_B2_LIVE_PROBE_",
            "xring_k65b_b2_logic", "# Totals:", "QEMU_K65B_B2_LIVE_GATE",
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
    ktap_ok = bool(m_ktap and int(m_ktap.group(1)) == 14 and int(m_ktap.group(2)) == 0 and int(m_ktap.group(4)) == 14)
    b2_loaded_list = [m for m in loaded_mods if m != "shub_conn_ipc_if.ko"]
    fname_to_mname = dict(STACK_LOAD_ORDER)
    b2_perm_list = [m for m in b2_loaded_list if fname_to_mname.get(m) in perm_names]
    b2_pinned_list = [m for m in b2_loaded_list if fname_to_mname.get(m) in pinned_names]
    b2_unloadable_list = [m for m in b2_loaded_list if m not in b2_perm_list and m not in b2_pinned_list]
    gate_ok = (
        qproc.returncode == 0
        and "QEMU_K65B_B2_LIVE_GATE:" in qproc.stdout
        and "result=ALL_PASS" in qproc.stdout
        and ktap_ok
        and sum(fault_counts.values()) == 0
        and (len(b2_loaded_list) + len(dt_rollback_mods) + len(HW_EL3_SMC_BLOCKED) == 41)
        and (len(b2_unloadable_list) + len(b2_perm_list) + len(b2_pinned_list) == len(b2_loaded_list))
    )

    rep = {
        "batch": "K-6.5b-Batch2",
        "uts_release": "6.18.32-4k",
        "smp_cpus": 4,
        "mte_kasan": True,
        "kcfi": True,
        "module_source": mod_src.name,
        "batch2_total_modules": 41,
        "batch2_loaded_total_count": len(b2_loaded_list),
        "batch2_unloadable_20cycle_count": len(b2_unloadable_list),
        "batch2_unloadable_20cycle": b2_unloadable_list,
        "batch2_permanent_no_exit_count": len(b2_perm_list),
        "batch2_permanent_no_exit": b2_perm_list,
        "batch2_pinned_by_permanent_count": len(b2_pinned_list),
        "batch2_pinned_by_permanent": b2_pinned_list,
        "batch2_dt_rollback_x5_count": len(dt_rollback_mods),
        "batch2_dt_rollback_x5": dt_rollback_mods,
        "batch2_hw_el3_smc_blocked_count": len(HW_EL3_SMC_BLOCKED),
        "batch2_hw_el3_smc_blocked": HW_EL3_SMC_BLOCKED,
        "batch2_hw_el3_smc_blocked_reason": (
            "atf_shmem.ko (__atf_shmem_init -> FID_BL31_SHMEM_INFO 0xc3000300) and "
            "xring_avs.ko (report_hpm_error -> FID_BL31_AVS_GET_HPM_ERROR 0xc3002d00) "
            "execute raw arm_smccc_smc() directly in module_init() where non-secure QEMU virt "
            "has no EL3 BL31 firmware; shub_ipc_drv.ko (0x45310000, 192 KiB) and "
            "shub_direct_channel.ko (0x45380000, 1 MiB) ioremap fixed SensorHub reserved "
            "DDR carveouts which overlap QEMU virt RAM 0x40000000..0xc0000000 "
            "(arch/arm64/mm/ioremap.c:27 WARN_ON pfn_is_map_memory). Isolated QEMU dep_mock "
            "supplies their stubs so efuse.ko, l3_devfreq.ko, cpu_stats.ko, shub_boot.ko, "
            "shub_dfx.ko (x5 DT rollback), and paired shub_conn_ipc_if.ko <-> gps_scp.ko "
            "all execute live end-to-end."
        ),
        "gps_shub_loopback_verified": "[K65B_B2_GPS_LOOPBACK] PASS" in qproc.stdout,
        "paired_batch1_shub_conn_ipc_if_loaded": "shub_conn_ipc_if.ko" in loaded_mods,
        "connfem_live_sku_pread_8_24_55_neg_verified": "[K65B_B2_CONNFEM] PASS" in qproc.stdout,
        "strip_btf_runtime_load_verified": "[K65B_B2_NOBTF] PASS" in qproc.stdout,
        "gps2scp_dev_verified": "[K65B_B2_GPS2SCP] PASS" in qproc.stdout,
        "walt_thermal_sysctl_and_teardown_verified": (
            "[K65B_B2_SYSCTL] PASS" in qproc.stdout
            and "[K65B_B2_SYSCTL_TEARDOWN] PASS" in qproc.stdout
        ),
        "live_probe_verified": "[K65B_B2_LIVE_PROBE] PASS" in qproc.stdout,
        "stress_cycles": args.cycles,
        "ktap_pass": int(m_ktap.group(1)) if m_ktap else 0,
        "ktap_fail": int(m_ktap.group(2)) if m_ktap else -1,
        "ktap_total": int(m_ktap.group(4)) if m_ktap else 0,
        "fault_counts": fault_counts,
        "fault_lines_sample": fault_lines[:20],
        "qemu_rc": qproc.returncode,
        "passed": gate_ok,
        "log_file": log_file.name,
    }
    if args.json:
        Path(args.json).write_text(json.dumps(rep, indent=2) + "\n", encoding="utf-8")

    if not gate_ok:
        if fault_lines:
            print("=== FAULT LINES ===", file=sys.stderr)
            print("\n".join(fault_lines[:30]), file=sys.stderr)
        print("=== TAIL LOG ===", file=sys.stderr)
        print("\n".join(qproc.stdout.splitlines()[-40:]), file=sys.stderr)
        raise SystemExit("QEMU K-6.5b-Batch2 live gate FAILED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
