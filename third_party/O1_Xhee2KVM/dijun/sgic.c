// SPDX-License-Identifier: GPL-2.0
/*
 * xhee2kvm (dijun minimal safe port): pure-software guest shadow GICv3
 * register emulation (zero host GIC hardware access).
 */
#include <linux/bitops.h>
#include <linux/mm.h>
#include <linux/moduleparam.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>
#include <linux/slab.h>

#include "xk.h"

#define XK_SGIC_SEED_ALL	0x1fU

static int xk_gic_shadow = -1;
module_param_named(gic_shadow, xk_gic_shadow, int, 0444);
MODULE_PARM_DESC(gic_shadow, "Software guest vGIC register shadow mode (-1 auto, 0 off, 1 dist+rdist, 2 dist only, 3 firmware-1vcpu)");

#define XK_SGIC_PRIO		0xc0U
#define XK_SGIC_IDS		1024
#define XK_SGIC_WORDS		(XK_SGIC_IDS / 32)
#define XK_SGIC_TYPER		0x0048001eU
#define XK_SGIC_IIDR		0x0000043bU
#define XK_SGIC_CTLR_ARE	BIT(4)
#define XK_SGIC_CTLR_DS		BIT(6)
#define XK_SGIC_WAKER_ASLEEP	(BIT(1) | BIT(2))

struct xk_sgic {
	bool dist_only;
	u64 gicd, gicr;
	u32 ctlr;
	u32 enabled[XK_SGIC_WORDS];
	u32 pending[XK_SGIC_WORDS];
	u32 group[XK_SGIC_WORDS];
	u32 cfg[2 * XK_SGIC_WORDS];
	u8 prio[XK_SGIC_IDS];
	u64 router[XK_SGIC_IDS];
	u32 waker;
	u64 stat_reads, stat_writes, stat_narrow, stat_held, stat_handed;
};

static const u32 xk_sgic_id[12] = {
	0x44, 0, 0, 0,
	0x92, 0xb4, 0x3b, 0,
	0x0d, 0xf0, 0x05, 0xb1,
};

static bool xk_sgic_on(const struct xk_sgic *s, u32 intid)
{
	return (s->ctlr & 3) && (s->enabled[intid >> 5] & BIT(intid & 31));
}

static bool xk_sgic_level(const struct xk_vm *vm, u32 intid)
{
	return intid >= 32 && intid - 32 < XK_MAX_GSI && test_bit(intid - 32, vm->line_level);
}

/* Called with vm->irq_lock held. */
static u32 xk_sgic_hand_on(struct xk_vm *vm, u32 word, u32 bits)
{
	struct xk_sgic *s = vm->sgic;
	u32 to = 0;

	if (!word || !(s->ctlr & 3))
		return 0;
	bits &= s->enabled[word];
	while (bits) {
		const u32 bit = __ffs(bits), intid = word * 32 + bit;
		int t;

		bits &= bits - 1;
		if (!(s->pending[word] & BIT(bit)) && !xk_sgic_level(vm, intid))
			continue;
		s->pending[word] &= ~BIT(bit);
		if (intid - 32 >= XK_MAX_GSI)
			continue;
		t = xk_irq_target(vm);
		xk_hvc(XHEE_VCPU_INJECT_IRQ, vm->xhee_id, t, intid - 32, 0, NULL);
		s->stat_handed++;
		to |= BIT(t);
	}
	return to;
}

static u32 xk_sgic_word(u32 off)
{
	return (off & 0x7c) >> 2;
}

static u32 xk_sgic_state_read(const struct xk_sgic *s, u32 off, bool dist)
{
	const u32 w = xk_sgic_word(off);

	if (dist ? !w : w != 0)
		if (off < 0x400)
			return 0;
	switch (off) {
	case 0x0080 ... 0x00fc:
		return s->group[w];
	case 0x0100 ... 0x01fc:
		return s->enabled[w];
	case 0x0200 ... 0x02fc:
		return s->pending[w];
	case 0x0400 ... 0x07fc:
		if (dist ? off < 0x420 : off >= 0x420)
			return 0;
		return get_unaligned_le32(&s->prio[off - 0x400]);
	case 0x0c00 ... 0x0cfc: {
		const u32 c = (off - 0xc00) >> 2;

		if (dist ? c < 2 : c >= 2)
			return 0;
		return c ? s->cfg[c] : 0xaaaaaaaaU;
	}
	}
	return 0;
}

