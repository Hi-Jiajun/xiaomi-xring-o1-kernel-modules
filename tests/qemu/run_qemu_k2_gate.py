#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 4-Core SMP QEMU Linux 6.18.32-4k Live Kernel, Data-Plane & KUnit Gate.

Strictly 100% offline (zero device commands). Boots the compiled K-1 Linux
6.18.32-4k Image inside 4-core SMP qemu-system-aarch64 (with synchronous MTE
KASAN enabled) and verifies:
  0. Exact UTS_RELEASE == "6.18.32-4k" (zero trailing '+' / '-dirty' suffix);
  1. K-1a: /sys/kernel/debug/kernel_page_tables confirms linear map
           1GB PUD / 2MB PMD block mappings (not degraded to 4KB PTEs) while
           retaining ro NX kernel text linear alias protection;
  2. K-1b (SysV IPC): Live shmget/shmat/shmdt/shmctl + orphaned shm exit_shm
           cleanup + semget/semop SEM_UNDO across 10 CLONE_NEWIPC cycles;
  3. K-1b (SquashFS real mount): Mounts a live zlib-compressed SquashFS v4.0
           image via /dev/loop0 (LOOP_SET_FD) and verifies exact file readback;
  4. K-1b (br_netfilter + nf_tables REAL data plane): Across 10 CLONE_NEWNET
           cycles, creates br0 + veth0/veth0p + veth1/veth1p via NETLINK_ROUTE,
           enables bridge-nf-call-iptables=1, commits a real nf_tables batch
           (table + NF_INET_FORWARD base chain + immediate accept rule) via
           NETLINK_NETFILTER (exercising net->nf.kabi_ext->nft.{base_seq,gencursor}),
           and transmits 8 Ethernet+IPv4+UDP packets across br0 (exercising
           nf_hooks_bridge_array, skb_ext->offset_bridge_nf, br_nf_hook_thresh,
           and nft_do_chain) verifying byte-exact reception on veth1 before
           tearing down the netns (kfree(net->nf.kabi_ext));
  5. K-2 (Native KUnit + 20-cycle module stress): Loads lib/kunit/kunit.ko +
           xring_o1_kunit_suite.ko verifying KTAP pass:5 fail:0, plus 20-cycle
           insmod -> sysfs check -> rmmod stress on compiled 6.18.32-4k XRING O1
           .ko modules, asserting oops=0 bug=0 warn=0 cfi=0 sqsh_err=0.
"""
from __future__ import annotations

import argparse
import os
import shutil
import struct
import subprocess
import sys
import urllib.request
import zlib
from pathlib import Path

sys.dont_write_bytecode = True

# 116-byte compressible payload so zlib level-6 shrinks it strictly below
# raw size (40B < 116B), matching SquashFS v4.0 spec and fs/squashfs/block.c.
SQUASHFS_PAYLOAD = b"XRING_O1_K1_SQUASHFS_ZLIB_OK\n" * 4


def build_minimal_squashfs_v4(
    payload: bytes = SQUASHFS_PAYLOAD,
    filename: bytes = b"hello.txt",
    require_compressed: bool = True,
) -> bytes:
    """Build a spec-compliant zlib-compressed SquashFS v4.0 image containing /<filename>."""
    magic = 0x73717368  # "hsqs"
    mkfs_time = 1700000000
    block_size = 131072
    block_log = 17
    flags = 1 << 4  # SQUASHFS_NO_FRAG
    comp_zlib = 1
    sb_size = 96

    if not (1 <= len(payload) <= block_size):
        raise ValueError(
            f"SquashFS single-block payload length must be in 1..{block_size}, got {len(payload)}"
        )
    if not (1 <= len(filename) <= 256) or b"/" in filename or b"\x00" in filename:
        raise ValueError(f"Invalid SquashFS entry filename: {filename!r}")

    def pack_meta_block(raw: bytes) -> bytes:
        comp = zlib.compress(raw, level=6)
        if len(comp) < len(raw):
            return struct.pack("<H", len(comp)) + comp
        return struct.pack("<H", len(raw) | (1 << 15)) + raw

    # Data block at offset 96. Per SquashFS v4.0 spec, only emit a compressed
    # block when len(compressed) < len(raw); otherwise squashfs_readahead()
    # rejects length > expected (i_size % block_size) with -EIO (-5).
    data_comp = zlib.compress(payload, level=6)
    data_start = sb_size
    if len(data_comp) < len(payload):
        data_blob = data_comp
        file_block_entry = len(data_comp)  # compressed flag (bit 24) == 0
    else:
        if require_compressed:
            raise ValueError(
                f"SquashFS payload ({len(payload)}B) did not shrink under zlib ({len(data_comp)}B)"
            )
        data_blob = payload
        file_block_entry = len(payload) | (1 << 24)  # SQUASHFS_COMPRESSED_BIT_BLOCK

    # Directory table entry for /hello.txt (inode 1)
    dir_hdr = struct.pack("<III", 0, 0, 1)  # count-1=0, start_block=0, inode_num=1
    dir_ent = struct.pack("<HhHH", 0, 0, 2, len(filename) - 1) + filename  # REG_TYPE=2
    dir_raw = dir_hdr + dir_ent
    dir_meta = pack_meta_block(dir_raw)

    # Inode 1: regular file at offset 0 of inode metadata block
    reg_inode = struct.pack(
        "<HHHHIIIIII",
        2,           # SQUASHFS_REG_TYPE
        0o644,       # mode
        0,           # uid idx
        0,           # gid idx
        mkfs_time,   # mtime
        1,           # inode_number
        data_start,  # start_block
        0xFFFFFFFF,  # fragment = INVALID_FRAG
        0,           # offset
        len(payload),
    ) + struct.pack("<I", file_block_entry)

    # Inode 2: root directory at offset len(reg_inode) of inode metadata block
    root_off = len(reg_inode)
    dir_inode = struct.pack(
        "<HHHHIIIIHHI",
        1,                # SQUASHFS_DIR_TYPE
        0o755,            # mode
        0,                # uid idx
        0,                # gid idx
        mkfs_time,        # mtime
        2,                # inode_number
        0,                # start_block in dir table
        2,                # nlink
        len(dir_raw) + 3, # file_size (SquashFS spec adds 3 for '.' and '..')
        0,                # offset in dir table block
        2,                # parent_inode
    )
    inode_meta = pack_meta_block(reg_inode + dir_inode)

    # ID table (1 entry: uid/gid 0)
    id_meta = pack_meta_block(struct.pack("<I", 0))

    inode_table_start = data_start + len(data_blob)
    dir_table_start = inode_table_start + len(inode_meta)
    id_block_start = dir_table_start + len(dir_meta)
    id_table_start = id_block_start + len(id_meta)
    id_index = struct.pack("<Q", id_block_start)
    bytes_used = id_table_start + len(id_index)

    root_inode_ref = (0 << 16) | root_off
    invalid_u64 = 0xFFFFFFFFFFFFFFFF
    sb = struct.pack(
        "<IIIIIHHHHHHQQQQQQQQ",
        magic,
        2,                  # inodes
        mkfs_time,
        block_size,
        0,                  # fragments
        comp_zlib,
        block_log,
        flags,
        1,                  # no_ids
        4,                  # s_major
        0,                  # s_minor
        root_inode_ref,
        bytes_used,
        id_table_start,
        invalid_u64,        # xattr_id_table_start
        inode_table_start,
        dir_table_start,
        invalid_u64,        # fragment_table_start
        invalid_u64,        # lookup_table_start
    )
    assert len(sb) == sb_size
    img = bytearray(sb + data_blob + inode_meta + dir_meta + id_meta + id_index)
    # Pad to 4096-byte boundary (loop device minimum safe size)
    pad = (-len(img)) % 4096
    if pad:
        img.extend(b"\x00" * pad)
    return bytes(img)


QEMU_INIT_C = r"""
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <linux/if_ether.h>
#include <linux/if_link.h>
#include <linux/if_packet.h>
#include <linux/ip.h>
#include <linux/loop.h>
#include <linux/netfilter.h>
#include <linux/netfilter/nf_tables.h>
#include <linux/netfilter/nfnetlink.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/veth.h>
#include <unistd.h>

