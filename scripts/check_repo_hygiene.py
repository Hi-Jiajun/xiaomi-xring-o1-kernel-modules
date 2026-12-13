#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Repository hygiene, zero-binary, symlink, SPDX (authored + vendor delta),
and DCO compliance gate for xiaomi-xring-o1-kernel-modules.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

SKIP_ANYWHERE_DIRS = {".git", ".build_tmp", "__pycache__"}
SKIP_TOP_DIRS = {"out", "build", "dist"}

BINARY_SUFFIXES = {
    ".ko", ".o", ".a", ".so", ".img", ".bin", ".ta", ".fw", ".wmfw", ".cpio",
    ".gz", ".zst", ".xz", ".bz2", ".tar", ".zip", ".apk", ".hap", ".abc",
    ".dtb", ".dtbo", ".elf", ".exe", ".dll", ".pyc", ".pyo",
}

# Project-authored top-level directories subject to strict SPDX / U+00B7 / host-path checks
AUTHORED_TOP_DIRS = {"include", "scripts", "tests", "tools", "kernel-patches", ".github"}
AUTHORED_TOP_FILES = {"README.md", "CONTRIBUTING.md", "Makefile", "Kbuild", ".gitignore"}
VENDOR_TOP_DIRS = {"xring-modules", "xiaomi-modules"}
SPDX_REQUIRED_SUFFIXES = {".py", ".sh", ".c", ".h", ".yml", ".yaml"}
SPDX_REQUIRED_NAMES = {"Makefile", "Kbuild"}

# Strict Linux/OSI SPDX license expression validator:
# Accepts valid SPDX expressions used across upstream drivers
# (e.g. GPL-2.0-only, GPL-2.0+, GPL-2.0-or-later, BSD-2-Clause, MIT,
# (GPL-2.0+ OR BSD-3-Clause), GPL-2.0 WITH Linux-syscall-note)
# while rejecting blank, missing, unbalanced parens, trailing garbage,
# or placeholder (TODO/FIXME/TBD) tokens anywhere in the expression.
_RX_SPDX_LINE = re.compile(r"SPDX-License-Identifier:[ \t]*(.*)$")
_RX_SPDX_BAD_WORD = re.compile(
    r"(?:^|[^A-Za-z0-9])(?:TODO|FIXME|TBD|UNKNOWN|PLACEHOLDER|INVALID|NONE|XXX)(?:$|[^A-Za-z0-9])",
    re.IGNORECASE,
)
_RX_SPDX_LIC_ID = re.compile(
    r"^(?:"
    r"(?:A|L)?GPL-[123]\.0(?:-only|-or-later|\+| only\.| or later)?"
    r"|BSD-(?:2|3|4)-Clause(?:-Clear|-No-Nuclear-Warranty|-Patent)?"
    r"|0BSD"
    r"|MIT(?:-0)?"
    r"|Apache-2\.0"
    r"|ISC"
    r"|MPL-(?:1\.1|2\.0)"
    r"|Zlib"
    r"|CC0-1\.0"
    r"|CC-BY-(?:3\.0|4\.0)"
    r"|Unlicense"
    r"|CDDL-1\.0"
    r"|EPL-(?:1\.0|2\.0)"
    r"|EUPL-(?:1\.1|1\.2)"
    r"|BSL-1\.0"
    r"|Artistic-(?:1\.0|2\.0)"
    r"|X11|FTL|NTP|OpenSSL|UPL-1\.0|NCSA|OFL-1\.1|PostgreSQL|Linux-OpenIB|Unicode-DFS-2016"
    r"|Python-2\.0"
    r"|SPL-1\.0"
    r"|Dual[ \t]+(?:MIT/GPL|BSD/GPL)"
    r")$"
)
_RX_SPDX_EXC_ID = re.compile(
    r"^[A-Za-z][A-Za-z0-9.-]*(?:-(?:note|exception)(?:-[0-9.]+)?)$",
    re.IGNORECASE,
)

RX_SECRETS = re.compile(
    r"(BEGIN\s+(?:RSA|EC|OPENSSH|DSA|PRIVATE)\s+KEY|"
    r"ghp_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,}|"
    r"IMEI\s*[:=]\s*\d{14,16}|"
    r"25042PN24C)",
    re.IGNORECASE,
)

