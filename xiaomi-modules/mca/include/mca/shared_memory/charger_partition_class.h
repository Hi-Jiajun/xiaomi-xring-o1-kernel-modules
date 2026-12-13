/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA charger partition shared-memory header verified against
 * OS4.0.5.0 charger_partition.ko disassembly (magic=0x20240725, host_kernel=4,
 * host_last=8, info_last=11, info_1=16B, info_2=12B).
 */
#ifndef _MCA_SHARED_MEMORY_CHARGER_PARTITION_CLASS_H_
#define _MCA_SHARED_MEMORY_CHARGER_PARTITION_CLASS_H_

#include <linux/types.h>

#define CHARGER_PARTITION_MAGIC		0x20240725U

enum charger_partition_host_type {
	CHARGER_PARTITION_HOST_UEFI = 0,
	CHARGER_PARTITION_HOST_LK = 1,
	CHARGER_PARTITION_HOST_XBL = 2,
	CHARGER_PARTITION_HOST_ADSP = 3,
	CHARGER_PARTITION_HOST_KERNEL = 4,
	CHARGER_PARTITION_HOST_LAST = 8,
};

enum charger_partition_info_type {
	CHARGER_PARTITION_HEADER = 0,
	CHARGER_PARTITION_INFO_1 = 1,
	CHARGER_PARTITION_INFO_2 = 2,
	CHARGER_PARTITION_INFO_LAST = 11,
};

enum mca_charger_partition_cmd {
	MCA_CHARGER_PARTITION_TEST = 0,
	MCA_CHARGER_PARTITION_POWEROFFMODE = 1,
	MCA_CHARGER_PARTITION_EU_MODE = 2,
};

typedef struct {
	uint32_t magic;
	uint32_t version;
	uint32_t initialized;
	uint32_t avaliable;
} charger_partition_header;

typedef struct {
	uint32_t power_off_mode;
	uint32_t zero_speed_mode;
	uint32_t test;
	uint32_t reserved;
} charger_partition_info_1;

typedef struct {
	uint32_t eu_mode;
	uint32_t test;
	uint32_t reserved;
} charger_partition_info_2;

int charger_partition_alloc(u8 charger_partition_host_type,
			    u8 charger_partition_info_type, uint32_t size);
int charger_partition_dealloc(u8 charger_partition_host_type,
			      u8 charger_partition_info_type, uint32_t size);
void *charger_partition_read(u8 charger_partition_host_type,
			     u8 charger_partition_info_type, uint32_t size);
int charger_partition_write(u8 charger_partition_host_type,
			    u8 charger_partition_info_type, void *buf,
			    uint32_t size);
int charger_partition_get_eu_model(bool *is_eu_model);

#endif /* _MCA_SHARED_MEMORY_CHARGER_PARTITION_CLASS_H_ */
