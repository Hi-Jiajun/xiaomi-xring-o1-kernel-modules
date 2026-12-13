// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room JEDEC UFS 4.0 / 3.1 FBO (File-Based Optimization) & FBS
 * implementation for Xiaomi XRING O1 (Linux 6.18.32-4k).
 *
 * Implements:
 *   - Device descriptor 0x00 (+0x4f be32 dExtendedUFSFeaturesSupport) probing
 *   - FBO descriptor 0x0A parsing (+0x01/+0x03/+0x07/+0x0b/+0x0f/+0x10)
 *   - Attributes 0x31 (op ctrl), 0x32 (UFS 4.0 exe level), 0x38 (UFS 3.1 exe level),
 *     0x33 (progress state)
 *   - Flags 0x13/0x14 (FLC), 0x14/0x15 (defrag) per vendor
 *   - SCSI WRITE BUFFER (0x3B) / READ BUFFER (0x3C) with Mode 0x1D (UFS 3.1, 8B hdr)
 *     and Mode 0x02 (UFS 4.0, 12B hdr), strict 4096B / 255-entry / 24-bit bounds
 *   - All 29 OS4 sysfs nodes under <ufs-dev>/ufsfbo/
 *   - Strict LIFO cleanup of sysfs & kobject on remove()
 */
#define pr_fmt(fmt) "xr_ufs_fbo: " fmt

#include <linux/errno.h>
#include <linux/jiffies.h>
#include <linux/kobject.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <scsi/scsi_cmnd.h>
#include <scsi/scsi_device.h>
#include <scsi/scsi_host.h>
#include <ufs/ufshcd.h>

#include "ufshcd-priv.h"
#include "ufs-xring.h"
#include "ufs-xring-fbo.h"
#include <xring_k4_logic.h>

#define XR_UFS_FBO_SCSI_TIMEOUT_MS 30000U
#define XR_UFS_FBO_SCSI_RETRIES    3

static struct ufs_hba *g_xr_ufs_hba;
static struct xr_ufs_fbo_ctx *g_xr_fbo_ctx;
static DEFINE_MUTEX(g_xr_fbo_global_lock);

struct xr_fbo_sysfs_entry {
	struct attribute attr;
	ssize_t (*show)(struct xr_ufs_fbo_ctx *ctx, char *buf);
	ssize_t (*store)(struct xr_ufs_fbo_ctx *ctx, const char *buf, size_t count);
};

static inline struct xr_ufs_fbo_ctx *kobj_to_fbo(struct kobject *kobj)
{
	return container_of(kobj, struct xr_ufs_fbo_ctx, kobj);
}

static inline struct xr_fbo_sysfs_entry *attr_to_fbo(struct attribute *attr)
{
	return container_of(attr, struct xr_fbo_sysfs_entry, attr);
}

static u8 xr_fbo_classify_vendor(u16 wmanufacturerid)
{
	return xring_k4_ufs_classify_vendor(wmanufacturerid);
}

static int xr_fbo_pm_get(struct ufs_hba *hba)
{
	int rc;

	if (!hba || !hba->dev)
		return -ENODEV;
	rc = pm_runtime_get_sync(hba->dev);
	if (rc < 0) {
		pm_runtime_put_noidle(hba->dev);
		return rc;
	}
	return 0;
}

static void xr_fbo_auto_hibern8_apply(struct xr_ufs_fbo_ctx *ctx, bool enable)
{
	struct ufs_hba *hba = ctx->hba;
	u32 target_ahit;

	if (!hba || !ufshcd_is_auto_hibern8_supported(hba))
		return;
	if (enable && ctx->auto_hibern8_ctrl_blocked)
		return;
	if (xr_fbo_pm_get(hba) < 0)
		return;
	if (!enable) {
		if (hba->ahit)
			ctx->saved_ahit = hba->ahit;
		ufshcd_auto_hibern8_update(hba, 0);
		ctx->auto_hibern8_enable = false;
	} else {
		target_ahit = ctx->saved_ahit ? ctx->saved_ahit : hba->ahit;
		ufshcd_auto_hibern8_update(hba, target_ahit);
		ctx->auto_hibern8_enable = (target_ahit != 0);
	}
	pm_runtime_put_sync(hba->dev);
}

static int xr_fbo_hibern8_enable_set(struct xr_ufs_fbo_ctx *ctx, bool enable)
{
	struct ufs_hba *hba = ctx->hba;
	unsigned long flags;
	int rc = 0;

	if (!hba || !hba->host)
		return -ENODEV;
	if (enable) {
		spin_lock_irqsave(hba->host->host_lock, flags);
		hba->caps |= UFSHCD_CAP_HIBERN8_WITH_CLK_GATING;
		spin_unlock_irqrestore(hba->host->host_lock, flags);
		return 0;
	}
	rc = xr_fbo_pm_get(hba);
	if (rc < 0)
		return rc;
	if (ufshcd_is_link_hibern8(hba))
		rc = ufshcd_uic_hibern8_exit(hba);
	if (!rc) {
		spin_lock_irqsave(hba->host->host_lock, flags);
		hba->caps &= ~UFSHCD_CAP_HIBERN8_WITH_CLK_GATING;
		spin_unlock_irqrestore(hba->host->host_lock, flags);
	}
	pm_runtime_put_sync(hba->dev);
	return rc;
}

