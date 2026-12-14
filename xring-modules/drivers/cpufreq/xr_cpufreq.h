/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (c) 2024-2024 XRing Technologies Co., Ltd.
 */


#ifndef _CPUFREQ_H
#define _CPUFREQ_H
#include <linux/types.h>
int xr_cpufreq_qos_init(struct device_node *xr_node);
void xr_cpufreq_qos_exit(void);
bool xr_cpufreq_get_vote_maxfreq(unsigned int cpu, uint32_t *max_freq);
void xr_cpufreq_remove_init_limit(void);

#endif
