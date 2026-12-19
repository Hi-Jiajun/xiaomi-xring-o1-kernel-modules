/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Host-side compatibility header for compiling third_party/O1_Xhee2KVM/dijun/fdt.c
 * under ASan/UBSan unit tests.
 */
#ifndef _XK_FDT_HOST_H
#define _XK_FDT_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#ifndef EINVAL
#define EINVAL 22
#endif
#define GFP_KERNEL 0

#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define BUILD_BUG_ON(cond) _Static_assert(!(cond), "BUILD_BUG_ON: " #cond)
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((a) - 1))
#define round_down(x, y) ((x) & ~((u64)(y) - 1))
#define round_up(x, y) ((((x) - 1) | ((u64)(y) - 1)) + 1)
#define upper_32_bits(n) ((u32)(((n) >> 16) >> 16))
#define lower_32_bits(n) ((u32)((n) & 0xffffffffU))

#define min(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a < _b ? _a : _b; })
#define max(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a > _b ? _a : _b; })

static inline u32 get_unaligned_be32(const void *p)
{
	const u8 *b = (const u8 *)p;
	return ((u32)b[0] << 24) | ((u32)b[1] << 16) | ((u32)b[2] << 8) | (u32)b[3];
}

static inline u64 get_unaligned_be64(const void *p)
{
	const u8 *b = (const u8 *)p;
	return ((u64)get_unaligned_be32(b) << 32) | (u64)get_unaligned_be32(b + 4);
}

static inline void put_unaligned_be32(u32 v, void *p)
{
	u8 *b = (u8 *)p;
	b[0] = (u8)(v >> 24);
	b[1] = (u8)(v >> 16);
	b[2] = (u8)(v >> 8);
	b[3] = (u8)(v);
}

static inline void *kmalloc_array(size_t n, size_t size, int flags)
{
	(void)flags;
	return calloc(n, size);
}

static inline void kfree(const void *p)
{
	free((void *)p);
}

static inline ssize_t strscpy(char *dst, const char *src, size_t count)
{
	size_t n;

	if (!count)
		return -1;
	n = strnlen(src, count - 1);
	memcpy(dst, src, n);
	dst[n] = '\0';
	return (ssize_t)n;
}

#endif /* _XK_FDT_HOST_H */