static struct scsi_device *xr_fbo_get_lu0_sdev(struct ufs_hba *hba)
{
	if (!hba || !hba->host)
		return NULL;
	return scsi_device_lookup(hba->host, 0, 0, 0);
}

static int xr_fbo_query_support(struct xr_ufs_fbo_ctx *ctx)
{
	struct ufs_hba *hba = ctx->hba;
	u8 *desc_buf;
	int desc_len = QUERY_DESC_MAX_SIZE;
	u32 ext_feat;
	bool is_ufs31 = false;
	int rc;

	desc_buf = kzalloc(QUERY_DESC_MAX_SIZE, GFP_KERNEL);
	if (!desc_buf)
		return -ENOMEM;

	rc = xr_fbo_pm_get(hba);
	if (rc < 0) {
		kfree(desc_buf);
		return rc;
	}
	rc = ufshcd_query_descriptor_retry(hba, UPIU_QUERY_OPCODE_READ_DESC,
					   QUERY_DESC_IDN_DEVICE, 0, 0,
					   desc_buf, &desc_len);
	pm_runtime_put_sync(hba->dev);
	if (rc) {
		kfree(desc_buf);
		return rc;
	}

	if (desc_len < (int)(XRING_K4_UFS_DESC_DEV_EXT_FEAT_OFF + 4U)) {
		kfree(desc_buf);
		return -EINVAL;
	}

	ext_feat = xring_k4_get_be32(desc_buf + XRING_K4_UFS_DESC_DEV_EXT_FEAT_OFF);
	ctx->vendor_id = xr_fbo_classify_vendor(hba->dev_info.wmanufacturerid);
	ctx->support = xring_k4_ufs_check_fbo_support(hba->dev_info.wspecversion,
						      ctx->vendor_id,
						      ext_feat, &is_ufs31);
	ctx->is_ufs31 = is_ufs31;
	kfree(desc_buf);
	return 0;
}

static int xr_fbo_query_desc(struct xr_ufs_fbo_ctx *ctx)
{
	struct ufs_hba *hba = ctx->hba;
	struct xring_k4_ufs_fbo_desc parsed;
	u8 *desc_buf;
	int desc_len = QUERY_DESC_MAX_SIZE;
	int rc;

	desc_buf = kzalloc(QUERY_DESC_MAX_SIZE, GFP_KERNEL);
	if (!desc_buf)
		return -ENOMEM;

	rc = xr_fbo_pm_get(hba);
	if (rc < 0) {
		kfree(desc_buf);
		return rc;
	}
	rc = mi_ufshcd_query_descriptor_retry(hba, UPIU_QUERY_OPCODE_READ_DESC,
					      (enum desc_idn)XRING_K4_UFS_DESC_IDN_FBO,
					      0, 0, desc_buf, &desc_len);
	pm_runtime_put_sync(hba->dev);
	if (rc) {
		kfree(desc_buf);
		return rc;
	}

	rc = xring_k4_ufs_parse_fbo_desc_os4(desc_buf, (size_t)desc_len, &parsed);
	kfree(desc_buf);
	if (rc)
		return rc;

	ctx->fbo_version = parsed.fbo_version;
	ctx->rec_lrs = parsed.rec_lrs;
	ctx->max_lrs = parsed.max_lrs;
	ctx->min_lrs = parsed.min_lrs;
	ctx->max_lrc = parsed.max_lrc;
	ctx->lra = parsed.lra;
	return 0;
}

static void xr_fbo_try_probe_locked(struct xr_ufs_fbo_ctx *ctx)
{
	struct ufs_hba *hba = ctx->hba;

	if (ctx->probed || !hba || !hba->ufs_device_wlun ||
	    hba->dev_info.wspecversion == 0)
		return;
	if (xr_fbo_query_support(ctx) == 0) {
		if (ctx->support)
			(void)xr_fbo_query_desc(ctx);
		if (hba->ahit) {
			ctx->saved_ahit = hba->ahit;
			ctx->auto_hibern8_enable = true;
		}
		ctx->probed = true;
	}
}

static int xr_fbo_op_control(struct xr_ufs_fbo_ctx *ctx, u32 val)
{
	int rc;

	if (!ctx->support)
		return -EOPNOTSUPP;
	if (!xring_k4_ufs_fbo_op_ctrl_valid(ctx->vendor_id, val))
		return -EINVAL;

	rc = xr_fbo_pm_get(ctx->hba);
	if (rc < 0)
		return rc;
	rc = ufshcd_query_attr_retry(ctx->hba, UPIU_QUERY_OPCODE_WRITE_ATTR,
				     (enum attr_idn)XRING_K4_UFS_ATTR_FBO_OP_CTRL,
				     0, 0, &val);
	pm_runtime_put_sync(ctx->hba->dev);
	if (rc)
		ctx->err_cnt++;
	return rc;
}

