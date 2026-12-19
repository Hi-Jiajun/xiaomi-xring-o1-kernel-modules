/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2019 MediaTek Inc.
 */
#include "gl_os.h"

#if KERNEL_VERSION(5, 4, 0) <= CFG80211_VERSION_CODE
#include <uapi/linux/sched/types.h>
#include <linux/sched/task.h>
#include <linux/cpufreq.h>
#endif
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/of_gpio.h>

#include <linux/pm_qos.h>
#include "precomp.h"

#if (KERNEL_VERSION(5, 10, 0) <= CFG80211_VERSION_CODE)
#include <linux/regulator/consumer.h>
#endif
#include <linux/platform_device.h>
#include <linux/pinctrl/consumer.h>
#include "wlan_pinctrl.h"

#include <linux/interconnect.h>


#if IS_ENABLED(CFG_MTK_WIFI_CONNV3_SUPPORT)
#define RST_PIN_MIN_WAIT_TIME		10 /* ms */
static struct pinctrl *pinctrl_ptr;
#ifdef CFG_XRING_PLAT
static unsigned int g_wakeup_irq_num;
static int g_wakeup_n_gpio;
#endif
static int8_t last_wf_rst_pin_state;
static OS_SYSTIME last_toggle_time;

static int32_t f1_wlan_pinctrl_init(struct mt66xx_chip_info *chip_info);
static int32_t f1_wlan_pinctrl_action(struct mt66xx_chip_info *chip_info,
	enum WLAN_PINCTRL_MSG msg);

struct WLAN_PINCTRL_OPS f1_pinctrl_ops = {
	.init = f1_wlan_pinctrl_init,
	.action = f1_wlan_pinctrl_action,
};
#endif

#if IS_ENABLED(CFG_MTK_WIFI_CONNV3_SUPPORT)
#ifdef CFG_XRING_PLAT
static irqreturn_t pcie_wake_n_isr(int irq, void *arg)
{
	DBGLOG(INIT, INFO, "arg: [0x%px], irqnum:[%d]", arg, irq);
	return IRQ_HANDLED;
}

static void wf_wakeup_init(struct platform_device *pdev)
{
	DBGLOG(INIT, INFO, "Wakeup irq : use mtk\n");
	return;
}

static void wf_wakeup_deinit(struct platform_device *pdev)
{
	DBGLOG(INIT, INFO, "Wakeup un-irq : use mtk\n");
	return;
}
#endif

static int32_t f1_wlan_pinctrl_init(struct mt66xx_chip_info *chip_info)
{
	struct platform_device *pdev;
	int32_t ret = 0;
	kalGetPlatDev(&pdev);

	if (!pdev) {
		DBGLOG(INIT, ERROR,
			"NULL platform_device\n",
			ret);
		ret = -EINVAL;
		goto exit;
	}
#ifdef CFG_XRING_PLAT
	g_wakeup_n_gpio = of_get_named_gpio(pdev->dev.of_node, "wf-wk-gpio", 0);
	if (!gpio_is_valid(g_wakeup_n_gpio)) {
		DBGLOG(INIT, ERROR, "Failed to get wf wk-gpio\n");
		return -1;
	}
	g_wakeup_irq_num = gpio_to_irq(g_wakeup_n_gpio);
	DBGLOG(INIT, INFO, "wf wakeup host irq = %d\n", g_wakeup_irq_num);
#endif
	pinctrl_ptr = devm_pinctrl_get(&pdev->dev);

	if (KAL_IS_ERR(pinctrl_ptr)) {
		ret = PTR_ERR(pinctrl_ptr);
		DBGLOG(INIT, ERROR,
			"devm_pinctrl_get failed, ret=%d.\n",
			ret);
		goto exit;
	}

	last_toggle_time = 0;
	last_wf_rst_pin_state = -1;

	//wlan_pinctrl_action(chip_info, WLAN_PINCTRL_MSG_FUNC_PTA_UART_INIT);

exit:
	return ret;
}


static void ensure_rst_pin_min_wait_time(int8_t state)
{
	OS_SYSTIME current_time = 0;
	uint32_t retry = 0;

	if (last_wf_rst_pin_state == state)
		return;

	while (TRUE) {
		GET_CURRENT_SYSTIME(&current_time);

		if (last_toggle_time == 0)
			break;
		else if (CHECK_FOR_TIMEOUT(current_time,
					   last_toggle_time,
					   RST_PIN_MIN_WAIT_TIME))
			break;

		DBGLOG_LIMITED(INIT, INFO, "retry: %d.\n", retry);
		retry++;
		kalMdelay(1);
	}
	GET_CURRENT_SYSTIME(&last_toggle_time);
	last_wf_rst_pin_state = state;
}

static int32_t f1_wlan_pinctrl_action(struct mt66xx_chip_info *chip_info,
	enum WLAN_PINCTRL_MSG msg)
{
	struct pinctrl_state *pinctrl_state;
	uint8_t *name;
	int32_t ret = 0;
#ifdef CFG_XRING_PLAT
	struct platform_device *pdev;
        kalGetPlatDev(&pdev);
        if (!pdev) {
                DBGLOG(INIT, ERROR, "pdev is NULL\n");
                ret = -EINVAL;
		goto exit;
	}
	enum {WK_HOST_NONE, WK_HOST_ON, WK_HOST_OFF} wk_host = WK_HOST_NONE;
#endif