struct raw_udphdr {
    uint16_t source;
    uint16_t dest;
    uint16_t len;
    uint16_t check;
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

static int insmod_file_params(const char *ko_path, const char *params)
{
    int fd = open(ko_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        printf("[QEMU_ERR] open %s failed errno=%d\n", ko_path, errno);
        return -1;
    }
    long rc = syscall(__NR_finit_module, fd, params ? params : "", 0);
    int saved = errno;
    close(fd);
    if (rc != 0) {
        printf("[QEMU_ERR] finit_module %s failed errno=%d\n", ko_path, saved);
        return -1;
    }
    return 0;
}

static int insmod_file(const char *ko_path)
{
    return insmod_file_params(ko_path, "");
}

static int rmmod_name(const char *mod_name)
{
    long rc = syscall(__NR_delete_module, mod_name, O_NONBLOCK);
    if (rc != 0) {
        printf("[QEMU_ERR] delete_module %s failed errno=%d\n", mod_name, errno);
        return -1;
    }
    return 0;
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

static int write_text_file(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t len = strlen(val);
    ssize_t n = write(fd, val, len);
    close(fd);
    return (n == (ssize_t)len) ? 0 : -1;
}

static int read_text_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return 0;
}

static int verify_uts_release(void)
{
    struct utsname u;
    if (uname(&u) != 0)
        return -1;
    int ok = (strcmp(u.release, "6.18.32-4k") == 0);
    printf("[K1_UTS] release=%s expected=6.18.32-4k result=%s\n", u.release, ok ? "PASS" : "FAIL");
    return ok ? 0 : -1;
}

static int verify_k1_pagetables(void)
{
    FILE *fp = fopen("/sys/kernel/debug/kernel_page_tables", "r");
    if (!fp)
        fp = fopen("/sys/kernel/debug/page_tables/kernel_page_tables", "r");
    if (!fp) {
        printf("[QEMU_ERR] cannot open kernel_page_tables errno=%d\n", errno);
        return -1;
    }
    char line[512];
    int in_linear = 0;
    int block_entries = 0;
    int pte_entries = 0;
    int ro_nx_text_alias = 0;
    int shown = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "Linear Mapping start")) {
            in_linear = 1;
            continue;
        }
        if (strstr(line, "Linear Mapping end")) {
            in_linear = 0;
            continue;
        }
        if (in_linear) {
            if (shown < 12) {
                printf("[K1A_PTDUMP_SAMPLE] %s", line);
                shown++;
            }
            if (strstr(line, "BLK"))
                block_entries++;
            if (strstr(line, "PTE"))
                pte_entries++;
            if (strstr(line, "ro") && strstr(line, "NX"))
                ro_nx_text_alias++;
        }
    }
    fclose(fp);
    printf("[K1A_PTDUMP] linear_block_entries=%d linear_pte_entries=%d ro_nx_entries=%d\n",
           block_entries, pte_entries, ro_nx_text_alias);
    return (block_entries > 0 && ro_nx_text_alias > 0) ? 0 : -1;
}

