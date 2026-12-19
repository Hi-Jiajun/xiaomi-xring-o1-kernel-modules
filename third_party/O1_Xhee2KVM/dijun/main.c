// SPDX-License-Identifier: GPL-2.0
/*
 * xhee2kvm (dijun minimal safe port): KVM user ABI on top of XRING XHEE.
 *
 * Derived from O1_Xhee2KVM v0.16 (c3e68fb, author ennea, GPL-2.0).
 * Compile-time minimal safe configuration:
 *   - Default device node /dev/xhee_kvm (never competes with built-in /dev/kvm)
 *   - Default max_vcpus=1 (opt-in up to 10 via module parameter)
 *   - No SoC dw_timer0..3 probing/takeover (hwtick compiled out)
 *   - No host GICD mapping or active SPI mending (gic compiled out)
 *   - No DFX reserved memory MEMREMAP_WB hyplog mapping (hyplog compiled out)
 *   - No global udmabuf list_limit mutation (udmabuf compiled out)
 *   - No VMA THP/mlock or mm->locked_vm mutation (thp/mlock compiled out)
 *   - No host Perf counters, AMU reads (ERRATUM_3821522), or guest PMUv3
 */
#include <linux/anon_inodes.h>
#include <linux/arm-smccc.h>
#include <linux/cpumask.h>
#include <linux/file.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/proc_fs.h>
#include <linux/sched/mm.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <asm/cputype.h>
#include <asm/sysreg.h>

#include "xk.h"

int xk_debug;
module_param_named(debug, xk_debug, int, 0644);
MODULE_PARM_DESC(debug, "Log verbosity (0-2)");

unsigned int xk_tick_us = 500;
module_param_named(tick_us, xk_tick_us, uint, 0444);
MODULE_PARM_DESC(tick_us, "Longest uninterrupted guest run, in microseconds");

unsigned int xk_max_vcpus = 1;
module_param_named(max_vcpus, xk_max_vcpus, uint, 0444);
MODULE_PARM_DESC(max_vcpus, "Maximum vCPUs allowed per VM in minimal safe mode (default 1, max 10)");

bool xk_guard = true;
module_param_named(guard, xk_guard, bool, 0644);
MODULE_PARM_DESC(guard, "Register the guest's device MMIO from a boot stub");

bool xk_group1 = true;
module_param_named(group1, xk_group1, bool, 0644);
MODULE_PARM_DESC(group1, "Have the boot stub put the guest's interrupts into Group 1");

unsigned long long xk_stub_ipa = 0x7fff0000ULL;
module_param_named(stub_ipa, xk_stub_ipa, ullong, 0644);
MODULE_PARM_DESC(stub_ipa, "Guest physical address of the boot stub (four free pages)");

unsigned int xk_guard_max_pages = 16384;
module_param_named(guard_max_pages, xk_guard_max_pages, uint, 0644);
MODULE_PARM_DESC(guard_max_pages, "Most MMIO pages the boot stub registers");

unsigned int xk_max_extents = 65536;
module_param_named(max_extents, xk_max_extents, uint, 0644);
MODULE_PARM_DESC(max_extents, "Most physical extents of guest memory handed to XHEE");

bool xk_psci_smc = true;
module_param_named(psci_smc, xk_psci_smc, bool, 0644);
MODULE_PARM_DESC(psci_smc, "Point the guest's device tree at SMC for PSCI");

bool xk_dma_pool;
module_param_named(dma_pool, xk_dma_pool, bool, 0644);
MODULE_PARM_DESC(dma_pool, "Leave a restricted DMA pool described in the guest device tree");

bool xk_pci_carve = true;
module_param_named(pci_carve, xk_pci_carve, bool, 0644);
MODULE_PARM_DESC(pci_carve, "Carve root device registers out of the PCI bridge memory window");

bool xk_wdt_off = true;
module_param_named(wdt_off, xk_wdt_off, bool, 0644);
MODULE_PARM_DESC(wdt_off, "Disable crosvm vmwdt node with out-of-range PPI");

int xk_irq_vcpu;
module_param_named(irq_vcpu, xk_irq_vcpu, int, 0644);
MODULE_PARM_DESC(irq_vcpu, "Target vCPU for guest SPI delivery (default 0)");

int xk_psci01 = 1;
module_param_named(psci01, xk_psci01, int, 0644);
MODULE_PARM_DESC(psci01, "Describe PSCI to a guest by the 0.1 binding (0 never, 1 when safe, 2 always)");

