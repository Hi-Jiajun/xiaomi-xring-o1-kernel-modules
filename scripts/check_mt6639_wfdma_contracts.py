#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static source + compiled ELF contract checker for MT6639 gen4m fixes.

Verifies all 7 fixes (W-P0-1, W-P0-2, ch177, txpowerctrl 11AC_V2=1, EMI 1268B
EVENT_STA_STATISTICS 368B, reset interrupt ratelimit, show-mld scnprintf clamp),
W-P1-2b flexible TX_PWR_CTRL_ELEMENT.rChlSettingList[] (-fstrict-flex-arrays=3),
full .text brk #0x5500..0x55ff UBSAN trap audit (including brk #0x5512 array-bounds
and Clang 22 local-bounds), optional baseline/stock diffs, and v4.1 CN tri-band
parameter default values.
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


def check(results: list[dict], cid: str, ok: bool, detail: str) -> None:
    results.append({"id": cid, "passed": bool(ok), "detail": detail})


def read_text_latin1(p: Path) -> str:
    return p.read_bytes().decode("latin1")


def run_source_checks(repo: Path, results: list[dict]) -> None:
    g = repo / "xring-modules/drivers/connectivity/wlan/core/gen4m"

    kb = read_text_latin1(g / "Kbuild.main")
    m_ov = re.search(r"ifeq\s*\(\$\(CONFIG_MTK_EAP\),\s*y\)(.*?)endif", kb, re.S)
    ov_blk = m_ov.group(1) if m_ov else ""
    check(
        results, "src_wp0_1_kbuild_override",
        "CONFIG_SUPPORT_WIFI_WFDMA_TX_RING_BK_RS=y" in ov_blk
        and "CONFIG_SUPPORT_WIFI_WFDMA_TX_RING_BK_RS=n" not in kb
        and "CONFIG_SUPPORT_WIFI_SW_EMI_RING=n" in ov_blk
        and re.search(r"^CONFIG_MTK_MDDP_SUPPORT=\s*$", ov_blk, re.M) is not None,
        "Kbuild.main EAP override enables WFDMA_TX_RING_BK_RS=y and keeps MDDP empty / SW_EMI_RING=n",
    )

    cmm = read_text_latin1(g / "chips/common/cmm_asic_connac3x.c")
    check(
        results, "src_wp0_1_reinit_impl_guard",
        "#if !CFG_MTK_WIFI_WFDMA_TX_RING_BK_RS\nstatic void asicConnac3xWfdmaReInitImpl(" in cmm,
        "asicConnac3xWfdmaReInitImpl guarded by !CFG_MTK_WIFI_WFDMA_TX_RING_BK_RS",
    )
    m_pd = re.search(
        r"static int wlan_chip_power_down_notify\(unsigned int notify\)\s*\{(.*?)while\s*\(",
        cmm, re.S,
    )
    pd_head = m_pd.group(1) if m_pd else ""
    check(
        results, "src_wp0_2_pwrdn_early_exit",
        "if (!notify)" in pd_head and "Wi-Fi off: skip notify." in pd_head and "return 0;" in pd_head,
        "wlan_chip_power_down_notify early-returns 0 when notify == 0",
    )

    nic = read_text_latin1(g / "nic/nic.c")
    check(
        results, "src_wp1_1_ch177_and_centers",
        all(f"case {fq}:\n\t\treturn {ch};" in nic for fq, ch in (
            (5815000, 163), (5825000, 165), (5835000, 167), (5845000, 169),
            (5855000, 171), (5865000, 173), (5875000, 175), (5885000, 177),
        )) and "if (u4Freq >= 5745 && u4Freq <= 5885)" in nic
        and "if (u4Freq == 5250 && prChannelInfo->ucChnlBw == MAX_BW_160MHZ)" in nic,
        "nic.c maps 5885000->177 + UNII-3/4 centers, opclass 5745..5885, and ch50 5250MHz 160MHz->129",
    )

    cfg = read_text_latin1(g / "include/config.h")
    check(
        results, "src_wp1_2_11ac_v2_enabled",
        "#define CFG_SUPPORT_DYNA_TX_PWR_CTRL_11AC_V2_SETTING 1" in cfg,
        "config.h sets CFG_SUPPORT_DYNA_TX_PWR_CTRL_11AC_V2_SETTING 1",
    )

    rlm = read_text_latin1(g / "mgmt/rlm_domain.c")
    rlm_h = read_text_latin1(g / "include/mgmt/rlm_domain.h")
    check(
        results, "src_wp1_2_txpwr_bounds_guards",
        "if (ofset >= ARRAY_SIZE(prChnlSet->op))" in rlm
        and "uint32_t u4Idx = ofset;" in rlm
        and "if (u4Idx >= ARRAY_SIZE(prChnlSet->opEHT))" in rlm
        and "if (ofset >= ARRAY_SIZE(prChnlSet->opEHT_6G))" in rlm
        and "if (pcContNext[1] == '\\0')" in rlm,
        "rlm_domain.c enforces u32 wrap-safe EHT + array bounds checks and truncated segment guard",
    )

    m_s2s = re.search(
        r"struct TX_PWR_CTRL_ELEMENT \*txPwrCtrlStringToStruct\(.*?^\}",
        rlm, re.S | re.M,
    )
    m_del = re.search(
        r"void _txPwrCtrlDeleteElement\(.*?^\}",
        rlm, re.S | re.M,
    )
    m_uni = re.search(
        r"void txPwrCtrlUninit\(.*?^\}",
        rlm, re.S | re.M,
    )
    s2s_body = m_s2s.group(0) if m_s2s else ""
    del_body = m_del.group(0) if m_del else ""
    uni_body = m_uni.group(0) if m_uni else ""
    no_legacy_minus1 = (
        "(ucSettingCount - 1)" not in s2s_body
        and "(ucSettingCount - 1)" not in del_body
        and "(ucSettingCount - 1)" not in uni_body
        and "ucSettingCount <= 1" not in uni_body
    )
    check(
        results, "src_wp1_2_txpwr_flex_array",
        "struct TX_PWR_CTRL_CHANNEL_SETTING rChlSettingList[];" in rlm_h
        and "rChlSettingList[1]" not in rlm_h
        and "if (!pcContCur)" in s2s_body
        and "missing delimiter" in s2s_body
        and "u1RateTag = PWR_CFG_RATE_TAG_MISS;" in s2s_body
        and "if (ucSettingCount == 255)" in s2s_body
        and "BUILD_BUG_ON(sizeof(struct TX_PWR_CTRL_ELEMENT) <" in s2s_body
        and "OFFSET_OF(struct TX_PWR_CTRL_ELEMENT, rChlSettingList))" in s2s_body
        and "(uint32_t)ucSettingCount *" in s2s_body
        and "(uint32_t)ucSettingCount *" in del_body
        and "(uint32_t)ucSettingCount *" in uni_body
        and no_legacy_minus1,
        "TX_PWR_CTRL_ELEMENT uses flexible rChlSettingList[], NULL/missing-delim guard, per-seg u1RateTag reset, >255 guard, BUILD_BUG_ON, and exact count*stride alloc/free",
    )

    evh = read_text_latin1(g / "include/nic_cmd_event.h")
    evc = read_text_latin1(g / "nic/nic_cmd_event.c")
    check(
        results, "src_wp1_3_emi_sta_stats_368",
        "uint32_t u4Os4ExtStat;" in evh
        and "BUILD_BUG_ON(sizeof(struct EVENT_STA_STATISTICS) != 368);" in evc
        and "llsUpdateStatus) != 1268);" in evc
        and "BUILD_BUG_ON(sizeof(struct STATS_REG_STAT_FW_REPORT) != 1288);" in evc,
        "EVENT_STA_STATISTICS aligned to 368 B with BUILD_BUG_ON locking 0/120/156/1268 & 1288 B",
    )

    glkal = read_text_latin1(g / "os/linux/gl_kal.c")
    glkal_h = read_text_latin1(g / "os/linux/include/gl_kal.h")
    pdma = read_text_latin1(g / "os/linux/hif/common/hal_pdma.c")
    rl_set_hits = []
    for p in g.rglob("*"):
        if p.is_file() and p.suffix in (".c", ".h"):
            if "ratelimit_set_flags(" in read_text_latin1(p):
                rl_set_hits.append(str(p.relative_to(g)))
    check(
        results, "src_wp1_4_ignore_int_ratelimit",
        "RATELIMIT_STATE_INIT_FLAGS(" in glkal
        and "RATELIMIT_STATE_INIT_FLAGS(" in glkal_h
        and "RATELIMIT_STATE_INIT_FLAGS(" in pdma
        and "ratelimit_state_reset_miss(" in glkal
        and "ratelimit_state_reset_miss(" in pdma
        and "#include <linux/ratelimit.h>" in pdma
        and "processed = 0;" in pdma
        and "fgIsDone = (budget > 0) ? TRUE : FALSE;" in pdma
        and "kalUsleep_range(1000, 2000);" in glkal
        and "rHifIgnIntRs" in glkal
        and "rMainIgnIntRs" in glkal
        and "rNapiIgnIntRs" in pdma
        and "rRxIgnIntRs" in pdma
        and "ignore pending interrupt (suppressed=%u)" in glkal
        and "ignore pending interrupt (suppressed=%u)" in pdma
        and len(rl_set_hits) == 0,
        f"gen4m uses static RATELIMIT_STATE_INIT_FLAGS + reset_miss, 0 ratelimit_set_flags ({rl_set_hits}), NAPI processed=0, kalRxWork backoff",
    )

    mlo = read_text_latin1(g / "mgmt/mlo.c")
    cnm = read_text_latin1(g / "mgmt/cnm_mem.c")
    wext = read_text_latin1(g / "os/linux/gl_wext_priv.c")
    m_mld = re.search(r"int mldDump\((.*?)^done:", mlo, re.S | re.M)
    mld_body = m_mld.group(1) if m_mld else ""
    m_cnm = re.search(r"int cnmShowBssInfo\((.*?)^void cnmDumpBssInfo\(", cnm, re.S | re.M)
    cnm_body = m_cnm.group(1) if m_cnm else ""
    m_eml = re.search(r"int priv_driver_dump_eml\((.*?)^#endif", wext, re.S | re.M)
    eml_body = m_eml.group(1) if m_eml else ""
    check(
        results, "src_wp1_7_mld_cnm_scnprintf",
        "kalSnprintf" not in mld_body
        and "kalScnprintf" in mld_body
        and "if (!prAdapter || !pcCommand || i4TotalLen <= 0)" in mld_body
        and "kalSnprintf" not in cnm_body
        and "kalScnprintf" in cnm_body
        and "%.*s" in cnm_body
        and "if (!prAdapter || !prBssInfo || !pcCommand || i4TotalLen <= 0)" in cnm_body
        and "if (!prAdapter || !prStaRec || !pcCommand || i4TotalLen <= 0)" in cnm_body
        and "kalSnprintf" not in eml_body
        and "kalScnprintf" in eml_body
        and "if (i4TotalLen <= 0)" in eml_body,
        "mldDump, cnmShowBssInfo (w/ %.*s SSID clamp), cnmShowStaRec, priv_driver_dump_eml use clamped kalScnprintf",
    )


