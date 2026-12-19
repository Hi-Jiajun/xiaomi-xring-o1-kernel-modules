// SPDX-License-Identifier: GPL-2.0
/*
 * xhee2kvm (dijun minimal safe port): virtual CPUs.
 *
 * Cropped for minimal safe operation:
 *   - No host Perf / AMU / guest PMUv3 register switching
 *   - No host GICD active mending (passive read-only ICC_RPR_EL1 telemetry only)
 *   - Uses exported mutex_lock_interruptible() & smp_call_function_single_async()
 *   - Enforces max_vcpus cap (default 1) and xrun_page quarantine on P0-06
 *   - Restores VMM thread CPU affinity on release when modified
 */
#include <linux/anon_inodes.h>
#include <linux/file.h>
#include <linux/mm.h>
#include <linux/nospec.h>
#include <linux/interrupt.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <asm/cpufeature.h>
#include <asm/neon.h>
#include <asm/simd.h>
#include <asm/sysreg.h>

#include "xk.h"

#define XK_PSCI_VERSION		0x10001
#define XK_MPIDR(id)		(BIT_ULL(31) | (id))

#define XK_REG_CORE_OFF(id)	((u32)((id) & 0xffff))
#define XK_FP_FIRST		KVM_REG_ARM_CORE_REG(fp_regs.vregs[0])
#define XK_FP_FPSR		KVM_REG_ARM_CORE_REG(fp_regs.fpsr)
#define XK_FP_FPCR		KVM_REG_ARM_CORE_REG(fp_regs.fpcr)

#define XK_REG_MPIDR		ARM64_SYS_REG(3, 0, 0, 0, 5)

static const u64 xk_extra_regs[] = {
	XK_REG_MPIDR,
	KVM_REG_ARM_PSCI_VERSION,
};

/* ------------------------------------------------------------ registers */

static int xk_one_reg(struct xk_vcpu *vcpu, const struct kvm_one_reg *reg, bool set)
{
	void __user *uaddr = (void __user *)(unsigned long)reg->addr;
	u64 id = reg->id;
	u64 val = 0;
	u32 off;

	if ((id & KVM_REG_ARCH_MASK) != KVM_REG_ARM64)
		return -EINVAL;

	switch (id & KVM_REG_ARM_COPROC_MASK) {
	case KVM_REG_ARM_CORE:
		off = XK_REG_CORE_OFF(id);
		if (off >= XK_FP_FIRST) {
			u8 zero[16] = { };
			u32 size = KVM_REG_SIZE(id);

			if (off > XK_FP_FPCR || size > sizeof(zero))
				return -ENOENT;
			if (set)
				return 0;
			return copy_to_user(uaddr, zero, size) ? -EFAULT : 0;
		}
		if ((id & KVM_REG_SIZE_MASK) != KVM_REG_SIZE_U64 || (off & 1) ||
		    off / 2 >= XK_NR_CORE_REGS)
			return -ENOENT;
		off = array_index_nospec(off / 2, XK_NR_CORE_REGS);
		if (!set)
			return put_user(vcpu->core[off], (u64 __user *)uaddr);
		if (smp_load_acquire(&vcpu->vm->realized))
			return -EBUSY;
		if (get_user(val, (u64 __user *)uaddr))
			return -EFAULT;
		vcpu->core[off] = val;
		return 0;

	case KVM_REG_ARM64_SYSREG:
		if (id != XK_REG_MPIDR)
			return -ENOENT;
		if (set)
			return -EPERM;
		return put_user(XK_MPIDR(vcpu->id), (u64 __user *)uaddr);

	case KVM_REG_ARM_FW:
		if (id != KVM_REG_ARM_PSCI_VERSION)
			return -ENOENT;
		if (!set)
			return put_user((u64)XK_PSCI_VERSION, (u64 __user *)uaddr);
		if (get_user(val, (u64 __user *)uaddr))
			return -EFAULT;
		return val == XK_PSCI_VERSION ? 0 : -EINVAL;
	}
	return -ENOENT;
}

