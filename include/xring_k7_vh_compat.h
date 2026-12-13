/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * XRING O1 (dijun) Zero-Overhead Android Vendor Hooks Compatibility Layer
 *
 * Centralizes Android GKI vendor hook (vh / rvh) registration, priority
 * registration, unregistration, Class-B debug/telemetry hook gating, and
 * dynamic tracepoint hook attachment for Linux 6.18.32-4k -> AOSP
 * android18-7.3 LTS / upstream Linux 7.x portability.
 *
 * Compilation modes:
 *  1. Production GKI mode (CONFIG_ANDROID_VENDOR_HOOKS enabled and
 *     XRING_K7_DISABLE_VENDOR_HOOKS not enabled):
 *       - Expands 1:1 to exact register_trace_<hook> / unregister_trace_<hook>
 *         / register_trace_prio_<hook> calls with zero extra instructions,
 *         zero KMI/CRC drift, and identical KCFI typeids.
 *       - Does not include <linux/printk.h> or any extra kernel headers so
 *         driver-local pr_fmt and DWARF/gendwarfksyms graphs are untouched.
 *  2. Decoupled / Non-GKI / Linux 7.x forward mode (!CONFIG_ANDROID_VENDOR_HOOKS
 *     or XRING_K7_DISABLE_VENDOR_HOOKS enabled):
 *       - References callback/context/tracepoint expressions in an unevaluated
 *         dead ternary branch and returns 0 through a static inline helper:
 *           * Zero __tracepoint_android_* ELF UND symbols are emitted.
 *           * Zero runtime side-effect evaluation of data/prio/tp expressions.
 *           * Static probe callbacks (and private helpers only referenced by
 *             them) do not trigger -Werror=unused-function and are DCE'd.
 *           * Both checked (`ret = XRING_VH_REGISTER(...)`) and unchecked
 *             statement calls (`XRING_VH_REGISTER(...);`) compile cleanly
 *             under -Wall -Wextra -Werror -Wunused-value.
 *           * Guarded #include <trace/hooks/<domain>.h> blocks are omitted.
 *  3. Optional Class-B debug/telemetry hook gate:
 *       - Enabling CONFIG_XRING_K7_DISABLE_DEBUG_VENDOR_HOOKS or
 *         XRING_K7_DISABLE_DEBUG_VENDOR_HOOKS disables only Class-B debug,
 *         logging, and statistics hooks (XRING_VH_*_DBG) while preserving
 *         Class-A functional hooks.
 */
#ifndef _XRING_K7_VH_COMPAT_H_
#define _XRING_K7_VH_COMPAT_H_

#ifdef __KERNEL__

/*
 * Pure arithmetic preprocessor truth test supporting empty (`#define FOO`),
 * bare `-DFOO`, `1`, `(1)`, `2`, `-1`, `0`, `(0)`, `0U`, `1-1`, `-1+1` with
 * zero token pasting (`##`) so parenthesized macro values like `(1)` never
 * trigger invalid preprocessing token errors.
 */
#define __XRING_VH_FLAG_ENABLED(_x) \
	(((_x + 0) != 0) || (((0 - _x - 1) == 1) && ((2 * _x + 1) == 2)))

#if defined(XRING_K7_DISABLE_VENDOR_HOOKS)
#if __XRING_VH_FLAG_ENABLED(XRING_K7_DISABLE_VENDOR_HOOKS)
#define __XRING_K7_VH_FORCE_DISABLED		1
#else
#define __XRING_K7_VH_FORCE_DISABLED		0
#endif
#else
#define __XRING_K7_VH_FORCE_DISABLED		0
#endif

#if defined(CONFIG_ANDROID_VENDOR_HOOKS)
#if __XRING_VH_FLAG_ENABLED(CONFIG_ANDROID_VENDOR_HOOKS)
#define __XRING_K7_VH_CFG_ENABLED		1
#else
#define __XRING_K7_VH_CFG_ENABLED		0
#endif
#else
#define __XRING_K7_VH_CFG_ENABLED		0
#endif

#if __XRING_K7_VH_CFG_ENABLED && !__XRING_K7_VH_FORCE_DISABLED
#define XRING_K7_USE_VENDOR_HOOKS		1
#else
#define XRING_K7_USE_VENDOR_HOOKS		0
#endif

#if defined(CONFIG_XRING_K7_DISABLE_DEBUG_VENDOR_HOOKS)
#if __XRING_VH_FLAG_ENABLED(CONFIG_XRING_K7_DISABLE_DEBUG_VENDOR_HOOKS)
#define __XRING_K7_VH_CFG_DBG_DISABLED		1
#else
#define __XRING_K7_VH_CFG_DBG_DISABLED		0
#endif
#else
#define __XRING_K7_VH_CFG_DBG_DISABLED		0
#endif

#if defined(XRING_K7_DISABLE_DEBUG_VENDOR_HOOKS)
#if __XRING_VH_FLAG_ENABLED(XRING_K7_DISABLE_DEBUG_VENDOR_HOOKS)
#define __XRING_K7_VH_USR_DBG_DISABLED		1
#else
#define __XRING_K7_VH_USR_DBG_DISABLED		0
#endif
#else
#define __XRING_K7_VH_USR_DBG_DISABLED		0
#endif