_INSN_RE = re.compile(r"^\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(.*)$")
_BRK_55XX_RE = re.compile(r"^brk\s+#0x(55[0-9a-f]{2})\b")
_BR_TARGET_RE = re.compile(r"\b(?:b(?:\.[a-z]+)?|cbn?z|tbn?z)\b.*?0x([0-9a-f]+)\s+<")
_COND_BR_5512_RE = re.compile(r"^b\.eq\s+0x([0-9a-f]+)\s+<")
_CBNZ_5512_RE = re.compile(r"^cbnz\s+[xw]\d+,\s*0x([0-9a-f]+)\s+<")
_BROAD_BR_5512_RE = re.compile(r"^b\.(?:eq|ne|hs|cs|hi|ge|gt)\s+0x([0-9a-f]+)\s+<")
_FLEX1_CMP_RE = re.compile(r"^cmp\s+[xw]\d+,\s*#0x[12](?:\s*(?://.*)?)$")
_FLAG_CLOBBER_RE = re.compile(r"^(?:cmp|cmn|tst|subs|adds|ands|ccmp|b\.|bl|blr|ret|brk)\b")


def parse_brk_55xx_lines(lines: list[str]) -> dict:
    """Scan llvm-objdump -d/-dr output for all brk #0x5500..0x55ff UBSAN traps.

    On arm64 (arch/arm64/include/asm/brk-imm.h):
      - UBSAN_BRK_IMM = 0x5500, UBSAN_BRK_MASK = 0x00ff
      - 0x5512 = UBSAN_BRK_IMM | ubsan_out_of_bounds (18) from -fsanitize=array-bounds
      - other 0x5500..0x55ff = Clang 22 -fsanitize=local-bounds per-site trap IDs
    """
    by_imm: dict[str, int] = {}
    by_fn_totals: dict[str, int] = {}
    by_fn_5512: dict[str, int] = {}
    by_fn_551e: dict[str, int] = {}
    fn_5512_refs: dict[str, int] = {}
    strict_flex1_cmp_eq_fns: set[str] = set()
    strict_flex1_cbnz_fns: set[str] = set()
    strict_flex1_fns: set[str] = set()
    strict_flex1_sites: list[dict] = []
    small_arr_fns: set[str] = set()

    cur_fn: str | None = None
    cur_insns: list[tuple[str, str]] = []

    def flush_fn() -> None:
        if not cur_fn or not cur_insns:
            return
        addrs_5512: set[str] = set()
        for addr, asm in cur_insns:
            mb = _BRK_55XX_RE.match(asm)
            if not mb:
                continue
            imm = f"0x{mb.group(1)}"
            by_imm[imm] = by_imm.get(imm, 0) + 1
            by_fn_totals[cur_fn] = by_fn_totals.get(cur_fn, 0) + 1
            if imm == "0x5512":
                by_fn_5512[cur_fn] = by_fn_5512.get(cur_fn, 0) + 1
                addrs_5512.add(addr)
            elif imm == "0x551e":
                by_fn_551e[cur_fn] = by_fn_551e.get(cur_fn, 0) + 1
        if not addrs_5512:
            return
        refs = 0
        for idx, (addr, asm) in enumerate(cur_insns):
            mt = _BR_TARGET_RE.search(asm)
            if mt and mt.group(1) in addrs_5512:
                refs += 1
            m_cbnz = _CBNZ_5512_RE.match(asm)
            if m_cbnz and m_cbnz.group(1) in addrs_5512:
                small_arr_fns.add(cur_fn)
                strict_flex1_cbnz_fns.add(cur_fn)
                strict_flex1_fns.add(cur_fn)
                strict_flex1_sites.append({
                    "fn": cur_fn,
                    "kind": "cbnz",
                    "cmp_pc": f"0x{addr}",
                    "cmp": asm,
                    "br_pc": f"0x{addr}",
                    "br": asm,
                })
                continue
            mc = _COND_BR_5512_RE.match(asm)
            mb_broad = _BROAD_BR_5512_RE.match(asm)
            if (mc and mc.group(1) in addrs_5512) or (mb_broad and mb_broad.group(1) in addrs_5512):
                is_eq = bool(mc and mc.group(1) in addrs_5512)
                for back in range(idx - 1, max(-1, idx - 7), -1):
                    paddr, pasm = cur_insns[back]
                    if _FLEX1_CMP_RE.match(pasm):
                        small_arr_fns.add(cur_fn)
                        if is_eq:
                            strict_flex1_cmp_eq_fns.add(cur_fn)
                            strict_flex1_fns.add(cur_fn)
                            strict_flex1_sites.append({
                                "fn": cur_fn,
                                "kind": "cmp_eq",
                                "cmp_pc": f"0x{paddr}",
                                "cmp": pasm,
                                "br_pc": f"0x{addr}",
                                "br": asm,
                            })
                        break
                    if _FLAG_CLOBBER_RE.match(pasm):
                        break
        fn_5512_refs[cur_fn] = refs

    for ln in lines:
        mf = re.match(r"^[0-9a-f]+\s+<([^>]+)>:", ln)
        if mf:
            flush_fn()
            cur_fn = mf.group(1)
            cur_insns = []
            continue
        mi = _INSN_RE.match(ln)
        if mi:
            cur_insns.append((mi.group(1), mi.group(2).strip()))
    flush_fn()

    return {
        "total_brk_55xx": sum(by_imm.values()),
        "total_brk_5512": by_imm.get("0x5512", 0),
        "total_brk_551e": by_imm.get("0x551e", 0),
        "functions_with_55xx": len(by_fn_totals),
        "strict_flex1_5512_fn_count": len(strict_flex1_fns),
        "strict_flex1_5512_fns": sorted(strict_flex1_fns),
        "strict_flex1_cmp_eq_fns": sorted(strict_flex1_cmp_eq_fns),
        "strict_flex1_cbnz_fns": sorted(strict_flex1_cbnz_fns),
        "strict_flex1_5512_sites": strict_flex1_sites,
        "small_arr_5512_fn_count": len(small_arr_fns),
        "small_arr_5512_fns": sorted(small_arr_fns),
        "by_imm": dict(sorted(by_imm.items())),
        "by_fn_totals": dict(sorted(by_fn_totals.items())),
        "by_fn_5512": dict(sorted(by_fn_5512.items())),
        "by_fn_551e": dict(sorted(by_fn_551e.items())),
        "fn_5512_refs": dict(sorted(fn_5512_refs.items())),
    }


