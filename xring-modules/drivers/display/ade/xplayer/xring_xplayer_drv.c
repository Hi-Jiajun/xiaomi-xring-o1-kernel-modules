// SPDX-License-Identifier: GPL-2.0-only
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
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/signal.h>
#include <linux/sched.h>
#include <linux/platform_device.h>
#include <linux/ioport.h>
#include <linux/string.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/dma-buf.h>
#include <linux/slab.h>
#include <linux/limits.h>
#include <linux/uaccess.h>
#include <display/xring_xplayer_uapi.h>
#include "xring_xplayer_drv.h"

#define WFD_SOURCE_FIFO_SIZE 16
#define XPLAYER_VALID_FLAGS (XPLAYER_FLAG_SINK | XPLAYER_FLAG_SOURCE | XPLAYER_FLAG_EVENT)

_Static_assert(XPLAYER_TEST_BUF_FD == 0x40085807U,
		"XPLAYER_TEST_BUF_FD must match OS4 0x40085807");
_Static_assert(sizeof(struct xplayer_iommu_format_info) == 16,
		"xplayer_iommu_format_info ABI size mismatch");
_Static_assert(offsetof(struct xplayer_iommu_format_info, is_afbc) == 12,
		"xplayer_iommu_format_info.is_afbc offset mismatch");
_Static_assert(sizeof(struct xplayer_info) == 32,
		"xplayer_info ABI size mismatch");

static struct platform_device *g_xplayer_device;
static DEFINE_SPINLOCK(g_xplayer_lock);
static struct xplayer_data *g_xplayer_priv;

static void xplayer_data_release(struct kref *ref)
{
	struct xplayer_data *priv = container_of(ref, struct xplayer_data, ref);

	kfree(priv);
}

struct xplayer_data *xplayer_get_priv(void)
{
	struct xplayer_data *priv;
	unsigned long irq_flags;

	spin_lock_irqsave(&g_xplayer_lock, irq_flags);
	priv = g_xplayer_priv;
	if (priv && !kref_get_unless_zero(&priv->ref))
		priv = NULL;
	spin_unlock_irqrestore(&g_xplayer_lock, irq_flags);
	return priv;
}

void xplayer_put_priv(struct xplayer_data *priv)
{
	if (priv)
		kref_put(&priv->ref, xplayer_data_release);
}

static void xplayer_sink_work(struct work_struct *arg)
{
	struct xplayer_iommu_format_info iommu_info;
	struct dma_buf_attachment *attach;
	struct xplayer_sink_work *work;
	struct xplayer_data *priv;
	struct sg_table *sgt;
	struct dma_buf *buf;
	unsigned long irq_flags;
	int tlb_index;

	work = container_of(arg, struct xplayer_sink_work, work);
	priv = container_of(work, struct xplayer_data, sink_work);
	spin_lock_irqsave(&priv->sink_lock, irq_flags);
	buf = work->data.buf;
	work->data.buf = NULL;
	tlb_index = work->data.tlb_index;
	iommu_info = work->data.iommu_info;
	spin_unlock_irqrestore(&priv->sink_lock, irq_flags);

	if (!buf || !priv->pdev) {
		if (buf)
			dma_buf_put(buf);
		return;
	}
	if (tlb_index < 0 || tlb_index >= XPLAYER_WFD_TLB_MAX) {
		XRING_XPLAYER_ERR("invalid tlb_index %d", tlb_index);
		dma_buf_put(buf);
		return;
	}

	attach = dma_buf_attach(buf, &priv->pdev->dev);
	if (IS_ERR(attach)) {
		XRING_XPLAYER_ERR("fail to attach dma-buf");
		dma_buf_put(buf);
		return;
	}

	sgt = dma_buf_map_attachment(attach, DMA_BIDIRECTIONAL);
	if (IS_ERR(sgt)) {
		XRING_XPLAYER_ERR("fail to map dma-buf to get sgt, errno %ld", PTR_ERR(sgt));
		dma_buf_detach(buf, attach);
		dma_buf_put(buf);
		return;
	}

	dpu_wfd_sink_set_sg_table(buf, sgt, tlb_index, &iommu_info);

	dma_buf_unmap_attachment(attach, sgt, DMA_BIDIRECTIONAL);
	dma_buf_detach(buf, attach);
	dma_buf_put(buf);
}

