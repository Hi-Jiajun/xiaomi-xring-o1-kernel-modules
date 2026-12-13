/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room JEDEC UFS 4.0 / 3.1 FBO & FBS sysfs + SCSI 0x3B/0x3C driver
 * for Xiaomi XRING O1 (Linux 6.18).
 */
#ifndef __UFS_XRING_FBO_H__
#define __UFS_XRING_FBO_H__

#include <linux/types.h>
#include <ufs/ufshcd.h>
#include <scsi/scsi_device.h>

struct ufs_hba;
struct scsi_exec_args;

struct xr_ufs_fbo_ctx {
	struct ufs_hba *hba;
	struct kobject kobj;
	struct mutex lock;
	bool sysfs_created;
	bool probed;
	bool support;
	bool is_ufs31;
	u8 vendor_id;
	u16 fbo_version;
	u32 rec_lrs;
	u32 max_lrs;
	u32 min_lrs;
	u8 max_lrc;
	u16 lra;
	u32 exe_threshold;
	u8 wholefile_enable;
	u8 flc_enable;
	u8 defrag_enable;
	u32 err_cnt;
	u32 retry_cnt;
	u64 linear_map_start;
	u64 linear_map_end;
	u32 linear_map_state;
	bool debug;
	bool block_suspend;
	bool auto_hibern8_enable;
	bool auto_hibern8_ctrl_blocked;
	bool hibern8_ctrl_blocked;
	u32 saved_ahit;
	u8 last_frag_buf[4096];
	u32 last_frag_len;
	u32 last_lr_count;
};

int ufs_xring_fbo_init(struct ufs_hba *hba);
void ufs_xring_fbo_remove(struct ufs_hba *hba);

/* Companion module compatibility exports (mi_memory.ko / ufs_ffu.ko) */
struct ufs_hba *get_ufs_data(void);
int mi_ufshcd_query_descriptor_retry(struct ufs_hba *hba,
				     enum query_opcode opcode,
				     enum desc_idn idn, u8 index,
				     u8 selector, u8 *desc_buf, int *buf_len);
int mi_ufshcd_read_desc_param(struct ufs_hba *hba, enum desc_idn desc_id,
			      int desc_index, u8 param_offset,
			      u8 *param_read_buf, u8 param_size);
int mi_scsi_execute_cmd(struct scsi_device *sdev, const unsigned char *cmd,
			blk_opf_t opf, void *buffer, unsigned int bufflen,
			int timeout, int retries,
			const struct scsi_exec_args *args);
const char *scsi_opcode_to_str(u8 opcode);
int ufs_scsi_read_partition(struct scsi_device *sdev, void *buf, uint32_t lba, uint32_t cnt);
int ufs_scsi_write_partition(struct scsi_device *sdev, void *buf, uint32_t lba, uint32_t cnt);

#endif /* __UFS_XRING_FBO_H__ */