	if (KAL_IS_ERR(pinctrl_ptr)) {
		DBGLOG(INIT, ERROR, "pinctrl: not inited!\n");
		ret = -EINVAL;
		goto exit;
	}

	switch (msg) {
	case WLAN_PINCTRL_MSG_FUNC_ON:
		name = "wf_rst_on";
		ensure_rst_pin_min_wait_time(1);
		break;
	case WLAN_PINCTRL_MSG_FUNC_OFF:
		name = "wf_rst_off";
		ensure_rst_pin_min_wait_time(0);
		break;
	case WLAN_PINCTRL_MSG_FUNC_PTA_UART_INIT:
		name = "wf_rst_pta_uart_init";
		break;
	case WLAN_PINCTRL_MSG_FUNC_PTA_UART_ON:
		name = "wf_rst_pta_uart_on";
		break;
	case WLAN_PINCTRL_MSG_FUNC_PTA_UART_OFF:
		name = "wf_rst_pta_uart_off";
		break;
#ifdef CFG_XRING_PLAT
	case WLAN_PINCTRL_MSG_FUNC_WK_HOST_ON:
		name = "wf_wk_host_on";
		wk_host = WK_HOST_ON;
		break;
	case WLAN_PINCTRL_MSG_FUNC_WK_HOST_OFF:
		name = "wf_wk_host_off";
		wk_host = WK_HOST_OFF;
		break;
#endif
	default:
		DBGLOG(INIT, ERROR,
			"Unknown msg: %d.\n",
			msg);
		ret = -EINVAL;
		goto exit;
	}

	pinctrl_state = pinctrl_lookup_state(pinctrl_ptr, name);

	if (KAL_IS_ERR(pinctrl_state)) {
		ret = PTR_ERR(pinctrl_state);
		DBGLOG(INIT, ERROR,
			"pinctrl_lookup_state %s, ret=%d.\n",
			name,
			ret);
		goto exit;
	}

	ret = pinctrl_select_state(pinctrl_ptr, pinctrl_state);
	DBGLOG(INIT, INFO,
		"pinctrl_select_state msg[%d][%s], ret: %d.\n",
		msg, name, ret);

#ifdef CFG_XRING_PLAT
	if (wk_host == WK_HOST_ON)
		wf_wakeup_init(pdev);
	if (wk_host == WK_HOST_OFF)
		wf_wakeup_deinit(pdev);
#endif

exit:
	return ret;
}
#endif

#ifdef CFG_XRING_PLAT
/*
 * Clean-room XRING O1 10-core CPU boost path aligned with OS4.0.5.0
 * wlan_drv_gen4m_eap_6639.ko using standard Linux freq_qos / cpufreq /
 * set_cpus_allowed_ptr / sched_setattr APIs (zero closed-source dependencies).
 */
#define F1_UNDEFINED_CPU_FREQ	(-2)
#define F1_CPU_ALL_CORE		(0x3ffU) /* 10 cores: CPU 0..9 */
#define F1_CPU_LITTLE_CORE	(0x00fU) /* CPU 0..3 */
#define F1_CPU_BIG_CORE		(0x0f0U) /* CPU 4..7 */
#define F1_CPU_PRIME_CORE	(0x300U) /* CPU 8..9 */
#define F1_CPU_ALL_NON_01	(0x3fcU) /* CPU 2..9 */
#define F1_CPU_BIG_PRIME	(0x3f0U) /* CPU 4..9 */
#define F1_RPS_LITTLE_CORE	(0x00eU) /* CPU 1..3 */
#define F1_RPS_BIG_CORE		(0x0e0U) /* CPU 5..7 */
#define F1_AUTO_PRIORITY	0U
#define F1_HIGH_PRIORITY	100U

enum ENUM_F1_CPU_BOOST_STATUS {
	ENUM_F1_CPU_BOOST_INIT = 0,
	ENUM_F1_CPU_BOOST_LV0,
	ENUM_F1_CPU_BOOST_LV1,
	ENUM_F1_CPU_BOOST_LV2,
	ENUM_F1_CPU_BOOST_LV3,
	ENUM_F1_CPU_BOOST_NUM
};

static const enum ENUM_F1_CPU_BOOST_STATUS f1_eBoostCpuTable[12] = {
	ENUM_F1_CPU_BOOST_LV0, /* 0 */
	ENUM_F1_CPU_BOOST_LV0, /* 1 */
	ENUM_F1_CPU_BOOST_LV0, /* 2 */
	ENUM_F1_CPU_BOOST_LV0, /* 3 */
	ENUM_F1_CPU_BOOST_LV0, /* 4 */
	ENUM_F1_CPU_BOOST_LV1, /* 5: 250 Mbps */
	ENUM_F1_CPU_BOOST_LV1, /* 6 */
	ENUM_F1_CPU_BOOST_LV1, /* 7 */
	ENUM_F1_CPU_BOOST_LV2, /* 8: 1200 Mbps */
	ENUM_F1_CPU_BOOST_LV3, /* 9: 2000 Mbps */
	ENUM_F1_CPU_BOOST_LV3, /* 10 */
	ENUM_F1_CPU_BOOST_LV3, /* 11 */
};

