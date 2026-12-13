#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Repeatable Linux 6.18 -> 7.x (AOSP android18-7.3 LTS) readiness scanner
for xiaomi-xring-o1-kernel-modules.

Scans repository code roots (xring-modules, xiaomi-modules, sibling-recovered,
graphics, kernel-patches/6.18.32), counts deprecated/transition kernel APIs,
supports before->after diff metrics (--compare), and includes a deterministic
negative/positive --self-test suite.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import sys
import tempfile
from collections import Counter
from pathlib import Path

sys.dont_write_bytecode = True

DEFAULT_ROOTS = (
    "xring-modules",
    "xiaomi-modules",
    "sibling-recovered",
    "graphics",
    "kernel-patches/6.18.32",
)

SCAN_SUFFIXES = {".c", ".h", ".S", ".patch"}
SKIP_DIRS = {".git", ".build_tmp", "__pycache__"}

# Ordered category specs: (key, priority, description, compiled regex)
CATEGORY_SPECS: list[tuple[str, str, str, re.Pattern[str]]] = [
    (
        "timer_removed_del_or_from_timer",
        "P0",
        "Removed Linux 6.15-6.18 timer calls: del_timer()/del_timer_sync()/from_timer() (excludes comments and valid timer_setup)",
        re.compile(r"\b(?:del_timer|del_timer_sync|from_timer)\s*\("),
    ),
    (
        "timer_modern_delete_sync",
        "Info",
        "Modern Linux 6.18+/7.x timer APIs: timer_delete/timer_delete_sync/timer_shutdown_sync/timer_container_of",
        re.compile(r"\b(?:timer_delete|timer_delete_sync|timer_shutdown_sync|timer_container_of)\s*\("),
    ),
    (
        "hrtimer_legacy_init",
        "P0",
        "Removed hrtimer_init()/hrtimer_init_on_stack()/hrtimer_init_sleeper() replaced by hrtimer_setup*() in Linux 6.15+",
        re.compile(r"\bhrtimer_init(?:_on_stack|_sleeper)?\s*\("),
    ),
    (
        "platform_driver_remove_new_or_int",
        "P0",
        "Legacy .remove_new or int (*remove)(struct platform_device *) (incl. __exit, multiline, and non-*remove callbacks)",
        re.compile(r"(?:\.remove_new\s*=|\bint\s+(?:__[A-Za-z0-9_]+\s+)*[A-Za-z0-9_]*remove\s*\(\s*struct\s+platform_device\s*\*)"),
    ),
    (
        "class_create_2arg_legacy",
        "P1",
        "Removed 2-argument class_create(owner, name) calls",
        re.compile(r"\bclass_create\s*\(\s*THIS_MODULE\s*,"),
    ),
    (
        "i2c_driver_probe_new_legacy",
        "P1",
        "Removed i2c_driver::.probe_new initializers",
        re.compile(r"\.probe_new\s*="),
    ),
    (
        "module_import_ns_unquoted",
        "P0",
        "Unquoted MODULE_IMPORT_NS(NS) requiring string literal in 6.13+",
        re.compile(r"\bMODULE_IMPORT_NS\s*\(\s*[A-Za-z_][A-Za-z0-9_]*\s*\)"),
    ),
    (
        "module_import_ns_quoted",
        "Info",
        "Modern string-quoted MODULE_IMPORT_NS(\"NS\")",
        re.compile(r'\bMODULE_IMPORT_NS\s*\(\s*"[^"]+"\s*\)'),
    ),
    (
        "ida_simple_or_strlcpy_legacy",
        "P0",
        "Removed legacy helpers: ida_simple_get/remove, ida_get_new*/remove, strlcpy, kmap_atomic*/kunmap_atomic",
        re.compile(
            r"\b(?:ida_simple_get|ida_simple_remove|ida_get_new|ida_get_new_above|ida_remove|"
            r"strlcpy|kmap_atomic|kmap_atomic_prot|kmap_atomic_pfn|kunmap_atomic|__kunmap_atomic)\s*\("
        ),
    ),
    (
        "vm_flags_direct_mutation",
        "P1",
        "Direct vma->vm_flags bitwise assignment (use vm_flags_set/clear)",
        re.compile(r"->vm_flags\s*(?:\|=|&=|(?<![=!<>])=(?!=))"),
    ),
    (
        "workqueue_system_wq_deprecation",
        "P1",
        "Deprecated system_wq / system_unbound_wq (6.18+ system_percpu_wq / system_dfl_wq)",
        re.compile(r"\b(?:system_wq|system_unbound_wq)\b"),
    ),
    (
        "workqueue_modern_percpu_or_dfl",
        "Info",
        "Modern Linux 6.18+/7.x system_percpu_wq / system_dfl_wq workqueues",
        re.compile(r"\b(?:system_percpu_wq|system_dfl_wq)\b"),
    ),
    (
        "sysctl_ctl_table_nonconst",
        "P1",
        "Non-const struct ctl_table arrays and non-const proc_handler(struct ctl_table *, int, ...) signatures (6.10+/6.11+ enforces const)",
        re.compile(r"\b(?:const\s+)?struct\s+ctl_table\b"),
    ),
    (
        "sysctl_legacy_empty_sentinel",
        "P1",
        "Legacy empty { } sentinel entries in struct ctl_table arrays (rejected by Linux 6.10+/6.18+ register_sysctl ARRAY_SIZE check)",
        re.compile(r"\bstruct\s+ctl_table\b"),
    ),
    (
        "legacy_version_if_guards",
        "P2",
        "All LINUX_VERSION_CODE preprocessor guards",
        re.compile(r"^\s*#\s*(?:if|elif)\b[^\n]*\bLINUX_VERSION_CODE\b"),
    ),
    (
        "android_vendor_hooks",
        "P0",
        "Legacy alias of raw_android_vendor_hooks: unabstracted register_trace_(prio_)android_(r)vh_* calls",
        re.compile(r"\bregister_trace_(?:prio_)?(android_r?vh_[A-Za-z0-9_]+)\b"),
    ),
    (
        "raw_android_vendor_hooks",
        "P0",
        "Unabstracted register_trace_(prio_)android_(r)vh_* calls (excludes comments and string literals)",
        re.compile(r"\bregister_trace_(?:prio_)?(android_r?vh_[A-Za-z0-9_]+)\b"),
    ),
    (
        "abstracted_android_vendor_hooks",
        "Info",
        "Vendor hook registrations protected via include/xring_k7_vh_compat.h XRING_VH_REGISTER* macros",
        re.compile(r"\bXRING_VH_REGISTER(?:_PRIO)?(?:_DBG)?\s*\(\s*(android_r?vh_[A-Za-z0-9_]+)\b"),
    ),
    (
        "raw_android_vendor_hook_unregisters",
        "P0",
        "Unabstracted unregister_trace_android_(r)vh_* calls (excludes comments and string literals)",
        re.compile(r"\bunregister_trace_(android_r?vh_[A-Za-z0-9_]+)\b"),
    ),
    (
        "abstracted_android_vendor_hook_unregisters",
        "Info",
        "Vendor hook teardowns protected via include/xring_k7_vh_compat.h XRING_VH_UNREGISTER* macros",
        re.compile(r"\bXRING_VH_UNREGISTER(?:_DBG)?\s*\(\s*(android_r?vh_[A-Za-z0-9_]+)\b"),
    ),
    (
        "raw_trace_hooks_includes",
        "P1",
        "Unguarded #include <trace/hooks/*.h> directives outside positive XRING_K7_USE_VENDOR_HOOKS / CONFIG_ANDROID_VENDOR_HOOKS guards",
        re.compile(r'^\s*#\s*include\s*[<"]trace/hooks/[A-Za-z0-9_./-]+[>"]'),
    ),
    (
        "guarded_trace_hooks_includes",
        "Info",
        "#include <trace/hooks/*.h> directives guarded by positive XRING_K7_USE_VENDOR_HOOKS / CONFIG_ANDROID_VENDOR_HOOKS guards",
        re.compile(r'^\s*#\s*include\s*[<"]trace/hooks/[A-Za-z0-9_./-]+[>"]'),
    ),
    (
        "raw_dynamic_android_vendor_hooks",
        "P1",
        "Unguarded dynamic find_tracepoint(\"android_(r)vh_*\") or tracepoint table .name = \"android_(r)vh_*\" references",
        re.compile(r'(?:find_tracepoint\s*\(\s*"(android_r?vh_[A-Za-z0-9_]+)"\s*\)|\.name\s*=\s*"(android_r?vh_[A-Za-z0-9_]+)")'),
    ),
    (
        "guarded_dynamic_android_vendor_hooks",
        "Info",
        "Dynamic android_(r)vh_* tracepoint lookups/tables guarded by positive XRING_K7_USE_VENDOR_HOOKS guards",
        re.compile(r'(?:find_tracepoint\s*\(\s*"(android_r?vh_[A-Za-z0-9_]+)"\s*\)|\.name\s*=\s*"(android_r?vh_[A-Za-z0-9_]+)")'),
    ),
    (
        "raw_android_vendor_hook_emitters",
        "P1",
        "Unguarded trace_android_(r)vh_* emitter calls outside positive XRING_K7_USE_VENDOR_HOOKS / CONFIG_ANDROID_VENDOR_HOOKS guards",
        re.compile(r"\btrace_(android_r?vh_[A-Za-z0-9_]+)\s*\("),
    ),
    (
        "guarded_android_vendor_hook_emitters",
        "Info",
        "trace_android_(r)vh_* emitter calls guarded by positive XRING_K7_USE_VENDOR_HOOKS / CONFIG_ANDROID_VENDOR_HOOKS guards",
        re.compile(r"\btrace_(android_r?vh_[A-Za-z0-9_]+)\s*\("),
    ),
]

