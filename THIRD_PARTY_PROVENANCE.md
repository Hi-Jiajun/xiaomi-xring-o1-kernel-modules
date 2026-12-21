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
| `sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/inc/sc96231_fw.h` | `violin-v-oss` (`99a9aff00a2856f065954672660bd0fe0ad0a064`) | `fdd7aa0cd618fec7b8f8ee8556d0e0da5f7207c6` | `d59c557364e95970681aff2302755e441c0dc04aafb9efc23120592cf476feb7` | No file-level SPDX; preserves `Copyright (c)2018-2022 Southchip Semiconductor Technology(Shanghai) Co., Ltd.` notice verbatim; published under `MiCode/Xiaomi_Kernel_OpenSource` (`common-gki/COPYING`, `GPL-2.0`); sibling `sc96231_tx.c`, `sc96231_mtp_program.c`, and `Kbuild` all declare `SPDX-License-Identifier: GPL-2.0` and `MODULE_LICENSE("GPL v2")` | Unconditionally `#include`d by `sc96231_tx.c:36` (`SC96231_FIRMWARE[][32768]`, `229,701 B`) for `sc96231_comp.ko`; tracked in `sibling-recovered/MANIFEST.json`. Retained verbatim to preserve buildability and prevent empty-payload MTP corruption |
| `sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/inc/sc96231_pgm.h` | `violin-v-oss` (`99a9aff00a2856f065954672660bd0fe0ad0a064`) | `f7883f39d18abe40c32af3a2fad574fce9f72f93` | `948327fa840e4aea3eb9e3fd4c5caf1e7dec934e5c68584b5f5e208f63d44812` | No file-level SPDX; preserves `Copyright (c)2018-2023 Southchip Semiconductor Technology(Shanghai) Co., Ltd.` notice verbatim; same `violin-v-oss` `GPL-2.0` module (`10,080 B` text / `1,509 B` array) | Unconditionally `#include`d by `sc96231_mtp_program.c:37`; tracked in `sibling-recovered/MANIFEST.json` |
| `xring-modules/drivers/fts_spi/fts_limits.h` | `dijun-v-oss` (`0b426219a9a24b56c1593ebc84edb8a3f3b897b0`) | `2bd1059dd2d5c9518f7756dff0c4ca343e9f7cdf` | `d703b3b6d5d6b370de256f2788e6a3bc2839f774764a6601f9eba9b1d9061f6f` | No file-level SPDX; `fts.c` declares `MODULE_LICENSE("GPL")` within `MiCode/Xiaomi_Kernel_OpenSource` (`GPL-2.0`) | Pure ASCII CSV factory threshold table (`106,900 B` text / `16,725 B` array, 0 non-ASCII bytes, `*STOP_ON_FAIL...`); not executable firmware; guarded by `#ifdef LIMITS_H_FILE` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/inc/sc9625_fw.h` | `dijun-v-oss` (`0b426219a9a2`) | `26ea2cc92e301f0e23ea7764a5d0608238c2f7a4` | `9136712423522c12cba051fdd9ad0723367df8e1fcc564851ea09d7a500f39b1` | Explicit `SPDX-License-Identifier: GPL-2.0` | Unconditionally `#include`d by `sc9625_tx.c` (`sc9625_comp.ko`) |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96281/inc/sc96281_firmware.h` | `dijun-v-oss` (`0b426219a9a2`) | `25222a595deb510f5f1980cd23b5f0c28cd4a58c` | `0ba0ae94047e7e124b5d28cad97538ea8aeaec847b8842990a2b71b1a26a0cd0` | Explicit `SPDX-License-Identifier: GPL-2.0` | Unconditionally `#include`d by `sc96281_charger.c` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/inc/fw_update_nu1652.h` | `dijun-v-oss` (`0b426219a9a2`) | `1268cb16264cce631d0967ad12e74c171c8bb35d` | `15158cb34773c4487a8954ff17c185815b701925bc234eab1872c8138d1c5a0d` | Explicit `SPDX-License-Identifier: GPL-2.0` | Unconditionally `#include`d by `nuvolta_1652.ko` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/inc/fw_update_nu1661.h` | `dijun-v-oss` (`0b426219a9a2`) | `ef577fb742bd34e42c601033c5f3a65e2960fe3c` | `6806718deefd344c4e473327173315ab0bea5075842d5390f219d74bc0723986` | Explicit `SPDX-License-Identifier: GPL-2.0` | Unconditionally `#include`d by `nuvolta_1652.ko` |
| `xring-modules/drivers/pci/dwc_c20pcie4_phy_x2_ns_pcs_raw_ref_100m_ext_rom.h` | `dijun-v-oss` (`0b426219a9a2`) | `c73afbbe2780cd3c6b99fb9eab2bea497fe709dd` | `8f8bda680d8875efc8ebbaeb316c057d27df3c3ad2d931fc5feb48521782cfd1` | Explicit `SPDX-License-Identifier: GPL-2.0-only` | PCIe PHY ROM table (`20,480` `u16` words) |
| `xring-modules/drivers/usb/combophy_fw.h` | `dijun-v-oss` (`0b426219a9a2`) | `ac5ae29ffb60006eb2a02539f616de49a0219fb7` | `78b889156ce158f7de4eeb98a8f5fbc8cd8590709f90988b9e857027f2dce65e` | Explicit `SPDX-License-Identifier: GPL-2.0+` | USB ComboPHY firmware table (`20,480` `u16` words) |

