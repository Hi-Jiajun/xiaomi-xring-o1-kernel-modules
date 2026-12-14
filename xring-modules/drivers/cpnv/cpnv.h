/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (c) 2024-2024 XRing Technologies Co., Ltd.
 * Clean-room OS4.0.5.0 / Linux 6.18 parity updates (local self-contained headers
 * and step_limit / volt_min_limit fields).
 */

#ifndef __CPNV_H__
#define __CPNV_H__

#ifdef CPNV_HOST_TEST
#include "cpnv_host_shims.h"
#else
#include <linux/types.h>
#include <linux/stddef.h>
#include <linux/build_bug.h>
#include <linux/module.h>
#endif

#include "cpnv_plat.h"
#include "cpnv_hw.h"
#include "cpnv_interface.h"

#define CPNV_DIY_NOT_ENABLE		1
#define CPNV_BASE_PROFILE_INVALID	(-1)

/* cpufreq uses kHz, OPP uses Hz and uV */
#define DTB_CPU_FREQ_SCALE		1000
#define DTB_CPU_VOLT_SCALE		1000
/* devfreq uses Hz, OPP uses Hz and uV */
#define DTB_GPU_FREQ_SCALE		1000
#define DTB_GPU_VOLT_SCALE		1000

struct cpnv_system_status {
	bool overclock_enable;
	uint8_t test_status;
	uint8_t efuse_sim;
	bool need_reboot;
	uint32_t volt_min_step;
};

struct cpnv_profile_full {
	struct device_profile profile;
	bool is_modified;
	bool need_test;
	bool is_turbo;
	int32_t base_profile_id;
	uint32_t base_volt;
};

struct cpnv_device_profile_list {
	uint8_t device_id;
	bool is_enabled;
	const char *device_name;
	uint32_t diy_new_profile_cnt;
	uint32_t base_profile_cnt;
	/* all_profile_cnt = base_profile_cnt + diy_new_profile_cnt */
	uint32_t all_profile_cnt;
	uint32_t min_freq;
	uint32_t max_freq;
	uint32_t step_limit;
	uint32_t volt_min_limit;
	/* profiles after adding DIY profiles */
	struct cpnv_profile_full real_profiles[CPNV_MAX_PROFILE_NUM];
	/* system base profiles */
	struct device_profile base_profiles[CPNV_MAX_PROFILE_NUM];
};

struct cpnv_parse_ops {
	int (*nv_write)(uint8_t *data, uint32_t len);
	int (*nv_read)(uint8_t *data, uint32_t len);
};

struct cpnv_system {
	struct cpnv_system_status status;
	struct cpnv_parse_ops nv_ops;
	struct cpnv_device_profile_list *profile_lists;
	uint8_t device_cnt;
};

static inline bool profile_is_added(const struct cpnv_profile_full *profile)
{
	return profile->base_profile_id == CPNV_BASE_PROFILE_INVALID;
}

/* Lock all ABI struct sizes, field offsets, and ioctl command encodings */
static_assert(sizeof(struct device_profile) == 8, "device_profile size mismatch");
static_assert(offsetof(struct device_profile, freq) == 0, "device_profile.freq offset");
static_assert(offsetof(struct device_profile, volt) == 4, "device_profile.volt offset");
static_assert(sizeof(struct device_profile_offset) == 8, "device_profile_offset size mismatch");
static_assert(offsetof(struct device_profile_offset, volt_offset) == 4, "volt_offset offset");
static_assert(offsetof(struct device_profile_offset, profile_type) == 6, "profile_type offset");

static_assert(sizeof(struct cpnv_freq_list) == 0xd0, "cpnv_freq_list size mismatch");
static_assert(sizeof(struct cpnv_profile_list) == 0x198, "cpnv_profile_list size mismatch");
static_assert(sizeof(struct cpnv_profile_offset_list) == 0x198, "cpnv_profile_offset_list size");
static_assert(sizeof(struct cpnv_volt_req) == 0x0c, "cpnv_volt_req size mismatch");
static_assert(sizeof(struct cpnv_volt_offset_req) == 0x0c, "cpnv_volt_offset_req size mismatch");
static_assert(sizeof(struct cpnv_freq_req) == 0x0c, "cpnv_freq_req size mismatch");
static_assert(sizeof(struct cpnv_freq_range) == 0x0c, "cpnv_freq_range size mismatch");
static_assert(sizeof(struct cpnv_device_list) == 0x1c, "cpnv_device_list size mismatch");
static_assert(sizeof(struct cpnv_modify_freq_req) == 0x0c, "cpnv_modify_freq_req size mismatch");

