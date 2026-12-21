[English](THIRD_PARTY_PROVENANCE.md) | **简体中文**

# 第三方上游溯源与嵌入式数组头文件合规台账

本文档记录 `Hi-Jiajun/xiaomi-xring-o1-kernel-modules` 中全部嵌入式 C 数据与固件数组头文件的官方公开上游来源、许可依据及公开导出处置结论。

## 1. 上游官方公开源码仓

- **上游仓库**：[`MiCode/Xiaomi_Kernel_OpenSource`](https://github.com/MiCode/Xiaomi_Kernel_OpenSource)（GitHub Repo ID `28653585`，公开仓）
- **内核许可基线**：GNU General Public License v2.0（`common-gki/COPYING` 声明 `SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note` 及 `common-gki/LICENSES/preferred/GPL-2.0`）
- **实测核验上游分支**：
  - `dijun-v-oss` @ commit `0b426219a9a24b56c1593ebc84edb8a3f3b897b0`（Xiaomi 15S Pro / Pad 7 Ultra Android 15 V `release-v-xring-O1`）
  - `violin-v-oss` @ commit `99a9aff00a2856f065954672660bd0fe0ad0a064`（Xiaomi Pad 7S Pro 12.5 Android 15 V `release-v-xring-O1`）

## 2. 公开导出层已排除的无编译依赖固件数组头文件

对于无显式 SPDX 声明且默认 Kbuild 编译不依赖的上游固件十六进制数组头文件，公开单向导出器执行严格排除：

| 上游路径 | 上游分支与 Blob SHA | 载荷规模 | Kbuild 编译依赖核实 | 导出处置 |
| :--- | :--- | :---: | :--- | :--- |
| `xring-modules/drivers/fts_spi/fts_fw.h` | `dijun-v-oss` / `6821f3945a7bcc6f79ee209b6139853402bab15f` | `100,476 B`（文本 `615,736 B`） | 非必选：`fts.h` 已注释关闭 `/*#define FW_H_FILE*/`，`ftsFlash.c` 将 `#include "../fts_fw.h"` 包裹于 `#ifdef FW_H_FILE` 内 | **公开导出排除**（对 `fts_touch_spi.ko` 编译零影响） |
| `drivers/scsi/mi_ufs/mi_ffu/HG_HBL190_1001.h` | `erhu-w-oss`（`sibling-recovered/MANIFEST.json`） | `> 3 MiB` | `ufs_ffu.ko` 参考逻辑不编译该固件数组 | **已排除**（见 `sibling-recovered/MANIFEST.json`） |
| `drivers/scsi/mi_ufs/mi_ffu/XBSTOR_UFS2_2_0316.h` | `erhu-w-oss`（`sibling-recovered/MANIFEST.json`） | `> 3 MiB` | `ufs_ffu.ko` 参考逻辑不编译该固件数组 | **已排除**（见 `sibling-recovered/MANIFEST.json`） |

## 3. 经上游 MiCode 逐字节核验保留的数组头文件

本仓保留的全部嵌入式数组头文件均经 GitHub API 实时校验，与 `MiCode/Xiaomi_Kernel_OpenSource` 官方公开仓逐字节一致（Git blob SHA-1 与 SHA-256 100% 相等）：

| 仓库路径 | 上游分支与提交 | Git Blob SHA-1 | 文件 SHA-256 | 头部与模块许可依据 | 编译角色与保留依据 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/inc/sc96231_fw.h` | `violin-v-oss`（`99a9aff00a2856f065954672660bd0fe0ad0a064`） | `fdd7aa0cd618fec7b8f8ee8556d0e0da5f7207c6` | `d59c557364e95970681aff2302755e441c0dc04aafb9efc23120592cf476feb7` | 文件头无 SPDX；原样保留 `Copyright (c)2018-2022 Southchip Semiconductor Technology(Shanghai) Co., Ltd.` 版权声明；托管于 `MiCode/Xiaomi_Kernel_OpenSource`（`common-gki/COPYING`，`GPL-2.0`）；同模块 `sc96231_tx.c`、`sc96231_mtp_program.c` 与 `Kbuild` 均声明 `SPDX-License-Identifier: GPL-2.0` 与 `MODULE_LICENSE("GPL v2")` | 被 `sc96231_tx.c:36` 无宏保护直接 `#include`（`SC96231_FIRMWARE[][32768]`，文本 `229,701 B`）用于编译 `sc96231_comp.ko`，并登记于 `sibling-recovered/MANIFEST.json`；原样保留以保障可构建性并避免空载荷误刷损坏硬件 MTP |
| `sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/inc/sc96231_pgm.h` | `violin-v-oss`（`99a9aff00a2856f065954672660bd0fe0ad0a064`） | `f7883f39d18abe40c32af3a2fad574fce9f72f93` | `948327fa840e4aea3eb9e3fd4c5caf1e7dec934e5c68584b5f5e208f63d44812` | 文件头无 SPDX；原样保留 `Copyright (c)2018-2023 Southchip Semiconductor Technology(Shanghai) Co., Ltd.` 版权声明；同属 `violin-v-oss` `GPL-2.0` 模块（文本 `10,080 B` / 数组 `1,509 B`） | 被 `sc96231_mtp_program.c:37` 无宏保护直接 `#include`，并登记于 `sibling-recovered/MANIFEST.json` |
| `xring-modules/drivers/fts_spi/fts_limits.h` | `dijun-v-oss`（`0b426219a9a24b56c1593ebc84edb8a3f3b897b0`） | `2bd1059dd2d5c9518f7756dff0c4ca343e9f7cdf` | `d703b3b6d5d6b370de256f2788e6a3bc2839f774764a6601f9eba9b1d9061f6f` | 文件头无 SPDX；同目录 `fts.c` 声明 `MODULE_LICENSE("GPL")` 并托管于 `MiCode/Xiaomi_Kernel_OpenSource`（`GPL-2.0`） | 纯 ASCII 产测阈值 CSV 表（文本 `106,900 B` / 数组 `16,725 B`，0 非 ASCII 字节，`*STOP_ON_FAIL...`），非可执行固件，且受 `#ifdef LIMITS_H_FILE` 保护 |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/inc/sc9625_fw.h` | `dijun-v-oss`（`0b426219a9a2`） | `26ea2cc92e301f0e23ea7764a5d0608238c2f7a4` | `9136712423522c12cba051fdd9ad0723367df8e1fcc564851ea09d7a500f39b1` | 显式声明 `SPDX-License-Identifier: GPL-2.0` | 被 `sc9625_tx.c` 无宏保护直接 `#include`（`sc9625_comp.ko`） |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96281/inc/sc96281_firmware.h` | `dijun-v-oss`（`0b426219a9a2`） | `25222a595deb510f5f1980cd23b5f0c28cd4a58c` | `0ba0ae94047e7e124b5d28cad97538ea8aeaec847b8842990a2b71b1a26a0cd0` | 显式声明 `SPDX-License-Identifier: GPL-2.0` | 被 `sc96281_charger.c` 直接 `#include` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/inc/fw_update_nu1652.h` | `dijun-v-oss`（`0b426219a9a2`） | `1268cb16264cce631d0967ad12e74c171c8bb35d` | `15158cb34773c4487a8954ff17c185815b701925bc234eab1872c8138d1c5a0d` | 显式声明 `SPDX-License-Identifier: GPL-2.0` | 被 `nuvolta_1652.ko` 直接 `#include` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/inc/fw_update_nu1661.h` | `dijun-v-oss`（`0b426219a9a2`） | `ef577fb742bd34e42c601033c5f3a65e2960fe3c` | `6806718deefd344c4e473327173315ab0bea5075842d5390f219d74bc0723986` | 显式声明 `SPDX-License-Identifier: GPL-2.0` | 被 `nuvolta_1652.ko` 直接 `#include` |
| `xring-modules/drivers/pci/dwc_c20pcie4_phy_x2_ns_pcs_raw_ref_100m_ext_rom.h` | `dijun-v-oss`（`0b426219a9a2`） | `c73afbbe2780cd3c6b99fb9eab2bea497fe709dd` | `8f8bda680d8875efc8ebbaeb316c057d27df3c3ad2d931fc5feb48521782cfd1` | 显式声明 `SPDX-License-Identifier: GPL-2.0-only` | PCIe PHY ROM 表（`20,480` 个 `u16` 字） |
| `xring-modules/drivers/usb/combophy_fw.h` | `dijun-v-oss`（`0b426219a9a2`） | `ac5ae29ffb60006eb2a02539f616de49a0219fb7` | `78b889156ce158f7de4eeb98a8f5fbc8cd8590709f90988b9e857027f2dce65e` | 显式声明 `SPDX-License-Identifier: GPL-2.0+` | USB ComboPHY 固件表（`20,480` 个 `u16` 字） |

## 4. 继承自上游的历史声明头与纯文本参数表登记

以下文件均源自公开仓 `MiCode/Xiaomi_Kernel_OpenSource`（`dijun-v-oss` @ `0b426219a9a24b56c1593ebc84edb8a3f3b897b0`），原样保留全部第三方原始版权与历史模板声明，未作删改。

### 4.1 13 处含上游残留 `"Confidential and Proprietary"` 声明头的文件

经 GitHub API 实时对照 `MiCode/Xiaomi_Kernel_OpenSource`（`dijun-v-oss` @ `0b426219a9a24b56c1593ebc84edb8a3f3b897b0`）核验：其中 10 份文件逐字节完全一致（`EXACT_MATCH`），3 份触控驱动文件基于 `dijun-v-oss` 叠加本地 Linux 6.18 兼容与安全边界加固补丁（原始 Xiaomi 版权头原样保留）。

| 仓库路径 | 上游核验状态（`dijun-v-oss`） | 本地 Git Blob SHA-1 | 本地文件 SHA-256 | 上游 Blob / SHA-256（派生文件） | GPL-2.0 / 开源发布依据 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_core.c` | 派生（`37,284 B` vs `37,020 B`） | `524e3de3fb8b1274c93e84dca7c3798f5bd96bbd` | `cdcdf1343b611f9b7d6ae0f1593806b4d2920b7b8633e970c2e89f3c26040adb` | `b4999dc08bd1e5b9d18229daf4465bd6d1620ba0` / `bd2b13ddb4a587f3a36b2d3e74cd3cc139b8fbdd53e6b791e39cd446e6fdaba3` | 托管于 `MiCode/Xiaomi_Kernel_OpenSource`（`GPL-2.0`）；文件声明 `MODULE_LICENSE("GPL")`，同目录 `Kbuild`（`GPL-2.0-only`）与 `Makefile`（`GPL-2.0`）；本地增量仅含 netlink 长度边界校验、6.18 `cb_mutex` 移除与 `INIT_WORK` 修复 |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_knock_data.c` | `EXACT_MATCH`（`7,004 B`） | `a40a39d3d679ef1313895739178b52cfe7090e2b` | `7df29937a22daf91e98197a776b6d39e3df8ecffa10d30ee5b407243ca6ae0d3` | 完全一致 | 同属 `xiaomi_touch` 模块（`Kbuild`: `GPL-2.0-only`、`Makefile`: `GPL-2.0`、`xiaomi_touch_core.c`: `MODULE_LICENSE("GPL")`） |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_operations.c` | 派生（`13,338 B` vs `12,541 B`） | `f15a74a47dc1126f97dce89dab237cf745e1390c` | `bd3a880287f420e1c77e8d5202981f0a2e27a715a27df89bec891da3bdeedd1a` | `68b691205ec5c914b97b28466516740c1ce2922d` / `a87f52c1609f4170c865dade1be50713d9ded3051a5200186287d1df86fffc27` | 同属 `xiaomi_touch` 模块（`GPL-2.0-only`）；本地增量仅含 `mmap` `pgoff`、`check_mul_overflow`、`check_add_overflow` 与范围边界校验 |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_proc.c` | 派生（`11,244 B` vs `11,482 B`） | `9949607b4edbcb3bb22a95647ac770314c2dbe84` | `8c2421e7eb49b0e1f9508cd2833dc8ccf8a9e51688174d6a6c257ff327ccbd1d` | `555d896340f9870c259c2bfcce1e38627b3c9906` / `d693f1549199a009bf9bbf80fb52cef24ecf408868de9292b488607858b00516` | 同属 `xiaomi_touch` 模块（`GPL-2.0-only`）；本地增量仅移除 `<5.17` `PDE_DATA` 兼容宏并改用纯 KMI 可用的 `KUIDT_INIT(1000)`/`KGIDT_INIT(1000)` |
| `xiaomi-modules/touch_driver/xiaomi/xiaomi_touch_sys.c` | `EXACT_MATCH`（`21,000 B`） | `1e08c6f5f8c7e1a4217014264368d3f4c66572c8` | `6df8db2582d3c1d7d94776418bb3234251a1ce19c256a6b00aba7ad775eaea48` | 完全一致 | 同属 `xiaomi_touch` 模块（`GPL-2.0-only`）；使用 `EXPORT_SYMBOL_GPL` |
| `xring-modules/drivers/connectivity/bt/linux_v2/Android.mk` | `EXACT_MATCH`（`4,982 B`） | `ffa3eda163b82164641eaa01c4b841524693c4be` | `f4c6c35b20f22fa496f3a92fc69704681ea122a397883f1454833bb387f546d7` | 完全一致 | 原样保留 `MiCode/Xiaomi_Kernel_OpenSource`（`dijun-v-oss`）上游 MediaTek 模板头；同目录 `btmtk_char_dev.c` 声明 `SPDX-License-Identifier: GPL-2.0` 与 `MODULE_LICENSE("Dual BSD/GPL")`，`btmtk_main.c` 声明 `MODULE_LICENSE("GPL")` |
| `xring-modules/drivers/connectivity/bt/linux_v2/makefile_example/ALPS/Android.mk` | `EXACT_MATCH`（`4,708 B`） | `f11b35d6541c298518b740880e0a45944454a717` | `9bd2373f4054a03ef245b4129f8f58977c63de0501a12021e902911276d51166` | 完全一致 | 同属 `bt/linux_v2` 上游公开包，原样保留 |
| `xring-modules/drivers/connectivity/wlan/core/gen4m/include/chips/coda/bellwether/wf_ds_lwtbl.h` | `EXACT_MATCH`（`179,458 B`） | `a1041d55cb4783a3411c42d8a5e195c486a9aeaf` | `352fe7d66afe796ed23e0c8d0bd93047eaa84e7f9f7a12e9a73c62e7acb5b5a2` | 完全一致 | 第 1 行已显式声明 `/* SPDX-License-Identifier: BSD-2-Clause */`（`Copyright (c) 2021 MediaTek Inc.`）；头文件保护宏内第 9-20 行保留上游历史模板注释；`gl_init.c` 声明 `MODULE_LICENSE("Dual BSD/GPL")` |
| `xring-modules/drivers/connectivity/wlan/core/gen4m/include/chips/coda/bellwether/wf_ds_uwtbl.h` | `EXACT_MATCH`（`27,230 B`） | `17cccbf2a32e291bdcbed8359af7e44ee304f8ba` | `b2160df9baedc4cdb27e4e3f72485f5edea1a5c9f1552ff263d35f27b07392e3` | 完全一致 | 第 1 行已显式声明 `/* SPDX-License-Identifier: BSD-2-Clause */`（`Copyright (c) 2021 MediaTek Inc.`）；头文件保护宏内第 9-20 行保留上游历史模板注释；`gl_init.c` 声明 `MODULE_LICENSE("Dual BSD/GPL")` |
| `xring-modules/drivers/video/venc/create_FPGA_H.sh` | `EXACT_MATCH`（`1,948 B`） | `e7ed21abe75e32979eedb14b65b7ab2410af61ba` | `24bf53853b94524147f075d75ed04ce2dda5282ff3ab9f0788cf4ab66cc4ae34` | 完全一致 | 原样保留 `MiCode/Xiaomi_Kernel_OpenSource`（`dijun-v-oss`）上游 VeriSilicon Inc. 脚本；同目录 `vcx_driver.c` 声明 `GPL-2.0 OR BSD-3-Clause` 与 `MODULE_LICENSE("GPL")`，`vcx_mmu.c` 声明 `MODULE_LICENSE("GPL")` |
| `xring-modules/drivers/video/venc/driver_load.sh` | `EXACT_MATCH`（`2,970 B`） | `a6855d5efd7cd76e1ecd0764257f3c44ec3958ed` | `83e91fa2b8753d59b90f0968cd88a8a0c24b25ad05d52c10849edba02d7b22c3` | 完全一致 | 同属 `video/venc` 上游 VeriSilicon Inc. 公开包，原样保留 |
| `xring-modules/drivers/video/venc/register/create_swreg_struct.sh` | `EXACT_MATCH`（`19,568 B`） | `e4c3bf4c9d457a646e951656ac3e1f6b4ae46e38` | `bd3799cbe7655f711b0a227f4b80084877748b2f9ce491885179a81a5ee1ebae` | 完全一致 | 同属 `video/venc` 上游 VeriSilicon Inc. 公开包，原样保留 |
| `xring-modules/drivers/video/venc/register/create_vcmdswreg_struct.sh` | `EXACT_MATCH`（`10,066 B`） | `116bcf78a2da96284e7f9926f9f3ebf176c63871` | `c61d84810edf0907148fa42d822281d0688f1af3871064b9893f576d30cb2b4f` | 完全一致 | 同属 `video/venc` 上游 VeriSilicon Inc. 公开包，原样保留 |

### 4.2 4 份 `Google Inc. All Rights Reserved` 脚本与说明文件

| 仓库路径 | 上游核验状态（`dijun-v-oss`） | Git Blob SHA-1 | 文件 SHA-256 | GPL-2.0 发布依据 |
| :--- | :--- | :--- | :--- | :--- |
| `xring-modules/drivers/video/vdec/README` | `EXACT_MATCH`（`1,582 B`） | `bf8a2bbc606cf55650ee51d4be84c7135ed02015` | `73eab70998c555dbbf4a9401b3f1a4145b8e7aacc818f5dbcfd1057b39d86d9a` | 原样保留 `Copyright 2013 Google Inc. All Rights Reserved.`；托管于 `MiCode/Xiaomi_Kernel_OpenSource`（`dijun-v-oss`，`GPL-2.0`）；同目录 `hantro_dec.c` 与 `hantro_mmu.c` 声明 `SPDX-License-Identifier: GPL-2.0` 与 `MODULE_LICENSE("GPL")` |
| `xring-modules/drivers/video/vdec/driver_load.sh` | `EXACT_MATCH`（`1,337 B`） | `743e31d20c465eea80fea4c67e2e36bc305775b7` | `592e577047940f19e1a9c4917ab7c1e9c40e1db3b0723d2d0fd1d22d0f21c432` | 同属 `video/vdec` 上游公开包（`GPL-2.0`） |
| `xring-modules/drivers/video/vdec/driver_load_sc.sh` | `EXACT_MATCH`（`691 B`） | `412e74acb8b055e851e26acfc11a43594f2f9c32` | `1b0e541217a1da5074776f097bbeed2e81c08f54598dbd2d67bdc6924cb15274` | 同属 `video/vdec` 上游公开包（`GPL-2.0`） |
| `xring-modules/drivers/video/memalloc/memalloc_load.sh` | `EXACT_MATCH`（`685 B`） | `885e526daf4e649328ea8f29efa37b5e066d289b` | `63d14f30c869f1dce209ac9b7bcf2ca603ade0421f31f52c62bea132a682265b` | 原样保留 `Copyright 2012 Google Inc. All Rights Reserved.`；托管于 `MiCode/Xiaomi_Kernel_OpenSource`（`dijun-v-oss`，`GPL-2.0`）；同目录 `memalloc.c` 声明 `SPDX-License-Identifier: GPL-2.0` 与 `MODULE_LICENSE("GPL")` |

### 4.3 纯文本参数表（`.dat` 扩展名）

| 仓库路径 | 上游核验状态（`dijun-v-oss`） | Git Blob SHA-1 | 文件 SHA-256 | 分类与说明 |
| :--- | :--- | :--- | :--- | :--- |
| `xring-modules/drivers/connectivity/bt/linux_v2/bt_power_table/btPowerTable.dat` | `EXACT_MATCH`（`1,115 B`） | `7f5acfb60608a34dd4687a66df2172e1d6c60b87` | `b9a76a9bf7a66bb556b8b0821d97078638df45ec0e3b78fd9bb6c476ea3aa533` | 纯 ASCII 蓝牙发射功率表（零 NUL 字节，非可执行配置表），逐字节原样保留自 `MiCode/Xiaomi_Kernel_OpenSource`（`dijun-v-oss` @ `0b426219a9a24b56c1593ebc84edb8a3f3b897b0`） |

## 5. 再分发原则

- 全部保留的上游文件均原样维持原始第三方版权头与目录结构，遵循 `MiCode/Xiaomi_Kernel_OpenSource` 的 `GPL-2.0-only` 再分发约定。
- 本仓自研原创文件（含 `scripts/`、`include/`、`tests/`、`tools/`、`.github/` 与 `kernel-patches/` 全部补丁文件）均已显式声明 `SPDX-License-Identifier: GPL-2.0-only`。
- 本仓库严禁存储任何独立二进制固件文件（`.ko`、`.bin`、`.fw`、`.img`、`.ta`、`.wmfw`）；所保留的固件载荷仅限第 3 节登记的 `MiCode` 上游 `GPL-2.0` C 十六进制数组头文件。
