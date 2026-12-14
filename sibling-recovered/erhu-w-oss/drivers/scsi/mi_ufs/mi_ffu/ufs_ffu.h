/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MI_UFS_FFU__
#define __MI_UFS_FFU__

#include <linux/types.h>
#include <linux/workqueue.h>

struct scsi_device;

#define INQURIY_VENDOR_ID_SIZE		8U
#define INQURIY_PRODUCT_ID_SIZE		16U
#define INQURIY_FW_VERSION_SIZE		4U
#define UFS_STD_INQUIRY_MIN_LEN		(8U + INQURIY_VENDOR_ID_SIZE + \
					 INQURIY_PRODUCT_ID_SIZE + \
					 INQURIY_FW_VERSION_SIZE)

#define FFU_WORK_DELAY_MS		12U
#define FFU_PART_META_RETRIES		10U
#define FFU_PART_META_DELAY_MS		200U

#define PART_SECTOR_SIZE		0x200U
#define PART_BLOCK_SIZE			0x1000U
#define PART_SECTORS_PER_BLOCK		(PART_BLOCK_SIZE / PART_SECTOR_SIZE)
#define UFS_MAX_BLOCK_TRANSFERS		128U
#define FFU_BIN_HEAD_INFO		0x100U
#define FFU_MAX_PART_ENTRIES		((PART_BLOCK_SIZE - FFU_BIN_HEAD_INFO) / \
					 FFU_BIN_HEAD_INFO)
#define FFU_MAX_FW_SIZE			(16U * 1024U * 1024U)
#define FFU_WRITE_BUF_CHUNK		(512U * 1024U)
#define FFU_WRITE_BUF_MODE_DM_OFFSET	0x0eU
#define FFU_FLAG			"ffu"
#define FFU_PART_VOLNAME		"ffu"
#define UFS_FFU_BOOTREASON		0x41U

#pragma pack(1)
typedef struct part {
	u64 part_start;
	u64 part_size;
} partinfo;

typedef struct DEV_ST {
	char ffu_flag[INQURIY_FW_VERSION_SIZE + 1];
	char ffu_pn[INQURIY_PRODUCT_ID_SIZE + 1];
	char ffu_current_fw[INQURIY_FW_VERSION_SIZE + 1];
	char ffu_target_fw[INQURIY_FW_VERSION_SIZE + 1];
	u32 ffu_count;
} device_struct;

struct ffu_inquiry {
	u8 vendor_id[INQURIY_VENDOR_ID_SIZE + 1];
	u8 product_id[INQURIY_PRODUCT_ID_SIZE + 1];
	u8 product_rev[INQURIY_FW_VERSION_SIZE + 1];
};

struct fw_update_checklist {
	u8 vendor_id[INQURIY_VENDOR_ID_SIZE + 1];
	u8 product_id[INQURIY_PRODUCT_ID_SIZE + 1];
	u8 product_rev_from[INQURIY_FW_VERSION_SIZE + 1];
	u8 product_rev_to[INQURIY_FW_VERSION_SIZE + 1];
	u64 fw_addr;
	u32 fw_size;
};
#pragma pack()

struct ffu_data {
	struct delayed_work ffu_delayed_work;
	struct scsi_device *sdev;

	int part_info_part_number;
	const char *part_info_part_name;

	u32 bootreason;
	u32 batterstatus;

	bool off_charge_flag;
	bool one_time_entry;
	int last_status;
};

#endif /* __MI_UFS_FFU__ */
