/* SPDX-License-Identifier: GPL-2.0 */
/*
 * xhee2kvm (dijun minimal safe port): kernel-version and KMI-5/KMI-6
 * compatibility layer.
 *
 * Isolates all Linux 6.18.32 (KMI-5) / 6.18.67 (KMI-6) / future 7.x API
 * boundaries in a single header while preserving strict kCFI and GKI
 * trimmed-symbol discipline.
 */
#ifndef _XK_DIJUN_COMPAT_H
#define _XK_DIJUN_COMPAT_H

#include <linux/version.h>
#include <linux/eventfd.h>
#include <linux/file.h>
#include <linux/hrtimer.h>
#include <linux/interrupt.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/smp.h>
#include <asm/barrier.h>
#include <asm/neon.h>

#include "xk_math_core.h"

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 12, 0)
#include <linux/unaligned.h>
#else
#include <asm/unaligned.h>
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 9, 0)
#define xk_immediate_exit(run)	READ_ONCE((run)->immediate_exit__unsafe)
#else
#define xk_immediate_exit(run)	READ_ONCE((run)->immediate_exit)
#endif

/*
 * ARM64 kernel-mode FP/SIMD context switching around XHEE guest runs.
 * From Linux 6.18 onwards kernel_neon_begin()/end() accept a caller-owned
 * struct user_fpsimd_state buffer.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
#define xk_fp_begin(buf)	kernel_neon_begin(buf)
#define xk_fp_end(buf)		kernel_neon_end(buf)
#else
#define xk_fp_begin(buf)	kernel_neon_begin()
#define xk_fp_end(buf)		kernel_neon_end()
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 8, 0)
#define xk_fp_holds_softirqs()	true
#else
#define xk_fp_holds_softirqs()	false
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 13, 0)
static inline void xk_hrtimer_setup(struct hrtimer *timer,
				    enum hrtimer_restart (*fn)(struct hrtimer *),
				    clockid_t clock, enum hrtimer_mode mode)
{
	hrtimer_init(timer, clock, mode);
	timer->function = fn;
}
#define hrtimer_setup(timer, fn, clock, mode)	xk_hrtimer_setup(timer, fn, clock, mode)
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 8, 0)
#define xk_eventfd_signal(ctx)	eventfd_signal(ctx, 1)
#else
#define xk_eventfd_signal(ctx)	eventfd_signal(ctx)
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 12, 0)
#define fd_file(f)	((f).file)
#define fd_empty(f)	(!(f).file)
#endif

/*
 * Exported on both 6.18.32-4k (KMI-5) and 6.18.67-4k (KMI-6), whereas
 * mutex_lock_killable() is trimmed on 6.18.32-4k. Returning -EINTR on a
 * pending signal matches KVM_RUN's signal semantics.
 */
static inline int xk_mutex_lock_vcpu(struct mutex *lock)
{
	return mutex_lock_interruptible(lock);
}

/*
 * Equivalent to kernel/smp.c::kick_all_cpus_sync(), implemented directly via
 * the exported smp_call_function() so no extra kernel export is needed.
 */
static inline void xk_smp_sync_noop(void *unused)
{
}

static inline void xk_kick_all_cpus_sync(void)
{
	smp_mb();
	smp_call_function(xk_smp_sync_noop, NULL, 1);
}

/*
 * Exported on both 6.18.32-4k and 6.18.67-4k; avoids trimmed find_vma().
 */
static inline struct vm_area_struct *xk_find_vma_at(struct mm_struct *mm,
						    unsigned long addr)
{
	if (unlikely(addr == ULONG_MAX))
		return NULL;
	return find_vma_intersection(mm, addr, addr + 1);
}

/*
 * P0-06: dirty-lock aware unpinning for guest-writable FOLL_LONGTERM pages.
 */
static inline void xk_unpin_guest_pages(struct page **pages,
					unsigned long npages,
					bool make_dirty)
{
	unpin_user_pages_dirty_lock(pages, npages, make_dirty);
}

#endif /* _XK_DIJUN_COMPAT_H */