static bool xplayer_can_read_or_stop(struct xplayer_data *priv)
{
	unsigned long irq_flags;
	bool ready;

	spin_lock_irqsave(&priv->info_work.lock, irq_flags);
	ready = !priv->kfifo_inited || atomic_read(&priv->released) ||
		!kfifo_is_empty(&priv->info_work.data);
	spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);
	return ready;
}

static int xplayer_slice_init(struct xplayer_data *priv, uint32_t flags)
{
	struct workqueue_struct *wq = NULL;
	unsigned long irq_flags;
	bool fifo_alloced = false;
	int ret;

	if (!priv)
		return -ENODEV;
	if (flags == 0U || (flags & ~XPLAYER_VALID_FLAGS) != 0U)
		return -EINVAL;
	if ((flags & (XPLAYER_FLAG_SINK | XPLAYER_FLAG_SOURCE)) ==
	    (XPLAYER_FLAG_SINK | XPLAYER_FLAG_SOURCE)) {
		XRING_XPLAYER_WARN("source and sink can't be opened at the same time");
		return -EINVAL;
	}

	mutex_lock(&priv->state_lock);
	if (priv->removing) {
		mutex_unlock(&priv->state_lock);
		return -ENODEV;
	}
	if (priv->flags) {
		mutex_unlock(&priv->state_lock);
		return -EBUSY;
	}

	if (flags & (XPLAYER_FLAG_EVENT | XPLAYER_FLAG_SOURCE)) {
		ret = kfifo_alloc(&priv->info_work.data,
				sizeof(struct xplayer_source_data) * WFD_SOURCE_FIFO_SIZE,
				GFP_KERNEL);
		if (ret) {
			XRING_XPLAYER_ERR("kfifo alloc fail ret is %d\n", ret);
			mutex_unlock(&priv->state_lock);
			return -ENOMEM;
		}
		fifo_alloced = true;
	}

	if (flags & XPLAYER_FLAG_SINK) {
		wq = create_workqueue("xplayer_wq");
		if (!wq) {
			XRING_XPLAYER_ERR("fail to create workqueue");
			if (fifo_alloced)
				kfifo_free(&priv->info_work.data);
			mutex_unlock(&priv->state_lock);
			return -ENOMEM;
		}
		spin_lock_irqsave(&priv->sink_lock, irq_flags);
		priv->wq = wq;
		spin_unlock_irqrestore(&priv->sink_lock, irq_flags);
		dpu_wfd_sink_init();
	}

	spin_lock_irqsave(&priv->info_work.lock, irq_flags);
	WRITE_ONCE(priv->flags, flags);
	if (fifo_alloced)
		priv->kfifo_inited = true;
	atomic_set(&priv->released, 0);
	spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);

	if (flags & XPLAYER_FLAG_EVENT) {
		if (flags & XPLAYER_FLAG_SOURCE)
			dpu_wfd_event_register(xplayer_notify_event, true);
		if ((flags & XPLAYER_FLAG_SINK) || !(flags & XPLAYER_FLAG_SOURCE))
			dpu_wfd_event_register(xplayer_notify_event, false);
	}

	mutex_unlock(&priv->state_lock);
	return 0;
}

static void xplayer_slice_deinit(struct xplayer_data *priv, bool mark_removing)
{
	struct workqueue_struct *wq;
	struct dma_buf *pending_buf;
	unsigned long irq_flags;
	uint32_t old_flags;
	bool free_fifo = false;

	if (!priv)
		return;

	mutex_lock(&priv->state_lock);
	if (mark_removing) {
		WRITE_ONCE(priv->removing, true);
		spin_lock_irqsave(&g_xplayer_lock, irq_flags);
		if (g_xplayer_priv == priv)
			g_xplayer_priv = NULL;
		spin_unlock_irqrestore(&g_xplayer_lock, irq_flags);
		if (priv->pdev)
			platform_set_drvdata(priv->pdev, NULL);
	}
	old_flags = priv->flags;
	WRITE_ONCE(priv->flags, 0);

	if (old_flags & XPLAYER_FLAG_EVENT) {
		if (old_flags & XPLAYER_FLAG_SOURCE)
			dpu_wfd_event_unregister(true);
		if ((old_flags & XPLAYER_FLAG_SINK) || !(old_flags & XPLAYER_FLAG_SOURCE))
			dpu_wfd_event_unregister(false);
	}

	spin_lock_irqsave(&priv->sink_lock, irq_flags);
	wq = priv->wq;
	priv->wq = NULL;
	spin_unlock_irqrestore(&priv->sink_lock, irq_flags);

	if (wq) {
		flush_workqueue(wq);
		destroy_workqueue(wq);
	}

	spin_lock_irqsave(&priv->sink_lock, irq_flags);
	pending_buf = priv->sink_work.data.buf;
	priv->sink_work.data.buf = NULL;
	spin_unlock_irqrestore(&priv->sink_lock, irq_flags);
	if (pending_buf)
		dma_buf_put(pending_buf);

	spin_lock_irqsave(&priv->info_work.lock, irq_flags);
	WRITE_ONCE(priv->flags, 0);
	atomic_set(&priv->released, 1);
	if (priv->kfifo_inited) {
		priv->kfifo_inited = false;
		free_fifo = true;
	}
	spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);

	wake_up_interruptible_all(&priv->info_work.wq);
	if (free_fifo) {
		struct xplayer_source_data drain;

		while (kfifo_out(&priv->info_work.data, &drain, sizeof(drain)) ==
		       sizeof(drain)) {
			if (drain.info.type == XPLAYER_INFO_ENC_SLICE && drain.buf)
				dma_buf_put(drain.buf);
		}
		kfifo_free(&priv->info_work.data);
	}

	if (old_flags & XPLAYER_FLAG_SINK)
		dpu_wfd_sink_deinit();
	mutex_unlock(&priv->state_lock);
}