static int xr_fbo_set_flag(struct xr_ufs_fbo_ctx *ctx, u8 flag_idn, bool enable)
{
	enum query_opcode op = enable ? UPIU_QUERY_OPCODE_SET_FLAG :
					UPIU_QUERY_OPCODE_CLEAR_FLAG;
	int rc;

	if (!ctx->support)
		return -EOPNOTSUPP;

	rc = xr_fbo_pm_get(ctx->hba);
	if (rc < 0)
		return rc;
	rc = ufshcd_query_flag_retry(ctx->hba, op, (enum flag_idn)flag_idn, 0, NULL);
	pm_runtime_put_sync(ctx->hba->dev);
	if (rc)
		ctx->err_cnt++;
	return rc;
}

static int xr_fbo_send_lr_list(struct xr_ufs_fbo_ctx *ctx, const char *str,
			       bool is_preload)
{
	struct xring_k4_ufs_lba_range *ranges;
	u8 *lba_buf;
	u8 cdb[10];
	u32 count = 0;
	u32 xfer_len = 0;
	struct scsi_device *sdev;
	struct scsi_sense_hdr sshdr = { 0 };
	const struct scsi_exec_args exec_args = {
		.sshdr = &sshdr,
	};
	int rc;

	if (!ctx->support)
		return -EOPNOTSUPP;
	if (is_preload && ctx->vendor_id == XRING_K4_UFS_VENDOR_SAMSUNG)
		return -EOPNOTSUPP;

	ranges = kcalloc(XRING_K4_UFS_FBO_MAX_COUNT_BYTE, sizeof(*ranges), GFP_KERNEL);
	if (!ranges)
		return -ENOMEM;

	rc = xring_k4_ufs_fbo_parse_hex_ranges(str, ranges,
					       XRING_K4_UFS_FBO_MAX_COUNT_BYTE,
					       &count);
	if (rc) {
		kfree(ranges);
		return rc;
	}

	lba_buf = kzalloc(XRING_K4_UFS_FBO_BUF_MAX, GFP_KERNEL);
	if (!lba_buf) {
		kfree(ranges);
		return -ENOMEM;
	}

	rc = xring_k4_ufs_fbo_encode_lba_buf(ranges, count,
					     is_preload ? false : ctx->is_ufs31,
					     ctx->wholefile_enable, is_preload,
					     lba_buf, XRING_K4_UFS_FBO_BUF_MAX,
					     &xfer_len);
	kfree(ranges);
	if (rc) {
		kfree(lba_buf);
		return rc;
	}

	rc = xring_k4_ufs_fbo_build_cdb(true, is_preload ? false : ctx->is_ufs31,
					xfer_len, cdb);
	if (rc) {
		kfree(lba_buf);
		return rc;
	}

	if (is_preload) {
		/* Match OS4 ufsfbo_sysfs_store_fbo_app_preload (0x348a8): stop op before preload */
		rc = xr_fbo_op_control(ctx, 0U);
		if (rc) {
			kfree(lba_buf);
			return rc;
		}
	}

	sdev = xr_fbo_get_lu0_sdev(ctx->hba);
	if (!sdev) {
		kfree(lba_buf);
		ctx->err_cnt++;
		return -ENODEV;
	}

	rc = xr_fbo_pm_get(ctx->hba);
	if (rc < 0) {
		scsi_device_put(sdev);
		kfree(lba_buf);
		ctx->err_cnt++;
		return rc;
	}
	rc = scsi_execute_cmd(sdev, cdb, REQ_OP_DRV_OUT, lba_buf, xfer_len,
			      msecs_to_jiffies(XR_UFS_FBO_SCSI_TIMEOUT_MS),
			      XR_UFS_FBO_SCSI_RETRIES, &exec_args);
	pm_runtime_put_sync(ctx->hba->dev);
	scsi_device_put(sdev);
	kfree(lba_buf);

	if (rc) {
		ctx->err_cnt++;
		ctx->retry_cnt++;
		return -EIO;
	}

	ctx->last_lr_count = count;
	if (is_preload)
		rc = xr_fbo_op_control(ctx, XRING_K4_UFS_FBO_OP_PRELOAD);
	return rc;
}

static int xr_fbo_read_frag_level(struct xr_ufs_fbo_ctx *ctx)
{
	u32 hdr_len = ctx->is_ufs31 ? XRING_K4_UFS_FBO_HDR_LEN_31 :
				      XRING_K4_UFS_FBO_HDR_LEN_40;
	u32 count = ctx->last_lr_count;
	u32 xfer_len;
	u8 cdb[10];
	u8 *rbuf;
	struct scsi_device *sdev;
	struct scsi_sense_hdr sshdr = { 0 };
	const struct scsi_exec_args exec_args = {
		.sshdr = &sshdr,
	};
	int rc;

	if (!ctx->support)
		return -EOPNOTSUPP;
	if (!count || count > XRING_K4_UFS_FBO_MAX_COUNT_BYTE)
		return -EINVAL;
	xfer_len = hdr_len + count * XRING_K4_UFS_FBO_ENTRY_LEN;
	if (xfer_len > XRING_K4_UFS_FBO_BUF_MAX)
		return -ENOSPC;

	rc = xring_k4_ufs_fbo_build_cdb(false, ctx->is_ufs31, xfer_len, cdb);
	if (rc)
		return rc;

	rbuf = kzalloc(xfer_len, GFP_KERNEL);
	if (!rbuf)
		return -ENOMEM;

	sdev = xr_fbo_get_lu0_sdev(ctx->hba);
	if (!sdev) {
		kfree(rbuf);
		ctx->err_cnt++;
		return -ENODEV;
	}

	rc = xr_fbo_pm_get(ctx->hba);
	if (rc < 0) {
		scsi_device_put(sdev);
		kfree(rbuf);
		ctx->err_cnt++;
		return rc;
	}
	rc = scsi_execute_cmd(sdev, cdb, REQ_OP_DRV_IN, rbuf, xfer_len,
			      msecs_to_jiffies(XR_UFS_FBO_SCSI_TIMEOUT_MS),
			      XR_UFS_FBO_SCSI_RETRIES, &exec_args);
	pm_runtime_put_sync(ctx->hba->dev);
	scsi_device_put(sdev);
	if (rc) {
		kfree(rbuf);
		ctx->err_cnt++;
		return -EIO;
	}

	memcpy(ctx->last_frag_buf, rbuf, xfer_len);
	ctx->last_frag_len = xfer_len;
	kfree(rbuf);
	return 0;
}

