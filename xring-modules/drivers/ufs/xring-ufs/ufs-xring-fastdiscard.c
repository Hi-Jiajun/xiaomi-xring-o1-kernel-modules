// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room UFS 4.0 fastdiscard policy table & statistics sysfs ("ufsfastdiscard")
 * for Xiaomi XRING O1 (Linux 6.18.32-4k).
 *
 * All statistics updates use spin_lock_irqsave/spin_unlock_irqrestore so softirq
 * or hardirq SCSI completion callbacks never self-deadlock with process-context
 * sysfs readers.
 */
#include <linux/errno.h>
#include <linux/kobject.h>
#include <linux/kstrtox.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <scsi/scsi_device.h>
#include <ufs/ufshcd.h>

#include "ufs-xring-fastdiscard.h"
#include <xring_k4_logic.h>

struct xr_ufs_fd_ctx {
	struct ufs_hba *hba;
	struct kobject kobj;
	spinlock_t lock;
	bool sysfs_created;
	bool probed;
	bool support;
	bool debug_enable;
	struct xring_k4_ufs_fd_stats stats;
};

struct xr_fd_sysfs_entry {
	struct attribute attr;
	ssize_t (*show)(struct xr_ufs_fd_ctx *ctx, char *buf);
	ssize_t (*store)(struct xr_ufs_fd_ctx *ctx, const char *buf, size_t count);
};

static DEFINE_SPINLOCK(g_fd_ptr_lock);
static struct xr_ufs_fd_ctx *g_fd_ctx;

static inline struct xr_ufs_fd_ctx *kobj_to_fd(struct kobject *kobj)
{
	return container_of(kobj, struct xr_ufs_fd_ctx, kobj);
}

static inline struct xr_fd_sysfs_entry *attr_to_fd(struct attribute *attr)
{
	return container_of(attr, struct xr_fd_sysfs_entry, attr);
}

static const char *xr_fd_vendor_str(u16 wmanufacturerid);

static void xr_fd_refresh_locked(struct xr_ufs_fd_ctx *c)
{
	struct ufs_hba *hba = c->hba;
	const char *vendor;
	const char *model;

	if (c->probed || !hba || !hba->dev_info.wmanufacturerid || !hba->dev_info.model)
		return;
	vendor = xr_fd_vendor_str(hba->dev_info.wmanufacturerid);
	model = (const char *)hba->dev_info.model;
	c->support = xring_k4_ufs_fastdiscard_match(vendor, model);
	c->probed = true;
}

static ssize_t fd_show_support(struct xr_ufs_fd_ctx *c, char *b)
{
	unsigned long flags;
	bool sup;

	spin_lock_irqsave(&c->lock, flags);
	xr_fd_refresh_locked(c);
	sup = c->support;
	spin_unlock_irqrestore(&c->lock, flags);
	return sysfs_emit(b, "%u\n", sup ? 1U : 0U);
}

static ssize_t fd_show_debug_enable(struct xr_ufs_fd_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->debug_enable ? 1U : 0U); }

static ssize_t fd_store_debug_enable(struct xr_ufs_fd_ctx *c, const char *b, size_t n)
{
	bool v;
	unsigned long flags;
	int rc = kstrtobool(b, &v);

	if (rc)
		return rc;
	spin_lock_irqsave(&c->lock, flags);
	c->debug_enable = v;
	spin_unlock_irqrestore(&c->lock, flags);
	return (ssize_t)n;
}

static ssize_t fd_show_u64(struct xr_ufs_fd_ctx *c, char *b, int field)
{
	unsigned long flags;
	u64 v = 0;

	spin_lock_irqsave(&c->lock, flags);
	switch (field) {
	case 0: v = c->stats.unmap_count; break;
	case 1: v = c->stats.unmap_time; break;
	case 2: v = c->stats.multi_unmap_count; break;
	case 3: v = c->stats.multi_unmap_time; break;
	case 4: v = c->stats.multi_unmap_lba; break;
	default: break;
	}
	spin_unlock_irqrestore(&c->lock, flags);
	return sysfs_emit(b, "%llu\n", v);
}

