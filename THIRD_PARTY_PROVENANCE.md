**English** | [简体中文](THIRD_PARTY_PROVENANCE.zh-CN.md)

# Third-Party Upstream Provenance and Embedded Array Header Audit

This document records the authoritative public upstream provenance, license basis, and export disposition of embedded C data/firmware array headers under `Hi-Jiajun/xiaomi-xring-o1-kernel-modules`.

## 1. Upstream Public Source Repository

- **Repository**: [`MiCode/Xiaomi_Kernel_OpenSource`](https://github.com/MiCode/Xiaomi_Kernel_OpenSource) (GitHub Repo ID `28653585`, public)
- **Kernel License**: GNU General Public License v2.0 (`common-gki/COPYING`: `SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note`, `common-gki/LICENSES/preferred/GPL-2.0`)
- **Verified Upstream Branches**:
  - `dijun-v-oss` @ commit `0b426219a9a24b56c1593ebc84edb8a3f3b897b0` (Xiaomi 15S Pro / Pad 7 Ultra Android 15 V `release-v-xring-O1`)
  - `violin-v-oss` @ commit `99a9aff00a2856f065954672660bd0fe0ad0a064` (Xiaomi Pad 7S Pro 12.5 Android 15 V `release-v-xring-O1`)

## 2. Excluded Unreferenced Firmware Array Headers

The public one-way exporter excludes unreferenced upstream firmware hex-array headers that are not required for Kbuild compilation and carry no explicit SPDX header:

| Upstream Path | Upstream Branch & Blob SHA | Payload Size | Kbuild Compilation Dependency | Export Disposition |
| :--- | :--- | :---: | :--- | :--- |
| `xring-modules/drivers/fts_spi/fts_fw.h` | `dijun-v-oss` / `6821f3945a7bcc6f79ee209b6139853402bab15f` | `100,476 B` (`615,736 B` text) | Optional only: `fts.h` comments out `/*#define FW_H_FILE*/`; `ftsFlash.c` guards `#include "../fts_fw.h"` under `#ifdef FW_H_FILE` | **EXCLUDED** in public export (zero build impact on `fts_touch_spi.ko`) |
| `drivers/scsi/mi_ufs/mi_ffu/HG_HBL190_1001.h` | `erhu-w-oss` (`sibling-recovered/MANIFEST.json`) | `> 3 MiB` | Not compiled into `ufs_ffu.ko` reference logic | **EXCLUDED** (`sibling-recovered/MANIFEST.json`) |
| `drivers/scsi/mi_ufs/mi_ffu/XBSTOR_UFS2_2_0316.h` | `erhu-w-oss` (`sibling-recovered/MANIFEST.json`) | `> 3 MiB` | Not compiled into `ufs_ffu.ko` reference logic | **EXCLUDED** (`sibling-recovered/MANIFEST.json`) |

## 3. Retained Upstream Array Headers (Byte-Verified Against MiCode)

Every retained embedded array header in this repository is byte-for-byte identical (matching both Git blob SHA-1 and SHA-256) to its official public release in `MiCode/Xiaomi_Kernel_OpenSource`:

| Repository Path | Upstream Branch & Commit | Git Blob SHA-1 | File SHA-256 | File Header / Module License Basis | Build Role & Retention Justification |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/inc/sc96231_fw.h` | `violin-v-oss` (`99a9aff00a28`) | `fdd7aa0cd618fec7b8f8ee8556d0e0da5f7207c6` | `d59c557364e95970681aff2302755e441c0dc04aafb9efc23120592cf476feb7` | No file-level SPDX; published under `MiCode/Xiaomi_Kernel_OpenSource` (`common-gki/COPYING`, `GPL-2.0`); sibling `sc96231_tx.c`, `sc96231_mtp_program.c`, and `Kbuild` all declare `SPDX-License-Identifier: GPL-2.0` and `MODULE_LICENSE("GPL v2")` | Unconditionally `#include`d by `sc96231_tx.c:36` (`SC96231_FIRMWARE[][32768]`) for `sc96231_comp.ko`; tracked in `sibling-recovered/MANIFEST.json`. Retained verbatim to preserve buildability and prevent empty-payload MTP corruption |
| `sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/inc/sc96231_pgm.h` | `violin-v-oss` (`99a9aff00a28`) | `f7883f39d18abe40c32af3a2fad574fce9f72f93` | `948327fa840e4aea3eb9e3fd4c5caf1e7dec934e5c68584b5f5e208f63d44812` | No file-level SPDX; same `violin-v-oss` `GPL-2.0` module (`1,509 B` array) | Unconditionally `#include`d by `sc96231_mtp_program.c:37` |
| `xring-modules/drivers/fts_spi/fts_limits.h` | `dijun-v-oss` (`0b426219a9a2`) | `2bd1059dd2d5c9518f7756dff0c4ca343e9f7cdf` | `d703b3b6d5d6b370de256f2788e6a3bc2839f774764a6601f9eba9b1d9061f6f` | No file-level SPDX; `fts.c`/`fts.h` declare `GPL-2.0` and `MODULE_LICENSE("GPL")` | Pure ASCII CSV factory threshold table (`16,725 B`, 0 non-ASCII bytes, `*STOP_ON_FAIL...`); not executable firmware; guarded by `#ifdef LIMITS_H_FILE` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/inc/sc9625_fw.h` | `dijun-v-oss` (`0b426219a9a2`) | `26ea2cc92e301f0e23ea7764a5d0608238c2f7a4` | `9136712423522c12cba051fdd9ad0723367df8e1fcc564851ea09d7a500f39b1` | Explicit `SPDX-License-Identifier: GPL-2.0` | Unconditionally `#include`d by `sc9625_tx.c` (`sc9625_comp.ko`) |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96281/inc/sc96281_firmware.h` | `dijun-v-oss` (`0b426219a9a2`) | `25222a595deb510f5f1980cd23b5f0c28cd4a58c` | `0ba0ae94047e7e124b5d28cad97538ea8aeaec847b8842990a2b71b1a26a0cd0` | Explicit `SPDX-License-Identifier: GPL-2.0` | Unconditionally `#include`d by `sc96281_charger.c` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/inc/fw_update_nu1652.h` | `dijun-v-oss` (`0b426219a9a2`) | `1268cb16264cce631d0967ad12e74c171c8bb35d` | `15158cb34773c4487a8954ff17c185815b701925bc234eab1872c8138d1c5a0d` | Explicit `SPDX-License-Identifier: GPL-2.0` | Unconditionally `#include`d by `nuvolta_1652.ko` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/inc/fw_update_nu1661.h` | `dijun-v-oss` (`0b426219a9a2`) | `ef577fb742bd34e42c601033c5f3a65e2960fe3c` | `6806718deefd344c4e473327173315ab0bea5075842d5390f219d74bc0723986` | Explicit `SPDX-License-Identifier: GPL-2.0` | Unconditionally `#include`d by `nuvolta_1652.ko` |
| `xring-modules/drivers/pci/dwc_c20pcie4_phy_x2_ns_pcs_raw_ref_100m_ext_rom.h` | `dijun-v-oss` (`0b426219a9a2`) | `c73afbbe2780cd3c6b99fb9eab2bea497fe709dd` | `8f8bda680d8875efc8ebbaeb316c057d27df3c3ad2d931fc5feb48521782cfd1` | Explicit `SPDX-License-Identifier: GPL-2.0-only` | PCIe PHY ROM table (`20,480` `u16` words) |
| `xring-modules/drivers/usb/combophy_fw.h` | `dijun-v-oss` (`0b426219a9a2`) | `ac5ae29ffb60006eb2a02539f616de49a0219fb7` | `78b889156ce158f7de4eeb98a8f5fbc8cd8590709f90988b9e857027f2dce65e` | Explicit `SPDX-License-Identifier: GPL-2.0+` | USB ComboPHY firmware table (`20,480` `u16` words) |

## 4. Redistribution Policy

- All retained upstream files preserve their original copyright notices and upstream directory structure unmodified, consistent with `GPL-2.0-only` redistribution under `MiCode/Xiaomi_Kernel_OpenSource`.
- No proprietary binary artifacts (`.ko`, `.bin`, `.fw`, `.img`, `.ta`, `.wmfw`) are stored in this repository.
