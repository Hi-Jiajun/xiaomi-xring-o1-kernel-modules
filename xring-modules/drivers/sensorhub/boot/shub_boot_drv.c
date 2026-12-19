// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2022-2025, X-Ring technologies Inc., All rights reserved.
 */

#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <soc/xring/display/panel_event_notifier.h>
#include <soc/xring/sensorhub/ipc/shub_ipc_drv.h>
#include <soc/xring/sensorhub/shub_boot_prepare.h>
#include <soc/xring/sensorhub/shub_notifier.h>
#include <soc/xring/sensorhub/shub_time_sync.h>
#include <soc/xring/securelib/securec.h>
#include <soc/xring/dfx_switch.h>
#include <dt-bindings/xring/platform-specific/sensorhub_ddr_layout.h>
#include <dt-bindings/xring/platform-specific/fcm_acpu_address_map.h>
#include <dt-bindings/xring/platform-specific/ipc_cmds_sh_ap.h>
#include <dt-bindings/xring/platform-specific/ipc_tags_sh_ap.h>
#include <dt-bindings/xring/platform-specific/ipc_resource.h>
#include <dt-bindings/xring/platform-specific/sensorhub_dfx.h>
#include <dt-bindings/xring/platform-specific/lpis_actrl.h>
#include <asm/io.h>
#include "firq.h"
#include "shub_dfx_priv.h"

enum {
	SH_BOOT_EN = 1,
	AP_WAKEUP_SH,
	SH_BOOT_STATE
};

#define AP_SR_IPC_CHN_SH        IPC_VC_AO_NS_SH_AP_DEFAULT
#define SH_BOOT_FIRQ_CHANNEL    2
#define SH_BOOT_IPC_RETRY_MAX   10
#define SH_BOOT_LPCTRL_IPC_TAG  0x17
#define SH_BOOT_LPCTRL_IPC_CMD  5
#define SH_SCREEN_IPC_TAG       0x12
#define SH_SCREEN_CMD_ON        3
#define SH_SCREEN_CMD_OFF       4
#define SH_FIRQ_BOOT_READY_BIT  BIT(0)
#define SH_FIRQ_OS_READY_BIT    BIT(1)
#define SH_FIRQ_ALL_READY_BIT   BIT(2)

enum {
	SHUB_BOOT_STATE_IDLE = 0,
	SHUB_BOOT_STATE_BUSY = 1,
	SHUB_BOOT_STATE_PROBED = 2,
};

static struct ipc_notifier_info g_sh_boot_msg;
static uint32_t g_sh_boot_state;
static void *g_panel_cookie;
static atomic_t g_shub_drv_state = ATOMIC_INIT(SHUB_BOOT_STATE_IDLE);

static int aoc_power_sync_reg_reset(void)
{
	uint32_t addr;
	uint32_t val;
	void __iomem *baseaddr;

	addr = get_shub_regs_addr("sh_aoc_on");
	if (addr == 0) {
		pr_err("%s get null addr\n", __func__);
		return -ENOENT;
	}

	baseaddr = ioremap(addr, SH_XRISP_AP_CAM_POWER_STATUS_SIZE);
	if (unlikely(baseaddr == NULL)) {
		pr_err("aoc reg iomap failed");
		return -ENOMEM;
	}

	val = SH_XRISP_SH_CAM_POWER_STATUS_IDLE & SH_XRISP_SH_CAM_POWER_STATUS_MASK;
	val |= (SH_XRISP_SH_CAM_POWER_STATUS_MASK << SH_XRISP_AP_CAM_ACTRL_BMRW_SHIFT);
	writel(val, baseaddr);
	pr_info("set aoc power sync_reg[%ld]=[0x%x]", SH_XRISP_SH_CAM_POWER_STATUS_MASK, val);

	val = SH_XRISP_SH_CAM_POWER_STATUS_IDLE & SH_XRISP_SH_CAM_CRASH_STATUS_MASK;
	val |= (SH_XRISP_SH_CAM_CRASH_STATUS_MASK << SH_XRISP_AP_CAM_ACTRL_BMRW_SHIFT);
	writel(val, baseaddr);
	pr_info("set aoc power sync_reg[%ld]=[0x%x]", SH_XRISP_SH_CAM_CRASH_STATUS_MASK, val);

	iounmap(baseaddr);
	return 0;
}