static int xk_get_reg_list(struct xk_vcpu *vcpu, struct kvm_reg_list __user *ulist)
{
	const u64 total = 34 + ARRAY_SIZE(xk_extra_regs);
	u64 __user *ureg = ulist->reg;
	unsigned int i;
	u64 n;

	if (get_user(n, &ulist->n))
		return -EFAULT;
	if (put_user(total, &ulist->n))
		return -EFAULT;
	if (n < total)
		return -E2BIG;

	for (i = 0; i < 34; i++)
		if (put_user((u64)(KVM_REG_ARM64 | KVM_REG_SIZE_U64 |
				   KVM_REG_ARM_CORE | (i * 2)), ureg++))
			return -EFAULT;
	for (i = 0; i < ARRAY_SIZE(xk_extra_regs); i++)
		if (put_user(xk_extra_regs[i], ureg++))
			return -EFAULT;
	return 0;
}

static int xk_vcpu_init(struct xk_vcpu *vcpu, const struct kvm_vcpu_init *init)
{
	/* PMUv3, SVE negotiation, AArch32 EL1, and nested EL2 are disabled. */
	const u32 known = BIT(KVM_ARM_VCPU_POWER_OFF) | BIT(KVM_ARM_VCPU_PSCI_0_2) |
			  BIT(KVM_ARM_VCPU_PTRAUTH_ADDRESS) |
			  BIT(KVM_ARM_VCPU_PTRAUTH_GENERIC);
	unsigned int i;

	if (init->target != KVM_ARM_TARGET_GENERIC_V8)
		return -EINVAL;
	if (init->features[0] & ~known)
		return -EINVAL;
	for (i = 1; i < ARRAY_SIZE(init->features); i++)
		if (init->features[i])
			return -EINVAL;
	if (smp_load_acquire(&vcpu->vm->realized))
		return -EBUSY;

	memset(vcpu->core, 0, sizeof(vcpu->core));
	vcpu->pstate = PSR_MODE_EL1h | PSR_D_BIT | PSR_A_BIT | PSR_I_BIT | PSR_F_BIT;
	vcpu->power_off = init->features[0] & BIT(KVM_ARM_VCPU_POWER_OFF);
	if (vcpu->id == 0 && vcpu->power_off)
		return -EINVAL;
	if (vcpu->id != 0 && !vcpu->power_off) {
		xk_warn("vCPU %d: only vCPU 0 can start powered on; treating as off\n",
			vcpu->id);
		vcpu->power_off = true;
	}
	vcpu->inited = true;
	return 0;
}

/* ------------------------------------------------------------------ run */

void xk_vcpu_kick(struct xk_vcpu *vcpu)
{
	int cpu = atomic_read(&vcpu->active_cpu);

	if (cpu >= 0)
		xk_kick_cpu_async(cpu);
}

void xk_vm_kick_all(struct xk_vm *vm)
{
	unsigned int i;

	for (i = 0; i < XK_MAX_VCPUS; i++) {
		struct xk_vcpu *v = READ_ONCE(vm->vcpus[i]);

		if (!v)
			continue;
		wake_up_interruptible(&v->wq);
		xk_vcpu_kick(v);
	}
}

static int xk_vcpu_park(struct xk_vcpu *vcpu)
{
	set_current_state(TASK_INTERRUPTIBLE);
	if (!signal_pending(current) && !xk_immediate_exit(vcpu->run))
		schedule();
	__set_current_state(TASK_RUNNING);
	return -EINTR;
}

static void xk_complete_mmio_read(struct xk_vcpu *vcpu)
{
	struct xhee_run *x = vcpu->xrun;
	u64 val = 0;

	memcpy(&val, vcpu->run->mmio.data, min_t(u32, vcpu->mmio_len, 8));
	if (x->mmio.reg >= 31)
		val = 0;
	x->mmio.data = val;
	x->mmio.len = 8;
	vcpu->mmio_read_pending = false;
}

static void xk_report_system_event(struct xk_vcpu *vcpu, u32 type)
{
	struct kvm_run *run = vcpu->run;

	run->exit_reason = KVM_EXIT_SYSTEM_EVENT;
	memset(&run->system_event, 0, sizeof(run->system_event));
	run->system_event.type = type;
	run->system_event.ndata = 1;
}

