// SPDX-License-Identifier: GPL-2.0
/*
 * xhee2kvm (dijun minimal safe port): guest memory pinning, dirty-lock
 * reclamation, and fail-closed quarantine (P0-06, P0-07).
 *
 * VMA THP/mlock flag modification and mm->locked_vm mutation are compiled out;
 * the VMM owns its own madvise/mlock policy.
 */
#include <linux/kasan.h>
#include <linux/mm.h>
#include <linux/mmap_lock.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <asm/sysreg.h>

#include "xk.h"

unsigned long xk_dcache_line = 64;

#define XK_CFG_ORDER		4
#define XK_CFG_BYTES		(PAGE_SIZE << XK_CFG_ORDER)
#define XK_CFG_MAX_EXTENTS	\
	((XK_CFG_BYTES - sizeof(struct xhee_mem_cfg)) / sizeof(struct xhee_mem_extent))

struct xk_quarantine_slot {
	struct list_head node;
	struct page **pages;
	unsigned long npages;
};

static DEFINE_MUTEX(xk_quarantine_lock);
static LIST_HEAD(xk_quarantine_slots);

static bool xk_ranges_overlap(u64 a, u64 alen, u64 b, u64 blen)
{
	return a < b + blen && b < a + alen;
}

/* Caller holds vm->lock. */
int xk_set_memory_region(struct xk_vm *vm,
			 const struct kvm_userspace_memory_region *mr)
{
	struct xk_memslot *slot;
	unsigned int i;

	if (mr->slot >= XK_MAX_SLOTS)
		return -EINVAL;
	if (mr->flags & ~KVM_MEM_LOG_DIRTY_PAGES) {
		pr_info_ratelimited(XK_TAG "pid %d: memory slot %u at %#llx refused flags %#x (read-write only)\n",
				    vm->owner, mr->slot, mr->guest_phys_addr, mr->flags);
		return -EINVAL;
	}
	if (smp_load_acquire(&vm->realized)) {
		if (mr->memory_size)
			pr_info_ratelimited(XK_TAG "vm %d: slot %u (%llu MiB) refused after VM realized\n",
					    vm->xhee_id, mr->slot, mr->memory_size >> 20);
		return -EBUSY;
	}

	slot = &vm->slots[mr->slot];
	if (mr->memory_size == 0) {
		slot->used = false;
		return 0;
	}

	if (!PAGE_ALIGNED(mr->guest_phys_addr) || !PAGE_ALIGNED(mr->memory_size) ||
	    !PAGE_ALIGNED(mr->userspace_addr))
		return -EINVAL;
	if (mr->guest_phys_addr + mr->memory_size < mr->guest_phys_addr ||
	    mr->guest_phys_addr + mr->memory_size > BIT_ULL(XHEE_IPA_BITS))
		return -EINVAL;
	if (!access_ok((void __user *)(unsigned long)mr->userspace_addr,
		       mr->memory_size))
		return -EINVAL;

	for (i = 0; i < XK_MAX_SLOTS; i++) {
		const struct xk_memslot *o = &vm->slots[i];

		if (i == mr->slot || !o->used)
			continue;
		if (xk_ranges_overlap(mr->guest_phys_addr, mr->memory_size,
				      o->gpa, o->size))
			return -EEXIST;
	}

	slot->used = true;
	slot->id = mr->slot;
	slot->flags = mr->flags;
	slot->gpa = mr->guest_phys_addr;
	slot->size = mr->memory_size;
	slot->hva = mr->userspace_addr;
	return 0;
}

bool xk_gpa_in_ram(struct xk_vm *vm, u64 gpa, u64 len)
{
	unsigned int i;

	for (i = 0; i < XK_MAX_SLOTS; i++) {
		const struct xk_memslot *s = &vm->slots[i];

		if (s->used && xk_ranges_overlap(gpa, len, s->gpa, s->size))
			return true;
	}
	return false;
}

