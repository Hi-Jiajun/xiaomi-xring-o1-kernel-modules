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
from unittest import mock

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
    p = Path.home().resolve() / ".cache/paeonia-tmp"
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

    def test_05_vendor_autoconf_macros_and_exclusions(self) -> None:
        mod = _load_builder()
        tmp = Path(tempfile.mkdtemp(prefix="test_vac61867_", dir=str(_nvme_tmp_parent())))
        try:
            ac_path = mod.make_vendor_autoconf(REPO_ROOT, tmp / "vendor_autoconf.h")
            txt = ac_path.read_text(encoding="utf-8")
            for must_have in (
                "#define CONFIG_XRING_ARM_FFA_TRANSPORT_MODULE 1",
                "#define CONFIG_XRING_RSP_MODULE 1",
                "#define CONFIG_XRING_DOZE_MODULE 1",
                "#define CONFIG_XRING_NEED_CHANGE_MAPPING 1",
                "#define CONFIG_XRING_MITEE_MEMORY_MONITOR 1",
                "#define CONFIG_MIEV_MODULE 1",
                "#define CONFIG_XRING_SYS_FLOWCTRL_MODULE 1",
                "#define CONFIG_XRING_PERF_ACTUATOR_MODULE 1",
            ):
                self.assertIn(must_have, txt)
            for must_exclude in (
                "CONFIG_XRING_HWLOCK",
                "CONFIG_XRING_GPIO_DEBUG",
                "CONFIG_MTK_DEVLINK",
                "CONFIG_MTK_DEVLINK_LOGDUMP_SUPPORT",
                "CONFIG_XRING_TRACE_HOOK",
                "CONFIG_XRING_KMOD_PROTECT",
                "CONFIG_CFG80211",
                "CONFIG_MAC80211",
            ):
                self.assertNotIn(must_exclude, txt)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_06_vendor_autoconf_wired_to_k4_and_batch_runners(self) -> None:
        mod = _load_builder()
        src = BUILDER_PATH.read_text(encoding="utf-8")
        self.assertEqual(mod.VENDOR_AC_BATCH_GROUPS, frozenset({"B3A", "B3B", "B2", "B3C"}))
        self.assertIn("b1_xr_doze", mod.VENDOR_AC_B1_UNITS)
        self.assertNotIn("b1_mali_kbase", mod.VENDOR_AC_B1_UNITS)
        self.assertIn("xr_cpuidle", mod.VENDOR_AC_K3_EXCLUDE_UNITS)
        self.assertNotIn("-include {vendor_ac}", src)
        self.assertGreaterEqual(src.count("-imacros {vendor_ac}"), 5)

    def test_07_mitee_disasm_gate_positive_and_negative_stub(self) -> None:
        mod = _load_builder()
        good_reg = (
            "000000000000f550 <mitee_ffa_register>:\n"
            "    f574: 94000000 bl 0xf574 <mitee_ffa_register+0x24>\n"
            "        000000000000f574: R_AARCH64_CALL26 ffa_driver_register\n"
            "    f578: d65f0bff retaa\n"
        )
        good_unreg = (
            "000000000000f588 <mitee_ffa_unregister>:\n"
            "    f5ac: 94000000 bl 0xf5ac <mitee_ffa_unregister+0x24>\n"
            "        000000000000f5ac: R_AARCH64_CALL26 ffa_driver_unregister\n"
            "    f5b0: d65f0bff retaa\n"
        )
        self.assertEqual(mod.verify_mitee_ffa_disasm(good_reg, good_unreg), [])

        # Exact KB-4 silicon failure stub: mov w0, #-0x5f without ffa_driver_register
        bad_reg = (
            "000000000000f550 <mitee_ffa_register>:\n"
            "    f574: 94000000 bl 0xf574 <mitee_ffa_register+0x24>\n"
            "    f578: 12800bc0 mov w0, #-0x5f // =-95\n"
            "    f580: d65f0bff retaa\n"
        )
        bad_unreg = (
            "000000000000f588 <mitee_ffa_unregister>:\n"
            "    f5ac: 94000000 bl 0xf5ac <mitee_ffa_unregister+0x24>\n"
            "    f5b4: d65f0bff retaa\n"
        )
        errs = mod.verify_mitee_ffa_disasm(bad_reg, bad_unreg)
        self.assertEqual(len(errs), 3)
        self.assertTrue(any("ffa_driver_register" in e for e in errs))
        self.assertTrue(any("#-0x5f" in e for e in errs))
        self.assertTrue(any("ffa_driver_unregister" in e for e in errs))

        # Tail-call R_AARCH64_JUMP26 must also be accepted
        good_jump_reg = (
            "000000000000f550 <mitee_ffa_register>:\n"
            "    f574: 14000000 b 0xf574 <mitee_ffa_register+0x24>\n"
            "        000000000000f574: R_AARCH64_JUMP26 ffa_driver_register\n"
        )
        good_jump_unreg = (
            "000000000000f588 <mitee_ffa_unregister>:\n"
            "    f5ac: 14000000 b 0xf5ac <mitee_ffa_unregister+0x24>\n"
            "        000000000000f5ac: R_AARCH64_JUMP26 ffa_driver_unregister\n"
        )
        self.assertEqual(mod.verify_mitee_ffa_disasm(good_jump_reg, good_jump_unreg), [])

        # Plain string / non-call relocation / prefix-only symbol name must be rejected
        false_pos_reg = (
            "000000000000f550 <mitee_ffa_register>:\n"
            "    f560: 90000000 adrp x0, 0xf000 // ffa_driver_register\n"
            "        000000000000f560: R_AARCH64_ADR_PREL_PG_HI21 ffa_driver_register\n"
            "        000000000000f574: R_AARCH64_CALL26 ffa_driver_register_stub\n"
        )
        false_pos_unreg = (
            "000000000000f588 <mitee_ffa_unregister>:\n"
            "    f590: // ffa_driver_unregister\n"
            "        000000000000f590: R_AARCH64_ADR_PREL_PG_HI21 ffa_driver_unregister\n"
        )
        fp_errs = mod.verify_mitee_ffa_disasm(false_pos_reg, false_pos_unreg)
        self.assertEqual(len(fp_errs), 2)
        self.assertTrue(any("R_AARCH64_CALL26/JUMP26 ffa_driver_register" in e for e in fp_errs))
        self.assertTrue(any("R_AARCH64_CALL26/JUMP26 ffa_driver_unregister" in e for e in fp_errs))

    def test_08_xr_mem_s1_disasm_gate_positive_and_negative(self) -> None:
        mod = _load_builder()
        good_sga = (
            "0000000000001200 <sga_change_page_prot>:\n"
            "    1220: 94000000 bl 0x1220\n"
            "        0000000000001220: R_AARCH64_CALL26 xring_change_secpage_range\n"
        )
        good_sga_jump = (
            "0000000000001200 <sga_change_page_prot>:\n"
            "    1220: 14000000 b 0x1220\n"
            "        0000000000001220: R_AARCH64_JUMP26 xring_change_secpage_range\n"
        )
        bad_sga = (
            "0000000000001200 <sga_change_page_prot>:\n"
            "    1220: 2a1f03e0 mov w0, wzr\n"
            "    1224: d65f0bff retaa\n"
        )
        false_pos_sga = (
            "0000000000001200 <sga_change_page_prot>:\n"
            "    1220: 90000000 adrp x0, 0x1000 // xring_change_secpage_range\n"
            "        0000000000001220: R_AARCH64_ADR_PREL_PG_HI21 xring_change_secpage_range\n"
        )
        self.assertEqual(mod.verify_xr_mem_s1_disasm(good_sga), [])
        self.assertEqual(mod.verify_xr_mem_s1_disasm(good_sga_jump), [])
        errs = mod.verify_xr_mem_s1_disasm(bad_sga)
        self.assertEqual(len(errs), 1)
        self.assertIn("xring_change_secpage_range", errs[0])
        fp_errs = mod.verify_xr_mem_s1_disasm(false_pos_sga)
        self.assertEqual(len(fp_errs), 1)
        self.assertIn("R_AARCH64_CALL26/JUMP26 xring_change_secpage_range", fp_errs[0])

    def test_09_rodata_stub_marker_scanner_catches_injected_stubs(self) -> None:
        mod = _load_builder()
        tmp = Path(tempfile.mkdtemp(prefix="test_rodata61867_", dir=str(_nvme_tmp_parent())))
        try:
            ko_ok = tmp / "xr-pmic-spmi.ko"
            ko_bad_xsp = tmp / "xr-clk.ko"
            ko_bad_trng = tmp / "xring_trng.ko"
            ko_ok.write_bytes(b"\x7fELFclean_module_payload\x00")
            self.assertEqual(mod.scan_ko_stub_markers({"xr-pmic-spmi.ko": ko_ok}), [])

            ko_bad_xsp.write_bytes(b"\x7fELF\x00xrsp_ffa_direct_message not implement, failing closed (-EOPNOTSUPP)\n\x00")
            ko_bad_trng.write_bytes(b"\x7fELF\x00crypto: CONFIG_XRING_RSP disabled, failing closed\n\x00")
            hits = mod.scan_ko_stub_markers({
                "xr-pmic-spmi.ko": ko_ok,
                "xr-clk.ko": ko_bad_xsp,
                "xring_trng.ko": ko_bad_trng,
            })
            self.assertEqual(len(hits), 2)
            self.assertEqual({h["module"] for h in hits}, {"xr-clk.ko", "xring_trng.ko"})
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_10_check_non_stub_gate_end_to_end_positive_and_negative(self) -> None:
        mod = _load_builder()
        tmp = Path(tempfile.mkdtemp(prefix="test_gate61867_", dir=str(_nvme_tmp_parent())))
        try:
            all_names = (
                set(mod.NON_STUB_REQUIRED_DEPS.keys())
                | set(mod.NON_STUB_FORBIDDEN_DEPS.keys())
                | set(mod.NON_STUB_XRSP_CALLERS)
            )
            for kn in sorted(all_names):
                (tmp / kn).write_bytes(b"\x7fELFok\x00")

            good_deps_map = {
                "mitee.ko": "xr_ffa-module,miev,xr_dfx",
                "xr-pmic-spmi.ko": "xrsp_driver",
                "xr-clk.ko": "xrsp_driver,xr_doze,xr-pmic-spmi,xr_vote_mng",
                "xr_regulator.ko": "xrsp_driver,flowctrl,xr_vote_mng,xr_timestamp",
                "xr_ip_reset.ko": "xrsp_driver",
                "xr_mem_s1.ko": "xring_smmu,mitee,miev",
                "pinctrl-xr.ko": "xrsp_driver",
                "xring_trng.ko": "xrsp_driver",
                "xr_ddr.ko": "perf-actuator,xr-clk,xr_vote_mng,securelib",
                "xr_bootup_track_stage2.ko": "miev,xr_timestamp",
                "xr_spi_mmio.ko": "",
            }

            def make_fake_check_output(deps_override: dict[str, str], mitee_stub: bool = False):
                def _fake(cmd, **kwargs):
                    exe = Path(cmd[0]).name
                    ko_name = Path(cmd[-1]).name
                    if exe == "modinfo":
                        return deps_override[ko_name] + "\n"
                    if exe == "llvm-objdump":
                        sym_arg = cmd[2]
                        if "mitee_ffa_register" in sym_arg:
                            return (
                                "mov w0, #-0x5f\n"
                                if mitee_stub
                                else "        000000000000fb78:  R_AARCH64_CALL26\tffa_driver_register\n"
                            )
                        if "mitee_ffa_unregister" in sym_arg:
                            return (
                                "retaa\n"
                                if mitee_stub
                                else "        000000000000fbb8:  R_AARCH64_CALL26\tffa_driver_unregister\n"
                            )
                        if "sga_change_page_prot" in sym_arg:
                            return "        0000000000007998:  R_AARCH64_CALL26\txring_change_secpage_range\n"
                    if exe == "llvm-nm":
                        return "                 U xrsp_ffa_direct_message\n"
                    raise AssertionError(f"Unexpected cmd: {cmd}")
                return _fake

            with mock.patch.object(mod.subprocess, "check_output", side_effect=make_fake_check_output(good_deps_map)):
                ok_res = mod.check_non_stub_disasm_and_parity(tmp, Path("/fake/clang/bin"), require_all_targets=True)
            self.assertEqual(ok_res["status"], "PASS")
            self.assertFalse(ok_res["skipped"])
            self.assertTrue(ok_res["passed"], ok_res["errors"])
            self.assertEqual(ok_res["stub_marker_hits_count"], 0)

            # Negative case: inject mitee stub + missing xr_ffa-module + spi hwspinlock inversion + rodata marker
            bad_deps = dict(good_deps_map)
            bad_deps["mitee.ko"] = "xr_dfx"
            bad_deps["xr_spi_mmio.ko"] = "xr_hwspinlock"
            (tmp / "xr-pmic-spmi.ko").write_bytes(b"\x7fELFfailing closed (-EOPNOTSUPP)\x00")
            with mock.patch.object(mod.subprocess, "check_output", side_effect=make_fake_check_output(bad_deps, mitee_stub=True)):
                bad_res = mod.check_non_stub_disasm_and_parity(tmp, Path("/fake/clang/bin"), require_all_targets=True)
            self.assertEqual(bad_res["status"], "FAIL")
            self.assertFalse(bad_res["skipped"])
            self.assertFalse(bad_res["passed"])
            self.assertEqual(bad_res["stub_marker_hits_count"], 1)
            err_blob = "\n".join(bad_res["errors"])
            self.assertIn("mitee.ko missing required depends", err_blob)
            self.assertIn("xr_spi_mmio.ko contains forbidden dependency inversion", err_blob)
            self.assertIn("#-0x5f", err_blob)
            self.assertIn("failing closed (-EOPNOTSUPP)", err_blob)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_11_skip_non_stub_gate_marks_skipped_not_passed(self) -> None:
        mod = _load_builder()
        skipped = mod.make_skipped_non_stub_gate()
        self.assertEqual(skipped["status"], "SKIPPED")
        self.assertTrue(skipped["skipped"])
        self.assertIsNone(skipped["passed"])
        self.assertEqual(skipped["errors"], [])
        src = BUILDER_PATH.read_text(encoding="utf-8")
        self.assertIn('"non_stub_gate_status": non_stub_gate["status"]', src)
        self.assertIn('"non_stub_gate_passed": None if args.skip_non_stub_gate else bool(non_stub_gate["passed"])', src)
        self.assertNotIn('{"skipped": True, "passed": True', src)


if __name__ == "__main__":
    unittest.main(verbosity=2)
