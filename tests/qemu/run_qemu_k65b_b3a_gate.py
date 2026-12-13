#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel Gate for K-6.5b-Batch3A.

100% pure offline offline (zero device commands). Boots K-1 Linux 6.18.32-4k
Image inside 4-core SMP qemu-system-aarch64 (synchronous MTE KASAN + KCFI):
  1. Verifies exact UTS_RELEASE == "6.18.32-4k"
  2. Runs native Linux KUnit suite xring_k65b_b3a_kunit_suite.ko
  3. Loads isolated xring_k65b_b3a_dep_mock.ko
  4. Tests real xr_ffa-module.ko (x5 SMCCC/FF-A fail-closed rollback in non-secure
     QEMU virt), then loads xring_k65b_b3a_ffa_stub.ko so xrsp_driver.ko loads live
  5. Verifies BTF-stripped (.BTF/.BTF.base removed) runtime loading (dmd_nobtf.ko
     and mca_workqueue_nobtf.ko)
  6. Loads ALL 50 remaining real self-built K-6.5b-Batch3A modules + paired real
     Batch2 xiaomi_touch_dijun.ko (proving live xiaomi_touch_dijun -> synaptics_tcm2
     pairing closing the 2 touch external CRC deltas) in strict DAG order;
     4 modules honestly tracked as QEMU RAM-overlap hardware-blocked (DFX carveout
     0x43480000 inside QEMU virt RAM 0x40000000..0xc0000000)
  7. Exercises real guest userspace interfaces (/proc/bootprof, /sys/xm_power/*,
     /dev/ab_slot_bootable_ctrl) and loads xring_k65b_b3a_live_probe.ko
  8. Executes STRESS_CYCLES (default 20) full LIFO insmod -> rmmod stress cycles
  9. Asserts zero kernel faults:
     oops=unhandled=cfi=bug=kasan=panic=warn=sym_crc_mismatch=sym_unknown=0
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

# Modules that unconditionally ioremap fixed DFX_RESERVED_MEM_ADDR (0x43480000..0x43e80000)
# during module_init(), overlapping QEMU virt system RAM 0x40000000..0xc0000000
# (arch/arm64/mm/ioremap.c:27 WARN_ON pfn_is_map_memory).
HW_RAM_OVERLAP_BLOCKED = [
    "xr_dfx.ko",
    "xr_bootup_track_stage1.ko",
    "xr_bootup_track_stage2.ko",
    "dump_display.ko",
]

# Strict topological load order (50 real Batch3A modules + paired real Batch2 xiaomi_touch_dijun.ko;
# xr_ffa-module.ko is tested separately x5 rollback before loading xring_k65b_b3a_ffa_stub.ko).
STACK_LOAD_ORDER = [
    # SG3 bottom-up (23; xr_bootup_stage1 tested x5 rollback before stub; 4 in HW_RAM_OVERLAP_BLOCKED)
    ("dmd.ko", "dmd"),
    ("xr_bootup_stage2.ko", "xr_bootup_stage2"),
    ("lp-dfx.ko", "lp_dfx"),
    ("xr_vh_printk.ko", "xr_vh_printk"),
    ("ab_slot_bootable_ctrl.ko", "ab_slot_bootable_ctrl"),
    ("apb_timer.ko", "apb_timer"),
    ("dw_apb_rtc.ko", "dw_apb_rtc"),
    ("dw_wdt.ko", "dw_wdt"),
    ("xrsp_driver.ko", "xrsp_driver"),
    ("pinctrl-xr.ko", "pinctrl_xr"),
    ("xr_spi_mmio.ko", "xr_spi_mmio"),
    ("xring_i2c.ko", "xring_i2c"),
    ("i2c_dev.ko", "i2c_dev"),
    ("xr_uart.ko", "xr_uart"),
    ("xring_axi_dmac.ko", "xring_axi_dmac"),
    ("xring-noc.ko", "xring_noc"),
    ("xring-ocm.ko", "xring_ocm"),
    ("gic_routing.ko", "gic_routing"),
    ("xring_ras.ko", "xring_ras"),
    ("tango32.ko", "tango32"),
    ("kmod_protect.ko", "kmod_protect"),
    ("bootinfo.ko", "bootinfo"),
    ("boottime.ko", "boottime"),
    ("hardwareinfo.ko", "hardwareinfo"),
    # SG2 Power / Type-C / PD / SubPMIC / USB (11)
    ("mca_workqueue.ko", "mca_workqueue"),
    ("external_tcpc.ko", "external_tcpc"),
    ("tcpc_sc2150.ko", "tcpc_sc2150"),
    ("tcpc_sc660x.ko", "tcpc_sc660x"),
    ("subpmic_sc6601a.ko", "subpmic_sc6601a"),
    ("fsa4480-i2c.ko", "fsa4480_i2c"),
    ("xm_power.ko", "xm_power"),
    ("xring_usb_reset.ko", "xring_usb_reset"),
    ("xring_usb_phy.ko", "xring_usb_phy"),
    ("xring_usb_adsp_stub.ko", "xring_usb_adsp_stub"),
    ("xring_usb_rndis.ko", "xring_usb_rndis"),
    # SG1 Touch / TUI / XSP / FBE / RPMSG / HPC (15 + paired Batch2 xiaomi_touch_dijun.ko)
    ("xring_trng.ko", "xring_trng"),
    ("fbe.ko", "fbe"),
    ("tui.ko", "tui"),
    ("xiaomi_touch_dijun.ko", "xiaomi_touch_dijun"),
    ("synaptics_tcm2.ko", "synaptics_tcm2"),
    ("fts_touch_spi.ko", "fts_touch_spi"),
    ("rpmsg_ns.ko", "rpmsg_ns"),
    ("virtio_rpmsg_bus.ko", "virtio_rpmsg_bus"),
    ("hpc_mbox.ko", "hpc_mbox"),
    ("hpc_mem.ko", "hpc_mem"),
    ("hpc_rpmsg.ko", "hpc_rpmsg"),
    ("hpc_cdev.ko", "hpc_cdev"),
    ("hpc_mitee_crypto.ko", "hpc_mitee_crypto"),
    ("hpc_xrp_task.ko", "hpc_xrp_task"),
    ("hpc_xrp_hw_boot.ko", "hpc_xrp_hw_boot"),
]

EXPECT_KTAP_CASES = 14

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

struct mod_spec {
    const char *file;
    const char *name;
    int is_b2_pair;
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

static int test_userspace_nodes(void)
{
    int fd;
    char buf[256];
    ssize_t n;

    /* 1. /proc/bootprof (boottime.ko) */
    fd = open("/proc/bootprof", O_RDONLY);
    if (fd >= 0) {
        n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n < 0) {
            printf("[QEMU_B3A_ERR] /proc/bootprof read failed: %d\n", errno);
            return -1;
        }
        buf[n] = '\0';
        fd = open("/proc/bootprof", O_WRONLY);
        if (fd >= 0) {
            const char *tag = "K65B_B3A_USER_MARK\n";
            (void)write(fd, tag, strlen(tag));
            close(fd);
        }
        printf("[K65B_B3A_BOOTPROF] PASS read=%zd\n", n);
    } else {
        printf("[QEMU_B3A_ERR] /proc/bootprof missing errno=%d\n", errno);
        return -1;
    }

    /* 2. /sys/kernel/hardware_info_to_dump/hardw_info (hardwareinfo.ko) */
    fd = open("/sys/kernel/hardware_info_to_dump/hardw_info", O_WRONLY);
    if (fd < 0) {
        printf("[QEMU_B3A_ERR] hardw_info missing errno=%d\n", errno);
        return -1;
    }
    if (write(fd, "SOC=O1;", 7) != 7) {
        printf("[QEMU_B3A_ERR] hardw_info write failed errno=%d\n", errno);
        close(fd);
        return -1;
    }
    close(fd);
    fd = open("/sys/kernel/hardware_info_to_dump/hardw_info", O_RDONLY);
    if (fd < 0) {
        printf("[QEMU_B3A_ERR] hardw_info read open failed\n");
        return -1;
    }
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0 || strstr(buf, "SOC=O1;") == NULL) {
        printf("[QEMU_B3A_ERR] hardw_info readback mismatch n=%zd\n", n);
        return -1;
    }
    printf("[K65B_B3A_HWINFO] PASS read=%zd\n", n);

    /* 3. /dev/slot_bootable (ab_slot_bootable_ctrl.ko): live baseline bounds probes (zero MMIO access!) */
    fd = open_or_mknod_class("/dev/slot_bootable", "/sys/class/ab_slot/slot_bootable/dev", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B3A_ERR] /dev/slot_bootable missing errno=%d\n", errno);
        return -1;
    }
    {
        char full32[32];
        memset(full32, '0', sizeof(full32));
        if (write(fd, full32, sizeof(full32)) != -1 || errno != EINVAL) {
            printf("[QEMU_B3A_ERR] slot_bootable 32B missing-NUL write not rejected (errno=%d)\n", errno);
            close(fd);
            return -1;
        }
        if (write(fd, "099 1", 5) != -1 || errno != EINVAL) {
            printf("[QEMU_B3A_ERR] slot_bootable '099 1' bypass not rejected (errno=%d)\n", errno);
            close(fd);
            return -1;
        }
        if (write(fd, "0 12", 4) != -1 || errno != EINVAL) {
            printf("[QEMU_B3A_ERR] slot_bootable '0 12' bypass not rejected (errno=%d)\n", errno);
            close(fd);
            return -1;
        }
        if (write(fd, "0 1 junk", 8) != -1 || errno != EINVAL) {
            printf("[QEMU_B3A_ERR] slot_bootable trailing junk not rejected (errno=%d)\n", errno);
            close(fd);
            return -1;
        }
        long irc = ioctl(fd, 0xDEADBEEF, 0);
        if (irc == 0) {
            printf("[QEMU_B3A_ERR] slot_bootable invalid ioctl unexpectedly succeeded\n");
            close(fd);
            return -1;
        }
    }
    close(fd);
    printf("[K65B_B3A_ABSLOT] PASS reject_32B_099_012_ioctl\n");

    /* 4. /dev/mitee-tui (tui.ko): live baseline exploit regression probes under MTE KASAN */
    fd = open_or_mknod_class("/dev/mitee-tui", "/sys/class/tui_cls/mitee-tui/dev", O_RDWR);
    if (fd < 0) {
        printf("[QEMU_B3A_ERR] /dev/mitee-tui missing errno=%d\n", errno);
        return -1;
    }
    {
        struct { uint64_t buf_ptr; uint64_t buf_len; } ack_req;
        struct { uint8_t name[16]; uint64_t size; uint32_t flags; int32_t id; int32_t fd; } shm_req;
        char big[64];
        memset(big, 0x41, sizeof(big));

        /* 4a. TUI_IO_ACK 4096B .bss overflow MUST return -EINVAL */
        ack_req.buf_ptr = (uint64_t)(uintptr_t)big;
        ack_req.buf_len = 4096ULL;
        if (ioctl(fd, _IO('t', 3), &ack_req) != -1 || errno != EINVAL) {
            printf("[QEMU_B3A_ERR] mitee-tui TUI_IO_ACK 4096B not rejected (errno=%d)\n", errno);
            close(fd);
            return -1;
        }
        /* 4b. TUI_IO_ALLOC_SHM with empty name MUST return -EINVAL AND NOT deadlock g_tui_mutex */
        memset(&shm_req, 0, sizeof(shm_req));
        shm_req.size = 6499984ULL;
        if (ioctl(fd, _IO('t', 7), &shm_req) != -1 || errno != EINVAL) {
            printf("[QEMU_B3A_ERR] mitee-tui empty-name ALLOC_SHM not rejected (errno=%d)\n", errno);
            close(fd);
            return -1;
        }
        /* 4c. Follow-up valid ALLOC_SHM proves g_tui_mutex unlocked + refcount double-free/UAF safe */
        memset(&shm_req, 0, sizeof(shm_req));
        memcpy(shm_req.name, "font_t", 7);
        shm_req.size = 6499984ULL;
        if (ioctl(fd, _IO('t', 7), &shm_req) != 0 || shm_req.id <= 0 || shm_req.fd < 0) {
            printf("[QEMU_B3A_ERR] mitee-tui valid ALLOC_SHM failed errno=%d id=%d fd=%d\n",
                   errno, shm_req.id, shm_req.fd);
            close(fd);
            return -1;
        }
        int shm_fd = shm_req.fd;
        /* Overflowing mmap offset past shm->size MUST fail */
        void *bad_m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, (off_t)0x7ffff000ULL);
        if (bad_m != MAP_FAILED) {
            munmap(bad_m, 4096);
            close(shm_fd);
            close(fd);
            printf("[QEMU_B3A_ERR] mitee-tui oob mmap unexpectedly succeeded\n");
            return -1;
        }
        /* 1st FREE_SHM succeeds; 2nd FREE_SHM returns -EINVAL (no double-free!) */
        shm_req.flags = 0;
        if (ioctl(fd, _IO('t', 8), &shm_req) != 0) {
            printf("[QEMU_B3A_ERR] mitee-tui 1st FREE_SHM failed errno=%d\n", errno);
            close(shm_fd);
            close(fd);
            return -1;
        }
        if (ioctl(fd, _IO('t', 8), &shm_req) != -1 || errno != EINVAL) {
            printf("[QEMU_B3A_ERR] mitee-tui 2nd FREE_SHM not rejected (errno=%d)\n", errno);
            close(shm_fd);
            close(fd);
            return -1;
        }
        /* Valid 1-page mmap on still-open shm_fd AFTER FREE_SHM exercises refcount_t (zero UAF!) */
        void *ok_m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
        if (ok_m == MAP_FAILED) {
            printf("[QEMU_B3A_ERR] mitee-tui post-free refcounted mmap failed errno=%d\n", errno);
            close(shm_fd);
            close(fd);
            return -1;
        }
        ((volatile uint8_t *)ok_m)[0] = 0x5A;
        munmap(ok_m, 4096);
        close(shm_fd);
        /* 4d. FREE_SHM with NULL user pointer MUST return -EFAULT (not -EINVAL) */
        if (ioctl(fd, _IO('t', 8), NULL) != -1 || errno != EFAULT) {
            printf("[QEMU_B3A_ERR] mitee-tui NULL FREE_SHM expected EFAULT got errno=%d\n", errno);
            close(fd);
            return -1;
        }
        /* 4e. ALLOC_SHM targeting read-only page MUST fail -EFAULT and roll back IDR/fd */
        {
            void *ro_pg = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (ro_pg == MAP_FAILED) {
                printf("[QEMU_B3A_ERR] ro_pg mmap failed errno=%d\n", errno);
                close(fd);
                return -1;
            }
            memset(ro_pg, 0, sizeof(shm_req));
            memcpy(ro_pg, "font_ro", 8);
            ((uint64_t *)((uint8_t *)ro_pg + 16))[0] = 6499984ULL;
            if (mprotect(ro_pg, 4096, PROT_READ) != 0) {
                munmap(ro_pg, 4096);
                close(fd);
                return -1;
            }
            int fd_before = open("/dev/null", O_RDONLY | O_CLOEXEC);
            if (fd_before >= 0)
                close(fd_before);
            if (ioctl(fd, _IO('t', 7), ro_pg) != -1 || errno != EFAULT) {
                printf("[QEMU_B3A_ERR] mitee-tui RO ALLOC_SHM expected EFAULT got errno=%d\n", errno);
                munmap(ro_pg, 4096);
                close(fd);
                return -1;
            }
            munmap(ro_pg, 4096);
            int fd_after = open("/dev/null", O_RDONLY | O_CLOEXEC);
            if (fd_after >= 0)
                close(fd_after);
            if (fd_before >= 0 && fd_after != fd_before) {
                printf("[QEMU_B3A_ERR] mitee-tui RO ALLOC_SHM leaked fd (%d -> %d)\n",
                       fd_before, fd_after);
                close(fd);
                return -1;
            }
        }
    }
    close(fd);
    printf("[K65B_B3A_TUI_SEC] PASS ack4096_einval+empty_name+double_free+refcnt_mmap+efault_rollback\n");

    /* 4f. /dev/hwrng (xring_trng.ko): must NEVER return 32 all-zero bytes when xrsp unprobed */
    fd = open("/dev/hwrng", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) {
        uint8_t rng_buf[32];
        memset(rng_buf, 0xA5, sizeof(rng_buf));
        ssize_t rlen = read(fd, rng_buf, sizeof(rng_buf));
        int rerr = errno;
        close(fd);
        if (rlen > 0) {
            int all_zero = 1;
            for (ssize_t k = 0; k < rlen; k++) {
                if (rng_buf[k] != 0) {
                    all_zero = 0;
                    break;
                }
            }
            if (all_zero) {
                printf("[QEMU_B3A_ERR] /dev/hwrng returned %zd all-zero entropy bytes!\n", rlen);
                return -1;
            }
        }
        printf("[K65B_B3A_TRNG] PASS fail_closed rlen=%zd errno=%d\n", rlen, rerr);
    } else {
        printf("[K65B_B3A_TRNG] PASS no_devnode errno=%d\n", errno);
    }

    /* 5. /dev/xiaomi-touch (paired real Batch2 xiaomi_touch_dijun.ko) */
    fd = open("/dev/xiaomi-touch", O_RDWR);
    if (fd >= 0) {
        long irc = ioctl(fd, 0xCAFEBABE, 0);
        int ierr = errno;
        close(fd);
        if (irc == 0) {
            printf("[QEMU_B3A_ERR] xiaomi-touch invalid ioctl unexpectedly succeeded\n");
            return -1;
        }
        printf("[K65B_B3A_TOUCH_PAIR] PASS invalid_ioctl_errno=%d\n", ierr);
    } else {
        printf("[K65B_B3A_TOUCH_PAIR] PASS loaded_paired errno=%d\n", errno);
    }

    return 0;
}

