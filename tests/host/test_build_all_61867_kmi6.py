#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0-only
"""Offline regression tests for scripts/build_all_61867_kmi6.py strict modpost and symvers checks."""
from __future__ import annotations

import importlib.util
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

REPO_ROOT = Path(__file__).resolve().parents[2]
BUILDER_PATH = REPO_ROOT / "scripts/build_all_61867_kmi6.py"


def _load_builder():
    spec = importlib.util.spec_from_file_location("build_all_61867_kmi6", str(BUILDER_PATH))
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _nvme_tmp_parent() -> Path:
    for key in ("TMPDIR",):
        raw = os.environ.get(key, "").strip()
        if raw:
            p = Path(raw).expanduser().resolve()
            ps = p.as_posix()
            if ps not in ("/tmp", "/dev/shm") and not ps.startswith(("/tmp/", "/dev/shm/")):
                p.mkdir(parents=True, exist_ok=True)
                return p
    p = Path.home().resolve() / ".cache/uniohos-tmp"
    p.mkdir(parents=True, exist_ok=True)
    return p


class BuildAll61867Kmi6Tests(unittest.TestCase):
    def test_01_strict_modpost_passes_empty_value_not_zero(self) -> None:
        src = BUILDER_PATH.read_text(encoding="utf-8")
        self.assertIn('modpost_warn_flag = "KBUILD_MODPOST_WARN=" if args.strict_modpost else "KBUILD_MODPOST_WARN=1"', src)
        self.assertNotIn("KBUILD_MODPOST_WARN=0", src)
        self.assertIn('base_env.pop("KBUILD_MODPOST_WARN", None)', src)

    def test_02_rx_modpost_undef_detects_warn_and_error(self) -> None:
        mod = _load_builder()
        self.assertIsNotNone(
            mod.RX_MODPOST_UNDEF.search('ERROR: modpost: "kb3_intentional_undefined_sym" [neg_test.ko] undefined!')
        )
        self.assertIsNotNone(
            mod.RX_MODPOST_UNDEF.search('WARNING: modpost: "platform_fg_ic_strict_ops_register" [bq27z561.ko] undefined!')
        )
        self.assertIsNone(
            mod.RX_MODPOST_UNDEF.search("WARNING: modpost: missing MODULE_DESCRIPTION() in xr_pm_comm.o")
        )

    def test_03_parse_symvers_checked_detects_duplicates(self) -> None:
        mod = _load_builder()
        tmp = Path(tempfile.mkdtemp(prefix="test_b61867_", dir=str(_nvme_tmp_parent())))
        try:
            sv = tmp / "Module.symvers"
            sv.write_text(
                "0x11111111\tsym_a\tmod_a\tEXPORT_SYMBOL_GPL\t\n"
                "0x22222222\tsym_b\tmod_b\tEXPORT_SYMBOL\t\n"
                "0x33333333\tsym_a\tmod_c\tEXPORT_SYMBOL_GPL\t\n",
                encoding="utf-8",
            )
            mapping, dups = mod.parse_symvers_checked(sv)
            self.assertEqual(len(mapping), 2)
            self.assertEqual(len(dups), 1)
            self.assertEqual(dups[0]["symbol"], "sym_a")
            self.assertFalse(dups[0]["same_record"])
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_04_vmlinux_collision_check_precedes_filter(self) -> None:
        src = BUILDER_PATH.read_text(encoding="utf-8")
        self.assertIn("vmlinux_collisions.append(col)", src)
        self.assertIn('"kind": "vmlinux_collision"', src)
        self.assertIn('"kind": "cross_unit_duplicate"', src)
        self.assertIn('"kind": "intra_unit_duplicate"', src)


if __name__ == "__main__":
    unittest.main(verbosity=2)
