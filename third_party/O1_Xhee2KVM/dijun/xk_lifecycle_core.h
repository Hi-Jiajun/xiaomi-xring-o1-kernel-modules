/* SPDX-License-Identifier: GPL-2.0 */
/*
 * xhee2kvm (dijun minimal safe port): lifecycle, quarantine, irqfd ownership,
 * and capability truthfulness state-machine core.
 *
 * Pure C header shared verbatim between the kernel module and host-side
 * ASan/UBSan/TSan regression tests.
 */
#ifndef _XK_LIFECYCLE_CORE_H
#define _XK_LIFECYCLE_CORE_H

#ifdef __KERNEL__
#include <linux/kvm.h>
#include <linux/string.h>
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t u32;
typedef uint64_t u64;
#endif

/* P0-06: deterministic XHEE destroy & host page reclamation/quarantine actions. */
enum xk_destroy_action_bits {
	XK_ACT_UNPIN_CLEAN	= (1U << 0),
	XK_ACT_UNPIN_DIRTY	= (1U << 1),
	XK_ACT_QUARANTINE_MEM	= (1U << 2),
	XK_ACT_FREE_STUB	= (1U << 3),
	XK_ACT_QUARANTINE_STUB	= (1U << 4),
	XK_ACT_FREE_XRUN	= (1U << 5),
	XK_ACT_QUARANTINE_XRUN	= (1U << 6),
	XK_ACT_POISON_MODULE	= (1U << 7),
	XK_ACT_HOLD_MODULE_REF	= (1U << 8),
};

struct xk_destroy_input {
	bool xhee_created;
	long destroy_status;
	bool has_pinned_mem;
	bool mem_handed_to_xhee;
	bool has_stub;
	bool stub_handed_to_xhee;
	bool has_xrun;
	bool xrun_handed_to_xhee;
};

static inline u32 xk_decide_destroy_actions(const struct xk_destroy_input *in)
{
	u32 act = 0;
	bool uncertain_xhee_release = in->xhee_created && (in->destroy_status != 0);

	if (uncertain_xhee_release) {
		act |= XK_ACT_POISON_MODULE;
		if (in->has_pinned_mem) {
			if (in->mem_handed_to_xhee) {
				act |= XK_ACT_QUARANTINE_MEM | XK_ACT_HOLD_MODULE_REF;
			} else {
				/* RAM was never handed to XHEE; safe to unpin cleanly. */
				act |= XK_ACT_UNPIN_CLEAN;
			}
		}
		if (in->has_stub) {
			if (in->stub_handed_to_xhee)
				act |= XK_ACT_QUARANTINE_STUB | XK_ACT_HOLD_MODULE_REF;
			else
				act |= XK_ACT_FREE_STUB;
		}
		if (in->has_xrun) {
			if (in->xrun_handed_to_xhee)
				act |= XK_ACT_QUARANTINE_XRUN | XK_ACT_HOLD_MODULE_REF;
			else
				act |= XK_ACT_FREE_XRUN;
		}
		return act;
	}

	if (in->has_pinned_mem)
		act |= in->mem_handed_to_xhee ? XK_ACT_UNPIN_DIRTY : XK_ACT_UNPIN_CLEAN;
	if (in->has_stub)
		act |= XK_ACT_FREE_STUB;
	if (in->has_xrun)
		act |= XK_ACT_FREE_XRUN;
	return act;
}

/*
 * P0-08: irqfd single-owner lifecycle state machine.
 * All transitions MUST execute under vm->irq_lock.
 * At most one path (EPOLLHUP, deassign, or vm_close) can claim teardown
 * ownership from XK_IRQFD_ACTIVE.
 */
enum xk_irqfd_state {
	XK_IRQFD_INIT		= 0,
	XK_IRQFD_ACTIVE		= 1,
	XK_IRQFD_HUP_QUEUED	= 2,
	XK_IRQFD_DEASSIGNING	= 3,
	XK_IRQFD_VM_CLOSING	= 4,
	XK_IRQFD_FREED		= 5,
};

static inline bool xk_irqfd_can_fire(enum xk_irqfd_state st, bool vm_closing)
{
	return !vm_closing && st == XK_IRQFD_ACTIVE;
}