static void shub_wdt_sw_init(void)
{
	bool flag = is_switch_on(SWITCH_SHUB_WDT);
	struct sh_bsp_dts *bsp_dts = shub_get_bsp_dts();

	if (!bsp_dts) {
		pr_err("bsp_dts is null\n");
		return;
	}

	WRITE_ONCE(bsp_dts->wdt_switch, flag ? 1 : 0);
	pr_warn("%s flag=%u\n", __func__, flag);
}

static int shub_boot_atomic_ipc_cb(struct ipc_pkt *pkt, uint16_t tag, uint8_t cmd, void *arg)
{
	int ret = 0;
	int data = *(uint32_t *)pkt->data;
	uint8_t recovery_state = 0;

	pr_warn("sh boot base ipc_cb tag = 0x%x, cmd = 0x%x, data = 0x%x!\n", tag, cmd, data);
	if ((tag == TAG_SH_PM_AP_SR) && (cmd == CMD_SH_BOOT_STATE)) {
		recovery_state = (uint8_t)(data >> SH_RECOVERY_MESSAGE_PART_SHIFT);
		data = data & SH_BOOT_MESSAGE_PART_MASK;
		ret = shub_boot_atomic_notifier_call_chain(data);
		pr_info("sh boot recovery_state=0x%x\n", recovery_state);
		if (recovery_state == FLAG_SH_ALL_READY)
			recovery_msg_handler(ACTION_SH_RECOVERY_ALL_READY);

		pr_warn("sh boot state=0x%x,ret=%d!\n", data, ret);
	}
	return ret;
}

static void notifier_blank_unblank_callcack(
	enum xring_panel_event_tag tag,
	struct xring_panel_event_notification *notification,
	void *client_data)
{
	int ret;

	(void)tag;
	(void)client_data;
	if (!notification)
		return;

	if (notification->type == DRM_PANEL_EVENT_BLANK) {
		ret = sh_ipc_send_msg_async(AP_SR_IPC_CHN_SH, SH_SCREEN_IPC_TAG,
					    SH_SCREEN_CMD_OFF, NULL, 0, NULL, NULL);
		if (ret < 0)
			pr_err("[shub_boot]:screen off notify failed,ret=%x\n", ret);
	} else if (notification->type == DRM_PANEL_EVENT_UNBLANK) {
		ret = sh_ipc_send_msg_async(AP_SR_IPC_CHN_SH, SH_SCREEN_IPC_TAG,
					    SH_SCREEN_CMD_ON, NULL, 0, NULL, NULL);
		if (ret < 0)
			pr_err("[shub_boot]:screen on notify failed,ret=%x\n", ret);
	} else {
		pr_err("[shub_boot]:unsupported notifier type: %d\n",
		       notification->type);
	}
}

static int shub_boot_atomic_firq_cb(uint32_t buf_addr, uint32_t buf_size)
{
	int ret = 0;

	pr_warn("[shub_boot]:boot fq cb var=%u len=%u\n", buf_addr, buf_size);
	if (buf_addr & SH_FIRQ_BOOT_READY_BIT) {
		WRITE_ONCE(g_sh_boot_state, buf_addr);
		ret = shub_boot_atomic_notifier_call_chain(1);
		if (buf_addr & SH_FIRQ_ALL_READY_BIT)
			recovery_msg_handler(ACTION_SH_RECOVERY_ALL_READY);
		pr_warn("[shub_boot]:boot rc state=%u ntf ret=%d\n",
			(unsigned int)(buf_addr & SH_FIRQ_ALL_READY_BIT), ret);
		return ret;
	}

	if (buf_addr & SH_FIRQ_OS_READY_BIT) {
		recovery_msg_handler(ACTION_SH_RECOVERY_OS_READY);
		return 0;
	}

	pr_warn("[shub_boot]:undef boot fq msg=%u\n", buf_addr);
	return 0;
}

