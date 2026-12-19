#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static source + ELF64 .rela.* verification gate for xring_audio_asoc.ko.

Verifies:
  1. Source tree under xring-modules/drivers/audio (excluding asoc/codec and
     hw_soc) has 0 non-include/non-comment 'fk-*' string literals, and every
     COMP_PLATFORM / COMP_CPU entry in fk_dailink.h (including inside
     #ifdef AUDIO_ROUTES_RESERVE) maps to the OS4.0.5.0 DTB sound node lists.
  2. Built unsigned xring_audio_asoc.ko has:
       - 0 non-source-path 'fk-*' strings in .rodata* and .modinfo
       - Every compiled DAI link platform in OS4 DTB asoc-platform-names
       - Every compiled BE DAI link CPU in OS4 DTB asoc-cpu-names
       - Every compiled DAI link codec & FE CPU matching stock OS4.0.5.0 1-to-1
       - Exact DAI link count matching stock OS4.0.5.0 (40) when XR_I2S9_TX is
         guarded under AUDIO_ROUTES_RESERVE, and 0 dangling XR_I2S9_TX DAPM
         routes in i2s_route_capture / .rodata mixer strings
       - Patch 0016 preservation: all 8 xr_audif_* imports present,
         0 irq_of_parse_and_map imports, 0 duplicate xr-audif registration
       - Zero host home-directory path leakage
"""
from __future__ import annotations

import argparse
import json
import re
import struct
import subprocess
import sys
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True

REQUIRED_0016_XR_AUDIF_IMPORTS = (
    "xr_audif_ap_buf_put",
    "xr_audif_ap_dma_alloc",
    "xr_audif_ar_buf_put",
    "xr_audif_ar_dma_alloc",
    "xr_audif_close",
    "xr_audif_open",
    "xr_audif_start",
    "xr_audif_stop",
)

DAI_LINK_GROUPS = (
    "common_dai_links",
    "i2s_be_dai_links",
    "vad_i2s_be_dai_links",
    "mi2s0_be_dai_links",
    "tdm_be_dai_links",
    "usb_be_dai_links",
)


class Elf64Rel:
    """Minimal pure-Python ELF64 ET_REL reader for AArch64 .ko files."""

    def __init__(self, path: Path) -> None:
        self.path = path
        self.raw = path.read_bytes()
        if self.raw[:4] != b"\x7fELF" or self.raw[4] != 2 or self.raw[5] != 1:
            raise ValueError(f"Not an ELF64-LE file: {path}")
        (e_shoff,) = struct.unpack_from("<Q", self.raw, 40)
        e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", self.raw, 58)
        shs = [
            struct.unpack_from("<IIQQQQIIQQ", self.raw, e_shoff + i * e_shentsize)
            for i in range(e_shnum)
        ]
        shstr_off = shs[e_shstrndx][4]
        self.secs: dict[str, dict[str, int | str]] = {}
        self.sec_list: list[dict[str, Any]] = []
        for i, f in enumerate(shs):
            nm_off = shstr_off + f[0]
            nm = self.raw[nm_off : self.raw.find(b"\x00", nm_off)].decode("utf-8", "replace")
            rec = {
                "idx": i,
                "name": nm,
                "type": f[1],
                "flags": f[2],
                "addr": f[3],
                "off": f[4],
                "size": f[5],
                "link": f[6],
                "info": f[7],
            }
            self.sec_list.append(rec)
            self.secs[nm] = rec

        st = self.secs[".symtab"]
        strtab = self.sec_list[int(st["link"])]
        self.syms: list[dict[str, Any]] = []
        self.sym_by_name: dict[str, dict[str, Any]] = {}
        for i in range(int(st["size"]) // 24):
            sn, si, _so, shx, sv, ssz = struct.unpack_from("<IBBHQQ", self.raw, int(st["off"]) + i * 24)
            no = int(strtab["off"]) + sn
            nm = self.raw[no : self.raw.find(b"\x00", no)].decode("utf-8", "replace")
            rec = {
                "idx": i,
                "name": nm,
                "bind": si >> 4,
                "type": si & 0xF,
                "shndx": shx,
                "val": sv,
                "size": ssz,
            }
            self.syms.append(rec)
            if nm and nm not in self.sym_by_name:
                self.sym_by_name[nm] = rec

        self.relas: dict[int, dict[int, tuple[int, int, int]]] = {}
        for s in self.sec_list:
            if s["type"] == 4:  # SHT_RELA
                mp = self.relas.setdefault(int(s["info"]), {})
                for i in range(int(s["size"]) // 24):
                    ro, ri, ra = struct.unpack_from("<QQq", self.raw, int(s["off"]) + i * 24)
                    mp[ro] = (ri >> 32, ri & 0xFFFFFFFF, ra)

    def resolve_ptr(self, si: int, off: int) -> tuple[int, int] | None:
        r = self.relas.get(si, {}).get(off)
        if not r:
            return None
        sym = self.syms[r[0]]
        if sym["shndx"] == 0 or sym["shndx"] >= len(self.sec_list):
            return None
        return (int(sym["shndx"]), int(sym["val"]) + r[2])

    def read_cstr(self, target: tuple[int, int] | None) -> str | None:
        if target is None:
            return None
        si, off = target
        s = self.sec_list[si]
        if s["type"] == 8 or not str(s["name"]).startswith((".rodata", ".modinfo")):
            return None
        p = int(s["off"]) + off
        if p < 0 or p >= len(self.raw):
            return None
        end = self.raw.find(b"\x00", p)
        if end < 0:
            return None
        return self.raw[p:end].decode("utf-8", "replace")

    def read_u32(self, si: int, off: int) -> int:
        return struct.unpack_from("<I", self.raw, int(self.sec_list[si]["off"]) + off)[0]


def detect_dailink_layout(elf: Elf64Rel, prefix: str) -> tuple[int, int, int, int]:
    """Detect sizeof(snd_soc_dai_link), sizeof(component), plat_off, comp_dai_off."""
    vad = elf.sym_by_name[f"{prefix}_vad_i2s_be_dai_links"]
    link_sz = int(vad["size"])
    cm = elf.sym_by_name[f"{prefix}_common_dai_links"]
    si, base = int(cm["shndx"]), int(cm["val"])
    assert elf.read_cstr(elf.resolve_ptr(si, base + 0x00)) == "xrMedia0"
    assert elf.read_cstr(elf.resolve_ptr(si, base + 0x08)) == "XR_media0"

    cpu_t = elf.resolve_ptr(si, base + 0x10)
    assert cpu_t is not None
    dai_off = next(
        d for d in range(0, 64, 8) if elf.read_cstr(elf.resolve_ptr(cpu_t[0], cpu_t[1] + d)) == "XR_media0"
    )

    plat_off = None
    for d in range(0x28, 0x60, 8):
        pt = elf.resolve_ptr(si, base + d)
        if pt and elf.read_cstr(elf.resolve_ptr(pt[0], pt[1] + 0)) in ("xr-pcm-dsp.2", "fk-pcm-dsp.2"):
            plat_off = d
            break
    assert plat_off is not None, "Failed to locate platforms pointer in snd_soc_dai_link"

    i2s = elf.sym_by_name[f"{prefix}_i2s_be_dai_links"]
    i2s2_codecs = elf.resolve_ptr(int(i2s["shndx"]), int(i2s["val"]) + 4 * link_sz + 0x20)
    assert i2s2_codecs is not None
    spk_offs = [
        d
        for d in range(0, 256, 8)
        if elf.read_cstr(elf.resolve_ptr(i2s2_codecs[0], i2s2_codecs[1] + d)) == "xring-spk"
    ]
    assert len(spk_offs) >= 2
    comp_sz = spk_offs[1] - spk_offs[0]
    return link_sz, comp_sz, plat_off, dai_off


def extract_dailinks(elf: Elf64Rel, prefix: str) -> list[dict[str, Any]]:
    link_sz, comp_sz, plat_off, dai_off = detect_dailink_layout(elf, prefix)
    out: list[dict[str, Any]] = []
    for grp in DAI_LINK_GROUPS:
        sym = elf.sym_by_name[f"{prefix}_{grp}"]
        assert int(sym["size"]) % link_sz == 0
        cnt = int(sym["size"]) // link_sz
        for i in range(cnt):
            b = int(sym["val"]) + i * link_sz
            si = int(sym["shndx"])

            def _read_comps(po: int, co: int) -> list[list[str | None]]:
                t = elf.resolve_ptr(si, b + po)
                n = elf.read_u32(si, b + co)
                items: list[list[str | None]] = []
                if t is not None:
                    for j in range(n):
                        xo = t[1] + j * comp_sz
                        items.append([
                            elf.read_cstr(elf.resolve_ptr(t[0], xo + 0)),
                            elf.read_cstr(elf.resolve_ptr(t[0], xo + dai_off)),
                        ])
                return items

            out.append({
                "group": grp,
                "name": elf.read_cstr(elf.resolve_ptr(si, b + 0x00)),
                "stream": elf.read_cstr(elf.resolve_ptr(si, b + 0x08)),
                "cpus": _read_comps(0x10, 0x18),
                "codecs": _read_comps(0x20, 0x28),
                "platforms": _read_comps(plat_off, plat_off + 8),
            })
    return out


def extract_driver_component_names(elf: Elf64Rel) -> dict[str, str]:
    """Extract .name string from platform_driver and snd_soc_component_driver symbols."""
    names: dict[str, str] = {}
    for s in elf.syms:
        nm = s["name"]
        if not nm or nm.startswith("__") or s["size"] == 0 or s["shndx"] == 0:
            continue
        sec_nm = str(elf.sec_list[s["shndx"]]["name"])
        if not sec_nm.startswith((".data", ".rodata")):
            continue
        if nm.endswith("_component"):
            val = elf.read_cstr(elf.resolve_ptr(s["shndx"], s["val"] + 0))
            if val:
                names[nm] = val
        elif nm.endswith("_driver") or nm in ("fk_dai_i2s", "xr_dai_i2s"):
            # platform_driver.driver.name is at +0x28 on Linux 6.18 arm64
            val = elf.read_cstr(elf.resolve_ptr(s["shndx"], s["val"] + 0x28))
            if val:
                names[nm] = val
    return names


def extract_dapm_route_strings(elf: Elf64Rel, sym_name: str) -> list[str]:
    sym = elf.sym_by_name[sym_name]
    out: list[str] = []
    for d in range(0, int(sym["size"]), 8):
        cs = elf.read_cstr(elf.resolve_ptr(int(sym["shndx"]), int(sym["val"]) + d))
        if cs:
            out.append(cs)
    return out


def extract_aif_dev_cfg(elf: Elf64Rel) -> list[list[int]]:
    sym = elf.sym_by_name["aif_dev_cfg"]
    sec = elf.sec_list[int(sym["shndx"])]
    assert int(sym["size"]) == 54 * 16, f"unexpected aif_dev_cfg size: {sym['size']}"
    out: list[list[int]] = []
    for i in range(54):
        vals = struct.unpack_from("<4I", elf.raw, int(sec["off"]) + int(sym["val"]) + i * 16)
        out.append(list(vals))
    return out


def extract_aif_fmt_control_names(elf: Elf64Rel, sym_name: str) -> list[str]:
    sym = elf.sym_by_name[sym_name]
    si, base = int(sym["shndx"]), int(sym["val"])
    assert int(sym["size"]) == 46 * 80, f"unexpected {sym_name} size: {sym['size']}"
    out: list[str] = []
    for i in range(46):
        nm = elf.read_cstr(elf.resolve_ptr(si, base + i * 80 + 0x10))
        out.append(nm if nm is not None else "<null>")
    return out


def extract_common_dailink_ids(elf: Elf64Rel, prefix: str) -> dict[str, int]:
    link_sz, _csz, _poff, _doff = detect_dailink_layout(elf, prefix)
    cm = elf.sym_by_name[f"{prefix}_common_dai_links"]
    si, base = int(cm["shndx"]), int(cm["val"])
    cnt = int(cm["size"]) // link_sz
    id_off = None
    for off in range(0, link_sz, 4):
        if [elf.read_u32(si, base + i * link_sz + off) for i in range(4)] == [0, 1, 2, 3]:
            id_off = off
            break
    assert id_off is not None, f"Failed to locate .id offset in {prefix}_common_dai_links"
    return {
        str(elf.read_cstr(elf.resolve_ptr(si, base + i * link_sz + 0x00))): elf.read_u32(si, base + i * link_sz + id_off)
        for i in range(cnt)
    }


def extract_crc_exports(elf: Elf64Rel) -> dict[str, str]:
    out: dict[str, str] = {}
    for s in elf.syms:
        nm = str(s["name"])
        if nm.startswith("__crc_") and int(s["shndx"]) == 0xFFF1:  # SHN_ABS
            out[nm[len("__crc_"):]] = f"0x{int(s['val']) & 0xFFFFFFFF:08x}"
    # Fallback for CONFIG_MODULE_REL_CRCS (.kcrctab/.kcrctab_gpl) via modprobe/kcrctab section
    if not out:
        for sec_nm in ("__kcrctab", "__kcrctab_gpl"):
            if sec_nm not in elf.secs:
                continue
            tab_nm = sec_nm.replace("__kcrctab", "__ksymtab")
            if tab_nm not in elf.secs:
                continue
            crc_sec = elf.secs[sec_nm]
            tab_sec = elf.secs[tab_nm]
            cnt = int(crc_sec["size"]) // 4
            for i in range(cnt):
                crc = struct.unpack_from("<I", elf.raw, int(crc_sec["off"]) + i * 4)[0]
                t_idx = int(tab_sec["idx"])
                # Find symbol name in __ksymtab_strings at +4 or +8
                ent_sz = int(tab_sec["size"]) // cnt
                if ent_sz == 12:
                    # PREL32: value_offset(4), name_offset(4), namespace_offset(4)
                    r = elf.relas.get(t_idx, {}).get(i * 12 + 4)
                    if r:
                        sym = elf.syms[r[0]]
                        sn = elf.sec_list[int(sym["shndx"])]
                        p = int(sn["off"]) + int(sym["val"]) + r[2]
                        end = elf.raw.find(b"\x00", p)
                        snm = elf.raw[p:end].decode("utf-8", "replace")
                        out[snm] = f"0x{crc:08x}"
    return out


def extract_versions_table(elf: Elf64Rel) -> dict[str, str]:
    out: dict[str, str] = {}
    if "__versions" in elf.secs:
        sec = elf.secs["__versions"]
        off = int(sec["off"])
        for i in range(int(sec["size"]) // 64):
            crc = struct.unpack_from("<Q", elf.raw, off + i * 64)[0] & 0xFFFFFFFF
            raw_nm = elf.raw[off + i * 64 + 8 : off + (i + 1) * 64]
            nm = raw_nm.split(b"\x00", 1)[0].decode("utf-8", "replace")
            if nm:
                out[nm] = f"0x{crc:08x}"
    return out


def extract_kcfi_typeids(elf: Elf64Rel) -> dict[str, str]:
    out: dict[str, str] = {}
    for s in elf.syms:
        nm = str(s["name"])
        if nm.startswith("__kcfi_typeid_") and int(s["shndx"]) == 0xFFF1:
            out[nm] = f"0x{int(s['val']) & 0xFFFFFFFF:08x}"
    return out


def extract_modinfo(elf: Elf64Rel) -> dict[str, list[str]]:
    res: dict[str, list[str]] = {}
    if ".modinfo" not in elf.secs:
        return res
    sec = elf.secs[".modinfo"]
    blob = elf.raw[int(sec["off"]) : int(sec["off"]) + int(sec["size"])]
    for item in blob.split(b"\x00"):
        if b"=" in item:
            k, v = item.decode("utf-8", "replace").split("=", 1)
            res.setdefault(k, []).append(v)
    return res


def extract_rodata_modinfo_strings(elf: Elf64Rel) -> dict[str, list[str]]:
    res: dict[str, list[str]] = {}
    for s in elf.sec_list:
        nm = str(s["name"])
        if nm.startswith((".rodata", ".modinfo")) and s["type"] == 1 and s["size"] > 0:
            chunk = elf.raw[int(s["off"]) : int(s["off"]) + int(s["size"])]
            strs = sorted({
                p.decode("ascii")
                for p in chunk.split(b"\x00")
                if 2 <= len(p) <= 256 and all(32 <= b < 127 or b in (9, 10) for b in p)
            })
            res[nm] = strs
    return res


def check_source_tree(repo: Path, dtb_plats: set[str], dtb_cpus: set[str]) -> dict[str, Any]:
    audio_root = repo / "xring-modules/drivers/audio"
    leftover: list[dict[str, Any]] = []
    for p in sorted(audio_root.rglob("*.[ch]")):
        rel = str(p.relative_to(audio_root))
        if rel.startswith(("asoc/codec/", "hw_soc/")):
            continue
        for i, ln in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            s = ln.strip()
            if s.startswith(("#include", "//", "*")):
                continue
            ms = re.findall(r'"[^"]*fk-[^"]*"', ln, re.IGNORECASE)
            if ms:
                leftover.append({"file": rel, "line": i, "matches": ms})

    dlh = (audio_root / "asoc/fk_dailink.h").read_text(encoding="utf-8")
    plats = re.findall(r'COMP_PLATFORM\("([^"]+)"\)', dlh)
    cpus = re.findall(r'COMP_CPU\("([^"]+)"\)', dlh)
    be_cpus = [c for c in cpus if c.startswith("xr-")]
    miss_plats = sorted({x for x in plats if x not in dtb_plats})
    miss_cpus = sorted({x for x in be_cpus if x not in dtb_cpus})
    unused_dtb_plats = sorted(dtb_plats - set(plats))
    unused_dtb_cpus = sorted(dtb_cpus - set(be_cpus))

    return {
        "passed": (
            len(leftover) == 0
            and len(miss_plats) == 0
            and len(miss_cpus) == 0
            and len(unused_dtb_plats) == 0
            and len(unused_dtb_cpus) == 0
            and len(plats) == 64
            and len(be_cpus) == 46
        ),
        "leftover_fk_literals": leftover,
        "fk_dailink_comp_platform_count": len(plats),
        "fk_dailink_comp_cpu_xr_count": len(be_cpus),
        "fk_dailink_missing_in_dtb_platforms": miss_plats,
        "fk_dailink_missing_in_dtb_cpus": miss_cpus,
        "dtb_platforms_uncovered": unused_dtb_plats,
        "dtb_cpus_uncovered": unused_dtb_cpus,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify xring_audio_asoc.ko against OS4.0.5.0 DTB and stock .ko")
    ap.add_argument("--repo", required=True)
    ap.add_argument("--dtb", required=True)
    ap.add_argument("--stock-ko", required=True)
    ap.add_argument("--built-ko", required=True)
    ap.add_argument("--llvm-nm", default="llvm-nm")
    ap.add_argument("--llvm-objdump", default="llvm-objdump")
    ap.add_argument("--ref-ko", default="", help="Optional reference .ko for 79/79 export CRC & import delta check")
    ap.add_argument("--vendor-symvers", default="", help="Optional vendor-modules.symvers for 79/79 export CRC check")
    ap.add_argument("--vmlinux-kcfi", default="", help="Optional vmlinux __kcfi_typeid_* table (sym\\t0xval)")
    ap.add_argument("--expect-vermagic", default="6.18.67-4k SMP preempt mod_unload modversions aarch64")
    ap.add_argument("--expect-module-layout", default="0x52fccfcc")
    ap.add_argument("--json-out", default="")
    args = ap.parse_args()

    dtb = Path(args.dtb)
    dtb_plats = subprocess.check_output(["fdtget", "-t", "s", str(dtb), "/sound", "asoc-platform-names"], text=True).split()
    dtb_cpus = subprocess.check_output(["fdtget", "-t", "s", str(dtb), "/sound", "asoc-cpu-names"], text=True).split()
    dtb_codecs = subprocess.check_output(["fdtget", "-t", "s", str(dtb), "/sound", "asoc-codec-names"], text=True).split()

    src_rep = check_source_tree(Path(args.repo), set(dtb_plats), set(dtb_cpus))

    stock_elf = Elf64Rel(Path(args.stock_ko))
    built_elf = Elf64Rel(Path(args.built_ko))

    stock_links = extract_dailinks(stock_elf, "xr")
    built_links = extract_dailinks(built_elf, "fk")

    # 1. Check all built DAI link platforms and BE CPUs against DTB
    plat_set = set(dtb_plats)
    cpu_set = set(dtb_cpus)
    bad_plats = []
    bad_be_cpus = []
    for lk in built_links:
        for pn, _ in lk["platforms"]:
            if pn not in plat_set:
                bad_plats.append({"link": lk["name"], "platform": pn})
        if lk["group"] != "common_dai_links":
            for _, dn in lk["cpus"]:
                if dn not in cpu_set:
                    bad_be_cpus.append({"link": lk["name"], "cpu": dn})

    # 2. Check 1-to-1 parity vs stock OS4.0.5.0 DAI links
    s_map = {lk["name"]: lk for lk in stock_links}
    b_map = {lk["name"]: lk for lk in built_links}
    only_stock = sorted(set(s_map) - set(b_map))
    only_built = sorted(set(b_map) - set(s_map))
    link_diffs = []
    for nm in [lk["name"] for lk in stock_links]:
        if nm in b_map and s_map[nm] != b_map[nm]:
            link_diffs.append({"name": nm, "stock": s_map[nm], "built": b_map[nm]})

    # 3. Check fk-* strings in built .rodata* and .modinfo (distinguish source file paths)
    sec_strs = extract_rodata_modinfo_strings(built_elf)
    src_path_rx = re.compile(r"^(?:acore|asoc|common|adsp)/fk-[a-z0-9_-]+\.c$")
    fk_src_paths: list[str] = []
    fk_non_path: list[dict[str, str]] = []
    i2s9_rodata: list[str] = []
    for sec_nm, strs in sec_strs.items():
        for s in strs:
            if "fk-" in s.lower():
                if src_path_rx.match(s):
                    fk_src_paths.append(s)
                else:
                    fk_non_path.append({"section": sec_nm, "string": s})
            if re.search(r"xr-dai-adsp-i2s\.19|Mixer XR_I2S9_TX", s):
                i2s9_rodata.append(s)

    # 4. Check i2s_route_capture parity with stock (no dangling XR_I2S9_TX route)
    stock_cap_routes = extract_dapm_route_strings(stock_elf, "i2s_route_capture")
    built_cap_routes = extract_dapm_route_strings(built_elf, "i2s_route_capture")

    # 5. Check all driver/component names in built match stock xr-* (for corresponding symbols)
    stock_names = set(extract_driver_component_names(stock_elf).values())
    built_drv_map = extract_driver_component_names(built_elf)
    unmatched_drv_names = {
        k: v for k, v in sorted(built_drv_map.items())
        if v.startswith("xr-") and v not in stock_names
    }
    fk_drv_names = {k: v for k, v in sorted(built_drv_map.items()) if "fk-" in v}
    ipc_drv_name = built_drv_map.get("xr_audio_ipc_platform_driver")
    mbx_drv_name = built_drv_map.get("xr_audio_mbx_platform_driver")

    # 5b. R8-r5: xrSpatial.id == 12, 46/46 XR_* kcontrol parity, 0 FK_XR_* strings, aif_dev_cfg[46..49] == (48000,16,4,0)
    stock_ids = extract_common_dailink_ids(stock_elf, "xr")
    built_ids = extract_common_dailink_ids(built_elf, "fk")
    spatial_id = built_ids.get("xrSpatial")
    fe_ids_unique = len(set(built_ids.values())) == len(built_ids)

    stock_aif_fmt = extract_aif_fmt_control_names(stock_elf, "xr_aif_fmt_controls")
    built_aif_fmt = extract_aif_fmt_control_names(built_elf, "fk_aif_fmt_controls")
    aif_fmt_xr_count = sum(1 for n in built_aif_fmt if n.startswith("XR_"))
    fk_xr_strings = [
        {"section": sn, "string": st}
        for sn, strs in sec_strs.items()
        for st in strs
        if "FK_XR_" in st
    ]

    stock_aif_cfg = extract_aif_dev_cfg(stock_elf)
    built_aif_cfg = extract_aif_dev_cfg(built_elf)
    tdm78_expected = [48000, 16, 4, 0]
    tdm78_actual = {idx: built_aif_cfg[idx] for idx in (46, 47, 48, 49)}
    tdm78_ok = all(built_aif_cfg[idx] == tdm78_expected for idx in (46, 47, 48, 49))
    aif_cfg_diffs = [
        {"idx": i, "stock": stock_aif_cfg[i], "built": built_aif_cfg[i]}
        for i in range(54)
        if stock_aif_cfg[i] != built_aif_cfg[i]
    ]

    # 5c. R8-r5 disassembly checks: brk #0x551e == 0, fk_audio_tool_msg_handle brk == 0,
    #     event_handler udiv loop, fk_mbx_msg_get usleep_range_state + dsb ld
    dis_all = subprocess.check_output([args.llvm_objdump, "-dr", str(built_elf.path)], text=True)
    brk_551e_hits: list[str] = []
    brk_55xx_total = 0
    tool_msg_brk_55xx = 0
    tool_read_brk_55xx = 0
    ev_brk_55xx = 0
    mbx_brk_55xx = 0
    fortify_panic_in_tool = 0
    cur_fn = ""
    fn_chunks: dict[str, list[str]] = {}
    for ln in dis_all.splitlines():
        m_fn = re.match(r"^[0-9a-f]+\s+<([^>]+)>:", ln)
        if m_fn:
            cur_fn = m_fn.group(1)
            fn_chunks.setdefault(cur_fn, []).append(ln)
            continue
        if cur_fn in ("fk_mbx_msg_get", "event_handler", "fk_audio_tool_msg_handle", "fk_audio_tool_dump_read"):
            fn_chunks[cur_fn].append(ln)
        if re.search(r"\bbrk\s+#0x55[0-9a-fA-F]{2}\b", ln):
            brk_55xx_total += 1
            if re.search(r"\bbrk\s+#0x551e\b", ln, re.IGNORECASE):
                brk_551e_hits.append(f"{cur_fn}: {ln.strip()}")
            if cur_fn == "fk_audio_tool_msg_handle":
                tool_msg_brk_55xx += 1
            elif cur_fn == "fk_audio_tool_dump_read":
                tool_read_brk_55xx += 1
            elif cur_fn == "event_handler":
                ev_brk_55xx += 1
            elif cur_fn == "fk_mbx_msg_get":
                mbx_brk_55xx += 1
        if cur_fn == "fk_audio_tool_msg_handle" and "__fortify_panic" in ln:
            fortify_panic_in_tool += 1

    mbx_dis = "\n".join(fn_chunks.get("fk_mbx_msg_get", []))
    mbx_has_usleep = "usleep_range_state" in mbx_dis
    mbx_has_dsb_ld = bool(re.search(r"\bdsb\s+ld\b", mbx_dis))
    ev_dis = "\n".join(fn_chunks.get("event_handler", []))
    ev_has_udiv = bool(re.search(r"\budiv\b", ev_dis))
    ev_has_elapsed = "snd_pcm_period_elapsed" in ev_dis

    # 5d. vermagic, module_layout, 79/79 export CRC drift, KCFI typeids
    modinfo = extract_modinfo(built_elf)
    vermagic = modinfo.get("vermagic", [""])[0]
    vermagic_ok = vermagic == args.expect_vermagic
    versions = extract_versions_table(built_elf)
    module_layout_crc = versions.get("module_layout", "")
    module_layout_ok = module_layout_crc.lower() == args.expect_module_layout.lower()

    export_crc_rep: dict[str, Any] = {"checked": False}
    export_crc_ok = True
    built_exports = extract_crc_exports(built_elf)
    ref_exports: dict[str, str] = {}
    if args.ref_ko:
        ref_elf = Elf64Rel(Path(args.ref_ko))
        ref_exports = extract_crc_exports(ref_elf)
    elif args.vendor_symvers:
        for ln in Path(args.vendor_symvers).read_text(encoding="utf-8").splitlines():
            cols = ln.split("\t")
            if len(cols) >= 3 and cols[2].strip().replace("-", "_") == "xring_audio_asoc":
                ref_exports[cols[1].strip()] = cols[0].strip().lower()
    if ref_exports:
        drift = {s: {"ref": c, "built": built_exports.get(s)} for s, c in sorted(ref_exports.items()) if built_exports.get(s) != c}
        added_e = sorted(set(built_exports) - set(ref_exports))
        export_crc_ok = len(built_exports) == 79 and len(ref_exports) == 79 and not drift and not added_e
        export_crc_rep = {
            "checked": True,
            "built_count": len(built_exports),
            "ref_count": len(ref_exports),
            "drift_count": len(drift),
            "drift": drift,
            "added": added_e,
        }

    kcfi_rep: dict[str, Any] = {"checked": False}
    kcfi_ok = True
    if args.vmlinux_kcfi:
        vm_kcfi: dict[str, str] = {}
        for ln in Path(args.vmlinux_kcfi).read_text(encoding="utf-8").splitlines():
            cols = ln.strip().split("\t")
            if len(cols) >= 2:
                vm_kcfi[cols[0].strip()] = cols[1].strip().lower()
        ko_kcfi = extract_kcfi_typeids(built_elf)
        mism = {s: {"vmlinux": vm_kcfi[s], "ko": v} for s, v in sorted(ko_kcfi.items()) if s in vm_kcfi and vm_kcfi[s] != v}
        matched = sum(1 for s in ko_kcfi if s in vm_kcfi and vm_kcfi[s] == ko_kcfi[s])
        kcfi_ok = len(mism) == 0 and len(ko_kcfi) > 0
        kcfi_rep = {
            "checked": True,
            "ko_typeids": len(ko_kcfi),
            "vmlinux_matched": matched,
            "mismatches": mism,
        }

    # 6. Check patch 0016 preservation (8 xr_audif_* imports, 0 irq_of_parse_and_map, 0 platform_driver_register in xr_audif_init)
    nm_u = subprocess.check_output([args.llvm_nm, "-u", str(built_elf.path)], text=True)
    undefs = {ln.split()[1] for ln in nm_u.splitlines() if len(ln.split()) >= 2 and ln.split()[0] == "U"}
    missing_0016 = [s for s in REQUIRED_0016_XR_AUDIF_IMPORTS if s not in undefs]
    has_irq_map = "irq_of_parse_and_map" in undefs
    dis_init = subprocess.check_output(
        [args.llvm_objdump, "-dr", "--disassemble-symbols=xr_audif_init", str(built_elf.path)],
        text=True,
    )
    has_dup_audif_reg = "platform_driver_register" in dis_init

    # 7. Check no host home-directory path leak and no CMS signature trailer
    raw_b = built_elf.raw
    home_rx = b"/" + b"ho" + b"me/" + rb"[^\x00\s\"']{1,120}"
    home_leaks = [m.decode("utf-8", "replace") for m in re.findall(home_rx, raw_b)]
    has_cms_sig = raw_b.endswith(b"~Module signature appended~\n")

    passed = all([
        src_rep["passed"],
        len(stock_links) == 40,
        len(built_links) == 40,
        len(bad_plats) == 0,
        len(bad_be_cpus) == 0,
        len(only_stock) == 0,
        len(only_built) == 0,
        len(link_diffs) == 0,
        len(fk_non_path) == 0,
        len(i2s9_rodata) == 0,
        stock_cap_routes == built_cap_routes,
        len(unmatched_drv_names) == 0,
        len(fk_drv_names) == 0,
        ipc_drv_name == "xr-audio-ipc",
        mbx_drv_name == "xr-audio-mbx",
        spatial_id == 12,
        fe_ids_unique,
        aif_fmt_xr_count == 46,
        built_aif_fmt == stock_aif_fmt,
        len(fk_xr_strings) == 0,
        tdm78_ok,
        len(aif_cfg_diffs) == 0,
        len(brk_551e_hits) == 0,
        tool_msg_brk_55xx == 0,
        tool_read_brk_55xx == 0,
        ev_brk_55xx == 0,
        mbx_brk_55xx == 0,
        fortify_panic_in_tool == 0,
        mbx_has_usleep,
        mbx_has_dsb_ld,
        ev_has_udiv,
        ev_has_elapsed,
        vermagic_ok,
        module_layout_ok,
        export_crc_ok,
        kcfi_ok,
        len(missing_0016) == 0,
        not has_irq_map,
        not has_dup_audif_reg,
        len(home_leaks) == 0,
        not has_cms_sig,
    ])

    report = {
        "passed": passed,
        "dtb_counts": {
            "asoc_platform_names": len(dtb_plats),
            "asoc_cpu_names": len(dtb_cpus),
            "asoc_codec_names": len(dtb_codecs),
        },
        "source_check": src_rep,
        "dailink_check": {
            "stock_count": len(stock_links),
            "built_count": len(built_links),
            "bad_platforms_not_in_dtb": bad_plats,
            "bad_be_cpus_not_in_dtb": bad_be_cpus,
            "only_in_stock": only_stock,
            "only_in_built": only_built,
            "field_diffs_vs_stock": link_diffs,
        },
        "string_hygiene": {
            "fk_source_path_count": len(fk_src_paths),
            "fk_source_paths": sorted(fk_src_paths),
            "fk_non_path_count": len(fk_non_path),
            "fk_non_path": fk_non_path,
            "leftover_i2s9_tx_active_strings": i2s9_rodata,
        },
        "dapm_check": {
            "stock_i2s_route_capture": stock_cap_routes,
            "built_i2s_route_capture": built_cap_routes,
            "matches_stock": stock_cap_routes == built_cap_routes,
        },
        "driver_component_check": {
            "checked_count": len(built_drv_map),
            "fk_names": fk_drv_names,
            "unmatched_xr_names": unmatched_drv_names,
            "xr_audio_ipc_platform_driver": ipc_drv_name,
            "xr_audio_mbx_platform_driver": mbx_drv_name,
        },
        "r8_r5_parity": {
            "xr_spatial_id": spatial_id,
            "stock_xr_spatial_id": stock_ids.get("xrSpatial"),
            "fe_ids_unique": fe_ids_unique,
            "aif_fmt_xr_count": aif_fmt_xr_count,
            "aif_fmt_matches_stock_46": built_aif_fmt == stock_aif_fmt,
            "fk_xr_string_count": len(fk_xr_strings),
            "fk_xr_strings": fk_xr_strings[:20],
            "aif_dev_cfg_46_49": tdm78_actual,
            "aif_dev_cfg_46_49_ok": tdm78_ok,
            "aif_dev_cfg_diffs_vs_stock": aif_cfg_diffs,
            "brk_0x551e_count": len(brk_551e_hits),
            "brk_0x551e_hits": brk_551e_hits,
            "fk_audio_tool_msg_handle_brk_55xx": tool_msg_brk_55xx,
            "fk_audio_tool_dump_read_brk_55xx": tool_read_brk_55xx,
            "event_handler_brk_55xx": ev_brk_55xx,
            "fk_mbx_msg_get_brk_55xx": mbx_brk_55xx,
            "fk_audio_tool_msg_handle_fortify_panic": fortify_panic_in_tool,
            "module_total_brk_55xx": brk_55xx_total,
            "mbx_has_usleep_range_state": mbx_has_usleep,
            "mbx_has_dsb_ld": mbx_has_dsb_ld,
            "event_handler_has_udiv": ev_has_udiv,
            "event_handler_has_period_elapsed": ev_has_elapsed,
            "vermagic": vermagic,
            "vermagic_ok": vermagic_ok,
            "module_layout_crc": module_layout_crc,
            "module_layout_ok": module_layout_ok,
            "export_crc": export_crc_rep,
            "kcfi": kcfi_rep,
        },
        "patch_0016_preservation": {
            "required_xr_audif_imports": list(REQUIRED_0016_XR_AUDIF_IMPORTS),
            "missing_imports": missing_0016,
            "irq_of_parse_and_map_present": has_irq_map,
            "xr_audif_init_registers_driver": has_dup_audif_reg,
        },
        "binary_hygiene": {
            "home_path_leak_count": len(home_leaks),
            "has_cms_signature_trailer": has_cms_sig,
        },
    }

    if args.json_out:
        out_p = Path(args.json_out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print(
        f"AUDIO_ELF_VERIFY={'PASS' if passed else 'FAIL'} "
        f"links={len(built_links)}/{len(stock_links)} diffs={len(link_diffs)} "
        f"spatial_id={spatial_id} aif_xr={aif_fmt_xr_count}/46 fk_xr={len(fk_xr_strings)} "
        f"tdm78_ok={tdm78_ok} cfg_diffs={len(aif_cfg_diffs)} "
        f"brk551e={len(brk_551e_hits)} tool_brk={tool_msg_brk_55xx} tot_brk={brk_55xx_total} "
        f"mbx_retry={mbx_has_usleep and mbx_has_dsb_ld} ev_udiv={ev_has_udiv and ev_has_elapsed} "
        f"fk_non_path={len(fk_non_path)} i2s9_cap_eq={stock_cap_routes == built_cap_routes} "
        f"audif_0016_ok={len(missing_0016) == 0 and not has_irq_map and not has_dup_audif_reg} "
        f"vermagic_ok={vermagic_ok} layout_ok={module_layout_ok} "
        f"exp_ok={export_crc_ok} kcfi_ok={kcfi_ok}"
    )
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