RX_VERSION_TUPLE = re.compile(r"KERNEL_VERSION\s*\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)")
RX_LOCAL_VER_HEX = re.compile(
    r"^\s*#\s*define\s+(KERNEL_VERSION_[A-Za-z0-9_]+)\s+\(?\s*(0[xX][0-9a-fA-F]+)\s*\)?(?:\s|$)"
)
RX_LOCAL_VER_KV = re.compile(
    r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s+\(?\s*KERNEL_VERSION\s*\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)\s*\)?"
)
RX_LVC_HEX_CMP = re.compile(
    r"(?:\bLINUX_VERSION_CODE\s*(?:<=|>=|<|>|==|!=)\s*\(?\s*(0[xX][0-9a-fA-F]+)\b"
    r"|\b(0[xX][0-9a-fA-F]+)\s*\)?\s*(?:<=|>=|<|>|==|!=)\s*LINUX_VERSION_CODE\b)"
)
RX_CLASS_CREATE_START = re.compile(r"\bclass_create\s*\(")
RX_CTL_TABLE_ARRAY = re.compile(
    r"\b(?:(?P<pre>const)\s+)?struct\s+ctl_table\s+(?:(?P<post>const)\s+)?(?:__[A-Za-z0-9_]+\s+)*[A-Za-z_][A-Za-z0-9_]*\s*\["
)
RX_CTL_TABLE_ARRAY_DEF = re.compile(
    r"\b(?:const\s+)?struct\s+ctl_table\s+(?:const\s+)?(?:__[A-Za-z0-9_]+\s+)*[A-Za-z_][A-Za-z0-9_]*\s*\[[^\]]*\]\s*=\s*\{"
)
RX_CTL_PROC_HANDLER = re.compile(
    r"\bint\s+(?:__[A-Za-z0-9_]+\s+)*[A-Za-z_][A-Za-z0-9_]*\s*\(\s*"
    r"(?:(?P<pre>const)\s+)?struct\s+ctl_table\s+(?:(?P<post>const)\s+)?\*\s*(?:[A-Za-z_][A-Za-z0-9_]*)?\s*,\s*int(?:\s+[A-Za-z_][A-Za-z0-9_]*)?\s*,",
    re.S,
)
RX_PLAT_DRIVER_BLOCK = re.compile(r"\bstruct\s+platform_driver\b[^{;]*\{(.*?)\}\s*;", re.S)
RX_PLAT_REMOVE_FIELD = re.compile(
    r"\.remove\s*=\s*(?:__exit_p\s*\(\s*|__devexit_p\s*\(\s*)?([A-Za-z_][A-Za-z0-9_]*)"
)
RX_INT_PLAT_FN = re.compile(
    r"\bint\s+(?:__[A-Za-z0-9_]+\s+)*([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*struct\s+platform_device\s*\*",
    re.S,
)
RX_VH_RAW_REG = re.compile(r"\bregister_trace_(?:prio_)?(android_r?vh_[A-Za-z0-9_]+)\b")
RX_VH_RAW_UNREG = re.compile(r"\bunregister_trace_(android_r?vh_[A-Za-z0-9_]+)\b")
RX_VH_ABS_REG = re.compile(
    r"\bXRING_VH_REGISTER(?:_PRIO)?(?:_DBG)?\s*\(\s*(android_r?vh_[A-Za-z0-9_]+)\b",
    re.S,
)
RX_VH_ABS_UNREG = re.compile(
    r"\bXRING_VH_UNREGISTER(?:_DBG)?\s*\(\s*(android_r?vh_[A-Za-z0-9_]+)\b",
    re.S,
)
RX_VH_INCLUDE = re.compile(r'^\s*#\s*include\s*[<"](trace/hooks/[A-Za-z0-9_./-]+)[>"]')
RX_VH_DYNAMIC = re.compile(
    r'(?:find_tracepoint\s*\(\s*"(android_r?vh_[A-Za-z0-9_]+)"\s*\)'
    r'|\.name\s*=\s*"(android_r?vh_[A-Za-z0-9_]+)"'
    r'|\bstrn?cmp\s*\((?:[^;{}()]|\([^()]*\))*?"(android_r?vh_[A-Za-z0-9_]+)")',
    re.S,
)
RX_VH_DIRECT_TP = re.compile(r"\b__tracepoint_(android_r?vh_[A-Za-z0-9_]+)\b")
RX_VH_EMITTER = re.compile(r"\btrace_(android_r?vh_[A-Za-z0-9_]+)\s*\(")
RX_PP_IFDEF = re.compile(r"^\s*#\s*ifdef\s+([A-Za-z_][A-Za-z0-9_]*)\b")
RX_PP_IFNDEF = re.compile(r"^\s*#\s*ifndef\s+([A-Za-z_][A-Za-z0-9_]*)\b")
RX_PP_IF = re.compile(r"^\s*#\s*if\b(.*)$")
RX_PP_ELIF = re.compile(r"^\s*#\s*elif\b(.*)$")
RX_PP_ELSE = re.compile(r"^\s*#\s*else\b")
RX_PP_ENDIF = re.compile(r"^\s*#\s*endif\b")
VH_GUARD_POSITIVE_ATOMS = re.compile(
    r"^\s*\(*\s*(?:"
    r"XRING_K7_USE_(?:DEBUG_)?VENDOR_HOOKS(?:\s*==\s*1|\s*!=\s*0|\s*>\s*0)?"
    r"|(?:1\s*==|0\s*!=|0\s*<)\s*XRING_K7_USE_(?:DEBUG_)?VENDOR_HOOKS"
    r"|defined\s*\(\s*CONFIG_ANDROID_VENDOR_HOOKS\s*\)"
    r"|defined\s+CONFIG_ANDROID_VENDOR_HOOKS"
    r"|IS_ENABLED\s*\(\s*CONFIG_ANDROID_VENDOR_HOOKS\s*\)(?:\s*==\s*1|\s*!=\s*0)?"
    r")\s*\)*\s*$"
)
VH_GUARD_NEGATIVE_ATOMS = re.compile(
    r"^\s*\(*\s*(?:"
    r"!\s*\(*\s*XRING_K7_USE_(?:DEBUG_)?VENDOR_HOOKS\s*\)*"
    r"|XRING_K7_USE_(?:DEBUG_)?VENDOR_HOOKS\s*==\s*0"
    r"|0\s*==\s*XRING_K7_USE_(?:DEBUG_)?VENDOR_HOOKS"
    r"|!\s*defined\s*\(\s*CONFIG_ANDROID_VENDOR_HOOKS\s*\)"
    r"|!\s*defined\s+CONFIG_ANDROID_VENDOR_HOOKS"
    r"|!\s*IS_ENABLED\s*\(\s*CONFIG_ANDROID_VENDOR_HOOKS\s*\)"
    r"|IS_ENABLED\s*\(\s*CONFIG_ANDROID_VENDOR_HOOKS\s*\)\s*==\s*0"
    r")\s*\)*\s*$"
)
RX_VH_MAIN_NEG_ANY = re.compile(
    r"(?:!\s*\(*\s*XRING_K7_USE_VENDOR_HOOKS\b"
    r"|\bXRING_K7_USE_VENDOR_HOOKS\s*==\s*0\b"
    r"|\b0\s*==\s*XRING_K7_USE_VENDOR_HOOKS\b"
    r"|!\s*defined\s*\(\s*CONFIG_ANDROID_VENDOR_HOOKS\s*\)"
    r"|!\s*defined\s+CONFIG_ANDROID_VENDOR_HOOKS\b"
    r"|!\s*IS_ENABLED\s*\(\s*CONFIG_ANDROID_VENDOR_HOOKS\s*\))"
)
VH_CUSTOM_KEYS = frozenset({
    "android_vendor_hooks",
    "raw_android_vendor_hooks",
    "abstracted_android_vendor_hooks",
    "raw_android_vendor_hook_unregisters",
    "abstracted_android_vendor_hook_unregisters",
    "raw_trace_hooks_includes",
    "guarded_trace_hooks_includes",
    "raw_dynamic_android_vendor_hooks",
    "guarded_dynamic_android_vendor_hooks",
    "raw_android_vendor_hook_emitters",
    "guarded_android_vendor_hook_emitters",
})


