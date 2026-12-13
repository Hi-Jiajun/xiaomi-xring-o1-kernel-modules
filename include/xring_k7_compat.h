/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * XRING O1 (dijun) Linux 6.18 / 7.3+ Unified Compatibility Bridge Header
 *
 * Bridges Linux 6.x -> 6.18.32-4k -> 7.x (AOSP android18-7.3 LTS) API
 * transitions cleanly without prematurely including <linux/printk.h>
 * (preserving driver-local pr_fmt) and without relaxing KCFI or
 * -Wcast-function-type-strict.
 *
 * Design rules:
 *  - Targets Linux 6.18+ / 7.x APIs as the primary path.
 *  - Preserves safe compile-time version gates where legacy <6.18 trees
 *    could still build shared headers, without breaking 7.x version checks.
 *  - Safe to include in host C11 / freestanding aarch64 ABI checks.
 */
#ifndef _XRING_K7_COMPAT_H_
#define _XRING_K7_COMPAT_H_

#ifdef __KERNEL__

#include <linux/version.h>

/*
 * 1. Timer deletion and container_of APIs (Linux 6.15-6.18 removed
 *    del_timer / del_timer_sync / from_timer; 6.18+ and 7.x enforce
 *    timer_delete / timer_delete_sync / timer_shutdown_sync /
 *    timer_container_of).
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 2, 0)
#define XRING_TIMER_DELETE(t)		timer_delete((t))
#define XRING_TIMER_DELETE_SYNC(t)	timer_delete_sync((t))
#define XRING_TIMER_SHUTDOWN_SYNC(t)	timer_shutdown_sync((t))
#else
#define XRING_TIMER_DELETE(t)		del_timer((t))
#define XRING_TIMER_DELETE_SYNC(t)	del_timer_sync((t))
#define XRING_TIMER_SHUTDOWN_SYNC(t)	del_timer_sync((t))
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 16, 0)
#define XRING_TIMER_CONTAINER_OF(var, callback_timer, timer_fieldname) \
	timer_container_of(var, callback_timer, timer_fieldname)
#else
#define XRING_TIMER_CONTAINER_OF(var, callback_timer, timer_fieldname) \
	from_timer(var, callback_timer, timer_fieldname)
#endif

/*
 * 2. High-resolution timer initialization (Linux 6.13+ introduced
 *    hrtimer_setup() and 6.15+ removed hrtimer_init()).
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
#define XRING_HRTIMER_SETUP(timer, fn, clock_id, mode) \
	hrtimer_setup((timer), (fn), (clock_id), (mode))
#else
#define XRING_HRTIMER_SETUP(timer, fn, clock_id, mode)		\
	do {							\
		struct hrtimer *__xring_hrt = (timer);		\
		hrtimer_init(__xring_hrt, (clock_id), (mode));	\
		__xring_hrt->function = (fn);			\
	} while (0)
#endif

/*
 * 3. platform_driver::remove void return signature (Linux 6.11+ removed
 *    int (*remove), 6.13+ removed .remove_new; 6.18+ and 7.x enforce
 *    void (*remove)(struct platform_device *)).
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 11, 0)
#define XRING_PLAT_REMOVE_RET		void
#define XRING_PLAT_REMOVE_RETURN(val)	do { (void)(val); return; } while (0)
#define XRING_PLAT_DRIVER_REMOVE(fn)	.remove = (fn)
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
#define XRING_PLAT_REMOVE_RET		void
#define XRING_PLAT_REMOVE_RETURN(val)	do { (void)(val); return; } while (0)
#define XRING_PLAT_DRIVER_REMOVE(fn)	.remove_new = (fn)
#else
#define XRING_PLAT_REMOVE_RET		int
#define XRING_PLAT_REMOVE_RETURN(val)	do { return (val); } while (0)
#define XRING_PLAT_DRIVER_REMOVE(fn)	.remove = (fn)
#endif

/*
 * 4. class_create() single-argument signature (Linux 6.4+ removed THIS_MODULE
 *    owner parameter; 6.18+ and 7.x enforce class_create(name)).
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
#define XRING_CLASS_CREATE(name)	class_create((name))
#else
#define XRING_CLASS_CREATE(name)	class_create(THIS_MODULE, (name))
#endif

/*
 * 5. i2c_driver::probe single-argument signature:
 *    - Linux 6.3+:  1-arg .probe(struct i2c_client *) (6.6+ removed .probe_new)
 *    - Linux 4.10..6.2: 1-arg .probe_new(struct i2c_client *)
 *    - Linux <4.10: 2-arg .probe(struct i2c_client *, const struct i2c_device_id *)
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
#define XRING_I2C_PROBE_ARGS(client)	struct i2c_client *client
#define XRING_I2C_DRIVER_PROBE(fn)	.probe = (fn)
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(4, 10, 0)
#define XRING_I2C_PROBE_ARGS(client)	struct i2c_client *client
#define XRING_I2C_DRIVER_PROBE(fn)	.probe_new = (fn)
#else
#define XRING_I2C_PROBE_ARGS(client)	struct i2c_client *client, \
					const struct i2c_device_id *__xring_i2c_id __maybe_unused
#define XRING_I2C_DRIVER_PROBE(fn)	.probe = (fn)
#endif

/*
 * 6. MODULE_IMPORT_NS() string-literal requirement (Linux 6.13+ requires
 *    quoted namespace strings).
 */
