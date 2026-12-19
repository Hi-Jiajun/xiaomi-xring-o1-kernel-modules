// SPDX-License-Identifier: GPL-2.0
/*
 * X-Ring DMA-API to IOMMU-API.
 *
 * Copyright (C) 2023, X-Ring technologies Inc., All rights reserved.
 *
 */

#include <linux/acpi.h>
#include <linux/cache.h>
#include <linux/dma-direct.h>
#include <linux/dma-mapping.h>
#include <linux/dma-map-ops.h>
#include <linux/export.h>
#include <linux/genalloc.h>
#include <linux/gfp.h>
#include <linux/iommu.h>
#include <linux/pci.h>
#include <linux/version.h>
#include <linux/vmalloc.h>
#include <linux/version.h>
#include <asm/cacheflush.h>
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/iommu.h>
#endif
#include <soc/xring/xring_smmu_wrapper.h>
#include <dma-iommu.h>
#include "xring_smmu.h"
#include "xring_iommu_dma.h"
#include "xring_iommu_map.h"

extern bool dumpmapunmap;

static int xring_dma_info_to_prot(enum dma_data_direction dir, bool coherent,
				unsigned long attrs)
{
	int prot = coherent ? IOMMU_CACHE : 0;

	switch (dir) {
	case DMA_BIDIRECTIONAL:
		return prot | IOMMU_READ | IOMMU_WRITE;
	case DMA_TO_DEVICE:
		return prot | IOMMU_READ;
	case DMA_FROM_DEVICE:
		return prot | IOMMU_WRITE;
	default:
		return 0;
	}
}

static void xring_iommu_dma_sync_single_for_cpu(struct device *dev,
						dma_addr_t phys, size_t size,
						enum dma_data_direction dir)
{
	struct arm_smmu_device *smmu;

	if (dev_is_dma_coherent(dev))
		return;

	smmu = arm_smmu_get_dev_smmu(dev);
	if (!smmu)
		return;

	dma_sync_single_for_cpu(smmu->dev, phys, size, dir);
}

static void xring_iommu_dma_sync_single_for_device(struct device *dev,
						dma_addr_t phys, size_t size,
						enum dma_data_direction dir)
{
	struct arm_smmu_device *smmu;

	if (dev_is_dma_coherent(dev))
		return;

	smmu = arm_smmu_get_dev_smmu(dev);
	if (!smmu)
		return;

	dma_sync_single_for_device(smmu->dev, phys, size, dir);
}

static void xring_iommu_dma_sync_sg_for_cpu(struct device *dev,
					struct scatterlist *sgl, int nelems,
					enum dma_data_direction dir)
{
	struct scatterlist *sg;
	struct arm_smmu_device *smmu;
	int i;

	if (dev_is_dma_coherent(dev))
		return;

	smmu = arm_smmu_get_dev_smmu(dev);
	if (!smmu)
		return;

	for_each_sg(sgl, sg, nelems, i)
		dma_sync_single_for_cpu(smmu->dev, sg_phys(sg), sg->length, dir);
}

static void xring_iommu_dma_sync_sg_for_device(struct device *dev,
					struct scatterlist *sgl, int nelems,
					enum dma_data_direction dir)
{
	struct scatterlist *sg;
	struct arm_smmu_device *smmu;
	int i;

	if (dev_is_dma_coherent(dev))
		return;

	smmu = arm_smmu_get_dev_smmu(dev);
	if (!smmu)
		return;

	for_each_sg(sgl, sg, nelems, i)
		dma_sync_single_for_device(smmu->dev, sg_phys(sg), sg->length, dir);
}

static phys_addr_t xring_iommu_iova_to_phys(struct device *dev, dma_addr_t iova)
{
	struct iommu_domain *domain = NULL;

	domain = iommu_get_domain_for_dev(dev);
	if (!domain) {
		dev_err(dev, "%s has no iommu domain!\n", __func__);
		return 0;
	}

	return iommu_iova_to_phys(domain, iova);
}

