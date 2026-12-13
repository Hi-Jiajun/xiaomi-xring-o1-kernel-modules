#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel Gate for K-6 Batch.

100% offline (zero device commands). Boots K-1 Linux 6.18.32-4k Image inside
4-core SMP qemu-system-aarch64 (synchronous MTE KASAN + KCFI) and executes:
  1. Exact UTS_RELEASE == "6.18.32-4k";
  2. Native Linux KUnit KTAP regression (29/29 total):
       - xring_o1_kunit_suite.ko (K-2: pass:5 fail:0 skip:0 total:5)
       - xring_k3_kunit_suite.ko (K-3: pass:6 fail:0 skip:0 total:6)
       - xring_k4_kunit_suite.ko (K-4: pass:5 fail:0 skip:0 total:5)
       - xring_k5_kunit_suite.ko (K-5: pass:6 fail:0 skip:0 total:6)
       - xring_k6_kunit_suite.ko (K-6: pass:7 fail:0 skip:0 total:7)
  3. 20-cycle LIFO insmod -> rmmod stress across ALL 15 REAL K-6 modules;
  4. Real guest userspace ioctl() & sysfs boundary checks against live:
       - /dev/app_router_hal (from /sys/class/app_router_hal/app_router_hal/dev)
       - /sys/class/mi_thermal/thermal_message/{ipa_cdev_limits,sconfig,board_sensor}
       - /sys/class/mi_compat_stub/stub0/{status,mode,telemetry_sink}
  5. Live exported kernel symbol & KCFI probe (xring_k6_live_probe.ko);
  6. Hard kernel ring-buffer + serial check: oops=0 bug=0 warn=0 cfi=0 kasan=0.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

QEMU_K6_INIT_C = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

#define SHUB_AR_TYPE 0x7A
#define SHUB_GET_CLIENT_LEFT  _IO(SHUB_AR_TYPE, 1)
#define SHUB_GET_RX_BUF_SIZE  _IO(SHUB_AR_TYPE, 2)
#define SHUB_GET_TX_BUF_SIZE  _IO(SHUB_AR_TYPE, 3)
#define SHUB_GET_PORT_MAX_LEN _IO(SHUB_AR_TYPE, 4)
#define SHUB_APT_ACQUIRE      _IO(SHUB_AR_TYPE, 5)
#define SHUB_INVALID_IOCTL    _IO(SHUB_AR_TYPE, 99)
#define MI_DISP_IOCTL_SET_DP_IN_STATE 0xc0104412U
#define XPLAYER_FLAG_SINK           0x1U
#define XPLAYER_FLAG_SOURCE         0x2U
#define XPLAYER_FLAG_EVENT          0x4U
#define XPLAYER_SLICE_INIT          _IOW('X', 0x2, uint32_t)
#define XPLAYER_SLICE_DEINIT        _IO('X', 0x3)
#define XPLAYER_SLICE_PRESENT_INDEX _IOW('X', 0x6, uint8_t)
#define XPLAYER_INVALID_IOCTL       _IO('X', 0x7f)

struct xplayer_info_u {
    int32_t type;
    int32_t rsv;
    int32_t fd;
    int32_t offset;
    int32_t length;
    int32_t slice_index;
    int64_t pts;
};
_Static_assert(sizeof(struct xplayer_info_u) == 32, "xplayer_info_u size");

struct mi_disp_dp_in_u {
    uint32_t version;
    uint32_t disp_id;
    uint32_t state;
    uint32_t reserved;
};

static const char *const K6_LOAD_FILES[] = {
    "/kmod/shub_boot_prepare.ko",
    "/kmod/xr_firq.ko",
    "/kmod/shub_app_router.ko",
    "/kmod/shub_sensor.ko",
    "/kmod/redriver.ko",
    "/kmod/ps5169.ko",
    "/kmod/xring_usb_repeater.ko",
    "/kmod/xring_usb.ko",
    "/kmod/xrse.ko",
    "/kmod/npu_freq_drv.ko",
    "/kmod/xring-hpc.ko",
    "/kmod/xring-drm.ko",
    "/kmod/xring-ade.ko",
    "/kmod/mi_thermal_interface.ko",
    "/kmod/mi_compat_stub.ko",
};

static const char *const K6_MOD_NAMES[] = {
    "shub_boot_prepare",
    "xr_firq",
    "shub_app_router",
    "shub_sensor",
    "redriver",
    "ps5169",
    "xring_usb_repeater",
    "xring_usb",
    "xrse",
    "npu_freq_drv",
    "xring_hpc",
    "xring_drm",
    "xring_ade",
    "mi_thermal_interface",
    "mi_compat_stub",
};

#define K6_MOD_COUNT (int)(sizeof(K6_LOAD_FILES) / sizeof(K6_LOAD_FILES[0]))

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
        printf("[QEMU_K6_ERR] open %s errno=%d\n", path, errno);
        return -errno;
    }
    long rc = syscall(__NR_finit_module, fd, params ? params : "", 0);
    int saved = errno;
    close(fd);
    if (rc != 0) {
        printf("[QEMU_K6_ERR] finit_module %s errno=%d\n", path, saved);
        return -saved;
    }
    return 0;
}

static int rmmod_clean(const char *name)
{
    long rc = syscall(__NR_delete_module, name, O_NONBLOCK);
    int saved = errno;
    if (rc != 0) {
        printf("[QEMU_K6_ERR] delete_module %s failed errno=%d\n", name, saved);
        return -1;
    }
    return 0;
}

static int load_all_k6(void)
{
    for (int i = 0; i < K6_MOD_COUNT; i++) {
        if (insmod_params(K6_LOAD_FILES[i], "") != 0) {
            for (int j = i - 1; j >= 0; j--)
                (void)rmmod_clean(K6_MOD_NAMES[j]);
            return -1;
        }
    }
    return 0;
}

static int unload_all_k6(void)
{
    int ok = 0;
    for (int i = K6_MOD_COUNT - 1; i >= 0; i--) {
        if (rmmod_clean(K6_MOD_NAMES[i]) != 0)
            ok = -1;
    }
    return ok;
}

static int path_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

