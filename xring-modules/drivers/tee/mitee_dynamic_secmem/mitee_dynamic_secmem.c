// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room MITEE dynamic secure memory module for Xiaomi XRING O1 (Linux 6.18).
 *
 * Bridges MITEE TEE framework RPC notifier actions:
 *   - action 6 (ALLOC): heap_id = upper_32_bits(arg[2]), size = lower_32_bits(arg[2])
 *       * heap_id 0x1   -> dma-heap "xring_tui_display_tee", validates all 3 high bits
 *                          (sfd & 0x7000000000000000ULL) == 0x7000000000000000ULL
 *       * heap_id 0x100 -> dma-heap "system", maps sg_table via DMA_BIDIRECTIONAL,
 *                          lends pages to MITEE via lend_memory_register()
 *       Writes arg[0] = sfd, arg[1] = arg[2] on success.
 *   - action 7 (FREE):  sfd = arg[2], reclaims & releases matching entry.
 *
 * Hardening over stock OS4.0.5.0:
 *   1. Mutex-protected duplicate check, insertion, lookup, and removal (no TOCTOU/UAF).
 *   2. Explicit refcount + total-byte overflow guard (no integer wraparound).
 *   3. Full rollback on every error path (lend_memory_free, unmap, detach, buffer_free, heap_put).
 *   4. Proper negative errno propagation (never returns 0 on attach/map/register failure).
 *   5. Notifier registered LAST in init and unregistered FIRST in exit.
 *   6. Strict LIFO drain of remaining entries while tee_ctx and device are still alive.
 */
#define pr_fmt(fmt) "mitee_dynamic_secmem: " fmt

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/refcount.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/types.h>
#include <linux/version.h>

#include <tee_drv.h>
#include <soc/xring/xr_dmabuf_helper.h>
#include <xring_k4_logic.h>

#define SECMEM_DEV_NAME		"dynamic_secmem"
#define SECMEM_MINOR_COUNT	256

struct secmem_entry {
	struct list_head node;
	refcount_t refcount;
	u64 sfd;
	u32 heap_id;
	u32 size;
	struct dma_heap *heap;
	struct dma_buf *dmabuf;
	struct dma_buf_attachment *attach;
	struct sg_table *sgt;
};

static int secmem_major;
static struct class *secmem_class;
static struct device *secmem_dev;
static u64 secmem_dma_mask = DMA_BIT_MASK(64);
static struct tee_context *secmem_tee_ctx;

static DEFINE_MUTEX(secmem_lock);
static LIST_HEAD(secmem_list);
static u64 secmem_total_bytes;

static int dummy_open(struct inode *inode, struct file *filp)
{
	return 0;
}

static int dummy_release(struct inode *inode, struct file *filp)
{
	return 0;
}

static const struct file_operations secmem_fops = {
	.owner = THIS_MODULE,
	.open = dummy_open,
	.release = dummy_release,
};

static int mitee_ctx_match(struct tee_ioctl_version_data *ver, const void *data)
{
	return ver && ver->impl_id == TEE_IMPL_ID_OPTEE;
}

static int secmem_release_entry(struct secmem_entry *entry)
{
	if (!entry)
		return 0;
	if (entry->attach) {
		if (secmem_tee_ctx && entry->sfd) {
			int rc = lend_memory_free(secmem_tee_ctx, entry->sfd);

			if (rc) {
				/*
				 * Never return EL3-lent pages back to Linux
				 * buddy on reclaim failure (prevents Stage-2
				 * SError kernel panic).
				 */
				pr_crit("lend_memory_free(0x%llx) failed (%d); retaining dmabuf\n",
					entry->sfd, rc);
				return rc;
			}
		}
		if (entry->sgt)
			dma_buf_unmap_attachment(entry->attach, entry->sgt,
						 DMA_BIDIRECTIONAL);
		dma_buf_detach(entry->dmabuf, entry->attach);
	}
	if (entry->dmabuf)
		dma_heap_buffer_free(entry->dmabuf);
	if (entry->heap)
		dma_heap_put(entry->heap);
	kfree(entry);
	return 0;
}

