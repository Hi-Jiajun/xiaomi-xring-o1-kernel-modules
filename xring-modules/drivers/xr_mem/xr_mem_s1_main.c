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
#include <linux/kprobes.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/huge_mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pgtable.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/tracepoint.h>
#include <linux/types.h>
#include <linux/version.h>
#include <asm/pgalloc.h>
#include <asm/pgtable.h>
#include <asm/tlbflush.h>
#include <soc/xring/xring_mem_adapter.h>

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

/* OS4 mthp percpu stats pointer (resolved via kprobe kallsyms_lookup_name; NULL fail-closed) */
struct mthp_stat __percpu *mthp_stats_ptr;
EXPORT_SYMBOL(mthp_stats_ptr);

static void xr_mem_syms_init(void)
{
	typedef unsigned long (*kallsyms_lookup_fn_t)(const char *name);
	struct kprobe kp = { .symbol_name = "kallsyms_lookup_name" };
	kallsyms_lookup_fn_t lookup_fn;
	int ret;

	ret = register_kprobe(&kp);
	if (ret < 0) {
		pr_warn("xr_mem_s1: register_kprobe(kallsyms_lookup_name) failed: %d\n", ret);
		return;
	}
	lookup_fn = (kallsyms_lookup_fn_t)kp.addr;
	unregister_kprobe(&kp);
	if (!lookup_fn)
		return;

	init_mm_ptr = (void *)lookup_fn("init_mm");
	iterate_supers_ptr = (void *)lookup_fn("iterate_supers");
	drop_slab_ptr = (void *)lookup_fn("drop_slab");
	try_to_compact_pages_ptr = (void *)lookup_fn("try_to_compact_pages");
	try_to_free_pages_ptr = (void *)lookup_fn("try_to_free_pages");
	mthp_stats_ptr = (struct mthp_stat __percpu *)lookup_fn("mthp_stats");
}

static bool xr_pgattr_change_is_safe(u64 old, u64 new_val)
{
	pteval_t mask = PTE_PXN | PTE_RDONLY | PTE_WRITE | PTE_NG;

	if (old == 0 || new_val == 0)
		return true;
	if ((old | new_val) & PTE_CONT)
		return false;
	if (old & ~new_val & PTE_NG)
		return false;
	if (((old & PTE_ATTRINDX_MASK) == PTE_ATTRINDX(MT_NORMAL) ||
	     (old & PTE_ATTRINDX_MASK) == PTE_ATTRINDX(MT_NORMAL_TAGGED)) &&
	    ((new_val & PTE_ATTRINDX_MASK) == PTE_ATTRINDX(MT_NORMAL) ||
	     (new_val & PTE_ATTRINDX_MASK) == PTE_ATTRINDX(MT_NORMAL_TAGGED)))
		mask |= PTE_ATTRINDX_MASK;

	return ((old ^ new_val) & ~mask) == 0;
}

static void xr_set_pmd(pmd_t *pmdp, pmd_t pmd)
{
	WRITE_ONCE(*pmdp, pmd);
	if (pmd_valid(pmd)) {
		dsb(ishst);
		isb();
	}
}

static void xr_set_pud(pud_t *pudp, pud_t pud)
{
	WRITE_ONCE(*pudp, pud);
	if (pud_valid(pud)) {
		dsb(ishst);
		isb();
	}
}

