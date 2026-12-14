// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2014 Sergey Senozhatsky.
 *
 * Linux 6.18 direct compression backend bridge (crypto_comp removed in 6.18;
 * backends limited to symbols exported by GKI vmlinux + built-in lz4p).
 */

#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/err.h>
#include <linux/slab.h>
#include <linux/wait.h>
#include <linux/sched.h>
#include <linux/cpu.h>
#include <linux/cpuhotplug.h>
#include <linux/vmalloc.h>
#if IS_ENABLED(CONFIG_LZO_COMPRESS) && IS_ENABLED(CONFIG_LZO_DECOMPRESS)
#include <linux/lzo.h>
#endif
#if IS_ENABLED(CONFIG_LZ4_COMPRESS) && IS_ENABLED(CONFIG_LZ4_DECOMPRESS)
#include <linux/lz4.h>
#endif
#if IS_ENABLED(CONFIG_ZSTD_COMPRESS) && IS_ENABLED(CONFIG_ZSTD_DECOMPRESS)
#include <linux/zstd.h>
#endif

#include "zcomp.h"
#if IS_ENABLED(CONFIG_XRING_ZRAM_LZ4P)
#include "lz4p/lz4p.h"
#endif

struct zcomp_backend {
	const char *name;
	void *(*create_ctx)(void);
	void (*destroy_ctx)(void *ctx);
	int (*compress)(void *ctx, const void *src, unsigned int src_len,
			void *dst, unsigned int *dst_len);
	int (*decompress)(void *ctx, const void *src, unsigned int src_len,
			  void *dst, unsigned int dst_len);
};

static enum cpuhp_state zcomp_cpuhp_state = CPUHP_INVALID;

static unsigned long zcomp_stream_page_size(void)
{
#ifdef CONFIG_XRING_ZRAM_MULTI_PAGES
	return ZCOMP_MULTI_PAGES_SIZE;
#else
	return PAGE_SIZE;
#endif
}

#if IS_ENABLED(CONFIG_LZO_COMPRESS) && IS_ENABLED(CONFIG_LZO_DECOMPRESS)
static void *zcomp_lzo_create(void)
{
	return kzalloc(LZO1X_MEM_COMPRESS, GFP_KERNEL);
}

static void zcomp_lzo_destroy(void *ctx)
{
	kfree(ctx);
}

static int zcomp_lzo_compress(void *ctx, const void *src, unsigned int src_len,
			      void *dst, unsigned int *dst_len)
{
	size_t dlen = *dst_len;
	int ret = lzo1x_1_compress(src, src_len, dst, &dlen, ctx);

	if (ret != LZO_E_OK)
		return -EINVAL;
	*dst_len = (unsigned int)dlen;
	return 0;
}

static int zcomp_lzorle_compress(void *ctx, const void *src,
				 unsigned int src_len,
				 void *dst, unsigned int *dst_len)
{
	size_t dlen = *dst_len;
	int ret = lzorle1x_1_compress(src, src_len, dst, &dlen, ctx);

	if (ret != LZO_E_OK)
		return -EINVAL;
	*dst_len = (unsigned int)dlen;
	return 0;
}

static int zcomp_lzo_decompress(void *ctx, const void *src,
				unsigned int src_len,
				void *dst, unsigned int dst_len)
{
	size_t dlen = dst_len;
	int ret = lzo1x_decompress_safe(src, src_len, dst, &dlen);

	return ret == LZO_E_OK ? 0 : -EINVAL;
}
#endif

#if IS_ENABLED(CONFIG_LZ4_COMPRESS) && IS_ENABLED(CONFIG_LZ4_DECOMPRESS)
static void *zcomp_lz4_create(void)
{
	return vmalloc(LZ4_MEM_COMPRESS);
}

static void zcomp_lz4_destroy(void *ctx)
{
	vfree(ctx);
}

static int zcomp_lz4_compress(void *ctx, const void *src, unsigned int src_len,
			      void *dst, unsigned int *dst_len)
{
	int ret;

	if (src_len > INT_MAX || *dst_len > INT_MAX)
		return -EINVAL;
	ret = LZ4_compress_fast(src, dst, (int)src_len, (int)*dst_len,
				LZ4_ACCELERATION_DEFAULT, ctx);
	if (ret <= 0)
		return -EINVAL;
	*dst_len = (unsigned int)ret;
	return 0;
}

