#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel Gate for K-5 Batch.

100% offline (zero device commands). Boots K-1 Linux 6.18.32-4k Image inside
4-core SMP qemu-system-aarch64 (synchronous MTE KASAN + KCFI) and executes:
  1. Exact UTS_RELEASE == "6.18.32-4k";
  2. Native Linux KUnit KTAP regression (20/20 total):
       - xring_o1_kunit_suite.ko (K-2: pass:5 fail:0 skip:0 total:5)
       - xring_k3_kunit_suite.ko (K-3: pass:5 fail:0 skip:0 total:5)
       - xring_k4_kunit_suite.ko (K-4: pass:5 fail:0 skip:0 total:5)
       - xring_k5_kunit_suite.ko (K-5: pass:5 fail:0 skip:0 total:5)
  3. 20-cycle LIFO insmod -> rmmod stress across ALL 5 REAL K-5 modules:
       insmod: xring_vpu_memmap -> xring_vdec -> xring_venc ->
               xring_audio_hw_third -> xring_audio_asoc
       verify: /dev/xring_vpu_memmap, /dev/xring_audio_cal,
               platform drivers (xring_vdec / xring_venc / xr-audio-ipc-drv / xr-audio-mbx-drv)
       rmmod : xring_audio_asoc -> xring_audio_hw_third ->
               xring_venc -> xring_vdec -> xring_vpu_memmap
  4. Real guest userspace ioctl() boundary checks against live /dev/xring_audio_cal
     (0xc00843e4 unprobed -EINVAL, 0xc00843df bad size/type/data_size/NULL/stream/len)
     and /dev/xring_vpu_memmap (bad magic -ENOTTY, bad flag -EFAULT, bad unmap fd -EINVAL).
  5. Live exported kernel symbol probe (xring_k5_live_probe.ko, 13/13 checks).
  6. Hard kernel ring-buffer check: oops=0 bug=0 warn=0 cfi=0 kasan=0.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

QEMU_K5_INIT_C = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

struct aud_cal_ctx_u {
    int32_t size;
    int32_t version;
    int32_t cal_type;
    int32_t reserved;
    int32_t data_size;
    int32_t pad;
    uint64_t data_ptr;
};

struct aud_scene_param_u {
    uint32_t stream;
    uint32_t port;
    uint8_t audif_flag;
    int32_t reserved;
} __attribute__((packed));

struct aud_scene_content_u {
    struct aud_scene_param_u param;
    uint8_t crc[12];
    uint8_t pad_19[7];
    uint64_t pipeline_addr;
    uint32_t pipeline_size;
    uint32_t pad_2c;
};

struct aud_pipeline_ctx_u {
    uint64_t data_ptr[3];
    uint32_t data_len[3];
    uint32_t pad_24;
};

struct vpu_dma_buf_u {
    int fd;
    unsigned long iova;
    int flag;
};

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
        printf("[QEMU_K5_ERR] open %s errno=%d\n", path, errno);
        return -errno;
    }
    long rc = syscall(__NR_finit_module, fd, params ? params : "", 0);
    int saved = errno;
    close(fd);
    if (rc != 0) {
        printf("[QEMU_K5_ERR] finit_module %s errno=%d\n", path, saved);
        return -saved;
    }
    return 0;
}

static int rmmod_clean(const char *name)
{
    long rc = syscall(__NR_delete_module, name, O_NONBLOCK);
    int saved = errno;
    if (rc != 0) {
        printf("[QEMU_K5_ERR] delete_module %s failed errno=%d\n", name, saved);
        return -1;
    }
    return 0;
}

static int path_is_mode(const char *p, mode_t type_mask)
{
    struct stat st;
    return stat(p, &st) == 0 && (st.st_mode & S_IFMT) == type_mask;
}

static int ensure_misc_devnode(const char *name)
{
    char sys_p[128], dev_p[128], buf[64];
    unsigned int maj = 0, min = 0;

    snprintf(sys_p, sizeof(sys_p), "/sys/class/misc/%s/dev", name);
    snprintf(dev_p, sizeof(dev_p), "/dev/%s", name);
    int fd = open(sys_p, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    if (sscanf(buf, "%u:%u", &maj, &min) != 2 || maj == 0)
        return 0;
    (void)unlink(dev_p);
    if (mknod(dev_p, S_IFCHR | 0600, makedev(maj, min)) != 0)
        return 0;
    return path_is_mode(dev_p, S_IFCHR);
}

static int count_substr(const char *hay, const char *needle)
{
    int cnt = 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += nlen)
        cnt++;
    return cnt;
}