def strip_c_string_literals(line: str) -> str:
    """Replace C string literal contents with empty quotes while preserving char literals."""
    if '"' not in line:
        return line
    out: list[str] = []
    i = 0
    n = len(line)
    in_str = False
    in_chr = False
    while i < n:
        ch = line[i]
        nxt = line[i + 1] if i + 1 < n else ""
        if in_str:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_str = False
                out.append('"')
            i += 1
        elif in_chr:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if ch == "'":
                in_chr = False
            i += 1
        else:
            if ch == '"':
                in_str = True
                out.append('"')
                i += 1
            elif ch == "'":
                in_chr = True
                out.append(ch)
                i += 1
            else:
                out.append(ch)
                i += 1
    return "".join(out)


def _strip_outer_parens(expr: str) -> str:
    s = expr.strip()
    while s.startswith("(") and s.endswith(")"):
        depth = 0
        wraps = True
        for idx, ch in enumerate(s):
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0 and idx < len(s) - 1:
                    wraps = False
                    break
        if wraps and depth == 0:
            s = s[1:-1].strip()
        else:
            break
    return s


def _split_top_level_op(expr: str, want_op: str, forbid_op: str) -> list[str] | None:
    """Split expr by top-level want_op; return None if top-level forbid_op exists."""
    s = _strip_outer_parens(expr)
    parts: list[str] = []
    depth = 0
    start = 0
    i = 0
    n = len(s)
    while i < n:
        ch = s[i]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth = max(0, depth - 1)
        elif depth == 0 and i + 1 < n:
            two = s[i : i + 2]
            if two == forbid_op:
                return None
            if two == want_op:
                parts.append(s[start:i].strip())
                i += 2
                start = i
                continue
        i += 1
    parts.append(s[start:].strip())
    return parts


def is_positive_vh_guard_expr(expr: str) -> bool:
    """Return True iff expr implies XRING_K7_USE_VENDOR_HOOKS or CONFIG_ANDROID_VENDOR_HOOKS."""
    if RX_VH_MAIN_NEG_ANY.search(expr):
        return False
    parts = _split_top_level_op(expr, "&&", "||")
    if not parts:
        return False
    return any(bool(VH_GUARD_POSITIVE_ATOMS.match(_strip_outer_parens(p))) for p in parts)


def is_not_vh_covering_expr(expr: str) -> bool:
    """Return True iff !VH alone guarantees expr evaluates to true (so its #else implies VH==1).

    By De Morgan's Law, !(expr) => VH iff !VH => expr. This holds for a single
    negative VH atom or a top-level `||` disjunction containing one, and NEVER
    holds for a top-level `&&` conjunction like `!VH && FOO` or `VH && !DBG`.
    """
    parts = _split_top_level_op(expr, "||", "&&")
    if not parts:
        return False
    return any(bool(VH_GUARD_NEGATIVE_ATOMS.match(_strip_outer_parens(p))) for p in parts)


def find_vendor_hook_diagnostics(
    stripped_lines: list[tuple[int, str]],
) -> dict[str, list[tuple[int, str, str]]]:
    """Scan comment-stripped logical lines for raw vs abstracted Android vendor hooks,
    guarded vs unguarded <trace/hooks/*> includes, dynamic tracepoint lookups,
    direct __tracepoint_android_* symbol references, and trace_android_* emitters.
    """
    res: dict[str, list[tuple[int, str, str]]] = {
        "raw_android_vendor_hooks": [],
        "abstracted_android_vendor_hooks": [],
        "raw_android_vendor_hook_unregisters": [],
        "abstracted_android_vendor_hook_unregisters": [],
        "raw_trace_hooks_includes": [],
        "guarded_trace_hooks_includes": [],
        "raw_dynamic_android_vendor_hooks": [],
        "guarded_dynamic_android_vendor_hooks": [],
        "raw_android_vendor_hook_emitters": [],
        "guarded_android_vendor_hook_emitters": [],
    }
    if not stripped_lines:
        return res

    # Fast skip if file has zero vendor-hook related tokens
    joined_raw = "\n".join(code for _, code in stripped_lines)
    if (
        "android_vh_" not in joined_raw
        and "android_rvh_" not in joined_raw
        and "trace/hooks/" not in joined_raw
        and "XRING_VH_" not in joined_raw
    ):
        return res

    nostr_lines: list[tuple[int, str]] = []
    line_guarded: list[bool] = []
    # Each stack frame: (in_pos: bool, in_neg: bool, prev_covered_not_vh: bool)
    pp_stack: list[tuple[bool, bool, bool]] = []
    for lineno, code in stripped_lines:
        m_ifdef = RX_PP_IFDEF.match(code)
        if m_ifdef:
            is_pos = m_ifdef.group(1) == "CONFIG_ANDROID_VENDOR_HOOKS"
            pp_stack.append((is_pos, False, False))
            nostr_lines.append((lineno, strip_c_string_literals(code)))
            line_guarded.append(False)
            continue
        m_ifndef = RX_PP_IFNDEF.match(code)
        if m_ifndef:
            is_neg = m_ifndef.group(1) == "CONFIG_ANDROID_VENDOR_HOOKS"
            pp_stack.append((False, is_neg, is_neg))
            nostr_lines.append((lineno, strip_c_string_literals(code)))
            line_guarded.append(False)
            continue
        m_if = RX_PP_IF.match(code)
        if m_if:
            expr = m_if.group(1)
            in_pos = is_positive_vh_guard_expr(expr)
            covers = is_not_vh_covering_expr(expr)
            in_neg = covers or bool(RX_VH_MAIN_NEG_ANY.search(expr))
            pp_stack.append((in_pos, in_neg, covers))
            nostr_lines.append((lineno, strip_c_string_literals(code)))
            line_guarded.append(False)
            continue
        m_elif = RX_PP_ELIF.match(code)
        if m_elif:
            expr = m_elif.group(1)
            if pp_stack:
                _, _, prev_cov = pp_stack[-1]
                covers = is_not_vh_covering_expr(expr)
                in_neg = covers or bool(RX_VH_MAIN_NEG_ANY.search(expr))
                in_pos = (prev_cov and not in_neg) or is_positive_vh_guard_expr(expr)
                pp_stack[-1] = (in_pos, in_neg, prev_cov or covers)
            nostr_lines.append((lineno, strip_c_string_literals(code)))
            line_guarded.append(False)
            continue
        if RX_PP_ELSE.match(code):
            if pp_stack:
                prev_pos, _, prev_cov = pp_stack[-1]
                # Reaching #else guarantees VH==1 iff some prior branch covered !VH.
                pp_stack[-1] = (prev_cov, prev_pos and not prev_cov, prev_cov)
            nostr_lines.append((lineno, strip_c_string_literals(code)))
            line_guarded.append(False)
            continue
        if RX_PP_ENDIF.match(code):
            if pp_stack:
                pp_stack.pop()
            nostr_lines.append((lineno, strip_c_string_literals(code)))
            line_guarded.append(False)
            continue

        in_vh_guard = any(f[0] for f in pp_stack) and not any(f[1] for f in pp_stack)
        line_guarded.append(in_vh_guard)
        m_inc = RX_VH_INCLUDE.match(code)
        if m_inc:
            key = "guarded_trace_hooks_includes" if in_vh_guard else "raw_trace_hooks_includes"
            res[key].append((lineno, code, m_inc.group(1)))

        code_ns = strip_c_string_literals(code)
        nostr_lines.append((lineno, code_ns))
        for m in RX_VH_RAW_REG.finditer(code_ns):
            res["raw_android_vendor_hooks"].append((lineno, code, m.group(1)))
        for m in RX_VH_RAW_UNREG.finditer(code_ns):
            res["raw_android_vendor_hook_unregisters"].append((lineno, code, m.group(1)))
        for m in RX_VH_DIRECT_TP.finditer(code_ns):
            key = "guarded_dynamic_android_vendor_hooks" if in_vh_guard else "raw_dynamic_android_vendor_hooks"
            res[key].append((lineno, code, m.group(1)))
        for m in RX_VH_EMITTER.finditer(code_ns):
            key = "guarded_android_vendor_hook_emitters" if in_vh_guard else "raw_android_vendor_hook_emitters"
            res[key].append((lineno, code, m.group(1)))

    # Helper for multiline scans across stripped_lines
    raw_starts: list[int] = []
    pos_r = 0
    for _, c in stripped_lines:
        raw_starts.append(pos_r)
        pos_r += len(c) + 1

    def off_to_idx(starts: list[int], off: int) -> int:
        lo, hi = 0, len(starts) - 1
        while lo <= hi:
            mid = (lo + hi) // 2
            if starts[mid] <= off:
                lo = mid + 1
            else:
                hi = mid - 1
        return max(0, hi)

    # Multiline scan for dynamic find_tracepoint / .name = / strcmp("android_(r)vh_*")
    for md in RX_VH_DYNAMIC.finditer(joined_raw):
        hname = md.group(1) or md.group(2) or md.group(3)
        idx = off_to_idx(raw_starts, md.start())
        ln, snip = stripped_lines[idx]
        key = "guarded_dynamic_android_vendor_hooks" if line_guarded[idx] else "raw_dynamic_android_vendor_hooks"
        res[key].append((ln, snip, hname))

    # Multiline scan for abstracted XRING_VH_REGISTER* / XRING_VH_UNREGISTER* calls
    text_ns = "\n".join(c for _, c in nostr_lines)
    if "XRING_VH_" in text_ns:
        line_starts: list[int] = []
        pos = 0
        for _, c in nostr_lines:
            line_starts.append(pos)
            pos += len(c) + 1

        for m in RX_VH_ABS_REG.finditer(text_ns):
            ln, snip = stripped_lines[off_to_idx(line_starts, m.start())]
            res["abstracted_android_vendor_hooks"].append((ln, snip, m.group(1)))
        for m in RX_VH_ABS_UNREG.finditer(text_ns):
            ln, snip = stripped_lines[off_to_idx(line_starts, m.start())]
            res["abstracted_android_vendor_hook_unregisters"].append((ln, snip, m.group(1)))

    return res


