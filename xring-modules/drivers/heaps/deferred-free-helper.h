/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Linux 6.18 clean-room deferred-free helper for xring system heap.
 * Executes release callback cleanly in dma_buf_ops.release sleepable context
 * without spawning an unexported-API global kthread.
 */
#ifndef _XR_DEFERRED_FREE_HELPER_H_
#define _XR_DEFERRED_FREE_HELPER_H_

#include <linux/list.h>
#include <linux/types.h>

enum df_reason {
	DF_NORMAL = 0,
	DF_UNDER_PRESSURE = 1,
};

struct deferred_freelist_item {
	struct list_head list;
	size_t nr_pages;
	void (*free)(struct deferred_freelist_item *item, enum df_reason reason);
};

static inline void deferred_free(struct deferred_freelist_item *item,
				 void (*free_fn)(struct deferred_freelist_item *i,
						 enum df_reason reason),
				 size_t nr_pages)
{
	if (!item || !free_fn)
		return;
	item->nr_pages = nr_pages;
	item->free = free_fn;
	free_fn(item, DF_NORMAL);
}

#endif /* _XR_DEFERRED_FREE_HELPER_H_ */
