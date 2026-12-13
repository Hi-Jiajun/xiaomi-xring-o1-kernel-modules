// SPDX-License-Identifier: GPL-2.0
/*
 * mca_charge_mievent.c
 *
 * mca charge mievent driver (aligned with OS4.0.5.0 63-entry event table)
 *
 * Copyright (c) 2023-2024 Xiaomi Technologies Co., Ltd.
 */
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/module.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <mca/common/mca_charge_mievent.h>
#include <mca/common/mca_event.h>
#include <mca/common/mca_log.h>
#if IS_ENABLED(CONFIG_MIEV)
#include <miev/mievent.h>
#endif

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_charge_mievent"
#endif

#if IS_ENABLED(CONFIG_MIEV)
static DEFINE_SPINLOCK(g_mievent_lock);

static struct mievent_upload_type_plug g_upload_type_plug_info[PLUG_TYPE_MAX_NUM] = {
	[ 0] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[ 1] = { DEFAULT_MAX_COUNT, 0 },
	[ 2] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[ 3] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[ 4] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[ 5] = { DEFAULT_MAX_COUNT, 0 },
	[ 6] = { DEFAULT_MAX_COUNT, 0 },
	[ 7] = { DEFAULT_MAX_COUNT, 0 },
	[ 8] = { DEFAULT_MAX_COUNT, 0 },
	[ 9] = { DEFAULT_MAX_COUNT, 0 },
	[10] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[11] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[12] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[13] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[14] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[15] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[16] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[17] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[18] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[19] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[20] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[21] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[22] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[23] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[24] = { DEFAULT_MAX_COUNT, 0 },
	[25] = { DEFAULT_MAX_COUNT, 0 },
	[26] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[27] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[28] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[29] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[30] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[31] = { DEFAULT_MAX_COUNT, 0 },
	[32] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[33] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[34] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[35] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[36] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[37] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[38] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[39] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[40] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[41] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[42] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[43] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[44] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[45] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[46] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[47] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[48] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[49] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[50] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[51] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[52] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[53] = { LEVEL0_MAX_REPORT_COUNT, 0 },
	[54] = { LEVEL0_MAX_REPORT_COUNT, 0 },
};

static struct mievent_upload_type_time g_upload_type_time_info[TIME_TYPE_MAX_NUM] = {
	[0] = { 0, MINOR_TIMER_S, 0 },
	[1] = { 0, CRITICAL_TIMER_S, 0 },
	[2] = { 0, CRITICAL_TIMER_S, 0 },
	[3] = { 0, BLOCK_TIMER_S, 0 },
	[4] = { 0, BLOCK_TIMER_S, 0 },
	[5] = { 0, BLOCK_TIMER_S, 0 },
	[6] = { 0, BLOCK_TIMER_S, 0 },
	[7] = { 0, MINOR_TIMER_S, 0 },
};