static int mknod_from_sys_dev(const char *sys_dev_path, const char *dev_path)
{
    char buf[64];
    unsigned int maj = 0, min = 0;
    int fd = open(sys_dev_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    if (sscanf(buf, "%u:%u", &maj, &min) != 2 || maj == 0)
        return 0;
    (void)unlink(dev_path);
    if (mknod(dev_path, S_IFCHR | 0600, makedev(maj, min)) != 0)
        return 0;
    return 1;
}

static int sysfs_read_str(const char *path, char *out, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    ssize_t n = read(fd, out, cap - 1);
    int saved = errno;
    close(fd);
    if (n < 0)
        return -saved;
    out[n] = '\0';
    return (int)n;
}

static int sysfs_write_str(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    size_t len = strlen(val);
    ssize_t n = write(fd, val, len);
    int saved = errno;
    close(fd);
    if (n < 0)
        return -saved;
    return (int)n;
}

static int check_nodes_present(void)
{
    const char *must_exist[] = {
        "/sys/class/app_router_hal/app_router_hal/dev",
        "/sys/class/mi_display/disp_feature/dev",
        "/sys/class/mi_display/disp_log/dev",
        "/sys/class/mi_display/disp_log/user_buf",
        "/sys/class/mi_display/disp_log/kernel_buf",
        "/sys/class/mi_display/disp_log/info",
        "/sys/class/mi_thermal/thermal_message/ipa_cdev_limits",
        "/sys/class/mi_thermal/thermal_message/sconfig",
        "/sys/class/mi_thermal/thermal_message/board_sensor",
        "/sys/class/mi_compat_stub/stub0/status",
        "/sys/class/mi_compat_stub/stub0/mode",
        "/sys/class/mi_compat_stub/stub0/telemetry_sink",
        "/sys/bus/platform/drivers/xring_drm",
        "/sys/bus/platform/drivers/xring_dpu_cmdlist",
        "/sys/class/xplayer/xplayer/dev",
        "/sys/bus/i2c/drivers/xring_usb_repeater",
    };
    for (size_t i = 0; i < sizeof(must_exist) / sizeof(must_exist[0]); i++) {
        if (!path_exists(must_exist[i])) {
            printf("[QEMU_K6_ERR] missing sysfs node: %s\n", must_exist[i]);
            return 0;
        }
    }
    return 1;
}

static int test_live_ioctls_and_sysfs(void)
{
    int ok = 1;
    char buf[256];

    /* 1. /dev/app_router_hal ioctl + unacquired read/write negative tests */
    if (!mknod_from_sys_dev("/sys/class/app_router_hal/app_router_hal/dev", "/dev/app_router_hal")) {
        printf("[QEMU_K6_ERR] mknod /dev/app_router_hal failed\n");
        return 0;
    }
    int afd = open("/dev/app_router_hal", O_RDWR | O_CLOEXEC);
    if (afd < 0) {
        printf("[QEMU_K6_ERR] open /dev/app_router_hal errno=%d\n", errno);
        return 0;
    }
    uint32_t rx_sz = 0, tx_sz = 0, pmax = 0;
    int cleft = 0;
    errno = 0;
    if (ioctl(afd, SHUB_GET_RX_BUF_SIZE, 0) != -1 || errno != EINVAL) {
        printf("[QEMU_K6_ERR] app_router NULL arg expected -EINVAL, got errno=%d\n", errno);
        ok = 0;
    }
    if (ioctl(afd, SHUB_GET_RX_BUF_SIZE, &rx_sz) != 0 || rx_sz == 0 ||
        ioctl(afd, SHUB_GET_TX_BUF_SIZE, &tx_sz) != 0 || tx_sz == 0 ||
        ioctl(afd, SHUB_GET_PORT_MAX_LEN, &pmax) != 0 || pmax == 0 ||
        ioctl(afd, SHUB_GET_CLIENT_LEFT, &cleft) != 0 || cleft <= 0) {
        printf("[QEMU_K6_ERR] app_router query ioctls failed rx=%u tx=%u pmax=%u left=%d\n",
               rx_sz, tx_sz, pmax, cleft);
        ok = 0;
    }
    uint32_t bad_idx = 999U;
    errno = 0;
    if (ioctl(afd, SHUB_APT_ACQUIRE, &bad_idx) != -1 || errno != EINVAL) {
        printf("[QEMU_K6_ERR] app_router acquire oob idx expected -EINVAL, got errno=%d\n", errno);
        ok = 0;
    }
    errno = 0;
    if (ioctl(afd, SHUB_INVALID_IOCTL, &rx_sz) != -1 || errno != ENOTTY) {
        printf("[QEMU_K6_ERR] app_router invalid ioctl expected -ENOTTY, got errno=%d\n", errno);
        ok = 0;
    }
    errno = 0;
    if (read(afd, buf, 16) >= 0) {
        printf("[QEMU_K6_ERR] app_router unacquired read succeeded unexpectedly\n");
        ok = 0;
    }
    errno = 0;
    if (write(afd, "abcd", 4) >= 0) {
        printf("[QEMU_K6_ERR] app_router unacquired write succeeded unexpectedly\n");
        ok = 0;
    }
    struct pollfd pfd_ar = { .fd = afd, .events = POLLIN | POLLPRI, .revents = 0 };
    if (poll(&pfd_ar, 1, 0) < 0 || !(pfd_ar.revents & POLLERR)) {
        printf("[QEMU_K6_ERR] app_router unacquired poll expected POLLERR, revents=0x%x\n", pfd_ar.revents);
        ok = 0;
    }
    uint32_t good_idx = 0U;
    if (ioctl(afd, SHUB_APT_ACQUIRE, &good_idx) != 0) {
        printf("[QEMU_K6_ERR] app_router acquire idx 0 failed errno=%d\n", errno);
        ok = 0;
    }
    pfd_ar.revents = 0;
    if (poll(&pfd_ar, 1, 0) < 0 || (pfd_ar.revents & POLLERR)) {
        printf("[QEMU_K6_ERR] app_router acquired poll unexpected error revents=0x%x\n", pfd_ar.revents);
        ok = 0;
    }
    errno = 0;
    if (ioctl(afd, SHUB_APT_ACQUIRE, &good_idx) != -1 || errno != EBUSY) {
        printf("[QEMU_K6_ERR] app_router double acquire expected -EBUSY, got errno=%d\n", errno);
        ok = 0;
    }
    close(afd);
    (void)unlink("/dev/app_router_hal");

    /* 2. /sys/class/mi_thermal/thermal_message sysfs validation */
    const char *ipa_p = "/sys/class/mi_thermal/thermal_message/ipa_cdev_limits";
    if (sysfs_read_str(ipa_p, buf, sizeof(buf)) <= 0 || !strstr(buf, "cpu0:0")) {
        printf("[QEMU_K6_ERR] thermal ipa default read failed: %s\n", buf);
        ok = 0;
    }
    if (sysfs_write_str(ipa_p, "  cpu0:1200 cpu2:1800 cpu4:2400 cpu8:3200 gpu:900\n") < 0) {
        printf("[QEMU_K6_ERR] thermal ipa valid write failed\n");
        ok = 0;
    }
    if (sysfs_read_str(ipa_p, buf, sizeof(buf)) <= 0 ||
        strncmp(buf, "cpu0:1200 cpu2:1800 cpu4:2400 cpu8:3200 gpu:900", 47) != 0) {
        printf("[QEMU_K6_ERR] thermal ipa trimmed readback mismatch: '%s'\n", buf);
        ok = 0;
    }
    if (sysfs_write_str(ipa_p, "cpu0:bad") != -EINVAL) {
        printf("[QEMU_K6_ERR] thermal ipa bad token not rejected\n");
        ok = 0;
    }
    if (sysfs_write_str(ipa_p, "cpu0:4294967296 cpu2:0 cpu4:0 cpu8:0 gpu:0") != -ERANGE) {
        printf("[QEMU_K6_ERR] thermal ipa u32 overflow not rejected\n");
        ok = 0;
    }
    const char *sc_p = "/sys/class/mi_thermal/thermal_message/sconfig";
    if (sysfs_write_str(sc_p, "12\n") < 0 || sysfs_write_str(sc_p, "99999\n") != -EINVAL) {
        printf("[QEMU_K6_ERR] thermal sconfig range check failed\n");
        ok = 0;
    }
    const char *bs_p = "/sys/class/mi_thermal/thermal_message/board_sensor";
    if (sysfs_read_str(bs_p, buf, sizeof(buf)) <= 0 || !strstr(buf, "VIRTUAL-SENSOR0")) {
        printf("[QEMU_K6_ERR] thermal board_sensor expected VIRTUAL-SENSOR0, got '%s'\n", buf);
        ok = 0;
    }

    /* 3. /sys/class/mi_compat_stub/stub0 validation */
    const char *st_p = "/sys/class/mi_compat_stub/stub0/status";
    const char *md_p = "/sys/class/mi_compat_stub/stub0/mode";
    const char *sk_p = "/sys/class/mi_compat_stub/stub0/telemetry_sink";
    if (sysfs_write_str(md_p, "7\n") < 0 || sysfs_write_str(md_p, "xyz\n") != -EINVAL) {
        printf("[QEMU_K6_ERR] compat_stub mode check failed\n");
        ok = 0;
    }
    if (sysfs_write_str(sk_p, "ping\n") < 0) {
        printf("[QEMU_K6_ERR] compat_stub sink write failed\n");
        ok = 0;
    }
    if (sysfs_read_str(st_p, buf, sizeof(buf)) <= 0 || !strstr(buf, "mode=7") || !strstr(buf, "sink_writes=2")) {
        printf("[QEMU_K6_ERR] compat_stub status mismatch: '%s'\n", buf);
        ok = 0;
    }

    /* 4. /dev/disp_feature (mi_display) OS4 IOCTL 0xc0104412 unprobed Fail-Closed checks */
    if (!mknod_from_sys_dev("/sys/class/mi_display/disp_feature/dev", "/dev/disp_feature")) {
        printf("[QEMU_K6_ERR] mknod /dev/disp_feature failed\n");
        ok = 0;
    } else {
        int dfd = open("/dev/disp_feature", O_RDWR | O_CLOEXEC);
        if (dfd < 0) {
            printf("[QEMU_K6_ERR] open /dev/disp_feature errno=%d\n", errno);
            ok = 0;
        } else {
            struct mi_disp_dp_in_u req = { .version = 1U, .disp_id = 0U, .state = 1U, .reserved = 0U };
            errno = 0;
            if (ioctl(dfd, MI_DISP_IOCTL_SET_DP_IN_STATE, &req) != -1 || errno != ENODEV) {
                printf("[QEMU_K6_ERR] mi_disp dp_in valid req expected -ENODEV, got errno=%d\n", errno);
                ok = 0;
            }
            req.disp_id = 2U;
            errno = 0;
            if (ioctl(dfd, MI_DISP_IOCTL_SET_DP_IN_STATE, &req) != -1 || errno != EINVAL) {
                printf("[QEMU_K6_ERR] mi_disp dp_in bad disp_id expected -EINVAL, got errno=%d\n", errno);
                ok = 0;
            }
            req.disp_id = 0U;
            req.state = 9U;
            errno = 0;
            if (ioctl(dfd, MI_DISP_IOCTL_SET_DP_IN_STATE, &req) != -1 || errno != EINVAL) {
                printf("[QEMU_K6_ERR] mi_disp dp_in bad state expected -EINVAL, got errno=%d\n", errno);
                ok = 0;
            }
            errno = 0;
            if (ioctl(dfd, _IOWR(0x99, 0x12, struct mi_disp_dp_in_u), &req) != -1 || errno != ENOTTY) {
                printf("[QEMU_K6_ERR] mi_disp bad magic expected -ENOTTY, got errno=%d\n", errno);
                ok = 0;
            }
            errno = 0;
            if (ioctl(dfd, MI_DISP_IOCTL_SET_DP_IN_STATE, (unsigned long)0) != -1 || errno != EFAULT) {
                printf("[QEMU_K6_ERR] mi_disp NULL arg expected -EFAULT, got errno=%d\n", errno);
                ok = 0;
            }
            errno = 0;
            if (ioctl(dfd, _IOWR(0x44, 0x7f, struct mi_disp_dp_in_u), &req) != -1 || errno != EINVAL) {
                printf("[QEMU_K6_ERR] mi_disp oob nr expected -EINVAL, got errno=%d\n", errno);
                ok = 0;
            }
            /* Sweep all disp_ioctls[] nr=0x00..0x12 with zero, NONBLOCK, and u32-wrap payloads */
            uint32_t fuzz[16];
            for (unsigned int nr = 0x00U; nr <= 0x12U; nr++) {
                memset(fuzz, 0, sizeof(fuzz));
                (void)ioctl(dfd, _IOC(_IOC_READ | _IOC_WRITE, 'D', nr, sizeof(fuzz)), fuzz);
                fuzz[0] = 0U;          /* disp_id = PRIMARY */
                fuzz[1] = 1U;          /* MI_DISP_FLAG_NONBLOCK */
                fuzz[4] = 0xfffffffdU; /* rx_len / tx_len / info_len overflow probe */
                fuzz[5] = 0xfffffffdU;
                (void)ioctl(dfd, _IOC(_IOC_READ | _IOC_WRITE, 'D', nr, sizeof(fuzz)), fuzz);
            }
            struct pollfd pfd_df = { .fd = dfd, .events = POLLIN, .revents = 0 };
            (void)poll(&pfd_df, 1, 0);
            close(dfd);
        }
        (void)unlink("/dev/disp_feature");
    }

    /* 5. /dev/disp_log + sysfs MTE KASAN / UBSAN regression tests */
    if (!mknod_from_sys_dev("/sys/class/mi_display/disp_log/dev", "/dev/disp_log")) {
        printf("[QEMU_K6_ERR] mknod /dev/disp_log failed\n");
        ok = 0;
    } else {
        int lfd = open("/dev/disp_log", O_RDWR | O_CLOEXEC);
        if (lfd < 0) {
            printf("[QEMU_K6_ERR] open /dev/disp_log errno=%d\n", errno);
            ok = 0;
        } else {
            errno = 0;
            int lfd2 = open("/dev/disp_log", O_RDWR | O_CLOEXEC);
            if (lfd2 >= 0 || errno != EBUSY) {
                printf("[QEMU_K6_ERR] disp_log double open expected -EBUSY, fd=%d errno=%d\n", lfd2, errno);
                if (lfd2 >= 0) close(lfd2);
                ok = 0;
            }
            char non_nul[128];
            memset(non_nul, 'A', sizeof(non_nul));
            ssize_t wr = write(lfd, non_nul, sizeof(non_nul));
            if (wr != (ssize_t)sizeof(non_nul)) {
                printf("[QEMU_K6_ERR] disp_log write(128) expected 128, got %zd\n", wr);
                ok = 0;
            }
            wr = write(lfd, non_nul, 0);
            if (wr != 0) {
                printf("[QEMU_K6_ERR] disp_log write(0) expected 0, got %zd\n", wr);
                ok = 0;
            }
            char big[2048];
            memset(big, 'C', sizeof(big));
            wr = write(lfd, big, sizeof(big));
            if (wr != (ssize_t)sizeof(big)) {
                printf("[QEMU_K6_ERR] disp_log write(2048) expected 2048, got %zd\n", wr);
                ok = 0;
            }
            struct pollfd pfd_dl = { .fd = lfd, .events = POLLIN, .revents = 0 };
            (void)poll(&pfd_dl, 1, 0);
            (void)read(lfd, buf, sizeof(buf));
            close(lfd);
        }
        (void)unlink("/dev/disp_log");

        char sbig[1024];
        memset(sbig, 'B', 1023);
        sbig[1023] = '\0';
        for (int i = 0; i < 6; i++) {
            int wn = sysfs_write_str("/sys/class/mi_display/disp_log/user_buf", sbig);
            if (wn != 1023) {
                printf("[QEMU_K6_ERR] disp_log sysfs user_buf write expected 1023, got %d\n", wn);
                ok = 0;
            }
        }
        char sout[4096];
        int rn = sysfs_read_str("/sys/class/mi_display/disp_log/user_buf", sout, sizeof(sout));
        if (rn <= 0) {
            printf("[QEMU_K6_ERR] disp_log sysfs user_buf read failed: %d\n", rn);
            ok = 0;
        }
        (void)sysfs_read_str("/sys/class/mi_display/disp_log/kernel_buf", sout, sizeof(sout));
        if (sysfs_read_str("/sys/class/mi_display/disp_log/info", sout, sizeof(sout)) <= 0) {
            printf("[QEMU_K6_ERR] disp_log sysfs info read failed\n");
            ok = 0;
        }
    }

    /* 6. /dev/xplayer live adversarial open/read/ioctl lifecycle checks (xring-ade.ko) */
    if (!mknod_from_sys_dev("/sys/class/xplayer/xplayer/dev", "/dev/xplayer")) {
        printf("[QEMU_K6_ERR] mknod /dev/xplayer failed\n");
        ok = 0;
    } else {
        int xfd = open("/dev/xplayer", O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (xfd < 0) {
            printf("[QEMU_K6_ERR] open /dev/xplayer errno=%d\n", errno);
            ok = 0;
        } else {
            struct xplayer_info_u xinfo;
            memset(&xinfo, 0, sizeof(xinfo));

            errno = 0;
            int xfd2 = open("/dev/xplayer", O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (xfd2 >= 0 || errno != EBUSY) {
                printf("[QEMU_K6_ERR] xplayer double open expected -EBUSY, fd=%d errno=%d\n", xfd2, errno);
                if (xfd2 >= 0) close(xfd2);
                ok = 0;
            }
            /* Read before SLICE_INIT must fail closed (-EINVAL), never touch unallocated kfifo */
            errno = 0;
            if (read(xfd, &xinfo, sizeof(xinfo)) != -1 || errno != EINVAL) {
                printf("[QEMU_K6_ERR] xplayer uninit read expected -EINVAL, errno=%d\n", errno);
                ok = 0;
            }
            errno = 0;
            if (read(xfd, &xinfo, 8) != -1 || errno != EINVAL) {
                printf("[QEMU_K6_ERR] xplayer short read expected -EINVAL, errno=%d\n", errno);
                ok = 0;
            }
            /* Invalid flags and unknown ioctl must fail closed */
            errno = 0;
            if (ioctl(xfd, XPLAYER_SLICE_INIT, 0UL) != -1 || errno != EINVAL) {
                printf("[QEMU_K6_ERR] xplayer SLICE_INIT(0) expected -EINVAL, errno=%d\n", errno);
                ok = 0;
            }
            errno = 0;
            if (ioctl(xfd, XPLAYER_SLICE_INIT, 0x100UL) != -1 || errno != EINVAL) {
                printf("[QEMU_K6_ERR] xplayer SLICE_INIT(0x100) expected -EINVAL, errno=%d\n", errno);
                ok = 0;
            }
            errno = 0;
            if (ioctl(xfd, XPLAYER_INVALID_IOCTL, 0UL) != -1 || errno != ENOTTY) {
                printf("[QEMU_K6_ERR] xplayer unknown ioctl expected -ENOTTY, errno=%d\n", errno);
                ok = 0;
            }
            /* SINK-only init: double init -> -EBUSY, read -> -EINVAL (no kfifo), then deinit */
            if (ioctl(xfd, XPLAYER_SLICE_INIT, (unsigned long)XPLAYER_FLAG_SINK) != 0) {
                printf("[QEMU_K6_ERR] xplayer SLICE_INIT(SINK) failed errno=%d\n", errno);
                ok = 0;
            } else {
                errno = 0;
                if (ioctl(xfd, XPLAYER_SLICE_INIT, (unsigned long)XPLAYER_FLAG_SINK) != -1 || errno != EBUSY) {
                    printf("[QEMU_K6_ERR] xplayer double SLICE_INIT expected -EBUSY, errno=%d\n", errno);
                    ok = 0;
                }
                errno = 0;
                if (read(xfd, &xinfo, sizeof(xinfo)) != -1 || errno != EINVAL) {
                    printf("[QEMU_K6_ERR] xplayer SINK-only read expected -EINVAL, errno=%d\n", errno);
                    ok = 0;
                }
                if (ioctl(xfd, XPLAYER_SLICE_PRESENT_INDEX, 1UL) != 0 ||
                    ioctl(xfd, XPLAYER_SLICE_DEINIT, 0UL) != 0) {
                    printf("[QEMU_K6_ERR] xplayer SINK present/deinit failed errno=%d\n", errno);
                    ok = 0;
                }
            }
            /* SOURCE|EVENT init: O_NONBLOCK empty kfifo read -> 0, idempotent deinit */
            if (ioctl(xfd, XPLAYER_SLICE_INIT, (unsigned long)(XPLAYER_FLAG_SOURCE | XPLAYER_FLAG_EVENT)) != 0) {
                printf("[QEMU_K6_ERR] xplayer SLICE_INIT(SOURCE|EVENT) failed errno=%d\n", errno);
                ok = 0;
            } else {
                ssize_t xr = read(xfd, &xinfo, sizeof(xinfo));
                if (xr != 0) {
                    printf("[QEMU_K6_ERR] xplayer empty NONBLOCK read expected 0, got %zd errno=%d\n", xr, errno);
                    ok = 0;
                }
                if (ioctl(xfd, XPLAYER_SLICE_DEINIT, 0UL) != 0 ||
                    ioctl(xfd, XPLAYER_SLICE_DEINIT, 0UL) != 0) {
                    printf("[QEMU_K6_ERR] xplayer idempotent DEINIT failed errno=%d\n", errno);
                    ok = 0;
                }
            }
            close(xfd);
            /* Re-open after close must succeed (unique_opened cleared cleanly) */
            int xfd3 = open("/dev/xplayer", O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (xfd3 < 0) {
                printf("[QEMU_K6_ERR] xplayer reopen after close failed errno=%d\n", errno);
                ok = 0;
            } else {
                close(xfd3);
            }
        }
        (void)unlink("/dev/xplayer");
    }
    return ok;
}

static int count_substr(const char *hay, const char *needle)
{
    int cnt = 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += nlen)
        cnt++;
    return cnt;
}

struct xplayer_rd_ctx {
    int fd;
    volatile int done;
    ssize_t rc;
    int err;
    struct xplayer_info_u xi;
};

static void *xplayer_blocking_reader_fn(void *arg)
{
    struct xplayer_rd_ctx *ctx = (struct xplayer_rd_ctx *)arg;
    memset(&ctx->xi, 0, sizeof(ctx->xi));
    errno = 0;
    ctx->rc = read(ctx->fd, &ctx->xi, sizeof(ctx->xi));
    ctx->err = errno;
    ctx->done = 1;
    return NULL;
}

int main(void)
{
    mkdir_p("/proc", 0555);
    mkdir_p("/sys", 0555);
    mkdir_p("/dev", 0755);
    (void)mount("proc", "/proc", "proc", 0, NULL);
    (void)mount("sysfs", "/sys", "sysfs", 0, NULL);
    (void)mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);

    struct utsname uts;
    memset(&uts, 0, sizeof(uts));
    int uts_ok = (uname(&uts) == 0 && strcmp(uts.release, "6.18.32-4k") == 0);
    printf("[K6_UTS] release=%s ok=%d\n", uts.release, uts_ok);

    /* 1. Native KUnit KTAP regression (K-2..K-6: 25/25) */
    int kunit_load_ok = 0;
    if (insmod_params("/kmod/kunit.ko", "enable=1") == 0) {
        const char *suites[] = {
            "/kmod/xring_o1_kunit_suite.ko",
            "/kmod/xring_k3_kunit_suite.ko",
            "/kmod/xring_k4_kunit_suite.ko",
            "/kmod/xring_k5_kunit_suite.ko",
            "/kmod/xring_k6_kunit_suite.ko",
        };
        const char *snames[] = {
            "xring_o1_kunit_suite",
            "xring_k3_kunit_suite",
            "xring_k4_kunit_suite",
            "xring_k5_kunit_suite",
            "xring_k6_kunit_suite",
        };
        kunit_load_ok = 1;
        for (int i = 0; i < 5; i++) {
            if (insmod_params(suites[i], "") != 0 || rmmod_clean(snames[i]) != 0)
                kunit_load_ok = 0;
        }
        (void)rmmod_clean("kunit");
    }
    printf("[K6_KUNIT] load_ok=%d\n", kunit_load_ok);

    /* 2. Load isolated dep mock */
    int mock_ok = (insmod_params("/kmod/xring_k6_dep_mock.ko", "") == 0);

    /* 3. 20-cycle LIFO insmod/rmmod stress across ALL 14 REAL K-6 modules */
    int stress_ok = 0;
    int nodes_ok = 0;
    if (mock_ok) {
        stress_ok = 1;
        nodes_ok = 1;
        for (int c = 1; c <= 20; c++) {
            if (load_all_k6() != 0) {
                printf("[QEMU_K6_ERR] load_all_k6 failed at cycle %d\n", c);
                stress_ok = 0;
                break;
            }
            if (c == 1 || c == 20) {
                if (!check_nodes_present())
                    nodes_ok = 0;
            }
            if (unload_all_k6() != 0) {
                printf("[QEMU_K6_ERR] unload_all_k6 failed at cycle %d\n", c);
                stress_ok = 0;
                break;
            }
        }
    }
    printf("[K6_NODES] ok=%d\n", nodes_ok);
    printf("[K6_REAL_STRESS] mods=%d cycles=20 ok=%d\n", K6_MOD_COUNT, stress_ok);

    /* 4. Live userspace ioctl/sysfs checks + live exported symbol/KCFI probe + xplayer dma_buf refcount E2E */
    int ioctl_ok = 0;
    int live_probe_ok = 0;
    int xplayer_dmabuf_ok = 0;
    if (stress_ok) {
        if (load_all_k6() == 0) {
            ioctl_ok = test_live_ioctls_and_sysfs();
            if (insmod_params("/kmod/xring_k6_live_probe.ko", "") == 0) {
                usleep(20000);
                if (rmmod_clean("xring_k6_live_probe") == 0)
                    live_probe_ok = 1;
            }
            /* End-to-end xplayer dma_buf refcount, 24B-tail full reject, read 1:1 consume & deinit drain */
            if (live_probe_ok && mknod_from_sys_dev("/sys/class/xplayer/xplayer/dev", "/dev/xplayer")) {
                int xfd = open("/dev/xplayer", O_RDWR | O_NONBLOCK | O_CLOEXEC);
                if (xfd >= 0) {
                    int e2e_ok = 1;
                    if (ioctl(xfd, XPLAYER_SLICE_INIT, (unsigned long)XPLAYER_FLAG_SOURCE) != 0) {
                        printf("[QEMU_K6_ERR] xplayer e2e SLICE_INIT(SOURCE) failed errno=%d\n", errno);
                        e2e_ok = 0;
                    } else if (insmod_params("/kmod/xring_k6_live_probe.ko", "xplayer_inject=26") != 0) {
                        printf("[QEMU_K6_ERR] xplayer e2e inject probe failed\n");
                        e2e_ok = 0;
                    } else {
                        /* Read slices 0 & 1: verify 1:1 dma_buf_fd ref consumption & FIFO alignment */
                        for (int s = 0; s < 2; s++) {
                            struct xplayer_info_u xi;
                            memset(&xi, 0, sizeof(xi));
                            ssize_t nr = read(xfd, &xi, sizeof(xi));
                            if (nr != (ssize_t)sizeof(xi) || xi.type != 0 || xi.slice_index != s ||
                                xi.offset != s * 64 || xi.length != 64 || xi.pts != (1000 + s) || xi.fd < 0) {
                                printf("[QEMU_K6_ERR] xplayer e2e read(%d) bad nr=%zd type=%d idx=%d off=%d len=%d pts=%lld fd=%d\n",
                                       s, nr, xi.type, xi.slice_index, xi.offset, xi.length, (long long)xi.pts, xi.fd);
                                e2e_ok = 0;
                            }
                            if (xi.fd >= 0)
                                close(xi.fd);
                        }
                        /* Leave 23 slices unread -> SLICE_DEINIT must drain & dma_buf_put all 23 */
                        if (ioctl(xfd, XPLAYER_SLICE_DEINIT, 0UL) != 0) {
                            printf("[QEMU_K6_ERR] xplayer e2e SLICE_DEINIT failed errno=%d\n", errno);
                            e2e_ok = 0;
                        }
                        close(xfd);
                        xfd = -1;
                        usleep(30000);
                        /* rmmod fails with EAGAIN if ANY of the 26 dma_bufs leaked (owner=THIS_MODULE) */
                        if (rmmod_clean("xring_k6_live_probe") != 0) {
                            printf("[QEMU_K6_ERR] xplayer e2e rmmod live_probe failed (dma_buf ref leak!)\n");
                            e2e_ok = 0;
                        }
                    }
                    if (xfd >= 0)
                        close(xfd);

                    /* Live -EMFILE (RLIMIT_NOFILE exhaustion) dma_buf_fd failure -> 0 leak */
                    if (e2e_ok) {
                        int efd = open("/dev/xplayer", O_RDWR | O_NONBLOCK | O_CLOEXEC);
                        if (efd < 0 || ioctl(efd, XPLAYER_SLICE_INIT, (unsigned long)XPLAYER_FLAG_SOURCE) != 0 ||
                            insmod_params("/kmod/xring_k6_live_probe.ko", "xplayer_inject=2") != 0) {
                            printf("[QEMU_K6_ERR] xplayer EMFILE setup failed\n");
                            e2e_ok = 0;
                        } else {
                            struct rlimit rl_orig, rl_low;
                            getrlimit(RLIMIT_NOFILE, &rl_orig);
                            rl_low.rlim_cur = 16;
                            rl_low.rlim_max = rl_orig.rlim_max;
                            setrlimit(RLIMIT_NOFILE, &rl_low);
                            int dummies[32], nd = 0;
                            while (nd < 32) {
                                int d = dup(efd);
                                if (d < 0)
                                    break;
                                dummies[nd++] = d;
                            }
                            struct xplayer_info_u xi;
                            memset(&xi, 0, sizeof(xi));
                            errno = 0;
                            ssize_t r0 = read(efd, &xi, sizeof(xi));
                            int e0 = errno;
                            for (int i = 0; i < nd; i++)
                                close(dummies[i]);
                            setrlimit(RLIMIT_NOFILE, &rl_orig);
                            if (r0 != -1 || e0 != EMFILE) {
                                printf("[QEMU_K6_ERR] xplayer EMFILE expected -1/EMFILE, got r0=%zd err=%d\n", r0, e0);
                                e2e_ok = 0;
                            }
                            memset(&xi, 0, sizeof(xi));
                            ssize_t r1 = read(efd, &xi, sizeof(xi));
                            if (r1 != (ssize_t)sizeof(xi) || xi.slice_index != 1 || xi.fd < 0) {
                                printf("[QEMU_K6_ERR] xplayer post-EMFILE read failed r1=%zd idx=%d fd=%d\n",
                                       r1, xi.slice_index, xi.fd);
                                e2e_ok = 0;
                            }
                            if (xi.fd >= 0)
                                close(xi.fd);
                            (void)ioctl(efd, XPLAYER_SLICE_DEINIT, 0UL);
                            close(efd);
                            efd = -1;
                            usleep(30000);
                            if (rmmod_clean("xring_k6_live_probe") != 0) {
                                printf("[QEMU_K6_ERR] xplayer EMFILE rmmod live_probe failed (dma_buf ref leak!)\n");
                                e2e_ok = 0;
                            }
                        }
                        if (efd >= 0)
                            close(efd);
                    }

                    /* Live 2-thread concurrent blocking readers -> 1 slice -> no spurious EOF */
                    if (e2e_ok) {
                        int bfd = open("/dev/xplayer", O_RDWR | O_CLOEXEC);
                        if (bfd < 0 || ioctl(bfd, XPLAYER_SLICE_INIT, (unsigned long)XPLAYER_FLAG_SOURCE) != 0) {
                            printf("[QEMU_K6_ERR] xplayer 2-reader setup failed\n");
                            e2e_ok = 0;
                        } else {
                            pthread_t t1, t2;
                            struct xplayer_rd_ctx c1 = { .fd = bfd }, c2 = { .fd = bfd };
                            pthread_create(&t1, NULL, xplayer_blocking_reader_fn, &c1);
                            pthread_create(&t2, NULL, xplayer_blocking_reader_fn, &c2);
                            usleep(50000);
                            if (insmod_params("/kmod/xring_k6_live_probe.ko", "xplayer_inject=1") != 0) {
                                printf("[QEMU_K6_ERR] xplayer 2-reader inject failed\n");
                                e2e_ok = 0;
                            } else {
                                usleep(50000);
                                int got32 = (c1.done && c1.rc == (ssize_t)sizeof(c1.xi)) +
                                            (c2.done && c2.rc == (ssize_t)sizeof(c2.xi));
                                int still_wait = (!c1.done) + (!c2.done);
                                if (got32 != 1 || still_wait != 1) {
                                    printf("[QEMU_K6_ERR] xplayer 2-reader spurious EOF: got32=%d wait=%d c1=(%d,%zd) c2=(%d,%zd)\n",
                                           got32, still_wait, c1.done, c1.rc, c2.done, c2.rc);
                                    e2e_ok = 0;
                                }
                            }
                            (void)ioctl(bfd, XPLAYER_SLICE_DEINIT, 0UL);
                            pthread_join(t1, NULL);
                            pthread_join(t2, NULL);
                            if (c1.rc == (ssize_t)sizeof(c1.xi) && c1.xi.fd >= 0)
                                close(c1.xi.fd);
                            if (c2.rc == (ssize_t)sizeof(c2.xi) && c2.xi.fd >= 0)
                                close(c2.xi.fd);
                            close(bfd);
                            bfd = -1;
                            usleep(30000);
                            if (rmmod_clean("xring_k6_live_probe") != 0) {
                                printf("[QEMU_K6_ERR] xplayer 2-reader rmmod live_probe failed\n");
                                e2e_ok = 0;
                            }
                        }
                        if (bfd >= 0)
                            close(bfd);
                    }

                    /* Live sysfs unbind while blocking reader & open fd active -> 0 KASAN UAF + -ENODEV reinit */
                    if (e2e_ok) {
                        int uxfd = open("/dev/xplayer", O_RDWR | O_CLOEXEC);
                        if (uxfd < 0 || ioctl(uxfd, XPLAYER_SLICE_INIT, (unsigned long)XPLAYER_FLAG_SOURCE) != 0) {
                            printf("[QEMU_K6_ERR] xplayer unbind setup failed\n");
                            e2e_ok = 0;
                        } else {
                            pthread_t tu;
                            struct xplayer_rd_ctx cu = { .fd = uxfd };
                            pthread_create(&tu, NULL, xplayer_blocking_reader_fn, &cu);
                            usleep(50000);
                            if (sysfs_write_str("/sys/bus/platform/drivers/xplayer/unbind", "xplayer") < 0) {
                                printf("[QEMU_K6_ERR] xplayer sysfs unbind write failed\n");
                                e2e_ok = 0;
                            }
                            pthread_join(tu, NULL);
                            if (cu.rc != 0) {
                                printf("[QEMU_K6_ERR] xplayer unbind woken reader expected 0, got %zd err=%d\n",
                                       cu.rc, cu.err);
                                e2e_ok = 0;
                            }
                            errno = 0;
                            if (ioctl(uxfd, XPLAYER_SLICE_INIT,
                                      (unsigned long)(XPLAYER_FLAG_SOURCE | XPLAYER_FLAG_SINK | XPLAYER_FLAG_EVENT)) != -1 ||
                                errno != ENODEV) {
                                printf("[QEMU_K6_ERR] xplayer post-unbind SLICE_INIT expected -ENODEV, errno=%d\n", errno);
                                e2e_ok = 0;
                            }
                            close(uxfd);
                            if (sysfs_write_str("/sys/bus/platform/drivers/xplayer/bind", "xplayer") < 0) {
                                printf("[QEMU_K6_ERR] xplayer sysfs rebind failed\n");
                                e2e_ok = 0;
                            }
                        }
                    }
                    xplayer_dmabuf_ok = e2e_ok;
                }
                (void)unlink("/dev/xplayer");
            }
            if (unload_all_k6() != 0)
                stress_ok = 0;
        }
    }
    if (mock_ok)
        (void)rmmod_clean("xring_k6_dep_mock");
    printf("[K6_LIVE_IOCTL] ok=%d\n", ioctl_ok);
    printf("[K6_LIVE_PROBE] ok=%d\n", live_probe_ok);
    printf("[K6_XPLAYER_DMABUF] ok=%d\n", xplayer_dmabuf_ok);

    /* 5. Inspect kernel ring buffer */
    int klog_ok = 0, oops = 0, bugs = 0, warns = 0, cfi = 0, kasan = 0;
    int kunit_k2 = 0, kunit_k3 = 0, kunit_k4 = 0, kunit_k5 = 0, kunit_k6 = 0;
    int ksz = klogctl(10, NULL, 0);
    if (ksz < 1048576) ksz = 1048576;
    char *kbuf = calloc(1, (size_t)ksz + 16);
    if (kbuf) {
        int n = klogctl(3, kbuf, ksz);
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
            int t66 = count_substr(kbuf, "pass:6 fail:0 skip:0 total:6");
            int t77 = count_substr(kbuf, "pass:7 fail:0 skip:0 total:7");
            if (!has_not_ok && t55 >= 2 && t66 >= 2 && t77 >= 1) {
                kunit_k2 = (strstr(kbuf, "ok 1 xring_o1_core_contracts") != NULL);
                kunit_k3 = (strstr(kbuf, "ok 1 xring_k3_batch_contracts") != NULL);
                kunit_k4 = (strstr(kbuf, "ok 1 xring_k4_batch") != NULL);
                kunit_k5 = (strstr(kbuf, "ok 1 xring_k5_logic") != NULL);
                kunit_k6 = (strstr(kbuf, "ok 1 xring_k6_logic") != NULL);
            }
            if (!strstr(kbuf, "K6_LIVE_PROBE_PASS"))
                live_probe_ok = 0;
            if (!strstr(kbuf, "K6_XPLAYER_INJECT_PASS"))
                xplayer_dmabuf_ok = 0;
        }
        free(kbuf);
    }

    if (uts_ok && klog_ok && oops == 0 && bugs == 0 && warns == 0 && cfi == 0 && kasan == 0 &&
        kunit_load_ok && kunit_k2 && kunit_k3 && kunit_k4 && kunit_k5 && kunit_k6 &&
        stress_ok && nodes_ok && ioctl_ok && live_probe_ok && xplayer_dmabuf_ok) {
        printf("QEMU_K6_LIVE_GATE: uts=6.18.32-4k kunit=29/29 real_mods=15 cycles=20 "
               "nodes=PASS ioctl=PASS live_probe=PASS xplayer_dmabuf=PASS oops=0 bug=0 warn=0 cfi=0 kasan=0 result=ALL_PASS\n");
    } else {
        printf("QEMU_K6_LIVE_GATE: uts=%d klog=%d oops=%d bug=%d warn=%d cfi=%d kasan=%d "
               "kunit_ld=%d k2=%d k3=%d k4=%d k5=%d k6=%d stress=%d nodes=%d ioctl=%d live_probe=%d xplayer_dmabuf=%d result=FAIL\n",
               uts_ok, klog_ok, oops, bugs, warns, cfi, kasan,
               kunit_load_ok, kunit_k2, kunit_k3, kunit_k4, kunit_k5, kunit_k6,
               stress_ok, nodes_ok, ioctl_ok, live_probe_ok, xplayer_dmabuf_ok);
    }
    poweroff_clean();
    return 0;
}
"""

K6_KO_LIST = (
    "shub_boot_prepare.ko",
    "xr_firq.ko",
    "shub_app_router.ko",
    "shub_sensor.ko",
    "redriver.ko",
    "ps5169.ko",
    "xring_usb_repeater.ko",
    "xring_usb.ko",
    "xrse.ko",
    "npu_freq_drv.ko",
    "xring-hpc.ko",
    "xring-drm.ko",
    "xring-ade.ko",
    "mi_thermal_interface.ko",
    "mi_compat_stub.ko",
)


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 4-core SMP QEMU 6.18.32-4k live K-6 gate.")
    ap.add_argument("--image", required=True)
    ap.add_argument("--ko-dir", required=True)
    ap.add_argument("--test-ko-dir", required=True)
    ap.add_argument("--kunit-ko", required=True)
    ap.add_argument("--bionic-cc", required=True)
    ap.add_argument("--qemu-bin-dir", default="")
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--log-file", required=True)
    args = ap.parse_args()

    work = Path(args.work_dir).expanduser().resolve()
    if str(work).startswith(("/tmp/", "/dev/shm/")) or str(work) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing RAM disk (/tmp or /dev/shm).")
    work.mkdir(parents=True, exist_ok=True)
    ko_dir = Path(args.ko_dir).expanduser().resolve()
    tko_dir = Path(args.test_ko_dir).expanduser().resolve()
    log_file = Path(args.log_file).expanduser().resolve()
    log_file.parent.mkdir(parents=True, exist_ok=True)
    bionic_cc = Path(args.bionic_cc).expanduser().resolve()

    init_c = work / "qemu_k6_init.c"
    init_bin = work / "qemu_k6_init"
    init_c.write_text(QEMU_K6_INIT_C, encoding="utf-8")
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

    ql_dir = tko_dir / "qemu_linked"
    mod_src_dir = ql_dir if (ql_dir.is_dir() and (ql_dir / "xring-drm.ko").is_file()) else ko_dir
    print(f"[INFO] QEMU K-6 module source: {mod_src_dir.name} ({'mock-CRC-linked' if mod_src_dir == ql_dir else 'unmodified-prod'})")

    for name in K6_KO_LIST:
        src = mod_src_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing required module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)

    for name in (
        "xring_o1_kunit_suite.ko", "xring_k3_kunit_suite.ko",
        "xring_k4_kunit_suite.ko", "xring_k5_kunit_suite.ko",
        "xring_k6_kunit_suite.ko",
        "xring_k6_dep_mock.ko", "xring_k6_live_probe.ko",
    ):
        src = tko_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing required test module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)

    shutil.copy2(Path(args.kunit_ko).expanduser().resolve(), rfs / "kmod/kunit.ko")

    cpio_path = work / "initramfs_k6.cpio"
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
        "-append", "earlycon=pl011,0x09000000 console=ttyAMA0 loglevel=7 log_buf_len=4M kunit.enable=1 rdinit=/init",
    ], env=qenv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", timeout=240)
    log_file.write_text(qproc.stdout, encoding="utf-8")

    for ln in qproc.stdout.splitlines():
        if any(t in ln for t in (
            "[K6_UTS]", "[K6_KUNIT]", "[K6_NODES]", "[K6_REAL_STRESS]",
            "[K6_LIVE_IOCTL]", "[K6_LIVE_PROBE]", "[K6_XPLAYER_DMABUF]",
            "K6_LIVE_PROBE_PASS", "K6_LIVE_PROBE_FAIL", "K6_LIVE_PROBE_SUMMARY",
            "K6_XPLAYER_INJECT_PASS", "K6_XPLAYER_INJECT_FAIL", "K6_LIVE_PROBE_LEAK",
            "xring_o1_core_contracts", "xring_k3_batch_contracts",
            "xring_k4_batch", "xring_k5_logic", "xring_k6_logic",
            "# Totals:", "QEMU_K6_LIVE_GATE", "[QEMU_K6_ERR]",
        )):
            print(ln)

    fatal_markers = (
        "Internal error: Oops", "Unable to handle kernel", "CFI failure",
        "kernel BUG at", "BUG: KASAN:", "Kernel panic -", "WARNING: CPU:",
    )
    fatal_hits = [ln for ln in qproc.stdout.splitlines() if any(m in ln for m in fatal_markers)]
    if fatal_hits:
        print("\n".join(fatal_hits[:20]), file=sys.stderr)
        raise SystemExit(f"QEMU K-6 gate FAILED: {len(fatal_hits)} kernel fault/warn line(s)!")

    expect = (
        "QEMU_K6_LIVE_GATE: uts=6.18.32-4k kunit=29/29 real_mods=15 cycles=20 "
        "nodes=PASS ioctl=PASS live_probe=PASS xplayer_dmabuf=PASS oops=0 bug=0 warn=0 cfi=0 kasan=0 result=ALL_PASS"
    )
    if qproc.returncode != 0 or expect not in qproc.stdout:
        print("\n".join(qproc.stdout.splitlines()[-40:]), file=sys.stderr)
        raise SystemExit("QEMU K-6 live gate FAILED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