static int zcomp_lz4_decompress(void *ctx, const void *src,
				unsigned int src_len,
				void *dst, unsigned int dst_len)
{
	int ret;

	if (src_len > INT_MAX || dst_len > INT_MAX)
		return -EINVAL;
	ret = LZ4_decompress_safe(src, dst, (int)src_len, (int)dst_len);
	return ret < 0 ? -EINVAL : 0;
}
#endif

#if IS_ENABLED(CONFIG_ZSTD_COMPRESS) && IS_ENABLED(CONFIG_ZSTD_DECOMPRESS)
struct zcomp_zstd_ctx {
	zstd_cctx *cctx;
	zstd_dctx *dctx;
	void *cctx_mem;
	void *dctx_mem;
	zstd_parameters params;
};

static void zcomp_zstd_destroy(void *ctx)
{
	struct zcomp_zstd_ctx *zctx = ctx;

	if (!zctx)
		return;
	vfree(zctx->cctx_mem);
	vfree(zctx->dctx_mem);
	kfree(zctx);
}

static void *zcomp_zstd_create(void)
{
	struct zcomp_zstd_ctx *zctx;
	size_t csz, dsz;

	zctx = kzalloc(sizeof(*zctx), GFP_KERNEL);
	if (!zctx)
		return NULL;

	zctx->params = zstd_get_params(zstd_default_clevel(),
				       zcomp_stream_page_size());
	csz = zstd_cctx_workspace_bound(&zctx->params.cParams);
	zctx->cctx_mem = vzalloc(csz);
	if (!zctx->cctx_mem)
		goto err;
	zctx->cctx = zstd_init_cctx(zctx->cctx_mem, csz);
	if (!zctx->cctx)
		goto err;

	dsz = zstd_dctx_workspace_bound();
	zctx->dctx_mem = vzalloc(dsz);
	if (!zctx->dctx_mem)
		goto err;
	zctx->dctx = zstd_init_dctx(zctx->dctx_mem, dsz);
	if (!zctx->dctx)
		goto err;

	return zctx;
err:
	zcomp_zstd_destroy(zctx);
	return NULL;
}

static int zcomp_zstd_compress(void *ctx, const void *src, unsigned int src_len,
			       void *dst, unsigned int *dst_len)
{
	struct zcomp_zstd_ctx *zctx = ctx;
	size_t ret;

	ret = zstd_compress_cctx(zctx->cctx, dst, *dst_len, src, src_len,
				 &zctx->params);
	if (zstd_is_error(ret))
		return -EINVAL;
	*dst_len = (unsigned int)ret;
	return 0;
}

static int zcomp_zstd_decompress(void *ctx, const void *src,
				 unsigned int src_len,
				 void *dst, unsigned int dst_len)
{
	struct zcomp_zstd_ctx *zctx = ctx;
	size_t ret;

	ret = zstd_decompress_dctx(zctx->dctx, dst, dst_len, src, src_len);
	return zstd_is_error(ret) ? -EINVAL : 0;
}
#endif

#if IS_ENABLED(CONFIG_XRING_ZRAM_LZ4P)
static void *zcomp_lz4p_create(void)
{
	return xr_lz4p_alloc_ctx();
}

static void zcomp_lz4p_destroy(void *ctx)
{
	xr_lz4p_free_ctx(ctx);
}

static int zcomp_lz4p_compress(void *ctx, const void *src, unsigned int src_len,
			       void *dst, unsigned int *dst_len)
{
	return xr_lz4p_compress(src, src_len, dst, dst_len, ctx);
}

static int zcomp_lz4p_decompress(void *ctx, const void *src,
				 unsigned int src_len,
				 void *dst, unsigned int dst_len)
{
	return xr_lz4p_decompress(src, src_len, dst, dst_len, ctx);
}
#endif