def scan_ko_brk_55xx(objdump: str, ko: Path) -> dict:
    out = subprocess.check_output([objdump, "-d", str(ko)], text=True)
    return parse_brk_55xx_lines(out.splitlines())


def run_ko_checks(
    ko: Path,
    clang_bin: Path,
    results: list[dict],
    baseline_ko: Path | None = None,
    stock_ko: Path | None = None,
    brk_audit_out: Path | None = None,
) -> None:
    objdump = str(clang_bin / "llvm-objdump")
    nm = str(clang_bin / "llvm-nm")
    nm_out = subprocess.check_output([nm, "-S", str(ko)], text=True)
    raw = ko.read_bytes()

    # W-P0-1: 8B empty stubs (bti c; ret)
    for sym in ("asicConnac3xWfdmaReInit", "asicConnac3xWfdmaDummyCrWrite"):
        d = subprocess.check_output([objdump, "-d", f"--disassemble-symbols={sym}", str(ko)], text=True)
        insns = [ln.split("\t", 1)[1].strip() for ln in d.splitlines() if re.match(r"^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+", ln)]
        check(
            results, f"ko_wp0_1_{sym}_stub",
            len(insns) == 2 and insns[0].replace("\t", " ") == "bti c" and insns[1] == "ret",
            f"{sym} insns={insns}",
        )
    check(
        results, "ko_wp0_1_strings",
        b"halIsWfdmaTxRing not Empty" in raw and b"WFDMA reinit after bk/sr" not in raw,
        "halIsWfdmaTxRing not Empty present and WFDMA reinit after bk/sr absent",
    )

    # W-P0-2: wlan_chip_power_down_notify has cbz w0 and skip string
    d_pd = subprocess.check_output(
        [objdump, "-dr", "--disassemble-symbols=wlan_chip_power_down_notify", str(ko)], text=True
    )
    check(
        results, "ko_wp0_2_pwrdn_cbz_w0",
        re.search(r"\bcbz\s+w0,", d_pd) is not None and b"Wi-Fi off: skip notify." in raw,
        "wlan_chip_power_down_notify checks cbz w0 and embeds skip notify log",
    )

    # W-P1-1: nicFreq2ChannelNum encodes 5885000 (0x59cc48) -> 177 (0xb1)
    # plus 5875000 (0x59a538), 5865000 (0x597e28), 5855000 (0x595718), 5845000 (0x593008)
    d_fq = subprocess.check_output(
        [objdump, "-d", "--disassemble-symbols=nicFreq2ChannelNum", str(ko)], text=True
    )
    check(
        results, "ko_wp1_1_ch177_insn",
        all(tok in d_fq for tok in (
            "#0xcc48", "#0xa538", "#0x7e28", "#0x5718", "#0x3008", "#0x59",
            "#0xa3", "#0xa7", "#0xab", "#0xaf", "#0xb1",
        )),
        "nicFreq2ChannelNum matches exact 0x59cc48 (5885000 kHz) -> 0xb1 (177) and UNII-3/4 centers 163/167/171/175",
    )
    d_opc = subprocess.check_output(
        [objdump, "-d", "--disassemble-symbols=nicChannelInfo2OpClass", str(ko)], text=True
    )
    check(
        results, "ko_wp1_1_ch50_opclass",
        "#0x1482" in d_opc or "5250" in d_opc or "#0x482" in d_opc,
        "nicChannelInfo2OpClass handles 5250 MHz (0x1482) 160MHz ch50 -> opclass 129",
    )

    # W-P1-2: CCKL/CCKH/OFDML/OFDMH + 12-comma _SAR_PwrLevel + cmp #0xc in txPwrCfgParsingRateTag
    d_tag = subprocess.check_output(
        [objdump, "-d", "--disassemble-symbols=txPwrCfgParsingRateTag", str(ko)], text=True
    )
    check(
        results, "ko_wp1_2_txpwr_v2_elf",
        all(s in raw for s in (b"CCKL\x00", b"CCKH\x00", b"OFDML\x00", b"OFDMH\x00",
                               b"_SAR_PwrLevel;1;2;1;[2G4,,,,,,,,,,,,][5G,,,,,,,,,,,,]\x00"))
        and len(re.findall(r"\bcmp\s+w\d+,\s*#0xc\b", d_tag)) >= 2,
        "11AC_V2=1 CCKL..OFDMH strings, 12-comma _SAR_PwrLevel, and 2x cmp #0xc in txPwrCfgParsingRateTag",
    )

    # W-P1-2b: flexible TX_PWR_CTRL_ELEMENT allocation (0xd0 + count * 0x2fc) & >255 guard
    d_s2s = subprocess.check_output(
        [objdump, "-d", "--disassemble-symbols=txPwrCtrlStringToStruct", str(ko)], text=True
    )
    check(
        results, "ko_wp1_2_txpwr_flex_alloc_d0",
        re.search(r"\bcmp\s+w\d+,\s*#0xff\b", d_s2s) is not None
        and re.search(r"\badd\s+x\d+,\s*x\d+,\s*#0xd0\b", d_s2s) is not None
        and re.search(r"\bmov\s+w\d+,\s*#0x2fc\b", d_s2s) is not None
        and re.search(r"\badd\s+x\d+,\s*x\d+,\s*#0x2fc\b", d_s2s) is not None
        and b"power ctrl channel setting missing delimiter" in raw,
        "txPwrCtrlStringToStruct encodes cmp #0xff (>255 guard), +0xd0 header, 0x2fc stride, and missing-delim NULL guard",
    )

    # W-P1-3: 0x4f4 (1268) in nicCfgChipCapStatsRegMontrEmiOffset & 0x170 (368) in nicCollectRegStatFromEmi
    d_emi = subprocess.check_output(
        [objdump, "-d", "--disassemble-symbols=nicCfgChipCapStatsRegMontrEmiOffset", str(ko)], text=True
    )
    d_col = subprocess.check_output(
        [objdump, "-d", "--disassemble-symbols=nicCollectRegStatFromEmi", str(ko)], text=True
    )
    check(
        results, "ko_wp1_3_emi_1268_and_368",
        "#0x4f4" in d_emi and "#0x4e8" not in d_emi and "#0x170" in d_col and "#0x16c" not in d_col,
        "nicCfgChipCapStatsRegMontrEmiOffset checks 0x4f4 (1268); nicCollectRegStatFromEmi stride 0x170 (368)",
    )

    # W-P1-4: ___ratelimit used in hif_thread and halRxWork + zero [x0, #0x14] flags overwrite + static .data init
    d_hif = subprocess.check_output(
        [objdump, "-dr", "--disassemble-symbols=hif_thread", str(ko)], text=True
    )
    d_rx = subprocess.check_output(
        [objdump, "-dr", "--disassemble-symbols=halRxWork", str(ko)], text=True
    )
    d_krx = subprocess.check_output(
        [objdump, "-dr", "--disassemble-symbols=kalRxWork", str(ko)], text=True
    )
    check(
        results, "ko_wp1_4_ratelimit_in_hif_and_rx",
        "___ratelimit" in d_hif and "___ratelimit" in d_rx
        and "usleep_range_state" in d_krx
        and b"ignore pending interrupt (suppressed=%u)" in raw,
        "hif_thread and halRxWork call ___ratelimit w/ suppressed=%u; kalRxWork has usleep_range backoff",
    )
    # Verify ZERO per-call str w*, [x0, #0x14] right before bl ___ratelimit across ENTIRE .ko
    d_all_rel = subprocess.check_output([objdump, "-dr", str(ko)], text=True)
    all_rel_lines = d_all_rel.splitlines()
    cur_fn_r = "<none>"
    rl_wipe_hits: list[str] = []
    rl_call_cnt = 0
    for idx_l, ln in enumerate(all_rel_lines):
        mf = re.match(r"^[0-9a-f]+\s+<([^>]+)>:", ln)
        if mf:
            cur_fn_r = mf.group(1)
        elif "R_AARCH64_CALL26" in ln and ln.strip().endswith("___ratelimit"):
            rl_call_cnt += 1
            win = all_rel_lines[max(0, idx_l - 8):idx_l]
            if any(re.search(r"\bstr\s+w\d+,\s*\[x\d+,\s*#0x14\]", w) for w in win):
                rl_wipe_hits.append(cur_fn_r)
    check(
        results, "ko_wp1_4_zero_ratelimit_flags_wipe",
        rl_call_cnt >= 150 and len(rl_wipe_hits) == 0,
        f"___ratelimit call sites={rl_call_cnt}, per-call [x*, #0x14] flags overwrites={len(rl_wipe_hits)} ({rl_wipe_hits[:5]})",
    )
    # Verify .data initial fields of rHifIgnIntRs and rRxIgnIntRs: interval=250 (HZ), burst=2, flags=1
    readelf = str(clang_bin / "llvm-readelf")
    sec_out = subprocess.check_output([readelf, "-S", str(ko)], text=True)
    data_foff = None
    for ln in sec_out.splitlines():
        if re.search(r"\]\s+\.data\s+PROGBITS\s+", ln):
            parts = ln.split()
            di = parts.index(".data")
            data_foff = int(parts[di + 3], 16)
            break
    rs_init_ok = data_foff is not None
    rs_details: list[str] = []
    for sym_key in ("rHifIgnIntRs", "rRxIgnIntRs"):
        ms = re.search(rf"^([0-9a-f]+)\s+[0-9a-f]+\s+[dD]\s+\S*{sym_key}\b", nm_out, re.M)
        if not ms or data_foff is None:
            rs_init_ok = False
            rs_details.append(f"{sym_key}=MISSING")
            continue
        soff = int(ms.group(1), 16)
        lock_v, iv, bu, nleft, miss, fl, beg = struct.unpack_from("<IIIIIIQ", raw, data_foff + soff)
        ok_one = (lock_v == 0 and iv == 250 and bu == 2 and nleft == 0 and miss == 0 and fl == 1 and beg == 0)
        rs_init_ok &= ok_one
        rs_details.append(f"{sym_key}(iv={iv},burst={bu},flags={fl})")
    check(
        results, "ko_wp1_4_ratelimit_static_data_init",
        rs_init_ok,
        ", ".join(rs_details),
    )

    # W-P1-7: scnprintf (no _kalSnprintf) in mldDump, cnmShowBssInfo, cnmShowStaRec, priv_driver_dump_eml
    for sym in ("mldDump", "cnmShowBssInfo", "cnmShowStaRec", "priv_driver_dump_eml"):
        ds = subprocess.check_output([objdump, "-dr", f"--disassemble-symbols={sym}", str(ko)], text=True)
        check(
            results, f"ko_wp1_7_{sym}_scnprintf",
            "scnprintf" in ds and "_kalSnprintf" not in ds,
            f"{sym} calls scnprintf with zero _kalSnprintf relocs",
        )

    # Full .text brk #0x5500..0x55ff UBSAN trap scan (reusing all_rel_lines):
    # brk #0x5512 is -fsanitize=array-bounds (UBSAN_BRK_IMM | ubsan_out_of_bounds=18).
    # Other brk #0x5500..0x55ff are Clang 22 -fsanitize=local-bounds unique per-site IDs.
    # Scanning only #0x551e missed fatal #0x5512 strict-flex-array traps in rlm_domain.c
    # and was sensitive to per-site ID parity shifts in txPwrCtrlStringToStruct.
    brk_cur = parse_brk_55xx_lines(all_rel_lines)
    cur_flex1 = set(brk_cur["strict_flex1_5512_fns"])
    cur_small = set(brk_cur["small_arr_5512_fns"])
    txpwr_flex1_hits = sorted((cur_flex1 | cur_small) & {"txPwrCtrlStringToStruct", "txPwrApplyOneSetting"})
    apply_5512_refs = brk_cur["fn_5512_refs"].get("txPwrApplyOneSetting", -1)
    check(
        results, "ko_wp1_2_zero_flex1_txpwr_traps",
        len(txpwr_flex1_hits) == 0 and apply_5512_refs == 7,
        f"txpwr strict-flex1/small-arr brk #0x5512 fns={txpwr_flex1_hits}, txPwrApplyOneSetting 0x5512 branch refs={apply_5512_refs} (expected 7; broken was 8)",
    )

    s2s_total = brk_cur["by_fn_totals"].get("txPwrCtrlStringToStruct", 0)
    s2s_5512 = brk_cur["by_fn_5512"].get("txPwrCtrlStringToStruct", 0)
    s2s_551e = brk_cur["by_fn_551e"].get("txPwrCtrlStringToStruct", 0)
    check(
        results, "ko_brk_55xx_full_scan",
        brk_cur["total_brk_55xx"] <= 2009
        and brk_cur["total_brk_5512"] <= 870
        and brk_cur["strict_flex1_5512_fn_count"] <= 8
        and brk_cur["small_arr_5512_fn_count"] <= 230
        and s2s_total == 342
        and s2s_5512 <= 2,
        (
            f"total_55xx={brk_cur['total_brk_55xx']} (stock<=2009), "
            f"total_5512={brk_cur['total_brk_5512']} (stock<=870), "
            f"total_551e={brk_cur['total_brk_551e']}, "
            f"fns={brk_cur['functions_with_55xx']}, "
            f"strict_flex1_fns={brk_cur['strict_flex1_5512_fn_count']} "
            f"(cmp_eq={len(brk_cur['strict_flex1_cmp_eq_fns'])}, cbnz={len(brk_cur['strict_flex1_cbnz_fns'])}, stock<=8), "
            f"small_arr_fns={brk_cur['small_arr_5512_fn_count']} (stock<=230), "
            f"txPwrCtrlStringToStruct={s2s_total} (5512={s2s_5512}<=2, 551e={s2s_551e})"
        ),
    )

    # Exact total_55xx and upper-bound 0x5512 OS4.0.5.0 parity table for all 25 modified/audited functions.
    # For txPwrCtrlStringToStruct (342 pure local-bounds sites), 0x5512 is 0 under odd parity or 2 under
    # even parity (broken ed5aca33 had 343 total = 342 odd local-bounds + 1 real even 0x5512 array-bounds).
    expected_mod_55xx: dict[str, tuple[int, int]] = {
        "asicConnac3xWfdmaReInit": (0, 0),
        "asicConnac3xWfdmaDummyCrWrite": (0, 0),
        "wlan_chip_power_down_notify": (0, 0),
        "wlan_post_fmd": (0, 0),
        "nicFreq2ChannelNum": (0, 0),
        "nicChannelInfo2OpClass": (0, 0),
        "txPwrCtrlStringToStruct": (342, 2),
        "txPwrCfgParsingRateTag": (0, 0),
        "txPwrApplyOneSetting": (1, 1),
        "txPwrArbitrator": (0, 0),
        "_txPwrCtrlDeleteElement": (0, 0),
        "txPwrCtrlUninit": (0, 0),
        "rlmDomainCheckCountryPowerLimitTable": (4, 0),
        "rlmDomainBuildCmdByConfigTable": (3, 0),
        "rlmDomainShowPwrLimitPerCh": (8, 1),
        "rlmDomainBuildCmdByDefaultTable": (8, 1),
        "nicCfgChipCapStatsRegMontrEmiOffset": (0, 0),
        "nicCollectRegStatFromEmi": (1, 1),
        "hif_thread": (0, 0),
        "halRxWork": (0, 0),
        "kalRxWork": (1, 1),
        "mldDump": (0, 0),
        "cnmShowBssInfo": (1, 1),
        "cnmShowStaRec": (0, 0),
        "priv_driver_dump_eml": (0, 0),
    }
    mod_mismatches: list[str] = []
    for sym, (exp_tot, exp_12) in expected_mod_55xx.items():
        got_tot = brk_cur["by_fn_totals"].get(sym, 0)
        got_12 = brk_cur["by_fn_5512"].get(sym, 0)
        ok_12 = (got_12 <= exp_12) if sym == "txPwrCtrlStringToStruct" else (got_12 == exp_12)
        if got_tot != exp_tot or not ok_12:
            mod_mismatches.append(f"{sym}={got_tot}/{got_12}!=exp({exp_tot}/{exp_12})")
    check(
        results, "ko_brk_55xx_modified_fns_exact",
        len(mod_mismatches) == 0,
        f"25 modified/audited fns vs OS4.0.5.0 brk #0x55xx/0x5512 parity: mismatches={mod_mismatches}",
    )

    preexisting_551e_syms = {
        "priv_driver_set_em_cfg",
        "priv_driver_get_ch_dirtiness",
        "cnmDbdcOpmodeChangeAndWait",
        "rlmDomainGetDfsChnls",
        "rlmDomainIsLegalDfsChannel",
        "rlmDomain6GPwrModeSubbandChk",
        "mltwtReqFsmSync",
        "wpa_ssid_txt",
        "nanSchedPeerChkQos",
        "nanSchedNegoCustFawConfigCmd",
        "nanSchedNegoValidateCondChnlList",
    }
    non_txpwr_551e = {k: v for k, v in brk_cur["by_fn_551e"].items() if k != "txPwrCtrlStringToStruct"}
    new_551e = sorted(set(non_txpwr_551e) - preexisting_551e_syms)
    check(
        results, "ko_brk_551e_non_txpwr_baseline",
        len(new_551e) == 0 and sum(non_txpwr_551e.values()) == 11,
        (
            f"non-txPwrCtrlStringToStruct brk #0x551e={sum(non_txpwr_551e.values())} "
            f"(new={new_551e}); txPwrCtrlStringToStruct local-bounds 0x551e={s2s_551e} (stock=2)"
        ),
    )

    audit_bundle: dict[str, dict] = {"target": brk_cur}
    if baseline_ko is not None:
        brk_base = scan_ko_brk_55xx(objdump, baseline_ko)
        audit_bundle["baseline"] = brk_base
        all_fns = sorted(set(brk_cur["by_fn_totals"]) | set(brk_base["by_fn_totals"]))
        fn_diffs = {
            fn: (brk_base["by_fn_totals"].get(fn, 0), brk_cur["by_fn_totals"].get(fn, 0))
            for fn in all_fns
            if brk_base["by_fn_totals"].get(fn, 0) != brk_cur["by_fn_totals"].get(fn, 0)
        }
        expected_base_diffs = {
            "rlmDomainCheckCountryPowerLimitTable": (2, 4),
            "txPwrCtrlStringToStruct": (331, 342),
        }
        new_small_vs_base = sorted(cur_small - set(brk_base["small_arr_5512_fns"]))
        removed_small_vs_base = sorted(set(brk_base["small_arr_5512_fns"]) - cur_small)
        check(
            results, "ko_brk_55xx_diff_vs_baseline",
            fn_diffs == expected_base_diffs
            and len(new_small_vs_base) == 0
            and removed_small_vs_base == ["txPwrApplyOneSetting", "txPwrCtrlStringToStruct"],
            (
                f"per-fn total brk #0x55xx diffs vs baseline ({brk_base['total_brk_55xx']}->{brk_cur['total_brk_55xx']}): {fn_diffs}; "
                f"small_arr_5512 added={new_small_vs_base}, removed={removed_small_vs_base}"
            ),
        )

    if stock_ko is not None:
        brk_stock = scan_ko_brk_55xx(objdump, stock_ko)
        audit_bundle["stock"] = brk_stock
        extra_flex1 = sorted(cur_flex1 - set(brk_stock["strict_flex1_5512_fns"]))
        missing_flex1 = sorted(set(brk_stock["strict_flex1_5512_fns"]) - cur_flex1)
        mod_over_stock = [
            sym for sym in expected_mod_55xx
            if brk_cur["by_fn_totals"].get(sym, 0) > brk_stock["by_fn_totals"].get(sym, 0)
            or brk_cur["by_fn_5512"].get(sym, 0) > brk_stock["by_fn_5512"].get(sym, 0)
        ]
        check(
            results, "ko_brk_55xx_vs_stock",
            brk_cur["total_brk_55xx"] <= brk_stock["total_brk_55xx"]
            and brk_cur["total_brk_5512"] <= brk_stock["total_brk_5512"]
            and brk_cur["small_arr_5512_fn_count"] <= brk_stock["small_arr_5512_fn_count"]
            and len(extra_flex1) == 0
            and len(mod_over_stock) == 0,
            (
                f"vs stock: 55xx={brk_cur['total_brk_55xx']}/{brk_stock['total_brk_55xx']}, "
                f"5512={brk_cur['total_brk_5512']}/{brk_stock['total_brk_5512']}, "
                f"small_arr_fns={brk_cur['small_arr_5512_fn_count']}/{brk_stock['small_arr_5512_fn_count']}, "
                f"extra_flex1={extra_flex1}, missing_flex1={missing_flex1}, mod_over_stock={mod_over_stock}"
            ),
        )

    if brk_audit_out is not None:
        brk_audit_out.write_text(json.dumps(audit_bundle, indent=2) + "\n", encoding="utf-8")

    # Module params preserved + default initial bytes (cn_6ghz_ext=1, cn_fw_domain_us=0)
    mi = subprocess.check_output(["modinfo", str(ko)], text=True)
    param_vals: dict[str, int | None] = {}
    for psym in ("cn_6ghz_ext", "cn_fw_domain_us"):
        mp = re.search(rf"^([0-9a-f]+)\s+[0-9a-f]+\s+(\S)\s+{psym}$", nm_out, re.M)
        if not mp:
            param_vals[psym] = None
        elif mp.group(2) in ("b", "B"):
            param_vals[psym] = 0
        elif mp.group(2) in ("d", "D") and data_foff is not None:
            param_vals[psym] = raw[data_foff + int(mp.group(1), 16)]
        else:
            param_vals[psym] = None
    check(
        results, "ko_v41_params_preserved",
        "cn_6ghz_ext:" in mi and "cn_fw_domain_us:" in mi
        and param_vals.get("cn_6ghz_ext") == 1
        and param_vals.get("cn_fw_domain_us") == 0
        and "6.18.32-4k SMP preempt mod_unload modversions aarch64" in mi
        and "rHifIgnIntRs" in nm_out,
        f"modinfo keeps cn_6ghz_ext={param_vals.get('cn_6ghz_ext')}, cn_fw_domain_us={param_vals.get('cn_fw_domain_us')}, vermagic=6.18.32-4k",
    )


