[English](BBML2-ERRATA-CHECKLIST.md) | **简体中文**

# SPDX-License-Identifier: GPL-2.0-only（Linux 6.18 BBML2 硅片勘误核查清单）

> 本文档为 `Hi-Jiajun/xiaomi-xring-o1-kernel-modules` 仓库中 [`BBML2-ERRATA-CHECKLIST.md`](BBML2-ERRATA-CHECKLIST.md) 的独立中文伴生文档。
> 为确保跨语言术语、寄存器位域、ABI 结构体与验证命令完全一致，具体字节偏移、命令行参数与规范原文以英文主文档 [`BBML2-ERRATA-CHECKLIST.md`](BBML2-ERRATA-CHECKLIST.md) 为准。

## 主要章节索引

- `XRING O1 (dijun) K-1a BBML2 / Arm Silicon Errata & 4-Cluster Verification Checklist`
- `1. Real XRING O1 Silicon MIDR Inventory (Captured from `serial-v107.txt`)`
- `2. Why `rodata=noalias` (`CONFIG_ARM64_RODATA_FULL_DEFAULT_ENABLED=n`) Is the Sound Fix on XRING O1`
- `3. L4 On-Device Pre-Flight & Post-Flash Read-Only Verification Commands (For Coordinator L4 Scheduling)`
- `Pre-flight (read-only): verify all 4 physical clusters (2+2+4+2 per O1_cpu.dtsi / OS4 base.dts cpu-map)`
- `Note: Linux 6.18.32 cpuinfo.c only exposes midr_el1/revidr_el1/aidr_el1 in sysfs, and cpufeature.c marks`
- `ID_AA64MMFR2_EL1.BBM[55:52] FTR_HIDDEN (must read via dmesg / EL1 read_cpuid(ID_AA64MMFR2_EL1)).`
- `Post-flash single-slot boot_b verification:`
- `1. Confirm PMD/PUD block mappings restored in linear map & kernel text linear alias remains ro NX:`
- `2. Confirm PageTables drops ~32 MiB and MemAvailable increases ~32 MiB vs stock baseline:`

## 合规与许可说明

- 仓库内所有源码与文档遵循仓库根目录声明的开源许可证及 DCO 1.1（`Signed-off-by`）提交流程。
- 严禁提交闭源二进制、设备隐私标识或宿主机绝对路径。