static const struct zcomp_backend backends[] = {
#if IS_ENABLED(CONFIG_LZO_COMPRESS) && IS_ENABLED(CONFIG_LZO_DECOMPRESS)
	{
		.name		= "lzo",
		.create_ctx	= zcomp_lzo_create,
		.destroy_ctx	= zcomp_lzo_destroy,
		.compress	= zcomp_lzo_compress,
		.decompress	= zcomp_lzo_decompress,
	},
	{
		.name		= "lzo-rle",
		.create_ctx	= zcomp_lzo_create,
		.destroy_ctx	= zcomp_lzo_destroy,
		.compress	= zcomp_lzorle_compress,
		.decompress	= zcomp_lzo_decompress,
	},
#endif
#if IS_ENABLED(CONFIG_LZ4_COMPRESS) && IS_ENABLED(CONFIG_LZ4_DECOMPRESS)
	{
		.name		= "lz4",
		.create_ctx	= zcomp_lz4_create,
		.destroy_ctx	= zcomp_lz4_destroy,
		.compress	= zcomp_lz4_compress,
		.decompress	= zcomp_lz4_decompress,
	},
#endif
#if IS_ENABLED(CONFIG_ZSTD_COMPRESS) && IS_ENABLED(CONFIG_ZSTD_DECOMPRESS)
	{
		.name		= "zstd",
		.create_ctx	= zcomp_zstd_create,
		.destroy_ctx	= zcomp_zstd_destroy,
		.compress	= zcomp_zstd_compress,
		.decompress	= zcomp_zstd_decompress,
	},
#endif
#if IS_ENABLED(CONFIG_XRING_ZRAM_LZ4P)
	{
		.name		= "lz4p",
		.create_ctx	= zcomp_lz4p_create,
		.destroy_ctx	= zcomp_lz4p_destroy,
		.compress	= zcomp_lz4p_compress,
		.decompress	= zcomp_lz4p_decompress,
	},
#endif
};

static const struct zcomp_backend *zcomp_lookup_backend(const char *alg)
{
	size_t i;

	if (!alg)
		return NULL;

	for (i = 0; i < ARRAY_SIZE(backends); i++) {
		if (!strcmp(alg, backends[i].name))
			return &backends[i];
	}
	return NULL;
}

static void zcomp_strm_free(struct zcomp_strm *zstrm)
{
	if (zstrm->backend && zstrm->ctx)
		zstrm->backend->destroy_ctx(zstrm->ctx);
	vfree(zstrm->buffer);
	zstrm->ctx = NULL;
	zstrm->backend = NULL;
	zstrm->buffer = NULL;
	zstrm->buf_size = 0;
}

/*
 * Initialize zcomp_strm structure with ->ctx initialized by backend, and
 * ->buffer. Return a negative value on error.
 */
static int zcomp_strm_init(struct zcomp_strm *zstrm, struct zcomp *comp)
{
	unsigned long page_size = zcomp_stream_page_size();
	unsigned long buf_sz = 2 * page_size;

	zstrm->backend = comp->backend;
	zstrm->ctx = comp->backend->create_ctx();
	/*
	 * allocate 2 pages. 1 for compressed data, plus 1 extra for the
	 * case when compressed size is larger than the original one
	 */
	zstrm->buffer = vzalloc(buf_sz);
	if (!zstrm->ctx || !zstrm->buffer) {
		zcomp_strm_free(zstrm);
		return -ENOMEM;
	}
	zstrm->buf_size = (unsigned int)buf_sz;
	return 0;
}

bool zcomp_available_algorithm(const char *comp)
{
	return zcomp_lookup_backend(comp) != NULL;
}

/* show available compressors */
ssize_t zcomp_available_show(const char *comp, char *buf)
{
	ssize_t sz = 0;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(backends); i++) {
		if (comp && !strcmp(comp, backends[i].name)) {
			sz += scnprintf(buf + sz, PAGE_SIZE - sz - 2,
					"[%s] ", backends[i].name);
		} else {
			sz += scnprintf(buf + sz, PAGE_SIZE - sz - 2,
					"%s ", backends[i].name);
		}
	}

	sz += scnprintf(buf + sz, PAGE_SIZE - sz, "\n");
	return sz;
}

struct zcomp_strm *zcomp_stream_get(struct zcomp *comp)
{
	local_lock(&comp->stream->lock);
	return this_cpu_ptr(comp->stream);
}

