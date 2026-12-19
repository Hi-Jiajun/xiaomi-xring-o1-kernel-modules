/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2022-2023, X-Ring technologies Inc., All rights reserved.
 */

#ifndef __MPAM_PARTID_MAP_MGR_H_
#define __MPAM_PARTID_MAP_MGR_H_

#include "mpam_internal.h"
#include "xring_k3_logic.h"
#include <linux/build_bug.h>
#include <linux/cgroup.h>
#include <linux/sched/task.h>
#include "../../../kernel/sched/sched.h"

#define MPAM_CGROUP_SUBSYS_MAX 50U

#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
static_assert(XRING_MPAM_TASK_PARTID_OFF + sizeof(u16) <=
	      CONFIG_GKI_TASK_STRUCT_VENDOR_SIZE_MAX,
	      "OS4.0.5.0 mpam_partid offset must fit inside GKI task vendor data");
#define TASK_PARTID_DATA(p) \
	(*(u16 *)((u8 *)android_task_vendor_data(p) + XRING_MPAM_TASK_PARTID_OFF))
#else
#error "Linux 6.18 XRING O1 MPAM requires CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE"
#endif

int mpam_set_task_partid(int pid, u16 partid);
int mpam_set_cgroup_partid(int cgroup_id, u16 partid);
int mpam_set_cpu_partid(int cpu_id, u16 partid);
int mpam_get_cgroup_subsys_id(const char *path_str, int *cgroup_id);

int mpam_set_cpu_enable(int enable);
int mpam_get_cpu_enable_status(void);
int mpam_set_qos_enable(bool enable);
bool mpam_get_qos_enable(void);
int mpam_set_high_qos_partid(u16 partid);
u16 mpam_get_high_qos_partid(void);

int mpam_map_mgr_init(void);
void mpam_map_mgr_exit(void);

#endif /*__MPAM_PARTID_MAP_MGR_H_*/
