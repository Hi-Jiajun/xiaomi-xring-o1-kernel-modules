// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (c) 2023-2023 XRing Technologies Co., Ltd.
 */

#include <linux/types.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/units.h>
#include <linux/ioport.h>
#include <fcm_acpu_address_map.h>
#include <ddr_pub_res_define.h>
#include <soc/xring/ddr_devfreq.h>
#include "ddr_current_freq_internal.h"

static void __iomem *g_current_freq_reg;

unsigned long ddr_get_current_freq(void)
{
	unsigned long freq_mbps;

	if (!g_current_freq_reg)
		return 0;

	freq_mbps = (unsigned long)((readl(g_current_freq_reg) &
		LPIS_ACTRL_DDR_TYPE_FREQ_REG_FREQ_MASK) >> LPIS_ACTRL_DDR_TYPE_FREQ_REG_FREQ_SHIFT);
	return freq_mbps * HZ_PER_MHZ;
}

static void ddr_current_freq_clear(void *data)
{
	(void)data;
	WRITE_ONCE(g_current_freq_reg, NULL);
}

int ddr_current_freq_remap(struct device *dev)
{
	void __iomem *reg;
	int ret;

	reg = devm_ioremap(dev,
		(resource_size_t)(ACPU_LPIS_ACTRL + LPIS_ACTRL_DDR_TYPE_FREQ_REG), sizeof(unsigned int));
	if (reg == NULL)
		return -ENOMEM;

	WRITE_ONCE(g_current_freq_reg, reg);
	ret = devm_add_action_or_reset(dev, ddr_current_freq_clear, NULL);
	return ret;
}
