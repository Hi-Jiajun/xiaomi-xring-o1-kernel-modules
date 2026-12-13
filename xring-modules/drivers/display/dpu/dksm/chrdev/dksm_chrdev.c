// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2023-2023 XRing Technologies Co., Ltd.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

#include <linux/module.h>
#include <linux/kref.h>
#include <linux/mutex.h>

#include "dpu_log.h"
#include "dksm_chrdev.h"

#define DPU_DEV_CLASS_NAME "graphic"

struct dpu_chr_class_ctx {
	struct class *chr_class;
	struct kref refcount;
};

static DEFINE_MUTEX(g_dpu_chr_class_lock);
static struct dpu_chr_class_ctx *g_dpu_chr_class;

static void dpu_chr_class_ctx_release(struct kref *refcount)
{
	struct dpu_chr_class_ctx *ctx = container_of(refcount,
			struct dpu_chr_class_ctx, refcount);

	if (g_dpu_chr_class == ctx)
		g_dpu_chr_class = NULL;

	if (ctx->chr_class) {
		class_destroy(ctx->chr_class);
		ctx->chr_class = NULL;
	}

	kfree(ctx);
}

static struct dpu_chr_class_ctx *dpu_chr_class_ctx_get_locked(void)
{
	struct dpu_chr_class_ctx *ctx;

	if (g_dpu_chr_class) {
		kref_get(&g_dpu_chr_class->refcount);
		DPU_INFO("has inited, refcount:%u\n",
				refcount_read(&g_dpu_chr_class->refcount.refcount));
		return g_dpu_chr_class;
	}

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx) {
		DPU_ERROR("alloc dpu_chr_class failed\n");
		return ERR_PTR(-ENOMEM);
	}

	ctx->chr_class = class_create(DPU_DEV_CLASS_NAME);
	if (IS_ERR_OR_NULL(ctx->chr_class)) {
		int err = IS_ERR(ctx->chr_class) ? PTR_ERR(ctx->chr_class) : -ENOENT;

		DPU_ERROR("class_create fail!, name=%s\n", DPU_DEV_CLASS_NAME);
		kfree(ctx);
		return ERR_PTR(err);
	}

	kref_init(&ctx->refcount);
	g_dpu_chr_class = ctx;

	return ctx;
}

int dksm_create_chrdev(struct dksm_chrdev *chrdev)
{
	struct dpu_chr_class_ctx *dpu_chr_class;
	int ret;

	if (!chrdev || !chrdev->name || !chrdev->fops)
		return -EINVAL;

	mutex_lock(&g_dpu_chr_class_lock);
	dpu_chr_class = dpu_chr_class_ctx_get_locked();
	if (IS_ERR_OR_NULL(dpu_chr_class)) {
		ret = IS_ERR(dpu_chr_class) ? PTR_ERR(dpu_chr_class) : -EINVAL;
		mutex_unlock(&g_dpu_chr_class_lock);
		return ret;
	}

	if (alloc_chrdev_region(&chrdev->devno, 0, 1, chrdev->name)) {
		DPU_ERROR("alloc_chrdev_region fail!, name=%s", chrdev->name);
		ret = -EINVAL;
		goto err_alloc_region;
	}

	cdev_init(&chrdev->cdev, chrdev->fops);
	chrdev->cdev.owner = THIS_MODULE;
	if (cdev_add(&chrdev->cdev, chrdev->devno, 1)) {
		DPU_ERROR("cdev_add fail!, name=%s", chrdev->name);
		ret = -ENOENT;
		goto err_cdev_add;
	}

	chrdev->chr_dev = device_create(dpu_chr_class->chr_class, NULL,
			chrdev->devno, chrdev->drv_data, "%s", chrdev->name);
	if (IS_ERR_OR_NULL(chrdev->chr_dev)) {
		DPU_ERROR("device_create fail!, name=%s", chrdev->name);
		ret = IS_ERR(chrdev->chr_dev) ? PTR_ERR(chrdev->chr_dev) : -ENODEV;
		chrdev->chr_dev = NULL;
		goto err_create_device;
	}

	DPU_INFO("succ! major=%d, minor=%d, name=%s",
		MAJOR(chrdev->devno), MINOR(chrdev->devno), chrdev->name);
	mutex_unlock(&g_dpu_chr_class_lock);

	return 0;

err_create_device:
	cdev_del(&chrdev->cdev);
err_cdev_add:
	unregister_chrdev_region(chrdev->devno, 1);
	chrdev->devno = 0;
err_alloc_region:
	kref_put(&dpu_chr_class->refcount, dpu_chr_class_ctx_release);
	mutex_unlock(&g_dpu_chr_class_lock);

	return ret;
}

void dksm_destroy_chrdev(struct dksm_chrdev *chrdev)
{
	if (!chrdev || !chrdev->chr_dev)
		return;

	mutex_lock(&g_dpu_chr_class_lock);
	if (!g_dpu_chr_class || !chrdev->chr_dev) {
		mutex_unlock(&g_dpu_chr_class_lock);
		return;
	}

	device_destroy(g_dpu_chr_class->chr_class, chrdev->devno);
	chrdev->chr_dev = NULL;
	cdev_del(&chrdev->cdev);
	unregister_chrdev_region(chrdev->devno, 1);
	chrdev->devno = 0;
	kref_put(&g_dpu_chr_class->refcount, dpu_chr_class_ctx_release);
	mutex_unlock(&g_dpu_chr_class_lock);
}
