/* SPDX-License-Identifier: GPL-2.0 */
/*
 * DMABUF CPA heap exporter
 *
 * Copyright (C) 2023, X-Ring technologies Inc., All rights reserved.
 *
 */

#ifndef __DMABUF_CPA_HEAP_H__
#define __DMABUF_CPA_HEAP_H__

#include "xring_heaps.h"

int xr_cpa_heap_create(struct xring_heap_platform_data *data);
u64 xr_cpa_get_sfd(struct dma_buf *dmabuf);
int xr_cpa_pre_alloc(void *heap, size_t size, int action);
#endif