static u32 xk_sgic_state_write(struct xk_vm *vm, u32 off, u32 val, u32 mask, bool dist)
{
	struct xk_sgic *s = vm->sgic;
	const u32 w = xk_sgic_word(off);
	unsigned int b;

	val &= mask;
	if (off < 0x400 && (dist ? !w : w != 0))
		return 0;
	switch (off) {
	case 0x0080 ... 0x00fc:
		s->group[w] = (s->group[w] & ~mask) | val;
		break;
	case 0x0100 ... 0x017c: {
		const u32 fresh = val & ~s->enabled[w];

		s->enabled[w] |= val;
		return xk_sgic_hand_on(vm, w, fresh);
	}
	case 0x0180 ... 0x01fc:
		s->enabled[w] &= ~(w ? val : val & ~0xffffU);
		break;
	case 0x0200 ... 0x027c:
		s->pending[w] |= val;
		return xk_sgic_hand_on(vm, w, val);
	case 0x0280 ... 0x02fc:
		s->pending[w] &= ~val;
		break;
	case 0x0400 ... 0x07fc:
		if (dist ? off < 0x420 : off >= 0x420)
			break;
		for (b = 0; b < 4; b++)
			if (mask & (0xffU << (8 * b)))
				s->prio[off - 0x400 + b] = val >> (8 * b);
		break;
	case 0x0c00 ... 0x0cfc: {
		const u32 c = (off - 0xc00) >> 2;

		if (c && (dist ? c >= 2 : c < 2))
			s->cfg[c] = (s->cfg[c] & ~mask) | val;
		break;
	}
	}
	return 0;
}

static u32 xk_sgic_dist_read(const struct xk_sgic *s, u32 off)
{
	switch (off) {
	case 0x0000:
		return (s->ctlr & 3) | XK_SGIC_CTLR_ARE | XK_SGIC_CTLR_DS;
	case 0x0004:
		return XK_SGIC_TYPER;
	case 0x0008:
		return XK_SGIC_IIDR;
	case 0x0080 ... 0x07fc:
	case 0x0c00 ... 0x0cfc:
		return xk_sgic_state_read(s, off, true);
	case 0x6100 ... 0x7fdc: {
		const u64 r = s->router[(off - 0x6000) >> 3];

		return off & 4 ? upper_32_bits(r) : lower_32_bits(r);
	}
	case 0xffd0 ... 0xfffc:
		return xk_sgic_id[(off - 0xffd0) >> 2];
	}
	return 0;
}

static u32 xk_sgic_dist_write(struct xk_vm *vm, u32 off, u32 val, u32 mask)
{
	struct xk_sgic *s = vm->sgic;

	switch (off) {
	case 0x0000: {
		const u32 was = s->ctlr;
		u32 any = 0;
		u32 w;

		s->ctlr = ((s->ctlr & ~mask) | (val & mask)) & 3;
		if (!was && s->ctlr)
			for (w = 1; w < XK_SGIC_WORDS; w++)
				any |= xk_sgic_hand_on(vm, w, U32_MAX);
		return any;
	}
	case 0x0080 ... 0x07fc:
	case 0x0c00 ... 0x0cfc:
		return xk_sgic_state_write(vm, off, val, mask, true);
	case 0x6100 ... 0x7fdc: {
		u64 *r = &s->router[(off - 0x6000) >> 3];
		const u64 m = off & 4 ? (u64)mask << 32 : mask;
		const u64 v = off & 4 ? (u64)(val & mask) << 32 : val & mask;

		*r = (*r & ~m) | v;
		break;
	}
	}
	return 0;
}