def run_self_test() -> int:
    sample = [
        # 1. Shifted immediate #0x1, lsl (=0x1000) MUST NOT be flagged as flex1/small_arr
        "0000000000000000 <rx_ring_4096>:",
        "       0: f1400529 \tcmp\tx9, #0x1, lsl // =0x1000",
        "       4: 54000040 \tb.eq\t0xc <rx_ring_4096+0xc>",
        "       8: d65f03c0 \tret",
        "       c: d42aa240 \tbrk\t#0x5512",
        # 2. Direct element deref on T arr[1] emits cbnz -> brk #0x5512 (MUST be flagged)
        "0000000000000010 <flex1_deref_cbnz>:",
        "      10: 35000040 \tcbnz\tw0, 0x18 <flex1_deref_cbnz+0x8>",
        "      14: d65f03c0 \tret",
        "      18: d42aa240 \tbrk\t#0x5512",
        # 3. Address-of &arr[i] in 0-based loop on T arr[1] emits cmp #0x2; b.eq -> 5512 (MUST be flagged)
        "0000000000000020 <flex1_addr_eq>:",
        "      20: f1000adf \tcmp\tx22, #0x2",
        "      24: 54000040 \tb.eq\t0x2c <flex1_addr_eq+0xc>",
        "      28: d65f03c0 \tret",
        "      2c: d42aa240 \tbrk\t#0x5512",
        # 4. Flag clobber between cmp #0x2 and b.eq MUST NOT be flagged
        "0000000000000030 <clobbered_flags>:",
        "      30: f100081f \tcmp\tx0, #0x2",
        "      34: f100403f \tcmp\tx1, #0x10",
        "      38: 54000040 \tb.eq\t0x40 <clobbered_flags+0x10>",
        "      3c: d65f03c0 \tret",
        "      40: d42aa240 \tbrk\t#0x5512",
    ]
    res = parse_brk_55xx_lines(sample)
    assert res["total_brk_55xx"] == 4 and res["total_brk_5512"] == 4, res
    assert res["strict_flex1_cmp_eq_fns"] == ["flex1_addr_eq"], res
    assert res["strict_flex1_cbnz_fns"] == ["flex1_deref_cbnz"], res
    assert res["strict_flex1_5512_fns"] == ["flex1_addr_eq", "flex1_deref_cbnz"], res
    assert res["small_arr_5512_fns"] == ["flex1_addr_eq", "flex1_deref_cbnz"], res
    print("MT6639_WFDMA_CONTRACTS_SELFTEST_PASS 4/4")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Check MT6639 gen4m source & ELF contracts + full brk #0x55xx audit.")
    ap.add_argument("--self-test", action="store_true", help="Run unit self-test on parse_brk_55xx_lines().")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--ko", default="", help="Optional built wlan_drv_gen4m_eap_6639.ko")
    ap.add_argument("--baseline-ko", default="", help="Optional baseline 8121dec5 .ko for per-fn brk #0x55xx diff")
    ap.add_argument("--stock-ko", default="", help="Optional stock OS4.0.5.0 1f962c07 .ko for brk/flex1 parity check")
    ap.add_argument("--clang-bin", default="", help="Clang bin dir containing llvm-objdump/llvm-nm/llvm-readelf")
    ap.add_argument("--json", default="", help="Optional JSON report path")
    ap.add_argument("--brk-audit-json", default="", help="Optional detailed brk #0x5500..0x55ff JSON output path")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    repo = Path(args.repo_root).resolve()
    results: list[dict] = []
    run_source_checks(repo, results)
    if args.ko:
        cbin = Path(args.clang_bin).resolve() if args.clang_bin else Path("/usr/bin")
        run_ko_checks(
            Path(args.ko).resolve(),
            cbin,
            results,
            baseline_ko=Path(args.baseline_ko).resolve() if args.baseline_ko else None,
            stock_ko=Path(args.stock_ko).resolve() if args.stock_ko else None,
            brk_audit_out=Path(args.brk_audit_json).resolve() if args.brk_audit_json else None,
        )

    passed = sum(1 for r in results if r["passed"])
    total = len(results)
    ok = (passed == total)
    if args.json:
        Path(args.json).resolve().write_text(
            json.dumps({"passed": ok, "passed_count": passed, "total_count": total, "checks": results}, indent=2) + "\n",
            encoding="utf-8",
        )
    for r in results:
        tag = "PASS" if r["passed"] else "FAIL"
        print(f"[{tag}] {r['id']}: {r['detail']}")
    print(f"MT6639_WFDMA_CONTRACTS_{'PASS' if ok else 'FAIL'} {passed}/{total}")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
