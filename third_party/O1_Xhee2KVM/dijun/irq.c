// SPDX-License-Identifier: GPL-2.0
/*
 * xhee2kvm (dijun minimal safe port): vGIC device ioctls, irqfd, and ioeventfd
 * with hardened P0-08 async shutdown / flush_workqueue lifecycle closure.
 *
 * Lock hierarchy (strictly acyclic):
 *   1. vm->irqfd_lock (mutex) -> vfs_poll() / vm->irq_lock
 *   2. eventfd wqh.lock -> vm->irq_lock (inside xk_irqfd_wakeup)
 *   3. vm->ioevent_lock -> eventfd wqh.lock (strictly separate from vm->irq_lock)
 *
 * Single-owner teardown invariant (xk_lifecycle_core.h):
 *   Only the thread winning XK_IRQFD_ACTIVE -> {HUP_QUEUED | DEASSIGNING |
 *   VM_CLOSING} under vm->irq_lock may tear down and free a struct xk_irqfd.
 *   All async work runs on the dedicated module workqueue xk_irqfd_wq, which
 *   is flushed before VM destruction completes and destroyed on module exit.
 */
#include <linux/anon_inodes.h>
#include <linux/eventfd.h>
#include <linux/file.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "xk.h"

#define XK_RDIST_REGION_INDEX	GENMASK_ULL(11, 0)
#define XK_RDIST_REGION_BASE	GENMASK_ULL(51, 16)

static struct workqueue_struct *xk_irqfd_wq;

int xk_irqfd_init(void)
{
	xk_irqfd_wq = alloc_workqueue("xhee-kvm-irqfd", 0, 0);
	return xk_irqfd_wq ? 0 : -ENOMEM;
}

void xk_irqfd_exit(void)
{
	if (xk_irqfd_wq) {
		destroy_workqueue(xk_irqfd_wq);
		xk_irqfd_wq = NULL;
	}
}

/* ------------------------------------------------------------------ vGIC */

static int xk_vgic_set_attr(struct xk_vm *vm, const struct kvm_device_attr *attr)
{
	int ret = 0;

	mutex_lock(&vm->lock);
	switch (attr->group) {
	case KVM_DEV_ARM_VGIC_GRP_ADDR: {
		u64 addr;

		if (smp_load_acquire(&vm->realized)) {
			ret = -EBUSY;
			break;
		}
		if (get_user(addr, (u64 __user *)(unsigned long)attr->addr)) {
			ret = -EFAULT;
			break;
		}
		switch (attr->attr) {
		case KVM_VGIC_V3_ADDR_TYPE_DIST:
			if (!IS_ALIGNED(addr, SZ_64K))
				ret = -EINVAL;
			else
				vm->gicd_base = addr;
			break;
		case KVM_VGIC_V3_ADDR_TYPE_REDIST:
			if (!IS_ALIGNED(addr, SZ_64K))
				ret = -EINVAL;
			else
				vm->gicr_base = addr;
			break;
		case KVM_VGIC_V3_ADDR_TYPE_REDIST_REGION:
			if (addr & XK_RDIST_REGION_INDEX)
				ret = -EINVAL;
			else
				vm->gicr_base = addr & XK_RDIST_REGION_BASE;
			break;
		default:
			ret = -ENXIO;
		}
		break;
	}
	case KVM_DEV_ARM_VGIC_GRP_NR_IRQS: {
		u32 nr;

		if (get_user(nr, (u32 __user *)(unsigned long)attr->addr))
			ret = -EFAULT;
		else if (nr < 64 || nr > 1024 || (nr & 31))
			ret = -EINVAL;
		else
			vm->nr_irqs = nr;
		break;
	}
	case KVM_DEV_ARM_VGIC_GRP_CTRL:
		switch (attr->attr) {
		case KVM_DEV_ARM_VGIC_CTRL_INIT:
			vm->vgic_ready = true;
			break;
		case KVM_DEV_ARM_VGIC_SAVE_PENDING_TABLES:
			break;
		default:
			ret = -ENXIO;
		}
		break;
	default:
		ret = -ENXIO;
	}
	mutex_unlock(&vm->lock);
	return ret;
}