static u32 xk_sgic_redist_read(const struct xk_sgic *s, u32 off)
{
	if (off >= SZ_64K)
		return xk_sgic_state_read(s, off - SZ_64K, false);
	switch (off) {
	case 0x0004:
		return XK_SGIC_IIDR;
	case 0x0008:
		return BIT(4);
	case 0x0014:
		return s->waker;
	case 0xffd0 ... 0xfffc:
		return xk_sgic_id[(off - 0xffd0) >> 2];
	}
	return 0;
}

static u32 xk_sgic_redist_write(struct xk_vm *vm, u32 off, u32 val, u32 mask)
{
	struct xk_sgic *s = vm->sgic;

	if (off >= SZ_64K)
		return xk_sgic_state_write(vm, off - SZ_64K, val, mask, false);
	if (off == 0x0014 && (mask & BIT(1)))
		s->waker = (val & BIT(1)) ? XK_SGIC_WAKER_ASLEEP : 0;
	return 0;
}

bool xk_sgic_access(struct xk_vcpu *vcpu)
{
	struct xk_vm *vm = vcpu->vm;
	struct xk_sgic *s = vm->sgic;
	struct xhee_run *x = vcpu->xrun;
	const u64 addr = x->mmio.addr, data = x->mmio.data;
	const u32 len = x->mmio.len;
	const bool write = x->mmio.is_write;
	unsigned long flags;
	u32 off, done, part, handed = 0;
	u64 out = 0;
	bool dist;

	if (!s)
		return false;
	if (addr - s->gicd < XHEE_GICD_SIZE) {
		dist = true;
		off = addr - s->gicd;
	} else if (!s->dist_only && addr - s->gicr < XHEE_GICR_FRAME_SIZE) {
		dist = false;
		off = addr - s->gicr;
	} else {
		return false;
	}

	spin_lock_irqsave(&vm->irq_lock, flags);
	for (done = 0; done < len; done += part) {
		const u32 at = off + done, reg = at & ~3U, shift = (at & 3) * 8;
		u32 mask;

		part = min(len - done, 4 - (at & 3));
		mask = (part == 4 ? U32_MAX : BIT(8 * part) - 1) << shift;
		if (write) {
			const u32 v = (u32)(data >> (8 * done)) << shift;

			handed |= dist ? xk_sgic_dist_write(vm, reg, v, mask) :
					 xk_sgic_redist_write(vm, reg, v, mask);
		} else {
			const u32 v = dist ? xk_sgic_dist_read(s, reg) :
					     xk_sgic_redist_read(s, reg);

			out |= (u64)((v & mask) >> shift) << (8 * done);
		}
	}
	if (write)
		s->stat_writes++;
	else
		s->stat_reads++;
	if (len < 4)
		s->stat_narrow++;
	spin_unlock_irqrestore(&vm->irq_lock, flags);

	if (!write) {
		x->mmio.data = x->mmio.reg >= 31 ? 0 : out;
		x->mmio.len = 8;
	}
	while (handed) {
		struct xk_vcpu *to = READ_ONCE(vm->vcpus[__ffs(handed)]);

		handed &= handed - 1;
		if (!to)
			continue;
		xk_vcpu_irq_queued(to);
		if (to != vcpu) {
			wake_up_interruptible(&to->wq);
			xk_vcpu_kick(to);
		}
	}
	return true;
}

bool xk_sgic_hold(struct xk_vm *vm, u32 gsi)
{
	struct xk_sgic *s = vm->sgic;
	const u32 intid = gsi + 32;

	if (!s)
		return false;
	if (intid >= XK_SGIC_IDS)
		return true;
	if (xk_sgic_on(s, intid))
		return false;
	s->pending[intid >> 5] |= BIT(intid & 31);
	s->stat_held++;
	return true;
}

void xk_sgic_lowered(struct xk_vm *vm, u32 gsi)
{
	struct xk_sgic *s = vm->sgic;
	const u32 intid = gsi + 32;
	unsigned long flags;

	if (!s || intid >= XK_SGIC_IDS)
		return;
	spin_lock_irqsave(&vm->irq_lock, flags);
	s->pending[intid >> 5] &= ~BIT(intid & 31);
	spin_unlock_irqrestore(&vm->irq_lock, flags);
}