RX_HOST_PATH = re.compile(r"/home/[a-zA-Z0-9._-]+")
RX_FIRMWARE_BLOB_NAME = re.compile(r"(HG_HBL190|XBSTOR_UFS|isp_firmware|mali_csffw|npu_fw)", re.IGNORECASE)


def is_authored_file(rel: str) -> bool:
    parts = Path(rel).parts
    if not parts:
        return False
    if len(parts) == 1 and parts[0] in AUTHORED_TOP_FILES:
        return True
    return parts[0] in AUTHORED_TOP_DIRS


def is_vendor_source_file(rel: str) -> bool:
    p = Path(rel)
    parts = p.parts
    if not parts or parts[0] not in VENDOR_TOP_DIRS:
        return False
    return p.suffix.lower() in SPDX_REQUIRED_SUFFIXES or p.name in SPDX_REQUIRED_NAMES


def is_valid_spdx_expr(expr: str) -> bool:
    s = expr.strip()
    if s.endswith("*/"):
        s = s[:-2].strip()
    if not s or _RX_SPDX_BAD_WORD.search(s):
        return False

    depth = 0
    for ch in s:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth < 0:
                return False
    if depth != 0:
        return False

    s_norm = re.sub(r"\s+", " ", s)
    s_norm = re.sub(r"\bGPL-2\.0 only\.", "__GPL20_ONLY_DOT__", s_norm)
    s_norm = re.sub(r"\bGPL-2\.0 or later\b", "__GPL20_OR_LATER__", s_norm)
    s_norm = re.sub(r"\bDual MIT/GPL\b", "__DUAL_MIT_GPL__", s_norm)
    s_norm = re.sub(r"\bDual BSD/GPL\b", "__DUAL_BSD_GPL__", s_norm)
    toks = re.findall(r"\(|\)|[^\s()]+", s_norm)
    if not toks:
        return False

    sentinel_map = {
        "__GPL20_ONLY_DOT__": "GPL-2.0 only.",
        "__GPL20_OR_LATER__": "GPL-2.0 or later",
        "__DUAL_MIT_GPL__": "Dual MIT/GPL",
        "__DUAL_BSD_GPL__": "Dual BSD/GPL",
    }

    expect_expr = True
    i = 0
    while i < len(toks):
        t = toks[i]
        if expect_expr:
            if t == "(":
                i += 1
                continue
            if t in (")", "OR", "AND", "WITH"):
                return False
            t_orig = sentinel_map.get(t, t)
            if not _RX_SPDX_LIC_ID.match(t_orig):
                return False
            i += 1
            if i < len(toks) and toks[i] == "WITH":
                if i + 1 >= len(toks) or not _RX_SPDX_EXC_ID.match(toks[i + 1]):
                    return False
                i += 2
            expect_expr = False
        else:
            if t == ")":
                i += 1
                continue
            if t in ("OR", "AND"):
                expect_expr = True
                i += 1
                continue
            return False
    return not expect_expr


def has_valid_spdx(text: str) -> bool:
    for ln in text.splitlines()[:6]:
        m = _RX_SPDX_LINE.search(ln)
        if m and is_valid_spdx_expr(m.group(1)):
            return True
    return False


def _git_show_head_text(root: Path, rev: str, rel: str) -> str | None:
    proc = subprocess.run(
        ["git", "-C", str(root), "show", f"{rev}:{rel}"],
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
    )
    if proc.returncode != 0:
        return None
    return proc.stdout.decode("utf-8", errors="replace")


def _parse_porcelain_z(raw: bytes) -> list[tuple[str, str, str]]:
    """Return list of (status_code, cur_path, orig_path) from `git status --porcelain=v1 -z -uall`."""
    entries: list[tuple[str, str, str]] = []
    tokens = raw.split(b"\x00")
    i = 0
    while i < len(tokens):
        tok = tokens[i]
        i += 1
        if not tok:
            continue
        s = tok.decode("utf-8", errors="surrogateescape")
        if len(s) < 4:
            continue
        xy = s[:2]
        path = s[3:]
        orig = path
        if ("R" in xy or "C" in xy) and i < len(tokens):
            orig = tokens[i].decode("utf-8", errors="surrogateescape")
            i += 1
        entries.append((xy, path, orig))
    return entries