#define _XRING_K7_STR(x)	#x
#define _XRING_K7_XSTR(x)	_XRING_K7_STR(x)
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
#define XRING_MODULE_IMPORT_NS(ns_ident)	MODULE_IMPORT_NS(_XRING_K7_XSTR(ns_ident))
#else
#define XRING_MODULE_IMPORT_NS(ns_ident)	MODULE_IMPORT_NS(ns_ident)
#endif

/*
 * 7. System workqueues (Linux 6.18+ introduced system_percpu_wq and
 *    system_dfl_wq to replace deprecated system_wq / system_unbound_wq in 7.x).
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
#define XRING_SYSTEM_PERCPU_WQ		system_percpu_wq
#define XRING_SYSTEM_UNBOUND_WQ		system_dfl_wq
#else
#define XRING_SYSTEM_PERCPU_WQ		system_wq
#define XRING_SYSTEM_UNBOUND_WQ		system_unbound_wq
#endif

/*
 * 8. VMA vm_flags atomic/locked mutation helpers (Linux 6.3+ enforces
 *    vm_flags_set / vm_flags_clear instead of direct vma->vm_flags writes).
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
#define XRING_VM_FLAGS_SET(vma, flags)		vm_flags_set((vma), (flags))
#define XRING_VM_FLAGS_CLEAR(vma, flags)	vm_flags_clear((vma), (flags))
#else
#define XRING_VM_FLAGS_SET(vma, flags)		((vma)->vm_flags |= (flags))
#define XRING_VM_FLAGS_CLEAR(vma, flags)	((vma)->vm_flags &= ~(flags))
#endif

/*
 * 9. Const ctl_table for sysctl registration (Linux 6.11+ enforces const).
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 11, 0)
#define XRING_CONST_CTL_TABLE		const struct ctl_table
#else
#define XRING_CONST_CTL_TABLE		struct ctl_table
#endif

#else /* !__KERNEL__ */

/* Pure metadata constants for host/aarch64 static contract verification */
#define XRING_K7_COMPAT_MIN_MAJOR	6U
#define XRING_K7_COMPAT_MIN_MINOR	18U
#define XRING_K7_COMPAT_TARGET_MAJOR	7U
#define XRING_K7_COMPAT_TARGET_MINOR	3U
#define XRING_K7_COMPAT_API_REV		1U

#endif /* __KERNEL__ */

#endif /* _XRING_K7_COMPAT_H_ */