static void xk_guest_ended(struct xk_vcpu *vcpu, u32 type, const char *how)
{
	struct xk_vm *vm = vcpu->vm;

	xk_info("vm %d: guest asked for %s%s\n", vm->xhee_id,
		type == KVM_SYSTEM_EVENT_RESET ? "reset" : "power off", how);
	vm->dead_event = type;
	WRITE_ONCE(vm->dead, true);
	xk_vm_kick_all(vm);
	xk_report_system_event(vcpu, type);
}

static u32 xk_power_access(struct xk_vcpu *vcpu)
{
	struct xhee_run *x = vcpu->xrun;
	u64 reg = x->mmio.addr - vcpu->vm->power_ipa;
	u8 val = x->mmio.data;

	if (!x->mmio.is_write) {
		x->mmio.data = 0;
		x->mmio.len = 8;
		return 0;
	}
	if (reg == XK_POWER_OFF_REG && (val & XK_POWER_OFF_VALUE))
		return KVM_SYSTEM_EVENT_SHUTDOWN;
	if (reg == XK_POWER_RESET_REG && val == XK_POWER_RESET_VALUE)
		return KVM_SYSTEM_EVENT_RESET;
	return 0;
}

static int xk_fail_entry(struct xk_vcpu *vcpu, u64 code, const char *what)
{
	struct xk_vm *vm = vcpu->vm;
	struct kvm_run *run = vcpu->run;

	xk_err("vm %d vcpu %d: %s (%#llx); the VM is lost\n", vm->xhee_id,
	       vcpu->id, what, code);
	WRITE_ONCE(vm->failed, true);
	xk_vm_kick_all(vm);

	run->exit_reason = KVM_EXIT_FAIL_ENTRY;
	run->fail_entry.hardware_entry_failure_reason = code;
	run->fail_entry.cpu = raw_smp_processor_id();
	return 0;
}

static int xk_enter_guest(struct xk_vcpu *vcpu, u32 *reason, long *status)
{
	struct xk_vm *vm = vcpu->vm;
	struct xk_host_timer ht;
	unsigned long flags;
	u32 rpr;
	int ret;

	xk_fp_begin(&vcpu->kfp);
	local_irq_save(flags);

	ret = xk_timer_enter(vcpu, &ht);
	if (ret) {
		local_irq_restore(flags);
		xk_fp_end(&vcpu->kfp);
		return ret;
	}
	if (vcpu->sve_preds)
		xk_sve_load_preds(vcpu->sve_preds);

	vcpu->xrun->exit_reason = 0;
	*status = xk_hvc(XHEE_VCPU_RUN, vm->xhee_id, vcpu->id, 0, 0, NULL);

	if (vcpu->sve_preds)
		xk_sve_save_preds(vcpu->sve_preds);
	xk_timer_leave(vcpu, &ht);

	/*
	 * Passive read-only GIC running-priority check (minimal safe mode
	 * never writes host GICD/GICR/ICC active/priority registers).
	 */
	rpr = read_sysreg_s(SYS_ICC_RPR_EL1) & 0xff;
	if (unlikely(rpr != XK_GIC_IDLE_PRIORITY)) {
		vcpu->stat_rpr_anomalies++;
		pr_warn_ratelimited(XK_TAG "vm %d vcpu %d cpu %d: non-idle ICC_RPR_EL1=%#x after guest exit\n",
				    vm->xhee_id, vcpu->id, smp_processor_id(), rpr);
	}

	local_irq_restore(flags);
	vcpu->stat_runs++;
	xk_fp_end(&vcpu->kfp);

	*reason = vcpu->xrun->exit_reason;
	return 0;
}

