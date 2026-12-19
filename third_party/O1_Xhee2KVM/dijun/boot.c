// SPDX-License-Identifier: GPL-2.0
/*
 * xhee2kvm (dijun minimal safe port): turning a configured KVM-style VM into
 * an XHEE VM, with deterministic destroy/quarantine and acquire-release
 * realize publication (P0-06, P0-08).
 */
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/sort.h>
#include <asm/ptrace.h>

#include "xk.h"

static const struct xk_range xk_default_mmio[] = {
	{ 0x00000000, 0x00010000 },
	{ 0x00010000, 0x00110000 },
	{ 0x02000000, 0x04000000 },
};

static unsigned int xk_range_sub(struct xk_range *r, unsigned int n,
				 unsigned int max, u64 s, u64 e)
{
	unsigned int i = 0;

	while (i < n) {
		if (e <= r[i].start || s >= r[i].end) {
			i++;
		} else if (s <= r[i].start && e >= r[i].end) {
			r[i] = r[--n];
		} else if (s > r[i].start && e < r[i].end) {
			if (n < max) {
				r[n].start = e;
				r[n].end = r[i].end;
				n++;
			}
			r[i].end = s;
			i++;
		} else {
			if (s <= r[i].start)
				r[i].start = e;
			else
				r[i].end = s;
			i++;
		}
	}
	return n;
}

static int xk_range_cmp_size(const void *a, const void *b)
{
	const struct xk_range *x = a, *y = b;
	u64 sx = x->end - x->start, sy = y->end - y->start;

	return sx < sy ? -1 : sx > sy;
}

#define XK_IMAGE_SIZE_OFF	16
#define XK_IMAGE_MAGIC_OFF	56
#define XK_IMAGE_MAGIC		0x644d5241U
#define XK_SCAN_MAX		(256ULL << 20)
#define XK_SCAN_CHUNK		(64U << 10)
#define XK_SCAN_OVERLAP		32U

static void xk_payload_scan(struct xk_vm *vm, bool *linux_kernel, bool *power_drivers)
{
	static const char banner[] = "Linux version ";
	static const char off[] = "syscon-poweroff", reboot[] = "syscon-reboot";
	const size_t longest = sizeof(off);
	bool has_banner = false, has_off = false, has_reboot = false;
	u64 gpa = vm->vcpus[0]->pc, size;
	size_t have = 0;
	u8 hdr[64], *buf;

	*linux_kernel = false;
	*power_drivers = false;
	if (xk_guest_read(vm, gpa, hdr, sizeof(hdr)) ||
	    get_unaligned_le32(hdr + XK_IMAGE_MAGIC_OFF) != XK_IMAGE_MAGIC)
		return;
	size = get_unaligned_le64(hdr + XK_IMAGE_SIZE_OFF);
	if (!size || size > XK_SCAN_MAX)
		size = XK_SCAN_MAX;
	buf = kvmalloc(XK_SCAN_CHUNK + XK_SCAN_OVERLAP, GFP_KERNEL);
	if (!buf)
		return;

	while (size && !(has_banner && has_off && has_reboot)) {
		size_t chunk = min_t(u64, size, XK_SCAN_CHUNK), n, i;

		if (xk_guest_read(vm, gpa, buf + have, chunk))
			break;
		n = have + chunk;
		for (i = 0; i + longest <= n; i++) {
			const u8 *p = buf + i;

			if (*p == 'L')
				has_banner |= !memcmp(p, banner, sizeof(banner) - 1);
			else if (*p != 's')
				continue;
			else if (!memcmp(p, off, sizeof(off)))
				has_off = true;
			else if (!memcmp(p, reboot, sizeof(reboot)))
				has_reboot = true;
		}
		have = min_t(size_t, n, XK_SCAN_OVERLAP);
		memmove(buf, buf + n - have, have);
		gpa += chunk;
		size -= chunk;
		cond_resched();
	}
	kvfree(buf);
	*linux_kernel = has_banner;
	*power_drivers = has_off && has_reboot;
}