unsigned long long xk_power_ipa = 0x5000;
module_param_named(power_ipa, xk_power_ipa, ullong, 0644);
MODULE_PARM_DESC(power_ipa, "Guest physical address of the power register (0 for none)");

static char *xk_devname = "xhee_kvm";
module_param_named(devname, xk_devname, charp, 0444);
MODULE_PARM_DESC(devname, "Name of the device node under /dev (default: xhee_kvm)");

static bool xk_allow_kvm_devname;
module_param_named(allow_kvm_devname, xk_allow_kvm_devname, bool, 0444);
MODULE_PARM_DESC(allow_kvm_devname, "Explicitly permit devname=kvm when no built-in KVM owns /dev/kvm (default: 0)");

bool xk_poisoned;

static DEFINE_MUTEX(xk_vm_list_lock);
static LIST_HEAD(xk_vm_list);
static struct proc_dir_entry *xk_proc;

/* P0-06 quarantine diagnostics and fail-closed module retention. */
static atomic_t xk_quarantined_vms = ATOMIC_INIT(0);
static atomic64_t xk_quarantined_pages = ATOMIC64_INIT(0);
static atomic_t xk_quarantine_mod_pinned = ATOMIC_INIT(0);
static atomic_t xk_last_quarantine_vm = ATOMIC_INIT(-1);
static atomic64_t xk_last_quarantine_err = ATOMIC64_INIT(0);

/* ------------------------------------------------------------- XHEE call */

long xk_hvc(unsigned long fid, unsigned long a1, unsigned long a2,
	    unsigned long a3, unsigned long a4, unsigned long *ret1)
{
	struct arm_smccc_res res;

	arm_smccc_hvc(fid, a1, a2, a3, a4, 0, 0, 0, &res);
	if (ret1)
		*ret1 = res.a1;
	return (long)(s32)res.a0;
}

void xk_poison(const char *why)
{
	if (!READ_ONCE(xk_poisoned))
		xk_err("%s: no further VMs until the device is restarted\n", why);
	WRITE_ONCE(xk_poisoned, true);
}

void xk_record_quarantine(int xhee_id, long err, u64 pages, bool pin_module)
{
	atomic_inc(&xk_quarantined_vms);
	atomic64_add((s64)pages, &xk_quarantined_pages);
	atomic_set(&xk_last_quarantine_vm, xhee_id);
	atomic64_set(&xk_last_quarantine_err, err);
	if (pin_module && atomic_cmpxchg(&xk_quarantine_mod_pinned, 0, 1) == 0) {
		if (!try_module_get(THIS_MODULE))
			xk_err("quarantine active but failed to pin module reference\n");
	}
	xk_err("vm %d: quarantined %llu page(s) after XHEE destroy error %ld; reboot required before unloading\n",
	       xhee_id, pages, err);
}

/* --------------------------------------------------------------- VM life */

void xk_vm_get(struct xk_vm *vm)
{
	kref_get(&vm->kref);
}

static void xk_vm_destroy(struct kref *kref)
{
	struct xk_vm *vm = container_of(kref, struct xk_vm, kref);
	unsigned int i;

	mutex_lock(&xk_vm_list_lock);
	list_del(&vm->node);
	mutex_unlock(&xk_vm_list_lock);

	/*
	 * Stop all irqfd callbacks and flush dedicated xk_irqfd_wq BEFORE
	 * unrealizing or freeing VM state (P0-08).
	 */
	xk_irq_release(vm);

	mutex_lock(&vm->lock);
	if (vm->xhee_id > 0) {
		xk_info("vm %d: closing\n", vm->xhee_id);
		for (i = 0; i < XK_MAX_VCPUS && xk_debug; i++) {
			const struct xk_vcpu *c = vm->vcpus[i];

			if (c)
				xk_info("vm %d vcpu %d: runs %llu intr %llu mmio %llu ioeventfd %llu vtimer %llu ptimer %llu timer-retry %llu\n",
					vm->xhee_id, c->id, c->stat_runs, c->stat_intr,
					c->stat_mmio, c->stat_ioevent,
					c->stat_vtimer, c->stat_ptimer, c->stat_timer_retry);
		}
	}
	xk_vm_unrealize(vm);
	mutex_unlock(&vm->lock);

	for (i = 0; i < XK_MAX_VCPUS; i++)
		xk_vcpu_free(vm->vcpus[i]);
	mmdrop(vm->mm);
	kfree(vm);
}