static int xring_xplayer_open(struct inode *inode, struct file *filp)
{
	struct xplayer_data *priv;

	XRING_XPLAYER_DBG("enter");
	xplayer_check_and_return(!filp, -EINVAL, "filp is null");
	xplayer_check_and_return(!inode, -EINVAL, "inode is null");

	priv = xplayer_get_priv();
	xplayer_check_and_return(!priv, -ENODEV, "priv is null");
	if (atomic_cmpxchg(&priv->unique_opened, 0, 1) != 0) {
		xplayer_put_priv(priv);
		return -EBUSY;
	}
	mutex_lock(&priv->state_lock);
	if (priv->removing) {
		mutex_unlock(&priv->state_lock);
		atomic_set(&priv->unique_opened, 0);
		xplayer_put_priv(priv);
		return -ENODEV;
	}
	mutex_unlock(&priv->state_lock);

	filp->private_data = priv;

	XRING_XPLAYER_DBG("exit");

	return 0;
}

static int xring_xplayer_release(struct inode *inode, struct file *filp)
{
	struct xplayer_data *priv;

	XRING_XPLAYER_DBG("enter");
	xplayer_check_and_return(!filp, -EINVAL, "filp is null");
	xplayer_check_and_return(!inode, -EINVAL, "inode is null");

	priv = filp->private_data;
	filp->private_data = NULL;
	if (priv) {
		xplayer_slice_deinit(priv, false);
		atomic_set(&priv->unique_opened, 0);
		xplayer_put_priv(priv);
	}

	XRING_XPLAYER_DBG("exit");

	return 0;
}

static int xplayer_test_buf_fd(struct xplayer_data *priv, uint64_t arg)
{
	struct xplayer_iommu_format_info iommu_info;
	struct dma_buf *buf;
	int tlb_index = -1;
	int fd;
	int ret;

	if (!priv)
		return -ENODEV;

	mutex_lock(&priv->state_lock);
	if (priv->removing) {
		mutex_unlock(&priv->state_lock);
		return -ENODEV;
	}
	if (priv->flags == 0U) {
		mutex_unlock(&priv->state_lock);
		XRING_XPLAYER_ERR("xplayer not initialized");
		return -EINVAL;
	}
	if (!(priv->flags & XPLAYER_FLAG_SINK) || (priv->flags & XPLAYER_FLAG_SOURCE)) {
		mutex_unlock(&priv->state_lock);
		XRING_XPLAYER_ERR("xplayer source can't test buf fd");
		return -EINVAL;
	}
	mutex_unlock(&priv->state_lock);

	if ((arg >> 33) != 0ULL) {
		XRING_XPLAYER_ERR("invalid reserved bits in test buf fd arg");
		return -EINVAL;
	}

	fd = (int)(arg & 0xffffffffULL);
	if (fd < 0) {
		XRING_XPLAYER_ERR("invalid dma_buf fd %d", fd);
		return -EBADF;
	}

	buf = dma_buf_get(fd);
	if (IS_ERR_OR_NULL(buf)) {
		ret = IS_ERR(buf) ? (int)PTR_ERR(buf) : -EINVAL;
		XRING_XPLAYER_ERR("dma_buf_get failed, fd %d", fd);
		return ret;
	}

	memset(&iommu_info, 0, sizeof(iommu_info));
	iommu_info.is_afbc = ((arg >> 32) & 1ULL) != 0ULL;

	mutex_lock(&priv->state_lock);
	if (priv->removing) {
		XRING_XPLAYER_WARN("xplayer removing during test buf fd");
		ret = -ENODEV;
		goto out_unlock;
	}
	if (!(priv->flags & XPLAYER_FLAG_SINK) || (priv->flags & XPLAYER_FLAG_SOURCE)) {
		XRING_XPLAYER_WARN("xplayer sink closed during test buf fd");
		ret = -EINVAL;
		goto out_unlock;
	}
	dpu_wfd_sink_get_tlb_index(&tlb_index);
	ret = xplayer_sink_enqueue_buf(priv, buf, tlb_index, &iommu_info);

out_unlock:
	mutex_unlock(&priv->state_lock);
	dma_buf_put(buf);
	return ret;
}