static struct BOOST_INFO f1_rBoostInfo[ENUM_F1_CPU_BOOST_NUM] = {
	{
		/* ENUM_F1_CPU_BOOST_INIT */
	},
	{
		/* ENUM_F1_CPU_BOOST_LV0 */
		.rCpuInfo = {
			.i4LittleCpuFreq = 0,
			.i4BigCpuFreq = 0,
		},
		.rHifThreadInfo = {
			.u4CpuMask = F1_CPU_ALL_NON_01,
			.u4Priority = F1_AUTO_PRIORITY,
		},
		.rMainThreadInfo = {
			.u4CpuMask = F1_CPU_ALL_NON_01,
			.u4Priority = F1_AUTO_PRIORITY,
		},
		.rRxThreadInfo = {
			.u4CpuMask = F1_CPU_ALL_NON_01,
			.u4Priority = F1_AUTO_PRIORITY,
		},
		.rRxNapiThreadInfo = {
			.u4CpuMask = F1_CPU_ALL_NON_01,
			.u4Priority = F1_AUTO_PRIORITY,
		},
		.u4RpsMap = F1_RPS_LITTLE_CORE,
		.u4ISRMask = F1_CPU_LITTLE_CORE,
		.i4RxRfbRetWorkCpu = -1,
		.i4TxWorkCpu = -1,
		.i4RxWorkCpu = -1,
		.i4RxNapiWorkCpu = -1,
		.i4TxFreeMsduWorkCpu = -1,
		.i4DramBoostLv = 0,
		.fgKeepPcieWakeup = FALSE,
		.u4WfdmaTh = 0,
		.fgWifiNappingForceDis = FALSE,
		.eSkbAllocWorkCoreType = CPU_CORE_LITTLE,
		.eTxFreeSkbWorkCoreType = CPU_CORE_NONE,
	},
	{
		/* ENUM_F1_CPU_BOOST_LV1 */
		.rCpuInfo = {
			.i4LittleCpuFreq = 1000000,
			.i4BigCpuFreq = 1000000,
		},
		.rHifThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_CORE,
			.u4Priority = F1_AUTO_PRIORITY,
		},
		.rMainThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_CORE,
			.u4Priority = F1_AUTO_PRIORITY,
		},
		.rRxThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_CORE,
			.u4Priority = F1_AUTO_PRIORITY,
		},
		.rRxNapiThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_CORE,
			.u4Priority = F1_AUTO_PRIORITY,
		},
		.u4RpsMap = F1_RPS_BIG_CORE,
		.u4ISRMask = F1_CPU_BIG_CORE,
		.i4RxRfbRetWorkCpu = 6,
		.i4TxWorkCpu = 6,
		.i4RxWorkCpu = 7,
		.i4RxNapiWorkCpu = 7,
		.i4TxFreeMsduWorkCpu = 5,
		.i4DramBoostLv = 0,
		.fgKeepPcieWakeup = FALSE,
		.u4WfdmaTh = 0,
		.fgWifiNappingForceDis = TRUE,
		.eSkbAllocWorkCoreType = CPU_CORE_BIG,
		.eTxFreeSkbWorkCoreType = CPU_CORE_BIG,
	},
	{
		/* ENUM_F1_CPU_BOOST_LV2 */
		.rCpuInfo = {
			.i4LittleCpuFreq = 1400000,
			.i4BigCpuFreq = 2000000,
		},
		.rHifThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_CORE,
			.u4Priority = F1_HIGH_PRIORITY,
		},
		.rMainThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_CORE,
			.u4Priority = F1_HIGH_PRIORITY,
		},
		.rRxThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_CORE,
			.u4Priority = F1_HIGH_PRIORITY,
		},
		.rRxNapiThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_CORE,
			.u4Priority = F1_HIGH_PRIORITY,
		},
		.u4RpsMap = F1_RPS_BIG_CORE,
		.u4ISRMask = F1_CPU_BIG_CORE,
		.i4RxRfbRetWorkCpu = 6,
		.i4TxWorkCpu = 6,
		.i4RxWorkCpu = 7,
		.i4RxNapiWorkCpu = 7,
		.i4TxFreeMsduWorkCpu = 5,
		.i4DramBoostLv = 0,
		.fgKeepPcieWakeup = TRUE,
		.u4WfdmaTh = 1,
		.fgWifiNappingForceDis = TRUE,
		.eSkbAllocWorkCoreType = CPU_CORE_BIG,
		.eTxFreeSkbWorkCoreType = CPU_CORE_BIG,
	},
	{
		/* ENUM_F1_CPU_BOOST_LV3 */
		.rCpuInfo = {
			.i4LittleCpuFreq = 1600000,
			.i4BigCpuFreq = 2800000,
		},
		.rHifThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_PRIME,
			.u4Priority = F1_HIGH_PRIORITY,
		},
		.rMainThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_PRIME,
			.u4Priority = F1_HIGH_PRIORITY,
		},
		.rRxThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_PRIME,
			.u4Priority = F1_HIGH_PRIORITY,
		},
		.rRxNapiThreadInfo = {
			.u4CpuMask = F1_CPU_BIG_PRIME,
			.u4Priority = F1_HIGH_PRIORITY,
		},
		.u4RpsMap = F1_RPS_BIG_CORE,
		.u4ISRMask = F1_CPU_PRIME_CORE,
		.i4RxRfbRetWorkCpu = 6,
		.i4TxWorkCpu = 6,
		.i4RxWorkCpu = 7,
		.i4RxNapiWorkCpu = 7,
		.i4TxFreeMsduWorkCpu = 5,
		.i4DramBoostLv = 0,
		.fgKeepPcieWakeup = TRUE,
		.u4WfdmaTh = 2,
		.fgWifiNappingForceDis = TRUE,
		.eSkbAllocWorkCoreType = CPU_CORE_BIG,
		.eTxFreeSkbWorkCoreType = CPU_CORE_BIG,
	},
};