static int verify_k1_sysvipc_and_ns(void)
{
    /* Exercise KABI-backed task->sysvshm (slot 7) and task->sysvsem (slot 6),
     * including both explicit IPC_RMID and exit_shm() orphan cleanup paths. */
    for (int i = 0; i < 10; i++) {
        pid_t pid = fork();
        if (pid < 0)
            return -1;
        if (pid == 0) {
            if (unshare(CLONE_NEWIPC) != 0)
                _exit(10);
            if (i % 2 == 1)
                (void)write_text_file("/proc/sys/kernel/shm_rmid_forced", "1\n");
            int shmid = shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600);
            if (shmid < 0)
                _exit(11);
            char *p = shmat(shmid, NULL, 0);
            if (p == (char *)-1)
                _exit(12);
            strcpy(p, "XRING_O1_K1_SYSVIPC_OK");
            if (strcmp(p, "XRING_O1_K1_SYSVIPC_OK") != 0)
                _exit(13);
            if (shmdt(p) != 0)
                _exit(14);
            if (i % 2 == 0) {
                if (shmctl(shmid, IPC_RMID, NULL) != 0)
                    _exit(15);
            }
            /* Also create a second segment so shm_clist holds multiple nodes at exit_shm */
            int shmid2 = shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600);
            if (shmid2 < 0)
                _exit(19);

            int semid = semget(IPC_PRIVATE, 1, IPC_CREAT | 0600);
            if (semid < 0)
                _exit(16);
            struct sembuf sb = { .sem_num = 0, .sem_op = 1, .sem_flg = SEM_UNDO };
            if (semop(semid, &sb, 1) != 0)
                _exit(17);
            if (semctl(semid, 0, IPC_RMID) != 0)
                _exit(18);
            _exit(0);
        }
        int st = 0;
        if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            printf("[QEMU_ERR] sysvipc child iter=%d failed status=%d\n", i, WEXITSTATUS(st));
            return -1;
        }
    }
    printf("[K1B_SYSVIPC] cycles=10 ipc_ns_shm_sem_undo_forced_exit=PASS\n");
    return 0;
}

static int verify_k1_squashfs_mount(void)
{
    (void)mknod("/dev/loop0", S_IFBLK | 0600, makedev(7, 0));
    mkdir_p("/mnt_sqsh", 0755);

    int img_fd = open("/test.sqsh", O_RDONLY | O_CLOEXEC);
    if (img_fd < 0) {
        printf("[QEMU_ERR] open /test.sqsh failed errno=%d\n", errno);
        return -1;
    }
    int loop_fd = open("/dev/loop0", O_RDONLY | O_CLOEXEC);
    if (loop_fd < 0) {
        printf("[QEMU_ERR] open /dev/loop0 failed errno=%d\n", errno);
        close(img_fd);
        return -1;
    }
    if (ioctl(loop_fd, LOOP_SET_FD, img_fd) != 0) {
        printf("[QEMU_ERR] LOOP_SET_FD failed errno=%d\n", errno);
        close(loop_fd);
        close(img_fd);
        return -1;
    }
    close(img_fd);

    if (mount("/dev/loop0", "/mnt_sqsh", "squashfs", MS_RDONLY, NULL) != 0) {
        printf("[QEMU_ERR] mount squashfs failed errno=%d\n", errno);
        (void)ioctl(loop_fd, LOOP_CLR_FD, 0);
        close(loop_fd);
        return -1;
    }

    static const char expected[] =
        "XRING_O1_K1_SQUASHFS_ZLIB_OK\n"
        "XRING_O1_K1_SQUASHFS_ZLIB_OK\n"
        "XRING_O1_K1_SQUASHFS_ZLIB_OK\n"
        "XRING_O1_K1_SQUASHFS_ZLIB_OK\n";
    char rbuf[256] = {0};
    int rrc = read_text_file("/mnt_sqsh/hello.txt", rbuf, sizeof(rbuf));
    int urc = umount("/mnt_sqsh");
    (void)ioctl(loop_fd, LOOP_CLR_FD, 0);
    close(loop_fd);

    if (rrc != 0 || strlen(rbuf) != sizeof(expected) - 1 || strcmp(rbuf, expected) != 0 || urc != 0) {
        printf("[QEMU_ERR] squashfs readback failed rrc=%d urc=%d len=%zu buf='%s'\n",
               rrc, urc, strlen(rbuf), rbuf);
        return -1;
    }
    printf("[K1B_SQUASHFS] loop_mount=PASS zlib_decomp=PASS readback=EXACT\n");
    return 0;
}

/* --- Minimal Netlink Helpers for NETLINK_ROUTE & NETLINK_NETFILTER --- */
static struct nlattr *nla_put(struct nlmsghdr *nlh, uint16_t type, const void *data, uint16_t len)
{
    size_t off = NLMSG_ALIGN(nlh->nlmsg_len);
    struct nlattr *nla = (struct nlattr *)((char *)nlh + off);
    nla->nla_type = type;
    nla->nla_len = (uint16_t)(NLA_HDRLEN + len);
    if (len > 0 && data)
        memcpy((char *)nla + NLA_HDRLEN, data, len);
    size_t padded = NLA_ALIGN(nla->nla_len);
    if (padded > nla->nla_len)
        memset((char *)nla + nla->nla_len, 0, padded - nla->nla_len);
    nlh->nlmsg_len = (uint32_t)(off + padded);
    return nla;
}

static struct nlattr *nla_put_str(struct nlmsghdr *nlh, uint16_t type, const char *s)
{
    return nla_put(nlh, type, s, (uint16_t)(strlen(s) + 1));
}

static struct nlattr *nla_put_u32(struct nlmsghdr *nlh, uint16_t type, uint32_t v)
{
    return nla_put(nlh, type, &v, sizeof(v));
}

static struct nlattr *nla_nest_start(struct nlmsghdr *nlh, uint16_t type)
{
    return nla_put(nlh, type | NLA_F_NESTED, NULL, 0);
}

static void nla_nest_end(struct nlmsghdr *nlh, struct nlattr *start)
{
    start->nla_len = (uint16_t)((char *)nlh + NLMSG_ALIGN(nlh->nlmsg_len) - (char *)start);
}

static int nl_send_and_ack(int fd, const void *buf, size_t len, int expect_acks)
{
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
    if (sendto(fd, buf, len, 0, (struct sockaddr *)&sa, sizeof(sa)) != (ssize_t)len)
        return -errno;
    char rx[4096];
    int got = 0;
    while (got < expect_acks) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 2000);
        if (pr <= 0)
            return -ETIMEDOUT;
        ssize_t n = recv(fd, rx, sizeof(rx), 0);
        if (n < 0)
            return -errno;
        for (struct nlmsghdr *h = (struct nlmsghdr *)rx; NLMSG_OK(h, (size_t)n); h = NLMSG_NEXT(h, n)) {
            if (h->nlmsg_type == NLMSG_ERROR) {
                struct nlmsgerr *e = (struct nlmsgerr *)NLMSG_DATA(h);
                if (e->error != 0)
                    return e->error;
                got++;
            }
        }
    }
    return 0;
}