static long xring_xplayer_ioctl(struct file *filp, uint32_t cmd, unsigned long arg)
{
	struct xplayer_data *priv;
	int ret = 0;

	XRING_XPLAYER_DBG("enter");
	xplayer_check_and_return(!filp, -EINVAL, "filp is null");
	priv = filp->private_data;
	xplayer_check_and_return(!priv, -ENODEV, "priv is null");

	switch (cmd) {
	case XPLAYER_SLICE_INIT:
		if (arg > U32_MAX) {
			XRING_XPLAYER_ERR("invalid slice init flags overflow");
			return -EINVAL;
		}
		return xplayer_slice_init(priv, (uint32_t)arg);
	case XPLAYER_SLICE_DEINIT:
		xplayer_slice_deinit(priv, false);
		break;
	case XPLAYER_SLICE_PRESENT_INDEX:
		if (arg > U8_MAX) {
			XRING_XPLAYER_ERR("invalid present index overflow");
			return -EINVAL;
		}
		mutex_lock(&priv->state_lock);
		if (priv->removing) {
			mutex_unlock(&priv->state_lock);
			return -ENODEV;
		}
		dpu_wfd_sink_set_present_index((u8)arg);
		mutex_unlock(&priv->state_lock);
		break;
	case XPLAYER_TEST_BUF_FD:
		return xplayer_test_buf_fd(priv, (uint64_t)arg);
	default:
		XRING_XPLAYER_WARN("unknown cmd, check it! cmd is %u", cmd);
		ret = -ENOTTY;
		break;
	}
	XRING_XPLAYER_DBG("exit");

	return ret;
}

static ssize_t xring_xplayer_read(struct file *filp, char __user *buf, size_t len, loff_t *off)
{
	struct xplayer_source_data tmp;
	struct xplayer_data *priv;
	unsigned long irq_flags;
	size_t fifo_ret = 0;
	bool fifo_ready = false;
	int ret = 0;
	int fd;

	if (!filp || !buf || len != sizeof(struct xplayer_info)) {
		XRING_XPLAYER_ERR("reading length not match");
		return -EINVAL;
	}
	if (!access_ok(buf, sizeof(struct xplayer_info)))
		return -EFAULT;

	priv = filp->private_data;
	if (!priv)
		return -ENODEV;

	for (;;) {
		spin_lock_irqsave(&priv->info_work.lock, irq_flags);
		fifo_ready = priv->kfifo_inited && !atomic_read(&priv->released);
		if (fifo_ready && !kfifo_is_empty(&priv->info_work.data))
			fifo_ret = kfifo_out(&priv->info_work.data, &tmp, sizeof(tmp));
		else
			fifo_ret = 0;
		spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);

		if (!fifo_ready) {
			if (READ_ONCE(priv->removing))
				return 0;
			XRING_XPLAYER_WARN("not initialized or released");
			return -EINVAL;
		}
		if (fifo_ret == sizeof(tmp))
			break;
		if (filp->f_flags & O_NONBLOCK)
			return 0;

		if (wait_event_interruptible(priv->info_work.wq,
				xplayer_can_read_or_stop(priv)))
			return -ERESTARTSYS;

		spin_lock_irqsave(&priv->info_work.lock, irq_flags);
		fifo_ready = priv->kfifo_inited && !atomic_read(&priv->released);
		if (fifo_ready && !kfifo_is_empty(&priv->info_work.data))
			fifo_ret = kfifo_out(&priv->info_work.data, &tmp, sizeof(tmp));
		else
			fifo_ret = 0;
		spin_unlock_irqrestore(&priv->info_work.lock, irq_flags);

		if (fifo_ret == sizeof(tmp))
			break;
		if (!fifo_ready)
			return 0;
	}

	if (tmp.info.type == XPLAYER_INFO_ENC_SLICE) {
		if (!tmp.buf)
			return -EINVAL;
		tmp.info.slice_info.fd = -1;
		if (copy_to_user((struct xplayer_info __user *)buf, &tmp.info,
				sizeof(struct xplayer_info))) {
			dma_buf_put(tmp.buf);
			XRING_XPLAYER_ERR("copy to user precheck failed");
			return -EFAULT;
		}
		fd = dma_buf_fd(tmp.buf, O_CLOEXEC);
		if (fd < 0) {
			dma_buf_put(tmp.buf);
			XRING_XPLAYER_ERR("couldn't get fd from dma_buf");
			return fd;
		}

		tmp.info.slice_info.fd = fd;

		XRING_XPLAYER_DBG("dma_buf: %p, fd: %d, offset: %d, length: %d, slice_index: %d\n",
				tmp.buf, tmp.info.slice_info.fd, tmp.info.slice_info.offset,
				tmp.info.slice_info.length, tmp.info.slice_info.slice_index);
	}

	ret = copy_to_user((struct xplayer_info __user *)buf, &tmp.info,
			sizeof(struct xplayer_info));
	if (ret) {
		if (tmp.info.type == XPLAYER_INFO_ENC_SLICE)
			XRING_XPLAYER_WARN("copy to user faulted after fd %d install",
					tmp.info.slice_info.fd);
		XRING_XPLAYER_ERR("copy to user failed ret:%d", ret);
		return -EFAULT;
	}

	return sizeof(tmp.info);
}

