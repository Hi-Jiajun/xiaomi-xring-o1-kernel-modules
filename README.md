**English** | [简体中文](README.zh-CN.md)

# xiaomi-xring-o1-kernel-modules

OS-neutral, full-source Linux kernel driver modules, zero-KMI-drift kernel patches, and 4-layer offline verification infrastructure for the Xiaomi XRING O1 SoC platform (`dijun` / `violin`, ARMv9.2-A `Cortex-A520` / `Cortex-A725` / `Cortex-X925`, Linux `6.18.32-4k` and upstream evolution).

## License & Compliance

- **License**: `GPL-2.0-only` (see [LICENSE](LICENSE)).
- **DCO 1.1**: All commits require `Signed-off-by:` (see [CONTRIBUTING.md](CONTRIBUTING.md)).
- **Hard Boundaries**: Zero proprietary binaries (`.ko`/`.bin`/`.img`/`.ta`), zero oversized vendor UFS firmware payloads (`>3 MiB`, e.g. `HG_HBL190_1001.h`/`XBSTOR_UFS2_2_0316.h`), zero device tree duplication (device trees live exclusively in `xiaomi-dijun-devicetree`), and zero device privacy identifiers.

## Repository Layout

| Directory | Purpose |
| :--- | :--- |
| `xring-modules/` | XRING O1 core SoC driver skeleton imported from `dijun-v-oss` (18 flattened relative symlinks repaired) |
| `xiaomi-modules/` | Xiaomi platform/MCA/peripheral driver skeleton imported from `dijun-v-oss` |
| `graphics/` | XRING O1 DPU hardware register layer (`dpu_hw/`) |
| `platform/` | XRING O1 VPU/IP platform UAPI and register headers (`platform/O1/`) |
| `xring-uapi/` | XRING kernel/userspace UAPI headers |
| `configs/` | Pure-text module lists and defconfig fragments (zero sepolicy/prebuilt binaries) |
| `sibling-recovered/` | 15 verified MiCode sibling-branch GPL-2.0 modules plus `violin-v-oss` `x_sys_pm.c` with full SHA-256 provenance (`MANIFEST.json`; vendor UFS firmware hex arrays excluded) |
| `kernel-patches/6.18.32/` | Zero-KMI-drift Linux `6.18.32-4k` patches (BBML2/BBML3 silicon-errata-safe allowlist + `rodata=noalias` block mapping, Docker/Podman KABI-safe Kconfig stack) |
| `scripts/` | Symlink repair, sibling provenance fetcher, hygiene/DCO gate, isolated `6.18.32-4k` kbuild bootstrap, domain builder, and L1-L3 gate runner |
| `tests/` | L1 host 4-mode unit tests (`Normal`/`ASan+UBSan+LSan`/`TSan`/`Fortify3`) + native Linux KUnit suite (`tests/kunit/xring_o1_kunit_suite.c`) and in-kernel self-test module, L2 compile-time `_Static_assert` ABI layout assertions, and L3 golden protocol vector replay + 4-core SMP QEMU `6.18.32-4k` stress harness |

## Quick Verification

```bash
# 1. Symlink self-test and zero-broken-symlink check
python3 -B scripts/fix_oss_symlinks.py --self-test
python3 -B scripts/fix_oss_symlinks.py --check --root .

# 2. Full repository hygiene, SPDX, and DCO 1.1 gate
python3 -B scripts/check_repo_hygiene.py --root . --check-dco

# 3. Run L1-L3 offline verification gates
python3 -B scripts/run_l1_l2_l3_gates.py --out-dir .build_tmp/gate-out
```