void xk_vm_put(struct xk_vm *vm)
{
	kref_put(&vm->kref, xk_vm_destroy);
}

static int xk_check_extension(unsigned long ext)
{
	return xk_minimal_check_extension(ext, xk_cpu_recommended(),
					  xk_max_vcpus, XHEE_IPA_BITS,
					  XK_MAX_SLOTS);
}

static long xk_vm_enable_cap(struct xk_vm *vm, const struct kvm_enable_cap *cap)
{
	(void)vm;
	pr_info_ratelimited(XK_TAG "KVM_ENABLE_CAP(%u, flags %#x) rejected in minimal safe mode\n",
			    cap->cap, cap->flags);
	return -EINVAL;
}

static long xk_vm_ioctl(struct file *file, unsigned int ioctl, unsigned long arg)
{
	struct xk_vm *vm = file->private_data;
	void __user *argp = (void __user *)arg;
	long ret;

	if (vm->mm != current->mm)
		return -EIO;

	switch (ioctl) {
	case KVM_CHECK_EXTENSION:
		return xk_check_extension(arg);

	case KVM_CREATE_VCPU:
		mutex_lock(&vm->lock);
		ret = xk_create_vcpu(vm, arg);
		mutex_unlock(&vm->lock);
		return ret;

	case KVM_SET_USER_MEMORY_REGION: {
		struct kvm_userspace_memory_region mr;

		if (copy_from_user(&mr, argp, sizeof(mr)))
			return -EFAULT;
		mutex_lock(&vm->lock);
		ret = xk_set_memory_region(vm, &mr);
		mutex_unlock(&vm->lock);
		if (ret == -EBUSY)
			xk_dbg(1, "vm %d: memory slot %u at %#llx refused: the VM has started\n",
			       vm->xhee_id, mr.slot, (u64)mr.guest_phys_addr);
		return ret;
	}
	case KVM_CREATE_DEVICE: {
		struct kvm_create_device cd;

		if (copy_from_user(&cd, argp, sizeof(cd)))
			return -EFAULT;
		ret = xk_create_device(vm, &cd);
		if (!ret && copy_to_user(argp, &cd, sizeof(cd)))
			ret = -EFAULT;
		return ret;
	}
	case KVM_IRQ_LINE: {
		struct kvm_irq_level lvl;

		if (copy_from_user(&lvl, argp, sizeof(lvl)))
			return -EFAULT;
		return xk_irq_line(vm, &lvl);
	}
	case KVM_IRQFD: {
		struct kvm_irqfd data;

		if (copy_from_user(&data, argp, sizeof(data)))
			return -EFAULT;
		return xk_irqfd(vm, &data);
	}
	case KVM_IOEVENTFD: {
		struct kvm_ioeventfd data;

		if (copy_from_user(&data, argp, sizeof(data)))
			return -EFAULT;
		return xk_ioeventfd(vm, &data);
	}
	case KVM_SET_GSI_ROUTING:
		return 0;

	case KVM_ARM_PREFERRED_TARGET: {
		struct kvm_vcpu_init init = { .target = KVM_ARM_TARGET_GENERIC_V8 };

		return copy_to_user(argp, &init, sizeof(init)) ? -EFAULT : 0;
	}
	case KVM_ENABLE_CAP: {
		struct kvm_enable_cap cap;

		if (copy_from_user(&cap, argp, sizeof(cap)))
			return -EFAULT;
		return xk_vm_enable_cap(vm, &cap);
	}
	case KVM_GET_DIRTY_LOG:
		return -ENOENT;
	case KVM_HAS_DEVICE_ATTR:
	case KVM_SET_DEVICE_ATTR:
	case KVM_GET_DEVICE_ATTR:
		return -ENXIO;
	}
	return -ENOTTY;
}

static int xk_vm_release(struct inode *inode, struct file *file)
{
	xk_vm_put(file->private_data);
	return 0;
}

static const struct file_operations xk_vm_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= xk_vm_ioctl,
	.compat_ioctl	= xk_vm_ioctl,
	.release	= xk_vm_release,
	.llseek		= noop_llseek,
};