static void xk_slot_unpin(struct xk_memslot *slot, bool make_dirty)
{
	if (!slot->pages)
		return;
	if (slot->npages)
		xk_unpin_guest_pages(slot->pages, slot->npages, make_dirty);
	kvfree(slot->pages);
	slot->pages = NULL;
	slot->npages = 0;
}

void xk_mem_unpin_all(struct xk_vm *vm, bool make_dirty)
{
	unsigned int i;

	for (i = 0; i < XK_MAX_SLOTS; i++)
		xk_slot_unpin(&vm->slots[i], make_dirty);
}

/*
 * P0-06: retain GUP pins permanently until reboot when XHEE_VM_DESTROY fails
 * after RAM was handed to EL2, preventing host reallocation of live guest RAM.
 */
u64 xk_mem_quarantine_all(struct xk_vm *vm)
{
	u64 total = 0;
	unsigned int i;

	for (i = 0; i < XK_MAX_SLOTS; i++) {
		struct xk_memslot *slot = &vm->slots[i];
		struct xk_quarantine_slot *qs;

		if (!slot->pages)
			continue;
		total += slot->npages;
		qs = kzalloc(sizeof(*qs), GFP_KERNEL);
		if (qs) {
			qs->pages = slot->pages;
			qs->npages = slot->npages;
			mutex_lock(&xk_quarantine_lock);
			list_add_tail(&qs->node, &xk_quarantine_slots);
			mutex_unlock(&xk_quarantine_lock);
		}
		/* Intentionally detach without calling unpin_user_pages*(). */
		slot->pages = NULL;
		slot->npages = 0;
	}
	return total;
}

static void xk_pin_failed(const struct xk_memslot *slot, unsigned long done,
			  unsigned long want, int err)
{
	const unsigned long addr = slot->hva + (done << PAGE_SHIFT);
	struct mm_struct *mm = current->mm;
	struct vm_area_struct *vma;

	if (!mm) {
		xk_err("guest memory at %#llx: pinning stopped at page %lu of %lu (%d)\n",
		       slot->gpa, done, want, err);
		return;
	}

	mmap_read_lock(mm);
	vma = xk_find_vma_at(mm, addr);
	if (vma && vma->vm_file)
		xk_err("guest memory at %#llx is a mapping of %pD; pinning stopped at page %lu of %lu (%d)\n",
		       slot->gpa, vma->vm_file, done, want, err);
	else
		xk_err("guest memory at %#llx: pinning stopped at page %lu of %lu (%d)\n",
		       slot->gpa, done, want, err);
	mmap_read_unlock(mm);
}

int xk_mem_pin_all(struct xk_vm *vm)
{
	unsigned int i;
	int ret;

	for (i = 0; i < XK_MAX_SLOTS; i++) {
		struct xk_memslot *slot = &vm->slots[i];
		unsigned long want, done = 0;

		if (!slot->used)
			continue;
		want = slot->size >> PAGE_SHIFT;
		slot->pages = kvmalloc_array(want, sizeof(*slot->pages),
					     GFP_KERNEL_ACCOUNT);
		if (!slot->pages) {
			ret = -ENOMEM;
			goto fail;
		}
		while (done < want) {
			int n = pin_user_pages_fast(slot->hva + (done << PAGE_SHIFT),
						    min(want - done, 512UL),
						    FOLL_WRITE | FOLL_LONGTERM,
						    slot->pages + done);
			if (n <= 0) {
				slot->npages = done;
				ret = n ? n : -EFAULT;
				xk_pin_failed(slot, done, want, ret);
				goto fail;
			}
			done += n;
			cond_resched();
		}
		slot->npages = done;
	}
	return 0;
fail:
	xk_mem_unpin_all(vm, false);
	return ret;
}