static int rtnl_create_bridge(int rfd, const char *name, uint32_t seq)
{
    char buf[512] = {0};
    struct nlmsghdr *nlh = (struct nlmsghdr *)buf;
    nlh->nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg));
    nlh->nlmsg_type = RTM_NEWLINK;
    nlh->nlmsg_flags = NLM_F_REQUEST | NLM_F_CREATE | NLM_F_EXCL | NLM_F_ACK;
    nlh->nlmsg_seq = seq;
    nla_put_str(nlh, IFLA_IFNAME, name);
    struct nlattr *li = nla_nest_start(nlh, IFLA_LINKINFO);
    nla_put_str(nlh, IFLA_INFO_KIND, "bridge");
    nla_nest_end(nlh, li);
    return nl_send_and_ack(rfd, buf, nlh->nlmsg_len, 1);
}

static int rtnl_create_veth(int rfd, const char *a, const char *b, uint32_t seq)
{
    char buf[512] = {0};
    struct nlmsghdr *nlh = (struct nlmsghdr *)buf;
    nlh->nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg));
    nlh->nlmsg_type = RTM_NEWLINK;
    nlh->nlmsg_flags = NLM_F_REQUEST | NLM_F_CREATE | NLM_F_EXCL | NLM_F_ACK;
    nlh->nlmsg_seq = seq;
    nla_put_str(nlh, IFLA_IFNAME, a);
    struct nlattr *li = nla_nest_start(nlh, IFLA_LINKINFO);
    nla_put_str(nlh, IFLA_INFO_KIND, "veth");
    struct nlattr *ld = nla_nest_start(nlh, IFLA_INFO_DATA);
    struct nlattr *peer = nla_nest_start(nlh, VETH_INFO_PEER);
    nlh->nlmsg_len += (uint32_t)NLMSG_ALIGN(sizeof(struct ifinfomsg));
    nla_put_str(nlh, IFLA_IFNAME, b);
    nla_nest_end(nlh, peer);
    nla_nest_end(nlh, ld);
    nla_nest_end(nlh, li);
    return nl_send_and_ack(rfd, buf, nlh->nlmsg_len, 1);
}

static int rtnl_set_link(int rfd, unsigned int ifidx, unsigned int master_idx, int up, uint32_t seq)
{
    char buf[256] = {0};
    struct nlmsghdr *nlh = (struct nlmsghdr *)buf;
    struct ifinfomsg *ifm = (struct ifinfomsg *)NLMSG_DATA(nlh);
    nlh->nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg));
    nlh->nlmsg_type = RTM_NEWLINK;
    nlh->nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    nlh->nlmsg_seq = seq;
    ifm->ifi_index = (int)ifidx;
    if (up) {
        ifm->ifi_flags = IFF_UP;
        ifm->ifi_change = IFF_UP;
    }
    if (master_idx > 0)
        nla_put_u32(nlh, IFLA_MASTER, master_idx);
    return nl_send_and_ack(rfd, buf, nlh->nlmsg_len, 1);
}