static int xk_vcpu_run(struct xk_vcpu *vcpu)
{
	struct xk_vm *vm = vcpu->vm;
	struct kvm_run *run = vcpu->run;
	struct xhee_run *x = vcpu->xrun;
	unsigned int misplaced = 0;
	unsigned int again = 0;
	u64 waiting_since = 0;
	bool ticking = false;
	int ret;

	if (!vcpu->inited)
		return -ENOEXEC;
	if (xk_immediate_exit(run))
		goto interrupted;

	if (!smp_load_acquire(&vm->realized)) {
		ret = xk_vm_realize(vm);
		if (ret)
			return ret;
	}

	if (vcpu->power_off && !READ_ONCE(vcpu->psci_on)) {
		ret = wait_event_interruptible(vcpu->wq,
				READ_ONCE(vcpu->psci_on) || READ_ONCE(vm->dead) ||
				READ_ONCE(vm->failed) ||
				xk_immediate_exit(run));
		if (ret || xk_immediate_exit(run))
			goto interrupted;
	}

	if (vcpu->mmio_read_pending)
		xk_complete_mmio_read(vcpu);

	ret = xk_vcpu_place(vcpu, false);
	if (ret)
		return ret;
	ret = xk_tick_get();
	if (ret)
		return ret;
	ticking = true;

	for (;;) {
		long status = 0;
		u32 reason = 0;

		if (signal_pending(current) || xk_immediate_exit(run)) {
			run->exit_reason = KVM_EXIT_INTR;
			ret = -EINTR;
			break;
		}
		if (READ_ONCE(vm->failed)) {
			ret = -EIO;
			break;
		}
		if (READ_ONCE(vm->dead)) {
			xk_tick_put();
			ret = xk_vcpu_park(vcpu);
			run->exit_reason = KVM_EXIT_INTR;
			return ret;
		}
		cond_resched();

		xk_timer_check(vcpu);

		ret = xk_enter_guest(vcpu, &reason, &status);
		if (ret == -EAGAIN) {
			const u64 now = read_sysreg(cntvct_el0);

			if (!again++) {
				waiting_since = now;
			} else if (again > 200000 &&
				   now - waiting_since > xk_us_to_ticks(200000)) {
				xk_err("cpu %d pending host IRQ not drained for 200 ms; aborting run\n",
				       raw_smp_processor_id());
				ret = -EIO;
				break;
			}
			cpu_relax();
			continue;
		}
		again = 0;
		waiting_since = 0;
		if (ret == -EXDEV) {
			ret = xk_vcpu_place(vcpu, true);
			if (!ret && ++misplaced > 1000)
				ret = -EBUSY;
			if (ret) {
				xk_err("vCPU thread %d cannot stay on a guest CPU (%d)\n",
				       task_pid_nr(current), ret);
				break;
			}
			cond_resched();
			continue;
		}
		WRITE_ONCE(vcpu->started, true);

		switch (reason) {
		case XHEE_EXIT_INTR:
			vcpu->stat_intr++;
			continue;

		case XHEE_EXIT_MMIO: {
			u64 len = x->mmio.len;

			if (len != 1 && len != 2 && len != 4 && len != 8) {
				ret = xk_fail_entry(vcpu, len, "MMIO exit with bad length");
				goto out;
			}
			atomic64_inc(&vm->activity);
			vcpu->stat_mmio++;
			if (xk_sgic_access(vcpu))
				continue;
			if (vm->power_ipa &&
			    x->mmio.addr - vm->power_ipa < XK_POWER_SIZE) {
				u32 type = xk_power_access(vcpu);

				if (!type)
					continue;
				xk_guest_ended(vcpu, type, " through the power register");
				ret = 0;
				goto out;
			}
			if (x->mmio.is_write &&
			    xk_ioeventfd_signal(vm, x->mmio.addr, len, x->mmio.data)) {
				vcpu->stat_ioevent++;
				continue;
			}
			run->exit_reason = KVM_EXIT_MMIO;
			run->mmio.phys_addr = x->mmio.addr;
			run->mmio.len = len;
			run->mmio.is_write = !!x->mmio.is_write;
			memset(run->mmio.data, 0, sizeof(run->mmio.data));
			if (x->mmio.is_write) {
				memcpy(run->mmio.data, &x->mmio.data, len);
			} else {
				vcpu->mmio_read_pending = true;
				vcpu->mmio_len = len;
			}
			ret = 0;
			goto out;
		}

		case XHEE_EXIT_CPU_ON: {
			u64 target = x->hcall.args[1];

			if (target < XK_MAX_VCPUS && vm->vcpus[target]) {
				struct xk_vcpu *t = vm->vcpus[target];

				WRITE_ONCE(vm->ppi_unsettled_until, jiffies + 2 * HZ);
				WRITE_ONCE(t->psci_on, true);
				wake_up_interruptible(&t->wq);
			} else {
				xk_warn("vm %d: CPU_ON for non-existent vCPU %llu\n",
					vm->xhee_id, target);
			}
			continue;
		}

		case XHEE_EXIT_MEM_RELINQUISH:
			continue;

		case XHEE_EXIT_SYSTEM_EVENT: {
			u32 type = x->system.type == XHEE_SYSTEM_EVENT_RESET ?
				   KVM_SYSTEM_EVENT_RESET : KVM_SYSTEM_EVENT_SHUTDOWN;

			xk_guest_ended(vcpu, type, "");
			ret = 0;
			goto out;
		}

		case XHEE_EXIT_VM_STOPPED:
			WRITE_ONCE(vm->dead, true);
			continue;

		case 0:
			ret = xk_fail_entry(vcpu, (u64)status,
					    vcpu->stat_runs > 1 ?
					    "XHEE returned without an exit reason" :
					    "XHEE refused to start the vCPU");
			goto out;

		default:
			ret = xk_fail_entry(vcpu, reason, "unknown exit reason");
			goto out;
		}
	}
out:
	if (ticking)
		xk_tick_put();
	return ret;

interrupted:
	run->exit_reason = KVM_EXIT_INTR;
	return -EINTR;
}

