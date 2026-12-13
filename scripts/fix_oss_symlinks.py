#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Idempotent repair and verification tool for flattened OSS relative symlinks.

Xiaomi's dijun-v-oss export flattened the parent ``android-kernel/`` directory,
leaving 18 broken relative symlinks across VPU headers (12), DPU hardware dirs (5),
and ``graphics/dpu_hw/color/xring_dpu_color.h`` (1). All targets exist inside
this repository and only require stripping one extra ``../`` or ``android-kernel/``.
"""
from __future__ import annotations

import argparse
import os
import shutil
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

SKIP_DIRS = {".git", ".build_tmp", "__pycache__"}


def compute_repaired_target(link_path: Path, raw_target: str, repo_root: Path) -> str | None:
    """Compute a normalized relative symlink target inside repo_root if repairable."""
    candidates: list[str] = []
    if "/android-kernel/" in raw_target:
        candidates.append(raw_target.replace("/android-kernel/", "/", 1))
    if raw_target.startswith("android-kernel/"):
        candidates.append(raw_target[len("android-kernel/"):])
    if raw_target.startswith("../"):
        candidates.append(raw_target[3:])

    parent = link_path.parent
    root_resolved = repo_root.resolve()
    for cand in candidates:
        resolved = (parent / cand).resolve()
        try:
            resolved.relative_to(root_resolved)
        except ValueError:
            continue
        if resolved.exists():
            return cand
    return None


def scan_and_repair(repo_root: Path, apply_changes: bool) -> dict:
    root = repo_root.resolve()
    total_symlinks = 0
    already_valid = 0
    repaired: list[dict] = []
    unresolved: list[dict] = []

    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS)
        cur_dir = Path(dirpath)
        entries = sorted(dirnames) + sorted(filenames)
        for name in entries:
            p = cur_dir / name
            if not p.is_symlink():
                continue
            total_symlinks += 1
            raw_target = os.readlink(p)
            rel = str(p.relative_to(root))
            if p.exists():
                already_valid += 1
                continue
            fixed = compute_repaired_target(p, raw_target, root)
            if fixed is None:
                unresolved.append({"path": rel, "target": raw_target})
                continue
            if apply_changes:
                p.unlink()
                p.symlink_to(fixed)
            repaired.append({"path": rel, "old": raw_target, "new": fixed})

    return {
        "total_symlinks": total_symlinks,
        "already_valid": already_valid,
        "repaired": repaired,
        "unresolved": unresolved,
    }


def run_self_test() -> int:
    """Verify repair, idempotency, and unresolved-link rejection in a scratch dir."""
    scratch_base = Path.cwd() / ".build_tmp"
    scratch_base.mkdir(parents=True, exist_ok=True)
    tmp_dir = Path(tempfile.mkdtemp(prefix="symlink_selftest_", dir=scratch_base))
    try:
        (tmp_dir / "platform/O1/vpu/vdec").mkdir(parents=True)
        (tmp_dir / "platform/O1/vpu/vdec/hantrodec.h").write_text("/* ok */\n", encoding="utf-8")
        (tmp_dir / "graphics/dpu_hw/color").mkdir(parents=True)
        (tmp_dir / "xring-uapi/display").mkdir(parents=True)
        (tmp_dir / "xring-uapi/display/xring_dpu_color.h").write_text("/* ok */\n", encoding="utf-8")
        (tmp_dir / "xring-modules/drivers/video/vdec").mkdir(parents=True)
        (tmp_dir / "xring-modules/drivers/display/dpu/hw").mkdir(parents=True)

        (tmp_dir / "xring-modules/drivers/video/vdec/hantrodec.h").symlink_to(
            "../../../../../platform/O1/vpu/vdec/hantrodec.h"
        )
        (tmp_dir / "xring-modules/drivers/display/dpu/hw/color").symlink_to(
            "../../../../../../graphics/dpu_hw/color"
        )
        (tmp_dir / "graphics/dpu_hw/color/xring_dpu_color.h").symlink_to(
            "../../../android-kernel/xring-uapi/display/xring_dpu_color.h"
        )

        # Pass 1: apply repair
        r1 = scan_and_repair(tmp_dir, apply_changes=True)
        assert len(r1["repaired"]) == 3, f"expected 3 repaired, got {r1}"
        assert len(r1["unresolved"]) == 0, f"unexpected unresolved: {r1}"

        # Pass 2: verify strict idempotency
        r2 = scan_and_repair(tmp_dir, apply_changes=True)
        assert len(r2["repaired"]) == 0 and r2["already_valid"] == 3 and len(r2["unresolved"]) == 0, f"not idempotent: {r2}"

        # Pass 3: verify genuinely missing target is flagged unresolved (fail-closed)
        (tmp_dir / "xring-modules/drivers/video/vdec/missing.h").symlink_to("../../../../../nonexistent.h")
        r3 = scan_and_repair(tmp_dir, apply_changes=False)
        assert len(r3["unresolved"]) == 1, f"expected 1 unresolved, got {r3}"

        print("SYMLINK_TOOL_SELFTEST_PASS cases=3 idempotent=true fail_closed=true")
        return 0
    finally:
        shutil.rmtree(tmp_dir)


def main() -> int:
    ap = argparse.ArgumentParser(description="Fix or verify flattened OSS relative symlinks.")
    ap.add_argument("--root", default=".", help="Repository root directory.")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--apply", action="store_true", help="Repair broken symlinks in place.")
    mode.add_argument("--check", action="store_true", help="Fail if any broken symlink exists.")
    mode.add_argument("--self-test", action="store_true", help="Run self-tests for repair and idempotency.")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    res = scan_and_repair(Path(args.root), apply_changes=args.apply)
    if args.apply:
        for item in res["repaired"]:
            print(f"[FIXED] {item['path']}: {item['old']} -> {item['new']}")
        for item in res["unresolved"]:
            print(f"[UNRESOLVED] {item['path']} -> {item['target']}", file=sys.stderr)
        print(
            f"SYMLINK_REPAIR_SUMMARY total={res['total_symlinks']} "
            f"already_valid={res['already_valid']} repaired={len(res['repaired'])} "
            f"unresolved={len(res['unresolved'])}"
        )
        return 0 if not res["unresolved"] else 1

    broken_cnt = len(res["repaired"]) + len(res["unresolved"])
    if broken_cnt:
        for item in res["repaired"]:
            print(f"[BROKEN_REPAIRABLE] {item['path']} -> {item['old']}", file=sys.stderr)
        for item in res["unresolved"]:
            print(f"[BROKEN_UNRESOLVED] {item['path']} -> {item['target']}", file=sys.stderr)
        return 1

    print(f"SYMLINK_CHECK_PASS total={res['total_symlinks']} valid={res['already_valid']} broken=0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