static int shub_boot_probe(struct platform_device *pdev)
{
	void *cookie;
	int ret = 0;
	int i;

	if (!pdev)
		return -EINVAL;

	if (atomic_cmpxchg_acquire(&g_shub_drv_state, SHUB_BOOT_STATE_IDLE,
				   SHUB_BOOT_STATE_BUSY) != SHUB_BOOT_STATE_IDLE)
		return -EBUSY;

	WRITE_ONCE(g_sh_boot_state, 0);
	shub_wdt_sw_init();

	ret = firq_sh_recv_cb_register(SH_BOOT_FIRQ_CHANNEL, shub_boot_atomic_firq_cb);
	if (ret != 0) {
		pr_warn("[shub_boot]:reg fq cb nok=%d!\n", ret);
		goto _err_node;
	}

	g_sh_boot_msg.callback = shub_boot_atomic_ipc_cb;
	g_sh_boot_msg.arg = NULL;
	ret = sh_register_recv_notifier(IPC_VC_AO_NS_SH_AP_DEFAULT,
		TAG_SH_PM_AP_SR, &g_sh_boot_msg);
	if (ret != 0) {
		pr_warn("register ipc notifier err, ret = %d!\n", ret);
		firq_sh_recv_cb_unregister(SH_BOOT_FIRQ_CHANNEL);
		goto _err_node;
	}

	sh_log_ddr_rd_ptr_init();
	shub_timesync_init();
	shub_timesync_start();

	for (i = 0; i < SH_BOOT_IPC_RETRY_MAX; i++) {
		ret = sh_ipc_send_msg_sync(AP_SR_IPC_CHN_SH, SH_BOOT_LPCTRL_IPC_TAG,
					   SH_BOOT_LPCTRL_IPC_CMD, NULL, 0);
		if (ret == -EAGAIN || ret == -EBUSY) {
			if (i + 1 < SH_BOOT_IPC_RETRY_MAX)
				usleep_range(1000, 1500);
			continue;
		}
		break;
	}
	if (ret < 0) {
		pr_err("[shub_boot]:ap->lpctrl ipc failed, ret=%d\n", ret);
		sh_unregister_recv_notifier(IPC_VC_AO_NS_SH_AP_DEFAULT,
			TAG_SH_PM_AP_SR, &g_sh_boot_msg);
		firq_sh_recv_cb_unregister(SH_BOOT_FIRQ_CHANNEL);
		sh_timesync_cancel();
		goto _err_node;
	}

	if (aoc_power_sync_reg_reset())
		pr_err("[shub_boot]:shub aoc reset reg failed!\n");
	else
		pr_info("[shub_boot]:shub aoc reset reg success!\n");

	cookie = xring_dsi_panel_event_notifier_register_with_id(
		XRING_PANEL_EVENT_TAG_PRIMARY,
		XRING_PANEL_EVENT_CLIENT_SENSORHUB_NOTIFIER,
		DSI_PANEL_ID_PRIMARY,
		notifier_blank_unblank_callcack,
		NULL);
	if (IS_ERR_OR_NULL(cookie)) {
		pr_warn("[shub_boot]:panel event notifier register failed\n");
		WRITE_ONCE(g_panel_cookie, NULL);
	} else {
		smp_store_release(&g_panel_cookie, cookie);
	}

	atomic_set_release(&g_shub_drv_state, SHUB_BOOT_STATE_PROBED);
	pr_info("[shub_boot]:shub boot probe end. ret:%d\n", ret);
	return ret;

_err_node:
	WRITE_ONCE(g_sh_boot_state, 0);
	atomic_set_release(&g_shub_drv_state, SHUB_BOOT_STATE_IDLE);
	pr_info("[shub_boot]:shub boot probe end. ret:%d\n", ret);
	return ret;
}