static unsigned int xk_fill_cfg(struct xhee_mem_cfg *cfg, const struct xk_memslot *slot,
				unsigned long *pos, unsigned long max_run,
				unsigned long align)
{
	unsigned long i = *pos;
	unsigned int n = 0;

	cfg->ipa_base = slot->gpa + (i << PAGE_SHIFT);
	cfg->pad0 = 0;
	while (i < slot->npages && n < XK_CFG_MAX_EXTENTS) {
		unsigned long pfn = page_to_pfn(slot->pages[i]);
		unsigned long run = 1;

		while (i + run < slot->npages && run < max_run &&
		       page_to_pfn(slot->pages[i + run]) == pfn + run &&
		       !(align && ((pfn + run) & (align - 1)) == 0))
			run++;
		cfg->extent[n].pa = PFN_PHYS(pfn);
		cfg->extent[n].nr_pages = run;
		n++;
		i += run;
	}
	cfg->nr_extents = n;
	*pos = i;
	return n;
}

static unsigned long xk_count_extents(const struct xk_memslot *slot)
{
	unsigned long i = 0, n = 0;

	while (i < slot->npages) {
		unsigned long pfn = page_to_pfn(slot->pages[i]);
		unsigned long run = 1;

		while (i + run < slot->npages &&
		       page_to_pfn(slot->pages[i + run]) == pfn + run)
			run++;
		i += run;
		n++;
	}
	return n;
}

static void xk_mem_account(struct xk_vm *vm, const struct xhee_mem_cfg *cfg)
{
	u64 ipa = cfg->ipa_base;
	unsigned int i;

	for (i = 0; i < cfg->nr_extents; i++) {
		const u64 bytes = (u64)cfg->extent[i].nr_pages << PAGE_SHIFT;

		vm->mem_extents++;
		vm->mem_pages += cfg->extent[i].nr_pages;
		if (!((ipa ^ cfg->extent[i].pa) & (PMD_SIZE - 1))) {
			u64 first = ALIGN(ipa, PMD_SIZE);
			u64 last = ALIGN_DOWN(ipa + bytes, PMD_SIZE);

			if (last > first)
				vm->mem_block_pages += (last - first) >> PAGE_SHIFT;
		}
		ipa += bytes;
	}
}

static long xk_send_cfg(struct xk_vm *vm, struct xhee_mem_cfg *cfg)
{
	size_t bytes = sizeof(*cfg) + cfg->nr_extents * sizeof(cfg->extent[0]);

	xk_flush_dcache(cfg, bytes);
	return xk_hvc(XHEE_VM_SET_MEMORY, vm->xhee_id, bytes, virt_to_phys(cfg),
		      0, NULL);
}

int xk_mem_program(struct xk_vm *vm)
{
	static const struct {
		unsigned long max_run;
		unsigned long align;
	} tries[] = {
		{ ULONG_MAX, 0 },
		{ 512, 512 },
		{ 1, 0 },
	};
	struct xhee_mem_cfg *cfg;
	struct page *cfg_page;
	unsigned long total = 0;
	unsigned int i;
	int ret = 0;

	for (i = 0; i < XK_MAX_SLOTS; i++)
		if (vm->slots[i].used)
			total += xk_count_extents(&vm->slots[i]);
	if (total > xk_max_extents) {
		xk_err("vm %d: guest memory has %lu physical extents (max_extents=%u)\n",
		       vm->xhee_id, total, xk_max_extents);
		return -E2BIG;
	}
	vm->mem_pages = vm->mem_extents = vm->mem_block_pages = 0;

	cfg_page = alloc_pages(GFP_KERNEL | __GFP_ZERO, XK_CFG_ORDER);
	if (!cfg_page)
		return -ENOMEM;
	cfg = page_address(cfg_page);

	for (i = 0; i < XK_MAX_SLOTS && !ret; i++) {
		const struct xk_memslot *slot = &vm->slots[i];
		unsigned long pos = 0;

		if (!slot->used)
			continue;
		while (pos < slot->npages) {
			unsigned long start = pos;
			unsigned int t;
			long st = -EINVAL;

			/* Record ownership BEFORE handing RAM extents to XHEE (P0-06). */
			vm->mem_handed_to_xhee = true;
			for (t = 0; t < ARRAY_SIZE(tries); t++) {
				pos = start;
				xk_fill_cfg(cfg, slot, &pos, tries[t].max_run,
					    tries[t].align);
				st = xk_send_cfg(vm, cfg);
				if (st != -EINVAL)
					break;
			}
			if (st && st != -EINVAL)
				xk_poison("XHEE ran out of memory describing guest RAM");
			if (st) {
				xk_err("vm %d: XHEE refused memory at ipa %#llx (%ld)\n",
				       vm->xhee_id, cfg->ipa_base, st);
				ret = -EIO;
				break;
			}
			xk_mem_account(vm, cfg);
			cond_resched();
		}
	}

	if (!ret && vm->stub) {
		cfg->ipa_base = vm->stub_ipa;
		cfg->nr_extents = 1;
		cfg->pad0 = 0;
		cfg->extent[0].pa = page_to_phys(vm->stub);
		cfg->extent[0].nr_pages = XK_STUB_PAGES;
		vm->stub_handed_to_xhee = true;
		if (xk_send_cfg(vm, cfg)) {
			xk_err("vm %d: XHEE refused the boot stub region\n",
			       vm->xhee_id);
			ret = -EIO;
		}
	}

	__free_pages(cfg_page, XK_CFG_ORDER);
	if (!ret)
		xk_info("vm %d: guest memory %llu MiB in %llu extents, %llu MiB of it in 2 MiB blocks\n",
			vm->xhee_id, vm->mem_pages >> (20 - PAGE_SHIFT), vm->mem_extents,
			vm->mem_block_pages >> (20 - PAGE_SHIFT));
	return ret;
}

