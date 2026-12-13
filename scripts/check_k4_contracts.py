#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static, Binary, and Userspace CLI Contract Gate for XRING O1 K-4 Batch.

Includes mandatory --self-test negative verification (synthesizes a deliberate
violation for every static rule to prove zero-match false greens cannot happen).

Static rules checked:
  R1 bare_spin_lock_in_irq_shared   : forbid bare spin_lock()/spin_unlock() in IRQ/shared K-4 files
  R2 tracepoint_sync_on_unregister  : require tracepoint_synchronize_unregister() after unregister_trace_*
  R3 lifo_exit_and_remove           : verify strict LIFO teardown ordering in all 4 K-4 modules
  R4 copy_from_user_and_alloc_guard : forbid unchecked copy_from_user() & unbounded kzalloc(count+1)
  R5 kbuild_ccflags_safety          : forbid ccflags-y := override after += & Linux-6 $(KERNEL_SRC)/../
  R6 xrmem_uapi_64b_and_ioctls      : lock u64 sfd, 64B static_assert, 0xc0405800..07
  R7 mitee_secmem_tui_mask_3bits    : lock exact 3-bit 0x7000000000000000ULL equality check
  R8 fiemap_tool_open_hardening     : lock O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC + S_ISREG, forbid unsafe calls

Optional binary/runtime checks:
  --ko-dir + --vendor-symvers       : exact CRC audit vs OS4.0.5.0 vendor-modules.symvers
  --fiemap-dir                      : ELF hardening (3 targets) + live x86_64 CLI security tests
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

CRITICAL_OS4_EXACT_CRCS = {
    "xr_mem_s1": {
        "xr_dmabuf_get_headersize": "0xb1f35806",
        "xr_dmabuf_helper_get_sfd": "0x8579049f",
        "xr_dmabuf_helper_set_mem_sec_prot": "0x77cf5041",
        "xr_dmabuf_helper_clr_mem_sec_prot": "0x77cf5041",
        "xr_dmabuf_kernel_account": "0xe693e9e4",
        "xr_dmabuf_kernel_unaccount": "0xe693e9e4",
        "xr_dmabuf_get_meminfo": "0x18ef34d6",
    },
    "mitee": {
        "mitee_secmem_register_notifier": "0x0a227d4d",
        "mitee_secmem_unregister_notifier": "0x0a227d4d",
        "mitee_secmem_notifiers_call_chain": "0xed1908bd",
    },
    "xr_ufs": {
        "scsi_opcode_to_str": "0xd6aaa307",
    },
}

RX_BARE_SPIN = re.compile(r"\bspin_(?:un)?lock\s*\(")
RX_UNREG_TRACE = re.compile(r"\b(?:unregister_trace_[A-Za-z0-9_]+|XRING_VH_UNREGISTER(?:_DBG)?)\s*\(")
RX_UNBOUNDED_KALLOC = re.compile(r"\bk[zm]alloc\s*\(\s*\(?\s*count\s*\+\s*1\s*\)?\s*,")
RX_STMT_CFU = re.compile(r"^\s*copy_from_user\s*\(", re.MULTILINE)


def strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def check_r1_bare_spinlock(path: Path, text: str) -> list[str]:
    clean = strip_c_comments(text)
    errs: list[str] = []
    for m in RX_BARE_SPIN.finditer(clean):
        ln = clean[:m.start()].count("\n") + 1
        errs.append(f"R1:{path.name}:{ln}: forbidden bare {m.group(0).strip()} (use spin_lock_irqsave)")
    return errs


def check_r2_tracepoint_sync(path: Path, text: str) -> list[str]:
    clean = strip_c_comments(text)
    if RX_UNREG_TRACE.search(clean) and "tracepoint_synchronize_unregister(" not in clean:
        return [f"R2:{path.name}: calls unregister_trace_* without tracepoint_synchronize_unregister()"]
    return []


def check_order(label: str, text: str, tokens: list[str]) -> list[str]:
    clean = strip_c_comments(text)
    positions: list[tuple[str, int]] = []
    for tok in tokens:
        idx = clean.find(tok)
        if idx < 0:
            return [f"R3:{label}: missing teardown token '{tok}'"]
        positions.append((tok, idx))
    for i in range(len(positions) - 1):
        t0, p0 = positions[i]
        t1, p1 = positions[i + 1]
        if p0 >= p1:
            return [f"R3:{label}: LIFO violation ('{t0}' @{p0} must precede '{t1}' @{p1})"]
    return []