def find_class_create_2arg_lines(stripped_lines: list[tuple[int, str]]) -> list[tuple[int, str]]:
    """Find 2+ argument class_create(owner, name) invocations with balanced-paren,
    string-aware comma counting (supports multiline calls and any owner expression).
    """
    text = "\n".join(code for _, code in stripped_lines)
    if "class_create" not in text:
        return []
    line_starts: list[int] = []
    pos = 0
    for _, code in stripped_lines:
        line_starts.append(pos)
        pos += len(code) + 1

    def offset_to_lineno(off: int) -> tuple[int, str]:
        lo, hi = 0, len(line_starts) - 1
        while lo <= hi:
            mid = (lo + hi) // 2
            if line_starts[mid] <= off:
                lo = mid + 1
            else:
                hi = mid - 1
        idx = max(0, hi)
        return stripped_lines[idx]

    hits: list[tuple[int, str]] = []
    n = len(text)
    for m in RX_CLASS_CREATE_START.finditer(text):
        i = m.end()
        depth = 1
        top_commas = 0
        in_str = False
        in_chr = False
        while i < n and depth > 0:
            ch = text[i]
            if in_str:
                if ch == "\\" and i + 1 < n:
                    i += 2
                    continue
                if ch == '"':
                    in_str = False
            elif in_chr:
                if ch == "\\" and i + 1 < n:
                    i += 2
                    continue
                if ch == "'":
                    in_chr = False
            else:
                if ch == '"':
                    in_str = True
                elif ch == "'":
                    in_chr = True
                elif ch == "(":
                    depth += 1
                elif ch == ")":
                    depth -= 1
                elif ch == "," and depth == 1:
                    top_commas += 1
            i += 1
        if depth == 0 and top_commas >= 1:
            hits.append(offset_to_lineno(m.start()))
    return hits


def find_extra_plat_int_remove_lines(
    stripped_lines: list[tuple[int, str]],
    already_matched_lines: set[int],
) -> list[tuple[int, str]]:
    """Catch multiline `int\\nfn(struct platform_device *)` and non-*remove callbacks
    bound to `struct platform_driver::.remove = fn` that single-line regexes miss.
    """
    text = "\n".join(code for _, code in stripped_lines)
    if "platform_device" not in text:
        return []
    bound_removes: set[str] = set()
    if "platform_driver" in text:
        for bm in RX_PLAT_DRIVER_BLOCK.finditer(text):
            for rm in RX_PLAT_REMOVE_FIELD.finditer(bm.group(1)):
                fn = rm.group(1)
                if fn not in ("NULL", "0"):
                    bound_removes.add(fn)

    line_starts: list[int] = []
    pos = 0
    for _, code in stripped_lines:
        line_starts.append(pos)
        pos += len(code) + 1

    def offset_to_lineno(off: int) -> tuple[int, str]:
        lo, hi = 0, len(line_starts) - 1
        while lo <= hi:
            mid = (lo + hi) // 2
            if line_starts[mid] <= off:
                lo = mid + 1
            else:
                hi = mid - 1
        idx = max(0, hi)
        return stripped_lines[idx]

    extra: list[tuple[int, str]] = []
    seen_lines = set(already_matched_lines)
    for m in RX_INT_PLAT_FN.finditer(text):
        fn = m.group(1)
        if fn in bound_removes or "remove" in fn.lower():
            lineno, snippet = offset_to_lineno(m.start())
            if lineno not in seen_lines:
                seen_lines.add(lineno)
                extra.append((lineno, snippet))
    return extra


def strip_c_comments_line(line: str, in_block_comment: bool) -> tuple[str, bool]:
    """Strip C // and /* ... */ comments while respecting string and char literals."""
    if not in_block_comment and "/" not in line and '"' not in line and "'" not in line:
        return line, False
    out: list[str] = []
    i = 0
    n = len(line)
    in_str = False
    in_chr = False
    while i < n:
        ch = line[i]
        nxt = line[i + 1] if i + 1 < n else ""
        if in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                out.append(" ")
                i += 2
            else:
                i += 1
            continue
        if in_str:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if in_chr:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if ch == "'":
                in_chr = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
        elif ch == "'":
            in_chr = True
            out.append(ch)
            i += 1
        elif ch == "/" and nxt == "/":
            break
        elif ch == "/" and nxt == "*":
            in_block_comment = True
            out.append(" ")
            i += 2
        else:
            out.append(ch)
            i += 1
    return "".join(out), in_block_comment


def iter_logical_lines(lines: list[str], is_patch: bool) -> list[tuple[int, str]]:
    """Yield (start_lineno, logical_line) joining backslash-continued C lines.

    For unified .patch files, skips diff headers and removed ('-') lines so
    deleted legacy calls are never counted as active code, and strips the
    leading '+' or context space before joining continuations.
    """
    filtered: list[tuple[int, str]] = []
    if is_patch:
        for lineno, raw in enumerate(lines, 1):
            if (
                raw.startswith(("diff --git ", "index ", "--- ", "+++ ", "@@ "))
                or raw.startswith("-")
            ):
                continue
            if raw.startswith("+") or raw.startswith(" "):
                filtered.append((lineno, raw[1:]))
            else:
                filtered.append((lineno, raw))
    else:
        filtered = list(enumerate(lines, 1))

    out: list[tuple[int, str]] = []
    i = 0
    n = len(filtered)
    while i < n:
        start_no, cur = filtered[i]
        i += 1
        while cur.rstrip().endswith("\\") and i < n:
            cur = cur.rstrip()[:-1] + " " + filtered[i][1].lstrip()
            i += 1
        out.append((start_no, cur))
    return out


def find_nonconst_ctl_table_lines(stripped_lines: list[tuple[int, str]]) -> list[tuple[int, str]]:
    """Detect non-const `struct ctl_table ...[]` arrays (supporting attributes and
    excluding both `const struct ctl_table` and `struct ctl_table const`) as well as
    non-const sysctl proc_handler signatures `int fn(struct ctl_table *, int write, ...)`.
    """
    text = "\n".join(code for _, code in stripped_lines)
    if "ctl_table" not in text:
        return []
    line_starts: list[int] = []
    pos = 0
    for _, code in stripped_lines:
        line_starts.append(pos)
        pos += len(code) + 1

    def offset_to_lineno(off: int) -> tuple[int, str]:
        lo, hi = 0, len(line_starts) - 1
        while lo <= hi:
            mid = (lo + hi) // 2
            if line_starts[mid] <= off:
                lo = mid + 1
            else:
                hi = mid - 1
        return stripped_lines[max(0, hi)]

    hits: list[tuple[int, str]] = []
    seen_spans: set[tuple[int, int]] = set()
    for rx in (RX_CTL_TABLE_ARRAY, RX_CTL_PROC_HANDLER):
        for m in rx.finditer(text):
            if m.group("pre") or m.group("post"):
                continue
            span = (m.start(), m.end())
            if span not in seen_spans:
                seen_spans.add(span)
                hits.append(offset_to_lineno(m.start()))
    hits.sort(key=lambda x: x[0])
    return hits


