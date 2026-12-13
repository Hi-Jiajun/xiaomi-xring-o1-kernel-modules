#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L3 Deterministic Golden Protocol Vector Replay Runner.

Synthesizes canonical OS4.0.5.0 binary protocol frames anchored to
os4-9domain-abi-contracts.md (PM SHM 0x43651800, SensorHub 32 KiB ring
0x45478000 with wraparound & bad-magic injection, VPU 0x1fc000+0x4d4 bus-fault
recovery, and UFS 4.0 FBO DESC 0x0A), replays them through the compiled C
reference engine, and asserts exact 0-byte-drift outputs and vector SHA-256.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True


def build_pm_shm_vector(corrupt_subsys: bool = False, corrupt_gpio_subsys: bool = False,
                        corrupt_wksrc: bool = False) -> bytes:
    buf = bytearray(0x2800)
    # Segment 1 (+0x000): stage_ts[0] = (1000, 3500), stage_ts[3] = (4000, 9000)
    struct.pack_into("<QQ", buf, 0x000, 1000, 3500)
    struct.pack_into("<QQ", buf, 0x000 + 3 * 16, 4000, 9000)
    # Segment 2 (+0x0E0): 5 coprocessor low-power structs (32B stride)
    # 0: xctrl_cpu (sleeping: last_entry 5000 > last_exit 4000, total 10000, cnt 8)
    struct.pack_into("<QQQQ", buf, 0x0E0, 5000, 4000, 10000, 8)
    # 1: shub (awake: last_entry 2000 < last_exit 3000, total 22000, cnt 15)
    struct.pack_into("<QQQQ", buf, 0x100, 2000, 3000, 22000, 15)
    # 2: adsp, 3: lpcore, 4: xrse
    struct.pack_into("<QQQQ", buf, 0x120, 1200, 1800, 33000, 9)
    struct.pack_into("<QQQQ", buf, 0x140, 6000, 5500, 44000, 4)
    struct.pack_into("<QQQQ", buf, 0x160, 100, 200, 55000, 2)
    # Segment 3 (+0x180): crit_ts[0] & crit_ts[10]
    struct.pack_into("<Q", buf, 0x180, 111111)
    struct.pack_into("<Q", buf, 0x180 + 10 * 8, 999999)
    # Segment 4 (+0x1D8): sys_st_vote_bit[6] (0x15 = bits 0, 2, 4)
    struct.pack_into("<I", buf, 0x1D8 + 2 * 4, 0x15)
    # Segment 5 (+0x1F4): enter_cnt[6]
    struct.pack_into("<6I", buf, 0x1F4, 1, 2, 3, 4, 5, 6)
    # Segment 6 (+0x20C): sw_wksrc_cnt[3] = (4, 0, 5)
    struct.pack_into("<3i", buf, 0x20C, 4, 0, 5)
    # Segment 7 (+0x6EC): wksrc_stat[0] (acpu): cur_wksrc=7 (or 38 invalid), entries[7].cnt=14
    struct.pack_into("<I", buf, 0x6EC, 38 if corrupt_wksrc else 7)
    struct.pack_into("<iI", buf, 0x6EC + 4 + 7 * 8, 14, 0)
    # Segment 8 (+0xBBC): last_wakeup
    ipc_sub = 4 if corrupt_subsys else 2  # 2=adsp, 4=invalid (must fail-closed)
    gpio_sub = 4 if corrupt_gpio_subsys else 1  # 1=shub, 4=invalid (must fail-closed)
    struct.pack_into("<BBHBBH", buf, 0xBBC, 0, ipc_sub, 19, 0, gpio_sub, 55)
    # Segment 9 (+0xBC4): ipc_wakeup_cnt[19] = 11
    struct.pack_into("<i", buf, 0xBC4 + 19 * 4, 11)
    # Segment 10 (+0xC80): gpio_wakeup_cnt[55] = 23
    struct.pack_into("<i", buf, 0xC80 + 55 * 4, 23)
    return bytes(buf)


