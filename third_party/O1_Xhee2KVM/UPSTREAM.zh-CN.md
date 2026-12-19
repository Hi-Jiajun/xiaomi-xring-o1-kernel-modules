[English](UPSTREAM.md) | **简体中文**

# O1_Xhee2KVM Upstream Provenance and dijun Minimal Safe Port（UPSTREAM 中文伴生说明）

> 本文档为 `Hi-Jiajun/xiaomi-xring-o1-kernel-modules` 仓库中 [`UPSTREAM.md`](UPSTREAM.md) 的独立中文伴生文档。
> 为确保跨语言术语、寄存器位域、ABI 结构体与验证命令完全一致，具体字节偏移、命令行参数与规范原文以英文主文档 [`UPSTREAM.md`](UPSTREAM.md) 为准。

## 主要章节索引

- `Upstream Metadata`
- `Directory Layout`
- `Default Opt-In Isolation Policy`
- `Compile-Time Cropped Subsystems (vs Upstream v0.16)`
- `Hardened P0 Fixes in `dijun/``

## 合规与许可说明

- 仓库内所有源码与文档遵循仓库根目录声明的开源许可证及 DCO 1.1（`Signed-off-by`）提交流程。
- 严禁提交闭源二进制、设备隐私标识或宿主机绝对路径。
