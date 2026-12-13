/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room UFS 4.0 fastdiscard whitelist & IRQ-safe telemetry sysfs
 * for Xiaomi XRING O1 (Linux 6.18).
 */
#ifndef __UFS_XRING_FASTDISCARD_H__
#define __UFS_XRING_FASTDISCARD_H__

#include <linux/types.h>

struct ufs_hba;

int ufs_xring_fastdiscard_init(struct ufs_hba *hba);
void ufs_xring_fastdiscard_remove(struct ufs_hba *hba);
void ufs_xring_fastdiscard_refresh(struct ufs_hba *hba);
void ufs_xring_fastdiscard_record(bool is_multi, u64 delta_us, u64 lba_cnt);
void ufs_xring_fastdiscard_on_unmap(struct ufs_hba *hba, u16 param_list_len, u64 delta_us);

#endif /* __UFS_XRING_FASTDISCARD_H__ */
