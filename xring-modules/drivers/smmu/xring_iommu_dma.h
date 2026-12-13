/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X-Ring DMA-API to IOMMU-API.
 *
 * Copyright (C) 2023, X-Ring technologies Inc., All rights reserved.
 *
 */

#ifndef __LINUX_XRING_IOMMU_DMA_H
#define __LINUX_XRING_IOMMU_DMA_H

#ifdef CONFIG_XRING_IOMMU_MAP
void xring_dma_map_ops_init(void);
void xring_dma_map_ops_exit(void);
void xring_iommu_probe_finalize(struct device *dev);
void xring_iommu_release_dma_ops(struct device *dev);
int xring_iommu_map_dmabuf(struct device *dev, struct dma_buf *dmabuf,
			struct sg_table *sgt, enum dma_data_direction dir,
			unsigned long attrs);
void xring_iommu_unmap_dmabuf(struct device *dev, struct dma_buf *dmabuf,
			struct sg_table *sgt, enum dma_data_direction dir,
			unsigned long attrs);
#else
static inline void xring_dma_map_ops_init(void)
{
}
static inline void xring_dma_map_ops_exit(void)
{
}
static inline void xring_iommu_probe_finalize(struct device *dev)
{
}
static inline void xring_iommu_release_dma_ops(struct device *dev)
{
}
static inline int xring_iommu_map_dmabuf(struct device *dev, struct dma_buf *dmabuf,
			struct sg_table *sgt, enum dma_data_direction dir,
			unsigned long attrs)
{
	return 0;
}
static inline void xring_iommu_unmap_dmabuf(struct device *dev, struct dma_buf *dmabuf,
			struct sg_table *sgt, enum dma_data_direction dir,
			unsigned long attrs)
{
}
#endif

#endif /* __LINUX_XRING_IOMMU_DMA_H */