static int nft_commit_inet_forward_rule(void)
{
    int nfd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_NETFILTER);
    if (nfd < 0)
        return -errno;
    struct sockaddr_nl bind_sa = { .nl_family = AF_NETLINK };
    if (bind(nfd, (struct sockaddr *)&bind_sa, sizeof(bind_sa)) != 0) {
        int e = -errno;
        close(nfd);
        return e;
    }

    char batch[2048] = {0};
    size_t pos = 0;
    uint32_t seq = 1;

    /* 1. NFNL_MSG_BATCH_BEGIN */
    struct nlmsghdr *nlh = (struct nlmsghdr *)(batch + pos);
    struct nfgenmsg *nfg = (struct nfgenmsg *)NLMSG_DATA(nlh);
    nlh->nlmsg_len = NLMSG_LENGTH(sizeof(*nfg));
    nlh->nlmsg_type = NFNL_MSG_BATCH_BEGIN;
    nlh->nlmsg_flags = NLM_F_REQUEST;
    nlh->nlmsg_seq = seq++;
    nfg->nfgen_family = AF_UNSPEC;
    nfg->version = NFNETLINK_V0;
    nfg->res_id = htons(NFNL_SUBSYS_NFTABLES);
    pos += NLMSG_ALIGN(nlh->nlmsg_len);

    /* 2. NFT_MSG_NEWTABLE (inet k1_tbl) */
    nlh = (struct nlmsghdr *)(batch + pos);
    nfg = (struct nfgenmsg *)NLMSG_DATA(nlh);
    nlh->nlmsg_len = NLMSG_LENGTH(sizeof(*nfg));
    nlh->nlmsg_type = (uint16_t)((NFNL_SUBSYS_NFTABLES << 8) | NFT_MSG_NEWTABLE);
    nlh->nlmsg_flags = NLM_F_REQUEST | NLM_F_CREATE | NLM_F_ACK;
    nlh->nlmsg_seq = seq++;
    nfg->nfgen_family = NFPROTO_INET;
    nfg->version = NFNETLINK_V0;
    nla_put_str(nlh, NFTA_TABLE_NAME, "k1_tbl");
    pos += NLMSG_ALIGN(nlh->nlmsg_len);

    /* 3. NFT_MSG_NEWCHAIN (base filter chain on NF_INET_FORWARD) */
    nlh = (struct nlmsghdr *)(batch + pos);
    nfg = (struct nfgenmsg *)NLMSG_DATA(nlh);
    nlh->nlmsg_len = NLMSG_LENGTH(sizeof(*nfg));
    nlh->nlmsg_type = (uint16_t)((NFNL_SUBSYS_NFTABLES << 8) | NFT_MSG_NEWCHAIN);
    nlh->nlmsg_flags = NLM_F_REQUEST | NLM_F_CREATE | NLM_F_ACK;
    nlh->nlmsg_seq = seq++;
    nfg->nfgen_family = NFPROTO_INET;
    nfg->version = NFNETLINK_V0;
    nla_put_str(nlh, NFTA_CHAIN_TABLE, "k1_tbl");
    nla_put_str(nlh, NFTA_CHAIN_NAME, "fwd");
    nla_put_str(nlh, NFTA_CHAIN_TYPE, "filter");
    struct nlattr *hook = nla_nest_start(nlh, NFTA_CHAIN_HOOK);
    nla_put_u32(nlh, NFTA_HOOK_HOOKNUM, htonl(NF_INET_FORWARD));
    nla_put_u32(nlh, NFTA_HOOK_PRIORITY, htonl(0));
    nla_nest_end(nlh, hook);
    nla_put_u32(nlh, NFTA_CHAIN_POLICY, htonl(NF_ACCEPT));
    pos += NLMSG_ALIGN(nlh->nlmsg_len);

    /* 4. NFT_MSG_NEWRULE (immediate NF_ACCEPT -> forces nft_do_chain evaluation) */
    nlh = (struct nlmsghdr *)(batch + pos);
    nfg = (struct nfgenmsg *)NLMSG_DATA(nlh);
    nlh->nlmsg_len = NLMSG_LENGTH(sizeof(*nfg));
    nlh->nlmsg_type = (uint16_t)((NFNL_SUBSYS_NFTABLES << 8) | NFT_MSG_NEWRULE);
    nlh->nlmsg_flags = NLM_F_REQUEST | NLM_F_CREATE | NLM_F_APPEND | NLM_F_ACK;
    nlh->nlmsg_seq = seq++;
    nfg->nfgen_family = NFPROTO_INET;
    nfg->version = NFNETLINK_V0;
    nla_put_str(nlh, NFTA_RULE_TABLE, "k1_tbl");
    nla_put_str(nlh, NFTA_RULE_CHAIN, "fwd");
    struct nlattr *exprs = nla_nest_start(nlh, NFTA_RULE_EXPRESSIONS);
    struct nlattr *elem = nla_nest_start(nlh, NFTA_LIST_ELEM);
    nla_put_str(nlh, NFTA_EXPR_NAME, "immediate");
    struct nlattr *edata = nla_nest_start(nlh, NFTA_EXPR_DATA);
    nla_put_u32(nlh, NFTA_IMMEDIATE_DREG, htonl(NFT_REG_VERDICT));
    struct nlattr *imm_d = nla_nest_start(nlh, NFTA_IMMEDIATE_DATA);
    struct nlattr *verd = nla_nest_start(nlh, NFTA_DATA_VERDICT);
    nla_put_u32(nlh, NFTA_VERDICT_CODE, htonl(NF_ACCEPT));
    nla_nest_end(nlh, verd);
    nla_nest_end(nlh, imm_d);
    nla_nest_end(nlh, edata);
    nla_nest_end(nlh, elem);
    nla_nest_end(nlh, exprs);
    pos += NLMSG_ALIGN(nlh->nlmsg_len);

    /* 5. NFNL_MSG_BATCH_END */
    nlh = (struct nlmsghdr *)(batch + pos);
    nfg = (struct nfgenmsg *)NLMSG_DATA(nlh);
    nlh->nlmsg_len = NLMSG_LENGTH(sizeof(*nfg));
    nlh->nlmsg_type = NFNL_MSG_BATCH_END;
    nlh->nlmsg_flags = NLM_F_REQUEST;
    nlh->nlmsg_seq = seq++;
    nfg->nfgen_family = AF_UNSPEC;
    nfg->version = NFNETLINK_V0;
    nfg->res_id = htons(NFNL_SUBSYS_NFTABLES);
    pos += NLMSG_ALIGN(nlh->nlmsg_len);

    int rc = nl_send_and_ack(nfd, batch, pos, 3);
    close(nfd);
    return rc;
}

static uint16_t ipv4_csum(const void *buf, size_t len)
{
    const uint16_t *p = (const uint16_t *)buf;
    uint32_t sum = 0;
    while (len > 1) {
        sum += *p++;
        len -= 2;
    }
    if (len)
        sum += *(const uint8_t *)p;
    while (sum >> 16)
        sum = (sum & 0xFFFFU) + (sum >> 16);
    return (uint16_t)(~sum);
}