static void xk_payload(struct xk_vm *vm, bool *linux_kernel, bool *power_drivers)
{
	if (!vm->payload_scanned) {
		xk_payload_scan(vm, &vm->payload_linux, &vm->payload_power);
		vm->payload_scanned = true;
	}
	*linux_kernel = vm->payload_linux;
	*power_drivers = vm->payload_power;
}

static bool xk_fdt_adapt(struct xk_vm *vm, u64 fdt_gpa, const u8 *blob, u32 total,
			 const struct xk_fdt_info *info)
{
	struct xk_fdt_edit e = {
		.psci_smc = xk_psci_smc,
		.phandle = info->max_phandle + 1,
		.addr_cells = info->addr_cells,
		.size_cells = info->size_cells,
	};
	bool describable = vm->power_ipa && !info->power_nodes &&
			   info->max_phandle < 0xfffffffeU &&
			   (info->addr_cells == 2 ||
			    (info->addr_cells == 1 && !upper_32_bits(vm->power_ipa))) &&
			   (info->size_cells == 1 || info->size_cells == 2);
	bool linux_kernel = false, power_drivers = false, moved = false;
	bool scanned = false;
	u8 *out = NULL, *tail = NULL;
	size_t n;

	if (xk_psci01 && vm->stub && info->psci && info->psci_std && !info->psci_ids) {
		xk_payload(vm, &linux_kernel, &power_drivers);
		scanned = true;
		e.psci01 = xk_psci01 > 1 || !linux_kernel ||
			   (power_drivers && (describable || info->power_nodes));
		if (!e.psci01)
			xk_warn("vm %d: guest kernel lacks syscon-poweroff/reboot; keeping VMM PSCI\n",
				vm->xhee_id);
	}
	if (e.psci01 && describable)
		e.power_ipa = vm->power_ipa;
	e.no_dma_pool = info->dma_pool && !xk_dma_pool;
	e.no_wdt = info->wdt_intid && xk_wdt_off;
	if (xk_pci_carve && info->pci_ranges_len && vm->stub) {
		if (!scanned)
			xk_payload(vm, &linux_kernel, &power_drivers);
		if (!linux_kernel) {
			e.pci_ranges = info->pci_ranges;
			e.pci_ranges_len = info->pci_ranges_len;
		}
	}

	if (e.psci01 || e.no_dma_pool || e.no_wdt || e.pci_ranges) {
		out = kvmalloc(total + XK_FDT_EDIT_ROOM, GFP_KERNEL);
		tail = kvmalloc(XK_FDT_EDIT_ROOM, GFP_KERNEL);
		n = out && tail ? xk_fdt_edit(blob, total, out, total + XK_FDT_EDIT_ROOM, &e) : 0;
		if (n > total && (xk_guest_read(vm, fdt_gpa + total, tail, n - total) ||
				  memchr_inv(tail, 0, n - total)))
			n = 0;
		if (n && !xk_guest_write(vm, fdt_gpa, out, n)) {
			moved = true;
			vm->psci01 = e.psci01;
		} else {
			xk_warn("vm %d: the device tree could not be rewritten; keeping VMM copy\n",
				vm->xhee_id);
		}
		kvfree(tail);
		kvfree(out);
	}
	if (!moved && info->psci_method && xk_psci_smc &&
	    !memcmp(blob + info->psci_method, "hvc", 4)) {
		xk_guest_write(vm, fdt_gpa + info->psci_method, "smc", 4);
		xk_dbg(1, "vm %d: PSCI conduit in the device tree changed to SMC\n",
		       vm->xhee_id);
	}
	return moved;
}

static unsigned int xk_scan_guest_fdt(struct xk_vm *vm, u64 fdt_gpa,
				      struct xk_range *r, unsigned int max)
{
	u64 cap = (u64)xk_guard_max_pages << PAGE_SHIFT;
	struct xk_fdt_info info;
	struct xk_range none;
	u8 hdr[8];
	void *blob;
	u32 total;
	int n = -ENOENT, i;