def find_ctl_table_empty_sentinel_lines(
    stripped_lines: list[tuple[int, str]],
) -> list[tuple[int, str]]:
    """Detect legacy empty `{}` / `{ }` / `{ 0 }` / `{ .procname = NULL }` sentinel
    entries inside non-empty `struct ctl_table ...[] = { ... };` arrays.
    Linux 6.10+/6.18+ register_sysctl() passes ARRAY_SIZE(table) and rejects empty
    entries in sysctl_check_table().
    """
    text = "\n".join(code for _, code in stripped_lines)
    if "ctl_table" not in text:
        return []
    line_starts: list[int] = []
    pos = 0
    for _, code in stripped_lines:
        line_starts.append(pos)
        pos += len(code) + 1

    def offset_to_lineno(off: int) -> tuple[int, str]:
        lo, hi = 0, len(line_starts) - 1
        while lo <= hi:
            mid = (lo + hi) // 2
            if line_starts[mid] <= off:
                lo = mid + 1
            else:
                hi = mid - 1
        return stripped_lines[max(0, hi)]

    hits: list[tuple[int, str]] = []
    n = len(text)
    for m in RX_CTL_TABLE_ARRAY_DEF.finditer(text):
        i = m.end()  # right after opening '{' of the array
        depth = 1
        in_str = False
        in_chr = False
        elem_start = -1
        elems: list[tuple[int, str]] = []
        while i < n and depth > 0:
            ch = text[i]
            if in_str:
                if ch == "\\" and i + 1 < n:
                    i += 2
                    continue
                if ch == '"':
                    in_str = False
            elif in_chr:
                if ch == "\\" and i + 1 < n:
                    i += 2
                    continue
                if ch == "'":
                    in_chr = False
            else:
                if ch == '"':
                    in_str = True
                elif ch == "'":
                    in_chr = True
                elif ch == "{":
                    depth += 1
                    if depth == 2:
                        elem_start = i
                elif ch == "}":
                    if depth == 2 and elem_start >= 0:
                        elems.append((elem_start, text[elem_start + 1 : i]))
                        elem_start = -1
                    depth -= 1
            i += 1
        if depth != 0 or len(elems) < 2:
            continue
        non_empty = 0
        empty_offsets: list[int] = []
        for off, body in elems:
            # Remove preprocessor lines if any inside an element
            cleaned = "\n".join(
                ln for ln in body.splitlines() if not ln.lstrip().startswith("#")
            ).strip()
            if (
                cleaned in ("", "0", "{0}")
                or re.fullmatch(r"\.procname\s*=\s*(?:NULL|0)\s*,?", cleaned)
            ):
                empty_offsets.append(off)
            else:
                non_empty += 1
        if non_empty >= 1:
            for off in empty_offsets:
                hits.append(offset_to_lineno(off))
    hits.sort(key=lambda x: x[0])
    return hits


def collect_local_ver_macros(stripped_lines: list[tuple[int, str]]) -> dict[str, int]:
    """Collect file-local version alias macros from comment-stripped, patch-filtered lines."""
    macros: dict[str, int] = {}
    for _, line in stripped_lines:
        m = RX_LOCAL_VER_HEX.match(line)
        if m:
            macros[m.group(1)] = int(m.group(2), 16)
            continue
        m2 = RX_LOCAL_VER_KV.match(line)
        if m2:
            a, b, c = int(m2.group(2)), int(m2.group(3)), int(m2.group(4))
            macros[m2.group(1)] = (a << 16) + (b << 8) + min(c, 255)
    return macros


def is_lt_618_guard(line: str, local_ver_macros: dict[str, int] | None = None) -> bool:
    """Return True if a preprocessor LINUX_VERSION_CODE guard only references versions < 6.18.0.
    Supports KERNEL_VERSION(a,b,c), file-local version alias macros, and hex literals
    directly compared against LINUX_VERSION_CODE (ignoring unrelated bitmask hex constants).
    """
    if not re.match(r"^\s*#\s*(?:if|elif)\b", line) or "LINUX_VERSION_CODE" not in line:
        return False
    ver_codes: list[int] = []
    for a, b, c in RX_VERSION_TUPLE.findall(line):
        ver_codes.append((int(a) << 16) + (int(b) << 8) + min(int(c), 255))
    if local_ver_macros:
        for name, val in local_ver_macros.items():
            if re.search(rf"\b{re.escape(name)}\b", line):
                ver_codes.append(val)
    for g1, g2 in RX_LVC_HEX_CMP.findall(line):
        hx = g1 or g2
        val = int(hx, 16)
        if val >= 0x020000:
            ver_codes.append(val)
    ver_6_18_0 = (6 << 16) + (18 << 8)
    return bool(ver_codes) and all(v < ver_6_18_0 for v in ver_codes)