static void *xring_iommu_dma_alloc(struct device *dev, size_t size,
				dma_addr_t *dma_handle, gfp_t gfp,
				unsigned long attrs)
{
	void *addr;
	struct arm_smmu_device *smmu;
	size_t iosize = PAGE_ALIGN(size);

	if (WARN(!dev, "cannot alloc for unknown device\n"))
		return NULL;

	smmu = arm_smmu_get_dev_smmu(dev);
	if (!smmu)
		return NULL;

	addr = dma_alloc_attrs(smmu->dev, iosize, dma_handle, gfp, attrs);
	if (!addr) {
		dev_err(dev, "%s alloc failed:size:%zx, %#x, attrs:%lx\n",
			__func__, size, gfp, attrs);
		return NULL;
	}

	return addr;
}

static void xring_iommu_dma_free(struct device *dev, size_t size, void *vaddr,
				dma_addr_t dma_handle, unsigned long attrs)
{
	struct arm_smmu_device *smmu;
	size_t iosize = PAGE_ALIGN(size);

	if (WARN(!dev, "cannot free for unknown device\n"))
		return;

	if (WARN(!vaddr, "cannot free for null pointer\n"))
		return;

	smmu = arm_smmu_get_dev_smmu(dev);
	if (!smmu)
		return;

	dma_free_attrs(smmu->dev, iosize, vaddr, dma_handle, attrs);
}

static dma_addr_t xring_iommu_dma_map_page(struct device *dev, struct page *page,
					unsigned long offset, size_t size,
					enum dma_data_direction dir,
					unsigned long attrs)
{
	phys_addr_t phys;
	size_t iosize;
	int prot;
	unsigned long iova;

	if (!dev || !page) {
		xring_smmu_err("input error, dev %pK, page %pK,\n", dev, page);
		return DMA_MAPPING_ERROR;
	}

	if (!size) {
		xring_smmu_err("size is 0, no need to map\n");
		return DMA_MAPPING_ERROR;
	}

	phys = page_to_phys(page);
	iosize = PAGE_ALIGN(size + offset);
	prot = xring_dma_info_to_prot(dir, dev_is_dma_coherent(dev), attrs);
	iova = xring_iommu_map(dev, phys, iosize, prot);
	if (!iova) {
		dev_err(dev, "%s map:offset:%lu,size:%lu,dir:%d,attrs:%lx\n",
			__func__, offset, size, dir, attrs);
		return DMA_MAPPING_ERROR;
	}

	if (dumpmapunmap)
		dev_info(dev, "SMMU TEST LOG, %s iova:0x%lx, pa:0x%llx, size:0x%zx\n",
			__func__, iova, phys, size);
	return iova + offset;
}

static void xring_iommu_dma_unmap_page(struct device *dev, dma_addr_t iova,
					size_t size, enum dma_data_direction dir,
					unsigned long attrs)
{
	phys_addr_t phys;
	size_t iosize;

	if (dumpmapunmap)
		dev_info(dev, "SMMU TEST LOG, %s iova:0x%llx, size:0x%zx\n",
			__func__, iova, size);

	if (!dev || !iova) {
		xring_smmu_err("input error, dev %pK, iova= 0x%llx\n", dev, iova);
		return;
	}

	if (!size) {
		xring_smmu_err("size is 0, no need to unmap\n");
		return;
	}

	phys = xring_iommu_iova_to_phys(dev, iova);
	if (!phys) {
		dev_err(dev, "%s iova-0x%llx not exist\n", __func__, iova);
		return;
	}

	iosize = PAGE_ALIGN(size + iova - ALIGN_DOWN(iova, PAGE_SIZE));
	if (xring_iommu_unmap(dev, ALIGN_DOWN(iova, PAGE_SIZE), iosize)) {
		dev_err(dev, "%s failed to unmap iommu:iova:%llx, size:%zx\n",
			__func__, iova, size);
		return;
	}
}

