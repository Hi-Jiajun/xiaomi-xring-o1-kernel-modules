/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA logging interface header reconstructed from
 * xiaomi-modules/mca/mca_common/mca_log.c and verified against OS4 mca_log.ko
 * (MCA_CHARGE_LOG_ID_MAX=8, gendwarfksyms CRC parity).
 */
#ifndef _MCA_COMMON_MCA_LOG_H_
#define _MCA_COMMON_MCA_LOG_H_

#include <linux/types.h>

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca"
#endif

enum mca_charge_log_id_ele {
	MCA_CHARGE_LOG_ID_BASE = 0,
	MCA_CHARGE_LOG_ID_MAX = 8,
};

/* Log IDs verified against OS4.0.5.0 .ko disassembly */
#define MCA_CHARGE_LOG_ID_BUSINESS_CHG	((enum mca_charge_log_id_ele)0)
#define MCA_CHARGE_LOG_ID_THERMAL	((enum mca_charge_log_id_ele)1)
#define MCA_CHARGE_LOG_ID_BATTERY_INFO	((enum mca_charge_log_id_ele)2)
#define MCA_CHARGE_LOG_ID_FG_MASTER_IC	((enum mca_charge_log_id_ele)3)
#define MCA_CHARGE_LOG_ID_FG_SLAVE_IC	((enum mca_charge_log_id_ele)4)
#define MCA_CHARGE_LOG_ID_CP_MASTER_IC	((enum mca_charge_log_id_ele)5)
#define MCA_CHARGE_LOG_ID_CP_SLAVE_IC	((enum mca_charge_log_id_ele)6)
#define MCA_CHARGE_LOG_ID_USCP		((enum mca_charge_log_id_ele)7)

struct mca_log_charge_log_ops {
	int (*dump_log_head)(void *data, char *buf, int size);
	int (*dump_log_context)(void *data, char *buf, int size);
};

void __mca_log_err(const char *format, ...) __printf(1, 2);
void __mca_log_info(const char *format, ...) __printf(1, 2);
void __mca_log_debug(const char *format, ...) __printf(1, 2);
int mca_log_get_charge_boot_mode(void);
void mca_log_charge_log_register(enum mca_charge_log_id_ele type,
	struct mca_log_charge_log_ops *ops, void *data);

#define mca_log_err(fmt, ...) \
	__mca_log_err("[%s]%s:%d " fmt, MCA_LOG_TAG, __func__, __LINE__, ##__VA_ARGS__)
#define mca_log_info(fmt, ...) \
	__mca_log_info("[%s]%s:%d " fmt, MCA_LOG_TAG, __func__, __LINE__, ##__VA_ARGS__)
#define mca_log_debug(fmt, ...) \
	__mca_log_debug("[%s]%s:%d " fmt, MCA_LOG_TAG, __func__, __LINE__, ##__VA_ARGS__)

#endif /* _MCA_COMMON_MCA_LOG_H_ */