#if XRING_K7_USE_VENDOR_HOOKS && !__XRING_K7_VH_CFG_DBG_DISABLED && !__XRING_K7_VH_USR_DBG_DISABLED
#define XRING_K7_USE_DEBUG_VENDOR_HOOKS		1
#else
#define XRING_K7_USE_DEBUG_VENDOR_HOOKS		0
#endif

#if !XRING_K7_USE_VENDOR_HOOKS || !XRING_K7_USE_DEBUG_VENDOR_HOOKS
static inline int __xring_k7_vh_noop_0(void)
{
	return 0;
}
#endif

/*
 * Class-A (and general) Android Vendor Hook registration & teardown wrappers.
 * In production GKI mode (XRING_K7_USE_VENDOR_HOOKS == 1), these expand 1:1
 * to native register_trace_<hook> / unregister_trace_<hook> calls.
 */
#if XRING_K7_USE_VENDOR_HOOKS

#define XRING_VH_REGISTER(hook, probe, data) \
	register_trace_##hook((probe), (data))

#define XRING_VH_REGISTER_PRIO(hook, probe, data, prio) \
	register_trace_prio_##hook((probe), (data), (prio))

#define XRING_VH_UNREGISTER(hook, probe, data) \
	unregister_trace_##hook((probe), (data))

#define XRING_VH_PROBE_REGISTER_TP(tp, probe, data) \
	tracepoint_probe_register((tp), (probe), (data))

#define XRING_VH_PROBE_UNREGISTER_TP(tp, probe, data) \
	tracepoint_probe_unregister((tp), (probe), (data))

#else /* !XRING_K7_USE_VENDOR_HOOKS */

#define XRING_VH_REGISTER(hook, probe, data) \
	((void)(0 ? ((void)(probe), (void)(data), 0) : 0), __xring_k7_vh_noop_0())

#define XRING_VH_REGISTER_PRIO(hook, probe, data, prio) \
	((void)(0 ? ((void)(probe), (void)(data), (void)(prio), 0) : 0), __xring_k7_vh_noop_0())

#define XRING_VH_UNREGISTER(hook, probe, data) \
	((void)(0 ? ((void)(probe), (void)(data), 0) : 0), __xring_k7_vh_noop_0())

#define XRING_VH_PROBE_REGISTER_TP(tp, probe, data) \
	((void)(0 ? ((void)(tp), (void)(probe), (void)(data), 0) : 0), __xring_k7_vh_noop_0())

#define XRING_VH_PROBE_UNREGISTER_TP(tp, probe, data) \
	((void)(0 ? ((void)(tp), (void)(probe), (void)(data), 0) : 0), __xring_k7_vh_noop_0())

#endif /* XRING_K7_USE_VENDOR_HOOKS */

/*
 * Class-B debug, logging, and telemetry Android Vendor Hook wrappers.
 * Independently disableable via CONFIG_XRING_K7_DISABLE_DEBUG_VENDOR_HOOKS or
 * XRING_K7_DISABLE_DEBUG_VENDOR_HOOKS while keeping Class-A hooks active.
 */
#if XRING_K7_USE_DEBUG_VENDOR_HOOKS

#define XRING_VH_REGISTER_DBG(hook, probe, data) \
	register_trace_##hook((probe), (data))

#define XRING_VH_REGISTER_PRIO_DBG(hook, probe, data, prio) \
	register_trace_prio_##hook((probe), (data), (prio))

#define XRING_VH_UNREGISTER_DBG(hook, probe, data) \
	unregister_trace_##hook((probe), (data))

#define XRING_VH_PROBE_REGISTER_TP_DBG(tp, probe, data) \
	tracepoint_probe_register((tp), (probe), (data))

#define XRING_VH_PROBE_UNREGISTER_TP_DBG(tp, probe, data) \
	tracepoint_probe_unregister((tp), (probe), (data))

#else /* !XRING_K7_USE_DEBUG_VENDOR_HOOKS */

#define XRING_VH_REGISTER_DBG(hook, probe, data) \
	((void)(0 ? ((void)(probe), (void)(data), 0) : 0), __xring_k7_vh_noop_0())

#define XRING_VH_REGISTER_PRIO_DBG(hook, probe, data, prio) \
	((void)(0 ? ((void)(probe), (void)(data), (void)(prio), 0) : 0), __xring_k7_vh_noop_0())

#define XRING_VH_UNREGISTER_DBG(hook, probe, data) \
	((void)(0 ? ((void)(probe), (void)(data), 0) : 0), __xring_k7_vh_noop_0())

#define XRING_VH_PROBE_REGISTER_TP_DBG(tp, probe, data) \
	((void)(0 ? ((void)(tp), (void)(probe), (void)(data), 0) : 0), __xring_k7_vh_noop_0())

#define XRING_VH_PROBE_UNREGISTER_TP_DBG(tp, probe, data) \
	((void)(0 ? ((void)(tp), (void)(probe), (void)(data), 0) : 0), __xring_k7_vh_noop_0())

#endif /* XRING_K7_USE_DEBUG_VENDOR_HOOKS */

#else /* !__KERNEL__ */

/* Pure metadata constants for host/aarch64 static contract verification */
#define XRING_K7_VH_COMPAT_API_REV		1U

#endif /* __KERNEL__ */

#endif /* _XRING_K7_VH_COMPAT_H_ */