static inline bool xk_irqfd_claim_hup(enum xk_irqfd_state *st, bool vm_closing)
{
	if (vm_closing || *st != XK_IRQFD_ACTIVE)
		return false;
	*st = XK_IRQFD_HUP_QUEUED;
	return true;
}

static inline bool xk_irqfd_claim_deassign(enum xk_irqfd_state *st)
{
	if (*st != XK_IRQFD_ACTIVE)
		return false;
	*st = XK_IRQFD_DEASSIGNING;
	return true;
}

static inline bool xk_irqfd_claim_vm_close(enum xk_irqfd_state *st)
{
	if (*st != XK_IRQFD_ACTIVE)
		return false;
	*st = XK_IRQFD_VM_CLOSING;
	return true;
}

/* P0-10 & device name mutual exclusion policy. */
static inline unsigned int xk_clamp_max_vcpus(unsigned int requested, unsigned int hard_max)
{
	if (requested < 1U)
		return 1U;
	if (requested > hard_max)
		return hard_max;
	return requested;
}

static inline bool xk_devname_is_allowed(const char *name, bool allow_kvm_devname)
{
	size_t len, i;

	if (!name || !name[0])
		return false;
	len = strlen(name);
	if (len > 32)
		return false;
	for (i = 0; i < len; i++) {
		char c = name[i];
		bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			  (c >= '0' && c <= '9') || c == '_' || c == '-';
		if (!ok)
			return false;
	}
	if (!allow_kvm_devname && strcmp(name, "kvm") == 0)
		return false;
	return true;
}

#ifdef KVM_CAP_USER_MEMORY
#ifndef KVM_CAP_ARM_PROTECTED_VM
/* AOSP Android KVM UAPI constant (include/uapi/linux/kvm.h:979). */
#define KVM_CAP_ARM_PROTECTED_VM 0xffbadab1
#endif
static inline int xk_minimal_check_extension(unsigned long ext,
					     int recommended_vcpus,
					     unsigned int max_vcpus,
					     unsigned int ipa_bits,
					     unsigned int max_slots)
{
	switch (ext) {
	case KVM_CAP_USER_MEMORY:
	case KVM_CAP_DESTROY_MEMORY_REGION_WORKS:
	case KVM_CAP_JOIN_MEMORY_REGIONS_WORKS:
	case KVM_CAP_ONE_REG:
	case KVM_CAP_IRQFD:
	case KVM_CAP_IRQFD_RESAMPLE:
	case KVM_CAP_IOEVENTFD:
	case KVM_CAP_IOEVENTFD_NO_LENGTH:
	case KVM_CAP_IMMEDIATE_EXIT:
	case KVM_CAP_DEVICE_CTRL:
	case KVM_CAP_CHECK_EXTENSION_VM:
	case KVM_CAP_MP_STATE:
	case KVM_CAP_ARM_PSCI:
	case KVM_CAP_ARM_PSCI_0_2:
	case KVM_CAP_ARM_USER_IRQ:
		return 1;
	case KVM_CAP_SYNC_MMU:
	case KVM_CAP_ARM_PROTECTED_VM:
	case KVM_CAP_ARM_PMU_V3:
	case KVM_CAP_ENABLE_CAP_VM:
		/*
		 * Truthful P0-10 boundary:
		 *  - XHEE pins RAM once at realize (no mmu_notifier SYNC_MMU);
		 *  - guest memory remains host-readable (no PROTECTED_VM);
		 *  - guest PMUv3 is compiled out in minimal-safe mode.
		 */
		return 0;
	case KVM_CAP_ARM_VM_IPA_SIZE:
		return (int)ipa_bits;
	case KVM_CAP_NR_VCPUS:
		if (recommended_vcpus < 1)
			return 1;
		return (unsigned int)recommended_vcpus < max_vcpus ?
		       recommended_vcpus : (int)max_vcpus;
	case KVM_CAP_MAX_VCPUS:
	case KVM_CAP_MAX_VCPU_ID:
		return (int)max_vcpus;
	case KVM_CAP_NR_MEMSLOTS:
		return (int)max_slots;
	default:
		return 0;
	}
}
#endif /* KVM_CAP_USER_MEMORY */

#endif /* _XK_LIFECYCLE_CORE_H */