struct f1_wlan_policy {
	struct freq_qos_request qos_req;
	struct list_head list;
	int cpu;
};

#define F1_BCP_BIG_CPU_MIN_KHZ		1900000
#define F1_BCP_BIG_CPU_MAX_KHZ		3000000
#define F1_BCP_LIT_CPU_MIN_KHZ		600000
#define F1_BCP_LIT_CPU_MAX_KHZ		1700000
#define F1_BCP_INIT_SAMPLE_CNT		10U
#define F1_BCP_TUNE_SAMPLE_CNT		5U
#define F1_BCP_OUT_OF_MARGIN_LIMIT	6U

static DEFINE_MUTEX(f1_boost_state_mutex);
static DEFINE_MUTEX(f1_boost_mutex);
static LIST_HEAD(f1_wlan_policy_list);
static enum ENUM_F1_CPU_BOOST_STATUS f1_eCurrBoost = ENUM_F1_CPU_BOOST_INIT;
static enum ENUM_F1_CPU_BOOST_STATUS f1_eLastPolicyBoost = ENUM_F1_CPU_BOOST_INIT;
static struct BOOST_INFO f1_rPolicyBoostInfo;
static uint64_t f1_u8AvgTputMbps;
static uint64_t f1_u8LastTxTotal;
static uint64_t f1_u8LastTxFail;
static uint8_t f1_ucPolicySampleCnt;
static uint8_t f1_ucOutOfMarginCnt;
static atomic_t f1_boost_deinited = ATOMIC_INIT(0);

static void f1_kalResetBoostPolicyLocked(void)
{
	f1_eLastPolicyBoost = ENUM_F1_CPU_BOOST_INIT;
	memset(&f1_rPolicyBoostInfo, 0, sizeof(f1_rPolicyBoostInfo));
	f1_u8AvgTputMbps = 0;
	f1_u8LastTxTotal = 0;
	f1_u8LastTxFail = 0;
	f1_ucPolicySampleCnt = 0;
	f1_ucOutOfMarginCnt = 0;
}

uint32_t f1_kalGetCpuBoostThreshold(void)
{
	return 5;
}

int32_t f1_kalCheckTputLoad(struct ADAPTER *prAdapter,
			    uint32_t u4CurrPerfLevel,
			    uint32_t u4TarPerfLevel,
			    int32_t i4Pending,
			    uint32_t u4Used)
{
	uint32_t pendingTh;
	uint32_t usedTh;

	if (!prAdapter || i4Pending < 0)
		return FALSE;

	pendingTh = CFG_TX_STOP_NETIF_PER_QUEUE_THRESHOLD *
		prAdapter->rWifiVar.u4PerfMonPendingTh / 100;
	usedTh = (HIF_TX_MSDU_TOKEN_NUM / 2) *
		prAdapter->rWifiVar.u4PerfMonUsedTh / 100;

	return (u4TarPerfLevel >= 3 &&
		u4TarPerfLevel < prAdapter->rWifiVar.u4BoostCpuTh &&
		(uint32_t)i4Pending >= pendingTh &&
		u4Used >= usedTh) ? TRUE : FALSE;
}

u_int8_t f1_kalCheckBoostCpuMargin(struct ADAPTER *prAdapter)
{
	struct PERF_MONITOR *prPerMonitor;
	enum ENUM_F1_CPU_BOOST_STATUS eLv;
	uint32_t u4CurrLv;
	uint64_t u8CurMbps, u8Stable, u8Margin, u8Low, u8High;

	if (!prAdapter)
		return FALSE;

	prPerMonitor = &prAdapter->rPerMonitor;
	if (!prPerMonitor->fgPolicyReady)
		return FALSE;

	u4CurrLv = prPerMonitor->u4CurrPerfLevel;
	if (u4CurrLv == 0 || u4CurrLv >= ARRAY_SIZE(f1_eBoostCpuTable))
		return FALSE;

	eLv = f1_eBoostCpuTable[u4CurrLv];
	if (eLv >= ENUM_F1_CPU_BOOST_NUM)
		return FALSE;

	if (f1_rBoostInfo[eLv].rCpuInfo.i4LittleCpuFreq == 0 &&
	    f1_rBoostInfo[eLv].rCpuInfo.i4BigCpuFreq == 0)
		return FALSE;

	u8CurMbps = prPerMonitor->ulThroughput >> 20;
	u8Stable = prPerMonitor->ulStableTput;
	u8Margin = u8Stable / 10;
	u8Low = (u8Stable > u8Margin) ? (u8Stable - u8Margin) : 0;
	u8High = u8Stable + u8Margin;

	if (u8CurMbps > u8Low && u8CurMbps < u8High)
		return TRUE;

	DBGLOG(INIT, TRACE, "Out of Margin, [%llu/%llu/%llu]\n",
	       u8Low, u8CurMbps, u8High);
	return FALSE;
}