static ssize_t fd_show_unmap_count(struct xr_ufs_fd_ctx *c, char *b)
{ return fd_show_u64(c, b, 0); }
static ssize_t fd_show_unmap_time(struct xr_ufs_fd_ctx *c, char *b)
{ return fd_show_u64(c, b, 1); }
static ssize_t fd_show_multi_unmap_count(struct xr_ufs_fd_ctx *c, char *b)
{ return fd_show_u64(c, b, 2); }
static ssize_t fd_show_multi_unmap_time(struct xr_ufs_fd_ctx *c, char *b)
{ return fd_show_u64(c, b, 3); }
static ssize_t fd_show_multi_unmap_lba(struct xr_ufs_fd_ctx *c, char *b)
{ return fd_show_u64(c, b, 4); }

static struct xr_fd_sysfs_entry fd_attr_support = {
	.attr = { .name = "support", .mode = 0444 },
	.show = fd_show_support,
};
static struct xr_fd_sysfs_entry fd_attr_debug_enable = {
	.attr = { .name = "debug_enable", .mode = 0644 },
	.show = fd_show_debug_enable,
	.store = fd_store_debug_enable,
};
static struct xr_fd_sysfs_entry fd_attr_unmap_count = {
	.attr = { .name = "unmap_count", .mode = 0444 },
	.show = fd_show_unmap_count,
};
static struct xr_fd_sysfs_entry fd_attr_unmap_time = {
	.attr = { .name = "unmap_time", .mode = 0444 },
	.show = fd_show_unmap_time,
};
static struct xr_fd_sysfs_entry fd_attr_multi_unmap_count = {
	.attr = { .name = "multi_unmap_count", .mode = 0444 },
	.show = fd_show_multi_unmap_count,
};
static struct xr_fd_sysfs_entry fd_attr_multi_unmap_time = {
	.attr = { .name = "multi_unmap_time", .mode = 0444 },
	.show = fd_show_multi_unmap_time,
};
static struct xr_fd_sysfs_entry fd_attr_multi_unmap_lba = {
	.attr = { .name = "multi_unmap_lba", .mode = 0444 },
	.show = fd_show_multi_unmap_lba,
};

static struct attribute *xr_fd_attrs[] = {
	&fd_attr_support.attr,
	&fd_attr_debug_enable.attr,
	&fd_attr_unmap_count.attr,
	&fd_attr_unmap_time.attr,
	&fd_attr_multi_unmap_count.attr,
	&fd_attr_multi_unmap_time.attr,
	&fd_attr_multi_unmap_lba.attr,
	NULL,
};
ATTRIBUTE_GROUPS(xr_fd);

static ssize_t xr_fd_attr_show(struct kobject *kobj, struct attribute *attr, char *buf)
{
	struct xr_fd_sysfs_entry *e = attr_to_fd(attr);

	return e->show ? e->show(kobj_to_fd(kobj), buf) : -EIO;
}

static ssize_t xr_fd_attr_store(struct kobject *kobj, struct attribute *attr,
				const char *buf, size_t count)
{
	struct xr_fd_sysfs_entry *e = attr_to_fd(attr);

	return e->store ? e->store(kobj_to_fd(kobj), buf, count) : -EIO;
}

static void xr_fd_kobj_release(struct kobject *kobj)
{
	kfree(kobj_to_fd(kobj));
}

static const struct sysfs_ops xr_fd_sysfs_ops = {
	.show = xr_fd_attr_show,
	.store = xr_fd_attr_store,
};

static const struct kobj_type xr_fd_ktype = {
	.sysfs_ops = &xr_fd_sysfs_ops,
	.release = xr_fd_kobj_release,
	.default_groups = xr_fd_groups,
};

static const char *xr_fd_vendor_str(u16 wmanufacturerid)
{
	switch (wmanufacturerid) {
	case UFS_VENDOR_SAMSUNG: return "SAMSUNG";
	case UFS_VENDOR_MICRON:  return "MICRON";
	case UFS_VENDOR_SKHYNIX: return "SKhynix";
	default:                 return "";
	}
}