/* ---- 29 OS4 sysfs attribute handlers ---- */
#define FBO_ATTR_RO(_name) \
	static struct xr_fbo_sysfs_entry fbo_attr_##_name = { \
		.attr = { .name = __stringify(_name), .mode = 0444 }, \
		.show = fbo_show_##_name, \
	}
#define FBO_ATTR_WO(_name) \
	static struct xr_fbo_sysfs_entry fbo_attr_##_name = { \
		.attr = { .name = __stringify(_name), .mode = 0200 }, \
		.store = fbo_store_##_name, \
	}
#define FBO_ATTR_RW(_name) \
	static struct xr_fbo_sysfs_entry fbo_attr_##_name = { \
		.attr = { .name = __stringify(_name), .mode = 0644 }, \
		.show = fbo_show_##_name, \
		.store = fbo_store_##_name, \
	}

static ssize_t fbo_show_fbo_rec_lrs(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->rec_lrs); }
static ssize_t fbo_show_fbo_max_lrs(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->max_lrs); }
static ssize_t fbo_show_fbo_min_lrs(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->min_lrs); }
static ssize_t fbo_show_fbo_max_lrc(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->max_lrc); }
static ssize_t fbo_show_fbo_lra(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->lra); }
static ssize_t fbo_show_fbo_support(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->support ? 1U : 0U); }
static ssize_t fbo_show_fbo_version(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "0x%04x\n", c->fbo_version); }
static ssize_t fbo_show_is_ufs31(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->is_ufs31 ? 1U : 0U); }
static ssize_t fbo_show_fbo_err_cnt(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->err_cnt); }
static ssize_t fbo_store_fbo_err_cnt(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	u32 v;
	int rc = kstrtou32(b, 0, &v);

	if (rc)
		return rc;
	c->err_cnt = v;
	return (ssize_t)n;
}
static ssize_t fbo_show_fbo_retry_cnt(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->retry_cnt); }
static ssize_t fbo_store_fbo_retry_cnt(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	u32 v;
	int rc = kstrtou32(b, 0, &v);

	if (rc)
		return rc;
	c->retry_cnt = v;
	return (ssize_t)n;
}

static ssize_t fbo_show_fbo_prog_state(struct xr_ufs_fbo_ctx *c, char *b)
{
	u32 st = 0;
	int rc;

	if (!c->support)
		return -EOPNOTSUPP;
	rc = xr_fbo_pm_get(c->hba);
	if (rc < 0)
		return rc;
	rc = ufshcd_query_attr_retry(c->hba, UPIU_QUERY_OPCODE_READ_ATTR,
				     (enum attr_idn)XRING_K4_UFS_ATTR_FBO_PROG_STATE,
				     0, 0, &st);
	pm_runtime_put_sync(c->hba->dev);
	if (rc)
		return rc;
	if (!xring_k4_ufs_fbo_prog_state_valid(st))
		return -EPROTO;
	return sysfs_emit(b, "%u\n", st);
}

static ssize_t fbo_show_fbo_get_lr_frag_level(struct xr_ufs_fbo_ctx *c, char *b)
{
	size_t written = 0;
	int rc = xr_fbo_read_frag_level(c);

	if (rc)
		return rc;
	rc = xring_k4_ufs_fbo_format_frag_level(c->last_frag_buf, c->last_frag_len,
						c->last_lr_count, c->is_ufs31,
						b, PAGE_SIZE, &written);
	if (rc)
		return rc;
	return (ssize_t)written;
}

static ssize_t fbo_query_ro_attr(struct xr_ufs_fbo_ctx *c, u8 attr_idn, char *b)
{
	u32 val = 0;
	int rc;

	if (!c->support)
		return -EOPNOTSUPP;
	rc = xr_fbo_pm_get(c->hba);
	if (rc < 0)
		return rc;
	rc = ufshcd_query_attr_retry(c->hba, UPIU_QUERY_OPCODE_READ_ATTR,
				     (enum attr_idn)attr_idn, 0, 0, &val);
	pm_runtime_put_sync(c->hba->dev);
	if (rc) {
		c->err_cnt++;
		return rc;
	}
	return sysfs_emit(b, "%u\n", val);
}