def scan_repo(root: Path, roots: tuple[str, ...] = DEFAULT_ROOTS) -> dict:
    root = root.resolve()
    total_files = 0
    total_lines = 0

    cat_hits: dict[str, int] = {k: 0 for k, _, _, _ in CATEGORY_SPECS}
    cat_files: dict[str, set[str]] = {k: set() for k, _, _, _ in CATEGORY_SPECS}
    cat_by_root: dict[str, Counter[str]] = {k: Counter() for k, _, _, _ in CATEGORY_SPECS}
    cat_samples: dict[str, list[str]] = {k: [] for k, _, _, _ in CATEGORY_SPECS}

    lt618_hits = 0
    lt618_files: set[str] = set()
    lt618_by_root: Counter[str] = Counter()
    raw_vh_unique: set[str] = set()
    abs_vh_unique: set[str] = set()

    for top in roots:
        base = root / top
        if not base.exists():
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS)
            cur = Path(dirpath)
            for fn in sorted(filenames):
                p = cur / fn
                if p.is_symlink() or p.suffix not in SCAN_SUFFIXES:
                    continue
                total_files += 1
                rel = str(p.relative_to(root))
                txt = p.read_text(encoding="utf-8", errors="replace")
                lines = txt.splitlines()
                total_lines += len(lines)

                in_block_comment = False
                stripped_file_lines: list[tuple[int, str]] = []
                raw_logical_map: dict[int, str] = {}
                plat_remove_matched_lines: set[int] = set()
                for lineno, raw_line in iter_logical_lines(lines, p.suffix == ".patch"):
                    # Strip C comments with string/char literal awareness so comment prose
                    # does not count and "https://..." literals do not mask real code.
                    line_for_code, in_block_comment = strip_c_comments_line(
                        raw_line, in_block_comment
                    )
                    stripped_file_lines.append((lineno, line_for_code))
                    raw_logical_map[lineno] = raw_line

                local_ver_macros = collect_local_ver_macros(stripped_file_lines)
                for lineno, line_for_code in stripped_file_lines:
                    raw_line = raw_logical_map[lineno]
                    if is_lt_618_guard(line_for_code, local_ver_macros):
                        lt618_hits += 1
                        lt618_files.add(rel)
                        lt618_by_root[top] += 1

                    for key, _, _, rx in CATEGORY_SPECS:
                        if key in (
                            "class_create_2arg_legacy",
                            "sysctl_ctl_table_nonconst",
                            "sysctl_legacy_empty_sentinel",
                        ) or key in VH_CUSTOM_KEYS:
                            continue
                        matches = list(rx.finditer(line_for_code))
                        if not matches:
                            continue
                        if key == "platform_driver_remove_new_or_int":
                            plat_remove_matched_lines.add(lineno)
                        cat_hits[key] += len(matches)
                        cat_files[key].add(rel)
                        cat_by_root[key][top] += len(matches)
                        if len(cat_samples[key]) < 10:
                            cat_samples[key].append(f"{rel}:{lineno}: {raw_line.strip()[:120]}")

                vh_diag = find_vendor_hook_diagnostics(stripped_file_lines)
                for vh_key, vh_hits in vh_diag.items():
                    if not vh_hits:
                        continue
                    cat_hits[vh_key] += len(vh_hits)
                    cat_files[vh_key].add(rel)
                    cat_by_root[vh_key][top] += len(vh_hits)
                    for lineno, snippet, hname in vh_hits:
                        if vh_key == "raw_android_vendor_hooks":
                            raw_vh_unique.add(hname)
                        elif vh_key == "abstracted_android_vendor_hooks":
                            abs_vh_unique.add(hname)
                        if len(cat_samples[vh_key]) < 10:
                            cat_samples[vh_key].append(f"{rel}:{lineno}: {snippet.strip()[:120]}")
                # Keep legacy `android_vendor_hooks` category synchronized with `raw_android_vendor_hooks`
                if vh_diag["raw_android_vendor_hooks"]:
                    cat_hits["android_vendor_hooks"] += len(vh_diag["raw_android_vendor_hooks"])
                    cat_files["android_vendor_hooks"].add(rel)
                    cat_by_root["android_vendor_hooks"][top] += len(vh_diag["raw_android_vendor_hooks"])
                    for lineno, snippet, _ in vh_diag["raw_android_vendor_hooks"]:
                        if len(cat_samples["android_vendor_hooks"]) < 10:
                            cat_samples["android_vendor_hooks"].append(
                                f"{rel}:{lineno}: {snippet.strip()[:120]}"
                            )

                ctl_hits = find_nonconst_ctl_table_lines(stripped_file_lines)
                if ctl_hits:
                    cat_hits["sysctl_ctl_table_nonconst"] += len(ctl_hits)
                    cat_files["sysctl_ctl_table_nonconst"].add(rel)
                    cat_by_root["sysctl_ctl_table_nonconst"][top] += len(ctl_hits)
                    for lineno, snippet in ctl_hits:
                        if len(cat_samples["sysctl_ctl_table_nonconst"]) < 10:
                            cat_samples["sysctl_ctl_table_nonconst"].append(
                                f"{rel}:{lineno}: {snippet.strip()[:120]}"
                            )

                sent_hits = find_ctl_table_empty_sentinel_lines(stripped_file_lines)
                if sent_hits:
                    cat_hits["sysctl_legacy_empty_sentinel"] += len(sent_hits)
                    cat_files["sysctl_legacy_empty_sentinel"].add(rel)
                    cat_by_root["sysctl_legacy_empty_sentinel"][top] += len(sent_hits)
                    for lineno, snippet in sent_hits:
                        if len(cat_samples["sysctl_legacy_empty_sentinel"]) < 10:
                            cat_samples["sysctl_legacy_empty_sentinel"].append(
                                f"{rel}:{lineno}: {snippet.strip()[:120]}"
                            )

                cc_hits = find_class_create_2arg_lines(stripped_file_lines)
                if cc_hits:
                    cat_hits["class_create_2arg_legacy"] += len(cc_hits)
                    cat_files["class_create_2arg_legacy"].add(rel)
                    cat_by_root["class_create_2arg_legacy"][top] += len(cc_hits)
                    for lineno, snippet in cc_hits:
                        if len(cat_samples["class_create_2arg_legacy"]) < 10:
                            cat_samples["class_create_2arg_legacy"].append(
                                f"{rel}:{lineno}: {snippet.strip()[:120]}"
                            )

                extra_pr = find_extra_plat_int_remove_lines(
                    stripped_file_lines, plat_remove_matched_lines
                )
                if extra_pr:
                    cat_hits["platform_driver_remove_new_or_int"] += len(extra_pr)
                    cat_files["platform_driver_remove_new_or_int"].add(rel)
                    cat_by_root["platform_driver_remove_new_or_int"][top] += len(extra_pr)
                    for lineno, snippet in extra_pr:
                        if len(cat_samples["platform_driver_remove_new_or_int"]) < 10:
                            cat_samples["platform_driver_remove_new_or_int"].append(
                                f"{rel}:{lineno}: {snippet.strip()[:120]}"
                            )

    categories = {}
    for key, prio, desc, _ in CATEGORY_SPECS:
        categories[key] = {
            "priority": prio,
            "description": desc,
            "hits": cat_hits[key],
            "file_count": len(cat_files[key]),
            "by_root": dict(sorted(cat_by_root[key].items())),
            "samples": cat_samples[key],
        }
    categories["legacy_version_if_guards_lt_618"] = {
        "priority": "P2",
        "description": "Preprocessor LINUX_VERSION_CODE guards comparing exclusively against < 6.18.0",
        "hits": lt618_hits,
        "file_count": len(lt618_files),
        "by_root": dict(sorted(lt618_by_root.items())),
        "samples": [],
    }

    return {
        "scanned_roots": list(roots),
        "total_files_scanned": total_files,
        "total_lines_scanned": total_lines,
        "categories": categories,
        "android_vendor_hooks_unique": len(raw_vh_unique),
        "android_vendor_hooks_list": sorted(raw_vh_unique),
        "raw_android_vendor_hooks_unique": len(raw_vh_unique),
        "raw_android_vendor_hooks_list": sorted(raw_vh_unique),
        "abstracted_android_vendor_hooks_unique": len(abs_vh_unique),
        "abstracted_android_vendor_hooks_list": sorted(abs_vh_unique),
    }


def build_diff(before: dict, after: dict) -> dict:
    deltas = {}
    all_keys = sorted(set(before["categories"]) | set(after["categories"]))
    for key in all_keys:
        b = before["categories"].get(key, {"hits": 0, "file_count": 0, "by_root": {}})
        a = after["categories"].get(key, {"hits": 0, "file_count": 0, "by_root": {}})
        b_hits = int(b["hits"])
        a_hits = int(a["hits"])
        b_files = int(b["file_count"])
        a_files = int(a["file_count"])
        root_delta = {}
        for rk in sorted(set(b.get("by_root", {})) | set(a.get("by_root", {}))):
            bv = int(b.get("by_root", {}).get(rk, 0))
            av = int(a.get("by_root", {}).get(rk, 0))
            root_delta[rk] = {"before": bv, "after": av, "delta": av - bv}
        deltas[key] = {
            "before_hits": b_hits,
            "after_hits": a_hits,
            "delta_hits": a_hits - b_hits,
            "pct_change_hits": round(((a_hits - b_hits) / b_hits) * 100.0, 2) if b_hits else (0.0 if a_hits == 0 else 100.0),
            "before_files": b_files,
            "after_files": a_files,
            "delta_files": a_files - b_files,
            "by_root": root_delta,
        }
    return {
        "before_summary": {
            "total_files_scanned": before["total_files_scanned"],
            "total_lines_scanned": before["total_lines_scanned"],
        },
        "after_summary": {
            "total_files_scanned": after["total_files_scanned"],
            "total_lines_scanned": after["total_lines_scanned"],
        },
        "deltas": deltas,
    }


