/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024 Xiaomi Technologies Co., Ltd.
 * Verified against OS4.0.5.0 mca_smart_charge.ko.
 */
#ifndef __SMART_CHG_CLASS_H__
#define __SMART_CHG_CLASS_H__

#include <linux/types.h>

enum mca_smartchg_if_chg_type {
	MCA_SMARTCHG_IF_CHG_TYPE_BUCK = 0,
	MCA_SMARTCHG_IF_CHG_TYPE_QC = 1,
	MCA_SMARTCHG_IF_CHG_TYPE_WL_BUCK = 2,
	MCA_SMARTCHG_IF_CHG_TYPE_WL_QC = 3,
	MCA_SMARTCHG_IF_CHG_TYPE_JEITA = 4,
	MCA_SMARTCHG_IF_CHG_TYPE_THERMAL = 5,
	MCA_SMARTCHG_IF_CHG_TYPE_END = 6,
};

struct mca_smartchg_if_ops {
	enum mca_smartchg_if_chg_type type;
	void *data;
	int (*set_delta_fv)(void *data, int effective_result);
	int (*set_delta_ichg)(void *data, int effective_result);
	int (*set_soc_limit_sts)(void *data, int enable);
	int (*set_pwr_boost_sts)(void *data, int enable);
	int (*set_wls_quiet_sts)(void *data, int enable);
	int (*set_wls_super_sts)(void *data, int enable);
	int (*update_baa_para)(void *data, char *baa_para, int ffc_size, int normal_size);
};

struct smart_basp_header {
	uint32_t checksum;
	int type;
	int total_len;
	int jeita_ffc_term_size;
	int jeita_normal_term_size;
	int wired_ffc_size;
	int wired_normal_size;
	int wls_ffc_size;
	int wls_normal_size;
};

struct smart_batt_temp_range {
	int idx;
	int min;
	int max;
};

struct smart_batt_jeita_term_para {
	struct smart_batt_temp_range t_range;
	int vterm;
	int iterm;
};

struct smart_batt_spec_curve {
	int mv;
	int ma_h;
	int ma_l;
};

struct smart_batt_spec {
	int type;
	int ffc;
	struct smart_batt_temp_range t_range;
	int step_size;
	struct smart_batt_spec_curve *steps;
};

int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops);
void mca_smartchg_set_scene(int scene);
int mca_smartchg_get_scene(void);
void mca_smartchg_set_board_temp(int board_temp);
int mca_smartchg_get_board_temp(void);
int mca_smartchg_is_extreme_cold_enabled(void);
int mca_smartchg_get_limit_soc(void);

#endif /* __SMART_CHG_CLASS_H__ */
