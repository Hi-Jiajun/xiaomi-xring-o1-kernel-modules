// SPDX-License-Identifier: GPL-2.0-only
/*
 * LZ4 - Fast LZ compression algorithm
 * Copyright (C) 2011 - 2016, Yann Collet.
 * BSD 2-Clause License (http://www.opensource.org/licenses/bsd-license.php)
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *   * Redistributions of source code must retain the above copyright notice,
 *     this list of conditions and the following disclaimer.
 *   * Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 * Hardened safe decompressor for Linux 6.18 xr_zram (bounds-checked against
 * pointer overflow, zero/out-of-range offsets, truncated inputs, and overflow
 * length chains; optional ARM64 NEON asm fast path guarded by scoped_ksimd()).
 */

#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/lz4.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/unaligned.h>

#include "lz4pdefs.h"
#include "lz4p_compress.h"
#include "lz4p_decompress.h"

#ifdef CONFIG_XRING_ZRAM_LZ4P_NEON_ASM
extern int _lz4_decompress_asm(uint8_t **dst_ptr, uint8_t *dst_begin,
			       uint8_t *dst_end, const uint8_t **src_ptr,
			       const uint8_t *src_end, bool dip);

static inline ssize_t lz4_decompress_asm(uint8_t **dst_ptr, uint8_t *dst_begin,
					 uint8_t *dst_end,
					 const uint8_t **src_ptr,
					 const uint8_t *src_end, bool dip)
{
	int ret;

	scoped_ksimd() {
		ret = _lz4_decompress_asm(dst_ptr, dst_begin, dst_end,
					  src_ptr, src_end, dip);
	}
	return (ssize_t)ret;
}
#endif

static FORCE_INLINE U16 LZ4H_readLE16(const void *memPtr)
{
	return get_unaligned_le16(memPtr);
}

static FORCE_INLINE void LZ4H_copy8(void *dst, const void *src)
{
	LZ4_copy8(dst, src);
}

static FORCE_INLINE void LZ4H_wildCopy(void *dstPtr, const void *srcPtr,
				       void *dstEnd)
{
	BYTE *d = (BYTE *)dstPtr;
	const BYTE *s = (const BYTE *)srcPtr;
	BYTE *const e = (BYTE *)dstEnd;

	do {
		LZ4H_copy8(d, s);
		d += 8;
		s += 8;
	} while (d < e);
}

