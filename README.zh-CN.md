[English](README.md) | **简体中文**

# xiaomi-xring-o1-kernel-modules

[![CI 状态](https://github.com/Hi-Jiajun/xiaomi-xring-o1-kernel-modules/actions/workflows/ci-offline-gates.yml/badge.svg)](https://github.com/Hi-Jiajun/xiaomi-xring-o1-kernel-modules/actions/workflows/ci-offline-gates.yml) [![最新版本](https://img.shields.io/github/v/release/Hi-Jiajun/xiaomi-xring-o1-kernel-modules?include_prereleases&label=%E7%89%88%E6%9C%AC)](https://github.com/Hi-Jiajun/xiaomi-xring-o1-kernel-modules/releases) [![开源许可证：GPL-2.0-only](https://img.shields.io/badge/%E8%AE%B8%E5%8F%AF%E8%AF%81-GPL--2.0--only-23644C)](LICENSE) [![官方文档站](https://img.shields.io/badge/%E6%96%87%E6%A1%A3-PaeoniaOS_%E4%B8%AD%E6%96%87%E9%97%A8%E6%88%B7-D62846)](https://paeoniaos.github.io/docs/zh/devices/xiaomi-dijun)

> **官方文档专题**：[Xiaomi 15S Pro（`dijun` / 玄戒 `XRING O1`）开源硬件轨：PaeoniaOS 文档站](https://paeoniaos.github.io/docs/zh/devices/xiaomi-dijun)  
> **零独立二进制固件**：本仓不包含任何独立二进制固件或闭源制品（`.ko` / `.bin` / `.img` / `.ta`），仅保留经 [`THIRD_PARTY_PROVENANCE.zh-CN.md`](THIRD_PARTY_PROVENANCE.zh-CN.md) 核验的 `MiCode` 上游 `GPL-2.0` MCU 固件 C 十六进制数组头文件与纯文本参数表。

面向小米玄戒 `XRING O1` SoC 平台（`dijun` / `violin`，ARMv9.2-A `Cortex-A520` / `Cortex-A725` / `Cortex-X925`，兼容 Linux `6.18.32-4k` 基线与 `6.18.67-4k` LTS 演进）的操作系统中立内核驱动模块、零 KMI 漂移补丁栈与四层离线验证体系（零独立二进制固件，仅保留经上游核验的 `GPL-2.0` C 数组头文件）。

---

## 1. 仓库目录结构

| 目录 | 核心职责 |
| :--- | :--- |
| `xring-modules/` | 源自 `dijun-v-oss` 的玄戒 `XRING O1` 核心 SoC 驱动源码骨架（已修复 18 处扁平化相对软链接）。 |
| `xiaomi-modules/` | 源自 `dijun-v-oss` 的小米平台、MCA 快充与外设驱动骨架。 |
| `graphics/` | 玄戒 `XRING O1` DPU 显示硬件寄存器抽象层（`dpu_hw/`）。 |
| `platform/` | 玄戒 `XRING O1` VPU 与片上 IP 平台 UAPI 及寄存器头文件（`platform/O1/`）。 |
| `xring-uapi/` | 玄戒内核态与用户态共享 UAPI 头文件。 |
| `configs/` | 纯文本模块编译清单与 defconfig 配置片段（零 sepolicy 与预编译二进制）。 |
| `sibling-recovered/` | 15 份经核验的 MiCode 同源分支 `GPL-2.0-only` 找回模块及 `violin-v-oss` `x_sys_pm.c`，附完整 SHA-256 溯源清单（`MANIFEST.json`；已剔除厂商 UFS 固件十六进制数组）。 |
| `kernel-patches/` | 零 KMI 漂移 Linux `6.18.32-4k / 6.18.67-4k LTS` 补丁栈（`6.18.32/` 含 BBML2/BBML3 硅片勘误白名单、`rodata=noalias` 块映射与容器 KABI 栈；`mt6639-r2/` 共存/netns/卸载补丁）。 |
| `scripts/` | 软链接校验修复、同源模块溯源拉取、仓库卫生与 DCO 门禁、隔离 `6.18.32-4k` kbuild 引导、Linux 7.x K7 就绪度审计与 L1-L3 离线验证调度器。 |
| `tests/` | L1 宿主机四模单元测试（`Normal`/`ASan+UBSan+LSan`/`TSan`/`Fortify3`，含 `tests/host/` 新增的 `dp_link_status_618`、`r8r8_lane_e` 与 `wave_h1b_hw_native` 三组宿主单测）与原生 Linux KUnit 套件（`tests/kunit/xring_o1_kunit_suite.c`）及内核自测模块、L2 编译期 `_Static_assert` ABI 布局断言，以及 L3 黄金协议向量回放与 4 核 SMP QEMU `6.18.32-4k` 压测夹具。 |

---

## 2. 硬性合规边界与离线门禁

- **四大硬性边界**：零独立二进制固件文件（`.ko`/`.bin`/`.img`/`.ta`）、零超大原厂 UFS 固件数组（`>3 MiB`，如 `HG_HBL190_1001.h`/`XBSTOR_UFS2_2_0316.h`）、零设备树重复（设备树唯一归口 [`Hi-Jiajun/xiaomi-dijun-devicetree`](https://github.com/Hi-Jiajun/xiaomi-dijun-devicetree)），以及零真实设备隐私标识；仅保留经 [`THIRD_PARTY_PROVENANCE.zh-CN.md`](THIRD_PARTY_PROVENANCE.zh-CN.md) 逐字节核验的 `MiCode` 上游 `GPL-2.0` MCU 固件 C 数组头文件与纯文本参数表。
- **软链接与 K7 演进校验**：通过 `scripts/fix_oss_symlinks.py` 与 `scripts/audit_k7_readiness.py` 离线校验零断链，并对厂商子树增量修改强制执行 SPDX 许可证头合规检查。
- **验证层级分工（PR CI vs 发布前全量门禁）**：PR 必需检查（`.github/workflows/ci-offline-gates.yml`）覆盖软链接自测、`check_repo_hygiene.py --check-dco` 与 `scripts/run_l1_l2_l3_gates.py --l1-only`（CI 离线模式，涵盖 L1 宿主安全与单元测试 + L2 静态 `_Static_assert`/K7 断言 + L3 离线黄金协议向量回放，无需完整内核源码树）；基于已编译 `.ko` 产物的可选 KCFI/ABI 门禁（`--ko-dir` / `--kcfi-gate` / `--abi-gate`）、原生 Linux KUnit 与 4 核 SMP QEMU 压测在发布前于本地开发机全量执行。

---

## 3. 快速上手（离线门禁验证）

```bash
# 1. 软链接自测与全仓零断链检查
python3 -B scripts/fix_oss_symlinks.py --self-test
python3 -B scripts/fix_oss_symlinks.py --check --root .

# 2. 全仓卫生、SPDX 许可证与 DCO 1.1 门禁
python3 -B scripts/check_repo_hygiene.py --root . --check-dco

# 3. 运行与 PR CI 对齐的离线模式（L1 宿主安全/单元测试 + L2 静态结构断言 + L3 离线黄金回放，无需完整内核源码树）
python3 -B scripts/run_l1_l2_l3_gates.py --l1-only --out-dir .build_tmp/gate-out

# 4. 运行发布前完整 L1-L3 离线验证门禁（本地工作站；如有已编 .ko 可附加 --ko-dir / --kcfi-gate / --abi-gate / --our-symvers）
python3 -B scripts/run_l1_l2_l3_gates.py --out-dir .build_tmp/gate-out
```

---

## 4. 相关仓库

- **官方文档站点**：[Xiaomi 15S Pro（`dijun` / 玄戒 `XRING O1`）开源驱动专题](https://paeoniaos.github.io/docs/zh/devices/xiaomi-dijun)
- **基础设备树与 KMI 基线**：[`Hi-Jiajun/xiaomi-dijun-devicetree`](https://github.com/Hi-Jiajun/xiaomi-dijun-devicetree)
- **PaeoniaOS 内核与硬件适配仓**：[`PaeoniaOS-Devices/xiaomi-xring-o1-kernel`](https://github.com/PaeoniaOS-Devices/xiaomi-xring-o1-kernel)、[`PaeoniaOS-Devices/xiaomi-xring-o1-bsp`](https://github.com/PaeoniaOS-Devices/xiaomi-xring-o1-bsp) 与 [`PaeoniaOS/gki-sdk`](https://github.com/PaeoniaOS/gki-sdk)
- **配套用户态驱动、固件工具与无线研究**：[`Hi-Jiajun/xiaomi-xring-o1-user-drivers`](https://github.com/Hi-Jiajun/xiaomi-xring-o1-user-drivers)、[`Hi-Jiajun/xiaomi-xring-o1-firmware`](https://github.com/Hi-Jiajun/xiaomi-xring-o1-firmware) 与 [`Hi-Jiajun/mt6639-wifi7-dijun`](https://github.com/Hi-Jiajun/mt6639-wifi7-dijun)

---

## 5. 开源许可证与合规

- **开源协议**：`GPL-2.0-only`（全文见 [`LICENSE`](LICENSE)）。
- **第三方上游溯源与合规台账**：全部 MiCode 官方公开上游驱动头文件与嵌入式数组头文件的逐字节溯源、许可依据及排除清单见 [`THIRD_PARTY_PROVENANCE.zh-CN.md`](THIRD_PARTY_PROVENANCE.zh-CN.md)（英文版 [`THIRD_PARTY_PROVENANCE.md`](THIRD_PARTY_PROVENANCE.md) 与 [`sibling-recovered/MANIFEST.json`](sibling-recovered/MANIFEST.json)）。
- **DCO 1.1 签名**：所有提交必须包含 `Signed-off-by:` 签署行（详见 [`CONTRIBUTING.zh-CN.md`](CONTRIBUTING.zh-CN.md) 与 [`CONTRIBUTING.md`](CONTRIBUTING.md)）。
- **非官方声明**：本项目为独立开源工程，与小米科技及各芯片厂商无隶属或背书关系，文中硬件型号与芯片代号仅用于兼容说明。