	if (!xk_guest_read(vm, fdt_gpa, hdr, sizeof(hdr)) &&
	    get_unaligned_be32(hdr) == 0xd00dfeedU) {
		total = get_unaligned_be32(hdr + 4);
		if (total >= 40 && total <= XHEE_DTB_MAX_SIZE) {
			blob = kvmalloc(total, GFP_KERNEL);
			if (blob) {
				if (!xk_guest_read(vm, fdt_gpa, blob, total))
					n = xk_fdt_collect_mmio(blob, total,
								r ? r : &none,
								r ? max : 0,
								cap, &info);
				for (i = 0; r && i < n; i++)
					if (vm->power_ipa < r[i].end &&
					    vm->power_ipa + XK_POWER_SIZE > r[i].start)
						vm->power_ipa = 0;
				if (n >= 0 && r && info.ranges_lost)
					xk_warn("vm %d: device tree names more than %u MMIO ranges\n",
						vm->xhee_id, max);
				if (n >= 0)
					xk_fdt_adapt(vm, fdt_gpa, blob, total, &info);
				kvfree(blob);
			}
		}
	}
	if (n < 0)
		xk_warn("vm %d: no usable device tree at guest %#llx\n",
			vm->xhee_id, fdt_gpa);
	if (!r)
		return 0;
	if (n > 0)
		return n;

	xk_warn("vm %d: guarding default MMIO layout\n", vm->xhee_id);
	n = min_t(unsigned int, max, ARRAY_SIZE(xk_default_mmio));
	memcpy(r, xk_default_mmio, n * sizeof(*r));
	return n;
}