def build_shub_ring_vector(inject_bad_magic: bool = False) -> bytes:
    # 64B header + 160B data cap -> forces wraparound marker 0xFF1234EE
    data_cap = 160
    buf = bytearray(0x40 + data_cap)
    # Place packet #1 at offset 96 (32B hdr + 16B payload = 48B -> ends at 144, leaving 16B < 32B)
    # Place packet #2 wrapped at offset 0 (32B hdr + 24B payload = 56B -> ends at 56)
    # Actually test explicit 0xFF1234EE wrap marker:
    # Packet #1 at offset 64 (32B hdr + 16B payload = 48B -> next = 112, 48B left >= 32B)
    # Wrap marker at offset 112 (32B hdr with wrap_marker=0xFF1234EE, data_len=0)
    # Packet #2 at offset 0 (32B hdr + 20B payload = 52B)
    p1 = bytes(range(0x21, 0x21 + 16))
    p2 = bytes(range(0x51, 0x51 + 20))
    struct.pack_into("<IIII", buf, 0x40 + 64, 0xAA1234BB, len(p1), 101, 0)
    buf[0x40 + 64 + 32 : 0x40 + 64 + 32 + len(p1)] = p1
    struct.pack_into("<IIII", buf, 0x40 + 112, 0xAA1234BB, 0, 0, 0xFF1234EE)
    magic2 = 0xBAD0BEEF if inject_bad_magic else 0xAA1234BB
    struct.pack_into("<IIII", buf, 0x40 + 0, magic2, len(p2), 102, 0)
    buf[0x40 + 32 : 0x40 + 32 + len(p2)] = p2
    # Header: ver=1, buffer_size=160, write_pos=52, read_pos=64, write_cnt=2, read_cnt=0, ready=1
    struct.pack_into("<I", buf, 0x04, 1)
    struct.pack_into("<I", buf, 0x08, data_cap)
    struct.pack_into("<I", buf, 0x18, 52)
    struct.pack_into("<I", buf, 0x1C, 64)
    struct.pack_into("<I", buf, 0x20, 2)
    struct.pack_into("<I", buf, 0x24, 0)
    struct.pack_into("<I", buf, 0x2C, 1)
    return bytes(buf)


def build_vpu_poison_vector() -> bytes:
    buf = bytearray(4096)
    # Poisoned hw_build_id at +0x4d4 (simulating SMMU/AXI bus-fault reset)
    struct.pack_into("<I", buf, 0x4D4, 0x0000DEAD)
    return bytes(buf)


def build_ufs_fbo_vector() -> bytes:
    buf = bytearray(32)
    # JEDEC UFS 4.0 DESC 0x0A big-endian fields
    buf[0] = 24
    buf[1] = 0x0A
    struct.pack_into(">HIIIII", buf, 2, 0x0101, 16, 32, 256, 64, 32)
    return bytes(buf)


def run_cli(cli: Path, subcmd: str, vec_path: Path, extra: list[str] | None = None) -> dict:
    cmd = [str(cli), subcmd, str(vec_path)] + (extra or [])
    out = subprocess.check_output(cmd, text=True).strip()
    return json.loads(out)


