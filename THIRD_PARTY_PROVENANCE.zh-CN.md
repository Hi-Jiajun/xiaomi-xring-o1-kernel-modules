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
| `sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/inc/sc96231_fw.h` | `violin-v-oss` (`99a9aff00a28`) | `fdd7aa0cd618fec7b8f8ee8556d0e0da5f7207c6` | `d59c557364e95970681aff2302755e441c0dc04aafb9efc23120592cf476feb7` | 文件头无 SPDX；托管于 `MiCode/Xiaomi_Kernel_OpenSource`（`common-gki/COPYING`，`GPL-2.0`）；同模块 `sc96231_tx.c`、`sc96231_mtp_program.c` 与 `Kbuild` 均声明 `SPDX-License-Identifier: GPL-2.0` 与 `MODULE_LICENSE("GPL v2")` | 被 `sc96231_tx.c:36` 无宏保护直接 `#include`（`SC96231_FIRMWARE[][32768]`）用于编译 `sc96231_comp.ko`，并登记于 `sibling-recovered/MANIFEST.json`；原样保留以保障可构建性并避免空载荷误刷损坏硬件 MTP |
| `sibling-recovered/violin-v-oss/xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx/inc/sc96231_pgm.h` | `violin-v-oss` (`99a9aff00a28`) | `f7883f39d18abe40c32af3a2fad574fce9f72f93` | `948327fa840e4aea3eb9e3fd4c5caf1e7dec934e5c68584b5f5e208f63d44812` | 文件头无 SPDX；同属 `violin-v-oss` `GPL-2.0` 模块（`1,509 B` 数组） | 被 `sc96231_mtp_program.c:37` 无宏保护直接 `#include` |
| `xring-modules/drivers/fts_spi/fts_limits.h` | `dijun-v-oss` (`0b426219a9a2`) | `2bd1059dd2d5c9518f7756dff0c4ca343e9f7cdf` | `d703b3b6d5d6b370de256f2788e6a3bc2839f774764a6601f9eba9b1d9061f6f` | 文件头无 SPDX；同目录 `fts.c`/`fts.h` 声明 `GPL-2.0` 与 `MODULE_LICENSE("GPL")` | 纯 ASCII 产测阈值 CSV 表（`16,725 B`，0 非 ASCII 字节，`*STOP_ON_FAIL...`），非可执行固件，且受 `#ifdef LIMITS_H_FILE` 保护 |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc9625_tx/inc/sc9625_fw.h` | `dijun-v-oss` (`0b426219a9a2`) | `26ea2cc92e301f0e23ea7764a5d0608238c2f7a4` | `9136712423522c12cba051fdd9ad0723367df8e1fcc564851ea09d7a500f39b1` | 显式声明 `SPDX-License-Identifier: GPL-2.0` | 被 `sc9625_tx.c` 无宏保护直接 `#include`（`sc9625_comp.ko`） |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96281/inc/sc96281_firmware.h` | `dijun-v-oss` (`0b426219a9a2`) | `25222a595deb510f5f1980cd23b5f0c28cd4a58c` | `0ba0ae94047e7e124b5d28cad97538ea8aeaec847b8842990a2b71b1a26a0cd0` | 显式声明 `SPDX-License-Identifier: GPL-2.0` | 被 `sc96281_charger.c` 直接 `#include` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/inc/fw_update_nu1652.h` | `dijun-v-oss` (`0b426219a9a2`) | `1268cb16264cce631d0967ad12e74c171c8bb35d` | `15158cb34773c4487a8954ff17c185815b701925bc234eab1872c8138d1c5a0d` | 显式声明 `SPDX-License-Identifier: GPL-2.0` | 被 `nuvolta_1652.ko` 直接 `#include` |
| `xiaomi-modules/mca/mca_hardware_ic/wireless_ic/nuvolta_1652/inc/fw_update_nu1661.h` | `dijun-v-oss` (`0b426219a9a2`) | `ef577fb742bd34e42c601033c5f3a65e2960fe3c` | `6806718deefd344c4e473327173315ab0bea5075842d5390f219d74bc0723986` | 显式声明 `SPDX-License-Identifier: GPL-2.0` | 被 `nuvolta_1652.ko` 直接 `#include` |
| `xring-modules/drivers/pci/dwc_c20pcie4_phy_x2_ns_pcs_raw_ref_100m_ext_rom.h` | `dijun-v-oss` (`0b426219a9a2`) | `c73afbbe2780cd3c6b99fb9eab2bea497fe709dd` | `8f8bda680d8875efc8ebbaeb316c057d27df3c3ad2d931fc5feb48521782cfd1` | 显式声明 `SPDX-License-Identifier: GPL-2.0-only` | PCIe PHY ROM 表（`20,480` 个 `u16` 字） |
| `xring-modules/drivers/usb/combophy_fw.h` | `dijun-v-oss` (`0b426219a9a2`) | `ac5ae29ffb60006eb2a02539f616de49a0219fb7` | `78b889156ce158f7de4eeb98a8f5fbc8cd8590709f90988b9e857027f2dce65e` | 显式声明 `SPDX-License-Identifier: GPL-2.0+` | USB ComboPHY 固件表（`20,480` 个 `u16` 字） |

## 4. 再分发原则

- 全部保留的上游文件均原样维持原始版权头与目录结构，遵循 `MiCode/Xiaomi_Kernel_OpenSource` 的 `GPL-2.0` 再分发约定。
- 本仓库严禁存储任何专有二进制文件（`.ko`、`.bin`、`.fw`、`.img`、`.ta`、`.wmfw`）。