static int secmem_alloc(u64 *arg)
{
	struct secmem_entry *entry = NULL;
	struct secmem_entry *iter;
	struct dma_heap *heap = NULL;
	struct dma_buf *dmabuf = NULL;
	struct dma_buf_attachment *attach = NULL;
	struct sg_table *sgt = NULL;
	const char *heap_name;
	u64 packed = arg[2];
	u64 sfd = 0;
	u32 heap_id = 0;
	u32 size = 0;
	bool lent = false;
	int rc;

	xring_k4_secmem_decode_arg(packed, &heap_id, &size);
	heap_name = xring_k4_secmem_heap_name(heap_id);
	if (!heap_name || !xring_k4_secmem_size_valid(size))
		return -EINVAL;

	/* Fast-fail before allocating/lending if global 4 GiB cap would overflow */
	mutex_lock(&secmem_lock);
	if (secmem_total_bytes > XRING_K4_SECMEM_MAX_TOTAL_BYTES - (u64)size) {
		mutex_unlock(&secmem_lock);
		return -EOVERFLOW;
	}
	mutex_unlock(&secmem_lock);

	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return -ENOMEM;

	heap = dma_heap_find(heap_name);
	if (IS_ERR_OR_NULL(heap)) {
		rc = heap ? PTR_ERR(heap) : -ENODEV;
		heap = NULL;
		goto err_free_entry;
	}

	dmabuf = dma_heap_buffer_alloc(heap, size, O_RDWR, 0);
	if (IS_ERR(dmabuf)) {
		rc = PTR_ERR(dmabuf);
		dmabuf = NULL;
		goto err_put_heap;
	}

	if (heap_id == XRING_K4_SECMEM_HEAP_TUI) {
		sfd = xr_dmabuf_helper_get_sfd(dmabuf);
		if (!xring_k4_secmem_sfd_valid(heap_id, sfd)) {
			pr_err("invalid TUI sfd 0x%llx\n", sfd);
			rc = -EINVAL;
			goto err_free_buf;
		}
	} else {
		if (!secmem_dev || !secmem_tee_ctx) {
			rc = -ENODEV;
			goto err_free_buf;
		}
		attach = dma_buf_attach(dmabuf, secmem_dev);
		if (IS_ERR(attach)) {
			rc = PTR_ERR(attach);
			attach = NULL;
			goto err_free_buf;
		}
		sgt = dma_buf_map_attachment(attach, DMA_BIDIRECTIONAL);
		if (IS_ERR(sgt)) {
			rc = PTR_ERR(sgt);
			sgt = NULL;
			goto err_detach;
		}
		rc = lend_memory_register(secmem_tee_ctx, sgt, size, &sfd);
		if (rc || !xring_k4_secmem_sfd_valid(heap_id, sfd)) {
			pr_err("lend_memory_register failed rc=%d sfd=0x%llx\n",
			       rc, sfd);
			if (!rc)
				rc = -EINVAL;
			goto err_unmap;
		}
		lent = true;
	}

	refcount_set(&entry->refcount, 1);
	entry->sfd = sfd;
	entry->heap_id = heap_id;
	entry->size = size;
	entry->heap = heap;
	entry->dmabuf = dmabuf;
	entry->attach = attach;
	entry->sgt = sgt;

	mutex_lock(&secmem_lock);
	if (secmem_total_bytes > XRING_K4_SECMEM_MAX_TOTAL_BYTES - (u64)size) {
		mutex_unlock(&secmem_lock);
		rc = -EOVERFLOW;
		goto err_reclaim;
	}
	list_for_each_entry(iter, &secmem_list, node) {
		if (iter->sfd == sfd) {
			mutex_unlock(&secmem_lock);
			pr_err("duplicate sfd 0x%llx rejected\n", sfd);
			rc = -EEXIST;
			goto err_reclaim;
		}
	}
	list_add_tail(&entry->node, &secmem_list);
	secmem_total_bytes += (u64)size;
	mutex_unlock(&secmem_lock);

	arg[0] = sfd;
	arg[1] = packed;
	return 0;

err_reclaim:
	if (lent && secmem_tee_ctx) {
		int rel_rc = lend_memory_free(secmem_tee_ctx, sfd);

		if (rel_rc) {
			pr_crit("rollback lend_memory_free(0x%llx) failed (%d); quarantining dmabuf\n",
				sfd, rel_rc);
			kfree(entry);
			return rc;
		}
	}
err_unmap:
	if (attach && sgt)
		dma_buf_unmap_attachment(attach, sgt, DMA_BIDIRECTIONAL);
err_detach:
	if (dmabuf && attach)
		dma_buf_detach(dmabuf, attach);
err_free_buf:
	if (dmabuf)
		dma_heap_buffer_free(dmabuf);
err_put_heap:
	if (heap)
		dma_heap_put(heap);
err_free_entry:
	kfree(entry);
	return rc;
}

static int secmem_free(u64 sfd)
{
	struct secmem_entry *iter;
	struct secmem_entry *tmp;
	struct secmem_entry *victim = NULL;
	bool found = false;

	if (!sfd)
		return -EINVAL;

	mutex_lock(&secmem_lock);
	list_for_each_entry_safe(iter, tmp, &secmem_list, node) {
		if (iter->sfd == sfd) {
			found = true;
			if (refcount_dec_and_test(&iter->refcount)) {
				list_del(&iter->node);
				secmem_total_bytes -= (u64)iter->size;
				victim = iter;
			}
			break;
		}
	}
	mutex_unlock(&secmem_lock);

	if (!found)
		return -ENOENT;

	if (victim) {
		int rel_rc = secmem_release_entry(victim);

		if (rel_rc) {
			/* Re-attach for future reclaim retry; pages remain quarantined */
			mutex_lock(&secmem_lock);
			refcount_set(&victim->refcount, 1);
			list_add_tail(&victim->node, &secmem_list);
			secmem_total_bytes += (u64)victim->size;
			mutex_unlock(&secmem_lock);
			return rel_rc;
		}
	}
	return 0;
}