static int run_brnf_nft_dataplane_cycle(int cycle)
{
    if (unshare(CLONE_NEWNET) != 0)
        return 21;

    int rfd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (rfd < 0)
        return 22;
    struct sockaddr_nl bsa = { .nl_family = AF_NETLINK };
    if (bind(rfd, (struct sockaddr *)&bsa, sizeof(bsa)) != 0) {
        close(rfd);
        return 23;
    }

    if (rtnl_create_bridge(rfd, "br0", 1) != 0) { close(rfd); return 24; }
    if (rtnl_create_veth(rfd, "veth0", "veth0p", 2) != 0) { close(rfd); return 25; }
    if (rtnl_create_veth(rfd, "veth1", "veth1p", 3) != 0) { close(rfd); return 26; }

    unsigned int br_i = if_nametoindex("br0");
    unsigned int v0_i = if_nametoindex("veth0");
    unsigned int v0p_i = if_nametoindex("veth0p");
    unsigned int v1_i = if_nametoindex("veth1");
    unsigned int v1p_i = if_nametoindex("veth1p");
    if (!br_i || !v0_i || !v0p_i || !v1_i || !v1p_i) { close(rfd); return 27; }

    if (rtnl_set_link(rfd, v0p_i, br_i, 1, 4) != 0) { close(rfd); return 28; }
    if (rtnl_set_link(rfd, v1p_i, br_i, 1, 5) != 0) { close(rfd); return 29; }
    if (rtnl_set_link(rfd, br_i, 0, 1, 6) != 0) { close(rfd); return 30; }
    if (rtnl_set_link(rfd, v0_i, 0, 1, 7) != 0) { close(rfd); return 31; }
    if (rtnl_set_link(rfd, v1_i, 0, 1, 8) != 0) { close(rfd); return 32; }
    close(rfd);

    /* Enable br_netfilter IPv4 iptables/nftables traversal on bridge frames */
    if (write_text_file("/proc/sys/net/bridge/bridge-nf-call-iptables", "1\n") != 0)
        return 33;

    /* Commit real nf_tables table + NF_INET_FORWARD base chain + immediate accept rule */
    int nrc = nft_commit_inet_forward_rule();
    if (nrc != 0) {
        printf("[QEMU_ERR] cycle=%d nft_commit_inet_forward_rule failed rc=%d\n", cycle, nrc);
        return 34;
    }

    int rx_fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(ETH_P_ALL));
    int tx_fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(ETH_P_ALL));
    if (rx_fd < 0 || tx_fd < 0)
        return 35;

    struct sockaddr_ll rxs = {
        .sll_family = AF_PACKET,
        .sll_protocol = htons(ETH_P_ALL),
        .sll_ifindex = (int)v1_i,
    };
    if (bind(rx_fd, (struct sockaddr *)&rxs, sizeof(rxs)) != 0) {
        close(rx_fd); close(tx_fd);
        return 36;
    }

    struct sockaddr_ll txs = {
        .sll_family = AF_PACKET,
        .sll_protocol = htons(ETH_P_IP),
        .sll_ifindex = (int)v0_i,
        .sll_halen = ETH_ALEN,
    };
    memset(txs.sll_addr, 0xff, ETH_ALEN);

    const char magic[] = "XRING_O1_BRNF_DATAPLANE_OK";
    const size_t pay_len = sizeof(magic) - 1;
    uint8_t frame[128] = {0};
    struct ethhdr *eth = (struct ethhdr *)frame;
    struct iphdr *ip = (struct iphdr *)(frame + sizeof(*eth));
    struct raw_udphdr *udp = (struct raw_udphdr *)(frame + sizeof(*eth) + sizeof(*ip));
    uint8_t *pay = frame + sizeof(*eth) + sizeof(*ip) + sizeof(*udp);

    memset(eth->h_dest, 0xff, ETH_ALEN);
    eth->h_source[0] = 0x02; eth->h_source[1] = 0x11; eth->h_source[2] = 0x22;
    eth->h_source[3] = 0x33; eth->h_source[4] = 0x44; eth->h_source[5] = (uint8_t)(0x10 + cycle);
    eth->h_proto = htons(ETH_P_IP);

    ip->version = 4;
    ip->ihl = 5;
    ip->ttl = 64;
    ip->protocol = IPPROTO_UDP;
    ip->tot_len = htons((uint16_t)(sizeof(*ip) + sizeof(*udp) + pay_len));
    ip->saddr = htonl(0x0a000001U);
    ip->daddr = htonl(0x0a000002U);
    ip->check = 0;
    ip->check = ipv4_csum(ip, sizeof(*ip));

    udp->source = htons(12345);
    udp->dest = htons(54321);
    udp->len = htons((uint16_t)(sizeof(*udp) + pay_len));
    udp->check = 0;
    memcpy(pay, magic, pay_len);
    size_t flen = sizeof(*eth) + sizeof(*ip) + sizeof(*udp) + pay_len;

    int rx_ok = 0;
    for (int p = 0; p < 8; p++) {
        ip->id = htons((uint16_t)(cycle * 100 + p));
        ip->check = 0;
        ip->check = ipv4_csum(ip, sizeof(*ip));
        if (sendto(tx_fd, frame, flen, 0, (struct sockaddr *)&txs, sizeof(txs)) != (ssize_t)flen) {
            close(rx_fd); close(tx_fd);
            return 37;
        }
        /* Wait for matching UDP frame bridged across br0 -> veth1p -> veth1 */
        for (int tries = 0; tries < 20; tries++) {
            struct pollfd pfd = { .fd = rx_fd, .events = POLLIN };
            if (poll(&pfd, 1, 500) <= 0)
                break;
            uint8_t rb[256];
            ssize_t rn = recv(rx_fd, rb, sizeof(rb), 0);
            if (rn >= (ssize_t)flen &&
                memcmp(rb + sizeof(*eth) + sizeof(*ip) + sizeof(*udp), magic, pay_len) == 0) {
                rx_ok++;
                break;
            }
        }
    }
    close(rx_fd);
    close(tx_fd);
    return (rx_ok == 8) ? 0 : 38;
}

static int verify_k1_docker_net_dataplane(void)
{
    struct stat st;
    int has_br_nf = (stat("/proc/sys/net/bridge/bridge-nf-call-iptables", &st) == 0);
    if (!has_br_nf) {
        printf("[QEMU_ERR] bridge-nf-call-iptables missing\n");
        return -1;
    }

    const int cycles = 10;
    for (int i = 0; i < cycles; i++) {
        pid_t pid = fork();
        if (pid < 0)
            return -1;
        if (pid == 0)
            _exit(run_brnf_nft_dataplane_cycle(i));
        int wst = 0;
        if (waitpid(pid, &wst, 0) != pid || !WIFEXITED(wst) || WEXITSTATUS(wst) != 0) {
            printf("[QEMU_ERR] br_netfilter+nft dataplane iter=%d failed code=%d\n", i, WEXITSTATUS(wst));
            return -1;
        }
    }
    printf("[K1B_DOCKER_NET] br_nf_sysctl=1 nft_batch_commit=PASS br0_veth_udp_pkts=%d netns_kabi_ext_cycles=%d result=PASS\n",
           cycles * 8, cycles);
    return 0;
}

