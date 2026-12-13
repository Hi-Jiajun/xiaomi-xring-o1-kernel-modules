/* SPDX-License-Identifier: GPL-2.0 */
/*
 * DMABUF Carveout heap exporter
 *
 * Copyright (C) 2023, X-Ring technologies Inc., All rights reserved.
 *
 * Based on dma heap code
 * Copyright (C) 2011 Google, Inc.
 */

#ifndef __XRING_DMABUF_HELPER_H__
#define __XRING_DMABUF_HELPER_H__

#include <linux/dma-buf.h>
#include <linux/dma-direction.h>
#include <dt-bindings/xring/xr-heaps-dts.h>

enum {
	XR_MEM_PROTECT_HEAP = HEAP_PROTECT_DRM,
	XR_MEM_FACEID_HEAP = HEAP_SECURE_FACEID,
	XR_MEM_SYSTEM_DIO_ALLOC = HEAP_SYSTEM_DIO_ALLOC,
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

enum xr_dmabuf_kernel_type {
	XR_DMABUF_KERNEL_ISP_RPROC,
	XR_DMABUF_KERNEL_ISP_CA,
	XR_DMABUF_KERNEL_GPU,
	XR_DMABUF_KERNEL_NPU,
	XR_DMABUF_KERNEL_MITEE_TUI,
	XR_DMABUF_KERNEL_TYPE,
};

struct xr_heap_buffer_header {
	long long header_size;	/* header size */
};

struct xr_dmabuf_helper_args {
	int dmabuf_fd;	/* +0x00 */
	u32 pad;	/* +0x04 */
	u64 sfd;	/* +0x08 (OS4 64-bit secure fd) */
	struct xr_heap_buffer_header header; /* +0x10 */
	u32 scene;	/* +0x18 */
	u32 action;	/* +0x1c */
	u32 size;	/* +0x20 */
	int file_fd;	/* +0x24 */
	loff_t offset;	/* +0x28 */
	loff_t ppos;	/* +0x30 */
	u64 reserved;	/* +0x38 -> sizeof == 64 (0x40) */
};

struct xr_dmabuf_helper_cpu_access {
	int dmabuf_fd;
	enum dma_data_direction direction;
	unsigned int offset;
	unsigned int len;
};

long long xr_dmabuf_get_headersize(struct dma_buf *dmabuf);
u64 xr_dmabuf_helper_get_sfd(struct dma_buf *dmabuf);
int xr_dmabuf_helper_set_mem_sec_prot(struct dma_buf *dmabuf);
int xr_dmabuf_helper_clr_mem_sec_prot(struct dma_buf *dmabuf);
void show_dmabuf_detail(bool verbose);
int xr_dmabuf_pre_alloc(const char *name, unsigned int size, int mode);
int xr_dmabuf_kernel_account(struct dma_buf *dmabuf, enum xr_dmabuf_kernel_type type);
int xr_dmabuf_kernel_unaccount(struct dma_buf *dmabuf, enum xr_dmabuf_kernel_type type);
#endif
