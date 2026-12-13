/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MCA_STRATEGY_SOC_LIMIT_H_
#define _MCA_STRATEGY_SOC_LIMIT_H_

#include <linux/types.h>

void soc_limit_process(bool enable, int soc_limit_thre);

#endif /* _MCA_STRATEGY_SOC_LIMIT_H_ */