static ssize_t fbo_show_fbs_flc_ops(struct xr_ufs_fbo_ctx *c, char *b)
{ return fbo_query_ro_attr(c, XRING_K4_UFS_ATTR_FBS_FLC_OPS, b); }

static ssize_t fbo_show_fbs_defrag_ops(struct xr_ufs_fbo_ctx *c, char *b)
{ return fbo_query_ro_attr(c, XRING_K4_UFS_ATTR_FBS_DEFRAG_OPS, b); }

static ssize_t fbo_store_fbs_flc_enable(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	u32 v;
	int rc = kstrtou32(b, 0, &v);

	if (rc)
		return rc;
	rc = xr_fbo_set_flag(c, xring_k4_ufs_fbs_flc_flag(c->vendor_id), v != 0);
	if (!rc)
		c->flc_enable = v ? 1 : 0;
	return rc ? rc : (ssize_t)n;
}

static ssize_t fbo_store_fbs_defrag_enable(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	u32 v;
	int rc = kstrtou32(b, 0, &v);

	if (rc)
		return rc;
	rc = xr_fbo_set_flag(c, xring_k4_ufs_fbs_defrag_flag(c->vendor_id), v != 0);
	if (!rc)
		c->defrag_enable = v ? 1 : 0;
	return rc ? rc : (ssize_t)n;
}

static ssize_t fbo_store_fbo_app_preload(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	int rc = xr_fbo_send_lr_list(c, b, true);

	return rc ? rc : (ssize_t)n;
}

static ssize_t fbo_store_fbo_operation_control(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	u32 v;
	int rc = kstrtou32(b, 0, &v);

	if (rc)
		return rc;
	rc = xr_fbo_op_control(c, v);
	return rc ? rc : (ssize_t)n;
}

static ssize_t fbo_store_fbo_send_lr_list(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	int rc = xr_fbo_send_lr_list(c, b, false);

	return rc ? rc : (ssize_t)n;
}

static ssize_t fbo_show_fbo_exe_threshold(struct xr_ufs_fbo_ctx *c, char *b)
{
	u32 val = c->exe_threshold;
	int rc;

	if (c->support) {
		u8 attr = xring_k4_ufs_fbo_exe_level_attr(c->is_ufs31);

		rc = xr_fbo_pm_get(c->hba);
		if (rc < 0)
			return rc;
		rc = ufshcd_query_attr_retry(c->hba, UPIU_QUERY_OPCODE_READ_ATTR,
					     (enum attr_idn)attr, 0, 0, &val);
		pm_runtime_put_sync(c->hba->dev);
		if (rc)
			return rc;
		c->exe_threshold = val;
	}
	return sysfs_emit(b, "%u\n", val);
}

static ssize_t fbo_store_fbo_exe_threshold(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	u32 val;
	u8 attr;
	int rc = kstrtou32(b, 0, &val);

	if (rc)
		return rc;
	if (!c->support)
		return -EOPNOTSUPP;
	if (val > 0x0f)
		return -EINVAL;
	attr = xring_k4_ufs_fbo_exe_level_attr(c->is_ufs31);
	rc = xr_fbo_pm_get(c->hba);
	if (rc < 0)
		return rc;
	rc = ufshcd_query_attr_retry(c->hba, UPIU_QUERY_OPCODE_WRITE_ATTR,
				     (enum attr_idn)attr, 0, 0, &val);
	pm_runtime_put_sync(c->hba->dev);
	if (!rc)
		c->exe_threshold = val;
	return rc ? rc : (ssize_t)n;
}

static ssize_t fbo_show_fbo_wholefile_enable(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->wholefile_enable); }
static ssize_t fbo_store_fbo_wholefile_enable(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	bool v;
	int rc = kstrtobool(b, &v);

	if (rc)
		return rc;
	c->wholefile_enable = v ? 1 : 0;
	return (ssize_t)n;
}

static ssize_t fbo_show_fbo2_linear_mapping_start(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "0x%llx\n", c->linear_map_start); }

static ssize_t fbo_show_fbo2_linear_mapping_end(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "0x%llx\n", c->linear_map_end); }

static ssize_t fbo_show_fbo2_linear_map_state(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->linear_map_state); }

static ssize_t fbo_show_debug(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->debug ? 1U : 0U); }
static ssize_t fbo_store_debug(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	bool v;
	int rc = kstrtobool(b, &v);

	if (rc)
		return rc;
	c->debug = v;
	return (ssize_t)n;
}

static ssize_t fbo_show_block_suspend(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->block_suspend ? 1U : 0U); }
static ssize_t fbo_store_block_suspend(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	bool v;
	int rc = kstrtobool(b, &v);

	if (rc)
		return rc;
	if (v && !c->block_suspend) {
		rc = xr_fbo_pm_get(c->hba);
		if (rc < 0)
			return rc;
		c->block_suspend = true;
	} else if (!v && c->block_suspend) {
		pm_runtime_put_sync(c->hba->dev);
		c->block_suspend = false;
	}
	return (ssize_t)n;
}

