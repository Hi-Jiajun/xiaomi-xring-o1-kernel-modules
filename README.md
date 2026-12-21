**English** | [简体中文](README.zh-CN.md)

# xiaomi-xring-o1-kernel-modules

[![CI](https://github.com/Hi-Jiajun/xiaomi-xring-o1-kernel-modules/actions/workflows/ci-offline-gates.yml/badge.svg)](https://github.com/Hi-Jiajun/xiaomi-xring-o1-kernel-modules/actions/workflows/ci-offline-gates.yml) [![Latest Release](https://img.shields.io/github/v/release/Hi-Jiajun/xiaomi-xring-o1-kernel-modules?include_prereleases&label=Release)](https://github.com/Hi-Jiajun/xiaomi-xring-o1-kernel-modules/releases) [![License: GPL-2.0-only](https://img.shields.io/badge/License-GPL--2.0--only-23644C)](LICENSE) [![Docs Portal](https://img.shields.io/badge/Docs-PaeoniaOS_Portal-D62846)](https://paeoniaos.github.io/docs/devices/xiaomi-dijun)

> **Official Documentation**: [Xiaomi 15S Pro (`dijun` / `XRING O1`) Hardware Track — PaeoniaOS Docs Portal](https://paeoniaos.github.io/docs/devices/xiaomi-dijun)  
> **Zero Standalone Binary Payloads**: Source-only Linux kernel driver modules, zero-KMI-drift patches, and offline verification gates with zero standalone binary firmware files (`.ko`/`.bin`/`.img`/`.ta`); retains only `MiCode` upstream `GPL-2.0` MCU firmware C hex-array headers verified in [`THIRD_PARTY_PROVENANCE.md`](THIRD_PARTY_PROVENANCE.md).

OS-neutral Linux kernel driver modules (with zero standalone binary blobs), zero-KMI-drift kernel patches, and 4-layer offline verification infrastructure for the Xiaomi XRING O1 SoC platform (`dijun` / `violin`, ARMv9.2-A `Cortex-A520` / `Cortex-A725` / `Cortex-X925`, Linux `6.18.32-4k` baseline and `6.18.67-4k` LTS evolution).

---

## 1. Repository Layout

| Directory | Purpose |
| :--- | :--- |
| `xring-modules/` | XRING O1 core SoC driver skeleton imported from `dijun-v-oss` (18 flattened relative symlinks repaired). |
| `xiaomi-modules/` | Xiaomi platform/MCA/peripheral driver skeleton imported from `dijun-v-oss`. |
| `graphics/` | XRING O1 DPU hardware register layer (`dpu_hw/`). |
| `platform/` | XRING O1 VPU/IP platform UAPI and register headers (`platform/O1/`). |
| `xring-uapi/` | XRING kernel/userspace UAPI headers. |
| `configs/` | Pure-text module lists and defconfig fragments (zero sepolicy/prebuilt binaries). |
| `sibling-recovered/` | 15 verified MiCode sibling-branch `GPL-2.0-only` modules plus `violin-v-oss` `x_sys_pm.c` with full SHA-256 provenance (`MANIFEST.json`; vendor UFS firmware hex arrays excluded). |
| `kernel-patches/` | Zero-KMI-drift Linux `6.18.32-4k / 6.18.67-4k LTS` patches (`6.18.32/` BBML2/BBML3 silicon-errata-safe allowlist, `rodata=noalias`, container KABI stack; `mt6639-r2/` coex/netns/unload patches). |
| `scripts/` | Symlink repair, sibling provenance fetcher, hygiene/DCO gate, isolated `6.18.32-4k` kbuild bootstrap, domain builder, Linux 7.x K7 readiness auditor, and L1-L3 gate runner. |
| `tests/` | L1 host 4-mode unit tests (`Normal`/`ASan+UBSan+LSan`/`TSan`/`Fortify3`, incl. `tests/host/` suites `dp_link_status_618`, `r8r8_lane_e`, and `wave_h1b_hw_native`) + native Linux KUnit suite (`tests/kunit/xring_o1_kunit_suite.c`) and in-kernel self-test module, L2 compile-time `_Static_assert` ABI layout assertions, and L3 golden protocol vector replay + 4-core SMP QEMU `6.18.32-4k` stress harness. |

---

## 2. Hard Boundaries & Verification Gates

- **Hard Boundaries**: Zero standalone binary firmware files (`.ko`/`.bin`/`.img`/`.ta`), zero oversized vendor UFS firmware payloads (`>3 MiB`, e.g. `HG_HBL190_1001.h`/`XBSTOR_UFS2_2_0316.h`), zero device tree duplication (device trees live exclusively in `Hi-Jiajun/xiaomi-dijun-devicetree`), and zero device privacy identifiers. Only `MiCode` upstream `GPL-2.0` MCU firmware C hex-array headers and plain-text tables verified in [`THIRD_PARTY_PROVENANCE.md`](THIRD_PARTY_PROVENANCE.md) are retained.
- **Symlink & K7 Readiness Integrity**: Verified offline via `scripts/fix_oss_symlinks.py` and `scripts/audit_k7_readiness.py` with zero broken relative symlinks and strict upstream SPDX delta enforcement across vendor subtrees.
- **Verification Scope (PR CI vs Full Pre-Release Gates)**: Pull Request CI (`.github/workflows/ci-offline-gates.yml`) enforces symlink self-tests, `check_repo_hygiene.py --check-dco`, and `scripts/run_l1_l2_l3_gates.py --l1-only` (CI mode running L1 host safety/unit suites + L2 static `_Static_assert`/K7 assertions + L3 offline golden-vector replay without requiring a full kernel source tree). Optional built-`.ko` KCFI/ABI gates (`--ko-dir` / `--kcfi-gate` / `--abi-gate`), native Linux KUnit, and 4-core SMP QEMU stress runs are executed locally as full pre-release verification gates.

---

## 3. Quick Start (Offline Gates)

```bash
# 1. Symlink self-test and zero-broken-symlink check
python3 -B scripts/fix_oss_symlinks.py --self-test
python3 -B scripts/fix_oss_symlinks.py --check --root .

# 2. Full repository hygiene, SPDX, and DCO 1.1 gate
python3 -B scripts/check_repo_hygiene.py --root . --check-dco

# 3. PR CI offline mode (L1 host safety/unit tests + L2 static assertions + L3 offline golden replay; no kernel tree required)
python3 -B scripts/run_l1_l2_l3_gates.py --l1-only --out-dir .build_tmp/gate-out

# 4. Full local pre-release L1-L3 gate runner (optionally add --ko-dir / --kcfi-gate / --abi-gate / --our-symvers when built .ko modules exist)
python3 -B scripts/run_l1_l2_l3_gates.py --out-dir .build_tmp/gate-out
```

---

## 4. Related Repositories

- **Official Documentation Portal**: [Xiaomi 15S Pro (`dijun` / `XRING O1`) Hardware Track](https://paeoniaos.github.io/docs/devices/xiaomi-dijun)
- **DeviceTree & KMI Baseline**: [`Hi-Jiajun/xiaomi-dijun-devicetree`](https://github.com/Hi-Jiajun/xiaomi-dijun-devicetree)
- **PaeoniaOS Kernel & BSP Integration**: [`PaeoniaOS-Devices/xiaomi-xring-o1-kernel`](https://github.com/PaeoniaOS-Devices/xiaomi-xring-o1-kernel), [`PaeoniaOS-Devices/xiaomi-xring-o1-bsp`](https://github.com/PaeoniaOS-Devices/xiaomi-xring-o1-bsp), and [`PaeoniaOS/gki-sdk`](https://github.com/PaeoniaOS/gki-sdk)
- **Companion Userspace, Firmware & Wi-Fi 7 Research**: [`Hi-Jiajun/xiaomi-xring-o1-user-drivers`](https://github.com/Hi-Jiajun/xiaomi-xring-o1-user-drivers), [`Hi-Jiajun/xiaomi-xring-o1-firmware`](https://github.com/Hi-Jiajun/xiaomi-xring-o1-firmware), and [`Hi-Jiajun/mt6639-wifi7-dijun`](https://github.com/Hi-Jiajun/mt6639-wifi7-dijun)

---

## 5. License & Compliance

- **License**: `GPL-2.0-only` (see [`LICENSE`](LICENSE)).
- **Third-Party Upstream Provenance**: Full byte-verified attribution, license basis, and firmware-array disposition for all MiCode upstream headers are documented in [`THIRD_PARTY_PROVENANCE.md`](THIRD_PARTY_PROVENANCE.md) (and [`sibling-recovered/MANIFEST.json`](sibling-recovered/MANIFEST.json)).
- **DCO 1.1**: All commits require `Signed-off-by:` (see [`CONTRIBUTING.md`](CONTRIBUTING.md)).
- **Non-Affiliation**: Independent open-source project, not affiliated with Xiaomi Corporation or any silicon vendor; hardware identifiers are used strictly for device compatibility.
