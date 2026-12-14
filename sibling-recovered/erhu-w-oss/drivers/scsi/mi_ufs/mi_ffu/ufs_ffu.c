// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2019 Xiaomi Ltd.
 *
 * Author:
 *    Shane Gao  <gaoshan3@xiaomi.com>
 *    Venco Du   <duwenchao@xiaomi.com>
 *
 * Pure GPL UFS Field Firmware Update (FFU) driver for Linux 6.18.
 * Zero proprietary flash firmware blobs are embedded; firmware images must be
 * provided externally via the GPT "ffu" partition header or on-demand via
 * firmware_request_nowarn() (module parameters). Otherwise Fail-Closed -ENOENT.
 */
#include <linux/blk-mq.h>
#include <linux/blkdev.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/overflow.h>
#include <linux/printk.h>
#include <linux/rcupdate.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/workqueue.h>
#include <linux/xarray.h>
#include <scsi/scsi_cmnd.h>
#include <scsi/scsi_device.h>
#include <scsi/scsi_host.h>
#include <scsi/scsi_proto.h>
#include <ufs/ufshcd.h>

#include "sd.h"
#include "ufs_ffu.h"

/* Companion exports provided by xr_ufs.ko (OS4.0.5.0 exact ABI). */
extern int mi_scsi_execute_cmd(struct scsi_device *sdev,
			       const unsigned char *cmd,
			       blk_opf_t opf, void *buffer,
			       unsigned int bufflen, int timeout, int retries,
			       const struct scsi_exec_args *args);
extern int ufs_scsi_read_partition(struct scsi_device *sdev, void *buf,
				   u32 lba, u32 cnt);
extern int ufs_scsi_write_partition(struct scsi_device *sdev, void *buf,
				    u32 lba, u32 cnt);

/* Optional external request_firmware() path (disabled by default). */
static char *fw_file = "";
module_param(fw_file, charp, 0400);
MODULE_PARM_DESC(fw_file, "Optional external UFS FFU firmware filename");

static char *fw_vendor = "";
module_param(fw_vendor, charp, 0400);
MODULE_PARM_DESC(fw_vendor, "Expected UFS vendor ID for external fw_file");

static char *fw_product = "";
module_param(fw_product, charp, 0400);
MODULE_PARM_DESC(fw_product, "Expected UFS product ID for external fw_file");

static char *fw_rev_from = "";
module_param(fw_rev_from, charp, 0400);
MODULE_PARM_DESC(fw_rev_from, "Expected current UFS rev for external fw_file");

static char *fw_rev_to = "";
module_param(fw_rev_to, charp, 0400);
MODULE_PARM_DESC(fw_rev_to, "Expected target UFS rev for external fw_file");

/* Empty built-in checklist: zero closed-source firmware blobs embedded. */
#define FFU_BUILTIN_COUNT	0U

static struct ffu_data *p_ffudata;
static partinfo part_info;

static u32 ffu_crc32(const u8 *p, u32 len)
{
	u32 crc = 0U;
	u32 i;

	for (i = 0U; i < len; i++) {
		int bit;

		crc ^= p[i];
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
	}
	return crc;
}

static bool ffu_range_valid(u64 lba, u64 block_count)
{
	if (lba < part_info.part_start)
		return false;
	if (block_count > part_info.part_size)
		return false;
	if ((lba - part_info.part_start) > (part_info.part_size - block_count))
		return false;
	if (lba > U32_MAX || block_count > U32_MAX ||
	    (lba + block_count) > U32_MAX)
		return false;
	return true;
}