static int xring_iommu_dma_map_sg(struct device *dev,
				struct scatterlist *sgl, int nelems,
				enum dma_data_direction dir,
				unsigned long attrs)
{
	unsigned long iova;
	unsigned long out_size = 0;
	int prot;

	if (!dev || !sgl || !nelems) {
		xring_smmu_err("dev %pK, sgl %pK, or nelems is 0\n", dev, sgl);
		return 0;
	}

	prot = xring_dma_info_to_prot(dir, dev_is_dma_coherent(dev), attrs);
	iova = xring_iommu_map_sg(dev, sgl, nelems, prot, &out_size, 0);
	if (!iova)
		return 0;

	return nelems;
}

static void xring_iommu_dma_unmap_sg(struct device *dev, struct scatterlist *sgl,
				int nelems, enum dma_data_direction dir,
				unsigned long attrs)
{
	if (!dev || !sgl || !nelems) {
		xring_smmu_err("dev %pK, sgl %pK, or nelems is 0\n", dev, sgl);
		return;
	}

	if (xring_iommu_unmap_sg(dev, sgl, nelems))
		dev_err(dev, "%s:sg:%pK, nelems:%d, dir:%d, attrs:%lx\n",
			__func__, sgl, nelems, dir, attrs);
}

int xring_iommu_map_dmabuf(struct device *dev, struct dma_buf *dmabuf,
			struct sg_table *sgt, enum dma_data_direction dir,
			unsigned long attrs)
{
	int prot;
	unsigned long iova = 0;

	if (!dev || !dmabuf || !sgt) {
		xring_smmu_err("input err, dev %pK, dmabuf %pK, sgt %pK\n",
			dev, dmabuf, sgt);
		return -EINVAL;
	}

	prot = xring_dma_info_to_prot(dir, dev_is_dma_coherent(dev), attrs);
	iova = xring_iommu_map_dmabuf_internal(dev, dmabuf, sgt, prot);
	if (!iova) {
		dev_err(dev, "map dmabuf fail!\n");
		return -EINVAL;
	}

	return 0;
}
EXPORT_SYMBOL(xring_iommu_map_dmabuf);

void xring_iommu_unmap_dmabuf(struct device *dev, struct dma_buf *dmabuf,
			struct sg_table *sgt, enum dma_data_direction dir,
			unsigned long attrs)
{
	if (!dev || !dmabuf || !sgt) {
		xring_smmu_err("input err, dev %pK, dmabuf %pK, sgt %pK\n",
			dev, dmabuf, sgt);
		return;
	}

	xring_iommu_unmap_dmabuf_internal(dev, dmabuf, sgt);
}
EXPORT_SYMBOL(xring_iommu_unmap_dmabuf);

static const struct dma_map_ops xring_iommu_dma_ops = {
	.alloc = xring_iommu_dma_alloc,
	.free = xring_iommu_dma_free,
	.map_page = xring_iommu_dma_map_page,
	.unmap_page = xring_iommu_dma_unmap_page,
	.map_sg = xring_iommu_dma_map_sg,
	.unmap_sg = xring_iommu_dma_unmap_sg,
	.sync_single_for_cpu = xring_iommu_dma_sync_single_for_cpu,
	.sync_single_for_device = xring_iommu_dma_sync_single_for_device,
	.sync_sg_for_cpu = xring_iommu_dma_sync_sg_for_cpu,
	.sync_sg_for_device = xring_iommu_dma_sync_sg_for_device,
};
#if XRING_K7_USE_VENDOR_HOOKS
static void xring_iommu_setup_dma_ops(void *data, struct device *dev)
{
	if (!dev)
		return;

	/*
	 * Publish xring dma_ops before clearing dma_iommu so Linux 6.18
	 * kernel/dma/mapping.c::dma_supported() never observes the illegal
	 * split state (dev->dma_iommu == true && dev->dma_ops != NULL),
	 * matching stock OS4.0.5.0 xring_smmu.ko and the native #else path.
	 */
	set_dma_ops(dev, &xring_iommu_dma_ops);
#ifdef CONFIG_IOMMU_DMA
	smp_wmb();
	dev->dma_iommu = false;
	barrier();
#endif
	dev_info(dev, "dev setup dma_map_ops\n");
}

void xring_dma_map_ops_init(void)
{
	int ret = XRING_VH_REGISTER(android_rvh_iommu_setup_dma_ops,
		xring_iommu_setup_dma_ops, NULL);

	xring_smmu_info("re=%d\n", ret);
}
#else
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