static void xr_change_pte_range(struct mm_struct *imm, pmd_t *pmd,
				unsigned long phys, unsigned long addr,
				unsigned long end, pgprot_t prot,
				unsigned long *flags)
{
	pte_t *pte;
	unsigned long pfn = __phys_to_pfn(phys);

	if (pmd_none(*pmd) || pmd_sect(*pmd)) {
		pte_t *pte_page;
		phys_addr_t pte_phys;

		spin_unlock_irqrestore(&imm->page_table_lock, *flags);
		pte_page = (pte_t *)__get_free_page(GFP_KERNEL | __GFP_ZERO);
		spin_lock_irqsave(&imm->page_table_lock, *flags);
		if (!pte_page) {
			pr_err("xr_mem_s1: alloc pte split page failed\n");
			return;
		}
		if (!pmd_none(*pmd) && !pmd_sect(*pmd)) {
			free_page((unsigned long)pte_page);
		} else {
			pte_phys = __pa(pte_page);
			if (pmd_sect(*pmd)) {
				unsigned long spfn = pmd_pfn(*pmd);
				int i;

				for (i = 0; i < PTRS_PER_PTE; i++)
					set_pte(&pte_page[i], pfn_pte(spfn + i, PAGE_KERNEL));
			}
			xr_set_pmd(pmd, __pmd(__phys_to_pmd_val(pte_phys) | PMD_TYPE_TABLE));
			flush_tlb_all();
		}
	}

	pte = pte_offset_kernel(pmd, addr);
	do {
		set_pte(pte, pfn_pte(pfn, prot));
		pfn++;
		pte++;
		addr += PAGE_SIZE;
	} while (addr != end);
}

static void xr_change_pmd_range(struct mm_struct *imm, pud_t *pud,
				unsigned long phys, unsigned long addr,
				unsigned long end, pgprot_t prot,
				unsigned long *flags)
{
	pmd_t *pmd;
	unsigned long next;

	if (pud_none(*pud) || pud_sect(*pud)) {
		pmd_t *pmd_page;
		phys_addr_t pmd_phys;

		spin_unlock_irqrestore(&imm->page_table_lock, *flags);
		pmd_page = (pmd_t *)__get_free_page(GFP_KERNEL | __GFP_ZERO);
		spin_lock_irqsave(&imm->page_table_lock, *flags);
		if (!pmd_page) {
			pr_err("xr_mem_s1: alloc pmd split page failed\n");
			return;
		}
		if (!pud_none(*pud) && !pud_sect(*pud)) {
			free_page((unsigned long)pmd_page);
		} else {
			pmd_phys = __pa(pmd_page);
			if (pud_sect(*pud)) {
				unsigned long saddr = pud_pfn(*pud) << PAGE_SHIFT;
				pgprot_t sprot = __pgprot(pud_val(*pud) ^ saddr);
				int i;

				for (i = 0; i < PTRS_PER_PMD; i++)
					xr_set_pmd(&pmd_page[i],
						   __pmd((saddr + (unsigned long)i * PMD_SIZE) | pgprot_val(sprot)));
			}
			xr_set_pud(pud, __pud(__phys_to_pud_val(pmd_phys) | PUD_TYPE_TABLE));
			flush_tlb_all();
		}
	}

	pmd = pmd_offset(pud, addr);
	do {
		next = pmd_addr_end(addr, end);
		if (((addr | next | phys) & ~PMD_MASK) == 0 && pmd_sect(*pmd)) {
			pmd_t new_pmd = pfn_pmd(__phys_to_pfn(phys), mk_pmd_sect_prot(prot));

			if (xr_pgattr_change_is_safe(READ_ONCE(pmd_val(*pmd)), pmd_val(new_pmd)))
				xr_set_pmd(pmd, new_pmd);
		} else {
			xr_change_pte_range(imm, pmd, phys, addr, next, prot, flags);
		}
		phys += next - addr;
		pmd++;
		addr = next;
	} while (addr != end);
}

static void xr_change_pud_range(struct mm_struct *imm, pgd_t *pgd,
				unsigned long phys, unsigned long addr,
				unsigned long end, pgprot_t prot,
				unsigned long *flags)
{
	p4d_t *p4d = p4d_offset(pgd, addr);
	pud_t *pud = pud_offset(p4d, addr);
	unsigned long next;

	do {
		next = pud_addr_end(addr, end);
		if (((addr | next | phys) & ~PUD_MASK) == 0 && pud_sect(*pud)) {
			pud_t new_pud = pfn_pud(__phys_to_pfn(phys), mk_pud_sect_prot(prot));

			if (xr_pgattr_change_is_safe(READ_ONCE(pud_val(*pud)), pud_val(new_pud)))
				xr_set_pud(pud, new_pud);
		} else {
			xr_change_pmd_range(imm, pud, phys, addr, next, prot, flags);
		}
		phys += next - addr;
		pud++;
		addr = next;
	} while (addr != end);
}

