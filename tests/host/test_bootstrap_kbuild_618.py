#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Host regression tests for bootstrap_kbuild_618.py parameterization and wireless Kconfig guard."""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPTS_DIR = REPO_ROOT / "scripts"
BOOTSTRAP_PY = SCRIPTS_DIR / "bootstrap_kbuild_618.py"
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import bootstrap_kbuild_618 as bk  # noqa: E402


def _scratch_base() -> Path:
    env_dir = os.environ.get("KMOD_TEST_SCRATCH")
    if env_dir:
        p = Path(env_dir).resolve()
    else:
        p = REPO_ROOT / ".build_tmp/test_bootstrap_kbuild"
    p.mkdir(parents=True, exist_ok=True)
    return p


def _valid_dotconfig(cfg80211: str = "m", testmode: str = "y", wext: str = "n") -> str:
    lines = [
        f"CONFIG_CFG80211={cfg80211}" if cfg80211 != "n" else "# CONFIG_CFG80211 is not set",
        f"CONFIG_NL80211_TESTMODE={testmode}" if testmode != "n" else "# CONFIG_NL80211_TESTMODE is not set",
        "CONFIG_CFG80211_CERTIFICATION_ONUS=y",
        "CONFIG_CFG80211_REQUIRE_SIGNED_REGDB=y",
        "CONFIG_CFG80211_USE_KERNEL_REGDB_KEYS=y",
        "CONFIG_CFG80211_REG_CELLULAR_HINTS=y",
        "CONFIG_CFG80211_DEFAULT_PS=y",
        "CONFIG_CFG80211_CRDA_SUPPORT=y",
        "# CONFIG_CFG80211_DEBUGFS is not set",
        "CONFIG_CFG80211_WEXT=y" if wext == "y" else "# CONFIG_CFG80211_WEXT is not set",
        "# CONFIG_CFG80211_KUNIT_TEST is not set",
        "# CONFIG_MAC80211 is not set",
    ]
    return "\n".join(lines) + "\n"