static void shub_boot_remove(struct platform_device *pdev)
{
	void *cookie;
	int ret = 0;

	(void)pdev;
	if (atomic_cmpxchg_acquire(&g_shub_drv_state, SHUB_BOOT_STATE_PROBED,
				   SHUB_BOOT_STATE_BUSY) != SHUB_BOOT_STATE_PROBED)
		return;
	smp_mb();

	cookie = xchg(&g_panel_cookie, NULL);
	if (!IS_ERR_OR_NULL(cookie))
		xring_panel_event_notifier_unregister(cookie);

	ret = firq_sh_recv_cb_unregister(SH_BOOT_FIRQ_CHANNEL);
	if (ret != 0)
		pr_warn("[shub_boot]:unreg fq cb nok=%d\n", ret);

	ret = sh_unregister_recv_notifier(IPC_VC_AO_NS_SH_AP_DEFAULT,
		TAG_SH_PM_AP_SR, &g_sh_boot_msg);
	if (ret != 0)
		pr_warn("unregister ipc notifier err,ret = %d!\n", ret);
	sh_timesync_cancel();
	WRITE_ONCE(g_sh_boot_state, 0);
	atomic_set_release(&g_shub_drv_state, SHUB_BOOT_STATE_IDLE);

	pr_info("[shub_boot]:shub boot remove end!\n");
}

#if IS_ENABLED(CONFIG_PM_SLEEP)
static int shub_boot_suspend(struct device *dev)
{
	int ret = 0;

	if (!dev)
		return -EINVAL;
	if (atomic_read_acquire(&g_shub_drv_state) != SHUB_BOOT_STATE_PROBED)
		return 0;

	sh_timesync_cancel();

	dev_info(dev, "%s s\n", __func__);
	ret = sh_ipc_send_msg_sync(AP_SR_IPC_CHN_SH, TAG_SH_PM_AP_SR, CMD_SH_PM_AP_SR_OFF, NULL, 0);
	if (ret < 0)
		dev_err(dev, "Acore suspend: ap->sh ipc failed,ret=%x\n", ret);

	dev_info(dev, "%s e\n", __func__);
	return 0;
}

static int shub_boot_resume(struct device *dev)
{
	int ret = 0;

	if (!dev)
		return -EINVAL;
	if (atomic_read_acquire(&g_shub_drv_state) != SHUB_BOOT_STATE_PROBED)
		return 0;

	shub_timesync_start();
	smp_mb();
	if (atomic_read_acquire(&g_shub_drv_state) != SHUB_BOOT_STATE_PROBED) {
		sh_timesync_cancel();
		return 0;
	}

	dev_info(dev, "%s s\n", __func__);
	ret = sh_ipc_send_msg_sync(AP_SR_IPC_CHN_SH, TAG_SH_PM_AP_SR, CMD_SH_PM_AP_SR_ON, NULL, 0);
	if (ret < 0)
		dev_err(dev, "Acore resume: ap->sh ipc failed,ret=%x\n", ret);

	dev_info(dev, "%s e\n", __func__);
	return 0;
}

#endif

static SIMPLE_DEV_PM_OPS(shub_boot_pm_ops, shub_boot_suspend, shub_boot_resume);

static const struct of_device_id shub_boot_dt_match[] = {
	{.compatible = "xring,sensorhub",},
	{}
};

static struct platform_driver shub_boot_driver = {
	.driver = {
		.name = "shub_boot",
		.pm = &shub_boot_pm_ops,
		.of_match_table = of_match_ptr(shub_boot_dt_match),
	},
	.probe  = shub_boot_probe,
	.remove = shub_boot_remove,
};

static int shub_boot_drv_init(void)
{
	int ret = 0;

	ret = platform_driver_register(&shub_boot_driver);
	if (ret) {
		pr_err("shub_boot driver register failed, %d\n", ret);
		goto _err_node;
	}

	pr_info("shub boot drv init end\n");

_err_node:
	return ret;
}

static void shub_boot_drv_exit(void)
{
	platform_driver_unregister(&shub_boot_driver);
	pr_info("shub boot drv exit\n");
}

module_init(shub_boot_drv_init);
module_exit(shub_boot_drv_exit);
MODULE_DESCRIPTION("X-Ring SensorHub boot and timesync driver");
MODULE_LICENSE("Dual BSD/GPL");
MODULE_SOFTDEP("pre: shub_sensor xr_firq xring-drm");