void f1_kalSetTaskUtilMinPct(int pid, unsigned int min)
{
	unsigned int blc_1024;
	struct task_struct *p;
	struct sched_attr attr = {};

	if (pid <= 0)
		return;

	attr.sched_policy = -1;
	attr.sched_flags =
		SCHED_FLAG_KEEP_ALL |
		SCHED_FLAG_UTIL_CLAMP |
		SCHED_FLAG_RESET_ON_FORK;

	if (min == 0) {
		attr.sched_util_min = -1;
		attr.sched_util_max = -1;
	} else {
		if (min > 100U)
			min = 100U;
		blc_1024 = (min << 10) / 100U;
		blc_1024 = clamp(blc_1024, 1U, 1024U);
		attr.sched_util_min = (blc_1024 << 10) / 1280U;
		attr.sched_util_max = (blc_1024 << 10) / 1280U;
	}

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (likely(p))
		get_task_struct(p);
	rcu_read_unlock();

	if (likely(p)) {
		(void)sched_setattr(p, &attr);
		put_task_struct(p);
	}
}

void kalSetCpuFreq(int32_t freq, uint32_t set_mask)
{
	int cpu, ret;
	struct cpufreq_policy *policy;
	struct f1_wlan_policy *wReq;

	mutex_lock(&f1_boost_mutex);
	if (atomic_read(&f1_boost_deinited)) {
		mutex_unlock(&f1_boost_mutex);
		return;
	}
	if (list_empty(&f1_wlan_policy_list)) {
		for_each_possible_cpu(cpu) {
			if (cpu < 0 || cpu >= 32)
				continue;
			policy = cpufreq_cpu_get(cpu);
			if (!policy)
				continue;

			wReq = kzalloc(sizeof(*wReq), GFP_KERNEL);
			if (!wReq) {
				cpufreq_cpu_put(policy);
				break;
			}
			wReq->cpu = cpu;

			ret = freq_qos_add_request(&policy->constraints,
						   &wReq->qos_req,
						   FREQ_QOS_MIN, 0);
			cpufreq_cpu_put(policy);
			if (ret < 0) {
				DBGLOG(INIT, WARN,
				       "freq_qos_add_request fail cpu%d ret=%d\n",
				       cpu, ret);
				kfree(wReq);
				continue;
			}

			list_add_tail(&wReq->list, &f1_wlan_policy_list);
		}
	}

	list_for_each_entry(wReq, &f1_wlan_policy_list, list) {
		if (wReq->cpu >= 0 && wReq->cpu < 32 &&
		    ((1U << wReq->cpu) & set_mask))
			freq_qos_update_request(&wReq->qos_req, freq);
	}
	mutex_unlock(&f1_boost_mutex);
}

int kalSetCpuMask(struct task_struct *task, uint32_t set_mask)
{
	int r = -EINVAL;
	struct cpumask cpu_mask;
	int cpu;

	if (!task || set_mask == 0)
		return r;

	if (set_mask == F1_CPU_ALL_CORE) {
		r = set_cpus_allowed_ptr(task, cpu_all_mask);
	} else {
		cpumask_clear(&cpu_mask);
		for_each_possible_cpu(cpu) {
			if (cpu >= 0 && cpu < 32 &&
			    ((1U << cpu) & set_mask))
				cpumask_set_cpu(cpu, &cpu_mask);
		}
		if (!cpumask_empty(&cpu_mask))
			r = set_cpus_allowed_ptr(task, &cpu_mask);
	}
	return r;
}

void f1_kalSetCpuBoost(struct ADAPTER *prAdapter,
		       struct BOOST_INFO *prBoostInfo)
{
	struct GLUE_INFO *prGlueInfo;

	if (!prAdapter || !prBoostInfo)
		return;

	prGlueInfo = prAdapter->prGlueInfo;
	if (!prGlueInfo)
		return;

	kalSetCpuFreq(prBoostInfo->rCpuInfo.i4LittleCpuFreq,
		      F1_CPU_LITTLE_CORE);
	kalSetCpuFreq(prBoostInfo->rCpuInfo.i4BigCpuFreq,
		      F1_CPU_BIG_PRIME);

#if CFG_SUPPORT_MULTITHREAD
	kalSetCpuMask(prGlueInfo->hif_thread,
		      prBoostInfo->rHifThreadInfo.u4CpuMask);
	kalSetCpuMask(prGlueInfo->main_thread,
		      prBoostInfo->rMainThreadInfo.u4CpuMask);
	kalSetCpuMask(prGlueInfo->rx_thread,
		      prBoostInfo->rRxThreadInfo.u4CpuMask);