class BootstrapKbuild618Test(unittest.TestCase):
    def setUp(self) -> None:
        base = _scratch_base()
        self.work = base / f"case_{self._testMethodName}"
        if self.work.exists():
            shutil.rmtree(self.work)
        self.work.mkdir(parents=True, exist_ok=True)

    def tearDown(self) -> None:
        if self.work.exists():
            shutil.rmtree(self.work)
        parent = self.work.parent
        if parent.exists() and not any(parent.iterdir()):
            parent.rmdir()
        btmp = REPO_ROOT / ".build_tmp"
        if btmp.exists() and not any(btmp.iterdir()):
            btmp.rmdir()

    def test_default_61832_backward_compatible_config(self) -> None:
        proc = subprocess.run(
            [
                sys.executable, "-B", str(BOOTSTRAP_PY),
                "--ksrc", str(self.work / "ksrc"),
                "--clang-bin", str(self.work / "clang/bin"),
                "--print-config",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        )
        doc = json.loads(proc.stdout)
        self.assertEqual(doc["baseline"], "6.18.32-4k")
        self.assertEqual(doc["kernel_version"], "6.18.32")
        self.assertEqual(doc["kmi_generation"], 0)
        self.assertEqual(doc["localversion"], "-4k")
        self.assertEqual(doc["krelease"], "6.18.32-4k")
        self.assertEqual(doc["required_wireless_kconfig"]["CONFIG_CFG80211"], "m")
        self.assertEqual(doc["required_wireless_kconfig"]["CONFIG_NL80211_TESTMODE"], "y")

    def test_618_lts_parameterized_aliases_and_clang_root(self) -> None:
        clang_root = self.work / "llvm"
        (clang_root / "bin").mkdir(parents=True, exist_ok=True)
        proc = subprocess.run(
            [
                sys.executable, "-B", str(BOOTSTRAP_PY),
                "--baseline", "6.18-lts",
                "--kernel-src", str(self.work / "aosp-6.18-lts"),
                "--clang-dir", str(clang_root),
                "--print-config",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        )
        doc = json.loads(proc.stdout)
        self.assertEqual(doc["baseline"], "6.18-lts")
        self.assertEqual(doc["kernel_version"], "6.18.67")
        self.assertEqual(doc["kmi_generation"], 6)
        self.assertEqual(doc["clang_tag_expected"], "llvm")
        self.assertEqual(doc["krelease"], "6.18.67-4k")
        self.assertEqual(Path(doc["clang_bin"]).name, "bin")

    def test_reject_tmp_and_dev_shm_workdir(self) -> None:
        for bad_dir in ("/tmp/bad_kbuild_work", "/dev/shm/bad_kbuild_work"):
            proc = subprocess.run(
                [sys.executable, "-B", str(BOOTSTRAP_PY), "--work-dir", bad_dir, "--print-config"],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                check=False,
            )
            self.assertNotEqual(proc.returncode, 0, bad_dir)

    def test_wireless_kconfig_guard_positive_and_negative(self) -> None:
        cfg_ok = self.work / ".config"
        auto_ok = self.work / "auto.conf"
        cfg_ok.write_text(_valid_dotconfig(), encoding="utf-8")
        auto_ok.write_text("CONFIG_CFG80211=m\nCONFIG_NL80211_TESTMODE=y\n", encoding="utf-8")
        res = bk.verify_wireless_kconfig(cfg_ok, auto_ok)
        self.assertEqual(res["CONFIG_CFG80211"], "m")
        self.assertEqual(res["CONFIG_NL80211_TESTMODE"], "y")

        # Negative 1: NL80211_TESTMODE unset (triggers 0x10 B wiphy ABI shift)
        cfg_bad_tm = self.work / "bad_tm.config"
        cfg_bad_tm.write_text(_valid_dotconfig(testmode="n"), encoding="utf-8")
        with self.assertRaises(ValueError) as ctx1:
            bk.verify_wireless_kconfig(cfg_bad_tm)
        self.assertIn("CONFIG_NL80211_TESTMODE", str(ctx1.exception))

        # Negative 2: CFG80211=y instead of m
        cfg_bad_mod = self.work / "bad_mod.config"
        cfg_bad_mod.write_text(_valid_dotconfig(cfg80211="y"), encoding="utf-8")
        with self.assertRaises(ValueError) as ctx2:
            bk.verify_wireless_kconfig(cfg_bad_mod)
        self.assertIn("CONFIG_CFG80211=y", str(ctx2.exception))

        # Negative 3: forbidden CFG80211_WEXT=y
        cfg_bad_wext = self.work / "bad_wext.config"
        cfg_bad_wext.write_text(_valid_dotconfig(wext="y"), encoding="utf-8")
        with self.assertRaises(ValueError) as ctx3:
            bk.verify_wireless_kconfig(cfg_bad_wext)
        self.assertIn("CONFIG_CFG80211_WEXT=y", str(ctx3.exception))

        # Negative 4: auto.conf drift even when .config looks good
        auto_bad = self.work / "bad_auto.conf"
        auto_bad.write_text("CONFIG_CFG80211=m\n", encoding="utf-8")
        with self.assertRaises(ValueError) as ctx4:
            bk.verify_wireless_kconfig(cfg_ok, auto_bad)
        self.assertIn("auto.conf:CONFIG_NL80211_TESTMODE", str(ctx4.exception))

    def test_end_to_end_mocked_kbuild_fresh_and_tampered_cache_fail_closed(self) -> None:
        # Prepare mock repo layout and fake ksrc/clang/make tools under NVMe work dir
        mock_repo = self.work / "repo"
        for d in ("xiaomi-modules", "xring-modules", "platform/O1", "kernel-patches/6.18.32", "hwid"):
            (mock_repo / d).mkdir(parents=True, exist_ok=True)
        ksrc = self.work / "ksrc_61867"
        (ksrc / "scripts").mkdir(parents=True, exist_ok=True)
        (ksrc / "scripts/config").write_text(
            "#!/usr/bin/env python3\n"
            "import sys\n"
            "from pathlib import Path\n"
            "argv = sys.argv[1:]\n"
            "assert argv[0] == '--file'\n"
            "p = Path(argv[1])\n"
            "cfg = {}\n"
            "for ln in p.read_text().splitlines():\n"
            "    if '=' in ln and not ln.startswith('#'):\n"
            "        k, v = ln.split('=', 1)\n"
            "        cfg[k] = v\n"
            "i = 2\n"
            "while i < len(argv):\n"
            "    op, sym = argv[i], argv[i + 1]\n"
            "    key = f'CONFIG_{sym}'\n"
            "    if op == '--set-str':\n"
            "        cfg[key] = f'\"{argv[i + 2]}\"'\n"
            "        i += 3\n"
            "    elif op == '--module':\n"
            "        cfg[key] = 'm'\n"
            "        i += 2\n"
            "    elif op == '--enable':\n"
            "        cfg[key] = 'y'\n"
            "        i += 2\n"
            "    elif op == '--disable':\n"
            "        cfg[key] = 'n'\n"
            "        i += 2\n"
            "    else:\n"
            "        raise SystemExit(2)\n"
            "out = [f'# {k} is not set' if v == 'n' else f'{k}={v}' for k, v in cfg.items()]\n"
            "p.write_text('\\n'.join(out) + '\\n')\n",
            encoding="utf-8",
        )
        (ksrc / "scripts/config").chmod(0o755)

        fake_bin = self.work / "fake_bin"
        (fake_bin).mkdir(parents=True, exist_ok=True)
        (fake_bin / "make").write_text(
            "#!/usr/bin/env python3\n"
            "import os, sys\n"
            "from pathlib import Path\n"
            "o_dir = None\n"
            "for a in sys.argv[1:]:\n"
            "    if a.startswith('O='):\n"
            "        o_dir = Path(a[2:])\n"
            "assert o_dir is not None\n"
            "krel = os.environ.get('MOCK_KREL', '6.18.67-4k')\n"
            "if 'modules_prepare' in sys.argv:\n"
            "    (o_dir / 'include/generated').mkdir(parents=True, exist_ok=True)\n"
            "    (o_dir / 'include/config').mkdir(parents=True, exist_ok=True)\n"
            "    (o_dir / 'include/generated/utsrelease.h').write_text(f'#define UTS_RELEASE \"{krel}\"\\n')\n"
            "    cfg_txt = (o_dir / '.config').read_text()\n"
            "    auto = [ln for ln in cfg_txt.splitlines() if ln and not ln.startswith('#')]\n"
            "    (o_dir / 'include/config/auto.conf').write_text('\\n'.join(auto) + '\\n')\n",
            encoding="utf-8",
        )
        (fake_bin / "make").chmod(0o755)
        for tool in ("clang", "ld.lld"):
            t = fake_bin / tool
            t.write_text("#!/usr/bin/env sh\nexit 0\n", encoding="utf-8")
            t.chmod(0o755)

        base_cfg = self.work / "base.config"
        base_cfg.write_text("# base\nCONFIG_ARM64=y\n", encoding="utf-8")
        wl = self.work / "wl.txt"
        wl.write_text("module_layout\n", encoding="utf-8")
        symvers = self.work / "vmlinux.symvers"
        symvers.write_text("0x12345678\tmodule_layout\tvmlinux\tEXPORT_SYMBOL_GPL\t\n", encoding="utf-8")
        ws = self.work / "ws"

        env = dict(os.environ)
        env["MOCK_KREL"] = "6.18.67-4k"
        proc = subprocess.run(
            [
                sys.executable, "-B", str(BOOTSTRAP_PY),
                "--repo-root", str(mock_repo),
                "--baseline", "6.18-lts",
                "--kernel-src", str(ksrc),
                "--clang-dir", str(fake_bin),
                "--base-config", str(base_cfg),
                "--ksym-whitelist", str(wl),
                "--vmlinux-symvers", str(symvers),
                "--work-dir", str(ws),
                "--fresh",
            ],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        )
        self.assertIn("KBUILD_618_READY baseline=6.18-lts", proc.stdout)
        kout_cfg = ws / "kbuild_618_o/.config"
        self.assertIn("CONFIG_CFG80211=m", kout_cfg.read_text(encoding="utf-8"))
        self.assertIn("CONFIG_NL80211_TESTMODE=y", kout_cfg.read_text(encoding="utf-8"))

        # Cached reuse must pass when untouched
        proc_reuse = subprocess.run(
            [
                sys.executable, "-B", str(BOOTSTRAP_PY),
                "--repo-root", str(mock_repo),
                "--baseline", "6.18-lts",
                "--kernel-src", str(ksrc),
                "--clang-dir", str(fake_bin),
                "--base-config", str(base_cfg),
                "--ksym-whitelist", str(wl),
                "--vmlinux-symvers", str(symvers),
                "--work-dir", str(ws),
            ],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        )
        self.assertIn("KBUILD_618_READY baseline=6.18-lts", proc_reuse.stdout)

        # Tampering NL80211_TESTMODE in cached kout must FAIL CLOSED on reuse
        tampered = kout_cfg.read_text(encoding="utf-8").replace(
            "CONFIG_NL80211_TESTMODE=y", "# CONFIG_NL80211_TESTMODE is not set"
        )
        kout_cfg.write_text(tampered, encoding="utf-8")
        proc_bad = subprocess.run(
            [
                sys.executable, "-B", str(BOOTSTRAP_PY),
                "--repo-root", str(mock_repo),
                "--baseline", "6.18-lts",
                "--kernel-src", str(ksrc),
                "--clang-dir", str(fake_bin),
                "--base-config", str(base_cfg),
                "--ksym-whitelist", str(wl),
                "--vmlinux-symvers", str(symvers),
                "--work-dir", str(ws),
            ],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
        self.assertNotEqual(proc_bad.returncode, 0)
        self.assertIn("CONFIG_NL80211_TESTMODE", proc_bad.stderr)


if __name__ == "__main__":
    unittest.main()