static int __lz4_decompress_safe_full(uint8_t *dst_ptr,
				      const uint8_t *src_ptr,
				      BYTE *dst, size_t outputSize,
				      const BYTE *src, size_t inputSize)
{
	const BYTE *ip = src_ptr;
	const BYTE *const iend = src + inputSize;
	BYTE *op = dst_ptr;
	BYTE *const oend = dst + outputSize;

	static const unsigned int inc32table[8] = { 0, 1, 2, 1, 0, 4, 4, 4 };
	static const int dec64table[8] = { 0, 0, 0, -1, -4, 1, 2, 3 };

	if (unlikely(ip < src || ip > iend || op < dst || op > oend))
		return -EINVAL;

	if (unlikely(outputSize == 0))
		return (inputSize == 1 && src[0] == 0) ? 0 : -EINVAL;

	if (unlikely(inputSize == 0))
		return -EINVAL;

	while (1) {
		size_t length;
		size_t offset;
		const BYTE *match;
		BYTE *cpy;
		unsigned int token;

		if (unlikely(ip >= iend))
			goto _output_error;

		token = *ip++;
		length = token >> ML_BITS;

		/*
		 * Two-stage shortcut: safe integer distance checks eliminate
		 * pointer subtraction underflow when buffers are small.
		 */
		if (length != RUN_MASK &&
		    likely((size_t)(iend - ip) > 16U &&
			   (size_t)(oend - op) >= 32U + LASTLITERALS)) {
			LZ4H_copy8(op, ip);
			LZ4H_copy8(op + 8, ip + 8);
			op += length;
			ip += length;

			length = token & ML_MASK;
			offset = LZ4H_readLE16(ip);
			ip += 2;

			if (unlikely(offset == 0U ||
				     offset > (size_t)(op - dst)))
				goto _output_error;
			match = op - offset;

			if (length != ML_MASK && offset >= 8U) {
				LZ4H_copy8(op, match);
				LZ4H_copy8(op + 8, match + 8);
				LZ4_write16(op + 16, LZ4_read16(match + 16));
				op += length + MINMATCH;
				continue;
			}
			goto _copy_match;
		}

		/* Decode extended literal length */
		if (length == RUN_MASK) {
			unsigned int s;

			do {
				size_t rem_in;

				if (unlikely(ip >= iend))
					goto _output_error;
				s = *ip++;
				rem_in = (size_t)(iend - ip);
				if (unlikely(s > rem_in ||
					     length > rem_in - s))
					goto _output_error;
				length += s;
			} while (s == 255U);
		}

		if (unlikely(length > (size_t)(iend - ip) ||
			     length > (size_t)(oend - op)))
			goto _output_error;

		LZ4_STATIC_ASSERT(MFLIMIT >= WILDCOPYLENGTH);

		if ((size_t)(oend - op) - length < MFLIMIT ||
		    (size_t)(iend - ip) - length < (2U + 1U + LASTLITERALS)) {
			if ((size_t)(iend - ip) != length) {
				if (length > 0U)
					LZ4_memmove(op, ip, length);
				ip += length;
				op += length;
			} else {
				if (unlikely((token & ML_MASK) != 0U))
					goto _output_error;
				if (length > 0U)
					LZ4_memmove(op, ip, length);
				ip += length;
				op += length;
				break;
			}
		} else {
			cpy = op + length;
			LZ4H_wildCopy(op, ip, cpy);
			ip += length;
			op = cpy;
		}

		/* Decode match offset */
		if (unlikely((size_t)(iend - ip) < 2U))
			goto _output_error;
		offset = LZ4H_readLE16(ip);
		ip += 2;
		if (unlikely(offset == 0U || offset > (size_t)(op - dst)))
			goto _output_error;
		match = op - offset;

		length = token & ML_MASK;

_copy_match:
		if (length == ML_MASK) {
			unsigned int s;
			size_t rem_out = (size_t)(oend - op);

			do {
				if (unlikely(ip >= iend))
					goto _output_error;
				s = *ip++;
				if (unlikely(s > rem_out ||
					     length > rem_out - s))
					goto _output_error;
				length += s;
			} while (s == 255U);
		}

		if (unlikely(MINMATCH > (size_t)(oend - op) ||
			     length > (size_t)(oend - op) - MINMATCH))
			goto _output_error;
		length += MINMATCH;

		/* Standard LZ4 block requirement: last 5 bytes are literals */
		if (unlikely((size_t)(oend - op) - length < LASTLITERALS))
			goto _output_error;

		cpy = op + length;

		if ((size_t)(oend - op) - length < MATCH_SAFEGUARD_DISTANCE) {
			while (op < cpy)
				*op++ = *match++;
			continue;
		}

		if (unlikely(offset < 8U)) {
			op[0] = match[0];
			op[1] = match[1];
			op[2] = match[2];
			op[3] = match[3];
			match += inc32table[offset];
			LZ4_write32(op + 4, LZ4_read32(match));
			match -= dec64table[offset];
		} else {
			LZ4H_copy8(op, match);
			match += 8;
		}

		op += 8;
		LZ4H_copy8(op, match);
		if (length > 16U)
			LZ4H_wildCopy(op + 8, match + 8, cpy);
		op = cpy;
	}

	return (int)(op - dst);

_output_error:
	return -ERANGE;
}

int LZ4P_decompress_safe(const char *source, char *dest,
			 int compressedSize, int maxDecompressedSize,
			 void *ctx)
{
	const BYTE *src = (const BYTE *)source;
	BYTE *dst = (BYTE *)dest;
	const uint8_t *src_ptr;
	uint8_t *dst_ptr;

	(void)ctx;

	if (!source || compressedSize <= 0 || maxDecompressedSize < 0)
		return -EINVAL;
	if (maxDecompressedSize > 0 && !dest)
		return -EINVAL;

	src_ptr = src;
	dst_ptr = dst;

#ifdef CONFIG_XRING_ZRAM_LZ4P_NEON_ASM
	if ((size_t)maxDecompressedSize > LZ4_FAST_MARGIN &&
	    (size_t)compressedSize > LZ4_FAST_MARGIN &&
	    lz4_decompress_accel_enable()) {
		ssize_t ret;

		ret = lz4_decompress_asm(&dst_ptr, dst,
					 dst + (size_t)maxDecompressedSize -
					 LZ4_FAST_MARGIN,
					 &src_ptr,
					 src + (size_t)compressedSize -
					 LZ4_FAST_MARGIN,
					 false);
		if (ret != 0) {
			/* Retry cleanly from stream start in pure C decoder */
			src_ptr = src;
			dst_ptr = dst;
		}
	}
#endif

	return __lz4_decompress_safe_full(dst_ptr, src_ptr, dst,
					  (size_t)maxDecompressedSize,
					  src, (size_t)compressedSize);
}