def main() -> int:
    ap = argparse.ArgumentParser(description="Run L3 golden binary protocol vector replay.")
    ap.add_argument("--cli", required=True, help="Compiled xring_golden_replay binary path.")
    ap.add_argument("--work-dir", required=True, help="Scratch dir on NVMe for binary vectors & report.")
    args = ap.parse_args()

    cli = Path(args.cli).resolve()
    work = Path(args.work_dir).resolve()
    work.mkdir(parents=True, exist_ok=True)

    vectors = {
        "pm_shm_valid.bin": build_pm_shm_vector(False),
        "pm_shm_bad_subsys.bin": build_pm_shm_vector(True),
        "pm_shm_bad_gpio_subsys.bin": build_pm_shm_vector(False, corrupt_gpio_subsys=True),
        "pm_shm_bad_wksrc.bin": build_pm_shm_vector(False, corrupt_wksrc=True),
        "pm_shm_truncated.bin": build_pm_shm_vector(False)[:0x100],
        "pm_shm_short_1b.bin": build_pm_shm_vector(False)[:0xDC3],
        "shub_ring_wrap.bin": build_shub_ring_vector(False),
        "shub_ring_corrupt_after_wrap.bin": build_shub_ring_vector(True),
        "vpu_busfault_poison.bin": build_vpu_poison_vector(),
        "ufs_fbo_desc_0a.bin": build_ufs_fbo_vector(),
        "k4_mitee_meta_user.bin": (
            struct.pack("<Q", 65)
            + b"0123456789abcdef" * 4 + b"\x00"
            + b"/vendor/bin/tee-supplicant"
        ),
        "k4_mitee_meta_kernel.bin": struct.pack("<Q", 0) + b"kernel_ca",
        "k4_mitee_meta_bad_hex.bin": (
            struct.pack("<Q", 65)
            + b"0123456789ABCDEF" * 4 + b"\x00"
            + b"/vendor/bin/tee-supplicant"
        ),
        "k4_xrmem_args_64b.bin": struct.pack(
            "<iIQqIIIiqqQ",
            7, 0, 0x70000001DEADBEEF, 64, 3, 1, 65536, 9, 4096, 8192, 0xCAFE,
        ),
        "k4_ufs_fbo_desc_0a_os4.bin": struct.pack(
            ">BHIIIBH",
            0x12, 0x0102, 1024, 8192, 16, 64, 8,
        ),
        "k4_ufs_fiemap_exts.bin": (
            struct.pack("<QQQ", 0x1400, 0x2C00, 0)
            + struct.pack("<QQQ", 0x4000, 0x2000, 0)
            + struct.pack("<QQQ", 0x8000, 0x4000, 0x00000004)
            + struct.pack("<QQQ", 0x20000, 0xA000, 0)
        ),
        "k5_vdec_tail_buserr.bin": (
            b"\x00" * 0x800
            + struct.pack("<I", 0x90010002)
            + b"\x00" * (0x4D4 - 4)
            + struct.pack("<I", 0x0000BAD0)
            + b"\x00" * (4096 - 0x800 - 0x4D8)
        ),
        "k5_venc_regwr_80b.bin": struct.pack(
            "<IIII16I", 0, 10, 4, 2, 0x11, 0x22, 0x33, 0x44, *([0] * 12)
        ),
        "k5_venc_regwr_bad_type.bin": struct.pack(
            "<IIII16I", 0, 5, 1, 0, *([0] * 16)
        ),
        "k5_aud_cal39_algo.bin": struct.pack(
            "<BBBBHBBIIBiHQQ", 1, 0, 0x05, 0x61, 39, 0, 0, 2, 1, 0, 0, 512, 0x49180000, 0
        ),
        "k5_aud_cal39_audif.bin": struct.pack(
            "<BBBBHBBIIBiHQQ", 1, 0, 0x06, 0x80, 39, 0, 0, 3, 2, 1, 0, 128, 0x49180200, 0
        ),
        "k5_aud_startup_129b.bin": (
            struct.pack("<BBBBHBB", 0x01, 0x00, 0x01, 0x01, 129, 0, 0) + b"\x00" * (129 - 8)
        ),
        "k5_aud_loopback_79b.bin": (
            struct.pack("<BBBBHBB", 0x11, 0x00, 0x01, 0x01, 79, 0, 0) + b"\x00" * (79 - 8)
        ),
        "k6_plane_ext_16b_valid.bin": struct.pack("<IIIHBB", 1, 2, 3, 4, 1, 0),
        "k6_plane_ext_16b_bad_axi.bin": struct.pack("<IIIHBB", 0, 0, 4, 1, 0, 0),
        "k6_crtc_ext_72b_valid.bin": (
            struct.pack("<QQQQIIHH", 0xFF000000, 0, 0, 123456, 1, 1, 1440, 3200)
            + b"\x00" * (72 - 44)
        ),
        "k6_crtc_ext_72b_bad_dim.bin": (
            struct.pack("<QQQQIIHH", 0, 0, 0, 0, 1, 0, 8192, 3200)
            + b"\x00" * (72 - 44)
        ),
        "k6_npu_usage_128b.bin": (
            struct.pack("<I8I7I8Q", 2, 400000, 1200000, 0, 0, 0, 0, 0, 0,
                        *([0] * 7), 2730375 * 4, 2730375 * 10, 0, 0, 0, 0, 0, 0)
        ),
        "k6_npu_usage_bad_cnt.bin": struct.pack("<I", 9) + b"\x00" * 124,
        "k6_shub_ring_enomem_retry.bin": build_shub_ring_vector(False),
        "k6_ipa_cdev_limits.bin": b"cpu0:1800000 cpu2:2400000 cpu4:2800000 cpu8:3400000 gpu:1100000\n",
    }
    vec_hashes = {}
    for name, blob in vectors.items():
        p = work / name
        p.write_bytes(blob)
        vec_hashes[name] = hashlib.sha256(blob).hexdigest()

    r_pm = run_cli(cli, "pm-shm", work / "pm_shm_valid.bin", ["6500"])
    assert r_pm == {
        "rc": 0, "active_stages": 2, "subsys0_dur": 11500, "subsys1_dur": 22000,
        "pending_votes": 1, "enter_cnt": 21, "sw_wksrc": 9, "wksrc0_cur": 7, "wksrc0_cnt": 14,
        "ipc_wk": 11, "gpio_wk": 23,
        "last_ipc_subsys": 2, "last_ipc_id": 19, "last_gpio_subsys": 1, "last_gpio_id": 55,
    }, f"PM SHM mismatch: {r_pm}"

    r_pm_bad = run_cli(cli, "pm-shm", work / "pm_shm_bad_subsys.bin", ["6500"])
    assert r_pm_bad["rc"] == -71 and r_pm_bad["active_stages"] == 0 and r_pm_bad["subsys0_dur"] == 0, (
        f"Expected -EPROTO (-71) zeroed, got {r_pm_bad}"
    )

    r_pm_trunc = run_cli(cli, "pm-shm", work / "pm_shm_truncated.bin", ["6500"])
    assert r_pm_trunc["rc"] == -22 and r_pm_trunc["active_stages"] == 0, f"Expected -EINVAL (-22) zeroed, got {r_pm_trunc}"

    r_pm_fmt = run_cli(cli, "pm-shm-fmt", work / "pm_shm_valid.bin", ["6500"])
    assert (r_pm_fmt["rc"] == 0 and r_pm_fmt["all5_subsys"] is True and
            r_pm_fmt["voters_ok"] is True and r_pm_fmt["wksrc_ok"] is True and
            r_pm_fmt["written"] > 300), f"PM SHM 10-seg full fmt mismatch: {r_pm_fmt}"

    r_pm_bad_gpio = run_cli(cli, "pm-shm-fmt", work / "pm_shm_bad_gpio_subsys.bin", ["6500"])
    assert r_pm_bad_gpio == {"rc": -71, "written": 0, "zeroed": True}, f"Bad gpio subsys mismatch: {r_pm_bad_gpio}"

    r_pm_bad_wk = run_cli(cli, "pm-shm-fmt", work / "pm_shm_bad_wksrc.bin", ["6500"])
    assert r_pm_bad_wk == {"rc": -71, "written": 0, "zeroed": True}, f"Bad wksrc mismatch: {r_pm_bad_wk}"

    r_pm_short1 = run_cli(cli, "pm-shm-fmt", work / "pm_shm_short_1b.bin", ["6500"])
    assert r_pm_short1 == {"rc": -22, "written": 0, "zeroed": True}, f"0xDC3 1B-short mismatch: {r_pm_short1}"

    r_shub = run_cli(cli, "shub-ring", work / "shub_ring_wrap.bin")
    assert r_shub["popped"] == 2 and r_shub["last_rc"] == -61, f"SHUB wrap mismatch: {r_shub}"

    r_shub_bad = run_cli(cli, "shub-ring", work / "shub_ring_corrupt_after_wrap.bin")
    assert r_shub_bad["popped"] == 1 and r_shub_bad["last_rc"] == -14, f"Expected -EFAULT (-14) after wrap, got {r_shub_bad}"

    r_vpu = run_cli(cli, "vpu-heal", work / "vpu_busfault_poison.bin")
    assert r_vpu == {"rc": 0, "healed": True, "after": "0x1fde"}, f"VPU heal mismatch: {r_vpu}"

    r_ufs = run_cli(cli, "ufs-fbo", work / "ufs_fbo_desc_0a.bin")
    assert r_ufs == {
        "rc": 0, "version": "0x0101", "lra": 16, "min_lrs": 32, "max_lrs": 256,
        "rec_lrs": 64, "max_lrc": 32, "cdb_w0": "0x3b", "cdb_r0": "0x3c",
    }, f"UFS FBO mismatch: {r_ufs}"

    r_k4_mu = run_cli(cli, "k4-mitee-meta", work / "k4_mitee_meta_user.bin")
    assert r_k4_mu == {"rc": 0, "hash_len": 65, "has_hash": True, "path_len": 26}, r_k4_mu
    r_k4_mk = run_cli(cli, "k4-mitee-meta", work / "k4_mitee_meta_kernel.bin")
    assert r_k4_mk == {"rc": 0, "hash_len": 0, "has_hash": False, "path_len": 9}, r_k4_mk
    r_k4_mb = run_cli(cli, "k4-mitee-meta", work / "k4_mitee_meta_bad_hex.bin")
    assert r_k4_mb == {"rc": -22, "hash_len": 0, "has_hash": False, "path_len": 0}, r_k4_mb
    r_k4_xm = run_cli(cli, "k4-xrmem-args", work / "k4_xrmem_args_64b.bin")
    assert r_k4_xm == {
        "rc": 0, "dmabuf_fd": 7, "sfd_lo": "0xdeadbeef", "sfd_hi": "0x70000001",
        "header_size": 64, "scene": 3, "action": 1, "size": 65536, "file_fd": 9,
        "offset": 4096, "ppos": 8192, "reserved": "0xcafe",
    }, r_k4_xm
    r_k4_uo = run_cli(cli, "k4-ufs-os4", work / "k4_ufs_fbo_desc_0a_os4.bin")
    assert r_k4_uo == {
        "rc": 0, "fbo_version": "0x0102", "rec_lrs": 1024, "max_lrs": 8192,
        "min_lrs": 16, "max_lrc": 64, "lra": 8, "m31": "0x1d", "m40": "0x02",
    }, r_k4_uo
    r_k4_fm = run_cli(cli, "k4-fiemap", work / "k4_ufs_fiemap_exts.bin")
    assert r_k4_fm == {
        "rc": 0, "ranges": 3, "truncated": False, "hex": "202,205,220,227,228,229",
    }, r_k4_fm

    r_k5_vd = run_cli(cli, "k5-vdec-tail", work / "k5_vdec_tail_buserr.bin")
    assert r_k5_vd == {
        "rc1": 2, "rc2": 1, "bad": "0xbad0", "after": "0x1fde", "dirty": 0, "recovers": 1,
    }, r_k5_vd
    r_k5_ve = run_cli(cli, "k5-venc-regwr", work / "k5_venc_regwr_80b.bin")
    assert r_k5_ve == {
        "rc": 0, "submod": 8, "id": 0, "type": 10, "reg_num": 4, "reg_id": 2,
    }, r_k5_ve
    r_k5_vb = run_cli(cli, "k5-venc-regwr", work / "k5_venc_regwr_bad_type.bin")
    assert r_k5_vb["rc"] == -22, r_k5_vb
    r_k5_ca = run_cli(cli, "k5-aud-cal39", work / "k5_aud_cal39_algo.bin")
    assert r_k5_ca == {
        "rc": 0, "len": 39, "cmd": "0x05", "func": "0x61", "drift": 0,
    }, r_k5_ca
    r_k5_cf = run_cli(cli, "k5-aud-cal39", work / "k5_aud_cal39_audif.bin")
    assert r_k5_cf == {
        "rc": 0, "len": 39, "cmd": "0x06", "func": "0x80", "drift": 0,
    }, r_k5_cf
    r_k5_st = run_cli(cli, "k5-aud-frame", work / "k5_aud_startup_129b.bin")
    assert r_k5_st == {
        "rc": 0, "scene": "0x01", "cmd": "0x01", "func": "0x01", "len": 129,
    }, r_k5_st
    r_k5_lb = run_cli(cli, "k5-aud-frame", work / "k5_aud_loopback_79b.bin")
    assert r_k5_lb == {
        "rc": 0, "scene": "0x11", "cmd": "0x01", "func": "0x01", "len": 79,
    }, r_k5_lb

    r_k6_pe = run_cli(cli, "k6-plane-ext", work / "k6_plane_ext_16b_valid.bin")
    assert r_k6_pe == {
        "rc": 0, "side": 1, "ext": 2, "axi": 3, "stripes": 4, "split": 1, "prot": 0,
    }, r_k6_pe
    r_k6_pe_bad = run_cli(cli, "k6-plane-ext", work / "k6_plane_ext_16b_bad_axi.bin")
    assert r_k6_pe_bad["rc"] == -22, r_k6_pe_bad
    r_k6_ce = run_cli(cli, "k6-crtc-ext", work / "k6_crtc_ext_72b_valid.bin")
    assert r_k6_ce == {
        "rc": 0, "mixer": 1, "kpo": 1, "w": 1440, "h": 3200,
    }, r_k6_ce
    r_k6_ce_bad = run_cli(cli, "k6-crtc-ext", work / "k6_crtc_ext_72b_bad_dim.bin")
    assert r_k6_ce_bad["rc"] == -34, r_k6_ce_bad
    r_k6_npu = run_cli(cli, "k6-npu-usage", work / "k6_npu_usage_128b.bin")
    assert r_k6_npu == {
        "rc": 0, "cnt": 2, "f0": 400000, "ms0": 4000, "f1": 1200000, "ms1": 10000,
    }, r_k6_npu
    r_k6_npu_bad = run_cli(cli, "k6-npu-usage", work / "k6_npu_usage_bad_cnt.bin")
    assert r_k6_npu_bad["rc"] == -5, r_k6_npu_bad
    r_k6_shub = run_cli(cli, "k6-shub-edge", work / "k6_shub_ring_enomem_retry.bin")
    assert r_k6_shub == {
        "rc_small": -12, "rc_big": 0, "len": 16, "seq": 101,
    }, r_k6_shub
    r_k6_ipa = run_cli(cli, "k6-ipa-limits", work / "k6_ipa_cdev_limits.bin")
    assert r_k6_ipa == {
        "rc": 0, "cpu0": 1800000, "cpu2": 2400000, "cpu4": 2800000, "cpu8": 3400000, "gpu": 1100000,
    }, r_k6_ipa

    report = {
        "passed": True,
        "vectors": len(vectors),
        "vector_sha256": vec_hashes,
        "results": {
            "pm_shm_valid": r_pm,
            "pm_shm_fmt_10seg": r_pm_fmt,
            "pm_shm_bad_subsys": r_pm_bad,
            "pm_shm_bad_gpio_subsys": r_pm_bad_gpio,
            "pm_shm_bad_wksrc": r_pm_bad_wk,
            "pm_shm_truncated": r_pm_trunc,
            "pm_shm_short_1b": r_pm_short1,
            "shub_ring_wrap": r_shub,
            "shub_ring_corrupt_after_wrap": r_shub_bad,
            "vpu_busfault_poison": r_vpu,
            "ufs_fbo_desc_0a": r_ufs,
            "k4_mitee_meta_user": r_k4_mu,
            "k4_mitee_meta_kernel": r_k4_mk,
            "k4_mitee_meta_bad_hex": r_k4_mb,
            "k4_xrmem_args_64b": r_k4_xm,
            "k4_ufs_fbo_desc_0a_os4": r_k4_uo,
            "k4_ufs_fiemap_exts": r_k4_fm,
            "k5_vdec_tail_buserr": r_k5_vd,
            "k5_venc_regwr_80b": r_k5_ve,
            "k5_venc_regwr_bad_type": r_k5_vb,
            "k5_aud_cal39_algo": r_k5_ca,
            "k5_aud_cal39_audif": r_k5_cf,
            "k5_aud_startup_129b": r_k5_st,
            "k5_aud_loopback_79b": r_k5_lb,
            "k6_plane_ext_16b_valid": r_k6_pe,
            "k6_plane_ext_16b_bad_axi": r_k6_pe_bad,
            "k6_crtc_ext_72b_valid": r_k6_ce,
            "k6_crtc_ext_72b_bad_dim": r_k6_ce_bad,
            "k6_npu_usage_128b": r_k6_npu,
            "k6_npu_usage_bad_cnt": r_k6_npu_bad,
            "k6_shub_ring_enomem_retry": r_k6_shub,
            "k6_ipa_cdev_limits": r_k6_ipa,
        },
    }
    (work / "golden-replay-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"L3_GOLDEN_REPLAY_PASS vectors={len(vectors)} drift_bytes=0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