	f1_kalSetTaskUtilMinPct((int)prGlueInfo->u4HifThreadPid,
				prBoostInfo->rHifThreadInfo.u4Priority);
	f1_kalSetTaskUtilMinPct((int)prGlueInfo->u4TxThreadPid,
				prBoostInfo->rMainThreadInfo.u4Priority);
	f1_kalSetTaskUtilMinPct((int)prGlueInfo->u4RxThreadPid,
				prBoostInfo->rRxThreadInfo.u4Priority);
#else
	kalSetCpuMask(prGlueInfo->main_thread,
		      prBoostInfo->rMainThreadInfo.u4CpuMask);
#endif

#if CFG_SUPPORT_RX_NAPI_THREADED
	if (prGlueInfo->napi_thread) {
		kalSetCpuMask(prGlueInfo->napi_thread,
			      prBoostInfo->rRxNapiThreadInfo.u4CpuMask);
		f1_kalSetTaskUtilMinPct((int)prGlueInfo->u4RxNapiThreadPid,
					prBoostInfo->rRxNapiThreadInfo.u4Priority);
	}
#endif

	kalSetRpsMap(prGlueInfo, prBoostInfo->u4RpsMap);
#if CFG_SUPPORT_TX_FREE_MSDU_WORK
	kalTxFreeMsduWorkSetCpu(prGlueInfo,
				prBoostInfo->i4TxFreeMsduWorkCpu);
#endif
#if CFG_SUPPORT_RETURN_WORK
	kalRxRfbReturnWorkSetCpu(prGlueInfo,
				 prBoostInfo->i4RxRfbRetWorkCpu);
#endif
#if CFG_SUPPORT_TX_WORK
	kalTxWorkSetCpu(prGlueInfo, prBoostInfo->i4TxWorkCpu);
#endif
#if CFG_SUPPORT_RX_WORK
	kalRxWorkSetCpu(prGlueInfo, prBoostInfo->i4RxWorkCpu);
#endif
#if defined(_HIF_PCIE)
	kalSetPcieKeepWakeup(prGlueInfo, prBoostInfo->fgKeepPcieWakeup);
	kalConfigWfdmaTh(prGlueInfo, prBoostInfo->u4WfdmaTh);
	kalConfigWiFiSnappingForceDisable(prGlueInfo,
					  prBoostInfo->fgWifiNappingForceDis);
#endif

	DBGLOG(INIT, INFO,
	       "f1_kalSetCpuBoost CPU[%d:%d] Th[%03x:%03x:%03x][%u:%u:%u] Rps[%03x] Pcie[%u] Wfdma[%u]\n",
	       prBoostInfo->rCpuInfo.i4LittleCpuFreq,
	       prBoostInfo->rCpuInfo.i4BigCpuFreq,
	       prBoostInfo->rHifThreadInfo.u4CpuMask,
	       prBoostInfo->rMainThreadInfo.u4CpuMask,
	       prBoostInfo->rRxThreadInfo.u4CpuMask,
	       prBoostInfo->rHifThreadInfo.u4Priority,
	       prBoostInfo->rMainThreadInfo.u4Priority,
	       prBoostInfo->rRxThreadInfo.u4Priority,
	       prBoostInfo->u4RpsMap,
	       prBoostInfo->fgKeepPcieWakeup,
	       prBoostInfo->u4WfdmaTh);
}

static void f1_kalUpdateBoostInfo(struct ADAPTER *prAdapter)
{
	uint32_t u4CpuFreq = prAdapter->rWifiVar.au4CpuBoostMinFreq * 1000U;
	int i;

	for (i = 0; i < ENUM_F1_CPU_BOOST_NUM; i++) {
		if (f1_rBoostInfo[i].rCpuInfo.i4LittleCpuFreq ==
		    F1_UNDEFINED_CPU_FREQ)
			f1_rBoostInfo[i].rCpuInfo.i4LittleCpuFreq = u4CpuFreq;
		if (f1_rBoostInfo[i].rCpuInfo.i4BigCpuFreq ==
		    F1_UNDEFINED_CPU_FREQ)
			f1_rBoostInfo[i].rCpuInfo.i4BigCpuFreq = u4CpuFreq;
	}
}

int32_t f1_kalBoostCpu(struct ADAPTER *prAdapter,
		       uint32_t u4TarPerfLevel,
		       uint32_t u4BoostCpuTh)
{
	enum ENUM_F1_CPU_BOOST_STATUS eNewBoost;

	(void)u4BoostCpuTh;
	if (!prAdapter || prAdapter->rWifiVar.fgBoostCpuEn == FEATURE_DISABLED)
		return 0;

	mutex_lock(&f1_boost_state_mutex);
	if (atomic_read(&f1_boost_deinited)) {
		mutex_unlock(&f1_boost_state_mutex);
		return 0;
	}

	if (f1_eCurrBoost == ENUM_F1_CPU_BOOST_INIT) {
		f1_eCurrBoost = ENUM_F1_CPU_BOOST_LV0;
		f1_kalUpdateBoostInfo(prAdapter);
		f1_kalSetCpuBoost(prAdapter,
				  &f1_rBoostInfo[ENUM_F1_CPU_BOOST_LV0]);
	}

	if (u4TarPerfLevel >= ARRAY_SIZE(f1_eBoostCpuTable))
		u4TarPerfLevel = ARRAY_SIZE(f1_eBoostCpuTable) - 1;
	eNewBoost = f1_eBoostCpuTable[u4TarPerfLevel];

	if (f1_eCurrBoost != eNewBoost &&
	    eNewBoost < ENUM_F1_CPU_BOOST_NUM) {
		DBGLOG(INIT, INFO, "TputLv:%u BoostLv[%u->%u]\n",
		       u4TarPerfLevel, f1_eCurrBoost, eNewBoost);
		f1_kalSetCpuBoost(prAdapter, &f1_rBoostInfo[eNewBoost]);
		f1_eCurrBoost = eNewBoost;
	}
	mutex_unlock(&f1_boost_state_mutex);

	return 0;
}

