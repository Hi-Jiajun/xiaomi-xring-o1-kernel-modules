/* SPDX-License-Identifier: GPL-2.0 */
/*
 * xhee2kvm (dijun minimal safe port): overflow-safe 128-by-64 arithmetic core.
 *
 * Replaces unexported kernel helper mul_u64_u64_div_u64() without emitting
 * compiler runtime libcalls (__udivti3). Shared verbatim by kernel and host
 * unit tests.
 */
#ifndef _XK_MATH_CORE_H
#define _XK_MATH_CORE_H

#ifdef __KERNEL__
#include <linux/compiler.h>
#include <linux/limits.h>
#include <linux/types.h>
#define XK_U64_MAX	U64_MAX
#else
#include <stdbool.h>
#include <stdint.h>
typedef uint64_t u64;
#define XK_U64_MAX	UINT64_MAX
#ifndef likely
#define likely(x)	__builtin_expect(!!(x), 1)
#endif
#ifndef unlikely
#define unlikely(x)	__builtin_expect(!!(x), 0)
#endif
#endif

static inline u64 xk_mul_u64_u64_div_u64(u64 a, u64 b, u64 c)
{
	unsigned __int128 prod;
	u64 hi, lo, q = 0;
	unsigned int i;

	if (unlikely(!c))
		return 0;

	/* On AArch64, 64x64->128 multiply emits mul + umulh with zero libcall. */
	prod = (unsigned __int128)a * (unsigned __int128)b;
	hi = (u64)(prod >> 64);
	lo = (u64)prod;

	if (likely(hi == 0))
		return lo / c;

	if (unlikely(hi >= c))
		return XK_U64_MAX;

	/* Exact 128-by-64 restoring division; hi < c guarantees 64-bit quotient. */
	for (i = 0; i < 64; i++) {
		bool carry = (hi >> 63) != 0;

		hi = (hi << 1) | (lo >> 63);
		lo <<= 1;
		q <<= 1;
		if (carry || hi >= c) {
			hi -= c;
			q |= 1ULL;
		}
	}
	return q;
}

#endif /* _XK_MATH_CORE_H */
