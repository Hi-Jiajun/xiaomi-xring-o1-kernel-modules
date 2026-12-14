// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room sysctl interface for os_cpu_qi.ko (kernel/xr_qos).
 */
#ifndef OS_CPU_QI_HOST_TEST
#include <linux/sysctl.h>
#endif

#include "os_cpu_qi.h"

unsigned int sysctl_mutex_qos_opt_spin_time_ns = QI_MUTEX_QOS_SPIN_DEFAULT_NS;
unsigned int sysctl_mutex_normal_opt_spin_time_ns = QI_MUTEX_NORM_SPIN_DEFAULT_NS;

#ifndef OS_CPU_QI_HOST_TEST
static struct ctl_table_header *g_qi_sysctl_hdr;

static const struct ctl_table g_qi_sysctl_table[] = {
	{
		.procname	= "mutex_qos_opt_spin_time_ns",
		.data		= &sysctl_mutex_qos_opt_spin_time_ns,
		.maxlen		= sizeof(unsigned int),
		.mode		= 0644,
		.proc_handler	= proc_douintvec_minmax,
		.extra1		= SYSCTL_ZERO,
		.extra2		= SYSCTL_INT_MAX,
	},
	{
		.procname	= "mutex_normal_opt_spin_time_ns",
		.data		= &sysctl_mutex_normal_opt_spin_time_ns,
		.maxlen		= sizeof(unsigned int),
		.mode		= 0644,
		.proc_handler	= proc_douintvec_minmax,
		.extra1		= SYSCTL_ZERO,
		.extra2		= SYSCTL_INT_MAX,
	},
};

int qi_sysctl_register(void)
{
	g_qi_sysctl_hdr = register_sysctl_sz("kernel/xr_qos",
					     g_qi_sysctl_table,
					     ARRAY_SIZE(g_qi_sysctl_table));
	if (!g_qi_sysctl_hdr)
		pr_err("xr_qos sysctl init failed\n");
	return 0;
}

void qi_sysctl_unregister(void)
{
	if (g_qi_sysctl_hdr) {
		unregister_sysctl_table(g_qi_sysctl_hdr);
		g_qi_sysctl_hdr = NULL;
	}
}
#else
int qi_sysctl_register(void)
{
	return 0;
}

void qi_sysctl_unregister(void)
{
}
#endif