void zcomp_stream_put(struct zcomp *comp)
{
	local_unlock(&comp->stream->lock);
}

int zcomp_compress(struct zcomp_strm *zstrm, const void *src,
		   unsigned int src_len, unsigned int *dst_len)
{
	if (!zstrm || !zstrm->backend || !zstrm->buffer || !dst_len)
		return -EINVAL;
	if (src_len > zstrm->buf_size / 2U)
		return -EINVAL;

	*dst_len = src_len * 2U;
	return zstrm->backend->compress(zstrm->ctx, src, src_len,
					zstrm->buffer, dst_len);
}

int zcomp_decompress(struct zcomp_strm *zstrm, const void *src,
		     unsigned int src_len, void *dst, unsigned int dst_len)
{
	if (!zstrm || !zstrm->backend || !src || !dst)
		return -EINVAL;

	return zstrm->backend->decompress(zstrm->ctx, src, src_len,
					  dst, dst_len);
}

int zcomp_cpu_up_prepare(unsigned int cpu, struct hlist_node *node)
{
	struct zcomp *comp = hlist_entry(node, struct zcomp, node);
	struct zcomp_strm *zstrm;
	int ret;

	zstrm = per_cpu_ptr(comp->stream, cpu);
	local_lock_init(&zstrm->lock);

	ret = zcomp_strm_init(zstrm, comp);
	if (ret)
		pr_err("Can't allocate a compression stream\n");
	return ret;
}

int zcomp_cpu_dead(unsigned int cpu, struct hlist_node *node)
{
	struct zcomp *comp = hlist_entry(node, struct zcomp, node);
	struct zcomp_strm *zstrm;

	zstrm = per_cpu_ptr(comp->stream, cpu);
	zcomp_strm_free(zstrm);
	return 0;
}

int zcomp_cpuhp_init(void)
{
	int ret;

	ret = cpuhp_setup_state_multi(CPUHP_BP_PREPARE_DYN,
				      "block/xr_zram:prepare",
				      zcomp_cpu_up_prepare, zcomp_cpu_dead);
	if (ret < 0)
		return ret;
	zcomp_cpuhp_state = (enum cpuhp_state)ret;
	return 0;
}

void zcomp_cpuhp_exit(void)
{
	if (zcomp_cpuhp_state != CPUHP_INVALID) {
		cpuhp_remove_multi_state(zcomp_cpuhp_state);
		zcomp_cpuhp_state = CPUHP_INVALID;
	}
}

static int zcomp_init(struct zcomp *comp)
{
	int ret;

	if (zcomp_cpuhp_state == CPUHP_INVALID)
		return -EINVAL;

	comp->stream = alloc_percpu(struct zcomp_strm);
	if (!comp->stream)
		return -ENOMEM;

	ret = cpuhp_state_add_instance(zcomp_cpuhp_state, &comp->node);
	if (ret < 0)
		goto cleanup;
	return 0;

cleanup:
	free_percpu(comp->stream);
	return ret;
}

void zcomp_destroy(struct zcomp *comp)
{
	if (zcomp_cpuhp_state != CPUHP_INVALID)
		cpuhp_state_remove_instance(zcomp_cpuhp_state, &comp->node);
	free_percpu(comp->stream);
	kfree(comp);
}

/*
 * search available compressors for requested algorithm.
 * allocate new zcomp and initialize it. return compressing
 * backend pointer or ERR_PTR if things went bad. ERR_PTR(-EINVAL)
 * if requested algorithm is not supported, ERR_PTR(-ENOMEM) in
 * case of allocation error, or any other error potentially
 * returned by zcomp_init().
 */
struct zcomp *zcomp_create(const char *alg)
{
	const struct zcomp_backend *backend;
	struct zcomp *comp;
	int error;

	backend = zcomp_lookup_backend(alg);
	if (!backend)
		return ERR_PTR(-EINVAL);

	comp = kzalloc(sizeof(struct zcomp), GFP_KERNEL);
	if (!comp)
		return ERR_PTR(-ENOMEM);

	comp->backend = backend;
	comp->name = backend->name;
	error = zcomp_init(comp);
	if (error) {
		kfree(comp);
		return ERR_PTR(error);
	}
	return comp;
}
