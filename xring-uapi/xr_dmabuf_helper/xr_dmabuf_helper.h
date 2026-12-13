/* SPDX-License-Identifier: GPL-2.0 */
/*
 * XRING_DMABUF_HELPER
 *
 * Copyright (C) 2023, X-Ring technologies Inc., All rights reserved.
 *
 * Based on dma heap code
 * Copyright (C) 2011 Google, Inc.
 */

#ifndef __XRING_DMABUF_HELPER_H__
#define __XRING_DMABUF_HELPER_H__
#include <linux/dma-buf.h>


enum {
	XR_MEM_PROTECT_HEAP = 1,
	XR_MEM_FACEID_HEAP,
	XR_MEM_SYSTEM_DIO_ALLOC,
};

enum {
	XR_ACTION_PREALLOC_START = 1,
	XR_ACTION_PREALLOC_END,
};

#define XR_HELPER_IOC_MAGIC 'X'
#define XR_HELPER_IOCTL_HEADERSIZE		\
	_IOWR(XR_HELPER_IOC_MAGIC, 0x0, struct xr_dmabuf_helper_args)
#define XR_HELPER_IOCTL_GETSFD		\
	_IOWR(XR_HELPER_IOC_MAGIC, 0x1, struct xr_dmabuf_helper_args)
#define XR_HELPER_IOCTL_MEMPROT		\
	_IOWR(XR_HELPER_IOC_MAGIC, 0x2, struct xr_dmabuf_helper_args)
#define XR_HELPER_IOCTL_PREALLOC		\
	_IOWR(XR_HELPER_IOC_MAGIC, 0x3, struct xr_dmabuf_helper_args)
#define XR_HELPER_IOCTL_BEGIN_CPU_ACCESS_PARTIAL	\
	_IOWR(XR_HELPER_IOC_MAGIC, 0x4, struct xr_dmabuf_helper_args)
#define XR_HELPER_IOCTL_END_CPU_ACCESS_PARTIAL		\
	_IOWR(XR_HELPER_IOC_MAGIC, 0x5, struct xr_dmabuf_helper_args)
#define XR_HELPER_IOCTL_DMABUF_DIO_ALLOC		\
	_IOWR(XR_HELPER_IOC_MAGIC, 0x6, struct xr_dmabuf_helper_args)
#define XR_HELPER_IOCTL_DMABUF_DIO_WRITE		\
	_IOWR(XR_HELPER_IOC_MAGIC, 0x7, struct xr_dmabuf_helper_args)

struct xr_heap_buffer_header {
	union {
		long long header_size;	/* header size */
	};
};

struct xr_dmabuf_helper_args {
	int dmabuf_fd;	/* +0x00 */
	__u32 pad;	/* +0x04 */
	__u64 sfd;	/* +0x08 (OS4 64-bit secure fd) */
	struct xr_heap_buffer_header header; /* +0x10 */
	__u32 scene;	/* +0x18 */
	__u32 action;	/* +0x1c */
	__u32 size;	/* +0x20 */
	int file_fd;	/* +0x24 */
	long long offset; /* +0x28 */
	long long ppos;	/* +0x30 */
	__u64 reserved;	/* +0x38 -> sizeof == 64 (0x40) */
};

enum dma_data_direction {
	DMA_BIDIRECTIONAL = 0,
	DMA_TO_DEVICE = 1,
	DMA_FROM_DEVICE = 2,
	DMA_NONE = 3,
};

struct xr_dmabuf_helper_cpu_access {
	int dmabuf_fd;
	enum dma_data_direction direction;
	unsigned int offset;
	unsigned int len;
};

#endif