static ssize_t fbo_show_auto_hibern8_enable(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->auto_hibern8_enable ? 1U : 0U); }
static ssize_t fbo_store_auto_hibern8_enable(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	bool v;
	int rc = kstrtobool(b, &v);

	if (rc)
		return rc;
	xr_fbo_auto_hibern8_apply(c, v);
	return (ssize_t)n;
}

static ssize_t fbo_show_auto_hibern8_ctrl(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->auto_hibern8_ctrl_blocked ? 0U : 1U); }
static ssize_t fbo_store_auto_hibern8_ctrl(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	bool v;
	int rc = kstrtobool(b, &v);

	if (rc)
		return rc;
	if (v) {
		c->auto_hibern8_ctrl_blocked = false;
		xr_fbo_auto_hibern8_apply(c, true);
	} else {
		c->auto_hibern8_ctrl_blocked = true;
	}
	return (ssize_t)n;
}

static ssize_t fbo_show_hibern8_ctrl(struct xr_ufs_fbo_ctx *c, char *b)
{ return sysfs_emit(b, "%u\n", c->hibern8_ctrl_blocked ? 0U : 1U); }
static ssize_t fbo_store_hibern8_ctrl(struct xr_ufs_fbo_ctx *c, const char *b, size_t n)
{
	bool v;
	int rc = kstrtobool(b, &v);

	if (rc)
		return rc;
	rc = xr_fbo_hibern8_enable_set(c, v);
	if (rc)
		return rc;
	c->hibern8_ctrl_blocked = !v;
	return (ssize_t)n;
}

FBO_ATTR_RO(fbo_rec_lrs);
FBO_ATTR_RO(fbo_max_lrs);
FBO_ATTR_RO(fbo_min_lrs);
FBO_ATTR_RO(fbo_max_lrc);
FBO_ATTR_RO(fbo_lra);
FBO_ATTR_RO(fbo_prog_state);
FBO_ATTR_RO(fbo_get_lr_frag_level);
FBO_ATTR_RO(fbo_support);
FBO_ATTR_RO(fbo_version);
FBO_ATTR_RO(fbs_flc_ops);
FBO_ATTR_RO(fbs_defrag_ops);
FBO_ATTR_WO(fbs_flc_enable);
FBO_ATTR_WO(fbs_defrag_enable);
FBO_ATTR_RO(is_ufs31);
FBO_ATTR_WO(fbo_app_preload);
FBO_ATTR_WO(fbo_operation_control);
FBO_ATTR_WO(fbo_send_lr_list);
FBO_ATTR_RW(fbo_exe_threshold);
FBO_ATTR_RW(fbo_wholefile_enable);
FBO_ATTR_RW(fbo_err_cnt);
FBO_ATTR_RW(fbo_retry_cnt);
FBO_ATTR_RO(fbo2_linear_mapping_start);
FBO_ATTR_RO(fbo2_linear_mapping_end);
FBO_ATTR_RO(fbo2_linear_map_state);
FBO_ATTR_RW(debug);
FBO_ATTR_RW(block_suspend);
FBO_ATTR_RW(auto_hibern8_enable);
FBO_ATTR_RW(auto_hibern8_ctrl);
FBO_ATTR_RW(hibern8_ctrl);

static struct attribute *xr_fbo_attrs[] = {
	&fbo_attr_fbo_rec_lrs.attr,
	&fbo_attr_fbo_max_lrs.attr,
	&fbo_attr_fbo_min_lrs.attr,
	&fbo_attr_fbo_max_lrc.attr,
	&fbo_attr_fbo_lra.attr,
	&fbo_attr_fbo_prog_state.attr,
	&fbo_attr_fbo_get_lr_frag_level.attr,
	&fbo_attr_fbo_support.attr,
	&fbo_attr_fbo_version.attr,
	&fbo_attr_fbs_flc_ops.attr,
	&fbo_attr_fbs_defrag_ops.attr,
	&fbo_attr_fbs_flc_enable.attr,
	&fbo_attr_fbs_defrag_enable.attr,
	&fbo_attr_is_ufs31.attr,
	&fbo_attr_fbo_app_preload.attr,
	&fbo_attr_fbo_operation_control.attr,
	&fbo_attr_fbo_send_lr_list.attr,
	&fbo_attr_fbo_exe_threshold.attr,
	&fbo_attr_fbo_wholefile_enable.attr,
	&fbo_attr_fbo_err_cnt.attr,
	&fbo_attr_fbo_retry_cnt.attr,
	&fbo_attr_fbo2_linear_mapping_start.attr,
	&fbo_attr_fbo2_linear_mapping_end.attr,
	&fbo_attr_fbo2_linear_map_state.attr,
	&fbo_attr_debug.attr,
	&fbo_attr_block_suspend.attr,
	&fbo_attr_auto_hibern8_enable.attr,
	&fbo_attr_auto_hibern8_ctrl.attr,
	&fbo_attr_hibern8_ctrl.attr,
	NULL,
};
ATTRIBUTE_GROUPS(xr_fbo);

static ssize_t xr_fbo_attr_show(struct kobject *kobj, struct attribute *attr, char *buf)
{
	struct xr_ufs_fbo_ctx *ctx = kobj_to_fbo(kobj);
	struct xr_fbo_sysfs_entry *entry = attr_to_fbo(attr);
	ssize_t ret;

	if (!entry->show)
		return -EIO;
	mutex_lock(&ctx->lock);
	xr_fbo_try_probe_locked(ctx);
	ret = entry->show(ctx, buf);
	mutex_unlock(&ctx->lock);
	return ret;
}