static int xk_vgic_has_attr(const struct kvm_device_attr *attr)
{
	switch (attr->group) {
	case KVM_DEV_ARM_VGIC_GRP_ADDR:
		switch (attr->attr) {
		case KVM_VGIC_V3_ADDR_TYPE_DIST:
		case KVM_VGIC_V3_ADDR_TYPE_REDIST:
		case KVM_VGIC_V3_ADDR_TYPE_REDIST_REGION:
			return 0;
		}
		return -ENXIO;
	case KVM_DEV_ARM_VGIC_GRP_NR_IRQS:
		return 0;
	case KVM_DEV_ARM_VGIC_GRP_CTRL:
		switch (attr->attr) {
		case KVM_DEV_ARM_VGIC_CTRL_INIT:
		case KVM_DEV_ARM_VGIC_SAVE_PENDING_TABLES:
			return 0;
		}
		return -ENXIO;
	}
	return -ENXIO;
}

static long xk_vgic_ioctl(struct file *file, unsigned int ioctl, unsigned long arg)
{
	struct xk_vm *vm = file->private_data;
	struct kvm_device_attr attr;

	switch (ioctl) {
	case KVM_SET_DEVICE_ATTR:
	case KVM_HAS_DEVICE_ATTR:
		if (copy_from_user(&attr, (void __user *)arg, sizeof(attr)))
			return -EFAULT;
		return ioctl == KVM_SET_DEVICE_ATTR ? xk_vgic_set_attr(vm, &attr) :
						      xk_vgic_has_attr(&attr);
	case KVM_GET_DEVICE_ATTR:
		return -ENXIO;
	}
	return -ENOTTY;
}

static int xk_vgic_release(struct inode *inode, struct file *file)
{
	xk_vm_put(file->private_data);
	return 0;
}

static const struct file_operations xk_vgic_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= xk_vgic_ioctl,
	.compat_ioctl	= xk_vgic_ioctl,
	.release	= xk_vgic_release,
	.llseek		= noop_llseek,
};

int xk_create_device(struct xk_vm *vm, struct kvm_create_device *cd)
{
	int fd;

	if (cd->type != KVM_DEV_TYPE_ARM_VGIC_V3)
		return -ENODEV;
	if (cd->flags & KVM_CREATE_DEVICE_TEST)
		return 0;

	mutex_lock(&vm->lock);
	if (vm->vgic_created) {
		mutex_unlock(&vm->lock);
		return -EEXIST;
	}
	vm->vgic_created = true;
	mutex_unlock(&vm->lock);

	xk_vm_get(vm);
	fd = anon_inode_getfd("xhee-kvm-vgic", &xk_vgic_fops, vm, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		xk_vm_put(vm);
		mutex_lock(&vm->lock);
		vm->vgic_created = false;
		mutex_unlock(&vm->lock);
		return fd;
	}
	cd->fd = fd;
	return 0;
}

/* ------------------------------------------------------------- injection */

#define XK_IRQ_FIT_TIMERS	256

static bool xk_irq_fit(const struct xk_vcpu *v)
{
	return v && READ_ONCE(v->started) && READ_ONCE(v->stat_vtimer) >= XK_IRQ_FIT_TIMERS;
}

/* Called with vm->irq_lock held. */
int xk_irq_target(struct xk_vm *vm)
{
	int want = READ_ONCE(xk_irq_vcpu), t = vm->irq_target;

	if (want <= 0) {
		t = 0;
	} else if ((unsigned int)want < vm->nr_vcpus && xk_irq_fit(vm->vcpus[want])) {
		t = want;
	} else if ((unsigned int)t >= vm->nr_vcpus) {
		t = 0;
	}
	if (t != vm->irq_target) {
		vm->irq_target = t;
		vm->stat_irq_moved++;
	}
	return t;
}

/* Caller holds vm->irq_lock. Returns target vCPU to wake/kick after unlock. */
static struct xk_vcpu *xk_inject_gsi_locked(struct xk_vm *vm, u32 gsi)
{
	if (gsi >= XK_MAX_GSI || vm->irq_closing)
		return NULL;

