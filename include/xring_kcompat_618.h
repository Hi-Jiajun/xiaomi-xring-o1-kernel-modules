/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Linux 6.6 -> 6.18.32-4k Non-Invasive Out-of-Tree Compatibility Header
 *
 * Force-included via -include during K-2 full-tree/per-domain builds to bridge
 * mechanical Linux 6.6 -> 6.18 API renames without prematurely including
 * <linux/printk.h> (preserving driver-local pr_fmt) and without relaxing KCFI
 * or -Wcast-function-type-strict.
 */
#ifndef _XRING_KCOMPAT_618_H_
#define _XRING_KCOMPAT_618_H_

#ifdef __KERNEL__

#ifndef del_timer
#define del_timer(t) timer_delete(t)
#endif

#ifndef del_timer_sync
#define del_timer_sync(t) timer_delete_sync(t)
#endif

#ifndef from_timer
#define from_timer(var, callback_timer, timer_fieldname) \
	timer_container_of(var, callback_timer, timer_fieldname)
#endif

#ifndef strlcpy
#define strlcpy(dst, src, size) strscpy(dst, src, size)
#endif

#endif /* __KERNEL__ */
#endif /* _XRING_KCOMPAT_618_H_ */