/* ------------------------------------------------------------- file ops */

static long xk_vcpu_ioctl(struct file *file, unsigned int ioctl, unsigned long arg)
{
	struct xk_vcpu *vcpu = file->private_data;
	void __user *argp = (void __user *)arg;
	long ret;

	if (vcpu->vm->mm != current->mm)
		return -EIO;

	if (xk_mutex_lock_vcpu(&vcpu->mutex))
		return -EINTR;

	switch (ioctl) {
	case KVM_RUN:
		ret = arg ? -EINVAL : xk_vcpu_run(vcpu);
		break;

	case KVM_ARM_VCPU_INIT: {
		struct kvm_vcpu_init init;

		ret = -EFAULT;
		if (!copy_from_user(&init, argp, sizeof(init)))
			ret = xk_vcpu_init(vcpu, &init);
		break;
	}
	case KVM_GET_ONE_REG:
	case KVM_SET_ONE_REG: {
		struct kvm_one_reg reg;

		ret = -ENOEXEC;
		if (!vcpu->inited)
			break;
		ret = -EFAULT;
		if (!copy_from_user(&reg, argp, sizeof(reg)))
			ret = xk_one_reg(vcpu, &reg, ioctl == KVM_SET_ONE_REG);
		break;
	}
	case KVM_GET_REG_LIST:
		ret = vcpu->inited ? xk_get_reg_list(vcpu, argp) : -ENOEXEC;
		break;

	case KVM_GET_MP_STATE: {
		struct kvm_mp_state mp = {
			.mp_state = (vcpu->power_off && !READ_ONCE(vcpu->psci_on)) ||
				    READ_ONCE(vcpu->vm->dead) ?
				    KVM_MP_STATE_STOPPED : KVM_MP_STATE_RUNNABLE,
		};

		ret = copy_to_user(argp, &mp, sizeof(mp)) ? -EFAULT : 0;
		break;
	}
	case KVM_SET_MP_STATE: {
		struct kvm_mp_state mp;

		ret = -EFAULT;
		if (copy_from_user(&mp, argp, sizeof(mp)))
			break;
		ret = -EBUSY;
		if (smp_load_acquire(&vcpu->vm->realized))
			break;
		ret = 0;
		if (mp.mp_state == KVM_MP_STATE_STOPPED && vcpu->id != 0)
			vcpu->power_off = true;
		else if (mp.mp_state != KVM_MP_STATE_RUNNABLE || vcpu->id != 0)
			ret = -EINVAL;
		break;
	}
	case KVM_HAS_DEVICE_ATTR:
	case KVM_SET_DEVICE_ATTR:
	case KVM_GET_DEVICE_ATTR:
		ret = -ENXIO;
		break;
	case KVM_ARM_VCPU_FINALIZE:
	case KVM_SET_GUEST_DEBUG:
		ret = -EINVAL;
		break;
	default:
		ret = -ENOTTY;
	}

	mutex_unlock(&vcpu->mutex);
	return ret;
}