	if (smp_load_acquire(&vm->realized) && vm->xhee_id > 0) {
		if (!xk_sgic_hold(vm, gsi)) {
			int t = xk_irq_target(vm);

			xk_hvc(XHEE_VCPU_INJECT_IRQ, vm->xhee_id, t, gsi, 0, NULL);
			return vm->vcpus[t];
		}
		return NULL;
	}
	__set_bit(gsi, vm->pending_gsi);
	return NULL;
}

static void xk_wake_kick_vcpu(struct xk_vcpu *to)
{
	if (!to)
		return;
	xk_vcpu_irq_queued(to);
	wake_up_interruptible(&to->wq);
	xk_vcpu_kick(to);
}

void xk_inject_gsi(struct xk_vm *vm, u32 gsi)
{
	struct xk_vcpu *to;
	unsigned long flags;

	if (gsi >= XK_MAX_GSI)
		return;

	spin_lock_irqsave(&vm->irq_lock, flags);
	to = xk_inject_gsi_locked(vm, gsi);
	spin_unlock_irqrestore(&vm->irq_lock, flags);

	xk_wake_kick_vcpu(to);
}

void xk_irq_flush_pending(struct xk_vm *vm)
{
	unsigned long flags;
	unsigned int gsi;

	spin_lock_irqsave(&vm->irq_lock, flags);
	for_each_set_bit(gsi, vm->pending_gsi, XK_MAX_GSI) {
		__clear_bit(gsi, vm->pending_gsi);
		if (smp_load_acquire(&vm->realized) && vm->xhee_id > 0 &&
		    !vm->irq_closing && !xk_sgic_hold(vm, gsi))
			xk_hvc(XHEE_VCPU_INJECT_IRQ, vm->xhee_id, 0, gsi, 0, NULL);
	}
	spin_unlock_irqrestore(&vm->irq_lock, flags);
}

int xk_irq_line(struct xk_vm *vm, const struct kvm_irq_level *lvl)
{
	u32 type = (lvl->irq >> KVM_ARM_IRQ_TYPE_SHIFT) & KVM_ARM_IRQ_TYPE_MASK;
	u32 num = lvl->irq & KVM_ARM_IRQ_NUM_MASK;
	u32 gsi;

	switch (type) {
	case KVM_ARM_IRQ_TYPE_SPI:
		if (num < 32)
			return -EINVAL;
		gsi = num - 32;
		break;
	case 0:
		gsi = num;
		break;
	default:
		return -EINVAL;
	}
	if (gsi >= XK_MAX_GSI)
		return -EINVAL;

	if (lvl->level) {
		if (!test_and_set_bit(gsi, vm->line_level))
			xk_inject_gsi(vm, gsi);
	} else {
		clear_bit(gsi, vm->line_level);
		xk_sgic_lowered(vm, gsi);
	}
	return 0;
}

/* ----------------------------------------------------------------- irqfd */

#define XK_RESAMPLE_MIN_MS	8
#define XK_RESAMPLE_MAX_MS	512

static void xk_irqfd_resample(struct work_struct *work)
{
	struct xk_irqfd *ifd = container_of(to_delayed_work(work), struct xk_irqfd,
					    resample_work);
	struct xk_vm *vm = ifd->vm;
	u64 act;

	if (READ_ONCE(ifd->state) != XK_IRQFD_ACTIVE || READ_ONCE(vm->irq_closing))
		return;

	act = atomic64_read(&vm->activity);
	if (act != ifd->seen_activity) {
		ifd->seen_activity = act;
		ifd->backoff_ms = XK_RESAMPLE_MIN_MS;
	} else if (ifd->backoff_ms < XK_RESAMPLE_MAX_MS) {
		ifd->backoff_ms *= 2;
	}
	xk_eventfd_signal(ifd->resample);
}

/*
 * P0-08: detach from eventfd waitqueue FIRST (synchronizing with wqh.lock so
 * no further xk_irqfd_wakeup can observe ifd), then synchronously cancel
 * resample_work, then drop eventfd_ctx references and free ifd.
 */