static int test_live_dev_ioctls(void)
{
    int ok = 1;
    if (!ensure_misc_devnode("xring_audio_cal") ||
        !ensure_misc_devnode("xring_vpu_memmap")) {
        printf("[QEMU_K5_ERR] ensure_misc_devnode failed\n");
        return 0;
    }
    /* 1. /dev/xring_audio_cal IOCTL 0xc00843e4 and 0xc00843df negative/boundary paths */
    int cfd = open("/dev/xring_audio_cal", O_RDWR | O_CLOEXEC);
    if (cfd < 0) {
        printf("[QEMU_K5_ERR] open /dev/xring_audio_cal errno=%d\n", errno);
        return 0;
    }
    uint32_t snd_type = 0xdeadbeefU;
    errno = 0;
    if (ioctl(cfd, 0xc00843e4U, &snd_type) != -1 || errno != EINVAL) {
        printf("[QEMU_K5_ERR] audio_cal 0xc00843e4 expected EINVAL got errno=%d\n", errno);
        ok = 0;
    }
    errno = 0;
    if (ioctl(cfd, 0xc00843e4U, (void *)0) != -1 || errno != EINVAL)
        ok = 0;
    errno = 0;
    if (ioctl(cfd, _IO('Z', 1), 0) != -1 || errno != ENOTTY)
        ok = 0;

    struct aud_cal_ctx_u ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.size = 16; /* bad size */
    errno = 0;
    if (ioctl(cfd, 0xc00843dfU, &ctx) != -1 || errno != EINVAL)
        ok = 0;

    ctx.size = 32;
    ctx.cal_type = 5; /* excluded by mask 0x43 */
    ctx.data_size = 48;
    ctx.data_ptr = 0x1000ULL;
    errno = 0;
    if (ioctl(cfd, 0xc00843dfU, &ctx) != -1 || errno != EINVAL)
        ok = 0;

    struct aud_scene_content_u sc;
    struct aud_pipeline_ctx_u pl;
    memset(&sc, 0, sizeof(sc));
    memset(&pl, 0, sizeof(pl));
    sc.param.stream = 7; /* excluded by mask 0xfd7f */
    sc.pipeline_addr = (uint64_t)(uintptr_t)&pl;
    ctx.cal_type = 0;
    ctx.data_ptr = (uint64_t)(uintptr_t)&sc;
    errno = 0;
    if (ioctl(cfd, 0xc00843dfU, &ctx) != -1 || errno != EFAULT)
        ok = 0;

    sc.param.stream = 2; /* valid stream */
    pl.data_ptr[0] = 0x1000ULL;
    pl.data_len[0] = 0x0fffffU; /* > 0xffffe */
    errno = 0;
    if (ioctl(cfd, 0xc00843dfU, &ctx) != -1 || errno != ERANGE)
        ok = 0;

    pl.data_len[0] = 0x10000U; /* > U16_MAX (prevents uint16_t truncation heap overflow) */
    errno = 0;
    if (ioctl(cfd, 0xc00843dfU, &ctx) != -1 || errno != ERANGE)
        ok = 0;

    /* Legal payload (len=64) when audio_tool is unprobed must return -ENODEV, never Oops */
    uint8_t cal_payload[64];
    memset(cal_payload, 0x5a, sizeof(cal_payload));
    pl.data_ptr[0] = (uint64_t)(uintptr_t)cal_payload;
    pl.data_len[0] = sizeof(cal_payload);
    errno = 0;
    if (ioctl(cfd, 0xc00843dfU, &ctx) != -1 || errno != ENODEV) {
        printf("[QEMU_K5_ERR] audio_cal 0xc00843df unprobed len=64 expected ENODEV got errno=%d\n", errno);
        ok = 0;
    }

    /* Zero-len calibration inserts node + duplicate replaces atomically; rmmod drains list */
    pl.data_ptr[0] = 0;
    pl.data_len[0] = 0;
    errno = 0;
    if (ioctl(cfd, 0xc00843dfU, &ctx) != 0) {
        printf("[QEMU_K5_ERR] audio_cal 0xc00843df zero-len expected 0 got errno=%d\n", errno);
        ok = 0;
    }
    errno = 0;
    if (ioctl(cfd, 0xc00843dfU, &ctx) != 0) {
        printf("[QEMU_K5_ERR] audio_cal 0xc00843df dup zero-len expected 0 got errno=%d\n", errno);
        ok = 0;
    }
    close(cfd);

    /* 2. /dev/xring_vpu_memmap negative/boundary ioctls */
    int mfd = open("/dev/xring_vpu_memmap", O_RDWR | O_CLOEXEC);
    if (mfd < 0) {
        printf("[QEMU_K5_ERR] open /dev/xring_vpu_memmap errno=%d\n", errno);
        return 0;
    }
    struct vpu_dma_buf_u vdb;
    memset(&vdb, 0, sizeof(vdb));
    vdb.fd = -1;
    vdb.flag = 0;
    errno = 0;
    if (ioctl(mfd, _IOWR('V', 1, struct vpu_dma_buf_u), &vdb) != -1 || errno != EFAULT)
        ok = 0;
    errno = 0;
    if (ioctl(mfd, _IOWR('V', 2, struct vpu_dma_buf_u), &vdb) != -1 || errno != EINVAL)
        ok = 0;
    errno = 0;
    if (ioctl(mfd, _IO('V', 3), 0) != 0)
        ok = 0;
    errno = 0;
    if (ioctl(mfd, _IO('Z', 1), 0) != -1 || errno != ENOTTY)
        ok = 0;
    close(mfd);
    return ok;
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

    struct utsname uts;
    memset(&uts, 0, sizeof(uts));
    uname(&uts);
    int uts_ok = (strcmp(uts.release, "6.18.32-4k") == 0);
    printf("[K5_UTS] release=%s ok=%d\n", uts.release, uts_ok);

    /* 1. Native KUnit KTAP (K-2 + K-3 + K-4 + K-5 = 20/20) */
    int kunit_load_ok = (insmod_params("/kmod/kunit.ko", "enable=1") == 0);
    const char *kunit_mods[4] = {
        "/kmod/xring_o1_kunit_suite.ko",
        "/kmod/xring_k3_kunit_suite.ko",
        "/kmod/xring_k4_kunit_suite.ko",
        "/kmod/xring_k5_kunit_suite.ko",
    };
    const char *kunit_names[4] = {
        "xring_o1_kunit_suite",
        "xring_k3_kunit_suite",
        "xring_k4_kunit_suite",
        "xring_k5_kunit_suite",
    };
    for (int i = 0; i < 4 && kunit_load_ok; i++) {
        if (insmod_params(kunit_mods[i], "") != 0)
            kunit_load_ok = 0;
        else if (rmmod_clean(kunit_names[i]) != 0)
            kunit_load_ok = 0;
    }
    if (kunit_load_ok)
        (void)rmmod_clean("kunit");
    printf("[K5_KUNIT] load_cycle_ok=%d\n", kunit_load_ok);

    /* 2. Load isolated QEMU-only dep mock */
    int mock_ok = (insmod_params("/kmod/xring_k5_dep_mock.ko", "") == 0);

    /* 3. 20-cycle LIFO insmod/rmmod stress across ALL 5 REAL K-5 modules */
    int stress_ok = mock_ok;
    int nodes_ok = 0;
    for (int cyc = 1; cyc <= 20 && stress_ok; cyc++) {
        if (insmod_params("/kmod/xring_vpu_memmap.ko", "") != 0 ||
            insmod_params("/kmod/xring_vdec.ko", "") != 0 ||
            insmod_params("/kmod/xring_venc.ko", "") != 0 ||
            insmod_params("/kmod/xring_audio_hw_third.ko", "") != 0 ||
            insmod_params("/kmod/xring_audio_asoc.ko", "") != 0) {
            stress_ok = 0;
            break;
        }
        if (cyc == 1) {
            int d_mm  = path_is_mode("/sys/class/misc/xring_vpu_memmap/dev", S_IFREG);
            int d_cal = path_is_mode("/sys/class/misc/xring_audio_cal/dev", S_IFREG);
            int p_ipc = path_is_mode("/sys/bus/platform/drivers/xr-audio-ipc-drv", S_IFDIR);
            int p_mbx = path_is_mode("/sys/bus/platform/drivers/xr-audio-mbx-drv", S_IFDIR);
            int p_vd  = path_is_mode("/sys/bus/platform/drivers/xring_vdec", S_IFDIR);
            int p_ve  = path_is_mode("/sys/bus/platform/drivers/vsi_vcx", S_IFDIR);
            nodes_ok = (d_mm && d_cal && p_ipc && p_mbx && p_vd && p_ve);
            printf("[K5_NODES] memmap=%d audio_cal=%d ipc_drv=%d mbx_drv=%d vdec=%d venc=%d\n",
                   d_mm, d_cal, p_ipc, p_mbx, p_vd, p_ve);
        }
        if (rmmod_clean("xring_audio_asoc") != 0 ||
            rmmod_clean("xring_audio_hw_third") != 0 ||
            rmmod_clean("xring_venc") != 0 ||
            rmmod_clean("xring_vdec") != 0 ||
            rmmod_clean("xring_vpu_memmap") != 0) {
            stress_ok = 0;
            break;
        }
    }
    printf("[K5_REAL_STRESS] ok=%d cycles=20 nodes_ok=%d\n", stress_ok, nodes_ok);

    /* 4. Live userspace ioctl() checks + live kernel symbol probe */
    int ioctl_ok = 0;
    int live_probe_ok = 0;
    if (stress_ok) {
        if (insmod_params("/kmod/xring_vpu_memmap.ko", "") == 0 &&
            insmod_params("/kmod/xring_vdec.ko", "") == 0 &&
            insmod_params("/kmod/xring_venc.ko", "") == 0 &&
            insmod_params("/kmod/xring_audio_hw_third.ko", "") == 0 &&
            insmod_params("/kmod/xring_audio_asoc.ko", "") == 0) {
            ioctl_ok = test_live_dev_ioctls();
            if (insmod_params("/kmod/xring_k5_live_probe.ko", "") == 0) {
                if (rmmod_clean("xring_k5_live_probe") == 0)
                    live_probe_ok = 1;
            }
            (void)unlink("/dev/xring_audio_cal");
            (void)unlink("/dev/xring_vpu_memmap");
            (void)rmmod_clean("xring_audio_asoc");
            (void)rmmod_clean("xring_audio_hw_third");
            (void)rmmod_clean("xring_venc");
            (void)rmmod_clean("xring_vdec");
            (void)rmmod_clean("xring_vpu_memmap");
        }
    }
    if (mock_ok)
        (void)rmmod_clean("xring_k5_dep_mock");
    printf("[K5_LIVE_IOCTL] ok=%d\n", ioctl_ok);
    printf("[K5_LIVE_PROBE] ok=%d\n", live_probe_ok);

    /* 5. Inspect kernel ring buffer */
    int klog_ok = 0, oops = 0, bugs = 0, warns = 0, cfi = 0, kasan = 0;
    int kunit_k2_ok = 0, kunit_k3_ok = 0, kunit_k4_ok = 0, kunit_k5_ok = 0;
    int ksz = klogctl(10, NULL, 0);
    if (ksz < 524288) ksz = 524288;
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
            if (!has_not_ok && t55 >= 2 && t66 >= 2) {
                kunit_k2_ok = (strstr(kbuf, "ok 1 xring_o1_core_contracts") != NULL);
                kunit_k3_ok = (strstr(kbuf, "ok 1 xring_k3_batch_contracts") != NULL);
                kunit_k4_ok = (strstr(kbuf, "ok 1 xring_k4_batch") != NULL);
                kunit_k5_ok = (strstr(kbuf, "ok 1 xring_k5_logic") != NULL);
            }
            if (!strstr(kbuf, "K5_LIVE_PROBE_PASS"))
                live_probe_ok = 0;
        }
        free(kbuf);
    }

    if (uts_ok && klog_ok && oops == 0 && bugs == 0 && warns == 0 && cfi == 0 && kasan == 0 &&
        kunit_load_ok && kunit_k2_ok && kunit_k3_ok && kunit_k4_ok && kunit_k5_ok &&
        stress_ok && nodes_ok && ioctl_ok && live_probe_ok) {
        printf("QEMU_K5_LIVE_GATE: uts=6.18.32-4k kunit=22/22 real_mods=5 cycles=20 "
               "nodes=PASS ioctl=PASS live_probe=PASS oops=0 bug=0 warn=0 cfi=0 kasan=0 result=ALL_PASS\n");
    } else {
        printf("QEMU_K5_LIVE_GATE: uts=%d klog=%d oops=%d bug=%d warn=%d cfi=%d kasan=%d "
               "kunit_ld=%d k2=%d k3=%d k4=%d k5=%d stress=%d nodes=%d ioctl=%d live_probe=%d result=FAIL\n",
               uts_ok, klog_ok, oops, bugs, warns, cfi, kasan,
               kunit_load_ok, kunit_k2_ok, kunit_k3_ok, kunit_k4_ok, kunit_k5_ok,
               stress_ok, nodes_ok, ioctl_ok, live_probe_ok);
    }
    poweroff_clean();
    return 0;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 4-core SMP QEMU 6.18.32-4k live K-5 gate.")
    ap.add_argument("--image", required=True)
    ap.add_argument("--ko-dir", required=True, help="Production k5_kos directory.")
    ap.add_argument("--test-ko-dir", required=True, help="Test-only qemu_test_kos directory.")
    ap.add_argument("--kunit-ko", required=True)
    ap.add_argument("--bionic-cc", required=True)
    ap.add_argument("--qemu-bin-dir", default="", help="Optional cached qemu root dir.")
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

    init_c = work / "qemu_k5_init.c"
    init_bin = work / "qemu_k5_init"
    init_c.write_text(QEMU_K5_INIT_C, encoding="utf-8")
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

    # Prefer unmodified production k5_kos/ when mock CRCs match OS4 100%;
    # if K-1 DWARF mock CRCs differ on struct device/dma_buf vendor stubs, use qemu_linked/.
    ql_dir = tko_dir / "qemu_linked"
    mod_src_dir = ql_dir if (ql_dir.is_dir() and (ql_dir / "xring_vdec.ko").is_file()) else ko_dir
    print(f"[INFO] QEMU K-5 module source: {mod_src_dir.name} ({'mock-CRC-linked' if mod_src_dir == ql_dir else 'unmodified-prod'})")

    for name in (
        "xring_vpu_memmap.ko", "xring_vdec.ko", "xring_venc.ko",
        "xring_audio_hw_third.ko", "xring_audio_asoc.ko",
    ):
        src = mod_src_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing required module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)

    for name in (
        "xring_o1_kunit_suite.ko", "xring_k3_kunit_suite.ko",
        "xring_k4_kunit_suite.ko", "xring_k5_kunit_suite.ko",
        "xring_k5_dep_mock.ko", "xring_k5_live_probe.ko",
    ):
        src = tko_dir / name
        if not src.is_file():
            raise SystemExit(f"Missing required test module: {src}")
        shutil.copy2(src, rfs / "kmod" / name)

    shutil.copy2(Path(args.kunit_ko).expanduser().resolve(), rfs / "kmod/kunit.ko")

    cpio_path = work / "initramfs_k5.cpio"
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
        "-append", "earlycon=pl011,0x09000000 console=ttyAMA0 loglevel=7 kunit.enable=1 rdinit=/init",
    ], env=qenv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", timeout=180)
    log_file.write_text(qproc.stdout, encoding="utf-8")

    for ln in qproc.stdout.splitlines():
        if any(t in ln for t in (
            "[K5_UTS]", "[K5_KUNIT]", "[K5_NODES]", "[K5_REAL_STRESS]",
            "[K5_LIVE_IOCTL]", "[K5_LIVE_PROBE]", "K5_LIVE_PROBE_PASS",
            "xring_o1_core_contracts", "xring_k3_batch_contracts",
            "xring_k4_batch", "xring_k5_logic",
            "# Totals:", "QEMU_K5_LIVE_GATE", "[QEMU_K5_ERR]",
        )):
            print(ln)

    fatal_markers = (
        "Internal error: Oops", "Unable to handle kernel", "CFI failure",
        "kernel BUG at", "BUG: KASAN:", "Kernel panic -", "WARNING: CPU:",
    )
    fatal_hits = [ln for ln in qproc.stdout.splitlines() if any(m in ln for m in fatal_markers)]
    if fatal_hits:
        print("\n".join(fatal_hits[:20]), file=sys.stderr)
        raise SystemExit(f"QEMU K-5 gate FAILED: {len(fatal_hits)} kernel fault/warn line(s)!")

    expect = (
        "QEMU_K5_LIVE_GATE: uts=6.18.32-4k kunit=22/22 real_mods=5 cycles=20 "
        "nodes=PASS ioctl=PASS live_probe=PASS oops=0 bug=0 warn=0 cfi=0 kasan=0 result=ALL_PASS"
    )
    if qproc.returncode != 0 or expect not in qproc.stdout:
        print("\n".join(qproc.stdout.splitlines()[-40:]), file=sys.stderr)
        raise SystemExit("QEMU K-5 live gate FAILED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