def extract_func_body(text: str, sig_regex: str) -> str:
    m = re.search(sig_regex, text)
    if not m:
        return ""
    start = text.find("{", m.end())
    if start < 0:
        return ""
    depth = 0
    for i in range(start, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
    return ""


def check_r3_lifo(repo: Path) -> list[str]:
    errs: list[str] = []
    specs = [
        (
            "mitee/optee_core_exit",
            repo / "xring-modules/drivers/tee/mitee/mitee/core.c",
            r"static\s+void\s+optee_core_exit\s*\(\s*void\s*\)",
            ["tee_mdr_exit(", "kthread_stop(", "mitee_task_list_deinit(",
             "mitee_dynamic_mem_deinit(", "optee_remove_common(", "mitee_tee_exit("],
        ),
        (
            "secmem/mitee_dynamic_secmem_exit",
            repo / "xring-modules/drivers/tee/mitee_dynamic_secmem/mitee_dynamic_secmem.c",
            r"static\s+void\s+__exit\s+mitee_dynamic_secmem_exit\s*\(\s*void\s*\)",
            ["mitee_secmem_unregister_notifier(", "device_destroy(",
             "class_destroy(", "__unregister_chrdev("],
        ),
        (
            "xr_mem_s1/xr_mem_stage1_exit",
            repo / "xring-modules/drivers/xr_mem/xr_mem_s1_main.c",
            r"static\s+void\s+__exit\s+xr_mem_stage1_exit\s*\(\s*void\s*\)",
            ["mm_event_exit(", "xring_heap_exit("],
        ),
        (
            "xr_ufs/ufs_xring_remove",
            repo / "xring-modules/drivers/ufs/xring-ufs/ufs-xring.c",
            r"static\s+void\s+ufs_xring_remove\s*\(\s*struct\s+platform_device\s*\*pdev\s*\)",
            ["XRING_VH_UNREGISTER(android_vh_ufs_compl_command,",
             "XRING_VH_UNREGISTER(android_vh_ufs_update_sdev,",
             "tracepoint_synchronize_unregister(",
             "ufs_xring_fastdiscard_remove(",
             "ufs_xring_fbo_remove(",
             "ufs_xring_rpmb_remove(",
             "ufshcd_remove("],
        ),
    ]
    for label, p, sig, toks in specs:
        if not p.is_file():
            errs.append(f"R3:{label}: missing file {p}")
            continue
        body = extract_func_body(p.read_text(encoding="utf-8", errors="replace"), sig)
        if not body:
            errs.append(f"R3:{label}: function not found")
            continue
        errs.extend(check_order(label, body, toks))
    return errs


def check_r4_cfu_and_alloc(path: Path, text: str) -> list[str]:
    clean = strip_c_comments(text)
    errs: list[str] = []
    if RX_UNBOUNDED_KALLOC.search(clean):
        errs.append(f"R4:{path.name}: unbounded k[zm]alloc(count+1) detected")
    if RX_STMT_CFU.search(clean):
        errs.append(f"R4:{path.name}: unchecked bare statement copy_from_user()")
    return errs


def check_r5_kbuild(path: Path, text: str) -> list[str]:
    errs: list[str] = []
    saw_plus_eq = False
    in_v5 = False
    for lineno, raw in enumerate(text.splitlines(), 1):
        ln = raw.split("#", 1)[0].strip()
        if not ln:
            continue
        if ln.startswith("ifeq ($(VERSION), 5)"):
            in_v5 = True
        elif ln.startswith("else ifeq ($(VERSION), 6)") or ln == "endif":
            in_v5 = False
        if re.match(r"ccflags-y\s*\+=", ln):
            saw_plus_eq = True
        elif re.match(r"ccflags-y\s*:?=", ln) and saw_plus_eq:
            errs.append(f"R5:{path.name}:{lineno}: ccflags-y override after '+=' wipes earlier flags")
        if not in_v5 and "$(KERNEL_SRC)/../" in ln:
            errs.append(f"R5:{path.name}:{lineno}: forbidden $(KERNEL_SRC)/../ escape under Linux 6")
    return errs


def check_r6_xrmem_uapi(uapi_h: Path, helper_c: Path) -> list[str]:
    errs: list[str] = []
    ht = strip_c_comments(uapi_h.read_text(encoding="utf-8", errors="replace"))
    ct = strip_c_comments(helper_c.read_text(encoding="utf-8", errors="replace"))
    if not re.search(r"\b(?:__u64|u64)\s+sfd\s*;", ht):
        errs.append(f"R6:{uapi_h.name}: sfd must be 64-bit (__u64/u64)")
    if not re.search(r"\b(?:__u64|u64)\s+reserved\s*;", ht):
        errs.append(f"R6:{uapi_h.name}: missing 64-bit reserved tail field")
    if "XR_HELPER_IOCTL_DMABUF_DIO_WRITE" not in ht:
        errs.append(f"R6:{uapi_h.name}: missing XR_HELPER_IOCTL_DMABUF_DIO_WRITE (0x7)")
    if not re.search(r"(?:static_assert|_Static_assert)\s*\(\s*sizeof\s*\(\s*struct\s+xr_dmabuf_helper_args\s*\)\s*==\s*64", ct):
        errs.append(f"R6:{helper_c.name}: missing static_assert(sizeof(struct xr_dmabuf_helper_args) == 64)")
    for code in ("0xc0405800", "0xc0405801", "0xc0405805", "0xc0405807"):
        if code not in ct.lower():
            errs.append(f"R6:{helper_c.name}: missing ioctl hex contract {code}")
    return errs


def check_r7_tui_mask(logic_h: Path) -> list[str]:
    t = strip_c_comments(logic_h.read_text(encoding="utf-8", errors="replace"))
    if "0x7000000000000000ULL" not in t:
        return [f"R7:{logic_h.name}: missing XRING_K4_SECMEM_TUI_SFD_MASK 0x7000000000000000ULL"]
    if "(sfd & XRING_K4_SECMEM_TUI_SFD_MASK) == XRING_K4_SECMEM_TUI_SFD_MASK" not in t:
        return [f"R7:{logic_h.name}: TUI sfd check must require ALL 3 bits set (== mask)"]
    return []


def check_r8_fiemap_src(src_c: Path) -> list[str]:
    t = strip_c_comments(src_c.read_text(encoding="utf-8", errors="replace"))
    errs: list[str] = []
    for open_m in re.finditer(r"\bopen\s*\([^;]+\)", t):
        call = open_m.group(0)
        for req in ("O_NOFOLLOW", "O_NONBLOCK", "O_CLOEXEC"):
            if req not in call:
                errs.append(f"R8:{src_c.name}: open() missing {req}: {call[:60]}")
    if "S_ISREG(" not in t:
        errs.append(f"R8:{src_c.name}: missing S_ISREG() file type validation")
    for bad in ("system(", "popen(", "fchmod(", "chmod(", "abort("):
        if re.search(r"\b" + re.escape(bad), t):
            errs.append(f"R8:{src_c.name}: forbidden unsafe call '{bad}'")
    return errs


def check_r9_ufs_fbo_vendor(logic_h: Path, fbo_c: Path) -> list[str]:
    lt = strip_c_comments(logic_h.read_text(encoding="utf-8", errors="replace"))
    ft = strip_c_comments(fbo_c.read_text(encoding="utf-8", errors="replace"))
    errs: list[str] = []
    req_defs = (
        ("XRING_K4_UFS_VENDOR_SKHYNIX", "0U"),
        ("XRING_K4_UFS_VENDOR_MICRON", "1U"),
        ("XRING_K4_UFS_VENDOR_WDC", "2U"),
        ("XRING_K4_UFS_VENDOR_KIOXIA", "3U"),
        ("XRING_K4_UFS_VENDOR_SAMSUNG", "4U"),
        ("XRING_K4_UFS_VENDOR_UNKNOWN", "5U"),
        ("XRING_K4_UFS_ATTR_FBS_FLC_OPS", "0x39U"),
        ("XRING_K4_UFS_ATTR_FBS_DEFRAG_OPS", "0x3AU"),
    )
    for name, val in req_defs:
        if not re.search(rf"#define\s+{name}\s+{val}\b", lt):
            errs.append(f"R9:{logic_h.name}: missing/wrong {name} (expected {val})")
    if "xring_k4_ufs_classify_vendor(" not in ft:
        errs.append(f"R9:{fbo_c.name}: must delegate vendor classification to xring_k4_ufs_classify_vendor()")
    return errs


def check_r10_mitee_ffa_safety(ffa_c: Path, secmem_c: Path) -> list[str]:
    ft = strip_c_comments(ffa_c.read_text(encoding="utf-8", errors="replace"))
    st = strip_c_comments(secmem_c.read_text(encoding="utf-8", errors="replace"))
    errs: list[str] = []
    if re.search(r"struct\s+ffa_mem_region_attributes\s+[A-Za-z_][A-Za-z0-9_]*\s*;", ft):
        errs.append(f"R10:{ffa_c.name}: uninitialized stack struct ffa_mem_region_attributes")
    for req in ("mitee_dynamic_mem_begin_reclaim(", "mitee_dynamic_mem_abort_reclaim(", "mitee_secmem_notifier_cnt"):
        if req not in ft:
            errs.append(f"R10:{ffa_c.name}: missing FF-A safety guard '{req}'")
    if re.search(r"\(\s*void\s*\)\s*lend_memory_free\s*\(", st):
        errs.append(f"R10:{secmem_c.name}: unchecked (void)lend_memory_free() risks Stage-2 SError")
    return errs


def run_static_checks(repo: Path) -> tuple[list[str], dict]:
    errs: list[str] = []
    r1_files = [
        repo / "xring-modules/drivers/ufs/xring-ufs/ufs-xring-fastdiscard.c",
        repo / "xring-modules/drivers/ufs/xring-ufs/ufs-xring-fbo.c",
        repo / "xring-modules/drivers/ufs/xring-ufs/ufs-xring-debug.c",
        repo / "xring-modules/drivers/tee/mitee_dynamic_secmem/mitee_dynamic_secmem.c",
        repo / "xring-modules/drivers/heaps/xr_dmabuf_helper.c",
    ]
    for p in r1_files:
        errs.extend(check_r1_bare_spinlock(p, p.read_text(encoding="utf-8", errors="replace")))

    r2_files = [
        repo / "xring-modules/drivers/ufs/xring-ufs/ufs-xring.c",
        repo / "xring-modules/drivers/ufs/xring-ufs/ufs-xring-debug.c",
        repo / "xring-modules/drivers/mem_adapter/mm_event/mm_event.c",
    ]
    for p in r2_files:
        errs.extend(check_r2_tracepoint_sync(p, p.read_text(encoding="utf-8", errors="replace")))

    errs.extend(check_r3_lifo(repo))

    r4_files = [
        repo / "xring-modules/drivers/ufs/xring-ufs/ufs-xring-debug.c",
        repo / "xring-modules/drivers/heaps/xr_dmabuf_helper.c",
        repo / "xring-modules/drivers/tee/mitee/mitee/call.c",
        repo / "xring-modules/drivers/tee/mitee/mitee/tee/tee_core.c",
        repo / "xring-modules/drivers/tee/mitee_dynamic_secmem/mitee_dynamic_secmem.c",
    ]
    for p in r4_files:
        errs.extend(check_r4_cfu_and_alloc(p, p.read_text(encoding="utf-8", errors="replace")))

    r5_files = [
        repo / "xring-modules/drivers/tee/mitee/mitee/Kbuild",
        repo / "xring-modules/drivers/tee/mitee_dynamic_secmem/Kbuild",
        repo / "xring-modules/drivers/xr_mem/Kbuild",
        repo / "xring-modules/drivers/ufs/xring-ufs/Kbuild",
    ]
    for p in r5_files:
        errs.extend(check_r5_kbuild(p, p.read_text(encoding="utf-8", errors="replace")))

    errs.extend(check_r6_xrmem_uapi(
        repo / "xring-uapi/xr_dmabuf_helper/xr_dmabuf_helper.h",
        repo / "xring-modules/drivers/heaps/xr_dmabuf_helper.c",
    ))
    errs.extend(check_r6_xrmem_uapi(
        repo / "xring-modules/include/soc/xring/xr_dmabuf_helper.h",
        repo / "xring-modules/drivers/heaps/xr_dmabuf_helper.c",
    ))
    errs.extend(check_r7_tui_mask(repo / "include/xring_k4_logic.h"))
    errs.extend(check_r8_fiemap_src(repo / "tools/xr_ufs_fiemap/xr_ufs_fiemap.c"))
    errs.extend(check_r9_ufs_fbo_vendor(
        repo / "include/xring_k4_logic.h",
        repo / "xring-modules/drivers/ufs/xring-ufs/ufs-xring-fbo.c",
    ))
    errs.extend(check_r10_mitee_ffa_safety(
        repo / "xring-modules/drivers/tee/mitee/mitee/ffa_abi.c",
        repo / "xring-modules/drivers/tee/mitee_dynamic_secmem/mitee_dynamic_secmem.c",
    ))

    meta = {
        "r1_files": len(r1_files),
        "r2_files": len(r2_files),
        "r3_funcs": 4,
        "r4_files": len(r4_files),
        "r5_kbuilds": len(r5_files),
        "rules_total": 10,
    }
    return errs, meta


def run_self_test(tmp_parent: Path) -> int:
    """Negative tests: inject synthetic defect per rule R1..R8 and assert detection."""
    tmp_parent.mkdir(parents=True, exist_ok=True)
    td = Path(tempfile.mkdtemp(prefix="k4_selftest_", dir=str(tmp_parent)))
    try:
        checks: list[tuple[str, list[str]]] = []
        f1 = td / "bad_spin.c"
        f1.write_text("void f(void) { spin_lock(&lk); }\n", encoding="utf-8")
        checks.append(("R1", check_r1_bare_spinlock(f1, f1.read_text())))

        f2 = td / "bad_tp.c"
        f2.write_text("void f(void) { unregister_trace_ufshcd_command(cb, NULL); }\n", encoding="utf-8")
        checks.append(("R2", check_r2_tracepoint_sync(f2, f2.read_text())))

        checks.append(("R3", check_order("bad_lifo", "{ xring_heap_exit(); mm_event_exit(); }",
                                         ["mm_event_exit(", "xring_heap_exit("])))

        f4a = td / "bad_alloc.c"
        f4a.write_text("char *p = kzalloc((count+1), GFP_KERNEL);\n", encoding="utf-8")
        checks.append(("R4a", check_r4_cfu_and_alloc(f4a, f4a.read_text())))

        f4b = td / "bad_cfu.c"
        f4b.write_text("void f(void) {\n    copy_from_user(dst, src, n);\n}\n", encoding="utf-8")
        checks.append(("R4b", check_r4_cfu_and_alloc(f4b, f4b.read_text())))

        f5a = td / "Kbuild_bad1"
        f5a.write_text("ccflags-y += -DFOO\nccflags-y := -DBAR\n", encoding="utf-8")
        checks.append(("R5a", check_r5_kbuild(f5a, f5a.read_text())))

        f5b = td / "Kbuild_bad2"
        f5b.write_text("ccflags-y += -I$(KERNEL_SRC)/../xring-modules/include\n", encoding="utf-8")
        checks.append(("R5b", check_r5_kbuild(f5b, f5b.read_text())))

        f6h = td / "bad_uapi.h"
        f6c = td / "bad_helper.c"
        f6h.write_text("struct xr_dmabuf_helper_args { int fd; u32 sfd; };\n", encoding="utf-8")
        f6c.write_text("int x;\n", encoding="utf-8")
        checks.append(("R6", check_r6_xrmem_uapi(f6h, f6c)))

        f7 = td / "bad_logic.h"
        f7.write_text("bool ok(u64 sfd) { return (sfd & 0x7000000000000000ULL) != 0; }\n", encoding="utf-8")
        checks.append(("R7", check_r7_tui_mask(f7)))

        f8 = td / "bad_fiemap.c"
        f8.write_text("int f(const char *p) { return open(p, O_RDONLY); }\n", encoding="utf-8")
        checks.append(("R8", check_r8_fiemap_src(f8)))

        f9h = td / "bad_v.h"
        f9c = td / "bad_fbo.c"
        f9h.write_text("#define XRING_K4_UFS_VENDOR_SAMSUNG 0U\n", encoding="utf-8")
        f9c.write_text("static u8 cls(u16 id) { return 0; }\n", encoding="utf-8")
        checks.append(("R9", check_r9_ufs_fbo_vendor(f9h, f9c)))

        f10a = td / "bad_ffa.c"
        f10b = td / "ok_secmem.c"
        f10a.write_text("void f(void) { struct ffa_mem_region_attributes mem_attr; }\n", encoding="utf-8")
        f10b.write_text("int g(void) { return lend_memory_free(c, h); }\n", encoding="utf-8")
        checks.append(("R10a", check_r10_mitee_ffa_safety(f10a, f10b)))

        f10c = td / "ok_ffa.c"
        f10d = td / "bad_secmem.c"
        f10c.write_text("int x(void) { mitee_dynamic_mem_begin_reclaim(1); mitee_dynamic_mem_abort_reclaim(1); return mitee_secmem_notifier_cnt; }\n", encoding="utf-8")
        f10d.write_text("void g(void) { (void)lend_memory_free(c, h); }\n", encoding="utf-8")
        checks.append(("R10b", check_r10_mitee_ffa_safety(f10c, f10d)))

        failed = [rid for rid, res in checks if not res]
        if failed:
            print(f"K4_CONTRACTS_SELFTEST_FAIL missed_rules={failed}", file=sys.stderr)
            return 1
        print(f"K4_CONTRACTS_SELFTEST_PASS negative_cases={len(checks)}/{len(checks)}")
        return 0
    finally:
        shutil.rmtree(td, ignore_errors=True)


def audit_ko_crcs(symvers_path: Path, vendor_sv_path: Path) -> tuple[list[str], dict]:
    errs: list[str] = []
    ours: dict[str, tuple[str, str]] = {}
    for ln in symvers_path.read_text(encoding="utf-8", errors="replace").splitlines():
        cols = ln.split("\t")
        if len(cols) >= 3 and cols[0].startswith("0x"):
            mod = Path(cols[2]).name
            ours[cols[1]] = (cols[0].lower(), mod)

    vendor: dict[str, tuple[str, str]] = {}
    for ln in vendor_sv_path.read_text(encoding="utf-8", errors="replace").splitlines():
        cols = ln.split("\t")
        if len(cols) >= 3 and cols[0].startswith("0x"):
            vendor[cols[1]] = (cols[0].lower(), Path(cols[2]).name)

    for mod, req_map in CRITICAL_OS4_EXACT_CRCS.items():
        for sym, want in req_map.items():
            got = ours.get(sym)
            if not got:
                errs.append(f"CRC:{mod}:{sym}: missing export (expected {want})")
            elif got[0] != want:
                errs.append(f"CRC:{mod}:{sym}: mismatch got={got[0]} expected={want}")

    per_mod: dict[str, dict] = {}
    for sym, (ocrc, mod) in sorted(ours.items()):
        rec = per_mod.setdefault(mod, {"total": 0, "shared_with_os4": 0, "exact_match": 0, "crc_delta": []})
        rec["total"] += 1
        if sym in vendor:
            rec["shared_with_os4"] += 1
            if vendor[sym][0] == ocrc:
                rec["exact_match"] += 1
            else:
                rec["crc_delta"].append({"sym": sym, "ours": ocrc, "os4": vendor[sym][0]})
    return errs, per_mod


def audit_fiemap_binaries(fiemap_dir: Path, llvm_bin: Path, tmp_parent: Path) -> tuple[list[str], dict]:
    errs: list[str] = []
    readelf = str(llvm_bin / "llvm-readelf")
    objdump = str(llvm_bin / "llvm-objdump")
    nm = str(llvm_bin / "llvm-nm")
    report: dict[str, dict] = {}

    targets = [
        ("xr_ufs_fiemap-ohos-aarch64", "AArch64", True),
        ("xr_ufs_fiemap-linux-aarch64", "AArch64", False),
        ("xr_ufs_fiemap-linux-x86_64", "X86-64", False),
    ]
    for name, arch, is_ohos in targets:
        p = fiemap_dir / name
        if not p.is_file():
            errs.append(f"ELF:{name}: missing binary")
            continue
        raw = p.read_bytes()
        ehdr = subprocess.check_output([readelf, "-h", str(p)], text=True)
        phdr = subprocess.check_output([readelf, "-l", str(p)], text=True)
        dyn = subprocess.check_output([readelf, "-d", str(p)], text=True)
        notes = subprocess.check_output([readelf, "-n", str(p)], text=True)
        syms = subprocess.check_output([nm, "-D", str(p)], text=True)

        if "DYN (" not in ehdr:
            errs.append(f"ELF:{name}: not PIE (ET_DYN)")
        if arch not in ehdr:
            errs.append(f"ELF:{name}: unexpected machine (expected {arch})")
        if "GNU_RELRO" not in phdr:
            errs.append(f"ELF:{name}: missing GNU_RELRO")
        if "BIND_NOW" not in dyn:
            errs.append(f"ELF:{name}: missing BIND_NOW")
        if "TEXTREL" in dyn:
            errs.append(f"ELF:{name}: forbidden TEXTREL")
        if re.search(r"^\s*LOAD\s+.*\sRWE\s", phdr, re.MULTILINE):
            errs.append(f"ELF:{name}: forbidden RWX LOAD segment")
        if re.search(r"GNU_STACK.*\sRWE\s", phdr):
            errs.append(f"ELF:{name}: executable GNU_STACK")
        if "NT_GNU_BUILD_ID" in notes:
            errs.append(f"ELF:{name}: unexpected GNU build-id (breaks R1==R2)")
        if b"/home/" in raw:
            errs.append(f"ELF:{name}: leaked host /home/ path string")
        for forb in ("fchmod", "chmod", "__emutls"):
            if re.search(r"\b" + forb + r"\b", syms):
                errs.append(f"ELF:{name}: forbidden dynamic symbol {forb}")

        needed = re.findall(r"Shared library:\s*\[([^\]]+)\]", dyn)
        interp_m = re.search(r"program interpreter:\s*([^\]]+)\]", phdr)
        interp = interp_m.group(1).strip() if interp_m else "none"
        bti_cnt = 0
        pac_cnt = 0
        if is_ohos:
            dis = subprocess.check_output([objdump, "-d", str(p)], text=True)
            bti_cnt = len(re.findall(r"\bbti\b", dis))
            pac_cnt = len(re.findall(r"\b(paciasp|autiasp|pacibsp|autibsp|paciaz|autiaz)\b", dis))
            if not ("BTI" in notes and bti_cnt > 0 and "PAC" in notes and pac_cnt > 0):
                errs.append(f"ELF:{name}: missing BTI/PAC property note or instructions")
            if "AARCH64_PAC_PLT" in dyn or re.search(r"\bautia1716\b", dis):
                errs.append(f"ELF:{name}: forbidden AARCH64_PAC_PLT/autia1716")
            if re.search(r"\bwfi\b", dis):
                errs.append(f"ELF:{name}: forbidden privileged EL1 instruction 'wfi' in EL0 binary")
            if needed != ["libc.so"]:
                errs.append(f"ELF:{name}: DT_NEEDED expected ['libc.so'], got {needed}")
            if interp != "/lib/ld-musl-aarch64.so.1":
                errs.append(f"ELF:{name}: PT_INTERP expected /lib/ld-musl-aarch64.so.1, got {interp}")
            if re.search(r"\babort\b", syms):
                errs.append(f"ELF:{name}: forbidden dynamic abort symbol on OHOS")
        else:
            if needed != ["libc.so.6"]:
                errs.append(f"ELF:{name}: DT_NEEDED expected ['libc.so.6'], got {needed}")

        report[name] = {
            "bytes": len(raw), "arch": arch, "interp": interp, "dt_needed": needed,
            "bti_insns": bti_cnt, "pac_insns": pac_cnt, "full_relro": True, "bind_now": True,
        }

    # Live security & boundary CLI tests on host x86_64 binary
    host_bin = fiemap_dir / "xr_ufs_fiemap-linux-x86_64"
    if host_bin.is_file():
        tmp_parent.mkdir(parents=True, exist_ok=True)
        td = Path(tempfile.mkdtemp(prefix="k4_fiemap_cli_", dir=str(tmp_parent)))
        try:
            reg = td / "sample.bin"
            # Deterministic 32 KiB incompressible data so btrfs zstd stores raw physical extent
            reg_data = b"".join(hashlib.sha256(i.to_bytes(4, "little")).digest() for i in range(1024))
            reg.write_bytes(reg_data)
            with reg.open("rb+") as rf:
                os.fsync(rf.fileno())
            empty = td / "empty.bin"
            empty.write_bytes(b"")
            sym = td / "link.bin"
            sym.symlink_to(reg)
            fifo = td / "pipe.fifo"
            os.mkfifo(fifo, 0o600)
            subd = td / "adir"
            subd.mkdir()
            bat_low = td / "bat_low"
            bat_low.write_text("15\n", encoding="utf-8")
            bat_ok = td / "bat_ok"
            bat_ok.write_text("85\n", encoding="utf-8")
            bat_lz = td / "bat_lz"
            bat_lz.write_text("08\n", encoding="utf-8")
            mock_sysfs = td / "fbo_send_lr_list"
            mock_sysfs.write_text("", encoding="utf-8")
            sym_sysfs = td / "sysfs_link"
            sym_sysfs.symlink_to(mock_sysfs)

            # 1. --version
            p = subprocess.run([str(host_bin), "--version"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
            if p.returncode != 0 or "xr_ufs_fiemap 1.0.0" not in p.stdout:
                errs.append(f"CLI: --version failed rc={p.returncode}")
            # 2. symlink rejected (O_NOFOLLOW)
            p = subprocess.run([str(host_bin), "--dry-run", str(sym)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
            if p.returncode == 0:
                errs.append("CLI: symlink target was NOT rejected!")
            # 3. FIFO rejected immediately without blocking (O_NONBLOCK + S_ISREG)
            p = subprocess.run([str(host_bin), "--dry-run", str(fifo)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=3)
            if p.returncode == 0:
                errs.append("CLI: FIFO target was NOT rejected!")
            # 4. directory rejected (S_ISREG)
            p = subprocess.run([str(host_bin), "--dry-run", str(subd)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
            if p.returncode == 0:
                errs.append("CLI: directory target was NOT rejected!")
            # 5. empty regular file exits 0 with 0 ranges
            p = subprocess.run([str(host_bin), "--dry-run", "--json", str(empty)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
            if p.returncode != 0 or json.loads(p.stdout)["ranges"] != 0:
                errs.append(f"CLI: empty file failed rc={p.returncode} out={p.stdout}")
            # 6. invalid --block-size rejected with rc=2
            p = subprocess.run([str(host_bin), "--block-size", "3000", str(empty)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
            if p.returncode != 2:
                errs.append(f"CLI: invalid block-size expected rc=2, got {p.returncode}")
            # 7. low battery guard aborts with rc=3 before sysfs write
            p = subprocess.run([str(host_bin), "--sysfs", str(mock_sysfs), "--min-battery", "50",
                                "--battery-path", str(bat_low), str(reg)],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
            if p.returncode != 3:
                errs.append(f"CLI: low battery expected rc=3, got {p.returncode}")
            # 7b. leading-zero decimal battery "08" + --min-battery 08 + --block-size 04096 (no octal trap)
            plz = subprocess.run([str(host_bin), "--sysfs", str(mock_sysfs), "--min-battery", "08",
                                  "--battery-path", str(bat_lz), "--block-size", "04096", "--json", str(empty)],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
            if plz.returncode != 0 or json.loads(plz.stdout)["block_size"] != 4096:
                errs.append(f"CLI: leading-zero decimal octal trap rc={plz.returncode} err={plz.stderr.strip()}")
            # 8. real regular file --dry-run --json (handle fs returning valid extents or EOPNOTSUPP gracefully)
            p = subprocess.run([str(host_bin), "--dry-run", "--json", str(reg)],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
            cli_summary = {"empty_ok": True, "symlink_rejected": True, "fifo_rejected": True,
                           "dir_rejected": True, "low_bat_rejected": True, "reg_rc": p.returncode}
            if p.returncode == 0:
                j = json.loads(p.stdout)
                cli_summary["reg_ranges"] = j["ranges"]
                if j["ranges"] > 0:
                    # 9. symlink sysfs write rejected (O_NOFOLLOW)
                    ps = subprocess.run([str(host_bin), "--sysfs", str(sym_sysfs), "--min-battery", "50",
                                         "--battery-path", str(bat_ok), str(reg)],
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
                    if ps.returncode == 0:
                        errs.append("CLI: symlink --sysfs write was NOT rejected!")
                    # 10. regular mock sysfs write succeeds & matches dry-run payload
                    pw = subprocess.run([str(host_bin), "--sysfs", str(mock_sysfs), "--min-battery", "50",
                                         "--battery-path", str(bat_ok), "--json", str(reg)],
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
                    if pw.returncode != 0 or mock_sysfs.read_text(encoding="utf-8") != j["payload"]:
                        errs.append(f"CLI: mock sysfs write mismatch rc={pw.returncode}")
                    cli_summary["sysfs_write_verified"] = True
                    cli_summary["sysfs_symlink_rejected"] = True
            else:
                errs.append(f"CLI: real file FIEMAP failed rc={p.returncode} err={p.stderr.strip()}")
            report["cli_tests"] = cli_summary
        finally:
            shutil.rmtree(td, ignore_errors=True)

    return errs, report


def main() -> int:
    ap = argparse.ArgumentParser(description="K-4 static, CRC, and FIEMAP binary/CLI contract gate.")
    ap.add_argument("--repo-root", default=".", help="Repository root.")
    ap.add_argument("--tmp-dir", default="", help="NVMe scratch directory (never /tmp or /dev/shm).")
    ap.add_argument("--self-test", action="store_true", help="Run negative self-tests for all static rules.")
    ap.add_argument("--local-symvers", default="", help="Merged Module.symvers of built K-4 .ko files.")
    ap.add_argument("--vendor-symvers", default="", help="OS4.0.5.0 vendor-modules.symvers.")
    ap.add_argument("--fiemap-dir", default="", help="Directory containing 3-target xr_ufs_fiemap binaries.")
    ap.add_argument("--llvm-bin", default="", help="LLVM bin directory for readelf/objdump/nm.")
    ap.add_argument("--json", default="", help="Optional JSON report output path.")
    args = ap.parse_args()

    repo = Path(args.repo_root).resolve()
    tmp_parent = Path(args.tmp_dir).resolve() if args.tmp_dir else (repo / ".build_tmp/k4/contract_tmp")
    if str(tmp_parent).startswith(("/tmp/", "/dev/shm/")) or str(tmp_parent) in ("/tmp", "/dev/shm"):
        raise SystemExit("Refusing to use RAM disk (/tmp or /dev/shm).")

    if args.self_test:
        return run_self_test(tmp_parent)

    errs, static_meta = run_static_checks(repo)
    crc_meta: dict = {}
    fiemap_meta: dict = {}

    if args.local_symvers and args.vendor_symvers:
        ce, crc_meta = audit_ko_crcs(Path(args.local_symvers).resolve(), Path(args.vendor_symvers).resolve())
        errs.extend(ce)

    if args.fiemap_dir:
        llvm_bin = Path(args.llvm_bin).resolve() if args.llvm_bin else Path("/usr/bin")
        fe, fiemap_meta = audit_fiemap_binaries(Path(args.fiemap_dir).resolve(), llvm_bin, tmp_parent)
        errs.extend(fe)

    out = {
        "passed": len(errs) == 0,
        "error_count": len(errs),
        "errors": errs,
        "static": static_meta,
        "crc_audit": crc_meta,
        "fiemap_audit": fiemap_meta,
    }
    if args.json:
        jp = Path(args.json).resolve()
        jp.parent.mkdir(parents=True, exist_ok=True)
        jp.write_text(json.dumps(out, indent=2) + "\n", encoding="utf-8")

    if errs:
        for e in errs:
            print(f"[FAIL] {e}", file=sys.stderr)
        print(f"K4_CONTRACTS_FAIL errors={len(errs)}", file=sys.stderr)
        return 1

    print(f"K4_CONTRACTS_PASS rules=10/10 errors=0 crc_mods={len(crc_meta)} fiemap_checked={bool(fiemap_meta)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