void ufs_xring_fastdiscard_refresh(struct ufs_hba *hba)
{
	unsigned long pflags, cflags;

	spin_lock_irqsave(&g_fd_ptr_lock, pflags);
	if (g_fd_ctx && (!hba || g_fd_ctx->hba == hba)) {
		spin_lock_irqsave(&g_fd_ctx->lock, cflags);
		xr_fd_refresh_locked(g_fd_ctx);
		spin_unlock_irqrestore(&g_fd_ctx->lock, cflags);
	}
	spin_unlock_irqrestore(&g_fd_ptr_lock, pflags);
}

void ufs_xring_fastdiscard_record(bool is_multi, u64 delta_us, u64 lba_cnt)
{
	unsigned long pflags, cflags;

	spin_lock_irqsave(&g_fd_ptr_lock, pflags);
	if (g_fd_ctx) {
		spin_lock_irqsave(&g_fd_ctx->lock, cflags);
		xr_fd_refresh_locked(g_fd_ctx);
		if (g_fd_ctx->support)
			xring_k4_ufs_fastdiscard_record(&g_fd_ctx->stats,
							is_multi, delta_us, lba_cnt);
		spin_unlock_irqrestore(&g_fd_ctx->lock, cflags);
	}
	spin_unlock_irqrestore(&g_fd_ptr_lock, pflags);
}

void ufs_xring_fastdiscard_on_unmap(struct ufs_hba *hba, u16 param_list_len, u64 delta_us)
{
	unsigned long pflags, cflags;
	bool is_multi = (param_list_len >= 0x19U);
	u64 desc_cnt = is_multi ? (u64)((param_list_len - 8U) >> 4) : 0ULL;

	spin_lock_irqsave(&g_fd_ptr_lock, pflags);
	if (g_fd_ctx && (!hba || g_fd_ctx->hba == hba)) {
		spin_lock_irqsave(&g_fd_ctx->lock, cflags);
		xr_fd_refresh_locked(g_fd_ctx);
		if (g_fd_ctx->debug_enable)
			xring_k4_ufs_fastdiscard_record(&g_fd_ctx->stats,
							is_multi, delta_us, desc_cnt);
		spin_unlock_irqrestore(&g_fd_ctx->lock, cflags);
	}
	spin_unlock_irqrestore(&g_fd_ptr_lock, pflags);
}

int ufs_xring_fastdiscard_init(struct ufs_hba *hba)
{
	struct xr_ufs_fd_ctx *ctx;
	unsigned long flags;
	int rc;

	if (!hba || !hba->dev)
		return -EINVAL;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ctx->hba = hba;
	spin_lock_init(&ctx->lock);
	spin_lock_irqsave(&ctx->lock, flags);
	xr_fd_refresh_locked(ctx);
	spin_unlock_irqrestore(&ctx->lock, flags);

	rc = kobject_init_and_add(&ctx->kobj, &xr_fd_ktype, &hba->dev->kobj,
				  "ufsfastdiscard");
	if (rc) {
		kobject_put(&ctx->kobj);
		return rc;
	}
	kobject_uevent(&ctx->kobj, KOBJ_ADD);
	ctx->sysfs_created = true;

	spin_lock_irqsave(&g_fd_ptr_lock, flags);
	if (g_fd_ctx) {
		spin_unlock_irqrestore(&g_fd_ptr_lock, flags);
		kobject_uevent(&ctx->kobj, KOBJ_REMOVE);
		kobject_del(&ctx->kobj);
		kobject_put(&ctx->kobj);
		return -EBUSY;
	}
	g_fd_ctx = ctx;
	spin_unlock_irqrestore(&g_fd_ptr_lock, flags);
	return 0;
}

void ufs_xring_fastdiscard_remove(struct ufs_hba *hba)
{
	struct xr_ufs_fd_ctx *ctx;
	unsigned long flags;

	spin_lock_irqsave(&g_fd_ptr_lock, flags);
	ctx = g_fd_ctx;
	if (!ctx || (hba && ctx->hba != hba)) {
		spin_unlock_irqrestore(&g_fd_ptr_lock, flags);
		return;
	}
	g_fd_ctx = NULL;
	spin_unlock_irqrestore(&g_fd_ptr_lock, flags);

	if (ctx->sysfs_created) {
		kobject_uevent(&ctx->kobj, KOBJ_REMOVE);
		kobject_del(&ctx->kobj);
		ctx->sysfs_created = false;
	}
	kobject_put(&ctx->kobj);
}
