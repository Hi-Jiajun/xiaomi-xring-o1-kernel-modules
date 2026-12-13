#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""L2 Verification: pahole 12-struct DWARF layout parity + MT6639 gen4m
regulatory binary audit + xr_cpuidle zero-mape_hrtimer + stock export CRC check.
"""
from __future__ import annotations

import argparse
import json
import re
import struct
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

PAHOLE_STRUCTS = (
    "module",
    "sk_buff",
    "net_device",
    "napi_struct",
    "pci_dev",
    "platform_device",
    "device",
    "timer_list",
    "hrtimer",
    "work_struct",
    "delayed_work",
    "task_struct",
)


def pahole_size_and_fields(elf_path: Path, struct_name: str) -> tuple[int | None, int | None]:
    proc = subprocess.run(
        ["pahole", "-C", struct_name, str(elf_path)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    )
    if proc.returncode != 0 or not proc.stdout.strip():
        return None, None
    # Match outer struct summary line (single-tab indent at end of struct body).
    hits = re.findall(
        r"^\t/\*\s*size:\s*(\d+),\s*cachelines:\s*\d+,\s*members:\s*(\d+)\s*\*/",
        proc.stdout,
        re.M,
    )
    if not hits:
        hits = re.findall(r"/\*\s*size:\s*(\d+),.*?members:\s*(\d+)", proc.stdout)
    if not hits:
        return None, None
    sz_s, mem_s = hits[-1]
    return int(sz_s), int(mem_s)


def extract_sym_bytes(ko_path: Path, sym_name: str, llvm_nm: Path, llvm_objcopy: Path) -> bytes | None:
    out = subprocess.check_output(
        [str(llvm_nm), "--print-size", "--defined-only", "-S", str(ko_path)],
        text=True,
    )
    for ln in out.splitlines():
        parts = ln.split()
        if len(parts) >= 4 and parts[3] == sym_name:
            addr = int(parts[0], 16)
            size = int(parts[1], 16)
            stype = parts[2]
            sec = ".rodata" if stype in ("r", "R") else ".data"
            # Read exact section from readelf
            raw_sec = subprocess.check_output(
                [str(llvm_objcopy), f"--dump-section={sec}=/dev/stdout", str(ko_path)],
                stderr=subprocess.DEVNULL,
            )
            if addr + size <= len(raw_sec):
                return raw_sec[addr : addr + size]
    return None


def get_sym_info_readelf(ko_path: Path, sym_name: str, llvm_readelf: Path, llvm_objcopy: Path) -> tuple[int, bytes] | None:
    out = subprocess.check_output([str(llvm_readelf), "-s", "-W", str(ko_path)], text=True)
    sec_out = subprocess.check_output([str(llvm_readelf), "-S", "-W", str(ko_path)], text=True)
    idx_to_sec: dict[str, tuple[str, str]] = {}
    for ln in sec_out.splitlines():
        m = re.match(r"^\s*\[\s*(\d+)\]\s+(\S+)\s+(\S+)", ln)
        if m:
            idx_to_sec[m.group(1)] = (m.group(2), m.group(3))
    for ln in out.splitlines():
        parts = ln.split()
        if len(parts) >= 8 and parts[7] == sym_name:
            val = int(parts[1], 16)
            sz = int(parts[2], 0)
            ndx = parts[6]
            sec_info = idx_to_sec.get(ndx)
            if not sec_info:
                return None
            sec, stype = sec_info
            if stype == "NOBITS" or sec == ".bss":
                return sz, b"\x00" * sz
            raw = subprocess.check_output(
                [str(llvm_objcopy), f"--dump-section={sec}=/dev/stdout", str(ko_path)],
                stderr=subprocess.DEVNULL,
            )
            return sz, raw[val : val + sz]
    return None


def decode_regdomain(blob: bytes) -> dict:
    # Linux 6.18 arm64 struct ieee80211_regdomain:
    #   +0x00: rcu_head (16B)
    #   +0x10: u32 n_reg_rules
    #   +0x14: char alpha2[4]
    #   +0x18: enum nl80211_dfs_regions dfs_region (4B)
    #   +0x1c: struct ieee80211_reg_rule reg_rules[] (each 0x60 = 96B)
    #     +0x00: freq_range { start_freq_khz, end_freq_khz, max_bandwidth_khz } (12B)
    #     +0x0c: power_rule { max_antenna_gain, max_eirp } (8B)
    #     +0x14..+0x53: wmm_rule (64B)
    #     +0x54: u32 flags
    #     +0x58: u32 dfs_cac_ms
    #     +0x5c: bool has_wmm + 3B pad
    n_rules = struct.unpack_from("<I", blob, 0x10)[0]
    alpha2 = blob[0x14:0x16].decode("latin1")
    dfs = struct.unpack_from("<I", blob, 0x18)[0]
    rules = []
    stride = 0x60
    for i in range(n_rules):
        off = 0x1C + i * stride
        if off + stride > len(blob):
            break
        s_khz, e_khz, bw_khz = struct.unpack_from("<III", blob, off)
        max_ant_gain, max_eirp_mbm = struct.unpack_from("<II", blob, off + 0x0C)
        flags = struct.unpack_from("<I", blob, off + 0x54)[0]
        rules.append({
            "start_mhz": s_khz / 1000.0,
            "end_mhz": e_khz / 1000.0,
            "max_bw_mhz": bw_khz / 1000.0,
            "max_eirp_dbm": max_eirp_mbm / 100.0,
            "flags": hex(flags),
        })
    return {"size": len(blob), "n_reg_rules": n_rules, "alpha2": alpha2, "dfs_region": dfs, "rules": rules}


def parse_ko_versions(ko_path: Path, llvm_objcopy: Path) -> dict[str, str]:
    raw = subprocess.check_output(
        [str(llvm_objcopy), "--dump-section=__versions=/dev/stdout", str(ko_path)],
        stderr=subprocess.DEVNULL,
    )
    out: dict[str, str] = {}
    for off in range(0, len(raw) - 63, 64):
        crc = struct.unpack_from("<Q", raw, off)[0] & 0xFFFFFFFF
        name = raw[off + 8 : off + 64].split(b"\x00", 1)[0].decode("latin1")
        if name:
            out[name] = f"0x{crc:08x}"
    return out


def load_symvers(path: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        cols = ln.split("\t")
        if len(cols) >= 3 and cols[0].startswith("0x"):
            out[cols[1]] = cols[0].lower()
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify K-3 pahole DWARF, MT6639 regdom, cpuidle no-hrtimer, export CRCs.")
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--ko-dir", required=True)
    ap.add_argument("--unstripped-dir", required=True)
    ap.add_argument("--clang-bin", required=True)
    ap.add_argument("--vendor-symvers", required=True)
    ap.add_argument("--local-symvers", default="")
    ap.add_argument("--stock-gen4m", default="")
    ap.add_argument("--cn-ext0-ko", default="", help="Optional CFG_SUPPORT_CN_6G_EXT=0 fallback gen4m .ko to verify default==0.")
    ap.add_argument("--cn-ext1-ko", default="", help="Optional CFG_SUPPORT_CN_6G_EXT=1 gen4m .ko to verify default==1.")
    ap.add_argument("--json", required=True)
    args = ap.parse_args()

    cbin = Path(args.clang_bin).resolve()
    llvm_nm = cbin / "llvm-nm"
    llvm_readelf = cbin / "llvm-readelf"
    llvm_objcopy = cbin / "llvm-objcopy"
    vmlinux = Path(args.vmlinux).resolve()
    ko_dir = Path(args.ko_dir).resolve()
    unstr_dir = Path(args.unstripped_dir).resolve()

    errors: list[str] = []

    # 1. pahole 12-struct DWARF layout parity against vmlinux
    gen4m_unstr = unstr_dir / "wlan_drv_gen4m_eap_6639.unstripped.ko"
    if not gen4m_unstr.is_file():
        gen4m_unstr = ko_dir / "wlan_drv_gen4m_eap_6639.ko"
    pahole_res: dict[str, dict] = {}
    for sname in PAHOLE_STRUCTS:
        v_sz, v_mem = pahole_size_and_fields(vmlinux, sname)
        k_sz, k_mem = pahole_size_and_fields(gen4m_unstr, sname)
        ok = (v_sz is not None) and (k_sz == v_sz) and (k_mem == v_mem)
        pahole_res[sname] = {
            "vmlinux": v_sz, "gen4m": k_sz,
            "vmlinux_members": v_mem, "gen4m_members": k_mem,
            "match": ok,
        }
        if not ok:
            errors.append(
                f"pahole mismatch for struct {sname}: "
                f"vmlinux={v_sz}({v_mem}) gen4m={k_sz}({k_mem})"
            )

    # 2. MT6639 gen4m v4.1 binary regulatory, power table, f1_kalBoostCpu & panel notifier audit
    gen4m_ko = ko_dir / "wlan_drv_gen4m_eap_6639.ko"
    mi_out = subprocess.check_output(["modinfo", str(gen4m_ko)], text=True)
    has_cn_param = "cn_6ghz_ext:" in mi_out
    has_fw_map_param = "cn_fw_domain_us:" in mi_out
    if not has_cn_param:
        errors.append("gen4m missing explicit module_param cn_6ghz_ext")
    if not has_fw_map_param:
        errors.append("gen4m missing explicit module_param cn_fw_domain_us")

    cn_def_info = get_sym_info_readelf(gen4m_ko, "regdom_cn", llvm_readelf, llvm_objcopy)
    cn_ext_info = get_sym_info_readelf(gen4m_ko, "regdom_cn_6g_ext", llvm_readelf, llvm_objcopy)
    us_info = get_sym_info_readelf(gen4m_ko, "regdom_us", llvm_readelf, llvm_objcopy)
    cfg_ops_info = get_sym_info_readelf(gen4m_ko, "mtk_cfg_ops", llvm_readelf, llvm_objcopy)
    cn_param_info = get_sym_info_readelf(gen4m_ko, "cn_6ghz_ext", llvm_readelf, llvm_objcopy)
    fw_map_info = get_sym_info_readelf(gen4m_ko, "cn_fw_domain_us", llvm_readelf, llvm_objcopy)
    ch5g_info = get_sym_info_readelf(gen4m_ko, "mtk_5ghz_channels", llvm_readelf, llvm_objcopy)
    txpwr_info = get_sym_info_readelf(gen4m_ko, "g_rRlmPowerLimitDefault", llvm_readelf, llvm_objcopy)

    cn_def_dec = decode_regdomain(cn_def_info[1]) if cn_def_info else None
    cn_ext_dec = decode_regdomain(cn_ext_info[1]) if cn_ext_info else None
    us_dec = decode_regdomain(us_info[1]) if us_info else None
    cfg_ops_sz = cfg_ops_info[0] if cfg_ops_info else None
    cn_param_default = cn_param_info[1][0] if (cn_param_info and len(cn_param_info[1]) >= 1) else None
    fw_map_default = fw_map_info[1][0] if (fw_map_info and len(fw_map_info[1]) >= 1) else None
    ch5g_count = (ch5g_info[0] // 64) if ch5g_info else 0

    if cfg_ops_sz != 0x440:
        errors.append(f"sizeof(mtk_cfg_ops) expected 0x440, got {cfg_ops_sz}")
    if cn_param_default != 1:
        errors.append(f"v4.1 cn_6ghz_ext default must be 1 (full tri-band CN), got {cn_param_default}")
    if fw_map_default != 0:
        errors.append(f"v4.1 cn_fw_domain_us default must be 0 (direct CN A/B default), got {fw_map_default}")
    if ch5g_count != 28:
        errors.append(f"mtk_5ghz_channels expected 28 channels (ch 36-177 incl UNII-4), got {ch5g_count}")
    if not cn_def_dec or cn_def_dec["n_reg_rules"] != 4 or cn_def_dec["size"] != 0x19C:
        errors.append(f"fallback regdom_cn must remain 4 rules (0x19c B), got {cn_def_dec}")

    expected_v41_rules = [
        (2402.0, 2482.0, 40.0, None),   # 2.4G ch 1-13
        (5170.0, 5250.0, 80.0, None),   # 5G UNII-1 ch 36-48
        (5250.0, 5330.0, 80.0, None),   # 5G UNII-2A ch 52-64
        (5490.0, 5730.0, 160.0, None),  # 5G UNII-2C ch 100-144 160MHz
        (5735.0, 5895.0, 160.0, None),  # 5G UNII-3+UNII-4 ch 149-177 160MHz
        (5925.0, 7145.0, 320.0, "0x0"), # 6G 60ch 320MHz no NO_IR
    ]
    if not cn_ext_dec or cn_ext_dec["n_reg_rules"] != 6 or cn_ext_dec["size"] != 0x25C:
        errors.append(f"v4.1 regdom_cn_6g_ext must be 6 rules (0x25c B), got {cn_ext_dec}")
    else:
        for idx, (es, ee, ebw, efl) in enumerate(expected_v41_rules):
            r = cn_ext_dec["rules"][idx]
            if (r["start_mhz"] != es or r["end_mhz"] != ee or r["max_bw_mhz"] != ebw or
                    r["max_eirp_dbm"] < 30.0 or (efl is not None and r["flags"] != efl)):
                errors.append(f"v4.1 regdom_cn_6g_ext rule[{idx}] mismatch: got {r}")
    if not us_dec or us_dec["n_reg_rules"] != 5:
        errors.append(f"regdom_us unexpectedly altered: {us_dec}")

    # Decode g_rRlmPowerLimitDefault["CN"] (12-byte rows: char cc[2], int8_t pwr[9], uint8_t unit)
    cn_txpwr_half_dbm: list[int] = []
    if txpwr_info and len(txpwr_info[1]) >= 12:
        tblob = txpwr_info[1]
        for off in range(0, len(tblob) - 11, 12):
            if tblob[off : off + 2] == b"CN":
                cn_txpwr_half_dbm = list(struct.unpack_from("<9b", tblob, off + 2))
                break
    if len(cn_txpwr_half_dbm) != 9 or any(v < 60 or v > 63 for v in cn_txpwr_half_dbm):
        errors.append(f"g_rRlmPowerLimitDefault['CN'] must be 9 values in [60,63] (30-31.5 dBm), got {cn_txpwr_half_dbm}")

    cn_ext0_default = None
    if args.cn_ext0_ko:
        ext0_p = Path(args.cn_ext0_ko).resolve()
        if not ext0_p.is_file():
            errors.append(f"--cn-ext0-ko not found: {ext0_p}")
        else:
            ext0_info = get_sym_info_readelf(ext0_p, "cn_6ghz_ext", llvm_readelf, llvm_objcopy)
            cn_ext0_default = ext0_info[1][0] if (ext0_info and len(ext0_info[1]) >= 1) else None
            if cn_ext0_default != 0:
                errors.append(f"CFG_SUPPORT_CN_6G_EXT=0 fallback cn_6ghz_ext default expected 0, got {cn_ext0_default}")

    cn_ext1_default = None
    if args.cn_ext1_ko:
        ext1_p = Path(args.cn_ext1_ko).resolve()
        if not ext1_p.is_file():
            errors.append(f"--cn-ext1-ko not found: {ext1_p}")
        else:
            ext1_info = get_sym_info_readelf(ext1_p, "cn_6ghz_ext", llvm_readelf, llvm_objcopy)
            cn_ext1_default = ext1_info[1][0] if (ext1_info and len(ext1_info[1]) >= 1) else None
            if cn_ext1_default != 1:
                errors.append(f"CFG_SUPPORT_CN_6G_EXT=1 build cn_6ghz_ext default expected 1, got {cn_ext1_default}")

    # Verify arSupportedRegDomains[5] (Group 5 fallback) keeps 0 6GHz channels
    # and rDomainInfoCn6gExt holds full v4.1 CN tri-band: 2.4G=13ch, 5G=28ch (36-177), 6G=60ch
    ar_info = get_sym_info_readelf(gen4m_ko, "arSupportedRegDomains", llvm_readelf, llvm_objcopy)
    cn_ext_dom_info = get_sym_info_readelf(gen4m_ko, "rDomainInfoCn6gExt", llvm_readelf, llvm_objcopy)
    def count_band_ch(entry_bytes: bytes, target_band: int) -> int:
        total = 0
        for slot in range(7):
            off = 12 + slot * 6
            if off + 6 <= len(entry_bytes):
                _rc, band, _span, _first, num, _dfs = struct.unpack_from("<BBBBBB", entry_bytes, off)
                if band == target_band:
                    total += num
        return total

    grp5_6g_ch = count_band_ch(ar_info[1][5 * 56 : 6 * 56], 3) if (ar_info and len(ar_info[1]) >= 6 * 56) else -1
    cn_ext_2g_ch = count_band_ch(cn_ext_dom_info[1], 1) if (cn_ext_dom_info and len(cn_ext_dom_info[1]) >= 54) else -1
    cn_ext_5g_ch = count_band_ch(cn_ext_dom_info[1], 2) if (cn_ext_dom_info and len(cn_ext_dom_info[1]) >= 54) else -1
    cn_ext_6g_ch = count_band_ch(cn_ext_dom_info[1], 3) if (cn_ext_dom_info and len(cn_ext_dom_info[1]) >= 54) else -1
    if grp5_6g_ch != 0:
        errors.append(f"fallback arSupportedRegDomains[5] must have 0 6GHz channels, got {grp5_6g_ch}")
    if cn_ext_2g_ch != 13 or cn_ext_5g_ch != 28 or cn_ext_6g_ch != 60:
        errors.append(f"v4.1 rDomainInfoCn6gExt expected 2G=13/5G=28/6G=60, got {cn_ext_2g_ch}/{cn_ext_5g_ch}/{cn_ext_6g_ch}")

    # Verify f1_kalBoostCpu symbols + Linux freq_qos/cpufreq/sched imports + xring_panel_event_notifier CRCs
    gen4m_nm = subprocess.check_output([str(llvm_nm), str(gen4m_ko)], text=True)
    gen4m_def = {ln.split()[-1] for ln in gen4m_nm.splitlines() if len(ln.split()) == 3 and ln.split()[1] in ("T", "t")}
    gen4m_undef = {ln.split()[1] for ln in gen4m_nm.splitlines() if len(ln.split()) >= 2 and ln.split()[0] == "U"}
    req_boost_defs = (
        "f1_kalBoostCpu", "f1_kalSetCpuBoost", "f1_kalCheckBoostCpuMargin",
        "f1_kalSetTaskUtilMinPct", "f1_kalGetCpuBoostThreshold", "f1_kalCheckTputLoad",
        "kalSetCpuFreq", "kalSetCpuMask", "kalBoostCpuInit", "kalBoostCpuDeinit",
    )
    missing_boost_defs = [s for s in req_boost_defs if s not in gen4m_def]
    if missing_boost_defs:
        errors.append(f"gen4m missing f1_kalBoostCpu definitions: {missing_boost_defs}")
    req_boost_imps = (
        "freq_qos_add_request", "freq_qos_update_request", "freq_qos_remove_request",
        "cpufreq_cpu_get", "cpufreq_cpu_put", "set_cpus_allowed_ptr",
        "sched_setattr", "find_task_by_vpid",
        "xring_panel_event_notifier_register", "xring_panel_event_notifier_unregister",
    )
    missing_boost_imps = [s for s in req_boost_imps if s not in gen4m_undef]
    if missing_boost_imps:
        errors.append(f"gen4m missing required boost/panel imports: {missing_boost_imps}")

    gen4m_vers = parse_ko_versions(gen4m_ko, llvm_objcopy)
    panel_crc_checks = {}
    for psym, exp_crc in (
        ("xring_panel_event_notifier_register", "0xfe94c726"),
        ("xring_panel_event_notifier_unregister", "0xdc3bddd1"),
    ):
        got_crc = gen4m_vers.get(psym)
        ok = (got_crc == exp_crc)
        panel_crc_checks[psym] = {"expected": exp_crc, "got": got_crc, "match": ok}
        if not ok:
            errors.append(f"gen4m panel notifier import CRC mismatch for {psym}: expected={exp_crc} got={got_crc}")

    # Verify shared KCFI typeids with stock gen4m (if provided) have 0 mismatches.
    stock_kcfi_shared = 0
    stock_kcfi_mismatch = 0
    if args.stock_gen4m and Path(args.stock_gen4m).is_file():
        def kcfi_map(p: Path) -> dict[str, str]:
            out = subprocess.check_output([str(llvm_nm), str(p)], text=True)
            mp = {}
            for ln in out.splitlines():
                ps = ln.split()
                if len(ps) == 3 and ps[2].startswith("__kcfi_typeid_") and ps[1] in ("A", "a", "W", "w"):
                    mp[ps[2]] = ps[0].lower()
            return mp
        sm = kcfi_map(Path(args.stock_gen4m))
        om = kcfi_map(gen4m_ko)
        for k in sorted(set(sm) & set(om)):
            stock_kcfi_shared += 1
            if sm[k] != om[k]:
                stock_kcfi_mismatch += 1
                errors.append(f"stock gen4m KCFI typeid mismatch: {k} {om[k]} != {sm[k]}")
        if stock_kcfi_shared == 0:
            errors.append("stock gen4m KCFI comparison yielded 0 shared __kcfi_typeid_ symbols")

    # 3. xr_cpuidle.ko zero mape_hrtimer / hrtimer wakeup timer check
    idle_ko = ko_dir / "xr_cpuidle.ko"
    idle_nm = subprocess.check_output([str(llvm_nm), str(idle_ko)], text=True)
    forbidden_idle_syms = [
        ln.strip() for ln in idle_nm.splitlines()
        if any(tok in ln for tok in ("mape_hrtimer", "hrtimer_setup", "hrtimer_start_range_ns", "hrtimer_cancel"))
    ]
    if forbidden_idle_syms:
        errors.append(f"xr_cpuidle.ko contains forbidden hrtimer symbols: {forbidden_idle_syms}")

    # 4. Exported symbol CRC parity against OS4.0.5.0 vendor-modules.symvers
    v_sv = load_symvers(Path(args.vendor_symvers))
    expected_exports = (
        "is_system_in_suspend_resume",
        "sys_pm_wksrc_set",
        "x_sys_pm_dfx_init",
        "x_sys_pm_dfx_deinit",
        "x_sys_pm_dfx_print",
        "cpuidle_set_allowed_depth",
    )
    crc_checks: dict[str, dict] = {}
    if not args.local_symvers or not Path(args.local_symvers).is_file():
        errors.append(f"missing --local-symvers file for export CRC parity check: {args.local_symvers!r}")
    else:
        l_sv = load_symvers(Path(args.local_symvers))
        for sym in expected_exports:
            exp = v_sv.get(sym)
            got = l_sv.get(sym)
            ok = (exp is not None) and (got == exp)
            crc_checks[sym] = {"expected": exp, "got": got, "match": ok}
            if not ok:
                errors.append(f"export CRC mismatch for {sym}: expected={exp} got={got}")

    # 5. .gnu.linkonce.this_module == 0x680 check for every .ko in ko_dir
    this_mod_sizes: dict[str, str] = {}
    for kp in sorted(ko_dir.glob("*.ko")):
        sec_out = subprocess.check_output([str(llvm_readelf), "-S", "-W", str(kp)], text=True)
        sz_hex = None
        for ln in sec_out.splitlines():
            m_sec = re.match(
                r"^\s*\[\s*\d+\]\s+\.gnu\.linkonce\.this_module\s+\S+\s+"
                r"[0-9a-fA-F]+\s+[0-9a-fA-F]+\s+([0-9a-fA-F]+)\b",
                ln,
            )
            if m_sec:
                sz_hex = hex(int(m_sec.group(1), 16))
                break
        this_mod_sizes[kp.name] = sz_hex or "missing"
        if sz_hex != "0x680":
            errors.append(f"{kp.name}: .gnu.linkonce.this_module size {sz_hex} != 0x680")

    report = {
        "passed": len(errors) == 0,
        "errors": errors,
        "pahole_12_structs": pahole_res,
        "gen4m_cfg_ops_size": hex(cfg_ops_sz) if cfg_ops_sz is not None else None,
        "gen4m_has_cn_6ghz_ext_param": has_cn_param,
        "gen4m_has_cn_fw_domain_us_param": has_fw_map_param,
        "gen4m_cn_6ghz_ext_default": cn_param_default,
        "gen4m_cn_fw_domain_us_default": fw_map_default,
        "gen4m_cn_6ghz_ext0_fallback_default": cn_ext0_default,
        "gen4m_cn_6ghz_ext1_variant_default": cn_ext1_default,
        "gen4m_5ghz_channel_count": ch5g_count,
        "gen4m_grp5_default_6g_ch": grp5_6g_ch,
        "gen4m_cn_ext_2g_ch": cn_ext_2g_ch,
        "gen4m_cn_ext_5g_ch": cn_ext_5g_ch,
        "gen4m_cn_ext_6g_ch": cn_ext_6g_ch,
        "gen4m_cn_txpwr_half_dbm": cn_txpwr_half_dbm,
        "gen4m_panel_notifier_crcs": panel_crc_checks,
        "gen4m_boost_defs_missing": missing_boost_defs,
        "gen4m_boost_imps_missing": missing_boost_imps,
        "gen4m_regdom_cn_default": cn_def_dec,
        "gen4m_regdom_cn_6g_ext": cn_ext_dec,
        "gen4m_regdom_us": us_dec,
        "gen4m_stock_kcfi_shared": stock_kcfi_shared,
        "gen4m_stock_kcfi_mismatch": stock_kcfi_mismatch,
        "xr_cpuidle_forbidden_hrtimer_syms": forbidden_idle_syms,
        "export_crc_parity": crc_checks,
        "this_module_sizes": this_mod_sizes,
    }
    Path(args.json).resolve().write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    if errors:
        for e in errors:
            print(f"[K3_AUDIT_FAIL] {e}", file=sys.stderr)
        return 1

    print(
        f"K3_BINARY_AUDIT_PASS pahole={len(pahole_res)}/12 cfg_ops=0x440 "
        f"v4.1_cn_6ghz_ext={cn_param_default} cn_fw_domain_us={fw_map_default} "
        f"cn_ch=2G:{cn_ext_2g_ch}/5G:{cn_ext_5g_ch}/6G:{cn_ext_6g_ch} "
        f"cn_txpwr={cn_txpwr_half_dbm[0]/2.0:.1f}dBm "
        f"panel_crc=2/2 stock_kcfi_shared={stock_kcfi_shared} "
        f"kcfi_mismatch=0 cpuidle_hrtimer=0 exports_crc={len(crc_checks)}/{len(crc_checks)} "
        f"this_module_0x680={len(this_mod_sizes)}/{len(this_mod_sizes)}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