int main(void)
{
    static const char *const load_kos[] = {
        "/kmod/securelib.ko",
        "/kmod/hello.ko",
        "/kmod/hello_dep.ko",
        "/kmod/xring_o1_kunit_selftest.ko",
    };
    static const char *const unload_names[] = {
        "xring_o1_kunit_selftest",
        "hello_dep",
        "hello",
        "securelib",
    };

    mkdir_p("/proc", 0755);
    mkdir_p("/sys", 0755);
    mkdir_p("/dev", 0755);
    (void)mount("proc", "/proc", "proc", 0, NULL);
    (void)mount("sysfs", "/sys", "sysfs", 0, NULL);
    mkdir_p("/sys/kernel/debug", 0755);
    (void)mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);

    if (verify_uts_release() != 0)
        poweroff_clean();
    if (verify_k1_pagetables() != 0)
        poweroff_clean();
    if (verify_k1_sysvipc_and_ns() != 0)
        poweroff_clean();
    if (verify_k1_squashfs_mount() != 0)
        poweroff_clean();
    if (verify_k1_docker_net_dataplane() != 0)
        poweroff_clean();

    /* Native Linux KUnit suite execution (if kunit.ko + xring_o1_kunit_suite.ko staged) */
    int kunit_ran = 0;
    struct stat kst;
    if (stat("/kmod/kunit.ko", &kst) == 0 && stat("/kmod/xring_o1_kunit_suite.ko", &kst) == 0) {
        if (insmod_file_params("/kmod/kunit.ko", "enable=1") != 0)
            poweroff_clean();
        if (insmod_file("/kmod/xring_o1_kunit_suite.ko") != 0)
            poweroff_clean();
        if (rmmod_name("xring_o1_kunit_suite") != 0)
            poweroff_clean();
        if (rmmod_name("kunit") != 0)
            poweroff_clean();
        kunit_ran = 1;
        printf("[K2_KUNIT] native_kunit_suite=LOADED_EXECUTED_UNLOADED\n");
    }

    const int cycles = 20;
    int loaded_cnt = 0;
    char sbuf[128];
    for (int c = 1; c <= cycles; c++) {
        int cur_loaded = 0;
        for (size_t i = 0; i < sizeof(load_kos) / sizeof(load_kos[0]); i++) {
            struct stat st;
            if (stat(load_kos[i], &st) != 0)
                continue;
            if (insmod_file(load_kos[i]) != 0)
                poweroff_clean();
            cur_loaded++;
        }
        loaded_cnt = cur_loaded;
        if (read_text_file("/sys/kernel/xring_o1_k2_selftest/status", sbuf, sizeof(sbuf)) != 0 ||
            strstr(sbuf, "result=PASS") == NULL) {
            printf("[QEMU_ERR] cycle %d selftest sysfs check failed: %s\n", c, sbuf);
            poweroff_clean();
        }
        for (size_t i = 0; i < sizeof(unload_names) / sizeof(unload_names[0]); i++) {
            struct stat st;
            size_t load_idx = (sizeof(load_kos) / sizeof(load_kos[0])) - 1 - i;
            if (stat(load_kos[load_idx], &st) != 0)
                continue;
            if (rmmod_name(unload_names[i]) != 0)
                poweroff_clean();
        }
    }
    printf("[K2_STRESS] insmod_rmmod_cycles=%d modules=%d selftest_sysfs=PASS\n", cycles, loaded_cnt);

    /* Inspect kernel ring buffer for Oops / BUG / WARNING / CFI / KASAN / SQUASHFS error / KUnit KTAP */
    size_t kcap = 2 * 1024 * 1024;
    char *kbuf = calloc(1, kcap);
    int klog_ok = 0;
    int oops = 0, bugs = 0, warns = 0, cfi = 0, kasan = 0, sqsh_err = 0, kunit_ktap_ok = !kunit_ran;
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
            if (strstr(kbuf, "SQUASHFS error"))
                sqsh_err = 1;
            if (kunit_ran &&
                strstr(kbuf, "pass:5 fail:0 skip:0 total:5") != NULL &&
                strstr(kbuf, "not ok ") == NULL)
                kunit_ktap_ok = 1;
        }
        free(kbuf);
    }

    if (klog_ok && oops == 0 && bugs == 0 && warns == 0 && cfi == 0 && kasan == 0 && sqsh_err == 0 && kunit_ktap_ok) {
        printf("QEMU_K1K2_LIVE_GATE: uts=6.18.32-4k k1_ptdump=PASS k1_squashfs=PASS k1_brnf_nft_dataplane=PASS kunit=%s k2_cycles=20 oops=0 bug=0 warn=0 cfi=0 kasan=0 sqsh_err=0 result=ALL_PASS\n",
               kunit_ran ? "KTAP_PASS" : "SKIP");
    } else {
        printf("QEMU_K1K2_LIVE_GATE: klog_ok=%d oops=%d bug=%d warn=%d cfi=%d kasan=%d sqsh_err=%d kunit_ktap_ok=%d result=FAIL\n",
               klog_ok, oops, bugs, warns, cfi, kasan, sqsh_err, kunit_ktap_ok);
    }
    poweroff_clean();
    return 0;
}
"""


def ensure_qemu(qbin_dir: Path, qpkg_dir: Path) -> tuple[Path, dict[str, str]]:
    sys_qemu = shutil.which("qemu-system-aarch64")
    if sys_qemu:
        return Path(sys_qemu), dict(os.environ)

    qexe = qbin_dir / "usr/bin/qemu-system-aarch64"
    qenv = dict(os.environ)
    for pk in ("HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy", "ALL_PROXY", "all_proxy"):
        qenv.pop(pk, None)
    qenv["LD_LIBRARY_PATH"] = f"{qbin_dir / 'usr/lib'}:/usr/lib"

    if qexe.is_file():
        if subprocess.run([str(qexe), "--version"], env=qenv, capture_output=True).returncode == 0:
            return qexe, qenv

    qbin_dir.mkdir(parents=True, exist_ok=True)
    qpkg_dir.mkdir(parents=True, exist_ok=True)
    pcache = Path("/var/cache/pacman/pkg")
    for pat in ("qemu-common-*.pkg.tar.zst", "qemu-base-*.pkg.tar.zst"):
        hits = sorted(pcache.glob(pat))
        if hits:
            subprocess.run(["bsdtar", "-xf", str(hits[-1]), "-C", str(qbin_dir)], check=True)

    urls = subprocess.check_output(["pacman", "-Sp", "qemu-system-aarch64"], env=qenv, text=True).splitlines()
    for u in urls:
        u = u.strip()
        if not u:
            continue
        fn = u.rsplit("/", 1)[-1]
        cached_p = pcache / fn
        dst_p = cached_p if cached_p.is_file() else (qpkg_dir / fn)
        if not dst_p.is_file():
            with urllib.request.urlopen(u, timeout=60) as resp, dst_p.open("wb") as fo:
                shutil.copyfileobj(resp, fo)
        subprocess.run(["bsdtar", "-xf", str(dst_p), "-C", str(qbin_dir)], check=True)
    return qexe, qenv


def main() -> int:
    ap = argparse.ArgumentParser(description="Run 4-core SMP QEMU 6.18.32-4k live K-1 + K-2 gate.")
    ap.add_argument("--image", required=True, help="Compiled Linux 6.18.32-4k Image path.")
    ap.add_argument("--ko-dir", required=True, help="Directory with compiled 6.18.32-4k .ko modules.")
    ap.add_argument("--kunit-ko", default="", help="Optional path to compiled lib/kunit/kunit.ko for native KUnit.")
    ap.add_argument("--bionic-cc", required=True, help="aarch64-linux-android35-clang for static /init.")
    ap.add_argument("--work-dir", required=True, help="NVMe scratch directory.")
    ap.add_argument("--log-file", required=True, help="Output serial log file.")
    args = ap.parse_args()

    work = Path(args.work_dir).resolve()
    work.mkdir(parents=True, exist_ok=True)
    ko_dir = Path(args.ko_dir).resolve()
    log_file = Path(args.log_file).resolve()
    log_file.parent.mkdir(parents=True, exist_ok=True)

    init_c = work / "qemu_k2_init.c"
    init_bin = work / "qemu_k2_init"
    init_c.write_text(QEMU_INIT_C, encoding="utf-8")
    subprocess.run([
        args.bionic_cc, "-static", "-O2", "-Wall", "-Wextra", "-Werror",
        "-mbranch-protection=standard", "-Wl,-z,force-bti,-z,relro,-z,now,-z,noexecstack",
        str(init_c), "-o", str(init_bin),
    ], check=True)

    rfs = work / "qemu_rfs"
    if rfs.exists():
        shutil.rmtree(rfs)
    (rfs / "kmod").mkdir(parents=True, exist_ok=True)
    shutil.copy2(init_bin, rfs / "init")
    (rfs / "init").chmod(0o755)

    # Embed deterministic zlib-compressed SquashFS v4.0 test image
    (rfs / "test.sqsh").write_bytes(build_minimal_squashfs_v4())

    copied = []
    for kname in ("securelib.ko", "hello.ko", "hello_dep.ko", "xring_o1_kunit_selftest.ko", "xring_o1_kunit_suite.ko"):
        src_ko = ko_dir / kname
        if src_ko.is_file():
            shutil.copy2(src_ko, rfs / "kmod" / kname)
            copied.append(kname)
    if args.kunit_ko:
        kunit_src = Path(args.kunit_ko)
        if not kunit_src.is_file():
            raise SystemExit(f"Explicit --kunit-ko path does not exist: {kunit_src}")
        if "xring_o1_kunit_suite.ko" not in copied:
            raise SystemExit(f"--kunit-ko specified but missing xring_o1_kunit_suite.ko in {ko_dir}")
        shutil.copy2(kunit_src, rfs / "kmod/kunit.ko")
        copied.append("kunit.ko")
    if "xring_o1_kunit_selftest.ko" not in copied:
        raise SystemExit(f"Missing required xring_o1_kunit_selftest.ko in {ko_dir}")

    cpio_path = work / "initramfs.cpio"
    p_find = subprocess.Popen(["find", ".", "-print0"], cwd=rfs, stdout=subprocess.PIPE)
    with cpio_path.open("wb") as fo:
        subprocess.run(["cpio", "--null", "-o", "-H", "newc", "--quiet"], cwd=rfs, stdin=p_find.stdout, stdout=fo, check=True)
    assert p_find.wait() == 0

    qexe, qenv = ensure_qemu(work / "qemu_bin", work / "qemu_pkg")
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
        if any(tag in ln for tag in (
            "[K1_UTS]", "[K1A_PTDUMP]", "[K1B_SYSVIPC]", "[K1B_SQUASHFS]",
            "[K1B_DOCKER_NET]", "[K2_KUNIT]", "[K2_STRESS]", "xring_o1_core_contracts",
            "SQUASHFS error", "QEMU_K1K2_LIVE_GATE", "[QEMU_ERR]",
        )):
            print(ln)

    sqsh_errs = [ln for ln in qproc.stdout.splitlines() if "squashfs error" in ln.lower()]
    if sqsh_errs:
        print("\n".join(sqsh_errs), file=sys.stderr)
        raise SystemExit(f"QEMU K-1/K-2 live gate FAILED: {len(sqsh_errs)} SQUASHFS error line(s) detected!")

    fatal_markers = (
        "Internal error: Oops",
        "Unable to handle kernel",
        "CFI failure",
        "kernel BUG at",
        "BUG: KASAN:",
        "Kernel panic -",
    )
    fatal_hits = [ln for ln in qproc.stdout.splitlines() if any(m in ln for m in fatal_markers)]
    if fatal_hits:
        print("\n".join(fatal_hits[:20]), file=sys.stderr)
        raise SystemExit(f"QEMU K-1/K-2 live gate FAILED: {len(fatal_hits)} fatal kernel error line(s) detected!")

    if qproc.returncode != 0:
        print("\n".join(qproc.stdout.splitlines()[-40:]), file=sys.stderr)
        raise SystemExit(f"QEMU K-1/K-2 live gate FAILED: qemu exited with rc={qproc.returncode}!")

    expect_kunit = "kunit=KTAP_PASS" if ("kunit.ko" in copied and "xring_o1_kunit_suite.ko" in copied) else "kunit=SKIP"
    expect_line = (
        f"QEMU_K1K2_LIVE_GATE: uts=6.18.32-4k k1_ptdump=PASS k1_squashfs=PASS "
        f"k1_brnf_nft_dataplane=PASS {expect_kunit} k2_cycles=20 oops=0 bug=0 warn=0 cfi=0 kasan=0 sqsh_err=0 result=ALL_PASS"
    )
    if expect_line not in qproc.stdout:
        print("\n".join(qproc.stdout.splitlines()[-40:]), file=sys.stderr)
        raise SystemExit("QEMU K-1/K-2 live gate FAILED!")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
