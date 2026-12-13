#include <linux/string.h>
#include <linux/device.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>
#include <scsi/scsi_device.h>
#include <scsi/scsi.h>
#include <scsi/scsi_host.h>
#include <scsi/scsi_common.h>
#include <linux/unaligned.h>
#include "mi_memory_sysfs.h"
#include "mem_interface.h"

#define SCSI_LUN 		0

enum field_width {
	BYTE	= 1,
	WORD	= 2,
	DWORD   = 4,
};

struct desc_field_offset {
	char *name;
	int offset;
	enum field_width width_byte;
};

static struct scsi_device *get_ufs_scsi_device(int lun)
{
	struct Scsi_Host *shost;
	struct scsi_device *found;

	shost = scsi_host_lookup(0);
	if (!shost)
		return NULL;
	found = scsi_device_lookup(shost, 0, 0, lun);
	scsi_host_put(shost);
	if (!found)
		return NULL;
	if (!found->host || !found->host->hostt ||
	    !found->host->hostt->proc_name ||
	    strcmp(found->host->hostt->proc_name, "ufshcd") != 0) {
		scsi_device_put(found);
		return NULL;
	}
	return found;
}

static int ufshcd_read_desc(struct ufs_hba *hba, enum desc_idn desc_id, int desc_index, void *buf, u32 size)
{
	int ret = 0;

	if (!hba || !hba->dev || !buf || size == 0 || size > U8_MAX)
		return -EINVAL;

	pm_runtime_get_sync(hba->dev);
	ret = mi_ufshcd_read_desc_param(hba, desc_id, desc_index, 0, buf, (u8)size);
	pm_runtime_put_sync(hba->dev);

	return ret;
}

static ssize_t dump_health_desc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	u16 value = 0;
	int count = 0, i = 0;
	u8 buff_len = 0;
	u8 *desc_buf = NULL;
	int ret;
	struct scsi_device *ufs_sdev;
	struct ufs_hba *hba;

	ufs_sdev = get_ufs_scsi_device(SCSI_LUN);
	if (!ufs_sdev)
		return -ENODEV;
	hba = shost_priv(ufs_sdev->host);
	if (!hba || !hba->dev) {
		scsi_device_put(ufs_sdev);
		return -ENODEV;
	}

	struct desc_field_offset health_desc_field_name[] = {
		{"bLength", 			HEALTH_DESC_PARAM_LEN, 				BYTE},
		{"bDescriptorType", 	HEALTH_DESC_PARAM_TYPE, 			BYTE},
		{"bPreEOLInfo", 		HEALTH_DESC_PARAM_EOL_INFO, 		BYTE},
		{"bDeviceLifeTimeEstA", HEALTH_DESC_PARAM_LIFE_TIME_EST_A, 	BYTE},
		{"bDeviceLifeTimeEstB", HEALTH_DESC_PARAM_LIFE_TIME_EST_B, 	BYTE},
	};

	struct desc_field_offset *tmp = NULL;

	ret = ufs_read_desc_param(hba, QUERY_DESC_IDN_HEALTH, 0, HEALTH_DESC_PARAM_LEN, &buff_len, BYTE);
	if (ret || buff_len == 0) {
		count = sysfs_emit(buf, "get health info fail\n");
		goto out_put;
	}

	desc_buf = kzalloc(buff_len, GFP_KERNEL);
	if (!desc_buf) {
		count = sysfs_emit(buf, "get health info fail\n");
		goto out_put;
	}

	ret = ufshcd_read_desc(hba, QUERY_DESC_IDN_HEALTH, 0, desc_buf, buff_len);
	if (ret) {
		count = sysfs_emit(buf, "get health info fail\n");
		goto out_free;
	}

	for (i = 0; i < ARRAY_SIZE(health_desc_field_name); ++i) {
		u8 *ptr = NULL;

		tmp = &health_desc_field_name[i];
		if (tmp->offset < 0 || (u32)tmp->offset + tmp->width_byte > buff_len)
			continue;

		ptr = desc_buf + tmp->offset;

		switch (tmp->width_byte) {
		case BYTE:
			value = (u16)(*ptr);
			break;
		case WORD:
			value = get_unaligned_le16(ptr);
			break;
		default:
			value = (u16)(*ptr);
			break;
		}

		count += sysfs_emit_at(buf, count, "Device Descriptor[Byte offset 0x%x]: %s = 0x%x\n",
			tmp->offset, tmp->name, value);
	}

out_free:
	kfree(desc_buf);
out_put:
	scsi_device_put(ufs_sdev);
	return count;
}

static DEVICE_ATTR_RO(dump_health_desc);

static struct attribute *ufshcd_sysfs[] = {
	&dev_attr_dump_health_desc.attr,
	NULL,
};

const struct attribute_group ufshcd_sysfs_group = {
	.name = "ufshcd0",
	.attrs = ufshcd_sysfs,
};
