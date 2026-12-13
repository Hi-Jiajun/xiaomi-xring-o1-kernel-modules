// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room xr_mem_s1 stage-1 unified module entry & Linux 6.18 fail-closed
 * debug-pointer bindings for Xiaomi XRING O1.
 *
 * Init/exit strictly follows LIFO ordering matching OS4 xr_mem_s1.ko:
 *   init: xring_heap_init -> mm_event_init
 *   exit: mm_event_exit   -> xring_heap_exit
 */
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/types.h>
#include <linux/version.h>

#include "../heaps/xring_heaps.h"
#include "../heaps/xring_meminfo/xring_meminfo.h"
#include "../mem_adapter/mm_event/mm_event.h"

/*
 * Unexported GKI debug symbol pointers (CRC 0x2bb7299d in OS4):
 * Kept NULL (fail-closed) when android_debug_symbols is absent on Linux 6.18.
 */
void *drop_slab_ptr;
EXPORT_SYMBOL(drop_slab_ptr);
void *init_mm_ptr;
EXPORT_SYMBOL(init_mm_ptr);
void *iterate_supers_ptr;
EXPORT_SYMBOL(iterate_supers_ptr);
void *try_to_compact_pages_ptr;
EXPORT_SYMBOL(try_to_compact_pages_ptr);
void *try_to_free_pages_ptr;
EXPORT_SYMBOL(try_to_free_pages_ptr);

/* Fail-closed memtrack stubs when slab/vmalloc debug symbols are unavailable */
int xr_memtrack_init(void)
{
	return 0;
}
EXPORT_SYMBOL(xr_memtrack_init);

void xr_memtrack_exit(void)
{
}
EXPORT_SYMBOL(xr_memtrack_exit);

int xr_process_leak_detect(const void *arg)
{
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(xr_process_leak_detect);

int xr_process_leak_read(void *arg)
{
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(xr_process_leak_read);

/* Fail-closed reclaim helper used by cpa_heap when kshrink is absent */
unsigned long xring_reclaim(unsigned long toreclaim_page);
unsigned long xring_reclaim(unsigned long toreclaim_page)
{
	return 0;
}
EXPORT_SYMBOL(xring_reclaim);

void xring_drop_slabcache(void);
void xring_drop_slabcache(void)
{
}
EXPORT_SYMBOL(xring_drop_slabcache);

void xring_drop_pagecache(void);
void xring_drop_pagecache(void)
{
}
EXPORT_SYMBOL(xring_drop_pagecache);

void xring_compact(int model, unsigned int order, unsigned long nrpages);
void xring_compact(int model, unsigned int order, unsigned long nrpages)
{
}
EXPORT_SYMBOL(xring_compact);

bool xring_zone_watermark_ok(enum zone_type classzone_idx, unsigned int order);
bool xring_zone_watermark_ok(enum zone_type classzone_idx, unsigned int order)
{
	return true;
}
EXPORT_SYMBOL(xring_zone_watermark_ok);

enum zone_type xring_gfp_zone(gfp_t flags);
enum zone_type xring_gfp_zone(gfp_t flags)
{
#ifdef CONFIG_ZONE_DMA
	if (flags & __GFP_DMA)
		return ZONE_DMA;
#endif
#ifdef CONFIG_ZONE_DMA32
	if (flags & __GFP_DMA32)
		return ZONE_DMA32;
#endif
	if ((flags & (__GFP_HIGHMEM | __GFP_MOVABLE)) ==
	    (__GFP_HIGHMEM | __GFP_MOVABLE))
		return ZONE_MOVABLE;
	return ZONE_NORMAL;
}
EXPORT_SYMBOL(xring_gfp_zone);

static int __init xr_mem_stage1_init(void)
{
	int rc;

	rc = xring_heap_init();
	if (rc)
		return rc;

	rc = mm_event_init();
	if (rc) {
		xring_heap_exit();
		return rc;
	}
	return 0;
}

static void __exit xr_mem_stage1_exit(void)
{
	mm_event_exit();
	xring_heap_exit();
}

module_init(xr_mem_stage1_init);
module_exit(xr_mem_stage1_exit);

MODULE_IMPORT_NS("DMA_BUF");
MODULE_IMPORT_NS("DMA_BUF_HEAP");
MODULE_IMPORT_NS("MINIDUMP");
MODULE_LICENSE("GPL");
MODULE_AUTHOR("X-Ring technologies Inc");
MODULE_DESCRIPTION("XRING O1 unified stage-1 memory and secure DMA-BUF heap driver");
MODULE_SOFTDEP("pre: mitee");