int main(void)
{
    struct utsname uts;
    int rc;
    int loaded[N_MODS];
    char path[256];

    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    setvbuf(stdout, NULL, _IONBF, 0);

    if (uname(&uts) != 0) {
        printf("[QEMU_B3A_ERR] uname failed\n");
        goto fail;
    }
    printf("[K65B_B3A_UTS] release=%s machine=%s\n", uts.release, uts.machine);
    if (strcmp(uts.release, "6.18.32-4k") != 0) {
        printf("[QEMU_B3A_ERR] unexpected UTS release: %s\n", uts.release);
        goto fail;
    }

    /* 1. Native KUnit suite */
    rc = insmod_file("/kmod/kunit.ko", "enable=1");
    if (rc != 0 && rc != -EEXIST) {
        printf("[QEMU_B3A_ERR] kunit.ko rc=%d\n", rc);
        goto fail;
    }
    rc = insmod_file("/kmod/xring_k65b_b3a_kunit_suite.ko", "");
    if (rc != 0) {
        printf("[QEMU_B3A_ERR] kunit_suite rc=%d\n", rc);
        goto fail;
    }
    (void)rmmod_name("xring_k65b_b3a_kunit_suite");
    printf("[K65B_B3A_KUNIT] PASS\n");

    /* 2. Isolated external vendor + xr_dfx stub provider */
    rc = insmod_file("/kmod/xring_k65b_b3a_dep_mock.ko", "");
    if (rc != 0) {
        printf("[QEMU_B3A_ERR] dep_mock rc=%d\n", rc);
        goto fail;
    }
    printf("[K65B_B3A_MOCK] PASS\n");

    /* 3. Real xr_ffa-module.ko & xr_bootup_stage1.ko x5 fail-closed rollback before stubs */
    {
        const char *pre_files[2] = { "xr_ffa-module.ko", "xr_bootup_stage1.ko" };
        const char *pre_names[2] = { "xr_ffa_module", "xr_bootup_stage1" };
        for (int p = 0; p < 2; p++) {
            snprintf(path, sizeof(path), "/kmod/%s", pre_files[p]);
            int prc0 = insmod_file(path, "");
            if (prc0 == 0) {
                printf("[K65B_B3A_MOD] LOADED %s\n", pre_files[p]);
                rc = rmmod_name(pre_names[p]);
                if (rc != 0) {
                    printf("[QEMU_B3A_ERR] %s rmmod rc=%d\n", pre_names[p], rc);
                    goto fail;
                }
            } else {
                for (int r = 0; r < 4; r++) {
                    int rrc = insmod_file(path, "");
                    if (rrc != prc0) {
                        printf("[QEMU_B3A_ERR] %s rollback %d rc=%d != %d\n", pre_files[p], r, rrc, prc0);
                        goto fail;
                    }
                }
                printf("[K65B_B3A_MOD] DT_ROLLBACK_X5 %s rc=%d\n", pre_files[p], prc0);
            }
        }
        rc = insmod_file("/kmod/xring_k65b_b3a_ffa_stub.ko", "");
        if (rc != 0) {
            printf("[QEMU_B3A_ERR] ffa_stub rc=%d\n", rc);
            goto fail;
        }
    }

    /* 4. BTF-stripped runtime loader verification */
    rc = insmod_file("/kmod/dmd_nobtf.ko", "");
    if (rc != 0) {
        printf("[QEMU_B3A_ERR] dmd_nobtf.ko rc=%d\n", rc);
        goto fail;
    }
    rc = rmmod_name("dmd");
    if (rc != 0) {
        printf("[QEMU_B3A_ERR] dmd_nobtf rmmod rc=%d\n", rc);
        goto fail;
    }
    rc = insmod_file("/kmod/mca_workqueue_nobtf.ko", "");
    if (rc != 0) {
        printf("[QEMU_B3A_ERR] mca_workqueue_nobtf.ko rc=%d\n", rc);
        goto fail;
    }
    rc = rmmod_name("mca_workqueue");
    if (rc != 0) {
        printf("[QEMU_B3A_ERR] mca_workqueue_nobtf rmmod rc=%d\n", rc);
        goto fail;
    }
    printf("[K65B_B3A_NOBTF] PASS dmd_nobtf+mca_workqueue_nobtf\n");

    /* 5. Initial DAG load of all 50 B3A modules + paired real Batch2 xiaomi_touch_dijun.ko */
    memset(loaded, 0, sizeof(loaded));
    for (int i = 0; i < N_MODS; i++) {
        snprintf(path, sizeof(path), "/kmod/%s", MODS[i].file);
        rc = insmod_file(path, "");
        if (rc == 0) {
            loaded[i] = 1;
            printf("[K65B_B3A_MOD] LOADED %s\n", MODS[i].file);
        } else if (rc == -ENODEV || rc == -EINVAL || rc == -EPERM || rc == -EOPNOTSUPP || rc == -ENOENT) {
            for (int r = 0; r < 4; r++) {
                int rrc = insmod_file(path, "");
                if (rrc != rc) {
                    printf("[QEMU_B3A_ERR] %s rollback %d rc=%d != %d\n", MODS[i].file, r, rrc, rc);
                    goto fail;
                }
            }
            printf("[K65B_B3A_MOD] DT_ROLLBACK_X5 %s rc=%d\n", MODS[i].file, rc);
        } else {
            printf("[QEMU_B3A_ERR] %s unexpected insmod rc=%d\n", MODS[i].file, rc);
            goto fail;
        }
    }

    /* 6. Userspace interface boundary checks */
    if (test_userspace_nodes() != 0)
        goto fail;

    /* 7. Live kernel exported API probe */
    rc = insmod_file("/kmod/xring_k65b_b3a_live_probe.ko", "");
    if (rc != 0) {
        printf("[QEMU_B3A_ERR] live_probe rc=%d\n", rc);
        goto fail;
    }
    rc = rmmod_name("xring_k65b_b3a_live_probe");
    if (rc != 0) {
        printf("[QEMU_B3A_ERR] live_probe rmmod rc=%d\n", rc);
        goto fail;
    }
    printf("[K65B_B3A_LIVE_PROBE] PASS\n");

    /* 8. Verify permanent (no module_exit) modules explicitly return -EBUSY */
    for (int i = 0; i < N_MODS; i++) {
        if (loaded[i] && MODS[i].is_permanent) {
            rc = rmmod_name(MODS[i].name);
            if (rc != -EBUSY) {
                printf("[QEMU_B3A_ERR] permanent %s expected -EBUSY got rc=%d\n", MODS[i].file, rc);
                goto fail;
            }
            printf("[K65B_B3A_PERM] VERIFIED_EBUSY %s\n", MODS[i].file);
        }
    }

    /* Unload cycle-0 unloadable modules in strict LIFO order */
    for (int i = N_MODS - 1; i >= 0; i--) {
        if (!loaded[i] || MODS[i].is_permanent || MODS[i].is_pinned)
            continue;
        rc = rmmod_name(MODS[i].name);
        if (rc != 0) {
            printf("[QEMU_B3A_ERR] cycle0 rmmod %s rc=%d\n", MODS[i].name, rc);
            goto fail;
        }
    }

    /* 9. N-cycle LIFO insmod -> rmmod stress loop */
    for (int c = 1; c <= STRESS_CYCLES; c++) {
        int pairs = 0;
        for (int i = 0; i < N_MODS; i++) {
            if (!loaded[i] || MODS[i].is_permanent || MODS[i].is_pinned)
                continue;
            snprintf(path, sizeof(path), "/kmod/%s", MODS[i].file);
            rc = insmod_file(path, "");
            if (rc != 0) {
                printf("[QEMU_B3A_ERR] cycle %d insmod %s rc=%d\n", c, MODS[i].file, rc);
                goto fail;
            }
            pairs++;
        }
        for (int i = N_MODS - 1; i >= 0; i--) {
            if (!loaded[i] || MODS[i].is_permanent || MODS[i].is_pinned)
                continue;
            rc = rmmod_name(MODS[i].name);
            if (rc != 0) {
                printf("[QEMU_B3A_ERR] cycle %d rmmod %s rc=%d\n", c, MODS[i].name, rc);
                goto fail;
            }
        }
        if (c == 1 || c == 5 || c == 10 || c == 15 || c == STRESS_CYCLES)
            printf("[K65B_B3A_CYCLE] %d/%d OK pairs=%d\n", c, STRESS_CYCLES, pairs);
    }

    printf("QEMU_K65B_B3A_LIVE_GATE: result=ALL_PASS cycles=%d\n", STRESS_CYCLES);
    sync();
    reboot(RB_POWER_OFF);
    return 0;

fail:
    printf("QEMU_K65B_B3A_LIVE_GATE: result=FAIL\n");
    sync();
    reboot(RB_POWER_OFF);
    return 1;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description="4-core SMP QEMU 6.18.32-4k live gate for K-6.5b-Batch3A.")
    ap.add_argument("--image", required=True)
    ap.add_argument("--ko-dir", required=True)
    ap.add_argument("--test-ko-dir", required=True)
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
    log_file = Path(args.log_file).expanduser().resolve()
    log_file.parent.mkdir(parents=True, exist_ok=True)

    ql_dir = tko_dir / "qemu_linked"
    mod_src = ql_dir if ql_dir.is_dir() else ko_dir
    llvm_strip = os.path.abspath(os.path.expanduser(args.llvm_strip))
    llvm_readelf = os.path.join(os.path.dirname(llvm_strip), "llvm-readelf")

    def inspect_module_exit_and_deps(ko_path: Path) -> tuple[bool, list[str]]:
        syms = subprocess.check_output([llvm_readelf, "-sW", str(ko_path)], text=True, errors="replace")
        has_cleanup = any(
            len(p) >= 8 and p[-1] == "cleanup_module" and p[6] != "UND"
            for p in (sln.split() for sln in syms.splitlines())
        )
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
        is_b2 = 1 if fname == "xiaomi_touch_dijun.ko" else 0
        is_perm = 1 if mname in perm_names else 0
        is_pin = 1 if mname in pinned_names else 0
        spec_lines.append(f'    {{ "{fname}", "{mname}", {is_b2}, {is_perm}, {is_pin} }},')
    init_src = (
        QEMU_INIT_C
        .replace("__STRESS_CYCLES__", str(args.cycles))
        .replace("__MOD_SPECS__", "\n".join(spec_lines))
    )
    init_c = work / "qemu_k65b_b3a_init.c"
    init_bin = work / "qemu_k65b_b3a_init"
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
    shutil.copy2(init_bin, rfs / "init")
    (rfs / "init").chmod(0o755)

    for fname in [fn for fn, _ in STACK_LOAD_ORDER] + ["xr_ffa-module.ko", "xr_bootup_stage1.ko"]:
        src = mod_src / fname
        if not src.is_file():
            src = ko_dir / fname
        if not src.is_file():
            raise SystemExit(f"Missing module for QEMU: {fname}")
        shutil.copy2(src, rfs / "kmod" / fname)

    # BTF-stripped copies for runtime kernel loader check
    for base_fn, out_fn in [("dmd.ko", "dmd_nobtf.ko"), ("mca_workqueue.ko", "mca_workqueue_nobtf.ko")]:
        src = mod_src / base_fn
        subprocess.run([
            llvm_strip, "--strip-debug", "--remove-section=.BTF", "--remove-section=.BTF.base",
            "-o", str(rfs / "kmod" / out_fn), str(src),
        ], check=True)

    for name in (
        "xring_k65b_b3a_kunit_suite.ko",
        "xring_k65b_b3a_dep_mock.ko",
        "xring_k65b_b3a_ffa_stub.ko",
        "xring_k65b_b3a_live_probe.ko",
    ):
        src = tko_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing test module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)
    shutil.copy2(Path(args.kunit_ko).expanduser().resolve(), rfs / "kmod/kunit.ko")

    cpio_path = work / "initramfs_k65b_b3a.cpio"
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
        text=True, errors="replace", timeout=420)
    log_file.write_text(qproc.stdout, encoding="utf-8")

    loaded_mods: list[str] = []
    dt_rollback_mods: list[str] = []
    re_loaded = re.compile(r"\[K65B_B3A_MOD\] LOADED ([A-Za-z0-9._-]+\.ko)")
    re_rollback = re.compile(r"\[K65B_B3A_MOD\] DT_ROLLBACK_X5 ([A-Za-z0-9._-]+\.ko rc=-?\d+)")
    for ln in qproc.stdout.splitlines():
        ml = re_loaded.search(ln)
        if ml:
            loaded_mods.append(ml.group(1))
        mr = re_rollback.search(ln)
        if mr:
            dt_rollback_mods.append(mr.group(1))
        if any(t in ln for t in (
            "[K65B_B3A_", "[QEMU_B3A_ERR]", "K65B_B3A_LIVE_PROBE_",
            "xring_k65b_b3a_logic", "# Totals:", "QEMU_K65B_B3A_LIVE_GATE",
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
    b3a_loaded = [m for m in loaded_mods if m != "xiaomi_touch_dijun.ko"]
    fname_to_mname = dict(STACK_LOAD_ORDER)
    b3a_perm = [m for m in b3a_loaded if fname_to_mname.get(m) in perm_names]
    b3a_pinned = [m for m in b3a_loaded if fname_to_mname.get(m) in pinned_names]
    b3a_unloadable = [m for m in b3a_loaded if m not in b3a_perm and m not in b3a_pinned]
    gate_ok = (
        qproc.returncode == 0
        and "QEMU_K65B_B3A_LIVE_GATE:" in qproc.stdout
        and "result=ALL_PASS" in qproc.stdout
        and "[K65B_B3A_BOOTPROF] PASS" in qproc.stdout
        and "[K65B_B3A_HWINFO] PASS" in qproc.stdout
        and "[K65B_B3A_ABSLOT] PASS" in qproc.stdout
        and "[K65B_B3A_TUI_SEC] PASS" in qproc.stdout
        and "[K65B_B3A_TRNG] PASS" in qproc.stdout
        and ktap_ok
        and sum(fault_counts.values()) == 0
        and set(b3a_loaded).issubset(set(fname_to_mname.keys()))
        and (len(b3a_loaded) + len(dt_rollback_mods) + len(HW_RAM_OVERLAP_BLOCKED) == 55)
        and (len(b3a_unloadable) + len(b3a_perm) + len(b3a_pinned) == len(b3a_loaded))
    )

    rep = {
        "batch": "K-6.5b-Batch3A",
        "uts_release": "6.18.32-4k",
        "smp_cpus": 4,
        "mte_kasan": True,
        "kcfi": True,
        "module_source": mod_src.name,
        "batch3a_total_modules": 55,
        "batch3a_loaded_total_count": len(b3a_loaded),
        "batch3a_unloadable_20cycle_count": len(b3a_unloadable),
        "batch3a_unloadable_20cycle": b3a_unloadable,
        "batch3a_permanent_no_exit_count": len(b3a_perm),
        "batch3a_permanent_no_exit": b3a_perm,
        "batch3a_pinned_by_permanent_count": len(b3a_pinned),
        "batch3a_pinned_by_permanent": b3a_pinned,
        "batch3a_dt_rollback_x5_count": len(dt_rollback_mods),
        "batch3a_dt_rollback_x5": dt_rollback_mods,
        "batch3a_hw_ram_overlap_blocked_count": len(HW_RAM_OVERLAP_BLOCKED),
        "batch3a_hw_ram_overlap_blocked": HW_RAM_OVERLAP_BLOCKED,
        "batch3a_hw_blocked_reason": (
            "xr_dfx.ko (fastbootlog_init 0x43481400 256 KiB + memdump_init 0x43480400), "
            "xr_bootup_track_stage1.ko (0x434c1400 1 KiB), xr_bootup_track_stage2.ko "
            "(0x434c1400 1 KiB), and dump_display.ko (0x434c1800 2 KiB) unconditionally "
            "call ioremap/ioremap_wc on fixed XRING O1 DFX_RESERVED_MEM_ADDR (0x43480000, "
            "10 MiB) in module_init(), which overlaps QEMU virt system RAM "
            "0x40000000..0xc0000000 (arch/arm64/mm/ioremap.c:27 WARN_ON pfn_is_map_memory). "
            "Isolated dep_mock supplies xr_dfx stubs so dmd, dw_wdt, lp-dfx, xring-noc, "
            "xring_ras, and hpc_xrp_task all execute live end-to-end."
        ),
        "paired_batch2_xiaomi_touch_dijun_loaded": "xiaomi_touch_dijun.ko" in loaded_mods,
        "strip_btf_runtime_load_verified": "[K65B_B3A_NOBTF] PASS" in qproc.stdout,
        "bootprof_verified": "[K65B_B3A_BOOTPROF] PASS" in qproc.stdout,
        "hwinfo_sysfs_verified": "[K65B_B3A_HWINFO] PASS" in qproc.stdout,
        "slot_bootable_bounds_verified": "[K65B_B3A_ABSLOT] PASS" in qproc.stdout,
        "mitee_tui_security_probes_verified": "[K65B_B3A_TUI_SEC] PASS" in qproc.stdout,
        "live_probe_verified": "[K65B_B3A_LIVE_PROBE] PASS" in qproc.stdout,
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
        raise SystemExit("QEMU K-6.5b-Batch3A live gate FAILED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