static int ufs_write_blocks(struct scsi_device *sdev, void *buf,
			    u64 lba, u32 buf_size)
{
	u8 *cursor = buf;
	u32 block_count;

	if (!sdev || !buf || (buf_size % PART_BLOCK_SIZE) != 0U)
		return -EINVAL;

	block_count = buf_size / PART_BLOCK_SIZE;
	if (!ffu_range_valid(lba, block_count))
		return -EINVAL;

	while (block_count > 0U) {
		u32 chunk = min_t(u32, block_count, UFS_MAX_BLOCK_TRANSFERS);
		int rc = ufs_scsi_write_partition(sdev, cursor, (u32)lba, chunk);

		if (rc != 0) {
			pr_err("[ufs_ffu] write partition error %d\n", rc);
			return rc;
		}
		lba += chunk;
		block_count -= chunk;
		cursor += (size_t)chunk * PART_BLOCK_SIZE;
	}
	return 0;
}

static int ufs_read_blocks(struct scsi_device *sdev, void *buf,
			   u64 lba, u32 buf_size)
{
	u8 *cursor = buf;
	u8 *bounce;
	u32 block_count;
	u32 bounce_blocks;
	int rc = 0;

	if (!sdev || !buf || buf_size == 0U ||
	    (buf_size % PART_BLOCK_SIZE) != 0U)
		return -EINVAL;

	block_count = buf_size / PART_BLOCK_SIZE;
	if (!ffu_range_valid(lba, block_count))
		return -EINVAL;

	/*
	 * Always issue SCSI READ_10 into a DMA-safe kmalloc bounce buffer
	 * (<= 512 KiB) so callers may back large images (up to 16 MiB) with
	 * kvzalloc() without exceeding 4 MiB KMALLOC_MAX_SIZE.
	 */
	bounce_blocks = min_t(u32, block_count, UFS_MAX_BLOCK_TRANSFERS);
	bounce = kzalloc((size_t)bounce_blocks * PART_BLOCK_SIZE, GFP_KERNEL);
	if (!bounce)
		return -ENOMEM;

	while (block_count > 0U) {
		u32 chunk = min_t(u32, block_count, bounce_blocks);
		size_t chunk_bytes = (size_t)chunk * PART_BLOCK_SIZE;

		rc = ufs_scsi_read_partition(sdev, bounce, (u32)lba, chunk);
		if (rc != 0) {
			pr_err("[ufs_ffu] read partition error %d\n", rc);
			break;
		}
		memcpy(cursor, bounce, chunk_bytes);
		lba += chunk;
		block_count -= chunk;
		cursor += chunk_bytes;
	}

	kfree(bounce);
	return rc;
}

static void ffu_sanitize_entry(struct fw_update_checklist *entry)
{
	entry->vendor_id[INQURIY_VENDOR_ID_SIZE] = '\0';
	entry->product_id[INQURIY_PRODUCT_ID_SIZE] = '\0';
	entry->product_rev_from[INQURIY_FW_VERSION_SIZE] = '\0';
	entry->product_rev_to[INQURIY_FW_VERSION_SIZE] = '\0';
}

static bool ffu_field_matches(const u8 *inq_field, size_t inq_cap,
			      const u8 *pat_field, size_t pat_cap)
{
	size_t pat_len = strnlen((const char *)pat_field, pat_cap);

	if (pat_len == 0 || pat_len > inq_cap)
		return false;
	return strncmp((const char *)inq_field, (const char *)pat_field,
		       pat_len) == 0;
}

static int check_fw_version(const struct fw_update_checklist *fw_info,
			    const struct ffu_inquiry *stdinq)
{
	if (!ffu_field_matches(stdinq->vendor_id, INQURIY_VENDOR_ID_SIZE,
			       fw_info->vendor_id, INQURIY_VENDOR_ID_SIZE)) {
		pr_notice("[ufs_ffu] check fw vendor_id not matching %s\n",
			  (const char *)fw_info->vendor_id);
		return 1;
	}
	if (!ffu_field_matches(stdinq->product_id, INQURIY_PRODUCT_ID_SIZE,
			       fw_info->product_id, INQURIY_PRODUCT_ID_SIZE)) {
		pr_notice("[ufs_ffu] check fw product_id not matching %s\n",
			  (const char *)fw_info->product_id);
		return 2;
	}
	if (ffu_field_matches(stdinq->product_rev, INQURIY_FW_VERSION_SIZE,
			      fw_info->product_rev_to,
			      INQURIY_FW_VERSION_SIZE)) {
		pr_notice("[ufs_ffu] check fw product_rev_to not matching %s\n",
			  (const char *)fw_info->product_rev_to);
		return 3;
	}
	return 0;
}