static void xk_irqfd_shutdown_sync(struct xk_irqfd *ifd)
{
	u64 cnt;

	eventfd_ctx_remove_wait_queue(ifd->trigger, &ifd->wait, &cnt);
	if (ifd->resample) {
		cancel_delayed_work_sync(&ifd->resample_work);
		eventfd_ctx_put(ifd->resample);
	}
	eventfd_ctx_put(ifd->trigger);
	WRITE_ONCE(ifd->state, XK_IRQFD_FREED);
	kfree(ifd);
}

static void xk_irqfd_shutdown_work(struct work_struct *work)
{
	struct xk_irqfd *ifd = container_of(work, struct xk_irqfd, shutdown);

	xk_irqfd_shutdown_sync(ifd);
}

static int xk_irqfd_wakeup(wait_queue_entry_t *wait, unsigned int mode, int sync,
			   void *key)
{
	struct xk_irqfd *ifd = container_of(wait, struct xk_irqfd, wait);
	struct xk_vm *vm = ifd->vm;
	struct xk_vcpu *to = NULL;
	__poll_t poll_flags = key_to_poll(key);
	unsigned long flags;

	spin_lock_irqsave(&vm->irq_lock, flags);
	if (!xk_irqfd_can_fire(ifd->state, vm->irq_closing)) {
		spin_unlock_irqrestore(&vm->irq_lock, flags);
		return 0;
	}

	if (poll_flags & EPOLLIN) {
		u64 cnt;

		eventfd_ctx_do_read(ifd->trigger, &cnt);
		to = xk_inject_gsi_locked(vm, ifd->gsi);
		if (ifd->resample)
			mod_delayed_work(xk_irqfd_wq, &ifd->resample_work,
					 msecs_to_jiffies(ifd->backoff_ms));
	}
	if (poll_flags & EPOLLHUP) {
		if (xk_irqfd_claim_hup(&ifd->state, vm->irq_closing)) {
			list_del_init(&ifd->node);
			queue_work(xk_irqfd_wq, &ifd->shutdown);
		}
	}
	spin_unlock_irqrestore(&vm->irq_lock, flags);

	xk_wake_kick_vcpu(to);
	return 0;
}

static void xk_irqfd_queue_proc(struct file *file, wait_queue_head_t *wqh,
				poll_table *pt)
{
	struct xk_irqfd *ifd = container_of(pt, struct xk_irqfd, pt);

	add_wait_queue_priority(wqh, &ifd->wait);
}