static struct charge_mievent_info g_charge_mievent_info[CHARGE_DFX_MAX_NUM] = {
	[CHARGE_DFX_PD_AUTH_FAILED] = {
		.event_code = 909001004,
		.event_type = "chgErrInfo",
		.event_describe = "PdAuthFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 0,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "adapterId" },
	},
	[CHARGE_DFX_CP_OPEN_FAILED] = {
		.event_code = 909001005,
		.event_type = "chgErrInfo",
		.event_describe = "CpEnFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 1,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "cpId" },
	},
	[CHARGE_DFX_NOT_STANDARD_ADAPTER] = {
		.event_code = 909002001,
		.event_type = "chgErrInfo",
		.event_describe = "NoneStandartChg",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 2,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_RP_SHORT_VBUS_DETECTED] = {
		.event_code = 909002002,
		.event_type = "chgErrInfo",
		.event_describe = "CorrosionDischarge",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 3,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_LPD_DETECTED] = {
		.event_code = 909002003,
		.event_type = "chgErrInfo",
		.event_describe = "LpdDetected",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 4,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "lpdFlag" },
	},
	[CHARGE_DFX_CP_VBUS_OVP] = {
		.event_code = 909002004,
		.event_type = "chgErrInfo",
		.event_describe = "CpVbusOvp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 5,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_CP_IBUS_OCP] = {
		.event_code = 909002005,
		.event_type = "chgErrInfo",
		.event_describe = "CpIbusOcp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 6,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_CP_VBAT_OVP] = {
		.event_code = 909002006,
		.event_type = "chgErrInfo",
		.event_describe = "CpVbatOvp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 7,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "vbat", "vbatMax" },
	},
	[CHARGE_DFX_CP_IBAT_OCP] = {
		.event_code = 909002007,
		.event_type = "chgErrInfo",
		.event_describe = "CpIbatOcp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 8,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_CP_VAC_OVP] = {
		.event_code = 909002008,
		.event_type = "chgErrInfo",
		.event_describe = "CpVacOvp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 9,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_ANTI_BURN_TRIGGERED] = {
		.event_code = 909002012,
		.event_type = "chgStatInfo",
		.event_describe = "AntiBurnTirg",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 10,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "tconn" },
	},
	[CHARGE_DFX_CHG_BROKEN] = {
		.event_code = 909002013,
		.event_type = "chgErrInfo",
		.event_describe = "ChgBroken",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 11,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_SOC_NOT_FULL] = {
		.event_code = 909003002,
		.event_type = "chgErrInfo",
		.event_describe = "SocNotFull",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 12,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 3,
		.para_name = { "vbat", "soc", "rsoc" },
	},
	[CHARGE_DFX_SMART_ENDURANCE_TRIGGERED] = {
		.event_code = 909003004,
		.event_type = "chgStatInfo",
		.event_describe = "SmartEnduraTrig",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 13,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "soc" },
	},
	[CHARGE_DFX_SMART_NAVIGATION_TRIGGERED] = {
		.event_code = 909003006,
		.event_type = "chgStatInfo",
		.event_describe = "SmartNaviTrig",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 14,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "soc" },
	},
	[CHARGE_DFX_ISP_LEVEL_ONE] = {
		.event_code = 909003007,
		.event_type = "chgStatInfo",
		.event_describe = "IspLevelOne",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 15,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "ispLevel" },
	},
	[CHARGE_DFX_ISP_LEVEL_TWO] = {
		.event_code = 909003008,
		.event_type = "chgStatInfo",
		.event_describe = "IspLevelTwo",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 16,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "ispLevel" },
	},
	[CHARGE_DFX_ISP_LEVEL_THREE] = {
		.event_code = 909003009,
		.event_type = "chgErrInfo",
		.event_describe = "IspLevelThree",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 17,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "ispLevel" },
	},
	[CHARGE_DFX_CSD_FLAG] = {
		.event_code = 909003010,
		.event_type = "chgErrInfo",
		.event_describe = "csdFlag",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 18,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "csdFlag" },
	},
	[CHARGE_DFX_SOC_JUMP] = {
		.event_code = 909004001,
		.event_type = "chgErrInfo",
		.event_describe = "socJump",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 19,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 10,
		.para_name = { "preUIsoc", "preRsoc", "uisoc", "rsoc", "temp", "vbat", "online", "current", "fcc", "qmax" },
	},
	[CHARGE_DFX_VBAT_MEAN_SHUTDOWN] = {
		.event_code = 909004002,
		.event_type = "chgStatInfo",
		.event_describe = "vbatMeanShutdown",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 20,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 3,
		.para_name = { "vbat_mean", "current", "temp" },
	},
	[CHARGE_DFX_BATTERY_MISSING] = {
		.event_code = 909005003,
		.event_type = "chgErrInfo",
		.event_describe = "BattLinkerAbsent",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 21,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_CP_TDIE_HOT] = {
		.event_code = 909005004,
		.event_type = "chgStatInfo",
		.event_describe = "CpTdieHot",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 22,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "masterTdie", "slaveTdie" },
	},
	[CHARGE_DFX_VBUS_UVLO] = {
		.event_code = 909005005,
		.event_type = "chgErrInfo",
		.event_describe = "VbusUvlo",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 23,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 3,
		.para_name = { "vbat", "vbus", "aicl" },
	},
	[CHARGE_DFX_LOW_TEMP_DISCHARGING] = {
		.event_code = 909005007,
		.event_type = "chgErrInfo",
		.event_describe = "NotChgInLowTemp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 24,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "tbat" },
	},
	[CHARGE_DFX_HIGH_TEMP_DISCHARGING] = {
		.event_code = 909005008,
		.event_type = "chgErrInfo",
		.event_describe = "NotChgInHighTemp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 25,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "tbat" },
	},
	[CHARGE_DFX_DUAL_BATTERY_MISSING] = {
		.event_code = 909005009,
		.event_type = "chgErrInfo",
		.event_describe = "DualBattLinkerAbsent",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 26,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "status" },
	},
	[CHARGE_DFX_SMART_ENDURANCE_SOC_ERR] = {
		.event_code = 909006010,
		.event_type = "chgErrInfo",
		.event_describe = "SmartEnduraSocErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 27,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "soc" },
	},
	[CHARGE_DFX_SMART_NAVIGATION_SOC_ERR] = {
		.event_code = 909006011,
		.event_type = "chgErrInfo",
		.event_describe = "SmartNaviSocErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 28,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "soc" },
	},
	[CHARGE_DFX_BATTERY_AUTH_FAIL] = {
		.event_code = 909007001,
		.event_type = "chgErrInfo",
		.event_describe = "BattAuthFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 29,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_DUAL_BATTERY_AUTH_FAIL] = {
		.event_code = 909007002,
		.event_type = "chgErrInfo",
		.event_describe = "ChgBattAuthFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 30,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "status" },
	},
	[CHARGE_DFX_ANTIBURN_ERR] = {
		.event_code = 909009003,
		.event_type = "chgErrInfo",
		.event_describe = "AntiFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 31,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_BATTERY_OVER_VOLTAGE] = {
		.event_code = 909010002,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryOverVoltage",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 32,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "targetVoltage", "vbat", "cycleCnt", "chgMode" },
	},
	[CHARGE_DFX_WLS_FASTCHG_FAIL] = {
		.event_code = 909011001,
		.event_type = "chgErrInfo",
		.event_describe = "WlsFastChgFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 33,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_FOD_LOW_POWER] = {
		.event_code = 909011002,
		.event_type = "chgErrInfo",
		.event_describe = "WlsQLow",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 34,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "chgQbase", "chgQreal" },
	},
	[CHARGE_DFX_WLS_RX_OTP] = {
		.event_code = 909012001,
		.event_type = "chgErrInfo",
		.event_describe = "WlsRxOTP",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 35,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "chgRxtemp" },
	},
	[CHARGE_DFX_WLS_RX_OVP] = {
		.event_code = 909012002,
		.event_type = "chgErrInfo",
		.event_describe = "WlsRxOVP",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 36,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_RX_OCP] = {
		.event_code = 909012003,
		.event_type = "chgErrInfo",
		.event_describe = "WlsRxOCP",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 37,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_TRX_FOD] = {
		.event_code = 909012004,
		.event_type = "chgErrInfo",
		.event_describe = "WlsTrxFod",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 38,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_TRX_OCP] = {
		.event_code = 909012005,
		.event_type = "chgErrInfo",
		.event_describe = "WlsTrxOCP",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 39,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_TRX_UVLO] = {
		.event_code = 909012006,
		.event_type = "chgErrInfo",
		.event_describe = "WlsTrxUVLO",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 40,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_TRX_IIC_ERR] = {
		.event_code = 909013001,
		.event_type = "chgErrInfo",
		.event_describe = "WlsTrxI2cErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 41,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_RX_IIC_ERR] = {
		.event_code = 909013004,
		.event_type = "chgErrInfo",
		.event_describe = "WlsRxI2cErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 42,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_CHARGE_SLOWLY] = {
		.event_code = 909001006,
		.event_type = "chgStatInfo",
		.event_describe = "ChargeSlowly",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 43,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 5,
		.para_name = { "maxPower", "initialRm", "endRm", "initialSoc", "endSoc" },
	},
	[CHARGE_DFX_NON_STANDARD_CHARGER] = {
		.event_code = 909001007,
		.event_type = "chgStatInfo",
		.event_describe = "NonStandardCharger",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 44,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "chgType" },
	},
	[CHARGE_DFX_BATTERY_OCD] = {
		.event_code = 909014003,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryOcd",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 45,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 13,
		.para_name = { "ocdCount", "ocdLastCycle", "hocdCount", "hocdLastCycle", "uiSoc", "voltage", "temp", "LastOcdVoltage", "LastOcdCurrent", "LastOcdTemp", "LastHocdVoltage", "LastHocdCurrent", "LastHocdTemp" },
	},
	[CHARGE_DFX_BATTERY_CUV] = {
		.event_code = 909014004,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryCuv",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 46,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 13,
		.para_name = { "cuvCount", "cuvLastCycle", "hcuvCount", "hcuvLastCycle", "uiSoc", "voltage", "temp", "LastCuvVoltage", "LastCuvCurrent", "LastCuvTemp", "LastHcuvVoltage", "LastHcuvCurrent", "LastHcuvTemp" },
	},
	[CHARGE_DFX_BATTERY_SCD] = {
		.event_code = 909014005,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryScd",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 47,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 5,
		.para_name = { "hscdCount", "hscdLastCycle", "LastHscdVoltage", "LastHscdCurrent", "LastHscdTemp" },
	},
	[CHARGE_DFX_BATTERY_COV] = {
		.event_code = 909014006,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryCov",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 48,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 8,
		.para_name = { "covCount", "covLastCycle", "hcovCount", "hcovLastCycle", "uiSoc", "voltage", "current", "temp" },
	},
	[CHARGE_DFX_BATTERY_OCC] = {
		.event_code = 909014007,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryOcc",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 49,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 8,
		.para_name = { "occCount", "occLastCycle", "hoccCount", "hoccLastCycle", "uiSoc", "voltage", "current", "temp" },
	},
	[CHARGE_DFX_RM_FCC_ERR] = {
		.event_code = 909014027,
		.event_type = "chgErrInfo",
		.event_describe = "rmFccErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 50,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 8,
		.para_name = { "rsoc", "uiSoc", "vbat", "temp", "rm", "lastRm", "fcc", "lastFcc" },
	},
	[CHARGE_DFX_BATTERY_CYCLECOUNT] = {
		.event_code = 909003001,
		.event_type = "chgStatInfo",
		.event_describe = "chgBattCycle",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = 0,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "cycleCnt" },
	},
	[CHARGE_DFX_FG_IIC_ERR] = {
		.event_code = 909005001,
		.event_type = "chgErrInfo",
		.event_describe = "FgI2cErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = 1,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "soc" },
	},
	[CHARGE_DFX_CP_ABSENT] = {
		.event_code = 909005002,
		.event_type = "chgErrInfo",
		.event_describe = "CpI2cErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = 2,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "masterOk", "slaveOk" },
	},
	[CHARGE_DFX_VBAT_SOC_NOT_MATCH] = {
		.event_code = 909006001,
		.event_type = "chgErrInfo",
		.event_describe = "VbatSocNotMatch",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = 3,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 3,
		.para_name = { "vbat", "soc", "cycleCnt" },
	},
	[CHARGE_DFX_BATTERY_TEMP_HOT] = {
		.event_code = 909009001,
		.event_type = "chgStatInfo",
		.event_describe = "TbatHot",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = 4,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "tbat", "tbatMax", "isCharging", "tboard" },
	},
	[CHARGE_DFX_BATTERY_TEMP_COLD] = {
		.event_code = 909009002,
		.event_type = "chgStatInfo",
		.event_describe = "TbatCold",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = 5,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "tbat", "tbatMin", "isCharging", "tboard" },
	},
	[CHARGE_DFX_DUAL_VBAT_DIFF] = {
		.event_code = 909014002,
		.event_type = "chgStatInfo",
		.event_describe = "DualVbatDiff",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = 6,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "chgBaseBattVol", "chgFlipBattVol" },
	},
	[CHARGE_DFX_WLS_MAG_CASE_ATTACH] = {
		.event_code = 909011003,
		.event_type = "chgStatInfo",
		.event_describe = "WlsMagCaseAttach",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = 7,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_POGO_VIN_ERR] = {
		.event_code = 909020001,
		.event_type = "chgErrInfo",
		.event_describe = "PogoVinErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 51,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "vin" },
	},
	[CHARGE_DFX_POGO_NTC_ERR] = {
		.event_code = 909020002,
		.event_type = "chgErrInfo",
		.event_describe = "PogoNtcErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 52,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "ntc" },
	},
	[CHARGE_DFX_POGO_CHG_ERR] = {
		.event_code = 909020003,
		.event_type = "chgErrInfo",
		.event_describe = "PogoChgErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 53,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "vin", "ntc", "soc", "battTemp" },
	},
	[CHARGE_DFX_POGO_CHG_LIMIT_ERR] = {
		.event_code = 909020004,
		.event_type = "chgErrInfo",
		.event_describe = "PogoChgLimitErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = 54,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "vin", "ntc", "soc", "battTemp" },
	},
};