void xring_change_secpage_range(phys_addr_t phys, unsigned long addr,
				unsigned long size, pgprot_t prot)
{
	struct mm_struct *imm = (struct mm_struct *)init_mm_ptr;
	pgd_t *pgd;
	unsigned long next;
	unsigned long end = addr + size;
	unsigned long flags;

	if (!imm || !size)
		return;

	spin_lock_irqsave(&imm->page_table_lock, flags);
	pgd = pgd_offset(imm, addr);
	do {
		next = pgd_addr_end(addr, end);
		xr_change_pud_range(imm, pgd, phys, addr, next, prot, &flags);
		phys += next - addr;
		pgd++;
		addr = next;
	} while (addr != end);
	spin_unlock_irqrestore(&imm->page_table_lock, flags);
}
EXPORT_SYMBOL(xring_change_secpage_range);

/* OS4 mm_event stats callback registry (consumed by stock xr_mem_s2.ko) */
struct mm_event_stats_callback {
	struct list_head list;
	char module_name[32];
	void (*callback)(char *buf, size_t size);
};

static DEFINE_MUTEX(g_mm_event_stats_lock);
static LIST_HEAD(g_mm_event_stats_list);

int mm_event_register_stats_callback(struct mm_event_stats_callback *cb);
int mm_event_register_stats_callback(struct mm_event_stats_callback *cb)
{
	if (!cb) {
		pr_err("mm_event: callback is NULL\n");
		return -EINVAL;
	}
	mutex_lock(&g_mm_event_stats_lock);
	list_add_tail(&cb->list, &g_mm_event_stats_list);
	mutex_unlock(&g_mm_event_stats_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(mm_event_register_stats_callback);

void mm_event_unregister_stats_callback(const char *module_name);
void mm_event_unregister_stats_callback(const char *module_name)
{
	struct mm_event_stats_callback *entry, *tmp;

	if (!module_name)
		return;
	mutex_lock(&g_mm_event_stats_lock);
	list_for_each_entry_safe(entry, tmp, &g_mm_event_stats_list, list) {
		if (strcmp(entry->module_name, module_name) == 0) {
			list_del(&entry->list);
			break;
		}
	}
	mutex_unlock(&g_mm_event_stats_lock);
}
EXPORT_SYMBOL_GPL(mm_event_unregister_stats_callback);

/* OS4 Xiaomi mi_smart_refill fail-closed ABI exports (consumed by stock mi_low_lat_mem.ko) */
DECLARE_TRACE_EVENT(mi_smart_refill_alloc,
	TP_PROTO(void *data, struct page *page, int dmabuf_alloc_from_buddy),
	TP_ARGS(data, page, dmabuf_alloc_from_buddy));
DEFINE_TRACE(mi_smart_refill_alloc,
	TP_PROTO(void *data, struct page *page, int dmabuf_alloc_from_buddy),
	TP_ARGS(data, page, dmabuf_alloc_from_buddy));
EXPORT_TRACEPOINT_SYMBOL_GPL(mi_smart_refill_alloc);

void mi_smart_refill_pools_init(struct list_head *pools, int *count);
void mi_smart_refill_pools_init(struct list_head *pools, int *count)
{
	(void)pools;
	if (count)
		*count = 0;
}
EXPORT_SYMBOL_GPL(mi_smart_refill_pools_init);

void mi_smart_refill_update(void);
void mi_smart_refill_update(void)
{
}
EXPORT_SYMBOL_GPL(mi_smart_refill_update);

void mi_smart_refill_dynamic_page_pool_refill(int id, int count);
void mi_smart_refill_dynamic_page_pool_refill(int id, int count)
{
	(void)id;
	(void)count;
}
EXPORT_SYMBOL_GPL(mi_smart_refill_dynamic_page_pool_refill);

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

	xr_mem_syms_init();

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
MODULE_SOFTDEP("pre: miev");
MODULE_SOFTDEP("pre: xring_smmu");
MODULE_LICENSE("GPL");
MODULE_AUTHOR("X-Ring technologies Inc");
MODULE_DESCRIPTION("XRING O1 unified stage-1 memory and secure DMA-BUF heap driver");
MODULE_SOFTDEP("pre: mitee");