static long xk_create_vm(unsigned long type)
{
	struct xk_vm *vm;
	int fd;

	if (type & ~0xffUL)
		return -EINVAL;
	if ((type & 0xff) > XHEE_IPA_BITS)
		return -EINVAL;
	if (READ_ONCE(xk_poisoned))
		return -ENODEV;

	vm = kzalloc(sizeof(*vm), GFP_KERNEL_ACCOUNT);
	if (!vm)
		return -ENOMEM;
	kref_init(&vm->kref);
	mutex_init(&vm->lock);
	mutex_init(&vm->irqfd_lock);
	spin_lock_init(&vm->irq_lock);
	spin_lock_init(&vm->ioevent_lock);
	INIT_LIST_HEAD(&vm->irqfds);
	INIT_LIST_HEAD(&vm->ioeventfds);
	vm->xhee_id = -1;
	vm->quarantined_xhee_id = -1;
	vm->ppi_unsettled_until = jiffies;
	vm->owner = task_tgid_nr(current);
	vm->mm = current->mm;
	mmgrab(vm->mm);

	mutex_lock(&xk_vm_list_lock);
	list_add_tail(&vm->node, &xk_vm_list);
	mutex_unlock(&xk_vm_list_lock);

	fd = anon_inode_getfd("xhee-kvm-vm", &xk_vm_fops, vm, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		xk_vm_put(vm);
	return fd;
}

/* ------------------------------------------------------------ /dev node */

static long xk_dev_ioctl(struct file *file, unsigned int ioctl, unsigned long arg)
{
	switch (ioctl) {
	case KVM_GET_API_VERSION:
		return arg ? -EINVAL : KVM_API_VERSION;
	case KVM_CREATE_VM:
		return xk_create_vm(arg);
	case KVM_CHECK_EXTENSION:
		return xk_check_extension(arg);
	case KVM_GET_VCPU_MMAP_SIZE:
		return arg ? -EINVAL : PAGE_SIZE;
	}
	return -ENOTTY;
}

static const struct file_operations xk_dev_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= xk_dev_ioctl,
	.compat_ioctl	= xk_dev_ioctl,
	.llseek		= noop_llseek,
};

static struct miscdevice xk_miscdev = {
	.minor	= MISC_DYNAMIC_MINOR,
	.fops	= &xk_dev_fops,
	.mode	= 0660,
};

/* ----------------------------------------------------------------- /proc */

static int xk_proc_show(struct seq_file *m, void *v)
{
	struct xk_vm *vm;
	unsigned int i;

	seq_printf(m, "xhee-kvm (%s): device /dev/%s, max_vcpus %u, ",
		   XK_DIJUN_PORT_REV, xk_devname, xk_max_vcpus);
	xk_cpu_show(m);
	seq_printf(m, ", tick %u us on cpu %d%s\n", xk_tick_us, xk_kick_cpu,
		   READ_ONCE(xk_poisoned) ? ", POISONED (restart the device)" : "");
	seq_puts(m, "cropped: hwtick=off hyplog=off udmabuf=off thp=off mlock=off gic_mend=off pmu=off perf=off amu=off beyond_cpuset=off\n");
	seq_printf(m, "quarantine: vms=%d pages=%lld last_vm=%d last_err=%lld\n",
		   atomic_read(&xk_quarantined_vms),
		   (long long)atomic64_read(&xk_quarantined_pages),
		   atomic_read(&xk_last_quarantine_vm),
		   (long long)atomic64_read(&xk_last_quarantine_err));
	xk_timer_show(m);

	mutex_lock(&xk_vm_list_lock);
	list_for_each_entry(vm, &xk_vm_list, node) {
		seq_printf(m, "vm pid %d xhee_id %d%s%s%s%s vcpus %u stub %#llx guard_pages %u power %#llx psci %s\n",
			   vm->owner, vm->xhee_id,
			   smp_load_acquire(&vm->realized) ? " running" : " configuring",
			   READ_ONCE(vm->dead) ? " stopped" : "",
			   READ_ONCE(vm->failed) ? " FAILED" : "",
			   vm->destroy_failed ? " QUARANTINED" : "",
			   vm->nr_vcpus, vm->stub ? vm->stub_ipa : 0ULL, vm->guard_pages,
			   vm->power_ipa, vm->psci01 ? "0.1" : "as the VMM said");
		seq_printf(m, "  its devices' interrupts are handed to vcpu %d (changed %llu times)\n",
			   READ_ONCE(vm->irq_target), READ_ONCE(vm->stat_irq_moved));
		xk_sgic_show(m, vm);
		if (vm->mem_pages)
			seq_printf(m, "  memory %llu MiB in %llu extents, %llu MiB of it in 2 MiB blocks\n",
				   vm->mem_pages >> (20 - PAGE_SHIFT), vm->mem_extents,
				   vm->mem_block_pages >> (20 - PAGE_SHIFT));
		for (i = 0; i < XK_MAX_VCPUS; i++) {
			const struct xk_vcpu *c = vm->vcpus[i];

			if (!c)
				continue;
			seq_printf(m, "  vcpu %d%s", c->id,
				   c->power_off && !c->psci_on ? " off" : "");
			if (c->home_cpu >= 0)
				seq_printf(m, " on cpu %d", c->home_cpu);
			if (c->kind)
				seq_printf(m, " (core part %#x)", (c->kind >> 4) & 0xfff);
			seq_printf(m, " runs %llu intr %llu mmio %llu ioeventfd %llu vtimer %llu ptimer %llu timer-retry %llu timer-held %llu rpr-anom %llu\n",
				   c->stat_runs, c->stat_intr, c->stat_mmio,
				   c->stat_ioevent, c->stat_vtimer, c->stat_ptimer,
				   c->stat_timer_retry,
				   c->vtimer.held + c->ptimer.held,
				   c->stat_rpr_anomalies);
		}
	}
	mutex_unlock(&xk_vm_list_lock);
	return 0;
}