static ssize_t xr_fbo_attr_store(struct kobject *kobj, struct attribute *attr,
				 const char *buf, size_t count)
{
	struct xr_ufs_fbo_ctx *ctx = kobj_to_fbo(kobj);
	struct xr_fbo_sysfs_entry *entry = attr_to_fbo(attr);
	ssize_t ret;

	if (!entry->store)
		return -EIO;
	mutex_lock(&ctx->lock);
	xr_fbo_try_probe_locked(ctx);
	ret = entry->store(ctx, buf, count);
	mutex_unlock(&ctx->lock);
	return ret;
}

static void xr_fbo_kobj_release(struct kobject *kobj)
{
	struct xr_ufs_fbo_ctx *ctx = kobj_to_fbo(kobj);

	mutex_destroy(&ctx->lock);
	kfree(ctx);
}

static const struct sysfs_ops xr_fbo_sysfs_ops = {
	.show = xr_fbo_attr_show,
	.store = xr_fbo_attr_store,
};

static const struct kobj_type xr_fbo_ktype = {
	.sysfs_ops = &xr_fbo_sysfs_ops,
	.release = xr_fbo_kobj_release,
	.default_groups = xr_fbo_groups,
};

int ufs_xring_fbo_init(struct ufs_hba *hba)
{
	struct xr_ufs_fbo_ctx *ctx;
	int rc;

	if (!hba || !hba->dev)
		return -EINVAL;

	mutex_lock(&g_xr_fbo_global_lock);
	if (g_xr_fbo_ctx) {
		mutex_unlock(&g_xr_fbo_global_lock);
		return -EBUSY;
	}
	mutex_unlock(&g_xr_fbo_global_lock);

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ctx->hba = hba;
	ctx->vendor_id = XRING_K4_UFS_VENDOR_UNKNOWN;
	mutex_init(&ctx->lock);

	/*
	 * ufshcd_pltfrm_init() schedules ufshcd_async_scan() asynchronously;
	 * only query descriptors now if the WLUN and device info are already
	 * populated, otherwise xr_fbo_try_probe_locked() runs lazily on first
	 * sysfs access after scan completes.
	 */
	mutex_lock(&ctx->lock);
	xr_fbo_try_probe_locked(ctx);
	mutex_unlock(&ctx->lock);

	rc = kobject_init_and_add(&ctx->kobj, &xr_fbo_ktype, &hba->dev->kobj,
				  "ufsfbo");
	if (rc) {
		kobject_put(&ctx->kobj);
		return rc;
	}
	kobject_uevent(&ctx->kobj, KOBJ_ADD);
	ctx->sysfs_created = true;

	mutex_lock(&g_xr_fbo_global_lock);
	if (g_xr_fbo_ctx) {
		mutex_unlock(&g_xr_fbo_global_lock);
		kobject_uevent(&ctx->kobj, KOBJ_REMOVE);
		kobject_del(&ctx->kobj);
		kobject_put(&ctx->kobj);
		return -EBUSY;
	}
	g_xr_ufs_hba = hba;
	g_xr_fbo_ctx = ctx;
	mutex_unlock(&g_xr_fbo_global_lock);
	return 0;
}

void ufs_xring_fbo_remove(struct ufs_hba *hba)
{
	struct xr_ufs_fbo_ctx *ctx;

	mutex_lock(&g_xr_fbo_global_lock);
	ctx = g_xr_fbo_ctx;
	if (!ctx || (hba && ctx->hba != hba)) {
		mutex_unlock(&g_xr_fbo_global_lock);
		return;
	}
	g_xr_fbo_ctx = NULL;
	g_xr_ufs_hba = NULL;
	mutex_unlock(&g_xr_fbo_global_lock);

	/* Drain active sysfs callers before releasing runtime PM hold */
	if (ctx->sysfs_created) {
		kobject_uevent(&ctx->kobj, KOBJ_REMOVE);
		kobject_del(&ctx->kobj);
		ctx->sysfs_created = false;
	}

	mutex_lock(&ctx->lock);
	if (ctx->block_suspend && ctx->hba && ctx->hba->dev) {
		pm_runtime_put_sync(ctx->hba->dev);
		ctx->block_suspend = false;
	}
	mutex_unlock(&ctx->lock);

	kobject_put(&ctx->kobj);
}

/* ---- Companion module exports (mi_memory.ko / ufs_ffu.ko) ---- */
struct ufs_hba *get_ufs_data(void)
{
	return g_xr_ufs_hba;
}
EXPORT_SYMBOL(get_ufs_data);

int mi_ufshcd_query_descriptor_retry(struct ufs_hba *hba,
				     enum query_opcode opcode,
				     enum desc_idn idn, u8 index,
				     u8 selector, u8 *desc_buf, int *buf_len)
{
	if (!hba || !desc_buf || !buf_len)
		return -EINVAL;
	return ufshcd_query_descriptor_retry(hba, opcode, idn, index,
					     selector, desc_buf, buf_len);
}
EXPORT_SYMBOL_GPL(mi_ufshcd_query_descriptor_retry);

