/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room user-space ioctl ABI definitions for /dev/xr_cpnv.
 * Restores dt-bindings/xring/platform-specific/common/cpnv/cpnv_interface.h
 * locally with exact OS4.0.5.0 command numbers and struct layouts.
 */

#ifndef __CPNV_INTERFACE_H__
#define __CPNV_INTERFACE_H__

#ifdef CPNV_HOST_TEST
#include <sys/ioctl.h>
#else
#include <linux/ioctl.h>
#endif

#include "cpnv_plat.h"

#define CPNV_MISC_DEV_NAME		"xr_cpnv"
#define CPNV_IOC_MAGIC			'c'
#define CPNV_IOC_MAXNR			20

enum cpnv_profile_type {
	CPNV_PROFILE_BASE = 0,
	CPNV_PROFILE_MODIFIED = 1,
	CPNV_PROFILE_ADDED = 2,
	CPNV_PROFILE_TURBO = 3,
};

struct device_profile {
	uint32_t freq;		/* kHz */
	uint16_t volt;		/* mV */
	uint16_t flags;		/* reserved / profile type */
};

struct device_profile_offset {
	uint32_t freq;		/* kHz */
	int16_t volt_offset;	/* mV delta vs base_volt */
	uint16_t profile_type;	/* enum cpnv_profile_type */
};

struct cpnv_freq_list {
	uint32_t device_id;
	uint32_t freq_cnt;
	uint32_t freqs[CPNV_MAX_PROFILE_NUM];
};

struct cpnv_profile_list {
	uint32_t device_id;
	uint32_t profile_cnt;
	struct device_profile profiles[CPNV_MAX_PROFILE_NUM];
};

struct cpnv_profile_offset_list {
	uint32_t device_id;
	uint32_t profile_cnt;
	struct device_profile_offset profiles[CPNV_MAX_PROFILE_NUM];
};

struct cpnv_volt_req {
	uint32_t device_id;
	uint32_t freq;
	uint32_t volt;
};

struct cpnv_volt_offset_req {
	uint32_t device_id;
	uint32_t freq;
	int32_t volt_offset;
};

struct cpnv_freq_req {
	uint32_t device_id;
	uint32_t in_freq;
	uint32_t out_freq;
};

struct cpnv_freq_range {
	uint32_t device_id;
	uint32_t min_freq;
	uint32_t max_freq;
};

struct cpnv_device_list {
	uint32_t device_cnt;
	uint32_t device_ids[CPNV_DEV_MAX];
};

struct cpnv_modify_freq_req {
	uint32_t device_id;
	uint32_t old_freq;
	uint32_t new_freq;
};

#define CPNV_IOC_GET_FREQS		_IOWR(CPNV_IOC_MAGIC, 0x00, struct cpnv_freq_list)
#define CPNV_IOC_GET_PROFILES		_IOWR(CPNV_IOC_MAGIC, 0x01, struct cpnv_profile_list)
#define CPNV_IOC_GET_MAX_VOLT		_IOWR(CPNV_IOC_MAGIC, 0x02, struct cpnv_volt_req)
#define CPNV_IOC_GET_MIN_VOLT		_IOWR(CPNV_IOC_MAGIC, 0x03, struct cpnv_volt_req)
#define CPNV_IOC_GET_NEXT_FREQ		_IOWR(CPNV_IOC_MAGIC, 0x04, struct cpnv_freq_req)
#define CPNV_IOC_GET_PREV_FREQ		_IOWR(CPNV_IOC_MAGIC, 0x05, struct cpnv_freq_req)
#define CPNV_IOC_ADD_PROFILE		_IOWR(CPNV_IOC_MAGIC, 0x06, struct cpnv_volt_req)
#define CPNV_IOC_UPDATE_PROFILE		_IOWR(CPNV_IOC_MAGIC, 0x07, struct cpnv_volt_req)
#define CPNV_IOC_RESET_PROFILES		_IO(CPNV_IOC_MAGIC, 0x08)
#define CPNV_IOC_RESET_PROFILE		_IOWR(CPNV_IOC_MAGIC, 0x09, struct cpnv_volt_req)
#define CPNV_IOC_GET_AVAIL_FREQ_RANGE	_IOWR(CPNV_IOC_MAGIC, 0x0a, struct cpnv_freq_range)
#define CPNV_IOC_GET_TEST_INFO		_IOR(CPNV_IOC_MAGIC, 0x0b, uint32_t)
#define CPNV_IOC_GET_DEVICE_LIST	_IOR(CPNV_IOC_MAGIC, 0x0c, struct cpnv_device_list)
#define CPNV_IOC_UPDATE_PROFILE_OFFSET	_IOWR(CPNV_IOC_MAGIC, 0x0d, struct cpnv_volt_offset_req)
#define CPNV_IOC_ADD_PROFILE_OFFSET	_IOWR(CPNV_IOC_MAGIC, 0x0e, struct cpnv_volt_offset_req)
#define CPNV_IOC_GET_MAX_VOLT_OFFSET	_IOWR(CPNV_IOC_MAGIC, 0x0f, struct cpnv_volt_offset_req)
#define CPNV_IOC_GET_MIN_VOLT_OFFSET	_IOWR(CPNV_IOC_MAGIC, 0x10, struct cpnv_volt_offset_req)
#define CPNV_IOC_GET_PROFILE_OFFSET	_IOWR(CPNV_IOC_MAGIC, 0x11, struct cpnv_profile_offset_list)
#define CPNV_IOC_GET_NEED_REBOOT_FLAG	_IOR(CPNV_IOC_MAGIC, 0x12, uint8_t)
#define CPNV_IOC_MODIFY_DIY_FREQ	_IOW(CPNV_IOC_MAGIC, 0x13, struct cpnv_modify_freq_req)

#endif /* __CPNV_INTERFACE_H__ */