/* ------------------------------------------------------------------ init */

static bool xk_is_xring(void)
{
	const char *model = NULL;

	if (!of_root || of_property_read_string(of_root, "model", &model) || !model)
		return false;
	return strnstr(model, "Xring", 256) || strnstr(model, "XRING", 256) ||
	       strnstr(model, "Franklin", 256);
}

static int __init xk_init(void)
{
	unsigned long bits = 0;
	long st;
	int ret;

	xk_max_vcpus = xk_clamp_max_vcpus(xk_max_vcpus, XK_MAX_VCPUS);

	if (!xk_devname_is_allowed(xk_devname, xk_allow_kvm_devname)) {
		xk_err("refusing devname='%s' (use default xhee_kvm or pass allow_kvm_devname=1)\n",
		       xk_devname ? xk_devname : "<null>");
		return -EINVAL;
	}
	if (!xk_is_xring()) {
		xk_err("not an XRING device (model check); refusing to issue XHEE calls\n");
		return -ENODEV;
	}
	if (read_sysreg(CurrentEL) != CurrentEL_EL1) {
		xk_err("the kernel is not running at EL1, so there is no XHEE above it\n");
		return -ENODEV;
	}

	st = xk_hvc(XHEE_GET_IPA_BITS, 0, 0, 0, 0, &bits);
	if (st || bits != XHEE_IPA_BITS) {
		xk_err("XHEE did not answer as expected (status %ld, ipa bits %lu); unsupported XHEE\n",
		       st, bits);
		return -ENODEV;
	}

	ret = xk_irqfd_init();
	if (ret)
		return ret;

	ret = xk_cpu_init();
	if (ret)
		goto err_irqfd;

	ret = xk_timer_init();
	if (ret)
		goto err_irqfd;

	xk_miscdev.name = xk_devname;
	ret = misc_register(&xk_miscdev);
	if (ret) {
		xk_err("cannot register /dev/%s (%d)\n", xk_devname, ret);
		goto err_timer;
	}
	xk_proc = proc_create_single("xhee_kvm", 0444, NULL, xk_proc_show);

	xk_info("ready (%s): /dev/%s, %d-bit IPA, max_vcpus %u, guests on cpus %*pbl (%*pbl first), tick %u us from cpu %d, dcache line %lu\n",
		XK_DIJUN_PORT_REV, xk_devname, XHEE_IPA_BITS, xk_max_vcpus,
		cpumask_pr_args(&xk_guest_cpus), cpumask_pr_args(&xk_pool_cpus),
		xk_tick_us, xk_kick_cpu, xk_dcache_line);
	return 0;

err_timer:
	xk_timer_exit();
err_irqfd:
	xk_irqfd_exit();
	return ret;
}

static void __exit xk_exit(void)
{
	if (xk_proc)
		proc_remove(xk_proc);
	misc_deregister(&xk_miscdev);
	xk_timer_exit();
	xk_irqfd_exit();
	xk_info("unloaded (%s)\n", XK_DIJUN_PORT_REV);
}

module_init(xk_init);
module_exit(xk_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("ennea");
MODULE_DESCRIPTION("KVM user ABI on the XRING XHEE hypervisor (dijun minimal safe port)");
MODULE_VERSION("0.16");
MODULE_INFO(dijun_port, XK_DIJUN_PORT_REV);