/*
 * Native non-GKI Linux 6.18+ / 7.x DMA-ops attachment path replacing
 * android_rvh_iommu_setup_dma_ops:
 *  1. Primary attachment via arm_smmu_ops.probe_finalize() right after the
 *     IOMMU core runs iommu_setup_dma_ops(dev) for all XRING SMMUv3 devices.
 *  2. Defense-in-depth bus notifiers on platform_bus_type (and pci_bus_type
 *     when CONFIG_PCI=y) covering late domain-type switches (DMA <-> IDENTITY)
 *     and device removal cleanup (BUS_NOTIFY_DEL_DEVICE / REMOVED_DEVICE).
 *  3. Clears dev->dma_iommu so kernel/dma/mapping.c routes DMA-API calls to
 *     dev->dma_ops (&xring_iommu_dma_ops) instead of generic iommu_dma_*,
 *     while saving and restoring original (dma_ops, dma_iommu) on detach/exit.
 */
struct xring_iommu_dma_dev_entry {
	struct list_head node;
	struct device *dev;
	const struct dma_map_ops *prev_dma_ops;
#ifdef CONFIG_IOMMU_DMA
	bool prev_dma_iommu;
#endif
};

static DEFINE_SPINLOCK(xring_dma_ops_lock);
static LIST_HEAD(xring_dma_ops_devs);
static bool xring_dma_ops_active;
static DEFINE_MUTEX(xring_dma_ops_init_mutex);
static unsigned int xring_dma_ops_init_refcnt;
static bool xring_platform_nb_registered;
#ifdef CONFIG_PCI
static bool xring_pci_nb_registered;
#endif

static bool xring_iommu_domain_uses_xring_dma(const struct iommu_domain *domain)
{
	return domain && (domain->type == IOMMU_DOMAIN_DMA ||
			  domain->type == IOMMU_DOMAIN_DMA_FQ);
}

static struct xring_iommu_dma_dev_entry *
xring_iommu_find_entry_locked(const struct device *dev)
{
	struct xring_iommu_dma_dev_entry *entry;

	list_for_each_entry(entry, &xring_dma_ops_devs, node) {
		if (entry->dev == dev)
			return entry;
	}
	return NULL;
}

static void xring_iommu_apply_ops_locked(struct device *dev)
{
	/* Publish xring dma_ops before clearing dma_iommu to avoid dma_direct window. */
	set_dma_ops(dev, &xring_iommu_dma_ops);
#ifdef CONFIG_IOMMU_DMA
	smp_wmb();
	dev->dma_iommu = false;
	barrier();
#endif
}

static void xring_iommu_restore_entry_locked(struct xring_iommu_dma_dev_entry *entry,
					     bool check_live_domain)
{
	struct device *dev = entry->dev;

	if (dev && get_dma_ops(dev) == &xring_iommu_dma_ops) {
#ifdef CONFIG_IOMMU_DMA
		bool restore_iommu = false;

		/*
		 * Only restore dma_iommu=true when tearing down an active DMA/DMA_FQ
		 * domain; on IDENTITY/BLOCKED domain switch or device removal,
		 * dma_iommu MUST stay false to avoid iommu_dma_* dereferencing NULL
		 * iova_cookie on non-DMA domains.
		 */
		if (check_live_domain && entry->prev_dma_iommu &&
		    xring_iommu_domain_uses_xring_dma(iommu_get_domain_for_dev(dev)))
			restore_iommu = true;

		if (restore_iommu) {
			dev->dma_iommu = true;
			smp_wmb();
			set_dma_ops(dev, entry->prev_dma_ops);
		} else {
			set_dma_ops(dev, entry->prev_dma_ops);
			smp_wmb();
			dev->dma_iommu = false;
			barrier();
		}
#else
		set_dma_ops(dev, entry->prev_dma_ops);
#endif
	}
}

