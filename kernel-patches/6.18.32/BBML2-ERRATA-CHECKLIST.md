**English** | [简体中文](BBML2-ERRATA-CHECKLIST.zh-CN.md)

# SPDX-License-Identifier: GPL-2.0-only
# XRING O1 (dijun) K-1a BBML2 / Arm Silicon Errata & 4-Cluster Verification Checklist

## 1. Real XRING O1 Silicon MIDR Inventory (Captured from `serial-v107.txt`)

| Cluster | CPUs | Hardware `MIDR_EL1` | Core Model & Revision | Upstream Linux `supports_bbml2_noabort_list[]` Status | Arm Silicon Errata / Safety Verdict |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Cluster 0 | CPU0, CPU1 | `0x410fd801` | Cortex-A520 r0p1 (`0xD80`) | Excluded (only `A520AE 0xD88` attested) | Keep excluded pending official Arm SDEN attestation |
| Cluster 1 | CPU2, CPU3 | `0x410fd871` | Cortex-A725 r0p1 (`0xD87`) | **Allowlisted** (`MIDR_ALL_VERSIONS(MIDR_CORTEX_A725)`) | Attested safe for BBML2_NOABORT |
| Cluster 2 | CPU4..CPU7 | `0x410fd871` | Cortex-A725 r0p1 (`0xD87`) | **Allowlisted** (`MIDR_ALL_VERSIONS(MIDR_CORTEX_A725)`) | Attested safe for BBML2_NOABORT |
| Cluster 3 | CPU8, CPU9 | `0x410fd851` | Cortex-X925 r0p1 (`0xD85`) | **MUST REMAIN EXCLUDED** | **Arm Erratum #3056274 (`ARM64_ERRATUM_3056274`)**: Cortex-X925 r0p0/r0p1 BBML2 block-size transitions without full BBM can trigger **hardware livelock** |

### Additional Upstream Errata Synchronized in `0001-arm64-bbml2-errata-safe-allowlist-and-rodata-noalias.patch`
- **Cortex-X4** removed from allowlist due to Arm Erratum **#3043263** (open livelock).
- **Neoverse-V3 / V3AE** removed from allowlist due to Arm Erratum **#3053180** (open livelock).
- **C1-Ultra / C1-Premium** gated to `>= r1p1` due to Arm Erratum **#3683289**.
- **Architectural BBML3** (`ID_AA64MMFR2_EL1.BBM[55:52] >= 3`) fast-path added.

## 2. Why `rodata=noalias` (`CONFIG_ARM64_RODATA_FULL_DEFAULT_ENABLED=n`) Is the Sound Fix on XRING O1

1. Because `ARM64_HAS_BBML2_NOABORT` is a system-wide capability requiring **all** online CPUs to pass, and CPU8/9 are Cortex-X925 r0p1 (affected by Arm Erratum #3056274), naively adding Cortex-X925 to `supports_bbml2_noabort_list[]` would expose real silicon to livelock hangs.
2. In `arch/arm64/mm/mmu.c::force_pte_mapping()`, setting `CONFIG_ARM64_RODATA_FULL_DEFAULT_ENABLED=n` sets `rodata_full = false` (identical to upstream `rodata=noalias`), while `CONFIG_KFENCE_SAMPLE_INTERVAL=500` keeps `kfence_early_init = true` and `CONFIG_DEBUG_PAGEALLOC=n`.
3. Result: `force_pte_mapping()` returns `false` and `linear_map_requires_bbml2 = false`, restoring **2 MB PMD / 32 MB CON BLK / 1 GB PUD block mappings** across the entire 16 GB linear map (eliminating ~4.19M 4 KB PTEs, saving ~32 MiB page-table RAM and reducing dTLB misses) with **zero BBML2 livelock risk**, **zero KMI drift**, and full retention of `CONFIG_STRICT_KERNEL_RWX=y`, `CONFIG_STRICT_MODULE_RWX=y`, and `ro NX` kernel text linear alias protection (`mark_linear_text_alias_ro()`).
4. Dynamically overridable at boot via kernel cmdline `rodata=on` without reflashing.

## 3. L4 On-Device Pre-Flight & Post-Flash Read-Only Verification Commands (For Coordinator L4 Scheduling)

```sh
# Pre-flight (read-only): verify all 4 physical clusters (2+2+4+2 per O1_cpu.dtsi / OS4 base.dts cpu-map)
# Note: Linux 6.18.32 cpuinfo.c only exposes midr_el1/revidr_el1/aidr_el1 in sysfs, and cpufeature.c marks
# ID_AA64MMFR2_EL1.BBM[55:52] FTR_HIDDEN (must read via dmesg / EL1 read_cpuid(ID_AA64MMFR2_EL1)).
for c in 0 2 4 8; do
  echo "=== CPU${c} ==="
  cat /sys/devices/system/cpu/cpu${c}/regs/identification/midr_el1
  cat /sys/devices/system/cpu/cpu${c}/regs/identification/revidr_el1
done
dmesg | grep -iE 'CPU features|ID_AA64MMFR|BBM|errata' | head -n 40
grep -E 'MemTotal|MemAvailable|PageTables' /proc/meminfo

# Post-flash single-slot boot_b verification:
# 1. Confirm PMD/PUD block mappings restored in linear map & kernel text linear alias remains ro NX:
grep -A 25 'Linear Mapping start' /sys/kernel/debug/kernel_page_tables
# 2. Confirm PageTables drops ~32 MiB and MemAvailable increases ~32 MiB vs stock baseline:
grep -E 'MemTotal|MemAvailable|PageTables' /proc/meminfo
```