static_assert(sizeof(struct charge_mievent_info) == 560);
static_assert(sizeof(g_charge_mievent_info) == 63 * 560);
static_assert(sizeof(g_upload_type_plug_info) == 55 * 8);
static_assert(sizeof(g_upload_type_time_info) == 8 * 16);

void mca_charge_mievent_report(int event_index, void *data, int size)
{
#ifdef CONFIG_FACTORY_BUILD
	return;
#endif
	const struct charge_mievent_info *mievent;
	struct misight_mievent *event = NULL;
	struct mca_event_notify_data n_data = { 0 };
	unsigned long flags;
	int g_index;
	bool is_report = false;
	time64_t time_now;
	int *param;
	char **string;
	int i;

	if (event_index < 0 || event_index >= CHARGE_DFX_MAX_NUM) {
		mca_log_err("event_index[%d] invalid\n", event_index);
		return;
	}

	mievent = &g_charge_mievent_info[event_index];
	if (size != mievent->data_count || mievent->data_count < 0 ||
	    mievent->data_count > MIEVENT_PARA_MAX_COUNT) {
		mca_log_err("event[%d] param size %d invalid (expect %d)\n",
			    event_index, size, mievent->data_count);
		return;
	}
	if (size && !data) {
		mca_log_err("event[%d] param null invalid\n", event_index);
		return;
	}

	g_index = mievent->type_index;
	spin_lock_irqsave(&g_mievent_lock, flags);
	if (mievent->upload_type == MIEVENT_UPLOAD_TYPE_PLUG) {
		if (g_index >= 0 && g_index < PLUG_TYPE_MAX_NUM) {
			if (g_upload_type_plug_info[g_index].count <
			    g_upload_type_plug_info[g_index].max_count)
				is_report = true;
			if (g_upload_type_plug_info[g_index].count < INT_MAX)
				g_upload_type_plug_info[g_index].count++;
		}
	} else if (mievent->upload_type == MIEVENT_UPLOAD_TYPE_TIME) {
		if (g_index >= 0 && g_index < TIME_TYPE_MAX_NUM) {
			time_now = ktime_get_boottime_seconds();
			if (!g_upload_type_time_info[g_index].count ||
			    time_now - g_upload_type_time_info[g_index].time_last >=
			    g_upload_type_time_info[g_index].time_interval) {
				is_report = true;
				g_upload_type_time_info[g_index].time_last = time_now;
			}
			if (g_upload_type_time_info[g_index].count < INT_MAX)
				g_upload_type_time_info[g_index].count++;
		}
	}
	spin_unlock_irqrestore(&g_mievent_lock, flags);

	if (!is_report)
		return;

	mca_log_err("event_code[%d][%s] must report fault\n",
		    mievent->event_code, mievent->event_describe);
	n_data.event = "MCA_LOG_FULL_EVENT";
	n_data.event_len = 18;
	mca_event_report_uevent(&n_data);

	event = cdev_tevent_alloc(mievent->event_code);
	if (!event) {
		mca_log_err("cdev_tevent_alloc failed\n");
		return;
	}

	cdev_tevent_add_str(event, mievent->event_type, mievent->event_describe);
	switch (mievent->data_type) {
	case MIEVENT_DATA_TYPE_INT:
		param = (int *)data;
		for (i = 0; i < mievent->data_count; i++)
			cdev_tevent_add_int(event, mievent->para_name[i], param[i]);
		break;
	case MIEVENT_DATA_TYPE_STRING:
		string = (char **)data;
		for (i = 0; i < mievent->data_count; i++) {
			if (!string[i])
				continue;
			if (strnlen(string[i], MIEVENT_STRING_MAX_LEN) >= MIEVENT_STRING_MAX_LEN) {
				mca_log_err("[%s] string len overflow\n", mievent->para_name[i]);
				continue;
			}
			cdev_tevent_add_str(event, mievent->para_name[i], string[i]);
		}
		break;
	case MIEVENT_DATA_TYPE_NULL:
	default:
		break;
	}

	cdev_tevent_write(event);
	cdev_tevent_destroy(event);
}
EXPORT_SYMBOL_GPL(mca_charge_mievent_report);