static const struct file_operations xplayer_fops = {
	.owner = THIS_MODULE,
	.open = xring_xplayer_open,
	.read = xring_xplayer_read,
	.release = xring_xplayer_release,
	.compat_ioctl = xring_xplayer_ioctl,
	.unlocked_ioctl = xring_xplayer_ioctl,
};

static int xring_xplayer_chrdev_register(struct xplayer_data *priv)
{
	int ret;

	XRING_XPLAYER_DBG("enter");
	xplayer_check_and_return(!priv, -1, "priv is null");

	priv->chr_major = register_chrdev(0, XPLAYER_DEV_NAME, &xplayer_fops);
	if (priv->chr_major < 0) {
		XRING_XPLAYER_ERR("register chrdev fail");
		priv->chr_major = 0;
		return -ENXIO;
	}

	priv->chr_class = class_create(XPLAYER_DEV_NAME);
	if (IS_ERR_OR_NULL(priv->chr_class)) {
		XRING_XPLAYER_ERR("class create fail");
		ret = IS_ERR(priv->chr_class) ? PTR_ERR(priv->chr_class) : -ENOMEM;
		priv->chr_class = NULL;
		unregister_chrdev(priv->chr_major, XPLAYER_DEV_NAME);
		priv->chr_major = 0;
		return ret;
	}

	priv->chr_dev = device_create(priv->chr_class,
			0, MKDEV(priv->chr_major, 0), priv, XPLAYER_DEV_NAME);
	if (IS_ERR_OR_NULL(priv->chr_dev)) {
		XRING_XPLAYER_ERR("dev create fail");
		ret = IS_ERR(priv->chr_dev) ? PTR_ERR(priv->chr_dev) : -ENODEV;
		priv->chr_dev = NULL;
		class_destroy(priv->chr_class);
		priv->chr_class = NULL;
		unregister_chrdev(priv->chr_major, XPLAYER_DEV_NAME);
		priv->chr_major = 0;
		return ret;
	}

	XRING_XPLAYER_DBG("exit");

	return 0;
}

static int xring_xplayer_chrdev_unregister(struct xplayer_data *priv)
{
	XRING_XPLAYER_DBG("enter");
	xplayer_check_and_return(!priv, -EINVAL, "priv is null");

	if (priv->chr_major > 0) {
		device_destroy(priv->chr_class, MKDEV(priv->chr_major, 0));
		class_destroy(priv->chr_class);
		unregister_chrdev(priv->chr_major, XPLAYER_DEV_NAME);
		priv->chr_dev = NULL;
		priv->chr_class = NULL;
		priv->chr_major = 0;
	}
	XRING_XPLAYER_DBG("exit");

	return 0;
}