static int xk_irqfd_assign(struct xk_vm *vm, const struct kvm_irqfd *args)
{
	struct xk_irqfd *ifd, *o;
	unsigned long flags;
	__poll_t events;
	int ret;

	if (args->gsi >= XK_MAX_GSI)
		return -EINVAL;

	ifd = kzalloc(sizeof(*ifd), GFP_KERNEL_ACCOUNT);
	if (!ifd)
		return -ENOMEM;
	ifd->vm = vm;
	ifd->gsi = args->gsi;
	ifd->backoff_ms = XK_RESAMPLE_MIN_MS;
	ifd->state = XK_IRQFD_INIT;
	INIT_LIST_HEAD(&ifd->node);
	INIT_WORK(&ifd->shutdown, xk_irqfd_shutdown_work);
	INIT_DELAYED_WORK(&ifd->resample_work, xk_irqfd_resample);

	CLASS(fd, f)(args->fd);
	if (fd_empty(f)) {
		ret = -EBADF;
		goto free;
	}
	ifd->trigger = eventfd_ctx_fileget(fd_file(f));
	if (IS_ERR(ifd->trigger)) {
		ret = PTR_ERR(ifd->trigger);
		goto free;
	}
	if (args->flags & KVM_IRQFD_FLAG_RESAMPLE) {
		ifd->resample = eventfd_ctx_fdget(args->resamplefd);
		if (IS_ERR(ifd->resample)) {
			ret = PTR_ERR(ifd->resample);
			goto put_trigger;
		}
	}

	mutex_lock(&vm->irqfd_lock);
	spin_lock_irqsave(&vm->irq_lock, flags);
	if (vm->irq_closing) {
		spin_unlock_irqrestore(&vm->irq_lock, flags);
		mutex_unlock(&vm->irqfd_lock);
		ret = -ENODEV;
		goto put_resample;
	}
	list_for_each_entry(o, &vm->irqfds, node) {
		if (o->trigger == ifd->trigger) {
			spin_unlock_irqrestore(&vm->irq_lock, flags);
			mutex_unlock(&vm->irqfd_lock);
			ret = -EBUSY;
			goto put_resample;
		}
	}
	ifd->state = XK_IRQFD_ACTIVE;
	spin_unlock_irqrestore(&vm->irq_lock, flags);

	/*
	 * Register waitqueue callback outside vm->irq_lock. Because CLASS(fd, f)
	 * holds an active file reference, EPOLLHUP cannot fire until after
	 * xk_irqfd_assign() returns, and vm->irqfd_lock prevents concurrent
	 * deassign before list publication.
	 */
	init_waitqueue_func_entry(&ifd->wait, xk_irqfd_wakeup);
	init_poll_funcptr(&ifd->pt, xk_irqfd_queue_proc);
	events = vfs_poll(fd_file(f), &ifd->pt);

	spin_lock_irqsave(&vm->irq_lock, flags);
	if (vm->irq_closing) {
		ifd->state = XK_IRQFD_VM_CLOSING;
		spin_unlock_irqrestore(&vm->irq_lock, flags);
		mutex_unlock(&vm->irqfd_lock);
		xk_irqfd_shutdown_sync(ifd);
		return -ENODEV;
	}
	list_add_tail(&ifd->node, &vm->irqfds);
	spin_unlock_irqrestore(&vm->irq_lock, flags);
	mutex_unlock(&vm->irqfd_lock);

	if (events & EPOLLIN)
		xk_inject_gsi(vm, ifd->gsi);
	return 0;

put_resample:
	if (ifd->resample)
		eventfd_ctx_put(ifd->resample);
put_trigger:
	eventfd_ctx_put(ifd->trigger);
free:
	kfree(ifd);
	return ret;
}

static int xk_irqfd_deassign(struct xk_vm *vm, const struct kvm_irqfd *args)
{
	struct eventfd_ctx *trigger = eventfd_ctx_fdget(args->fd);
	struct xk_irqfd *ifd, *found = NULL;
	unsigned long flags;

	if (IS_ERR(trigger))
		return PTR_ERR(trigger);

	mutex_lock(&vm->irqfd_lock);
	spin_lock_irqsave(&vm->irq_lock, flags);
	list_for_each_entry(ifd, &vm->irqfds, node) {
		if (ifd->trigger == trigger && ifd->gsi == args->gsi) {
			if (xk_irqfd_claim_deassign(&ifd->state)) {
				list_del_init(&ifd->node);
				found = ifd;
			}
			break;
		}
	}
	spin_unlock_irqrestore(&vm->irq_lock, flags);
	mutex_unlock(&vm->irqfd_lock);
	eventfd_ctx_put(trigger);

	if (!found)
		return -ENOENT;
	xk_irqfd_shutdown_sync(found);
	return 0;
}

int xk_irqfd(struct xk_vm *vm, const struct kvm_irqfd *args)
{
	if (args->flags & ~(KVM_IRQFD_FLAG_DEASSIGN | KVM_IRQFD_FLAG_RESAMPLE))
		return -EINVAL;
	if (args->flags & KVM_IRQFD_FLAG_DEASSIGN)
		return xk_irqfd_deassign(vm, args);
	return xk_irqfd_assign(vm, args);
}

/* ------------------------------------------------------------- ioeventfd */