static_assert(sizeof(struct cpnv_system_status) == 0x08, "cpnv_system_status size mismatch");
static_assert(offsetof(struct cpnv_system_status, volt_min_step) == 0x04, "volt_min_step offset");
static_assert(sizeof(struct cpnv_profile_full) == 0x14, "cpnv_profile_full size mismatch");
static_assert(offsetof(struct cpnv_profile_full, is_modified) == 0x08, "is_modified offset");
static_assert(offsetof(struct cpnv_profile_full, need_test) == 0x09, "need_test offset");
static_assert(offsetof(struct cpnv_profile_full, is_turbo) == 0x0a, "is_turbo offset");
static_assert(offsetof(struct cpnv_profile_full, base_profile_id) == 0x0c, "base_profile_id off");
static_assert(offsetof(struct cpnv_profile_full, base_volt) == 0x10, "base_volt offset");
static_assert(sizeof(struct cpnv_device_profile_list) == 0x5a8, "profile_list size mismatch");
static_assert(offsetof(struct cpnv_device_profile_list, device_id) == 0x00, "device_id offset");
static_assert(offsetof(struct cpnv_device_profile_list, is_enabled) == 0x01, "is_enabled offset");
static_assert(offsetof(struct cpnv_device_profile_list, device_name) == 0x08, "device_name off");
static_assert(offsetof(struct cpnv_device_profile_list, diy_new_profile_cnt) == 0x10, "diy_cnt");
static_assert(offsetof(struct cpnv_device_profile_list, base_profile_cnt) == 0x14, "base_cnt");
static_assert(offsetof(struct cpnv_device_profile_list, all_profile_cnt) == 0x18, "all_cnt");
static_assert(offsetof(struct cpnv_device_profile_list, min_freq) == 0x1c, "min_freq offset");
static_assert(offsetof(struct cpnv_device_profile_list, max_freq) == 0x20, "max_freq offset");
static_assert(offsetof(struct cpnv_device_profile_list, step_limit) == 0x24, "step_limit offset");
static_assert(offsetof(struct cpnv_device_profile_list, volt_min_limit) == 0x28, "volt_min_limit");
static_assert(offsetof(struct cpnv_device_profile_list, real_profiles) == 0x2c, "real_profiles");
static_assert(offsetof(struct cpnv_device_profile_list, base_profiles) == 0x414, "base_profiles");
static_assert(sizeof(struct cpnv_system) == 0x28, "cpnv_system size mismatch");
static_assert(offsetof(struct cpnv_system, nv_ops) == 0x08, "nv_ops offset");
static_assert(offsetof(struct cpnv_system, profile_lists) == 0x18, "profile_lists offset");
static_assert(offsetof(struct cpnv_system, device_cnt) == 0x20, "device_cnt offset");

static_assert(CPNV_NV_DEV_OVERHEAD == 15U, "NV device overhead mismatch");
static_assert(CPNV_TOTAL_NV_SIZE == 560U, "NV total size mismatch");

static_assert(CPNV_IOC_GET_FREQS == 0xc0d06300U, "IOC 0x00 mismatch");
static_assert(CPNV_IOC_GET_PROFILES == 0xc1986301U, "IOC 0x01 mismatch");
static_assert(CPNV_IOC_GET_MAX_VOLT == 0xc00c6302U, "IOC 0x02 mismatch");
static_assert(CPNV_IOC_GET_MIN_VOLT == 0xc00c6303U, "IOC 0x03 mismatch");
static_assert(CPNV_IOC_GET_NEXT_FREQ == 0xc00c6304U, "IOC 0x04 mismatch");
static_assert(CPNV_IOC_GET_PREV_FREQ == 0xc00c6305U, "IOC 0x05 mismatch");
static_assert(CPNV_IOC_ADD_PROFILE == 0xc00c6306U, "IOC 0x06 mismatch");
static_assert(CPNV_IOC_UPDATE_PROFILE == 0xc00c6307U, "IOC 0x07 mismatch");
static_assert(CPNV_IOC_RESET_PROFILES == 0x00006308U, "IOC 0x08 mismatch");
static_assert(CPNV_IOC_RESET_PROFILE == 0xc00c6309U, "IOC 0x09 mismatch");
static_assert(CPNV_IOC_GET_AVAIL_FREQ_RANGE == 0xc00c630aU, "IOC 0x0a mismatch");
static_assert(CPNV_IOC_GET_TEST_INFO == 0x8004630bU, "IOC 0x0b mismatch");
static_assert(CPNV_IOC_GET_DEVICE_LIST == 0x801c630cU, "IOC 0x0c mismatch");
static_assert(CPNV_IOC_UPDATE_PROFILE_OFFSET == 0xc00c630dU, "IOC 0x0d mismatch");
static_assert(CPNV_IOC_ADD_PROFILE_OFFSET == 0xc00c630eU, "IOC 0x0e mismatch");
static_assert(CPNV_IOC_GET_MAX_VOLT_OFFSET == 0xc00c630fU, "IOC 0x0f mismatch");
static_assert(CPNV_IOC_GET_MIN_VOLT_OFFSET == 0xc00c6310U, "IOC 0x10 mismatch");
static_assert(CPNV_IOC_GET_PROFILE_OFFSET == 0xc1986311U, "IOC 0x11 mismatch");
static_assert(CPNV_IOC_GET_NEED_REBOOT_FLAG == 0x80016312U, "IOC 0x12 mismatch");
static_assert(CPNV_IOC_MODIFY_DIY_FREQ == 0x400c6313U, "IOC 0x13 mismatch");

/*
 * Before calling this function
 * MAKE SURE Real profile list has been initialized
 * as DTB profile list
 */
int cpnv_parse_recover(struct cpnv_system *cpnv);
/*
 * Only Call in Reboot process (or synchronized sysfs efuse_sim update)
 */
int cpnv_update(struct cpnv_system *cpnv);

#ifndef CPNV_ERROR
#define CPNV_ERROR(args...) pr_err(args)
#endif

#ifndef CPNV_INFO
#define CPNV_INFO(args...) pr_info(args)
#endif

#ifndef CPNV_DEBUG
#define CPNV_DEBUG(args...) pr_devel(args)
#endif

#ifndef E_CPNV_NV_FORMAT
#define E_CPNV_NV_FORMAT EINVAL
#endif

#ifndef E_CPNV_NO_SPACE
#define E_CPNV_NO_SPACE ENOSPC
#endif

#endif /* __CPNV_H__ */