## 4. Inherited Upstream Files with Legacy Notice Headers and Plain-Text Data Tables

All files below originate from the public `MiCode/Xiaomi_Kernel_OpenSource` release (`dijun-v-oss` @ `0b426219a9a24b56c1593ebc84edb8a3f3b897b0`). Their original upstream third-party copyright and boilerplate header notices are preserved verbatim rather than stripped or rewritten.

### 4.1 Thirteen Inherited Files Containing Legacy `"Confidential and Proprietary"` Notices

Verified live via GitHub API against `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss` @ `0b426219a9a24b56c1593ebc84edb8a3f3b897b0`): 10 files are byte-for-byte identical (`EXACT_MATCH`), and 3 touch-driver files are directly derived from `dijun-v-oss` with local Linux 6.18 / security-hardening fixes (retaining the original Xiaomi copyright header unmodified).

| Repository Path | Upstream Status (`dijun-v-oss`) | Local Git Blob SHA-1 | Local File SHA-256 | Upstream Blob / SHA-256 (if derived) | GPL-2.0 / Open-Source Release Basis |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_core.c` | Derived (`37,284 B` vs `37,020 B`) | `524e3de3fb8b1274c93e84dca7c3798f5bd96bbd` | `cdcdf1343b611f9b7d6ae0f1593806b4d2920b7b8633e970c2e89f3c26040adb` | `b4999dc08bd1e5b9d18229daf4465bd6d1620ba0` / `bd2b13ddb4a587f3a36b2d3e74cd3cc139b8fbdd53e6b791e39cd446e6fdaba3` | Published in `MiCode/Xiaomi_Kernel_OpenSource` (`GPL-2.0`); file declares `MODULE_LICENSE("GPL")`; sibling `Kbuild` (`GPL-2.0-only`) and `Makefile` (`GPL-2.0`); local delta adds netlink length bounds check, `cb_mutex` removal for 6.18, and `INIT_WORK` |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_knock_data.c` | `EXACT_MATCH` (`7,004 B`) | `a40a39d3d679ef1313895739178b52cfe7090e2b` | `7df29937a22daf91e98197a776b6d39e3df8ecffa10d30ee5b407243ca6ae0d3` | Identical | Same `xiaomi_touch` module (`Kbuild`: `GPL-2.0-only`, `Makefile`: `GPL-2.0`, `xiaomi_touch_core.c`: `MODULE_LICENSE("GPL")`) |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_operations.c` | Derived (`13,338 B` vs `12,541 B`) | `f15a74a47dc1126f97dce89dab237cf745e1390c` | `bd3a880287f420e1c77e8d5202981f0a2e27a715a27df89bec891da3bdeedd1a` | `68b691205ec5c914b97b28466516740c1ce2922d` / `a87f52c1609f4170c865dade1be50713d9ded3051a5200186287d1df86fffc27` | Same `xiaomi_touch` module (`GPL-2.0-only`); local delta adds `mmap` `pgoff`/`check_mul_overflow`/`check_add_overflow`/range bounds checks |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_proc.c` | Derived (`11,244 B` vs `11,482 B`) | `9949607b4edbcb3bb22a95647ac770314c2dbe84` | `8c2421e7eb49b0e1f9508cd2833dc8ccf8a9e51688174d6a6c257ff327ccbd1d` | `555d896340f9870c259c2bfcce1e38627b3c9906` / `d693f1549199a009bf9bbf80fb52cef24ecf408868de9292b488607858b00516` | Same `xiaomi_touch` module (`GPL-2.0-only`); local delta drops `<5.17` `PDE_DATA` compat and uses `KUIDT_INIT(1000)`/`KGIDT_INIT(1000)` for pure KMI |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_sys.c` | `EXACT_MATCH` (`21,000 B`) | `1e08c6f5f8c7e1a4217014264368d3f4c66572c8` | `6df8db2582d3c1d7d94776418bb3234251a1ce19c256a6b00aba7ad775eaea48` | Identical | Same `xiaomi_touch` module (`GPL-2.0-only`); uses `EXPORT_SYMBOL_GPL` |
| `xring-modules/drivers/connectivity/bt/linux_v2/Android.mk` | `EXACT_MATCH` (`4,982 B`) | `ffa3eda163b82164641eaa01c4b841524693c4be` | `f4c6c35b20f22fa496f3a92fc69704681ea122a397883f1454833bb387f546d7` | Identical | Verbatim upstream MediaTek boilerplate retained from `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss`); sibling `btmtk_char_dev.c` declares `SPDX-License-Identifier: GPL-2.0` and `MODULE_LICENSE("Dual BSD/GPL")`, `btmtk_main.c` declares `MODULE_LICENSE("GPL")` |
| `xring-modules/drivers/connectivity/bt/linux_v2/makefile_example/ALPS/Android.mk` | `EXACT_MATCH` (`4,708 B`) | `f11b35d6541c298518b740880e0a45944454a717` | `9bd2373f4054a03ef245b4129f8f58977c63de0501a12021e902911276d51166` | Identical | Same `bt/linux_v2` upstream package retained verbatim from `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss`) |
| `xring-modules/drivers/connectivity/wlan/core/gen4m/include/chips/coda/bellwether/wf_ds_lwtbl.h` | `EXACT_MATCH` (`179,458 B`) | `a1041d55cb4783a3411c42d8a5e195c486a9aeaf` | `352fe7d66afe796ed23e0c8d0bd93047eaa84e7f9f7a12e9a73c62e7acb5b5a2` | Identical | Line 1 explicitly declares `/* SPDX-License-Identifier: BSD-2-Clause */` (`Copyright (c) 2021 MediaTek Inc.`); legacy MediaTek boilerplate remains duplicated on lines 9-20 inside the include guard; `gl_init.c` declares `MODULE_LICENSE("Dual BSD/GPL")` |
| `xring-modules/drivers/connectivity/wlan/core/gen4m/include/chips/coda/bellwether/wf_ds_uwtbl.h` | `EXACT_MATCH` (`27,230 B`) | `17cccbf2a32e291bdcbed8359af7e44ee304f8ba` | `b2160df9baedc4cdb27e4e3f72485f5edea1a5c9f1552ff263d35f27b07392e3` | Identical | Line 1 explicitly declares `/* SPDX-License-Identifier: BSD-2-Clause */` (`Copyright (c) 2021 MediaTek Inc.`); legacy MediaTek boilerplate remains duplicated on lines 9-20 inside the include guard; `gl_init.c` declares `MODULE_LICENSE("Dual BSD/GPL")` |
| `xring-modules/drivers/video/venc/create_FPGA_H.sh` | `EXACT_MATCH` (`1,948 B`) | `e7ed21abe75e32979eedb14b65b7ab2410af61ba` | `24bf53853b94524147f075d75ed04ce2dda5282ff3ab9f0788cf4ab66cc4ae34` | Identical | Verbatim upstream VeriSilicon Inc. script from `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss`); sibling `vcx_driver.c` declares `GPL-2.0 OR BSD-3-Clause` and `MODULE_LICENSE("GPL")`, `vcx_mmu.c` declares `MODULE_LICENSE("GPL")` |
| `xring-modules/drivers/video/venc/driver_load.sh` | `EXACT_MATCH` (`2,970 B`) | `a6855d5efd7cd76e1ecd0764257f3c44ec3958ed` | `83e91fa2b8753d59b90f0968cd88a8a0c24b25ad05d52c10849edba02d7b22c3` | Identical | Same `video/venc` upstream VeriSilicon Inc. package retained verbatim from `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss`) |
| `xring-modules/drivers/video/venc/register/create_swreg_struct.sh` | `EXACT_MATCH` (`19,568 B`) | `e4c3bf4c9d457a646e951656ac3e1f6b4ae46e38` | `bd3799cbe7655f711b0a227f4b80084877748b2f9ce491885179a81a5ee1ebae` | Identical | Same `video/venc` upstream VeriSilicon Inc. package retained verbatim from `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss`) |
| `xring-modules/drivers/video/venc/register/create_vcmdswreg_struct.sh` | `EXACT_MATCH` (`10,066 B`) | `116bcf78a2da96284e7f9926f9f3ebf176c63871` | `c61d84810edf0907148fa42d822281d0688f1af3871064b9893f576d30cb2b4f` | Identical | Same `video/venc` upstream VeriSilicon Inc. package retained verbatim from `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss`) |

### 4.2 Four Inherited `Google Inc. All Rights Reserved` Scripts and README

| Repository Path | Upstream Status (`dijun-v-oss`) | Git Blob SHA-1 | File SHA-256 | GPL-2.0 Release Basis |
| :--- | :--- | :--- | :--- | :--- |
| `xring-modules/drivers/video/vdec/README` | `EXACT_MATCH` (`1,582 B`) | `bf8a2bbc606cf55650ee51d4be84c7135ed02015` | `73eab70998c555dbbf4a9401b3f1a4145b8e7aacc818f5dbcfd1057b39d86d9a` | Preserves `Copyright 2013 Google Inc. All Rights Reserved.`; published in `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss`, `GPL-2.0`); sibling `hantro_dec.c` and `hantro_mmu.c` declare `SPDX-License-Identifier: GPL-2.0` and `MODULE_LICENSE("GPL")` |
| `xring-modules/drivers/video/vdec/driver_load.sh` | `EXACT_MATCH` (`1,337 B`) | `743e31d20c465eea80fea4c67e2e36bc305775b7` | `592e577047940f19e1a9c4917ab7c1e9c40e1db3b0723d2d0fd1d22d0f21c432` | Same `video/vdec` upstream package (`GPL-2.0`) |
| `xring-modules/drivers/video/vdec/driver_load_sc.sh` | `EXACT_MATCH` (`691 B`) | `412e74acb8b055e851e26acfc11a43594f2f9c32` | `1b0e541217a1da5074776f097bbeed2e81c08f54598dbd2d67bdc6924cb15274` | Same `video/vdec` upstream package (`GPL-2.0`) |
| `xring-modules/drivers/video/memalloc/memalloc_load.sh` | `EXACT_MATCH` (`685 B`) | `885e526daf4e649328ea8f29efa37b5e066d289b` | `63d14f30c869f1dce209ac9b7bcf2ca603ade0421f31f52c62bea132a682265b` | Preserves `Copyright 2012 Google Inc. All Rights Reserved.`; published in `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss`, `GPL-2.0`); sibling `memalloc.c` declares `SPDX-License-Identifier: GPL-2.0` and `MODULE_LICENSE("GPL")` |

### 4.3 Plain-Text Data Table (`.dat` Extension)

| Repository Path | Upstream Status (`dijun-v-oss`) | Git Blob SHA-1 | File SHA-256 | Classification & Notes |
| :--- | :--- | :--- | :--- | :--- |
| `xring-modules/drivers/connectivity/bt/linux_v2/bt_power_table/btPowerTable.dat` | `EXACT_MATCH` (`1,115 B`) | `7f5acfb60608a34dd4687a66df2172e1d6c60b87` | `b9a76a9bf7a66bb556b8b0821d97078638df45ec0e3b78fd9bb6c476ea3aa533` | Plain-text ASCII Bluetooth TX power table (zero NUL bytes, non-executable configuration table) retained verbatim from `MiCode/Xiaomi_Kernel_OpenSource` (`dijun-v-oss` @ `0b426219a9a24b56c1593ebc84edb8a3f3b897b0`) |

## 5. Redistribution Policy

- All retained upstream files preserve their original third-party copyright notices and upstream directory structure unmodified, consistent with `GPL-2.0-only` redistribution under `MiCode/Xiaomi_Kernel_OpenSource`.
- Project-authored files (including `scripts/`, `include/`, `tests/`, `tools/`, `.github/`, and all patch files under `kernel-patches/`) carry explicit `SPDX-License-Identifier: GPL-2.0-only` headers.
- Zero standalone binary firmware artifacts (`.ko`, `.bin`, `.fw`, `.img`, `.ta`, `.wmfw`) are stored in this repository; retained firmware payloads consist solely of the `MiCode` upstream `GPL-2.0` C hex-array headers listed in Section 3.