int xk_ioeventfd(struct xk_vm *vm, const struct kvm_ioeventfd *args)
{
	const u32 known = KVM_IOEVENTFD_FLAG_DATAMATCH | KVM_IOEVENTFD_FLAG_DEASSIGN;
	bool datamatch = args->flags & KVM_IOEVENTFD_FLAG_DATAMATCH;
	struct xk_ioeventfd *e, *found = NULL;
	struct eventfd_ctx *evt;
	unsigned long flags;

	if (args->flags & ~known)
		return -EINVAL;
	if (args->len != 0 && args->len != 1 && args->len != 2 &&
	    args->len != 4 && args->len != 8)
		return -EINVAL;
	if (datamatch && !args->len)
		return -EINVAL;

	evt = eventfd_ctx_fdget(args->fd);
	if (IS_ERR(evt))
		return PTR_ERR(evt);

	if (args->flags & KVM_IOEVENTFD_FLAG_DEASSIGN) {
		spin_lock_irqsave(&vm->ioevent_lock, flags);
		list_for_each_entry(e, &vm->ioeventfds, node) {
			if (e->evt == evt && e->addr == args->addr &&
			    e->len == args->len && e->datamatch == datamatch &&
			    (!datamatch || e->data == args->datamatch)) {
				list_del(&e->node);
				found = e;
				break;
			}
		}
		spin_unlock_irqrestore(&vm->ioevent_lock, flags);
		eventfd_ctx_put(evt);
		if (!found)
			return -ENOENT;
		eventfd_ctx_put(found->evt);
		kfree(found);
		return 0;
	}

	e = kzalloc(sizeof(*e), GFP_KERNEL_ACCOUNT);
	if (!e) {
		eventfd_ctx_put(evt);
		return -ENOMEM;
	}
	e->addr = args->addr;
	e->len = args->len;
	e->datamatch = datamatch;
	e->data = args->datamatch;
	e->evt = evt;

	spin_lock_irqsave(&vm->ioevent_lock, flags);
	list_add_tail(&e->node, &vm->ioeventfds);
	spin_unlock_irqrestore(&vm->ioevent_lock, flags);
	return 0;
}

bool xk_ioeventfd_signal(struct xk_vm *vm, u64 addr, u32 len, u64 data)
{
	struct xk_ioeventfd *e;
	unsigned long flags;
	bool hit = false;

	if (len < 8)
		data &= BIT_ULL(len * 8) - 1;

	spin_lock_irqsave(&vm->ioevent_lock, flags);
	list_for_each_entry(e, &vm->ioeventfds, node) {
		if (e->addr != addr || (e->len && e->len != len))
			continue;
		if (e->datamatch && e->data != data)
			continue;
		xk_eventfd_signal(e->evt);
		hit = true;
	}
	spin_unlock_irqrestore(&vm->ioevent_lock, flags);
	return hit;
}

/*
 * P0-08: drain all still-registered irqfds, flush xk_irqfd_wq so any
 * previously EPOLLHUP-detached async shutdown/resample work completes before
 * vm memory is freed, then release ioeventfds.
 */
void xk_irq_release(struct xk_vm *vm)
{
	LIST_HEAD(dead_irqfds);
	LIST_HEAD(dead_ioevents);
	struct xk_irqfd *ifd, *ifdn;
	struct xk_ioeventfd *e, *en;
	unsigned long flags;

	spin_lock_irqsave(&vm->irq_lock, flags);
	WRITE_ONCE(vm->irq_closing, true);
	list_for_each_entry_safe(ifd, ifdn, &vm->irqfds, node) {
		if (xk_irqfd_claim_vm_close(&ifd->state))
			list_move_tail(&ifd->node, &dead_irqfds);
		else
			list_del_init(&ifd->node);
	}
	spin_unlock_irqrestore(&vm->irq_lock, flags);

	list_for_each_entry_safe(ifd, ifdn, &dead_irqfds, node) {
		list_del_init(&ifd->node);
		xk_irqfd_shutdown_sync(ifd);
	}

	/* Ensure all EPOLLHUP-queued shutdown and resample_work items exit. */
	if (xk_irqfd_wq)
		flush_workqueue(xk_irqfd_wq);

	spin_lock_irqsave(&vm->ioevent_lock, flags);
	list_splice_init(&vm->ioeventfds, &dead_ioevents);
	spin_unlock_irqrestore(&vm->ioevent_lock, flags);

	list_for_each_entry_safe(e, en, &dead_ioevents, node) {
		list_del(&e->node);
		eventfd_ctx_put(e->evt);
		kfree(e);
	}
}