void kalBoostCpuInit(struct ADAPTER *prAdapter)
{
	if (!prAdapter)
		return;
	mutex_lock(&f1_boost_state_mutex);
	atomic_set(&f1_boost_deinited, 0);
	f1_eCurrBoost = ENUM_F1_CPU_BOOST_LV0;
	f1_kalResetBoostPolicyLocked();
	f1_kalUpdateBoostInfo(prAdapter);
	f1_kalSetCpuBoost(prAdapter, &f1_rBoostInfo[ENUM_F1_CPU_BOOST_LV0]);
	mutex_unlock(&f1_boost_state_mutex);
}

void kalBoostCpuDeinit(void)
{
	struct f1_wlan_policy *wReq, *tmp;

	mutex_lock(&f1_boost_state_mutex);
	mutex_lock(&f1_boost_mutex);
	atomic_set(&f1_boost_deinited, 1);
	list_for_each_entry_safe(wReq, tmp, &f1_wlan_policy_list, list) {
		freq_qos_remove_request(&wReq->qos_req);
		list_del(&wReq->list);
		kfree(wReq);
	}
	f1_eCurrBoost = ENUM_F1_CPU_BOOST_INIT;
	f1_kalResetBoostPolicyLocked();
	mutex_unlock(&f1_boost_mutex);
	mutex_unlock(&f1_boost_state_mutex);
}