static int xk_stub_build(struct xk_vm *vm)
{
	const struct xk_vcpu *v0 = vm->vcpus[0];
	const size_t code = xk_stub_end - xk_stub_begin;
	void *base = page_address(vm->stub);
	struct xk_range *r;
	unsigned int n, i, total = 0;
	u64 budget = xk_guard_max_pages;
	u64 *tbl, *regs;

	if (code > XK_STUB_REGS_OFF)
		return -ENOSPC;
	memset(base, 0, XK_STUB_SIZE);
	memcpy(base, xk_stub_begin, code);

	regs = base + XK_STUB_REGS_OFF;
	regs[0] = v0->gpr[0];
	regs[1] = v0->gpr[1];
	regs[2] = v0->gpr[2];
	regs[3] = v0->gpr[3];
	regs[4] = v0->pc;
	if (xk_group1) {
		regs[5] = vm->xgicd_base;
		regs[6] = vm->xgicr_base;
		regs[7] = xk_sgic_seed(vm, &regs[8]);
	}

	if (!xk_build_cfg_fdt(base + XK_STUB_FDT_OFF, PAGE_SIZE,
			      lower_32_bits(vm->stub_ipa), XK_STUB_SIZE))
		return -ENOSPC;

	r = kcalloc(XK_MAX_RANGES, sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	n = xk_scan_guest_fdt(vm, v0->gpr[0], r, XK_MAX_RANGES / 2);

	for (i = 0; i < n; i++) {
		r[i].start = round_down(r[i].start, PAGE_SIZE);
		r[i].end = min_t(u64, round_up(r[i].end, PAGE_SIZE),
				 BIT_ULL(XHEE_IPA_BITS));
		if (r[i].end < r[i].start)
			r[i].end = r[i].start;
	}
	if (vm->power_ipa) {
		n = xk_range_sub(r, n, XK_MAX_RANGES, vm->power_ipa,
				 vm->power_ipa + XK_POWER_SIZE);
		if (n < XK_MAX_RANGES) {
			r[n].start = vm->power_ipa;
			r[n].end = vm->power_ipa + XK_POWER_SIZE;
			n++;
		} else {
			vm->power_ipa = 0;
		}
	}
	for (i = 0; i < XK_MAX_SLOTS; i++)
		if (vm->slots[i].used)
			n = xk_range_sub(r, n, XK_MAX_RANGES, vm->slots[i].gpa,
					 vm->slots[i].gpa + vm->slots[i].size);
	if (xk_sgic_dist_only(vm)) {
		n = xk_range_sub(r, n, XK_MAX_RANGES, vm->xgicr_base,
				 vm->xgicr_base + (u64)vm->nr_vcpus * XHEE_GICR_FRAME_SIZE);
		n = xk_range_sub(r, n, XK_MAX_RANGES, vm->xgicd_base,
				 vm->xgicd_base + XHEE_GICD_SIZE);
	} else {
		n = xk_range_sub(r, n, XK_MAX_RANGES, vm->xgicr_base,
				 vm->xgicd_base + XHEE_GICD_SIZE);
	}
	if (vm->sgic) {
		const bool both = !xk_sgic_dist_only(vm);

		n = xk_range_sub(r, n, XK_MAX_RANGES, vm->gicd_base,
				 vm->gicd_base + XHEE_GICD_SIZE);
		if (both)
			n = xk_range_sub(r, n, XK_MAX_RANGES, vm->gicr_base,
					 vm->gicr_base + XHEE_GICR_FRAME_SIZE);
		if (n + 2 <= XK_MAX_RANGES) {
			r[n].start = vm->gicd_base;
			r[n].end = vm->gicd_base + XHEE_GICD_SIZE;
			n++;
			if (both) {
				r[n].start = vm->gicr_base;
				r[n].end = vm->gicr_base + XHEE_GICR_FRAME_SIZE;
				n++;
			}
		}
	}
	n = xk_range_sub(r, n, XK_MAX_RANGES, vm->stub_ipa,
			 vm->stub_ipa + XK_STUB_SIZE);

	sort(r, n, sizeof(*r), xk_range_cmp_size, NULL);
	for (i = 0; i < n; i++) {
		u64 pages = (r[i].end - r[i].start) >> PAGE_SHIFT;

		if (pages > budget)
			pages = budget;
		r[i].end = r[i].start + (pages << PAGE_SHIFT);
		budget -= pages;
	}

	tbl = base + XK_STUB_TABLE_OFF;
	for (i = n; i-- > 0; ) {
		u64 pages = (r[i].end - r[i].start) >> PAGE_SHIFT;

		if (!pages)
			continue;
		if ((void *)(tbl + 4) > base + XK_STUB_SIZE)
			break;
		*tbl++ = r[i].start;
		*tbl++ = pages;
		total += pages;
	}
	*tbl++ = 0;
	*tbl = 0;
	vm->guard_pages = total;
	kfree(r);
	return 0;
}

static long xk_create_vgic(struct xk_vm *vm)
{
	struct xhee_dev_desc *d = (void *)get_zeroed_page(GFP_KERNEL);
	long st;

	if (!d)
		return -ENOMEM;

	d->type = XHEE_DEV_VGICD;
	d->base = vm->xgicd_base;
	d->size = XHEE_GICD_SIZE;
	st = xk_hvc(XHEE_VM_CREATE_DEVICE, vm->xhee_id, virt_to_phys(d), 0, 0, NULL);
	if (st) {
		xk_err("vm %d: vGIC distributor at %#llx refused (%ld)\n",
		       vm->xhee_id, vm->xgicd_base, st);
		xk_poison("XHEE device registration failed");
		goto out;
	}

	memset(d, 0, sizeof(*d));
	d->type = XHEE_DEV_VGICR;
	d->base = vm->xgicr_base;
	d->size = XHEE_GICR_FRAME_SIZE;
	st = xk_hvc(XHEE_VM_CREATE_DEVICE, vm->xhee_id, virt_to_phys(d), 0, 0, NULL);
	if (st) {
		xk_err("vm %d: vGIC redistributors at %#llx refused (%ld)\n",
		       vm->xhee_id, vm->xgicr_base, st);
		xk_poison("XHEE device registration failed");
	}
out:
	free_page((unsigned long)d);
	return st;
}

static long xk_set_reg(struct xk_vm *vm, int vcpu, u64 reg, u64 val)
{
	long st = xk_hvc(XHEE_VCPU_SET_REG, vm->xhee_id, vcpu, reg, val, NULL);

	if (st)
		xk_err("vm %d vcpu %d: set register %#llx refused (%ld)\n",
		       vm->xhee_id, vcpu, reg, st);
	return st;
}

static u64 xk_sanitise_pstate(u64 pstate)
{
	return (pstate & (PSR_D_BIT | PSR_A_BIT | PSR_I_BIT | PSR_F_BIT)) |
	       PSR_MODE_EL1h;
}

static int xk_check_config(struct xk_vm *vm)
{
	unsigned int i;

	if (!vm->nr_vcpus || !vm->vcpus[0]) {
		xk_err("no vCPU 0\n");
		return -EINVAL;
	}
	for (i = 0; i < vm->nr_vcpus; i++) {
		if (!vm->vcpus[i]) {
			xk_err("vCPU ids must be 0..n-1 with no holes (vCPU %u missing)\n", i);
			return -EINVAL;
		}
		if (!vm->vcpus[i]->inited)
			return -ENOEXEC;
	}
	if (!vm->vgic_created || !vm->gicd_base || !vm->gicr_base) {
		xk_err("a GICv3 with distributor and redistributor addresses is required\n");
		return -ENODEV;
	}
	if (vm->gicr_base + (u64)vm->nr_vcpus * XHEE_GICR_FRAME_SIZE > vm->gicd_base) {
		xk_err("XHEE needs every redistributor frame below the distributor (GICD %#llx, GICR %#llx x %u)\n",
		       vm->gicd_base, vm->gicr_base, vm->nr_vcpus);
		return -EINVAL;
	}
	for (i = 0; i < XK_MAX_SLOTS; i++)
		if (vm->slots[i].used)
			return 0;
	xk_err("no guest memory\n");
	return -EINVAL;
}

static bool xk_vm_has_pinned_mem(const struct xk_vm *vm)
{
	unsigned int i;

	for (i = 0; i < XK_MAX_SLOTS; i++)
		if (vm->slots[i].pages)
			return true;
	return false;
}

/*
 * P0-06: bind XHEE VM destruction acknowledgement strictly to host page
 * reclamation. If XHEE_VM_DESTROY returns an error, any pages already handed
 * to XHEE are quarantined (never unpinned/freed back to Linux) and the module
 * is poisoned and pinned until reboot.
 */
void xk_vm_unrealize(struct xk_vm *vm)
{
	struct xk_destroy_input in = { 0 };
	unsigned long flags;
	long st = 0;
	int xid = vm->xhee_id;
	u64 q_pages = 0;
	u32 actions;
	unsigned int i;

	spin_lock_irqsave(&vm->irq_lock, flags);
	smp_store_release(&vm->realized, false);
	spin_unlock_irqrestore(&vm->irq_lock, flags);

	if (xid > 0) {
		in.xhee_created = true;
		st = xk_hvc(XHEE_VM_DESTROY, xid, 0, 0, 0, NULL);
		in.destroy_status = st;
		if (st) {
			vm->destroy_failed = true;
			vm->destroy_err = st;
			vm->quarantined_xhee_id = xid;
			WRITE_ONCE(vm->failed, true);
			xk_err("vm %d: XHEE_VM_DESTROY failed (%ld); withholding host page release\n",
			       xid, st);
		} else {
			xk_dbg(1, "vm %d: destroyed\n", xid);
		}
		vm->xhee_id = -1;
	}

	in.has_pinned_mem = xk_vm_has_pinned_mem(vm);
	in.mem_handed_to_xhee = vm->mem_handed_to_xhee;
	in.has_stub = vm->stub != NULL;
	in.stub_handed_to_xhee = vm->stub_handed_to_xhee;
	in.has_xrun = vm->xrun_handed_to_xhee;
	in.xrun_handed_to_xhee = vm->xrun_handed_to_xhee;

	actions = xk_decide_destroy_actions(&in);

	if (actions & XK_ACT_POISON_MODULE)
		xk_poison("XHEE_VM_DESTROY failed");

	if (actions & XK_ACT_QUARANTINE_MEM)
		q_pages += xk_mem_quarantine_all(vm);
	else if (actions & XK_ACT_UNPIN_DIRTY)
		xk_mem_unpin_all(vm, true);
	else if (actions & XK_ACT_UNPIN_CLEAN)
		xk_mem_unpin_all(vm, false);

	if (actions & XK_ACT_QUARANTINE_STUB) {
		if (vm->stub) {
			q_pages += XK_STUB_PAGES;
			vm->stub = NULL;
		}
	} else if (actions & XK_ACT_FREE_STUB) {
		if (vm->stub) {
			__free_pages(vm->stub, XK_STUB_ORDER);
			vm->stub = NULL;
		}
	}

	if (actions & XK_ACT_QUARANTINE_XRUN) {
		for (i = 0; i < XK_MAX_VCPUS; i++) {
			struct xk_vcpu *v = vm->vcpus[i];

			if (v && v->xrun_handed_to_xhee && !v->xrun_quarantined) {
				v->xrun_quarantined = true;
				q_pages++;
			}
		}
	}

	if (actions & XK_ACT_HOLD_MODULE_REF)
		xk_record_quarantine(xid, st, q_pages, true);

	if (!vm->destroy_failed) {
		vm->mem_handed_to_xhee = false;
		vm->stub_handed_to_xhee = false;
		vm->xrun_handed_to_xhee = false;
	}
	vm->power_ipa = 0;
	xk_sgic_free(vm);
	vm->payload_scanned = false;
}

int xk_vm_realize(struct xk_vm *vm)
{
	struct xk_vcpu *v0;
	unsigned long id = 0, flags;
	u64 dtb_ipa, dtb_size, x0, pc;
	unsigned int i;
	long st;
	int ret;

	mutex_lock(&vm->lock);
	if (smp_load_acquire(&vm->realized)) {
		ret = 0;
		goto unlock;
	}
	if (READ_ONCE(vm->failed) || READ_ONCE(xk_poisoned)) {
		xk_dbg(1, "not building a VM: %s\n",
		       READ_ONCE(vm->failed) ? "this one already failed" : "XHEE is poisoned");
		ret = -EIO;
		goto unlock;
	}
	ret = xk_check_config(vm);
	if (ret)
		goto unlock;
	v0 = vm->vcpus[0];

	ret = xk_mem_pin_all(vm);
	if (ret) {
		xk_err("cannot pin guest memory (%d)\n", ret);
		goto fail;
	}

	if (xk_guard) {
		vm->stub_ipa = xk_stub_ipa;
		if (!PAGE_ALIGNED(vm->stub_ipa) ||
		    vm->stub_ipa + XK_STUB_SIZE > BIT_ULL(XHEE_IPA_BITS) ||
		    xk_gpa_in_ram(vm, vm->stub_ipa, XK_STUB_SIZE) ||
		    (vm->stub_ipa < vm->gicd_base + XHEE_GICD_SIZE &&
		     vm->stub_ipa + XK_STUB_SIZE > vm->gicr_base)) {
			xk_err("stub_ipa %#llx collides with guest memory map\n", vm->stub_ipa);
			ret = -EINVAL;
			goto fail;
		}
		vm->stub = alloc_pages(GFP_KERNEL | __GFP_ZERO, XK_STUB_ORDER);
		if (!vm->stub) {
			ret = -ENOMEM;
			goto fail;
		}
		vm->power_ipa = xk_power_ipa;
		if (!PAGE_ALIGNED(vm->power_ipa) ||
		    vm->power_ipa + XK_POWER_SIZE > BIT_ULL(XHEE_IPA_BITS) ||
		    xk_gpa_in_ram(vm, vm->power_ipa, XK_POWER_SIZE) ||
		    (vm->power_ipa < vm->gicd_base + XHEE_GICD_SIZE &&
		     vm->power_ipa + XK_POWER_SIZE > vm->gicr_base) ||
		    (vm->power_ipa < vm->stub_ipa + XK_STUB_SIZE &&
		     vm->power_ipa + XK_POWER_SIZE > vm->stub_ipa))
			vm->power_ipa = 0;
	}

	st = xk_hvc(XHEE_VM_CREATE, 0, 0, 0, 0, &id);
	if (st || id < 1 || id > XHEE_MAX_VMS) {
		xk_err("XHEE would not create a VM (%ld, id %lu)\n", st, id);
		ret = -ENOSPC;
		goto fail;
	}
	vm->xhee_id = id;
	xk_info("vm %d: created for pid %d, %u vCPU(s)\n", vm->xhee_id,
		vm->owner, vm->nr_vcpus);

	vm->xgicd_base = vm->gicd_base;
	vm->xgicr_base = vm->gicr_base;
	if (vm->stub) {
		bool linux_kernel, power_drivers;

		xk_payload(vm, &linux_kernel, &power_drivers);
		xk_sgic_setup(vm, !linux_kernel);
	}

	ret = -EIO;
	if (xk_create_vgic(vm))
		goto fail;

	for (i = 0; i < vm->nr_vcpus; i++) {
		/* Mark ownership BEFORE exposing xrun_page PA to EL2. */
		vm->xrun_handed_to_xhee = true;
		vm->vcpus[i]->xrun_handed_to_xhee = true;
		st = xk_hvc(XHEE_VCPU_CREATE, vm->xhee_id, i,
			    page_to_phys(vm->vcpus[i]->xrun_page), 0, NULL);
		if (st) {
			xk_err("vm %d: vCPU %u refused (%ld)\n", vm->xhee_id, i, st);
			xk_poison("XHEE vCPU creation failed");
			goto fail;
		}
	}

	if (vm->stub) {
		ret = xk_stub_build(vm);
		if (ret)
			goto fail;
		ret = -EIO;
		dtb_ipa = vm->stub_ipa + XK_STUB_FDT_OFF;
		dtb_size = PAGE_SIZE;
		x0 = dtb_ipa;
		pc = vm->stub_ipa;
	} else {
		u8 hdr[8];

		dtb_ipa = v0->gpr[0];
		dtb_size = XHEE_DTB_MAX_SIZE;
		xk_scan_guest_fdt(vm, dtb_ipa, NULL, 0);
		if (!xk_guest_read(vm, dtb_ipa, hdr, sizeof(hdr)) &&
		    get_unaligned_be32(hdr) == 0xd00dfeedU)
			dtb_size = clamp_t(u64, get_unaligned_be32(hdr + 4),
					   PAGE_SIZE, XHEE_DTB_MAX_SIZE);
		x0 = v0->gpr[0];
		pc = v0->pc;
	}

	if (xk_mem_program(vm))
		goto fail;

	st = xk_hvc(XHEE_VM_SET_DTB, vm->xhee_id, dtb_ipa, dtb_size, 0, NULL);
	if (st) {
		xk_err("vm %d: device tree at %#llx refused (%ld)\n",
		       vm->xhee_id, dtb_ipa, st);
		goto fail;
	}

	if (xk_set_reg(vm, 0, XHEE_REG_X0, x0) ||
	    xk_set_reg(vm, 0, XHEE_REG_PC, pc) ||
	    xk_set_reg(vm, 0, XHEE_REG_PSTATE, xk_sanitise_pstate(v0->pstate)))
		goto fail;
	for (i = 1; i < vm->nr_vcpus; i++)
		if (xk_set_reg(vm, i, XHEE_REG_PSTATE,
			       xk_sanitise_pstate(vm->vcpus[i]->pstate)))
			goto fail;

	xk_mem_flush_all(vm);

	/*
	 * Publish vm->realized with release semantics under vm->irq_lock so
	 * lockless vcpu readers (smp_load_acquire) and irqfd delivery observe
	 * fully initialized VM state in total order (P0-08).
	 */
	spin_lock_irqsave(&vm->irq_lock, flags);
	smp_store_release(&vm->realized, true);
	spin_unlock_irqrestore(&vm->irq_lock, flags);

	xk_info("vm %d: ready, entry %#llx, x0 %#llx\n", vm->xhee_id,
		v0->pc, v0->gpr[0]);
	mutex_unlock(&vm->lock);

	xk_irq_flush_pending(vm);
	return 0;

fail:
	WRITE_ONCE(vm->failed, true);
	xk_hyplog_tail("VM setup failure");
	xk_vm_unrealize(vm);
unlock:
	mutex_unlock(&vm->lock);
	return ret;
}