def run_self_test() -> int:
    tmp_root = Path(tempfile.mkdtemp(prefix="audit_k7_selftest_"))
    try:
        xm = tmp_root / "xiaomi-modules/demo"
        xr = tmp_root / "xring-modules/demo"
        xm.mkdir(parents=True)
        xr.mkdir(parents=True)

        (xm / "legacy.c").write_text(
            "// SPDX-License-Identifier: GPL-2.0-only\n"
            "/* comment mentioning del_timer(x) and from_timer(a, b, c) must be ignored */\n"
            "#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 15, 0)\n"
            "void f(struct timer_list *t) {\n"
            "    struct foo *p = from_timer(p, t, tm);\n"
            '    const char *url = "https://example.invalid/*not-comment*/"; del_timer(&p->tm);\n'
            "    /* leading */ del_timer_sync(&p->tm); /* trailing unclosed\n"
            "    del_timer(&p->ignored_inside_multiline_comment);\n"
            "    */\n"
            "    hrtimer_init_on_stack(&p->hrt, CLOCK_MONOTONIC, HRTIMER_MODE_REL);\n"
            "    class_create(THIS_MODULE, \"demo\");\n"
            "    class_create(cdev.owner, \"demo2\");\n"
            "    class_create(get_name(a, b));\n"
            "    class_create(\"a, b\");\n"
            "    ida_simple_get(&ida, 0, 0, GFP_KERNEL);\n"
            "    ida_get_new(&ida, &id);\n"
            "    kmap_atomic_prot(page, prot);\n"
            "    __kunmap_atomic(addr);\n"
            "    queue_work(system_wq, &w);\n"
            "    queue_work(system_unbound_wq, &w2);\n"
            "}\n"
            "#endif\n"
            "#define KERNEL_VERSION_5_15_00 (0x50F00)\n"
            "/* #define KERNEL_VERSION_5_15_00 0x070000 */\n"
            "#if (LINUX_VERSION_CODE >= KERNEL_VERSION_5_15_00) && (MY_FLAG == 0x100000)\n"
            "static int bad_handler(struct ctl_table *tbl, int write, void *buf, size_t *lenp, loff_t *ppos) { return 0; }\n"
            "extern int bad_proto_unnamed(struct ctl_table *, int, void *, size_t *, loff_t *);\n"
            "extern int ok_proto_unnamed(const struct ctl_table *, int, void *, size_t *, loff_t *);\n"
            "static const struct ctl_table bad_sentinel_tbl[] = {\n"
            "    { .procname = \"foo\", .mode = 0644, .proc_handler = ok_proto_unnamed },\n"
            "    { }\n"
            "};\n"
            "#endif\n"
            "static int __exit demo_a_remove(struct platform_device *pdev) { return 0; }\n"
            "static int\ndemo_b_remove(struct platform_device *pdev) { return 0; }\n"
            "static int demo_c_release(struct platform_device *pdev) { return 0; }\n"
            "static struct platform_driver demo_drv = { .remove = demo_c_release };\n"
            "MODULE_IMPORT_NS(DMA_BUF);\n"
            "#include <trace/hooks/sched.h>\n"
            "#if XRING_K7_USE_VENDOR_HOOKS\n"
            "#include <trace/hooks/power.h>\n"
            "#if !XRING_K7_USE_VENDOR_HOOKS\n"
            "#include <trace/hooks/ufs.h>\n"
            "#endif\n"
            "#else\n"
            "#include <trace/hooks/mm.h>\n"
            "#endif\n"
            "#if !XRING_K7_USE_VENDOR_HOOKS\n"
            "#include <trace/hooks/blk.h>\n"
            "#endif\n"
            "#if XRING_K7_USE_VENDOR_HOOKS || 1\n"
            "#include <trace/hooks/cpuidle.h>\n"
            "#endif\n"
            "#if !XRING_K7_USE_VENDOR_HOOKS && defined(CONFIG_FOO)\n"
            "#else\n"
            "#include <trace/hooks/binder.h>\n"
            "#endif\n"
            "#if XRING_K7_USE_VENDOR_HOOKS && !XRING_K7_USE_DEBUG_VENDOR_HOOKS\n"
            "#else\n"
            "#include <trace/hooks/logbuf.h>\n"
            "#endif\n"
            "#if !defined CONFIG_ANDROID_VENDOR_HOOKS\n"
            "#include <trace/hooks/signal.h>\n"
            "#else\n"
            "#include <trace/hooks/debug.h>\n"
            "#endif\n"
            "extern struct tracepoint __tracepoint_android_vh_raw_extern;\n"
            "static void demo_vh_raw(void) {\n"
            "    /* register_trace_android_vh_in_comment(cb, NULL); */\n"
            '    pr_err("register_trace_android_vh_in_string failed\\n");\n'
            "    register_trace_android_vh_demo_a(cb_a, NULL);\n"
            "    register_trace_prio_android_vh_cpu_idle_enter(cb_p, NULL, INT_MIN);\n"
            "    unregister_trace_android_vh_demo_a(cb_a, NULL);\n"
            '    tracepoint_probe_register(\n'
            '        find_tracepoint(\n'
            '            "android_vh_dma_buf_release"), cb_a, NULL);\n'
            '    if (strcmp(tp->name,\n'
            '               "android_vh_strcmp_bypass") == 0) {}\n'
            "    trace_android_vh_ufs_send_command(hba, lrbp);\n"
            "}\n",
            encoding="utf-8",
        )
        (xr / "modern.c").write_text(
            "// SPDX-License-Identifier: GPL-2.0-only\n"
            "#include \"xring_k7_vh_compat.h\"\n"
            "#if XRING_K7_USE_VENDOR_HOOKS\n"
            "#include <trace/hooks/sched.h>\n"
            "#endif\n"
            "static const  struct ctl_table ok_tbl[] = {\n"
            "    { .procname = \"ok\", .mode = 0644, .proc_handler = ok_handler },\n"
            "};\n"
            "static struct ctl_table const ok_tbl2[] = {};\n"
            "static struct ctl_table __read_mostly bad_tbl[] = {};\n"
            "static int ok_handler(const struct ctl_table *t, int write, void *b, size_t *l, loff_t *p) { return 0; }\n"
            "static int ok_handler2(struct ctl_table const *t, int write, void *b, size_t *l, loff_t *p) { return 0; }\n"
            "#if defined(CONFIG_FOO) && \\\n"
            "    (KERNEL_VERSION(4, 12, 0) <= LINUX_VERSION_CODE)\n"
            "#endif\n"
            "#if (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0) && \\\n"
            "     LINUX_VERSION_CODE < KERNEL_VERSION(6, 19, 0))\n"
            "#endif\n"
            "void g(struct timer_list *t) {\n"
            "    struct foo *p = timer_container_of(p, t, tm);\n"
            "    timer_delete(&p->tm);\n"
            "    timer_delete_sync(&p->tm);\n"
            "    hrtimer_setup_on_stack(&p->hrt, cb, CLOCK_MONOTONIC, HRTIMER_MODE_REL);\n"
            "    queue_work(system_percpu_wq, &w);\n"
            "    queue_work(system_dfl_wq, &w2);\n"
            "    XRING_VH_REGISTER(\n"
            "        android_rvh_finish_prio_fork, cb_ok, NULL);\n"
            "    XRING_VH_REGISTER_DBG(android_vh_logbuf, cb_dbg, NULL);\n"
            "    XRING_VH_UNREGISTER_DBG(android_vh_logbuf, cb_dbg, NULL);\n"
            "#if XRING_K7_USE_VENDOR_HOOKS\n"
            '    XRING_VH_PROBE_REGISTER_TP(find_tracepoint("android_vh_dma_buf_release"), cb_ok, NULL);\n'
            "    trace_android_vh_ufs_send_command(hba, lrbp);\n"
            "#endif\n"
            "}\n"
            "static void ok_release(struct platform_device *pdev) {}\n"
            "static struct platform_driver ok_drv = { .remove = ok_release };\n"
            "MODULE_IMPORT_NS(\"DMA_BUF\");\n",
            encoding="utf-8",
        )
        (xr / "asm_guard.S").write_text(
            "/* SPDX-License-Identifier: GPL-2.0-only */\n"
            "#if (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 4, 0))\n"
            "#define TMP_REG x6\n"
            "#else\n"
            "#define TMP_REG x23\n"
            "#endif\n",
            encoding="utf-8",
        )
        kp = tmp_root / "kernel-patches/6.18.32"
        kp.mkdir(parents=True)
        (kp / "0001-demo.patch").write_text(
            "--- a/foo.c\n"
            "+++ b/foo.c\n"
            "@@ -1,2 +1,2 @@\n"
            "-    del_timer(&p->tm);\n"
            "+    timer_delete(&p->tm);\n",
            encoding="utf-8",
        )

        rep = scan_repo(tmp_root, roots=("xiaomi-modules", "xring-modules", "kernel-patches/6.18.32"))
        cats = rep["categories"]
        assert cats["timer_removed_del_or_from_timer"]["hits"] == 3, cats["timer_removed_del_or_from_timer"]
        assert cats["timer_modern_delete_sync"]["hits"] == 4, cats["timer_modern_delete_sync"]
        assert cats["hrtimer_legacy_init"]["hits"] == 1, cats["hrtimer_legacy_init"]
        assert cats["class_create_2arg_legacy"]["hits"] == 2, cats["class_create_2arg_legacy"]
        assert cats["platform_driver_remove_new_or_int"]["hits"] == 3, cats["platform_driver_remove_new_or_int"]
        assert cats["module_import_ns_unquoted"]["hits"] == 1, cats["module_import_ns_unquoted"]
        assert cats["module_import_ns_quoted"]["hits"] == 1, cats["module_import_ns_quoted"]
        assert cats["ida_simple_or_strlcpy_legacy"]["hits"] == 4, cats["ida_simple_or_strlcpy_legacy"]
        assert cats["workqueue_system_wq_deprecation"]["hits"] == 2, cats["workqueue_system_wq_deprecation"]
        assert cats["workqueue_modern_percpu_or_dfl"]["hits"] == 2, cats["workqueue_modern_percpu_or_dfl"]
        assert cats["sysctl_ctl_table_nonconst"]["hits"] == 3, cats["sysctl_ctl_table_nonconst"]
        assert cats["sysctl_legacy_empty_sentinel"]["hits"] == 1, cats["sysctl_legacy_empty_sentinel"]
        assert cats["legacy_version_if_guards"]["hits"] == 5, cats["legacy_version_if_guards"]
        assert cats["legacy_version_if_guards_lt_618"]["hits"] == 4, cats["legacy_version_if_guards_lt_618"]
        assert cats["raw_android_vendor_hooks"]["hits"] == 2, cats["raw_android_vendor_hooks"]
        assert cats["android_vendor_hooks"]["hits"] == 2, cats["android_vendor_hooks"]
        assert rep["raw_android_vendor_hooks_list"] == [
            "android_vh_cpu_idle_enter",
            "android_vh_demo_a",
        ], rep["raw_android_vendor_hooks_list"]
        assert cats["abstracted_android_vendor_hooks"]["hits"] == 2, cats["abstracted_android_vendor_hooks"]
        assert rep["abstracted_android_vendor_hooks_list"] == [
            "android_rvh_finish_prio_fork",
            "android_vh_logbuf",
        ], rep["abstracted_android_vendor_hooks_list"]
        assert cats["raw_android_vendor_hook_unregisters"]["hits"] == 1, cats["raw_android_vendor_hook_unregisters"]
        assert cats["abstracted_android_vendor_hook_unregisters"]["hits"] == 1, cats["abstracted_android_vendor_hook_unregisters"]
        assert cats["raw_trace_hooks_includes"]["hits"] == 8, cats["raw_trace_hooks_includes"]
        assert cats["guarded_trace_hooks_includes"]["hits"] == 3, cats["guarded_trace_hooks_includes"]
        assert cats["raw_dynamic_android_vendor_hooks"]["hits"] == 3, cats["raw_dynamic_android_vendor_hooks"]
        assert cats["guarded_dynamic_android_vendor_hooks"]["hits"] == 1, cats["guarded_dynamic_android_vendor_hooks"]
        assert cats["raw_android_vendor_hook_emitters"]["hits"] == 1, cats["raw_android_vendor_hook_emitters"]
        assert cats["guarded_android_vendor_hook_emitters"]["hits"] == 1, cats["guarded_android_vendor_hook_emitters"]

        # Mutate legacy.c to modern + abstracted vendor hooks and verify diff drops raw hits -> 0
        (xm / "legacy.c").write_text(
            "// SPDX-License-Identifier: GPL-2.0-only\n"
            "#include \"xring_k7_vh_compat.h\"\n"
            "#if XRING_K7_USE_VENDOR_HOOKS\n"
            "#include <trace/hooks/sched.h>\n"
            "#endif\n"
            "void f(struct timer_list *t) {\n"
            "    struct foo *p = timer_container_of(p, t, tm);\n"
            "    timer_delete(&p->tm);\n"
            "    timer_delete_sync(&p->tm);\n"
            "    hrtimer_setup_on_stack(&p->hrt, cb, CLOCK_MONOTONIC, HRTIMER_MODE_REL);\n"
            "    class_create(\"demo\");\n"
            "    class_create(\"demo2\");\n"
            "    class_create(get_name(a, b));\n"
            "    class_create(\"a, b\");\n"
            "    XRING_VH_REGISTER(android_vh_demo_a, cb_a, NULL);\n"
            "    XRING_VH_REGISTER_PRIO(android_vh_cpu_idle_enter, cb_p, NULL, INT_MIN);\n"
            "    XRING_VH_UNREGISTER(android_vh_demo_a, cb_a, NULL);\n"
            "#if XRING_K7_USE_VENDOR_HOOKS\n"
            '    XRING_VH_PROBE_REGISTER_TP(find_tracepoint("android_vh_dma_buf_release"), cb_a, NULL);\n'
            "    trace_android_vh_ufs_send_command(hba, lrbp);\n"
            "#endif\n"
            "}\n"
            "static void __exit demo_a_remove(struct platform_device *pdev) {}\n"
            "static void\ndemo_b_remove(struct platform_device *pdev) {}\n"
            "static void demo_c_release(struct platform_device *pdev) {}\n"
            "static struct platform_driver demo_drv = { .remove = demo_c_release };\n"
            "MODULE_IMPORT_NS(\"DMA_BUF\");\n",
            encoding="utf-8",
        )
        rep2 = scan_repo(tmp_root, roots=("xiaomi-modules", "xring-modules", "kernel-patches/6.18.32"))
        diff = build_diff(rep, rep2)
        assert diff["deltas"]["timer_removed_del_or_from_timer"]["before_hits"] == 3
        assert diff["deltas"]["timer_removed_del_or_from_timer"]["after_hits"] == 0
        assert diff["deltas"]["timer_removed_del_or_from_timer"]["delta_hits"] == -3
        assert diff["deltas"]["hrtimer_legacy_init"]["after_hits"] == 0
        assert diff["deltas"]["class_create_2arg_legacy"]["after_hits"] == 0
        assert diff["deltas"]["platform_driver_remove_new_or_int"]["after_hits"] == 0
        assert diff["deltas"]["ida_simple_or_strlcpy_legacy"]["after_hits"] == 0
        assert diff["deltas"]["workqueue_system_wq_deprecation"]["after_hits"] == 0
        assert diff["deltas"]["sysctl_ctl_table_nonconst"]["delta_hits"] == -2
        assert diff["deltas"]["sysctl_legacy_empty_sentinel"]["after_hits"] == 0
        assert diff["deltas"]["legacy_version_if_guards_lt_618"]["delta_hits"] == -2
        assert diff["deltas"]["raw_android_vendor_hooks"]["before_hits"] == 2
        assert diff["deltas"]["raw_android_vendor_hooks"]["after_hits"] == 0
        assert diff["deltas"]["abstracted_android_vendor_hooks"]["before_hits"] == 2
        assert diff["deltas"]["abstracted_android_vendor_hooks"]["after_hits"] == 4
        assert diff["deltas"]["raw_android_vendor_hook_unregisters"]["after_hits"] == 0
        assert diff["deltas"]["abstracted_android_vendor_hook_unregisters"]["after_hits"] == 2
        assert diff["deltas"]["raw_trace_hooks_includes"]["before_hits"] == 8
        assert diff["deltas"]["raw_trace_hooks_includes"]["after_hits"] == 0
        assert diff["deltas"]["raw_dynamic_android_vendor_hooks"]["before_hits"] == 3
        assert diff["deltas"]["raw_dynamic_android_vendor_hooks"]["after_hits"] == 0
        assert diff["deltas"]["raw_android_vendor_hook_emitters"]["after_hits"] == 0
        assert diff["deltas"]["guarded_android_vendor_hook_emitters"]["after_hits"] == 2
        print("AUDIT_K7_READINESS_SELFTEST_PASS assertions=57/57")
        return 0
    finally:
        shutil.rmtree(tmp_root, ignore_errors=True)


