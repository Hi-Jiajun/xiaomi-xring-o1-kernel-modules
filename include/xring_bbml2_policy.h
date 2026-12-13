/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * XRING O1 K-1a BBML2_NOABORT / BBML3 Errata-Safe Policy & Linear-Map Logic
 *
 * Mirrors kernel-patches/6.18.32/0001-arm64-bbml2-errata-safe-allowlist-and-rodata-noalias.patch
 * so both host tri-mode tests and in-kernel KUnit tests verify identical logic.
 */
#ifndef _XRING_BBML2_POLICY_H_
#define _XRING_BBML2_POLICY_H_

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef uint32_t u32;
typedef uint64_t u64;
#endif

#define XRING_MIDR_IMPL_SHIFT   24U
#define XRING_MIDR_VAR_SHIFT    20U
#define XRING_MIDR_PART_SHIFT   4U
#define XRING_MIDR_REV_SHIFT    0U

#define XRING_MIDR_MODEL(imp, part) \
	(((u32)(imp) << XRING_MIDR_IMPL_SHIFT) | ((u32)(part) << XRING_MIDR_PART_SHIFT))

#define XRING_MIDR_MODEL_MASK   0xFF00FFF0U
#define XRING_MIDR_REV_MASK     0x00F0000FU

#define XRING_MIDR_IMP_ARM      0x41U
#define XRING_MIDR_IMP_NVIDIA   0x4EU
#define XRING_MIDR_IMP_AMPERE   0xC0U

/* Real XRING O1 (dijun) silicon MIDR_EL1 values from serial-v107.txt */
#define XRING_O1_MIDR_A520_R0P1 0x410FD801U /* CPU0..1: Cortex-A520 r0p1 */
#define XRING_O1_MIDR_A725_R0P1 0x410FD871U /* CPU2..7: Cortex-A725 r0p1 */
#define XRING_O1_MIDR_X925_R0P1 0x410FD851U /* CPU8..9: Cortex-X925 r0p1 (Arm erratum #3056274) */

/* Reference Arm / partner part numbers */
#define XRING_PART_CORTEX_X4      0xD82U /* Excluded: Arm erratum #3043263 */
#define XRING_PART_NEOVERSE_V3    0xD84U /* Excluded: Arm erratum #3053180 */
#define XRING_PART_NEOVERSE_V3AE  0xD83U /* Excluded: Arm erratum #3053180 */
#define XRING_PART_CORTEX_X925    0xD85U /* Excluded r0p0/r0p1: Arm erratum #3056274 */
#define XRING_PART_CORTEX_A520    0xD80U /* Excluded: pending Arm SDEN */
#define XRING_PART_CORTEX_A520AE  0xD88U /* Attested safe */
#define XRING_PART_CORTEX_A715    0xD4DU /* Attested safe */
#define XRING_PART_CORTEX_A720AE  0xD89U /* Attested safe */
#define XRING_PART_CORTEX_A725    0xD87U /* Attested safe */
#define XRING_PART_NEOVERSE_N3    0xD8EU /* Attested safe */
#define XRING_PART_C1_NANO        0xD8AU /* Attested safe */
#define XRING_PART_C1_PRO         0xD8BU /* Attested safe */
#define XRING_PART_C1_ULTRA       0xD8CU /* Safe >= r1p1 (erratum #3683289) */
#define XRING_PART_C1_PREMIUM     0xD90U /* Safe >= r1p1 (erratum #3683289) */
#define XRING_PART_NVIDIA_OLYMPUS 0x010U
#define XRING_PART_AMPERE1        0xAC3U
#define XRING_PART_AMPERE1A       0xAC4U

#define XRING_MMFR2_BBM_SHIFT     52U
#define XRING_MMFR2_BBM_MASK      0xFULL
#define XRING_MMFR2_BBM_LEVEL3    3U

struct xring_midr_range {
	u32 model;
	u32 rv_min;
	u32 rv_max;
};

static inline u32 xring_midr_rev_val(u32 var, u32 rev)
{
	return ((var & 0xFU) << XRING_MIDR_VAR_SHIFT) | (rev & 0xFU);
}

static inline u32 xring_midr_extract_rv(u32 midr)
{
	return midr & XRING_MIDR_REV_MASK;
}

static inline u32 xring_mmfr2_extract_bbm(u64 id_aa64mmfr2_el1)
{
	return (u32)((id_aa64mmfr2_el1 >> XRING_MMFR2_BBM_SHIFT) & XRING_MMFR2_BBM_MASK);
}

static inline bool xring_cpu_supports_bbml2_noabort(u32 midr, u64 id_aa64mmfr2_el1)
{
	static const struct xring_midr_range allow_list[] = {
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_NVIDIA, XRING_PART_NVIDIA_OLYMPUS), 0U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_AMPERE, XRING_PART_AMPERE1),        0U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_AMPERE, XRING_PART_AMPERE1A),       0U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_CORTEX_A520AE),     0U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_CORTEX_A715),       0U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_CORTEX_A720AE),     0U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_CORTEX_A725),       0U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_NEOVERSE_N3),       0U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_C1_NANO),           0U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_C1_PRO),            0U, XRING_MIDR_REV_MASK },
		/* Erratum #3683289 fixed in r1p1 */
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_C1_ULTRA),
		  (1U << XRING_MIDR_VAR_SHIFT) | 1U, XRING_MIDR_REV_MASK },
		{ XRING_MIDR_MODEL(XRING_MIDR_IMP_ARM, XRING_PART_C1_PREMIUM),
		  (1U << XRING_MIDR_VAR_SHIFT) | 1U, XRING_MIDR_REV_MASK },
	};
	u32 model = midr & XRING_MIDR_MODEL_MASK;
	u32 rv = xring_midr_extract_rv(midr);
	size_t i;

	if (xring_mmfr2_extract_bbm(id_aa64mmfr2_el1) >= XRING_MMFR2_BBM_LEVEL3)
		return true;

	for (i = 0; i < sizeof(allow_list) / sizeof(allow_list[0]); i++) {
		if (model == allow_list[i].model &&
		    rv >= allow_list[i].rv_min &&
		    rv <= allow_list[i].rv_max)
			return true;
	}
	return false;
}

static inline bool xring_system_supports_bbml2_noabort(const u32 *midrs,
						       const u64 *mmfr2s,
						       size_t nr_cpus)
{
	size_t i;

	if (!midrs || !mmfr2s || nr_cpus == 0)
		return false;

	for (i = 0; i < nr_cpus; i++) {
		if (!xring_cpu_supports_bbml2_noabort(midrs[i], mmfr2s[i]))
			return false;
	}
	return true;
}

/* Mirrors arch/arm64/mm/mmu.c::force_pte_mapping() */
static inline bool xring_force_pte_mapping(bool debug_pagealloc,
					   bool system_bbml2_noabort,
					   bool rodata_full,
					   bool kfence_early_init,
					   bool is_realm_world)
{
	if (debug_pagealloc)
		return true;
	if (system_bbml2_noabort)
		return false;
	return rodata_full || (!kfence_early_init) || is_realm_world;
}

#endif /* _XRING_BBML2_POLICY_H_ */