static void xring_iommu_release_dma_ops_internal(struct device *dev,
						 bool check_live_domain)
{
	struct xring_iommu_dma_dev_entry *entry;
	unsigned long flags;

	if (!dev)
		return;

	spin_lock_irqsave(&xring_dma_ops_lock, flags);
	entry = xring_iommu_find_entry_locked(dev);
	if (entry) {
		list_del(&entry->node);
		xring_iommu_restore_entry_locked(entry, check_live_domain);
	}
	spin_unlock_irqrestore(&xring_dma_ops_lock, flags);

	kfree(entry);
}

void xring_iommu_release_dma_ops(struct device *dev)
{
	xring_iommu_release_dma_ops_internal(dev, false);
}

static void xring_iommu_attach_dma_ops(struct device *dev)
{
	struct xring_iommu_dma_dev_entry *entry, *new_entry;
	const struct dma_map_ops *cur_ops;
	struct iommu_domain *domain;
	unsigned long flags;
	bool attached_new = false;

	if (!dev || !xring_smmu_is_managed_dev(dev))
		return;

	domain = iommu_get_domain_for_dev(dev);
	if (!xring_iommu_domain_uses_xring_dma(domain)) {
		xring_iommu_release_dma_ops_internal(dev, false);
		return;
	}

	spin_lock_irqsave(&xring_dma_ops_lock, flags);
	if (!xring_dma_ops_active) {
		spin_unlock_irqrestore(&xring_dma_ops_lock, flags);
		return;
	}
	entry = xring_iommu_find_entry_locked(dev);
	if (entry) {
		xring_iommu_apply_ops_locked(dev);
		spin_unlock_irqrestore(&xring_dma_ops_lock, flags);
		return;
	}
	spin_unlock_irqrestore(&xring_dma_ops_lock, flags);

	new_entry = kzalloc(sizeof(*new_entry), GFP_KERNEL);
	if (!new_entry) {
		dev_err(dev, "k7 native dma_map_ops tracking alloc failed\n");
		return;
	}

	spin_lock_irqsave(&xring_dma_ops_lock, flags);
	/*
	 * Revalidate liveness, ownership, and domain type under spinlock after
	 * sleeping in kzalloc() to eliminate TOCTOU races with device removal,
	 * domain-type switches, or module teardown.
	 */
	if (!xring_dma_ops_active || !xring_smmu_is_managed_dev(dev) ||
	    !xring_iommu_domain_uses_xring_dma(iommu_get_domain_for_dev(dev))) {
		spin_unlock_irqrestore(&xring_dma_ops_lock, flags);
		kfree(new_entry);
		return;
	}

	entry = xring_iommu_find_entry_locked(dev);
	if (entry) {
		xring_iommu_apply_ops_locked(dev);
		spin_unlock_irqrestore(&xring_dma_ops_lock, flags);
		kfree(new_entry);
		return;
	}

	cur_ops = get_dma_ops(dev);
	new_entry->dev = dev;
	new_entry->prev_dma_ops = (cur_ops == &xring_iommu_dma_ops) ? NULL : cur_ops;
#ifdef CONFIG_IOMMU_DMA
	new_entry->prev_dma_iommu = dev->dma_iommu;
#endif
	list_add_tail(&new_entry->node, &xring_dma_ops_devs);
	xring_iommu_apply_ops_locked(dev);
	attached_new = true;
	spin_unlock_irqrestore(&xring_dma_ops_lock, flags);

	if (attached_new)
		dev_info(dev, "dev setup dma_map_ops (native k7)\n");
}

void xring_iommu_probe_finalize(struct device *dev)
{
	xring_iommu_attach_dma_ops(dev);
}

static int xring_iommu_bus_notifier_cb(struct notifier_block *nb,
				       unsigned long action, void *data)
{
	struct device *dev = data;

	if (!dev)
		return NOTIFY_DONE;

	switch (action) {
	case BUS_NOTIFY_BIND_DRIVER:
	case BUS_NOTIFY_BOUND_DRIVER:
		xring_iommu_attach_dma_ops(dev);
		break;
	case BUS_NOTIFY_DEL_DEVICE:
	case BUS_NOTIFY_REMOVED_DEVICE:
		xring_iommu_release_dma_ops(dev);
		break;
	default:
		break;
	}

	return NOTIFY_DONE;
}