def main() -> int:
    ap = argparse.ArgumentParser(description="Audit Linux 6.18 -> 7.x readiness across XRING O1 modules.")
    ap.add_argument("--root", default=".", help="Repository root path.")
    ap.add_argument("--json", action="store_true", help="Print full scan JSON to stdout.")
    ap.add_argument("--out-json", default="", help="Optional path to write full scan JSON.")
    ap.add_argument("--compare", default="", help="Optional baseline JSON path to emit before->after diff.")
    ap.add_argument("--diff-json", default="", help="Optional path to write diff metrics JSON.")
    ap.add_argument("--self-test", action="store_true", help="Run built-in scanner self-test.")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    rep = scan_repo(Path(args.root))
    if args.out_json:
        out_p = Path(args.out_json)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(rep, indent=2) + "\n", encoding="utf-8")

    if args.compare:
        before = json.loads(Path(args.compare).read_text(encoding="utf-8"))
        diff = build_diff(before, rep)
        if args.diff_json:
            dp = Path(args.diff_json)
            dp.parent.mkdir(parents=True, exist_ok=True)
            dp.write_text(json.dumps(diff, indent=2) + "\n", encoding="utf-8")
        if args.json:
            print(json.dumps(diff, indent=2))
            return 0
        print(f"{'Category':<42} {'Before':>7} -> {'After':>7} {'Delta':>7} (Files)")
        for key, d in diff["deltas"].items():
            if d["delta_hits"] != 0 or key in (
                "raw_android_vendor_hooks",
                "abstracted_android_vendor_hooks",
                "raw_android_vendor_hook_unregisters",
                "abstracted_android_vendor_hook_unregisters",
                "raw_trace_hooks_includes",
                "guarded_trace_hooks_includes",
                "raw_dynamic_android_vendor_hooks",
                "guarded_dynamic_android_vendor_hooks",
                "raw_android_vendor_hook_emitters",
                "guarded_android_vendor_hook_emitters",
                "legacy_version_if_guards",
                "legacy_version_if_guards_lt_618",
            ):
                print(
                    f"{key:<42} {d['before_hits']:7d} -> {d['after_hits']:7d} {d['delta_hits']:+7d} "
                    f"({d['before_files']} -> {d['after_files']})"
                )
    elif args.json:
        print(json.dumps(rep, indent=2))
    else:
        print(
            f"K7_AUDIT files={rep['total_files_scanned']} lines={rep['total_lines_scanned']} "
            f"raw_vh_unique={rep['raw_android_vendor_hooks_unique']} "
            f"abstracted_vh_unique={rep['abstracted_android_vendor_hooks_unique']}"
        )
        for key, c in rep["categories"].items():
            print(f"  [{c['priority']:<4}] {key:<42} hits={c['hits']:5d} files={c['file_count']:4d} roots={c['by_root']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