static int mitee_dynamic_secmem_handle(struct notifier_block *nb,
				       unsigned long action, void *data)
{
	u64 *arg = data;

	if (!arg)
		return -EINVAL;

	if (action == XRING_K4_SECMEM_ACTION_ALLOC)
		return secmem_alloc(arg);
	if (action == XRING_K4_SECMEM_ACTION_FREE)
		return secmem_free(arg[2]);
	return -EINVAL;
}

static struct notifier_block secmem_nb = {
	.notifier_call = mitee_dynamic_secmem_handle,
};

static bool allow_no_tee;
module_param(allow_no_tee, bool, 0444);
MODULE_PARM_DESC(allow_no_tee, "Allow loading without active TEE device (offline validation)");

static int __init mitee_dynamic_secmem_init(void)
{
	int rc;

	secmem_major = __register_chrdev(0, 0, SECMEM_MINOR_COUNT,
					 SECMEM_DEV_NAME, &secmem_fops);
	if (secmem_major < 0)
		return secmem_major;

	secmem_class = class_create(SECMEM_DEV_NAME);
	if (IS_ERR(secmem_class)) {
		rc = PTR_ERR(secmem_class);
		secmem_class = NULL;
		goto err_unreg_chrdev;
	}

	secmem_dev = device_create(secmem_class, NULL, MKDEV(secmem_major, 0),
				   NULL, SECMEM_DEV_NAME);
	if (IS_ERR(secmem_dev)) {
		rc = PTR_ERR(secmem_dev);
		secmem_dev = NULL;
		goto err_destroy_class;
	}

	secmem_dev->dma_mask = &secmem_dma_mask;
	rc = dma_set_mask_and_coherent(secmem_dev, DMA_BIT_MASK(64));
	if (rc)
		goto err_destroy_dev;

	secmem_tee_ctx = tee_client_open_context(NULL, mitee_ctx_match, NULL, NULL);
	if (IS_ERR(secmem_tee_ctx)) {
		rc = PTR_ERR(secmem_tee_ctx);
		secmem_tee_ctx = NULL;
		if (!allow_no_tee) {
			pr_err("tee_client_open_context failed: %d\n", rc);
			goto err_destroy_dev;
		}
		pr_info("loaded in offline mode without active TEE context (%d)\n", rc);
	}

	rc = mitee_secmem_register_notifier(&secmem_nb);
	if (rc)
		goto err_close_tee;

	return 0;

err_close_tee:
	if (secmem_tee_ctx) {
		tee_client_close_context(secmem_tee_ctx);
		secmem_tee_ctx = NULL;
	}
err_destroy_dev:
	device_destroy(secmem_class, MKDEV(secmem_major, 0));
	secmem_dev = NULL;
err_destroy_class:
	class_destroy(secmem_class);
	secmem_class = NULL;
err_unreg_chrdev:
	__unregister_chrdev(secmem_major, 0, SECMEM_MINOR_COUNT, SECMEM_DEV_NAME);
	secmem_major = 0;
	return rc;
}

static void __exit mitee_dynamic_secmem_exit(void)
{
	struct secmem_entry *iter;
	struct secmem_entry *tmp;
	LIST_HEAD(drain_list);

	/* Strict LIFO: stop notifier callbacks before draining active entries */
	(void)mitee_secmem_unregister_notifier(&secmem_nb);

	mutex_lock(&secmem_lock);
	list_for_each_entry_safe_reverse(iter, tmp, &secmem_list, node) {
		list_move_tail(&iter->node, &drain_list);
	}
	secmem_total_bytes = 0;
	mutex_unlock(&secmem_lock);

	/* Release in LIFO order while tee_ctx and secmem_dev remain valid */
	list_for_each_entry_safe(iter, tmp, &drain_list, node) {
		list_del(&iter->node);
		if (secmem_release_entry(iter) != 0)
			pr_crit("exit: quarantined unreclaimed sfd 0x%llx to prevent SError\n",
				iter->sfd);
	}

	if (secmem_tee_ctx) {
		tee_client_close_context(secmem_tee_ctx);
		secmem_tee_ctx = NULL;
	}
	if (secmem_class) {
		device_destroy(secmem_class, MKDEV(secmem_major, 0));
		secmem_dev = NULL;
		class_destroy(secmem_class);
		secmem_class = NULL;
	}
	if (secmem_major > 0) {
		__unregister_chrdev(secmem_major, 0, SECMEM_MINOR_COUNT,
				    SECMEM_DEV_NAME);
		secmem_major = 0;
	}
}

module_init(mitee_dynamic_secmem_init);
module_exit(mitee_dynamic_secmem_exit);

MODULE_IMPORT_NS("DMA_BUF");
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Hi-Jiajun");
MODULE_DESCRIPTION("Clean-room MITEE dynamic secure memory allocator for XRING O1");
MODULE_SOFTDEP("pre: mitee xr_mem_s1");