static struct notifier_block xring_platform_bus_nb = {
	.notifier_call = xring_iommu_bus_notifier_cb,
};

#ifdef CONFIG_PCI
static struct notifier_block xring_pci_bus_nb = {
	.notifier_call = xring_iommu_bus_notifier_cb,
};
#endif

void xring_dma_map_ops_init(void)
{
	unsigned long flags;
	int ret;

	mutex_lock(&xring_dma_ops_init_mutex);
	if (xring_dma_ops_init_refcnt > 0) {
		xring_dma_ops_init_refcnt++;
		mutex_unlock(&xring_dma_ops_init_mutex);
		return;
	}

	spin_lock_irqsave(&xring_dma_ops_lock, flags);
	xring_dma_ops_active = true;
	spin_unlock_irqrestore(&xring_dma_ops_lock, flags);

	ret = bus_register_notifier(&platform_bus_type, &xring_platform_bus_nb);
	if (ret) {
		xring_smmu_err("register platform bus notifier failed: %d\n", ret);
		spin_lock_irqsave(&xring_dma_ops_lock, flags);
		xring_dma_ops_active = false;
		spin_unlock_irqrestore(&xring_dma_ops_lock, flags);
		mutex_unlock(&xring_dma_ops_init_mutex);
		return;
	}
	xring_platform_nb_registered = true;

#ifdef CONFIG_PCI
	ret = bus_register_notifier(&pci_bus_type, &xring_pci_bus_nb);
	if (ret) {
		xring_smmu_err("register pci bus notifier failed: %d\n", ret);
		bus_unregister_notifier(&platform_bus_type, &xring_platform_bus_nb);
		xring_platform_nb_registered = false;
		spin_lock_irqsave(&xring_dma_ops_lock, flags);
		xring_dma_ops_active = false;
		spin_unlock_irqrestore(&xring_dma_ops_lock, flags);
		mutex_unlock(&xring_dma_ops_init_mutex);
		return;
	}
	xring_pci_nb_registered = true;
#endif

	xring_dma_ops_init_refcnt = 1;
	mutex_unlock(&xring_dma_ops_init_mutex);
	xring_smmu_info("native k7 dma_map_ops initialized (probe_finalize + bus_notifier)\n");
}

void xring_dma_map_ops_exit(void)
{
	LIST_HEAD(reclaim);
	struct xring_iommu_dma_dev_entry *entry, *tmp;
	unsigned long flags;

	mutex_lock(&xring_dma_ops_init_mutex);
	if (xring_dma_ops_init_refcnt == 0) {
		mutex_unlock(&xring_dma_ops_init_mutex);
		return;
	}
	if (--xring_dma_ops_init_refcnt > 0) {
		mutex_unlock(&xring_dma_ops_init_mutex);
		return;
	}

	spin_lock_irqsave(&xring_dma_ops_lock, flags);
	xring_dma_ops_active = false;
	spin_unlock_irqrestore(&xring_dma_ops_lock, flags);

#ifdef CONFIG_PCI
	if (xring_pci_nb_registered) {
		bus_unregister_notifier(&pci_bus_type, &xring_pci_bus_nb);
		xring_pci_nb_registered = false;
	}
#endif
	if (xring_platform_nb_registered) {
		bus_unregister_notifier(&platform_bus_type, &xring_platform_bus_nb);
		xring_platform_nb_registered = false;
	}

	spin_lock_irqsave(&xring_dma_ops_lock, flags);
	list_splice_init(&xring_dma_ops_devs, &reclaim);
	list_for_each_entry(entry, &reclaim, node)
		xring_iommu_restore_entry_locked(entry, true);
	spin_unlock_irqrestore(&xring_dma_ops_lock, flags);

	list_for_each_entry_safe(entry, tmp, &reclaim, node) {
		list_del(&entry->node);
		kfree(entry);
	}

	mutex_unlock(&xring_dma_ops_init_mutex);
	xring_smmu_info("native k7 dma_map_ops exited\n");
}
#endif