bool xk_sgic_ppi_off(const struct xk_vcpu *vcpu, u32 intid)
{
	const struct xk_sgic *s = vcpu->vm->sgic;

	return s && !s->dist_only && intid < 32 && !(READ_ONCE(s->enabled[0]) & BIT(intid));
}

bool xk_sgic_dist_only(const struct xk_vm *vm)
{
	return vm->sgic && vm->sgic->dist_only;
}

void xk_sgic_setup(struct xk_vm *vm, bool firmware)
{
	const int asked = READ_ONCE(xk_gic_shadow);
	const int mode = asked >= 0 ? asked : xk_xhee_refuses_zero() ? 1 : 3;
	const u64 span = XHEE_GICR_FRAME_SIZE + XHEE_GICD_SIZE;
	const bool dist_only = mode == 2 || (mode != 3 && vm->nr_vcpus != 1);
	struct xk_sgic *s;
	unsigned int try;
	u64 at;

	if (mode <= 0 || mode > 3 || !vm->stub || !xk_group1)
		return;
	if (mode == 3 && (!firmware || vm->nr_vcpus != 1))
		return;
	for (try = 0, at = vm->stub_ipa - SZ_256K; try < 16; try++, at -= SZ_256K) {
		if (at > vm->stub_ipa || !IS_ALIGNED(at, SZ_64K))
			break;
		if (xk_gpa_in_ram(vm, at, span))
			continue;
		if (at < vm->gicd_base + XHEE_GICD_SIZE && at + span > vm->gicr_base)
			continue;
		if (vm->power_ipa && at < vm->power_ipa + PAGE_SIZE && at + span > vm->power_ipa)
			continue;
		if (dist_only && vm->gicr_base + (u64)vm->nr_vcpus * XHEE_GICR_FRAME_SIZE >
				 at + XHEE_GICR_FRAME_SIZE)
			break;
		goto found;
	}
	xk_warn("vm %d: no room for shadow GIC; using XHEE controller directly\n", vm->xhee_id);
	return;
found:
	s = kvzalloc(sizeof(*s), GFP_KERNEL_ACCOUNT);
	if (!s)
		return;
	s->dist_only = dist_only;
	s->gicd = vm->gicd_base;
	s->gicr = vm->gicr_base;
	s->waker = XK_SGIC_WAKER_ASLEEP;
	s->enabled[0] = 0xffff;
	vm->xgicr_base = dist_only ? vm->gicr_base : at;
	vm->xgicd_base = at + XHEE_GICR_FRAME_SIZE;
	vm->sgic = s;
}

u64 xk_sgic_seed(const struct xk_vm *vm, u64 *own)
{
	u32 steps = XK_SGIC_SEED_ALL;

	if (!vm->sgic)
		return 0;
	if (vm->sgic->dist_only) {
		steps &= ~5U;
		*own = 0;
	} else {
		*own = 0xffff | BIT(XK_VTIMER_INTID) | BIT(XK_PTIMER_INTID);
	}
	return steps | (XK_SGIC_PRIO << 8) | BIT(16);
}

void xk_sgic_free(struct xk_vm *vm)
{
	kvfree(vm->sgic);
	vm->sgic = NULL;
}

void xk_sgic_show(struct seq_file *m, const struct xk_vm *vm)
{
	const struct xk_sgic *s = vm->sgic;

	if (!s)
		return;
	seq_printf(m, "  sgic (%s): xgicd=%#llx xgicr=%#llx reads=%llu writes=%llu narrow=%llu held=%llu handed=%llu dist=%s\n",
		   s->dist_only ? "dist-only" : "dist+rdist",
		   vm->xgicd_base, vm->xgicr_base,
		   s->stat_reads, s->stat_writes, s->stat_narrow,
		   s->stat_held, s->stat_handed, (s->ctlr & 3) ? "on" : "off");
}