static void ffu_free_checklist(struct fw_update_checklist *list, int count)
{
	int i;

	if (!list)
		return;
	for (i = 0; i < count; i++) {
		if (list[i].fw_addr)
			kvfree((void *)(uintptr_t)list[i].fw_addr);
	}
	kfree(list);
}

static int get_fw_update_checklist(struct scsi_device *sdev,
				   struct fw_update_checklist **need_update,
				   const struct ffu_inquiry *stdinq)
{
	struct fw_update_checklist *entries = NULL;
	device_struct part_head;
	u8 *buf;
	bool already_newest = false;
	int count = 0;
	int rc;
	u32 i;

	*need_update = NULL;

	buf = kzalloc(PART_BLOCK_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	rc = ufs_read_blocks(sdev, buf, part_info.part_start, PART_BLOCK_SIZE);
	if (rc) {
		pr_err("[ufs_ffu] get partion info error %d\n", rc);
		kfree(buf);
		return -ENOENT;
	}

	memcpy(&part_head, buf, sizeof(part_head));
	part_head.ffu_flag[INQURIY_FW_VERSION_SIZE] = '\0';
	if (memcmp(part_head.ffu_flag, FFU_FLAG, sizeof(FFU_FLAG)) != 0) {
		pr_err("[ufs_ffu] ufs_flag is not FFU %s\n",
		       part_head.ffu_flag);
		kfree(buf);
		return -ENOENT;
	}

	pr_notice("[ufs_ffu] ffu_count is %u\n", part_head.ffu_count);
	if (part_head.ffu_count == 0U) {
		kfree(buf);
		return -ENOENT;
	}
	if (part_head.ffu_count > FFU_MAX_PART_ENTRIES) {
		pr_err("[ufs_ffu] invalid ffu_count %u (max %u)\n",
		       part_head.ffu_count, FFU_MAX_PART_ENTRIES);
		kfree(buf);
		return -EINVAL;
	}

	entries = kcalloc(part_head.ffu_count, sizeof(*entries), GFP_KERNEL);
	if (!entries) {
		kfree(buf);
		return -ENOMEM;
	}

	for (i = 0U; i < part_head.ffu_count; i++) {
		size_t slot_off = FFU_BIN_HEAD_INFO +
				  (size_t)i * FFU_BIN_HEAD_INFO;
		size_t crc_off;
		struct fw_update_checklist fw_info;
		u32 expected_crc = 0U;
		u32 actual_crc;
		u64 offset_blocks;
		u64 fw_lba;
		u32 aligned_size;
		u8 *fw;

		if (slot_off > PART_BLOCK_SIZE - sizeof(fw_info) - sizeof(expected_crc))
			break;
		crc_off = slot_off + sizeof(fw_info);

		memcpy(&fw_info, &buf[slot_off], sizeof(fw_info));
		memcpy(&expected_crc, &buf[crc_off], sizeof(expected_crc));
		ffu_sanitize_entry(&fw_info);

		pr_notice("[ufs_ffu] get info from partition crc 0x%x addr 0x%llx size 0x%x\n",
			  expected_crc, fw_info.fw_addr, fw_info.fw_size);

		if (fw_info.fw_addr == 0ULL ||
		    (fw_info.fw_addr % PART_BLOCK_SIZE) != 0ULL) {
			pr_notice("[ufs_ffu] ffu bin is not 4K align 0x%llx\n",
				  fw_info.fw_addr);
			continue;
		}
		if (fw_info.fw_size == 0U || fw_info.fw_size > FFU_MAX_FW_SIZE) {
			pr_err("[ufs_ffu] invalid fw_size 0x%x\n",
			       fw_info.fw_size);
			continue;
		}

		rc = check_fw_version(&fw_info, stdinq);
		if (rc == 3) {
			already_newest = true;
			continue;
		}
		if (rc != 0)
			continue;

		offset_blocks = fw_info.fw_addr / PART_BLOCK_SIZE;
		aligned_size = ALIGN(fw_info.fw_size, PART_BLOCK_SIZE);
		if (check_add_overflow(part_info.part_start, offset_blocks, &fw_lba) ||
		    !ffu_range_valid(fw_lba, aligned_size / PART_BLOCK_SIZE)) {
			pr_err("[ufs_ffu] fw range out of partition bounds\n");
			continue;
		}

		fw = kvzalloc(aligned_size, GFP_KERNEL);
		if (!fw) {
			ffu_free_checklist(entries, count);
			kfree(buf);
			return -ENOMEM;
		}

		rc = ufs_read_blocks(sdev, fw, fw_lba, aligned_size);
		if (rc) {
			pr_err("[ufs_ffu] get fw bin info error %d\n", rc);
			kvfree(fw);
			continue;
		}

		actual_crc = ffu_crc32(fw, fw_info.fw_size);
		if (expected_crc != actual_crc) {
			pr_notice("[ufs_ffu] crc error 0x%x diff 0x%x\n",
				  expected_crc, actual_crc);
			kvfree(fw);
			continue;
		}

		if (count < 0 || (u32)count >= part_head.ffu_count) {
			kvfree(fw);
			break;
		}
		fw_info.fw_addr = (u64)(uintptr_t)fw;
		entries[count++] = fw_info;
	}

	kfree(buf);
	if (count == 0) {
		kfree(entries);
		return already_newest ? 0 : -ENOENT;
	}

	*need_update = entries;
	return count;
}

static int ufs_scsi_write_buf(struct scsi_device *sdev, u8 *buf,
			      u8 mode, u8 buf_id, u32 offset, u32 len)
{
	struct ufs_hba *hba;
	unsigned char cdb[10] = { 0 };
	struct scsi_sense_hdr sshdr = { 0 };
	struct scsi_exec_args exec_args = {
		.sshdr = &sshdr,
		.req_flags = BLK_MQ_REQ_PM,
	};
	unsigned long flags;
	int ret;

	if (!sdev || !sdev->host || !buf || len == 0U || len > 0xffffffU ||
	    offset > 0xffffffU)
		return -EINVAL;

	hba = shost_priv(sdev->host);
	if (!hba || !hba->host)
		return -ENODEV;

	spin_lock_irqsave(hba->host->host_lock, flags);
	ret = scsi_device_get(sdev);
	if (!ret && !scsi_device_online(sdev)) {
		ret = -ENODEV;
		scsi_device_put(sdev);
		pr_err("get device fail\n");
	}
	spin_unlock_irqrestore(hba->host->host_lock, flags);

	if (ret)
		return ret;

	hba->host->eh_noresume = 1;

	cdb[0] = WRITE_BUFFER;
	cdb[1] = mode;
	cdb[2] = buf_id;
	cdb[3] = (offset >> 16) & 0xffU;
	cdb[4] = (offset >> 8) & 0xffU;
	cdb[5] = offset & 0xffU;
	cdb[6] = (len >> 16) & 0xffU;
	cdb[7] = (len >> 8) & 0xffU;
	cdb[8] = len & 0xffU;
	cdb[9] = 0;

	ret = mi_scsi_execute_cmd(sdev, cdb, REQ_OP_DRV_OUT, buf, len,
				  msecs_to_jiffies(15000), 0, &exec_args);
	if (ret)
		sdev_printk(KERN_ERR, sdev,
			    "WRITE BUFFER failed for firmware upgrade %d\n",
			    ret);

	sdev_printk(KERN_ERR, sdev,
		    "sense key:0x%x; asc:0x%x; ascq:0x%x\n",
		    (int)sshdr.sense_key, (int)sshdr.asc, (int)sshdr.ascq);

	hba->host->eh_noresume = 0;
	scsi_device_put(sdev);
	return ret;
}

static int ufs_fw_update_write(struct scsi_device *sdev, u32 size,
			       const u8 *buf)
{
	u8 *bounce;
	u32 bounce_sz;
	u32 offset = 0U;
	int rc = 0;

	if (!sdev || !buf || size == 0U || size > FFU_MAX_FW_SIZE)
		return -EINVAL;

	/*
	 * Use a single <= 512 KiB DMA-safe kmalloc bounce buffer so images in
	 * (4 MiB, 16 MiB] (or vmalloc firmware buffers) never hit KMALLOC_MAX_SIZE.
	 */
	bounce_sz = min_t(u32, size, FFU_WRITE_BUF_CHUNK);
	bounce = kzalloc(bounce_sz, GFP_KERNEL);
	if (!bounce)
		return -ENOMEM;

	pr_info("fw total size: %u\n", size);

	while (offset < size) {
		u32 chunk = min_t(u32, size - offset, bounce_sz);

		memcpy(bounce, buf + offset, chunk);
		pr_info("ffu offset:%u, size:%u\n", offset, chunk);
		rc = ufs_scsi_write_buf(sdev, bounce,
					FFU_WRITE_BUF_MODE_DM_OFFSET, 0x00U,
					offset, chunk);
		if (rc)
			break;
		offset += chunk;
	}

	kfree(bounce);
	return rc;
}

static int check_ffu_parition_fw_error(struct scsi_device *sdev,
				       unsigned int index)
{
	void *buf;
	int rc;

	if (index < FFU_BUILTIN_COUNT)
		return 0;

	buf = kzalloc(PART_BLOCK_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	rc = ufs_write_blocks(sdev, buf, part_info.part_start, PART_BLOCK_SIZE);
	if (rc)
		pr_err("[ufs_ffu] write partion info error %d\n", rc);

	kfree(buf);
	return rc;
}

static int try_external_request_firmware(struct ffu_data *ffudata,
					 const struct ffu_inquiry *stdinq)
{
	const struct firmware *fw = NULL;
	int ret;

	if (!fw_file || !fw_file[0])
		return -ENOENT;
	if (!fw_vendor || !fw_vendor[0] || !fw_product || !fw_product[0] ||
	    !fw_rev_from || !fw_rev_from[0] || !fw_rev_to || !fw_rev_to[0])
		return -EINVAL;

	if (!ffu_field_matches(stdinq->vendor_id, INQURIY_VENDOR_ID_SIZE,
			       (const u8 *)fw_vendor, INQURIY_VENDOR_ID_SIZE) ||
	    !ffu_field_matches(stdinq->product_id, INQURIY_PRODUCT_ID_SIZE,
			       (const u8 *)fw_product, INQURIY_PRODUCT_ID_SIZE))
		return -ENOENT;

	if (ffu_field_matches(stdinq->product_rev, INQURIY_FW_VERSION_SIZE,
			      (const u8 *)fw_rev_to, INQURIY_FW_VERSION_SIZE)) {
		pr_notice("ufs_ffu firmware is already the newest now\n");
		return 0;
	}

	if (!ffu_field_matches(stdinq->product_rev, INQURIY_FW_VERSION_SIZE,
			       (const u8 *)fw_rev_from,
			       INQURIY_FW_VERSION_SIZE))
		return -ENOENT;

	ret = firmware_request_nowarn(&fw, fw_file,
				      &ffudata->sdev->sdev_gendev);
	if (ret || !fw)
		return -ENOENT;

	if (fw->size == 0 || fw->size > FFU_MAX_FW_SIZE) {
		release_firmware(fw);
		return -EINVAL;
	}

	ret = ufs_fw_update_write(ffudata->sdev, (u32)fw->size, fw->data);
	release_firmware(fw);
	if (ret == 0) {
		pr_notice("write buffer success\n");
		msleep(20);
		emergency_restart();
	} else {
		pr_err("ufs ffu failed, do not reboot to avoid endless reboot\n");
	}
	return ret;
}

static bool get_ffu_partition_info(struct ffu_data *ffudata)
{
	struct scsi_device *sdev = ffudata->sdev;
	struct scsi_disk *sdkp;
	struct block_device *part1;
	struct block_device *part;
	unsigned long idx;
	unsigned int retry;
	long found_part = -1L;

	if (!sdev || !sdev->sdev_gendev.driver_data) {
		pr_err("[ufs_ffu] scsi disk is null\n");
		return false;
	}

	sdkp = dev_get_drvdata(&sdev->sdev_gendev);
	if (!sdkp || !sdkp->disk) {
		pr_err("[ufs_ffu] gendisk is null\n");
		return false;
	}

	ffudata->part_info_part_name = sdkp->disk->disk_name;

	pr_notice("[ufs_ffu] check partation info\n");
	for (retry = 0U; retry < FFU_PART_META_RETRIES; retry++) {
		bool has_meta;

		rcu_read_lock();
		part1 = xa_load(&sdkp->disk->part_tbl, 1);
		has_meta = part1 && part1->bd_meta_info;
		rcu_read_unlock();
		if (has_meta)
			break;
		if (!part1) {
			pr_err("[ufs_ffu] device is null\n");
			return false;
		}
		msleep(FFU_PART_META_DELAY_MS);
	}

	rcu_read_lock();
	part1 = xa_load(&sdkp->disk->part_tbl, 1);
	if (!part1 || !part1->bd_meta_info) {
		rcu_read_unlock();
		return false;
	}

	xa_for_each(&sdkp->disk->part_tbl, idx, part) {
		if (!part || !part->bd_meta_info)
			continue;
		if (strcmp((const char *)part->bd_meta_info->volname,
			   FFU_PART_VOLNAME) == 0) {
			found_part = (long)idx;
			part_info.part_start =
				(u64)part->bd_start_sect /
				PART_SECTORS_PER_BLOCK;
			part_info.part_size =
				(u64)bdev_nr_sectors(part) /
				PART_SECTORS_PER_BLOCK;
			break;
		}
	}
	rcu_read_unlock();

	if (found_part < 0L)
		return false;

	ffudata->part_info_part_number = (int)found_part;

	pr_warn("[ufs_ffu] partion: %s start %llu(block) size %llu(block)\n",
		ffudata->part_info_part_name, part_info.part_start,
		part_info.part_size);

	return part_info.part_size > 0ULL;
}

static int start_ffu(struct ffu_data *ffudata)
{
	struct ffu_inquiry stdinq = { 0 };
	struct fw_update_checklist *need_update = NULL;
	struct ufs_hba *hba;
	const u8 *inq;
	int checklist_cnt;
	int i;
	int ret = -ENOENT;

	if (!ffudata || !ffudata->sdev || !ffudata->sdev->host)
		return -ENODEV;

	hba = shost_priv(ffudata->sdev->host);
	if (!hba || !hba->ufs_device_wlun || !hba->ufs_device_wlun->inquiry ||
	    hba->ufs_device_wlun->inquiry_len < UFS_STD_INQUIRY_MIN_LEN)
		return -ENODEV;

	inq = hba->ufs_device_wlun->inquiry + 8;
	memcpy(stdinq.vendor_id, inq, INQURIY_VENDOR_ID_SIZE);
	inq += INQURIY_VENDOR_ID_SIZE;
	memcpy(stdinq.product_id, inq, INQURIY_PRODUCT_ID_SIZE);
	inq += INQURIY_PRODUCT_ID_SIZE;
	memcpy(stdinq.product_rev, inq, INQURIY_FW_VERSION_SIZE);

	pr_notice("[ufs_ffu] check ffu_arry, vendor:%s, product:%s, fw_rev:%s\n",
		  stdinq.vendor_id, stdinq.product_id, stdinq.product_rev);

	checklist_cnt = get_fw_update_checklist(ffudata->sdev, &need_update,
						&stdinq);
	if (checklist_cnt == 0) {
		pr_notice("ufs_ffu firmware is already the newest now\n");
		return 0;
	}
	if (checklist_cnt < 0) {
		int fw_rc = try_external_request_firmware(ffudata, &stdinq);

		return fw_rc == -ENOENT ? checklist_cnt : fw_rc;
	}

	for (i = 0; i < checklist_cnt; i++) {
		const struct fw_update_checklist *entry = &need_update[i];

		if (!ffu_field_matches(stdinq.vendor_id, INQURIY_VENDOR_ID_SIZE,
				       entry->vendor_id,
				       INQURIY_VENDOR_ID_SIZE) ||
		    !ffu_field_matches(stdinq.product_id,
				       INQURIY_PRODUCT_ID_SIZE,
				       entry->product_id,
				       INQURIY_PRODUCT_ID_SIZE))
			continue;

		if (ffu_field_matches(stdinq.product_rev,
				      INQURIY_FW_VERSION_SIZE,
				      entry->product_rev_from,
				      INQURIY_FW_VERSION_SIZE)) {
			pr_info("match product revision from:%s\n",
				stdinq.product_rev);
			pr_info("fw_size = %u\n", entry->fw_size);
			ret = ufs_fw_update_write(
				ffudata->sdev, entry->fw_size,
				(const u8 *)(uintptr_t)entry->fw_addr);
			if (ret == 0) {
				pr_notice("write buffer success\n");
				msleep(20);
				emergency_restart();
			} else {
				int clr_rc = check_ffu_parition_fw_error(
					ffudata->sdev, (unsigned int)i);

				if (clr_rc == 0) {
					pr_err("ufs ffu failed, cleared ffu header, rebooting\n");
					msleep(20);
					emergency_restart();
				} else {
					pr_err("ufs ffu failed and header clear failed (%d), skip reboot\n",
					       clr_rc);
				}
			}
			break;
		} else if (ffu_field_matches(stdinq.product_rev,
					     INQURIY_FW_VERSION_SIZE,
					     entry->product_rev_to,
					     INQURIY_FW_VERSION_SIZE)) {
			pr_notice("ufs_ffu firmware is already the newest now\n");
			ret = 0;
			continue;
		}
	}

	ffu_free_checklist(need_update, checklist_cnt);
	return ret;
}

static bool check_device_is_correct(const struct ffu_data *ffudata)
{
	const char *proc_name;

	if (ffudata->one_time_entry) {
		pr_notice("[ufs_ffu] one time entry is true\n");
		return false;
	}

	if (ffudata->bootreason == UFS_FFU_BOOTREASON) {
		pr_err("bootreason was set ffu in last boot. skip FFU.\n");
		return false;
	}

	if (!ffudata->sdev || !ffudata->sdev->host ||
	    !ffudata->sdev->host->hostt ||
	    !ffudata->sdev->host->hostt->proc_name) {
		pr_notice("[ufs_ffu] proc name is null\n");
		return false;
	}

	proc_name = ffudata->sdev->host->hostt->proc_name;
	if (strncmp(proc_name, UFSHCD, strlen(UFSHCD)) != 0) {
		pr_notice("[ufs_ffu] proc name is not ufs\n");
		return false;
	}

	return true;
}

static bool look_up_scsi_device(struct ffu_data *ffudata, int lun)
{
	struct Scsi_Host *shost;

	shost = scsi_host_lookup(0);
	if (!shost)
		return false;

	ffudata->sdev = scsi_device_lookup(shost, 0, 0, (u64)lun);
	scsi_host_put(shost);

	return ffudata->sdev != NULL;
}

static void ffu_ffu_delayed_work(struct work_struct *work)
{
	struct ffu_data *ffudata = container_of(to_delayed_work(work),
						struct ffu_data,
						ffu_delayed_work);
	int lun;
	struct scsi_device *fallback_sdev = NULL;

	ffudata->bootreason = 0U;
	ffudata->batterstatus = 0U;
	ffudata->off_charge_flag = false;
	ffudata->one_time_entry = false;
	ffudata->last_status = -ENOENT;

	for (lun = 2; lun >= 0; lun--) {
		pr_notice("ufs_ffu lun = %d\n", lun);
		if (!look_up_scsi_device(ffudata, lun))
			continue;

		if (!check_device_is_correct(ffudata)) {
			scsi_device_put(ffudata->sdev);
			ffudata->sdev = NULL;
			break;
		}

		if (get_ffu_partition_info(ffudata)) {
			ffudata->last_status = start_ffu(ffudata);
			scsi_device_put(ffudata->sdev);
			ffudata->sdev = NULL;
			if (fallback_sdev) {
				scsi_device_put(fallback_sdev);
				fallback_sdev = NULL;
			}
			break;
		}

		if (!fallback_sdev && fw_file && fw_file[0] != '\0') {
			fallback_sdev = ffudata->sdev;
			ffudata->sdev = NULL;
		} else {
			scsi_device_put(ffudata->sdev);
			ffudata->sdev = NULL;
		}
	}

	if (fallback_sdev) {
		struct ffu_inquiry stdinq = { 0 };
		struct ufs_hba *hba = fallback_sdev->host ?
			shost_priv(fallback_sdev->host) : NULL;

		ffudata->sdev = fallback_sdev;
		if (hba && hba->ufs_device_wlun &&
		    hba->ufs_device_wlun->inquiry &&
		    hba->ufs_device_wlun->inquiry_len >= UFS_STD_INQUIRY_MIN_LEN) {
			const u8 *inq = hba->ufs_device_wlun->inquiry + 8;

			memcpy(stdinq.vendor_id, inq, INQURIY_VENDOR_ID_SIZE);
			inq += INQURIY_VENDOR_ID_SIZE;
			memcpy(stdinq.product_id, inq, INQURIY_PRODUCT_ID_SIZE);
			inq += INQURIY_PRODUCT_ID_SIZE;
			memcpy(stdinq.product_rev, inq, INQURIY_FW_VERSION_SIZE);
			ffudata->last_status =
				try_external_request_firmware(ffudata, &stdinq);
		}
		scsi_device_put(fallback_sdev);
		ffudata->sdev = NULL;
	}

	ffudata->one_time_entry = true;
}

static int __init ufs_ffu_init(void)
{
	struct ffu_data *ffudata;

	ffudata = kzalloc(sizeof(*ffudata), GFP_KERNEL);
	if (!ffudata)
		return -ENOMEM;

	pr_notice("ufs_ffu init (zero built-in firmware; external only)\n");
	p_ffudata = ffudata;
	INIT_DELAYED_WORK(&ffudata->ffu_delayed_work, ffu_ffu_delayed_work);
	schedule_delayed_work(&ffudata->ffu_delayed_work,
			      msecs_to_jiffies(FFU_WORK_DELAY_MS));
	return 0;
}

static void __exit ufs_ffu_exit(void)
{
	if (p_ffudata) {
		cancel_delayed_work_sync(&p_ffudata->ffu_delayed_work);
		kfree(p_ffudata);
		p_ffudata = NULL;
	}
	pr_notice("%s done\n", __func__);
}

module_init(ufs_ffu_init);
module_exit(ufs_ffu_exit);

MODULE_DESCRIPTION("Interface for xiaomi memory");
MODULE_AUTHOR("Xiaomi Inc.");
MODULE_LICENSE("GPL");