static int32_t f1_kalBoostCpuPolicy(struct ADAPTER *prAdapter)
{
	struct PERF_MONITOR *prPerMonitor;
	uint64_t u8CurTotal, u8CurFail, u8DiffTotal, u8DiffFail, u8Per;
	uint64_t u8CurMbps;

	if (!prAdapter || !prAdapter->rWifiVar.fgBoostCpuPolicyEn)
		return 0;

	prPerMonitor = &prAdapter->rPerMonitor;

	mutex_lock(&f1_boost_state_mutex);
	if (atomic_read(&f1_boost_deinited))
		goto out_unlock;

	if (f1_eCurrBoost >= ENUM_F1_CPU_BOOST_NUM)
		goto out_unlock;

	if (f1_rBoostInfo[f1_eCurrBoost].rCpuInfo.i4BigCpuFreq == 0 &&
	    f1_rBoostInfo[f1_eCurrBoost].rCpuInfo.i4LittleCpuFreq == 0) {
		prPerMonitor->fgPolicyReady = FALSE;
		f1_ucPolicySampleCnt = 0;
		f1_u8AvgTputMbps = 0;
		f1_ucOutOfMarginCnt = 0;
		goto out_unlock;
	}

	u8CurTotal = (uint64_t)prPerMonitor->ulTotalTxSuccessCount +
		     (uint64_t)prPerMonitor->ulTotalTxFailCount;
	u8CurFail = (uint64_t)prPerMonitor->ulTotalTxFailCount;
	u8DiffTotal = (u8CurTotal > f1_u8LastTxTotal) ?
		      (u8CurTotal - f1_u8LastTxTotal) : 0;
	u8DiffFail = (u8CurFail > f1_u8LastTxFail) ?
		     (u8CurFail - f1_u8LastTxFail) : 0;
	u8Per = u8DiffTotal ? (u8DiffFail * 1000ULL / u8DiffTotal) : 0;
	f1_u8LastTxTotal = u8CurTotal;
	f1_u8LastTxFail = u8CurFail;

	if (u8Per > prAdapter->rWifiVar.ucBCPPerTh)
		goto out_unlock;

	if (f1_eLastPolicyBoost != f1_eCurrBoost &&
	    (f1_eCurrBoost == ENUM_F1_CPU_BOOST_LV0 ||
	     !f1_kalCheckBoostCpuMargin(prAdapter))) {
		f1_eLastPolicyBoost = f1_eCurrBoost;
		prPerMonitor->fgPolicyReady = FALSE;
		f1_rPolicyBoostInfo = f1_rBoostInfo[f1_eCurrBoost];
		f1_ucPolicySampleCnt = 0;
		f1_u8AvgTputMbps = 0;
		f1_ucOutOfMarginCnt = 0;
		goto out_unlock;
	}

	u8CurMbps = prPerMonitor->ulThroughput >> 20;
	if (f1_u8AvgTputMbps == 0)
		f1_u8AvgTputMbps = u8CurMbps;
	else
		f1_u8AvgTputMbps = (f1_u8AvgTputMbps >> 1) + (u8CurMbps >> 1);
	f1_ucPolicySampleCnt++;

	if (!prPerMonitor->fgPolicyReady) {
		if (f1_ucPolicySampleCnt >= F1_BCP_INIT_SAMPLE_CNT) {
			prPerMonitor->ulStableTput =
				(unsigned long)((f1_u8AvgTputMbps * 95ULL) / 100ULL);
			prPerMonitor->fgPolicyReady = TRUE;
			f1_ucPolicySampleCnt = 0;
			f1_u8AvgTputMbps = 0;
			f1_ucOutOfMarginCnt = 0;
		}
		goto out_unlock;
	}

	if (f1_kalCheckBoostCpuMargin(prAdapter)) {
		f1_ucOutOfMarginCnt = 0;
	} else if (++f1_ucOutOfMarginCnt >= F1_BCP_OUT_OF_MARGIN_LIMIT) {
		prPerMonitor->fgPolicyReady = FALSE;
		f1_ucOutOfMarginCnt = 0;
		f1_ucPolicySampleCnt = 0;
		f1_u8AvgTputMbps = 0;
		goto out_unlock;
	}

	if (f1_ucPolicySampleCnt >= F1_BCP_TUNE_SAMPLE_CNT) {
		int32_t curBig = f1_rPolicyBoostInfo.rCpuInfo.i4BigCpuFreq;
		int32_t curLit = f1_rPolicyBoostInfo.rCpuInfo.i4LittleCpuFreq;

		if (f1_u8AvgTputMbps > prPerMonitor->ulStableTput) {
			if (curBig > 0) {
				int64_t nextBig = (int64_t)curBig -
					(int64_t)prAdapter->rWifiVar.u4BCPBigCPUDecrementHz;
				if (nextBig < F1_BCP_BIG_CPU_MIN_KHZ)
					nextBig = F1_BCP_BIG_CPU_MIN_KHZ;
				curBig = (int32_t)nextBig;
			}
			if (curLit > 0) {
				int64_t nextLit = (int64_t)curLit -
					(int64_t)prAdapter->rWifiVar.u4BCPLitCPUDecrementHz;
				if (nextLit < F1_BCP_LIT_CPU_MIN_KHZ)
					nextLit = F1_BCP_LIT_CPU_MIN_KHZ;
				curLit = (int32_t)nextLit;
			}
		} else {
			if (curBig > 0) {
				int64_t nextBig = (int64_t)curBig +
					(int64_t)prAdapter->rWifiVar.u4BCPBigCPUIncrementHz;
				if (nextBig > F1_BCP_BIG_CPU_MAX_KHZ)
					nextBig = F1_BCP_BIG_CPU_MAX_KHZ;
				curBig = (int32_t)nextBig;
			}
			if (curLit > 0) {
				int64_t nextLit = (int64_t)curLit +
					(int64_t)prAdapter->rWifiVar.u4BCPLitCPUIncrementHz;
				if (nextLit > F1_BCP_LIT_CPU_MAX_KHZ)
					nextLit = F1_BCP_LIT_CPU_MAX_KHZ;
				curLit = (int32_t)nextLit;
			}
		}

		f1_rPolicyBoostInfo.rCpuInfo.i4BigCpuFreq = curBig;
		f1_rPolicyBoostInfo.rCpuInfo.i4LittleCpuFreq = curLit;
		f1_kalSetCpuBoost(prAdapter, &f1_rPolicyBoostInfo);
		f1_ucPolicySampleCnt = 0;
		f1_u8AvgTputMbps = 0;
	}

out_unlock:
	mutex_unlock(&f1_boost_state_mutex);
	return 0;
}

uint32_t kalGetCpuBoostThreshold(void)
{
	return f1_kalGetCpuBoostThreshold();
}

int32_t kalCheckTputLoad(struct ADAPTER *prAdapter,
			 uint32_t u4CurrPerfLevel,
			 uint32_t u4TarPerfLevel,
			 int32_t i4Pending,
			 uint32_t u4Used)
{
	return f1_kalCheckTputLoad(prAdapter, u4CurrPerfLevel, u4TarPerfLevel,
				   i4Pending, u4Used);
}

u_int8_t kalCheckBoostCpuMargin(struct ADAPTER *prAdapter)
{
	return f1_kalCheckBoostCpuMargin(prAdapter);
}

void kalSetTaskUtilMinPct(int pid, unsigned int min)
{
	f1_kalSetTaskUtilMinPct(pid, min);
}

void kalSetCpuBoost(struct ADAPTER *prAdapter,
		    struct BOOST_INFO *prBoostInfo)
{
	f1_kalSetCpuBoost(prAdapter, prBoostInfo);
}

int32_t kalBoostCpu(struct ADAPTER *prAdapter,
		    uint32_t u4TarPerfLevel,
		    uint32_t u4BoostCpuTh)
{
	return f1_kalBoostCpu(prAdapter, u4TarPerfLevel, u4BoostCpuTh);
}

int32_t kalBoostCpuPolicy(struct ADAPTER *prAdapter)
{
	return f1_kalBoostCpuPolicy(prAdapter);
}

uint32_t kalGetLittleCpuMask(void)
{
	return F1_CPU_LITTLE_CORE;
}

uint32_t kalGetBigCpuMask(void)
{
	return F1_CPU_BIG_CORE;
}
#endif /* CFG_XRING_PLAT */