void xk_flush_dcache(void *va, size_t len)
{
	unsigned long line = xk_dcache_line;
	unsigned long p = (unsigned long)kasan_reset_tag(va);
	unsigned long end = p + len;

	for (p &= ~(line - 1); p < end; p += line)
		asm volatile("dc civac, %0" : : "r" (p) : "memory");
	asm volatile("dsb ish" : : : "memory");
}

void xk_mem_flush_all(struct xk_vm *vm)
{
	unsigned int i;

	for (i = 0; i < XK_MAX_SLOTS; i++) {
		const struct xk_memslot *slot = &vm->slots[i];
		unsigned long n;

		if (!slot->used)
			continue;
		for (n = 0; n < slot->npages; n++) {
			xk_flush_dcache(page_address(slot->pages[n]), PAGE_SIZE);
			if ((n & 0xff) == 0xff)
				cond_resched();
		}
	}
	if (vm->stub)
		xk_flush_dcache(page_address(vm->stub), XK_STUB_SIZE);
}

static int xk_guest_rw(struct xk_vm *vm, u64 gpa, void *buf, size_t len, bool write)
{
	while (len) {
		const struct xk_memslot *slot = NULL;
		unsigned long idx, off, chunk;
		unsigned int i;
		void *p;

		for (i = 0; i < XK_MAX_SLOTS; i++) {
			const struct xk_memslot *s = &vm->slots[i];

			if (s->used && s->pages && gpa >= s->gpa &&
			    gpa < s->gpa + s->size) {
				slot = s;
				break;
			}
		}
		if (!slot)
			return -EFAULT;
		idx = (gpa - slot->gpa) >> PAGE_SHIFT;
		off = offset_in_page(gpa);
		chunk = min_t(size_t, len, PAGE_SIZE - off);
		if (idx >= slot->npages)
			return -EFAULT;
		p = page_address(slot->pages[idx]) + off;
		if (write)
			memcpy(p, buf, chunk);
		else
			memcpy(buf, p, chunk);
		buf += chunk;
		gpa += chunk;
		len -= chunk;
	}
	return 0;
}

int xk_guest_read(struct xk_vm *vm, u64 gpa, void *buf, size_t len)
{
	return xk_guest_rw(vm, gpa, buf, len, false);
}

int xk_guest_write(struct xk_vm *vm, u64 gpa, const void *buf, size_t len)
{
	return xk_guest_rw(vm, gpa, (void *)buf, len, true);
}
