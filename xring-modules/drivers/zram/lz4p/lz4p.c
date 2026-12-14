// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2024, X-Ring technologies Inc., All rights reserved.
 */

#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/lz4.h>
#include <linux/vmalloc.h>

#include "lz4p.h"

void *xr_lz4p_alloc_ctx(void)
{
	return vmalloc(LZ4_MEM_COMPRESS);
}

void xr_lz4p_free_ctx(void *ctx)
{
	vfree(ctx);
}

int xr_lz4p_compress(const void *src, unsigned int slen,
		     void *dst, unsigned int *dlen, void *ctx)
{
	int out_len;

	if (!src || !dst || !dlen || !ctx)
		return -EINVAL;
	if (slen > INT_MAX || *dlen > INT_MAX)
		return -EINVAL;

	out_len = LZ4P_compress_default(src, dst, (int)slen, (int)*dlen, ctx);
	if (out_len <= 0)
		return -EINVAL;

	*dlen = (unsigned int)out_len;
	return 0;
}

int xr_lz4p_decompress(const void *src, unsigned int slen,
		       void *dst, unsigned int dst_len, void *ctx)
{
	int out_len;

	if (!src || (!dst && dst_len > 0))
		return -EINVAL;
	if (slen == 0 || slen > INT_MAX || dst_len > INT_MAX)
		return -EINVAL;

	out_len = LZ4P_decompress_safe(src, dst, (int)slen, (int)dst_len, ctx);
	if (out_len < 0)
		return -EINVAL;

	return 0;
}

int lz4p_init(void)
{
	return 0;
}

void lz4p_exit(void)
{
}