static int xring_xplayer_probe(struct platform_device *pdev)
{
	struct xplayer_data *priv = NULL;
	unsigned long irq_flags;
	int ret = 0;

	XRING_XPLAYER_DBG("enter");

	xplayer_check_and_return(!pdev, -ENODEV, "pdev is null");

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	xplayer_check_and_return(!priv, -ENOMEM, "priv is null");

	kref_init(&priv->ref);
	mutex_init(&priv->state_lock);
	spin_lock_init(&priv->sink_lock);
	INIT_WORK(&priv->sink_work.work, xplayer_sink_work);
	init_waitqueue_head(&priv->info_work.wq);
	spin_lock_init(&priv->info_work.lock);
	atomic_set(&priv->released, 1);

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret)
		XRING_XPLAYER_ERR("dma_set_mask_and_coherent fail\n");

	priv->pdev = pdev;
	platform_set_drvdata(pdev, priv);
	spin_lock_irqsave(&g_xplayer_lock, irq_flags);
	g_xplayer_priv = priv;
	spin_unlock_irqrestore(&g_xplayer_lock, irq_flags);

	/* create character device for xplayer after drvdata & locks are ready */
	ret = xring_xplayer_chrdev_register(priv);
	if (ret) {
		spin_lock_irqsave(&g_xplayer_lock, irq_flags);
		if (g_xplayer_priv == priv)
			g_xplayer_priv = NULL;
		spin_unlock_irqrestore(&g_xplayer_lock, irq_flags);
		platform_set_drvdata(pdev, NULL);
		xplayer_put_priv(priv);
		XRING_XPLAYER_ERR("chrdev register fail\n");
		return ret;
	}

	XRING_XPLAYER_DBG("exit");

	return 0;
}

static void xring_xplayer_remove(struct platform_device *pdev)
{
	struct xplayer_data *priv = NULL;

	XRING_XPLAYER_DBG("enter");

	xplayer_check_and_void_return(!pdev, "pdev is null");

	priv = (struct xplayer_data *)platform_get_drvdata(pdev);
	xplayer_check_and_void_return(!priv, "priv is null");

	xring_xplayer_chrdev_unregister(priv);
	xplayer_slice_deinit(priv, true);
	xplayer_put_priv(priv);

	XRING_XPLAYER_DBG("exit");
}

static struct platform_driver xring_xplayer_driver = {
	.probe = xring_xplayer_probe,
	.remove = xring_xplayer_remove,
	.driver = {
		.name = "xplayer",
		.owner = THIS_MODULE,
	}
};

int xplayer_drv_register(void)
{
	struct platform_device *pdev;
	struct xplayer_data *probed;
	int ret;

	XRING_XPLAYER_DBG("enter");

	pdev = platform_device_alloc("xplayer", -1);
	xplayer_check_and_return(!pdev, -ENOMEM, "Failed to allocate device for xplayer");
	WRITE_ONCE(g_xplayer_device, pdev);

	ret = platform_device_add(pdev);
	if (ret != 0) {
		XRING_XPLAYER_ERR("Failed to add xplayer device\n");
		WRITE_ONCE(g_xplayer_device, NULL);
		platform_device_put(pdev);
		return ret;
	}

	ret = platform_driver_register(&xring_xplayer_driver);
	if (ret != 0) {
		XRING_XPLAYER_ERR("xplayer register fail\n");
		WRITE_ONCE(g_xplayer_device, NULL);
		platform_device_unregister(pdev);
		return ret;
	}

	probed = xplayer_get_priv();
	if (!probed) {
		XRING_XPLAYER_ERR("xplayer probe did not bind\n");
		platform_driver_unregister(&xring_xplayer_driver);
		WRITE_ONCE(g_xplayer_device, NULL);
		platform_device_unregister(pdev);
		return -ENODEV;
	}
	xplayer_put_priv(probed);
	XRING_XPLAYER_DBG("exit");

	return 0;
}

void xplayer_drv_unregister(void)
{
	struct platform_device *pdev;

	XRING_XPLAYER_DBG("enter");
	platform_driver_unregister(&xring_xplayer_driver);
	pdev = READ_ONCE(g_xplayer_device);
	if (pdev) {
		WRITE_ONCE(g_xplayer_device, NULL);
		platform_device_unregister(pdev);
	}
	XRING_XPLAYER_DBG("exit");
}

struct platform_device *xplayer_get_device(void)
{
	return READ_ONCE(g_xplayer_device);
}