def _parse_name_status_z(raw: bytes) -> list[tuple[str, str, str]]:
    """Return list of (status_letter, cur_path, orig_path) from `git diff --name-status -z`."""
    entries: list[tuple[str, str, str]] = []
    tokens = [t.decode("utf-8", errors="surrogateescape") for t in raw.split(b"\x00") if t]
    i = 0
    while i < len(tokens):
        st = tokens[i]
        i += 1
        if st.startswith(("R", "C")):
            if i + 1 < len(tokens):
                orig = tokens[i]
                cur = tokens[i + 1]
                i += 2
                entries.append((st[0], cur, orig))
        else:
            if i < len(tokens):
                cur = tokens[i]
                i += 1
                entries.append((st[0], cur, cur))
    return entries


def audit_vendor_spdx_changes(
    root: Path,
    errors: list[str],
    stats: dict,
    spdx_base: str | None = None,
) -> None:
    """Enforce SPDX headers on added/modified source files under xring-modules/ & xiaomi-modules/.

    Rules:
      1. Newly added / untracked / copied vendor source files MUST declare a valid
         SPDX-License-Identifier in top 6 lines (accepts GPL-2.0+, GPL-2.0-only,
         BSD-2-Clause, GPL-2.0 WITH Linux-syscall-note, dual OR/AND, etc.).
      2. Modified / renamed vendor source files MUST NOT strip or corrupt an existing
         SPDX-License-Identifier that was present in base/HEAD, and any SPDX line
         present in top 6 lines must be well-formed.
      3. Audits both uncommitted working-tree/staged deltas AND committed deltas in
         `<spdx_base>..HEAD` (defaulting to `HEAD~1..HEAD` when HEAD has a parent).
    """
    if not (root / ".git").exists():
        return

    checked_added: set[str] = set()
    # cur_rel -> list of (base_rev, orig_rel) baselines to verify against
    checked_modified: dict[str, list[tuple[str, str]]] = {}

    def add_mod_base(cur_rel: str, rev: str, orig_rel: str) -> None:
        refs = checked_modified.setdefault(cur_rel, [])
        if (rev, orig_rel) not in refs:
            refs.append((rev, orig_rel))

    # 1. Working-tree & staged deltas relative to HEAD
    st_proc = subprocess.run(
        ["git", "-C", str(root), "status", "--porcelain=v1", "-z", "-uall"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if st_proc.returncode != 0:
        err_msg = st_proc.stderr.decode("utf-8", errors="replace").strip() or f"exit code {st_proc.returncode}"
        errors.append(f"git status failed during vendor SPDX audit ({err_msg})")
    elif st_proc.stdout:
        for xy, cur_rel, orig_rel in _parse_porcelain_z(st_proc.stdout):
            if not is_vendor_source_file(cur_rel):
                continue
            if "D" in xy and xy != "AD":
                continue
            if xy == "??" or "A" in xy or "C" in xy:
                checked_added.add(cur_rel)
            elif "R" in xy and not is_vendor_source_file(orig_rel):
                checked_added.add(cur_rel)
            elif "M" in xy or "R" in xy:
                add_mod_base(cur_rel, "HEAD", orig_rel)

    # 2. Committed deltas relative to spdx_base (or HEAD~1 if HEAD has a parent)
    base_rev = spdx_base
    if base_rev is None:
        p_check = subprocess.run(
            ["git", "-C", str(root), "rev-parse", "--verify", "HEAD~1"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if p_check.returncode == 0:
            base_rev = "HEAD~1"

    if base_rev:
        diff_proc = subprocess.run(
            ["git", "-C", str(root), "diff", "--name-status", "-z", f"{base_rev}..HEAD"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        if diff_proc.returncode != 0:
            err_msg = diff_proc.stderr.decode("utf-8", errors="replace").strip() or f"exit code {diff_proc.returncode}"
            errors.append(f"git diff {base_rev}..HEAD failed during vendor SPDX audit ({err_msg})")
        elif diff_proc.stdout:
            for st_code, cur_rel, orig_rel in _parse_name_status_z(diff_proc.stdout):
                if not is_vendor_source_file(cur_rel):
                    continue
                if st_code in ("A", "C"):
                    checked_added.add(cur_rel)
                elif st_code == "R" and not is_vendor_source_file(orig_rel):
                    checked_added.add(cur_rel)
                elif st_code in ("M", "R"):
                    # Always record base_rev baseline even if worktree also touched cur_rel,
                    # preventing a worktree edit from masking a committed SPDX removal.
                    add_mod_base(cur_rel, base_rev, orig_rel)

    for rel in sorted(checked_added):
        p = root / rel
        if not p.is_file() or p.is_symlink():
            continue
        stats["vendor_spdx_checked"] += 1
        txt = p.read_text(encoding="utf-8", errors="replace")
        if not has_valid_spdx(txt):
            errors.append(
                f"{rel}: new vendor source file missing valid SPDX-License-Identifier in top 6 lines"
            )

    for rel in sorted(checked_modified):
        if rel in checked_added:
            continue
        p = root / rel
        if not p.is_file() or p.is_symlink():
            continue
        stats["vendor_spdx_checked"] += 1
        txt = p.read_text(encoding="utf-8", errors="replace")
        head6 = "\n".join(txt.splitlines()[:6])
        had_spdx = False
        for base_rev_ref, orig_rel in checked_modified[rel]:
            base_txt = _git_show_head_text(root, base_rev_ref, orig_rel)
            if base_txt and has_valid_spdx(base_txt):
                had_spdx = True
                break
        if had_spdx and not has_valid_spdx(txt):
            errors.append(
                f"{rel}: modified vendor source file removed or corrupted existing SPDX-License-Identifier"
            )
        elif "SPDX-License-Identifier:" in head6 and not has_valid_spdx(txt):
            errors.append(
                f"{rel}: modified vendor source file has malformed/empty SPDX-License-Identifier"
            )


def audit_repo(
    root: Path,
    check_dco: bool = False,
    spdx_base: str | None = None,
) -> tuple[int, list[str], dict]:
    root = root.resolve()
    errors: list[str] = []
    stats = {
        "files": 0,
        "symlinks": 0,
        "broken_symlinks": 0,
        "authored_checked": 0,
        "vendor_spdx_checked": 0,
        "dco_commits_checked": 0,
    }

    for dirpath, dirnames, filenames in os.walk(root):
        cur = Path(dirpath)
        is_top = (cur == root)
        dirnames[:] = sorted(
            d for d in dirnames
            if d not in SKIP_ANYWHERE_DIRS and not (is_top and d in SKIP_TOP_DIRS)
        )
        for name in sorted(dirnames) + sorted(filenames):
            p = cur / name
            rel = str(p.relative_to(root))

            if p.is_symlink():
                stats["symlinks"] += 1
                if not p.exists():
                    stats["broken_symlinks"] += 1
                    errors.append(f"{rel}: broken symlink -> {os.readlink(p)}")
                else:
                    try:
                        p.resolve().relative_to(root)
                    except ValueError:
                        errors.append(f"{rel}: symlink escapes repository root -> {os.readlink(p)}")
                continue

            if p.is_dir():
                continue

            stats["files"] += 1
            suffix = p.suffix.lower()
            if suffix in {".dts", ".dtsi"}:
                errors.append(f"{rel}: forbidden device tree source (belongs in xiaomi-dijun-devicetree)")
                continue
            if suffix in BINARY_SUFFIXES:
                errors.append(f"{rel}: forbidden binary artifact ({suffix})")
                continue

            if RX_FIRMWARE_BLOB_NAME.search(p.name) and suffix in {".h", ".c", ".bin", ".fw"}:
                errors.append(f"{rel}: forbidden vendor firmware blob filename")
                continue

            raw = p.read_bytes()
            if b"\x00" in raw:
                errors.append(f"{rel}: contains NUL byte (binary file)")
                continue

            # Reject oversized (>3 MiB) single files that are likely firmware hex arrays
            if len(raw) > 3 * 1024 * 1024:
                errors.append(f"{rel}: exceeds 3 MiB source file limit ({len(raw)} bytes)")
                continue

            authored = is_authored_file(rel)
            is_self_audit = rel == "scripts/check_repo_hygiene.py"

            if authored:
                stats["authored_checked"] += 1
                try:
                    txt = raw.decode("utf-8", errors="strict")
                except UnicodeDecodeError as exc:
                    errors.append(f"{rel}: non-UTF-8 authored file ({exc})")
                    continue

                if "\u00b7" in txt:
                    errors.append(f"{rel}: contains forbidden middle-dot character (U+00B7)")

                if not is_self_audit:
                    m_sec = RX_SECRETS.search(txt)
                    if m_sec:
                        errors.append(f"{rel}: matched forbidden secret/device-ID pattern '{m_sec.group(0)}'")
                    m_hp = RX_HOST_PATH.search(txt)
                    if m_hp:
                        errors.append(f"{rel}: contains hardcoded host path '{m_hp.group(0)}'")

                if suffix in SPDX_REQUIRED_SUFFIXES or p.name in SPDX_REQUIRED_NAMES:
                    if not has_valid_spdx(txt):
                        errors.append(f"{rel}: missing valid SPDX-License-Identifier in top 6 lines")
            else:
                txt = raw.decode("utf-8", errors="replace")
                m_sec = RX_SECRETS.search(txt)
                if m_sec:
                    errors.append(f"{rel}: matched forbidden secret/device-ID pattern '{m_sec.group(0)}'")

    audit_vendor_spdx_changes(root, errors, stats, spdx_base=spdx_base)

    if check_dco:
        proc = subprocess.run(
            ["git", "-C", str(root), "log", "--no-merges", "--format=%H%x1f%B%x1e"],
            capture_output=True,
            text=True,
        )
        if proc.returncode != 0:
            err_msg = proc.stderr.strip() or f"exit code {proc.returncode}"
            errors.append(f"git log failed during --check-dco ({err_msg})")
        elif not proc.stdout.strip():
            errors.append("git repository has zero commits during --check-dco")
        else:
            for rec in proc.stdout.split("\x1e"):
                rec = rec.strip()
                if not rec:
                    continue
                sha, body = rec.split("\x1f", 1)
                stats["dco_commits_checked"] += 1
                if not re.search(r"^Signed-off-by:\s+.+<.+>$", body, re.M):
                    errors.append(f"git commit {sha[:12]}: missing DCO 1.1 Signed-off-by trailer")

    return (0 if not errors else 1), errors, stats


def run_self_test() -> int:
    """Exercise positive and negative vendor-SPDX + DCO hygiene scenarios in an isolated temp git repo."""
    tmp_root = Path(tempfile.mkdtemp(prefix="hygiene_selftest_"))
    try:
        def git(*gargs: str) -> None:
            subprocess.run(
                ["git", "-C", str(tmp_root), *gargs],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )

        git("init", "-q")
        git("config", "user.name", "Test Author")
        git("config", "user.email", "test@example.com")

        # Initial commit: legacy vendor files (one without SPDX, one with GPL-2.0+)
        (tmp_root / "xring-modules/drivers/demo").mkdir(parents=True)
        (tmp_root / "xiaomi-modules/demo").mkdir(parents=True)
        (tmp_root / "xring-modules/drivers/demo/legacy_no_spdx.c").write_text(
            "/* Legacy vendor file without SPDX */\nint x = 1;\n", encoding="utf-8"
        )
        (tmp_root / "xiaomi-modules/demo/upstream_gpl_plus.c").write_text(
            "// SPDX-License-Identifier: GPL-2.0+\nint y = 2;\n", encoding="utf-8"
        )
        git("add", "xring-modules/drivers/demo/legacy_no_spdx.c", "xiaomi-modules/demo/upstream_gpl_plus.c")
        git("commit", "-q", "-m", "init vendor\n\nSigned-off-by: Test Author <test@example.com>")

        # Case 1: Clean baseline passes with --check-dco
        rc, errs, _ = audit_repo(tmp_root, check_dco=True)
        assert rc == 0 and not errs, f"Case 1 failed: {errs}"

        # Case 2: New untracked file in xring-modules WITHOUT SPDX -> MUST FAIL
        new_c = tmp_root / "xring-modules/drivers/demo/new_missing.c"
        new_c.write_text("int bad = 0;\n", encoding="utf-8")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 1 and any("new_missing.c" in e for e in errs), f"Case 2 failed: {errs}"
        new_c.unlink()

        # Case 3: New Kbuild in xiaomi-modules WITHOUT SPDX -> MUST FAIL
        new_kb = tmp_root / "xiaomi-modules/demo/Kbuild"
        new_kb.write_text("obj-m += demo.o\n", encoding="utf-8")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 1 and any("Kbuild" in e for e in errs), f"Case 3 failed: {errs}"

        # Case 4: New Kbuild with empty/malformed SPDX -> MUST FAIL
        new_kb.write_text("# SPDX-License-Identifier:\nobj-m += demo.o\n", encoding="utf-8")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 1 and any("Kbuild" in e for e in errs), f"Case 4 failed: {errs}"

        # Case 5: New files with valid upstream-compatible SPDX (GPL-2.0+, Linux-syscall-note, dual) -> MUST PASS
        new_kb.write_text("# SPDX-License-Identifier: GPL-2.0+\nobj-m += demo.o\n", encoding="utf-8")
        dual_h = tmp_root / "xring-modules/drivers/demo/dual.h"
        dual_h.write_text("/* SPDX-License-Identifier: (GPL-2.0+ OR BSD-3-Clause) */\n", encoding="utf-8")
        sys_h = tmp_root / "xring-modules/drivers/demo/syscall_note.h"
        sys_h.write_text("// SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note\n", encoding="utf-8")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 0 and not errs, f"Case 5 failed: {errs}"
        new_kb.unlink()
        dual_h.unlink()
        sys_h.unlink()

        # Case 6: Modifying legacy vendor file that had no SPDX in HEAD -> MUST PASS
        leg = tmp_root / "xring-modules/drivers/demo/legacy_no_spdx.c"
        leg.write_text("/* Legacy vendor file without SPDX */\nint x = 42;\n", encoding="utf-8")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 0 and not errs, f"Case 6 failed: {errs}"

        # Case 7: Modifying upstream file while preserving GPL-2.0+ -> MUST PASS
        up = tmp_root / "xiaomi-modules/demo/upstream_gpl_plus.c"
        up.write_text("// SPDX-License-Identifier: GPL-2.0+\nint y = 99;\n", encoding="utf-8")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 0 and not errs, f"Case 7 failed: {errs}"

        # Case 8: Modifying upstream file and stripping SPDX -> MUST FAIL
        up.write_text("int y = 99;\n", encoding="utf-8")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 1 and any("upstream_gpl_plus.c" in e for e in errs), f"Case 8 failed: {errs}"
        up.write_text("// SPDX-License-Identifier: GPL-2.0+\nint y = 2;\n", encoding="utf-8")
        leg.write_text("/* Legacy vendor file without SPDX */\nint x = 1;\n", encoding="utf-8")

        # Case 9: Committed new file in HEAD missing SPDX (like #105 clk/Kbuild blind spot) -> MUST FAIL
        clk_kb = tmp_root / "xring-modules/drivers/clk/Kbuild"
        clk_kb.parent.mkdir(parents=True, exist_ok=True)
        clk_kb.write_text("obj-m += xr_ip_freq_trace.o\n", encoding="utf-8")
        git("add", "xring-modules/drivers/clk/Kbuild")
        git("commit", "-q", "-m", "add clk kbuild\n\nSigned-off-by: Test Author <test@example.com>")
        rc, errs, _ = audit_repo(tmp_root, check_dco=True)
        assert rc == 1 and any("clk/Kbuild" in e for e in errs), f"Case 9 failed: {errs}"

        # Fix clk/Kbuild and commit clean baseline for rename tests
        clk_kb.write_text("# SPDX-License-Identifier: GPL-2.0-only\nobj-m += xr_ip_freq_trace.o\n", encoding="utf-8")
        git("add", "xring-modules/drivers/clk/Kbuild")
        git("commit", "-q", "-m", "add spdx to clk kbuild\n\nSigned-off-by: Test Author <test@example.com>")

        # Case 10: Bogus placeholder / malformed / unbalanced SPDX expressions -> MUST FAIL
        bogus = tmp_root / "xring-modules/drivers/demo/bogus.c"
        for bad_hdr in (
            "// SPDX-License-Identifier: TODO\n",
            "// SPDX-License-Identifier: GPL-2.0 OR TODO\n",
            "// SPDX-License-Identifier: MIT FIXME\n",
            "// SPDX-License-Identifier: GPL-TODO\n",
            "// SPDX-License-Identifier: (GPL-2.0-only\n",
            "// SPDX-License-Identifier: BSD-2-Clause trailing garbage\n",
            "// SPDX-License-Identifier: GPL-2.0 WITH TODO\n",
        ):
            bogus.write_text(bad_hdr + "int z = 0;\n", encoding="utf-8")
            rc, errs, _ = audit_repo(tmp_root)
            assert rc == 1 and any("bogus.c" in e for e in errs), f"Case 10 failed on {bad_hdr!r}: {errs}"
        bogus.unlink()

        # Case 11: Staged git mv rename preserving SPDX passes; stripping SPDX fails
        git("mv", "xiaomi-modules/demo/upstream_gpl_plus.c", "xiaomi-modules/demo/renamed_gpl_plus.c")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 0 and not errs, f"Case 11a failed: {errs}"
        ren = tmp_root / "xiaomi-modules/demo/renamed_gpl_plus.c"
        ren.write_text("int y = 2;\n", encoding="utf-8")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 1 and any("renamed_gpl_plus.c" in e for e in errs), f"Case 11b failed: {errs}"
        # Restore rename for subsequent cases
        git("reset", "--hard", "HEAD")

        # Case 12: Committed SPDX strip CANNOT be bypassed by a subsequent working-tree edit
        up = tmp_root / "xiaomi-modules/demo/upstream_gpl_plus.c"
        up.write_text("int y = 100;\n", encoding="utf-8")
        git("add", "xiaomi-modules/demo/upstream_gpl_plus.c")
        git("commit", "-q", "-m", "strip spdx\n\nSigned-off-by: Test Author <test@example.com>")
        up.write_text("int y = 101;\n", encoding="utf-8")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 1 and any("upstream_gpl_plus.c" in e for e in errs), f"Case 12 failed: {errs}"
        # Restore clean commit
        up.write_text("// SPDX-License-Identifier: GPL-2.0+\nint y = 101;\n", encoding="utf-8")
        git("add", "xiaomi-modules/demo/upstream_gpl_plus.c")
        git("commit", "-q", "-m", "restore spdx\n\nSigned-off-by: Test Author <test@example.com>")

        # Case 13: Explicit invalid --spdx-base MUST fail closed (not silently pass)
        rc, errs, _ = audit_repo(tmp_root, spdx_base="nonexistent_ref_xyz")
        assert rc == 1 and any("nonexistent_ref_xyz" in e for e in errs), f"Case 13 failed: {errs}"

        # Case 14: Moving a non-vendor file without SPDX into xring-modules MUST fail
        (tmp_root / "misc").mkdir()
        misc_c = tmp_root / "misc/unlicensed.c"
        misc_c.write_text("int m = 1;\n", encoding="utf-8")
        git("add", "misc/unlicensed.c")
        git("commit", "-q", "-m", "add misc\n\nSigned-off-by: Test Author <test@example.com>")
        git("mv", "misc/unlicensed.c", "xring-modules/drivers/demo/unlicensed.c")
        rc, errs, _ = audit_repo(tmp_root)
        assert rc == 1 and any("unlicensed.c" in e for e in errs), f"Case 14 failed: {errs}"
        git("reset", "--hard", "HEAD")

        # Case 15: Non-git directory graceful fallback (no .git -> still audits files without crashing)
        non_git = Path(tempfile.mkdtemp(prefix="hygiene_nongit_"))
        try:
            (non_git / "scripts").mkdir()
            (non_git / "scripts/ok.py").write_text("#!/usr/bin/env python3\n# SPDX-License-Identifier: GPL-2.0-only\n", encoding="utf-8")
            rc, errs, _ = audit_repo(non_git, check_dco=False)
            assert rc == 0 and not errs, f"Case 15 failed: {errs}"
        finally:
            shutil.rmtree(non_git, ignore_errors=True)

        print("REPO_HYGIENE_SELFTEST_PASS cases=15/15")
        return 0
    finally:
        shutil.rmtree(tmp_root, ignore_errors=True)


def main() -> int:
    ap = argparse.ArgumentParser(description="Audit xiaomi-xring-o1-kernel-modules repository hygiene.")
    ap.add_argument("--root", default=".", help="Repository root path.")
    ap.add_argument("--check-dco", action="store_true", help="Verify DCO 1.1 Signed-off-by on all commits.")
    ap.add_argument("--spdx-base", default=None, help="Optional git revision base for committed vendor SPDX audit.")
    ap.add_argument("--self-test", action="store_true", help="Run built-in positive/negative self-tests.")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    rc, errors, stats = audit_repo(Path(args.root), check_dco=args.check_dco, spdx_base=args.spdx_base)
    if errors:
        for e in errors[:50]:
            print(f"[HYGIENE_FAIL] {e}", file=sys.stderr)
        if len(errors) > 50:
            print(f"[HYGIENE_FAIL] ... and {len(errors) - 50} more errors", file=sys.stderr)
        return 1

    print(
        f"REPO_HYGIENE_PASS files={stats['files']} symlinks={stats['symlinks']} "
        f"broken_symlinks={stats['broken_symlinks']} authored={stats['authored_checked']} "
        f"vendor_spdx={stats['vendor_spdx_checked']} dco_commits={stats['dco_commits_checked']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