int mi_ufshcd_read_desc_param(struct ufs_hba *hba, enum desc_idn desc_id,
			      int desc_index, u8 param_offset,
			      u8 *param_read_buf, u8 param_size)
{
	if (!hba || !param_read_buf)
		return -EINVAL;
	return ufshcd_read_desc_param(hba, desc_id, desc_index, param_offset,
				      param_read_buf, param_size);
}
EXPORT_SYMBOL_GPL(mi_ufshcd_read_desc_param);

int mi_scsi_execute_cmd(struct scsi_device *sdev, const unsigned char *cmd,
			blk_opf_t opf, void *buffer, unsigned int bufflen,
			int timeout, int retries,
			const struct scsi_exec_args *args)
{
	if (!sdev || !cmd)
		return -EINVAL;
	if (args && args->sense && args->sense_len != SCSI_SENSE_BUFFERSIZE)
		return -EINVAL;
	return scsi_execute_cmd(sdev, cmd, opf, buffer, bufflen,
				timeout, retries, args);
}
EXPORT_SYMBOL(mi_scsi_execute_cmd);

const char *scsi_opcode_to_str(u8 opcode)
{
	switch (opcode) {
	case 0x00: return "TEST_UNIT_READY";
	case 0x03: return "REQUEST_SENSE";
	case 0x12: return "INQUIRY";
	case 0x1b: return "START_STOP";
	case 0x25: return "READ_CAPACITY";
	case 0x28: return "READ_10";
	case 0x2a: return "WRITE_10";
	case 0x35: return "SYNCHRONIZE_CACHE";
	case 0x3b: return "WRITE_BUFFER";
	case 0x3c: return "READ_BUFFER";
	case 0x42: return "UNMAP";
	case 0x88: return "READ_16";
	case 0x8a: return "WRITE_16";
	case 0x9e: return "SERVICE_ACTION_IN_16";
	case 0xa0: return "REPORT_LUNS";
	case 0xa2: return "SECURITY_PROTOCOL_IN";
	case 0xb5: return "SECURITY_PROTOCOL_OUT";
	default:   return "UNKNOWN";
	}
}
EXPORT_SYMBOL(scsi_opcode_to_str);

static int xr_ufs_rw_partition(struct scsi_device *sdev, void *buf, uint32_t lba,
			       uint32_t cnt, bool is_write)
{
	struct Scsi_Host *shost;
	struct ufs_hba *hba;
	u8 cdb[10] = { 0 };
	struct scsi_sense_hdr sshdr = { 0 };
	const struct scsi_exec_args exec_args = {
		.sshdr = &sshdr,
	};
	unsigned long flags;
	unsigned int sector_sz;
	u64 total_bytes;
	int rc;

	if (!sdev || !sdev->host || !buf || !cnt || cnt > 0xFFFFU)
		return -EINVAL;
	shost = sdev->host;
	hba = shost_priv(shost);
	if (!hba || !hba->dev)
		return -ENODEV;

	spin_lock_irqsave(shost->host_lock, flags);
	rc = scsi_device_get(sdev);
	if (!rc && (sdev->sdev_state == SDEV_OFFLINE ||
		    sdev->sdev_state == SDEV_CANCEL ||
		    sdev->sdev_state == SDEV_DEL)) {
		spin_unlock_irqrestore(shost->host_lock, flags);
		scsi_device_put(sdev);
		return -ENODEV;
	}
	spin_unlock_irqrestore(shost->host_lock, flags);
	if (rc)
		return rc;

	sector_sz = sdev->sector_size ? sdev->sector_size : 4096U;
	total_bytes = (u64)cnt * (u64)sector_sz;
	if (total_bytes > UINT_MAX) {
		scsi_device_put(sdev);
		return -EOVERFLOW;
	}

	cdb[0] = is_write ? 0x2a : 0x28;
	xring_k4_put_be32(&cdb[2], lba);
	cdb[7] = (u8)((cnt >> 8) & 0xff);
	cdb[8] = (u8)(cnt & 0xff);

	pm_runtime_get_sync(hba->dev);
	rc = mi_scsi_execute_cmd(sdev, cdb,
				 is_write ? REQ_OP_DRV_OUT : REQ_OP_DRV_IN,
				 buf, (unsigned int)total_bytes,
				 msecs_to_jiffies(XR_UFS_FBO_SCSI_TIMEOUT_MS),
				 XR_UFS_FBO_SCSI_RETRIES, &exec_args);
	pm_runtime_put_sync(hba->dev);
	scsi_device_put(sdev);
	return rc ? -EIO : 0;
}

int ufs_scsi_read_partition(struct scsi_device *sdev, void *buf, uint32_t lba, uint32_t cnt)
{
	return xr_ufs_rw_partition(sdev, buf, lba, cnt, false);
}
EXPORT_SYMBOL(ufs_scsi_read_partition);

int ufs_scsi_write_partition(struct scsi_device *sdev, void *buf, uint32_t lba, uint32_t cnt)
{
	return xr_ufs_rw_partition(sdev, buf, lba, cnt, true);
}
EXPORT_SYMBOL(ufs_scsi_write_partition);