static int xk_vcpu_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct xk_vcpu *vcpu = file->private_data;

	if (vma->vm_pgoff || vma->vm_end - vma->vm_start != PAGE_SIZE)
		return -EINVAL;
	if (!(vma->vm_flags & VM_SHARED))
		return -EINVAL;
	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);
	return vm_insert_page(vma, vma->vm_start, vcpu->run_page);
}

static int xk_vcpu_release(struct inode *inode, struct file *file)
{
	struct xk_vcpu *vcpu = file->private_data;

	xk_vcpu_restore_affinity(vcpu);
	xk_vm_put(vcpu->vm);
	return 0;
}

static const struct file_operations xk_vcpu_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= xk_vcpu_ioctl,
	.compat_ioctl	= xk_vcpu_ioctl,
	.mmap		= xk_vcpu_mmap,
	.release	= xk_vcpu_release,
	.llseek		= noop_llseek,
};

void xk_vcpu_free(struct xk_vcpu *vcpu)
{
	if (!vcpu)
		return;
	xk_vcpu_unhome(vcpu);
	if (vcpu->run_page)
		__free_page(vcpu->run_page);
	if (vcpu->xrun_page && !vcpu->xrun_quarantined)
		__free_page(vcpu->xrun_page);
	kfree(vcpu->sve_preds);
	kfree(vcpu);
}

/* Caller holds vm->lock. */
int xk_create_vcpu(struct xk_vm *vm, unsigned long id)
{
	struct xk_vcpu *vcpu;
	int fd;

	if (id >= xk_max_vcpus || id >= XK_MAX_VCPUS) {
		pr_info_ratelimited(XK_TAG "vCPU %lu refused: max_vcpus=%u\n",
				    id, xk_max_vcpus);
		return -EINVAL;
	}
	if (smp_load_acquire(&vm->realized))
		return -EBUSY;
	if (vm->vcpus[id])
		return -EEXIST;

	vcpu = kzalloc(sizeof(*vcpu), GFP_KERNEL_ACCOUNT);
	if (!vcpu)
		return -ENOMEM;
	vcpu->vm = vm;
	vcpu->id = id;
	vcpu->home_cpu = -1;
	atomic_set(&vcpu->active_cpu, -1);
	mutex_init(&vcpu->mutex);
	init_waitqueue_head(&vcpu->wq);

	vcpu->run_page = alloc_page(GFP_KERNEL_ACCOUNT | __GFP_ZERO);
	vcpu->xrun_page = alloc_page(GFP_KERNEL | __GFP_ZERO);
	if (system_supports_sve())
		vcpu->sve_preds = kzalloc(XK_SVE_PREDS_BYTES, GFP_KERNEL_ACCOUNT);
	if (!vcpu->run_page || !vcpu->xrun_page ||
	    (system_supports_sve() && !vcpu->sve_preds)) {
		xk_vcpu_free(vcpu);
		return -ENOMEM;
	}
	vcpu->run = page_address(vcpu->run_page);
	vcpu->xrun = page_address(vcpu->xrun_page);

	xk_vm_get(vm);
	fd = anon_inode_getfd("xhee-kvm-vcpu", &xk_vcpu_fops, vcpu, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		xk_vm_put(vm);
		xk_vcpu_free(vcpu);
		return fd;
	}
	WRITE_ONCE(vm->vcpus[id], vcpu);
	if (id + 1 > vm->nr_vcpus)
		vm->nr_vcpus = id + 1;
	return fd;
}