void mca_charge_mievent_set_state(enum charge_mievent_state_ele state, int value)
{
#ifdef CONFIG_FACTORY_BUILD
	return;
#endif
	const struct charge_mievent_info *mievent;
	unsigned long flags;
	int i;

	switch (state) {
	case MIEVENT_STATE_PLUG:
		if (value) {
			mca_log_info("don't plug out can't reset fault status\n");
			return;
		}
		spin_lock_irqsave(&g_mievent_lock, flags);
		for (i = 0; i < PLUG_TYPE_MAX_NUM; i++)
			g_upload_type_plug_info[i].count = 0;
		spin_unlock_irqrestore(&g_mievent_lock, flags);
		break;
	case MIEVENT_STATE_END:
		if (value < 0 || value >= CHARGE_DFX_MAX_NUM) {
			mca_log_err("event_index[%d] invalid\n", value);
			return;
		}
		mievent = &g_charge_mievent_info[value];
		spin_lock_irqsave(&g_mievent_lock, flags);
		if (mievent->upload_type == MIEVENT_UPLOAD_TYPE_PLUG &&
		    mievent->type_index >= 0 && mievent->type_index < PLUG_TYPE_MAX_NUM) {
			g_upload_type_plug_info[mievent->type_index].count = 0;
		} else if (mievent->upload_type == MIEVENT_UPLOAD_TYPE_TIME &&
			   mievent->type_index >= 0 && mievent->type_index < TIME_TYPE_MAX_NUM) {
			g_upload_type_time_info[mievent->type_index].time_last = 0;
			g_upload_type_time_info[mievent->type_index].count = 0;
		}
		spin_unlock_irqrestore(&g_mievent_lock, flags);
		break;
	default:
		break;
	}
}
EXPORT_SYMBOL_GPL(mca_charge_mievent_set_state);
#else
void mca_charge_mievent_report(int event_index, void *data, int size) {}
EXPORT_SYMBOL_GPL(mca_charge_mievent_report);
void mca_charge_mievent_set_state(enum charge_mievent_state_ele state, int value) {}
EXPORT_SYMBOL_GPL(mca_charge_mievent_set_state);
#endif

MODULE_DESCRIPTION("mca charge mievent");
MODULE_AUTHOR("lvxiaofeng@xiaomi.com");
MODULE_LICENSE("GPL v2");
