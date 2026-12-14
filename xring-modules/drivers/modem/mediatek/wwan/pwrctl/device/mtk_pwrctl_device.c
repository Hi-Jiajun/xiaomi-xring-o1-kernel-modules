// SPDX-License-Identifier: GPL-2.0 only.
/*
 * Copyright (c) 2023 MediaTek Inc.
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of_gpio.h>
#include <linux/of_irq.h>
#include <linux/sched.h>
#include <linux/syscore_ops.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>
#include "mtk_pwrctl.h"
#include "mtk_pwrctl_common.h"
#include "mtk_pwrctl_interface.h"
#ifdef CONFIG_WWAN_GPIO_PWRCTL_UT
#include "ut_pwrctl_t800_fake.h"
#endif
#include "mdm_mdr.h"
#include <soc/xring/sensorhub/shub_conn_ipc_if.h>

/* Uevent to user */
#define PWRCTL_UEVENT_POWER_ON		"power_on"
#define PWRCTL_UEVENT_POWER_OFF		"power_off"
#define PWRCTL_UEVENT_RESET		"reset"
/* GPIO pin name */
#define PWRCTL_GPIO_PMIC_EN		"pmic-en"
#define PWRCTL_GPIO_MODEM_CTRL		"pmic-rst"
#define PWRCTL_GPIO_REBOOT_INT		"reset-eint"
#define PWRCTL_GPIO_MODOME_DUMP		"md-dump"
#define PWRCTL_GPIO_FAULT_BAR		"pmic-faultb"
#define PWRCTL_GPIO_PCIE_WAKE		"pcie-wake"

#define PWRCTL_REBOOT_TRIGGER_MODE	(IRQF_TRIGGER_FALLING | IRQF_TRIGGER_RISING)
#define PWRCTL_PCIE_WAKE_TRIGGER_MODE	(IRQF_TRIGGER_FALLING | IRQF_TRIGGER_RISING)

extern int mtk_gpio_sap_ctrl_set_off(void);
extern int mtk_gpio_sap_ctrl_set_download(void);
extern int mtk_gpio_sap_ctrl_set_working(void);

#define GPIO_SET_MODE_OFF() do { mtk_gpio_sap_ctrl_set_off(); } while (0)
#define GPIO_SET_MODE_PREBOOT() do { mtk_gpio_sap_ctrl_set_download(); } while (0)
#define GPIO_SET_MODE_WORKING() do { mtk_gpio_sap_ctrl_set_working(); } while (0)

extern int xring_pcie_probe_port_by_port(int port);
extern int xring_pcie_remove_port_by_port(int port);
extern void xiaomi_modem_power_irq_unregister(void);
extern int xring_pcie_disable_data_trans(int port);

static struct pwrctl_dev_mngr * dev_mngr = NULL;

/*
 * Lock hierarchy (strictly unidirectional, zero lock inversion):
 *   dev_mngr->notify_lock  (outer: serializes state transitions vs event publication)
 *     -> dev_mngr->op_lock (inner: protects power state, flags, GPIO & PCIe ops)
 *
 * Deadlock-freedom invariants:
 * 1. Blocking event callbacks (mtk_except_pwrctl_handler -> mtk_fsm_evt_submit
 *    with EVT_MODE_BLOCKING) are ALWAYS invoked with op_lock RELEASED (only
 *    notify_lock held).
 * 2. Re-entrant callers from fsm_evt_thread (mtk_except_fsm_post_handler ->
 *    mtk_pci_{fldr,pldr} -> mtk_pwrctl_{fldr,pldr}), link-error recovery
 *    (mtk_pwrctl_fldr_remove_rescan), and syscore suspend/resume
 *    (mtk_pwrctl_power_{off,on}) acquire notify_lock and op_lock via
 *    non-blocking mutex_trylock(), so fsm_evt_thread can never block waiting on
 *    a thread that holds notify_lock while waiting for fsm_evt_thread.
 * 3. No code path ever acquires notify_lock while holding op_lock.
 */
static void mtk_pwrctl_event_notify(enum pwrctl_evt evt, const char *uevent)
{
	mtk_pwrctl_uevent_notify_user(uevent);

	mtk_pwrctl_cb_notify_user(evt);
}

static bool mtk_pwrctl_is_ready_state(struct pwrctl_mdev *mdev)
{
	int state;

	if (!mdev)
		return false;

	state = mtk_pwrctl_get_power_state(mdev);
	if (state != PWRCTL_STATE_PWRON && state != PWRCTL_STATE_WORKING)
		return false;

	if (test_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags))
		return false;

	return true;
}

static int mtk_pwrctl_get_state_locked(struct pwrctl_mdev *mdev)
{
	int state;

	if (!dev_mngr || !mdev)
		return PWRCTL_STATE_PWROFF;

	mutex_lock(&dev_mngr->op_lock);
	state = mtk_pwrctl_get_power_state(mdev);
	mutex_unlock(&dev_mngr->op_lock);
	return state;
}

static bool mtk_pwrctl_is_ready_locked(struct pwrctl_mdev *mdev)
{
	bool ready;

	if (!dev_mngr || !mdev)
		return false;

	mutex_lock(&dev_mngr->op_lock);
	ready = mtk_pwrctl_is_ready_state(mdev);
	mutex_unlock(&dev_mngr->op_lock);
	return ready;
}

/*
 * Must be called with dev_mngr->notify_lock HELD and dev_mngr->op_lock RELEASED.
 * Verifies ready state under op_lock, releases op_lock BEFORE emitting any
 * blocking notification, and keeps notify_lock held across verify+publish so no
 * asynchronous PWROFF/FAULTB/shutdown path can overtake and invert PWRON order.
 */
static noinline int mtk_pwrctl_notify_pwron_if_ready_locked(struct pwrctl_mdev *mdev,
							    bool notify_cb,
							    const char *op_name)
{
	bool ready;
	int state;
	unsigned long flags;

	if (!dev_mngr || !mdev)
		return -EINVAL;

	mutex_lock(&dev_mngr->op_lock);
	ready = mtk_pwrctl_is_ready_state(mdev);
	state = mtk_pwrctl_get_power_state(mdev);
	flags = mdev->pm.flags;
	mutex_unlock(&dev_mngr->op_lock);

	if (!ready) {
		dev_err(&mdev->pdev->dev,
			"%s returned 0 but device not ready (state=%d flags=0x%lx), suppress PWRON notify\n",
			op_name, state, flags);
		return -ECANCELED;
	}

	if (notify_cb)
		mtk_pwrctl_event_notify(PWRCTL_EVT_PWRON, PWRCTL_UEVENT_POWER_ON);
	else
		mtk_pwrctl_uevent_notify_user(PWRCTL_UEVENT_POWER_ON);

	return 0;
}

static int xiaomi_pwrctl_power_on(struct pwrctl_mdev *mdev, int nt_rc)
{
	int ret = 0;

	if (!dev_mngr) {
		dev_err(&mdev->pdev->dev, "[Power on] GPIO is not initialized\n");
		return -EINVAL;
	}

	if (!mutex_trylock(&dev_mngr->notify_lock)) {
		return -EBUSY;
	}
	//mutex_lock(&dev_mngr->op_lock);
	if (!mutex_trylock(&dev_mngr->op_lock)) {
		mutex_unlock(&dev_mngr->notify_lock);
		return -EBUSY;
	}
	gpio_set_value(dev_mngr->gpio.pmic_en, 0);
	msleep(50);
	dev_info(&mdev->pdev->dev, "Powere on device  1\n");
	gpio_set_value(dev_mngr->gpio.pmic_en, 1);
	dev_info(&mdev->pdev->dev, "power on gpio  2\n");
	msleep(50);
	GPIO_SET_MODE_PREBOOT();

	if (nt_rc) {
		ret = xring_pcie_probe_port_by_port(0);
		if (ret < 0) {
			dev_err(&mdev->pdev->dev, "power on pcie probe failed: %d\n", ret);
			GPIO_SET_MODE_OFF();
			gpio_set_value(dev_mngr->gpio.pmic_en, 0);
			mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
			mutex_unlock(&dev_mngr->op_lock);
			mutex_unlock(&dev_mngr->notify_lock);
			return ret;
		}
	}

	clear_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWRON);
	mutex_unlock(&dev_mngr->op_lock);
	mutex_unlock(&dev_mngr->notify_lock);
	dev_info(&mdev->pdev->dev, "power on device done\n");
	return 0;
}


static void mtk_pwrctl_clear_irq(int irq)
{
	struct irq_desc *desc;
	struct irq_chip *chip;

	desc = irq_to_desc(irq);
	if (!desc)
		return;

	chip = irq_desc_get_chip(desc);
	if (!chip)
		return;

	if (chip->irq_ack) {
		chip->irq_ack(&desc->irq_data);
		pr_info("pwrctl: Clear irq<%d> done\n", irq);
	}
}

void mtk_pwrctl_enable_irqs(void)
{
	mtk_pwrctl_clear_irq(dev_mngr->irq.reboot);
	enable_irq_wake(dev_mngr->irq.reboot);
	enable_irq(dev_mngr->irq.reboot);
}

void mtk_pwrctl_disable_irqs(void)
{
	disable_irq(dev_mngr->irq.reboot);
	disable_irq_wake(dev_mngr->irq.reboot);
}

static int mtk_pwrctl_power_on_locked(struct pwrctl_mdev *mdev, int nt_rc, bool blocking)
{
	int ret = 0;

	if (!dev_mngr) {
		dev_err(&mdev->pdev->dev, "[Power on] GPIO is not initialized\n");
		return -EINVAL;
	}

	if (blocking) {
		mutex_lock(&dev_mngr->op_lock);
	} else if (!mutex_trylock(&dev_mngr->op_lock)) {
		return -EBUSY;
	}
	dev_info(&mdev->pdev->dev, "Powere on device\n");
	gpio_set_value(dev_mngr->gpio.pmic_en, 1);
	dev_info(&mdev->pdev->dev, "power on gpio\n");
	msleep(50);
	GPIO_SET_MODE_PREBOOT();

	if (nt_rc) {
		ret = xring_pcie_probe_port_by_port(0);
		if (ret < 0) {
			dev_err(&mdev->pdev->dev, "power on pcie probe failed: %d\n", ret);
			GPIO_SET_MODE_OFF();
			gpio_set_value(dev_mngr->gpio.pmic_en, 0);
			mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
			mutex_unlock(&dev_mngr->op_lock);
			return ret;
		}
	}

	clear_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWRON);
	mutex_unlock(&dev_mngr->op_lock);
	dev_info(&mdev->pdev->dev, "power on device done\n");
	return 0;
}

int mtk_pwrctl_power_on(struct pwrctl_mdev *mdev, int nt_rc)
{
	int ret;

	if (!dev_mngr) {
		dev_err(&mdev->pdev->dev, "[Power on] GPIO is not initialized\n");
		return -EINVAL;
	}

	if (!mutex_trylock(&dev_mngr->notify_lock))
		return -EBUSY;

	ret = mtk_pwrctl_power_on_locked(mdev, nt_rc, false);
	mutex_unlock(&dev_mngr->notify_lock);
	return ret;
}

static int mtk_pwrctl_power_off_locked(struct pwrctl_mdev *mdev, int nt_rc, bool blocking)
{
	int ret = 0;

	if (!dev_mngr) {
		dev_err(&mdev->pdev->dev, "[Power off] GPIO is not initialized\n");
		return -EINVAL;
	}

	if (blocking) {
		mutex_lock(&dev_mngr->op_lock);
	} else if (!mutex_trylock(&dev_mngr->op_lock)) {
		return -EBUSY;
	}
	if (mtk_pwrctl_get_power_state(mdev) == PWRCTL_STATE_PWROFF) {
		dev_info(&mdev->pdev->dev, "Device is powered off, ignore the repeated operation\n");
		mutex_unlock(&dev_mngr->op_lock);
		return -EINVAL;
	}
	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
	if (nt_rc) {
		ret = xring_pcie_remove_port_by_port(0);
		if (ret < 0)
			dev_err(&mdev->pdev->dev, "power off pcie remove failed: %d\n", ret);
	}

	GPIO_SET_MODE_OFF();
	gpio_set_value(dev_mngr->gpio.pmic_en, 0);

	mutex_unlock(&dev_mngr->op_lock);
	msleep(100);
	dev_info(&mdev->pdev->dev, "power off device done (ret=%d)\n", ret);
	return ret;
}

int mtk_pwrctl_power_off(struct pwrctl_mdev *mdev, int nt_rc)
{
	int ret;

	if (!dev_mngr) {
		dev_err(&mdev->pdev->dev, "[Power off] GPIO is not initialized\n");
		return -EINVAL;
	}

	if (!mutex_trylock(&dev_mngr->notify_lock))
		return -EBUSY;

	ret = mtk_pwrctl_power_off_locked(mdev, nt_rc, false);
	mutex_unlock(&dev_mngr->notify_lock);
	return ret;
}

static int mtk_pwrctl_fldr_locked(bool blocking)
{
	struct pwrctl_mdev *mdev;
	int state;
	int first_err = 0;
	int ret;

	if (!dev_mngr) {
		pr_err("pwrctl: No FLDR method!\n");
		return -EPERM;
	}

	mdev = dev_mngr->mdev;
	dev_info(&mdev->pdev->dev, "FLDR in by %ps\n", __builtin_return_address(0));

	if (blocking) {
		mutex_lock(&dev_mngr->op_lock);
	} else if (!mutex_trylock(&dev_mngr->op_lock)) {
		return -EBUSY;
	}

	state = mtk_pwrctl_get_power_state(mdev);
	if (!mtk_pwrctl_is_ready_state(mdev)) {
		dev_warn(&mdev->pdev->dev,
			 "Device is powered off or faulted (state=%d flags=0x%lx), reject warm reset\n",
			 state, mdev->pm.flags);
		mutex_unlock(&dev_mngr->op_lock);
		return -ENODEV;
	}

	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
	clear_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
	ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_OFF);
	if (ret < 0) {
		first_err = ret;
		set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
		dev_err(&mdev->pdev->dev, "FLDR soft_off failed: %d\n", ret);
		goto err_fail_closed;
	}

	gpio_set_value(dev_mngr->gpio.mode_ctrl, 0);
	udelay(2000);
	gpio_set_value(dev_mngr->gpio.mode_ctrl, 1);
	GPIO_SET_MODE_PREBOOT();
	msleep(300);
	ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_ON);
	if (ret < 0) {
		int clean_ret;

		first_err = ret;
		dev_err(&mdev->pdev->dev, "FLDR soft_on failed: %d\n", ret);
		clean_ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_OFF);
		if (clean_ret < 0) {
			set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
			dev_err(&mdev->pdev->dev, "FLDR fail-closed soft_off cleanup failed: %d\n", clean_ret);
		}
		goto err_fail_closed;
	}

	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWRON);
	goto out_unlock;

err_fail_closed:
	GPIO_SET_MODE_OFF();
	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);

out_unlock:
	mutex_unlock(&dev_mngr->op_lock);

	dev_info(&mdev->pdev->dev, "FLDR done (ret=%d)\n", first_err);
	return first_err;
}

int mtk_pwrctl_fldr(void)
{
	int ret;

	if (!dev_mngr) {
		pr_err("pwrctl: No FLDR method!\n");
		return -EPERM;
	}

	if (!mutex_trylock(&dev_mngr->notify_lock))
		return -EBUSY;

	ret = mtk_pwrctl_fldr_locked(false);
	mutex_unlock(&dev_mngr->notify_lock);
	return ret;
}
EXPORT_SYMBOL(mtk_pwrctl_fldr);

void mtk_pwrctl_fldr_remove_rescan(struct work_struct *work);
void mtk_pwrctl_fldr_remove_rescan(struct work_struct *work)
{
	struct pwrctl_mdev *mdev;
	int state;
	int first_err = 0;
	int ret;

	if (!dev_mngr) {
		pr_err("pwrctl: No FLDR method!\n");
		return;
	}

	mdev = dev_mngr->mdev;
	dev_info(&mdev->pdev->dev, "FLDR in by %ps\n", __builtin_return_address(0));

	if (!mutex_trylock(&dev_mngr->notify_lock)) {
		return;
	}
	//mutex_lock(&dev_mngr->op_lock);
	if (!mutex_trylock(&dev_mngr->op_lock)) {
		mutex_unlock(&dev_mngr->notify_lock);
		return;
	}

	state = mtk_pwrctl_get_power_state(mdev);
	if (!mtk_pwrctl_is_ready_state(mdev)) {
		dev_warn(&mdev->pdev->dev,
			 "Device is powered off or faulted (state=%d flags=0x%lx), reject linkdown warm reset\n",
			 state, mdev->pm.flags);
		mutex_unlock(&dev_mngr->op_lock);
		mutex_unlock(&dev_mngr->notify_lock);
		return;
	}

	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
	clear_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
	ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_REMOVE_PORT);
	if (ret < 0) {
		first_err = ret;
		set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
		dev_err(&mdev->pdev->dev, "FLDR remove_port failed: %d\n", ret);
		goto err_fail_closed;
	}

	gpio_set_value(dev_mngr->gpio.mode_ctrl, 0);
	udelay(2000);
	gpio_set_value(dev_mngr->gpio.mode_ctrl, 1);
	GPIO_SET_MODE_PREBOOT();
	msleep(300);
	ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SCAN_PORT);
	if (ret < 0) {
		int clean_ret;

		first_err = ret;
		dev_err(&mdev->pdev->dev, "FLDR scan port failed: %d\n", ret);
		clean_ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_REMOVE_PORT);
		if (clean_ret < 0) {
			set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
			dev_err(&mdev->pdev->dev, "FLDR fail-closed remove_port cleanup failed: %d\n", clean_ret);
		}
		goto err_fail_closed;
	}

	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWRON);
	goto out_unlock;

err_fail_closed:
	GPIO_SET_MODE_OFF();
	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);

out_unlock:
	mutex_unlock(&dev_mngr->op_lock);
	mutex_unlock(&dev_mngr->notify_lock);

	dev_info(&mdev->pdev->dev, "FLDR in linkdown done (ret=%d)\n", first_err);
	return;
}
EXPORT_SYMBOL(mtk_pwrctl_fldr_remove_rescan);

static int mtk_pwrctl_pldr_locked(bool blocking)
{
	struct pwrctl_mdev *mdev;
	int first_err = 0;
	int ret;

	if (!dev_mngr) {
		pr_err("pwrctl: No PLDR method!\n");
		return -EPERM;
	}

	mdev = dev_mngr->mdev;
	dev_info(&mdev->pdev->dev, "PLDR in by %ps\n", __builtin_return_address(0));

	if (blocking) {
		mutex_lock(&dev_mngr->op_lock);
	} else if (!mutex_trylock(&dev_mngr->op_lock)) {
		return -EBUSY;
	}

	if (!mtk_pwrctl_is_ready_state(mdev)) {
		dev_warn(&mdev->pdev->dev,
			 "Device is powered off or faulted (state=%d flags=0x%lx), reject cold reset\n",
			 mtk_pwrctl_get_power_state(mdev), mdev->pm.flags);
		mutex_unlock(&dev_mngr->op_lock);
		return -ENODEV;
	}

	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
	clear_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
	ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_OFF);
	if (ret < 0) {
		first_err = ret;
		set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
		dev_err(&mdev->pdev->dev, "PLDR soft_off failed: %d\n", ret);
		goto err_fail_closed;
	}

	GPIO_SET_MODE_OFF();
	gpio_set_value(dev_mngr->gpio.pmic_en, 0);
	msleep(200);
	gpio_set_value(dev_mngr->gpio.pmic_en, 1);
	msleep(50);
	GPIO_SET_MODE_PREBOOT();

	ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_ON);
	if (ret < 0) {
		int clean_ret;

		first_err = ret;
		dev_err(&mdev->pdev->dev, "PLDR soft_on failed: %d\n", ret);
		clean_ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_OFF);
		if (clean_ret < 0) {
			set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
			dev_err(&mdev->pdev->dev, "PLDR fail-closed soft_off cleanup failed: %d\n", clean_ret);
		}
		goto err_fail_closed;
	}

	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWRON);
	goto out_unlock;

err_fail_closed:
	GPIO_SET_MODE_OFF();
	gpio_set_value(dev_mngr->gpio.pmic_en, 0);
	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);

out_unlock:
	mutex_unlock(&dev_mngr->op_lock);
	dev_info(&mdev->pdev->dev, "PLDR done (ret=%d)\n", first_err);
	return first_err;
}

int mtk_pwrctl_pldr(void)
{
	int ret;

	if (!dev_mngr) {
		pr_err("pwrctl: No PLDR method!\n");
		return -EPERM;
	}

	if (!mutex_trylock(&dev_mngr->notify_lock))
		return -EBUSY;

	ret = mtk_pwrctl_pldr_locked(false);
	mutex_unlock(&dev_mngr->notify_lock);
	return ret;
}
EXPORT_SYMBOL(mtk_pwrctl_pldr);

int mtk_pwrctl_remove_dev(void)
{
	/* for debug */
	return 0;
}
EXPORT_SYMBOL(mtk_pwrctl_remove_dev);

static int mtk_pwrctl_trigger_exception(struct pwrctl_mdev *mdev)
{
	if (!dev_mngr){
		pr_err("pwrctl: GPIO is not initialized\n");
		return -EINVAL;
	}

	gpio_set_value(dev_mngr->gpio.modem_dump, 1);
	mdelay(15);
	gpio_set_value(dev_mngr->gpio.modem_dump, 0);
	dev_info(&dev_mngr->mdev->pdev->dev, "Trigger exception done\n");

	return 0;
}

static bool mtk_pwrctl_gpio_debounce(int pin, bool level)
{
	int glitch_cnt = 0;

	do {
		if (level != gpio_get_value(pin))
			return false;
		udelay(100);
	} while(glitch_cnt++ < 20);

	return true;
}

static irqreturn_t mtk_pwrctl_eint_handler(int irq, void *arg)
{
	struct pwrctl_mdev *mdev = dev_mngr->mdev;

	if (irq != dev_mngr->irq.reboot) {
		dev_warn(&mdev->pdev->dev, "The received IRQ<%d> is not expected IRQ<%d>\n",
			 irq, dev_mngr->irq.reboot);
		goto end;
	}

	if (dev_mngr->eint_work.func)
		schedule_work(&dev_mngr->eint_work);

end:
	return IRQ_HANDLED;
}

static irqreturn_t mtk_pwrctl_faultb_handler(int irq, void *arg)
{
	struct pwrctl_mdev *mdev = dev_mngr->mdev;

	if (irq != dev_mngr->irq.faultb) {
		dev_warn(&mdev->pdev->dev, "The received IRQ<%d> is not expected IRQ<%d>\n",
			 irq, dev_mngr->irq.faultb);
		return IRQ_HANDLED;
	}

	if (dev_mngr->faultb_work.func)
		schedule_work(&dev_mngr->faultb_work);

	return IRQ_HANDLED;
}

static irqreturn_t mtk_pwrctl_pcie_wake_handler(int irq, void *arg)
{
	struct pwrctl_mdev *mdev = dev_mngr->mdev;

	if (irq != dev_mngr->irq.pcie_wake) {
		dev_warn(&mdev->pdev->dev, "The received IRQ<%d> is not expected IRQ<%d>\n",
			 irq, dev_mngr->irq.pcie_wake);
		goto end;
	}

	if (dev_mngr->pcie_wake_work.func)
		schedule_work(&dev_mngr->pcie_wake_work);

end:
	return IRQ_HANDLED;
}

static void mtk_pwrctl_eint_work(struct work_struct * work)
{
	int level;
	struct pwrctl_mdev *mdev;

	if (!dev_mngr || !dev_mngr->mdev)
		return;

	mdev = dev_mngr->mdev;
	level = gpio_get_value(dev_mngr->gpio.reboot);

	if (!mtk_pwrctl_gpio_debounce(dev_mngr->gpio.reboot, level & 0x01)) {
		dev_info(&mdev->pdev->dev,
			 "Ignore the glitch of reset_out interrupt\n");
		return;
	}

	/* Rising Edge*/
	if (level & 0x01) {
		mutex_lock(&dev_mngr->op_lock);
		if (!mtk_pwrctl_is_ready_state(mdev)) {
			dev_warn(&mdev->pdev->dev,
				 "Ignore rising reset_out eint while powered off or faulted (state=%d flags=0x%lx)\n",
				 mtk_pwrctl_get_power_state(mdev), mdev->pm.flags);
			mutex_unlock(&dev_mngr->op_lock);
			return;
		}
		dev_info(&mdev->pdev->dev, "Device is booting to preloader\n");
		mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_WORKING);
		//call GPIO_setting, device is normal working;
		GPIO_SET_MODE_WORKING();
		mutex_unlock(&dev_mngr->op_lock);
	} else { /* Falling Edge*/
		int ret;
		bool notify_reset = false;

		/* delay to avoid conflict with faultb, ensure faultb interrupt runs first*/
		udelay(2000);

		mutex_lock(&dev_mngr->notify_lock);
		mutex_lock(&dev_mngr->op_lock);
		if (!mtk_pwrctl_is_ready_state(mdev)) {
			dev_warn(&mdev->pdev->dev,
				 "Device is powered off or faulted (state=%d flags=0x%lx), ignore falling reset_out interrupt\n",
				 mtk_pwrctl_get_power_state(mdev), mdev->pm.flags);
			mutex_unlock(&dev_mngr->op_lock);
			mutex_unlock(&dev_mngr->notify_lock);
			return;
		}

		dev_info(&mdev->pdev->dev, "Device is rebooting\n");
		// Workaround: Jira-4889, delay 300ms for EP
		// linkdown procedure, RC PCLK may turn off during this period,
		// that could lead to NOC timeout in the following procedure,
		// after that PCLK return back
		msleep(300);
		dev_info(&mdev->pdev->dev,
			 "wait 300ms for device reset before RC register access\n");
		//call GPIO_setting, device is reset before preloader;
		GPIO_SET_MODE_PREBOOT();

		mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
		clear_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
		ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_OFF);
		if (ret < 0) {
			set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
			dev_err(&mdev->pdev->dev, "eint reboot soft_off failed: %d\n", ret);
			GPIO_SET_MODE_OFF();
			mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
		} else {
			ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_ON);
			if (ret < 0) {
				int clean_ret;

				dev_err(&mdev->pdev->dev, "eint reboot soft_on failed: %d\n", ret);
				clean_ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_OFF);
				if (clean_ret < 0) {
					set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
					dev_err(&mdev->pdev->dev, "eint reboot soft_off cleanup failed: %d\n", clean_ret);
				}
				GPIO_SET_MODE_OFF();
				mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
			} else {
				mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWRON);
				notify_reset = true;
			}
		}
		mutex_unlock(&dev_mngr->op_lock);

		if (notify_reset)
			mtk_pwrctl_event_notify(PWRCTL_EVT_RESET, PWRCTL_UEVENT_RESET);
		else
			mtk_pwrctl_event_notify(PWRCTL_EVT_PWROFF, PWRCTL_UEVENT_POWER_OFF);
		mutex_unlock(&dev_mngr->notify_lock);
	}
}

static void mtk_pwrctl_faultb_int_work(struct work_struct * work)
{
	struct pwrctl_mdev *mdev;
	int first_err = 0;
	int ret;

	if (!dev_mngr || !dev_mngr->mdev)
		return;

	mdev = dev_mngr->mdev;
	if (!mtk_pwrctl_gpio_debounce(dev_mngr->gpio.faultb, 0))
		return;

	mutex_lock(&dev_mngr->notify_lock);
	mutex_lock(&dev_mngr->op_lock);
	if (mtk_pwrctl_get_power_state(mdev) == PWRCTL_STATE_PWROFF) {
		dev_info(&mdev->pdev->dev, "Ignore this FAULTB due to powered off.\n");
		mutex_unlock(&dev_mngr->op_lock);
		mutex_unlock(&dev_mngr->notify_lock);
		return;
	}

	dev_info(&mdev->pdev->dev, "Device is powered off with PMIC FAULTB\n");
	mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
	clear_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
	//call GPIO_setting, device is powered off;
	GPIO_SET_MODE_OFF();
	//xring_pcie_disable_data_trans(0);
	//mtk_pwrctl_event_notify(PWRCTL_EVT_PWROFF, PWRCTL_UEVENT_POWER_OFF);
	/*Avoid completion timeout during soft off, wait EP access reg completely*/
	//dev_info(&mdev->pdev->dev, "before delay\n");
	//msleep(300);
	//dev_info(&mdev->pdev->dev, "delay done for waiting access reg completely\n");
	//mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_OFF);
	ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_REMOVE_PORT);
	if (ret < 0) {
		first_err = ret;
		set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
		dev_err(&mdev->pdev->dev, "FAULTB remove_port failed: %d\n", ret);
		gpio_set_value(dev_mngr->gpio.pmic_en, 0);
		mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
		goto out_unlock;
	}

	gpio_set_value(dev_mngr->gpio.pmic_en, 0);
	msleep(200);

	gpio_set_value(dev_mngr->gpio.pmic_en, 1);
	msleep(50);
	GPIO_SET_MODE_PREBOOT();

	//mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SOFT_ON);
	ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_SCAN_PORT);
	if (ret == 0) {
		mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWRON);
	} else {
		int clean_ret;

		first_err = ret;
		dev_err(&mdev->pdev->dev, "FAULTB recovery scan port failed: %d\n", ret);
		clean_ret = mtk_pwrctl_request_to_controller(mdev, PWRCTL_CONTROLLER_REQUEST_REMOVE_PORT);
		if (clean_ret < 0) {
			set_bit(PWRCTL_SOFT_OFF_FAIL, &mdev->pm.flags);
			dev_err(&mdev->pdev->dev, "FAULTB fail-closed remove_port cleanup failed: %d\n", clean_ret);
		}
		GPIO_SET_MODE_OFF();
		gpio_set_value(dev_mngr->gpio.pmic_en, 0);
		mtk_pwrctl_set_power_state(mdev, PWRCTL_STATE_PWROFF);
	}

out_unlock:
	mutex_unlock(&dev_mngr->op_lock);
	dev_info(&mdev->pdev->dev, "FAULTB int work done (ret=%d)\n", first_err);

	{
		t800_send_platform_uevent(5/*MTK_UEVENT_MODEM_MONITOR*/, 7/*MODEM_MONITOR_FAULTB*/, 0, 0, 0);
	}
	mutex_unlock(&dev_mngr->notify_lock);
}

static void mtk_pwrctl_pcie_wake_work(struct work_struct * work)
{
	int level = gpio_get_value(dev_mngr->gpio.pcie_wake);
	struct pwrctl_mdev *mdev = dev_mngr->mdev;

	/* Rising Edge*/
	if (level & 0x01) {
		dev_info(&mdev->pdev->dev, "pcie_wake Rising edge\n");
	} else {/* Falling Edge*/
		dev_info(&mdev->pdev->dev, "pcie_wake Falling edge\n");
	}
}

void xiaomi_mdr_trigger_exception(void);
void xiaomi_mdr_trigger_exception(void)
{
	mdm_mdr_trigger_exception();

}

static void mdm_notify_sensorhub_state(bool isReady)
{
	struct conn_to_shub_msg to_shub_msg;
	pr_info("[%s] type=[%d]", __func__, isReady);
	to_shub_msg.module = MODULE_MODEM;
	if (isReady) {
		to_shub_msg.state = DRIVER_STATE_ON;
	} else {
		to_shub_msg.state = DRIVER_STATE_OFF;
	}
	shub_conn_notify_state(&to_shub_msg);
}

void xiaomi_notify_sensorhub(bool isReady);
void xiaomi_notify_sensorhub(bool isReady)
{
	mdm_notify_sensorhub_state(isReady);
}

long mtk_pwrctl_cmd_process(struct pwrctl_mdev *mdev, int cmd)
{
	enum pwrctl_state state;
	long ret = 0;

	if (!mdev)
		return -EINVAL;

	dev_info(&mdev->pdev->dev, "IOCTL CMD: %d by user[%d:%s]\n", _IOC_NR(cmd),
		 current->pid, current->comm);

	switch(cmd) {
	case PWRCTL_CMD_POWER_ON:
		if (!dev_mngr)
			return -EINVAL;
		mutex_lock(&dev_mngr->notify_lock);
		ret = mtk_pwrctl_power_on_locked(mdev, true, true);
		if (ret == 0)
			ret = mtk_pwrctl_notify_pwron_if_ready_locked(mdev, false, "POWER_ON");
		mutex_unlock(&dev_mngr->notify_lock);
		break;
	case PWRCTL_CMD_POWER_OFF:
		if (!dev_mngr)
			return -EINVAL;
		mutex_lock(&dev_mngr->notify_lock);
		state = mtk_pwrctl_get_state_locked(mdev);
		if (state == PWRCTL_STATE_PWROFF) {
			mutex_unlock(&dev_mngr->notify_lock);
			dev_info(&mdev->pdev->dev,
				 "Device is powered off, ignore the repeated operation\n");
			return -EINVAL;
		}

		mtk_pwrctl_uevent_notify_user(PWRCTL_UEVENT_POWER_OFF);
		ret = mtk_pwrctl_power_off_locked(mdev, true, true);
		mutex_unlock(&dev_mngr->notify_lock);
		break;
	case PWRCTL_CMD_COLD_RESET:
		if (!dev_mngr)
			return -EINVAL;
		mutex_lock(&dev_mngr->notify_lock);
		if (!mtk_pwrctl_is_ready_locked(mdev)) {
			unsigned long flags = mdev->pm.flags;

			state = mtk_pwrctl_get_state_locked(mdev);
			mutex_unlock(&dev_mngr->notify_lock);
			dev_warn(&mdev->pdev->dev,
				 "Device is powered off or faulted (state=%d flags=0x%lx), reject cold reset\n",
				 state, flags);
			return -ENODEV;
		}

		mtk_pwrctl_event_notify(PWRCTL_EVT_PWROFF, PWRCTL_UEVENT_POWER_OFF);
		ret = mtk_pwrctl_pldr_locked(true);
		if (ret == 0)
			ret = mtk_pwrctl_notify_pwron_if_ready_locked(mdev, true, "PLDR");
		mutex_unlock(&dev_mngr->notify_lock);
		break;
	case PWRCTL_CMD_WARM_RESET:
		if (!dev_mngr)
			return -EINVAL;
		mutex_lock(&dev_mngr->notify_lock);
		if (!mtk_pwrctl_is_ready_locked(mdev)) {
			unsigned long flags = mdev->pm.flags;

			state = mtk_pwrctl_get_state_locked(mdev);
			mutex_unlock(&dev_mngr->notify_lock);
			dev_warn(&mdev->pdev->dev,
				 "Device is powered off or faulted (state=%d flags=0x%lx), reject warm reset\n",
				 state, flags);
			return -ENODEV;
		}

		mtk_pwrctl_event_notify(PWRCTL_EVT_PWROFF, PWRCTL_UEVENT_POWER_OFF);
		ret = mtk_pwrctl_fldr_locked(true);
		if (ret == 0)
			ret = mtk_pwrctl_notify_pwron_if_ready_locked(mdev, true, "FLDR");
		mutex_unlock(&dev_mngr->notify_lock);
		break;
	case PWRCTL_CMD_TRIGGER_EXCEPTION:
		state = mtk_pwrctl_get_state_locked(mdev);
		if (state == PWRCTL_STATE_PWROFF) {
			dev_info(&mdev->pdev->dev,
				"The device is powered off, ignore dump operation\n");
			return -EINVAL;
		}

		ret = mtk_pwrctl_trigger_exception(mdev);
		break;
	case PWRCTL_CMD_POWERUP:
		ret = xiaomi_pwrctl_power_on(mdev, true);
		break;
	case PWRCTL_CMD_MDR_TRIGGER_EXCEPTION:
		xiaomi_mdr_trigger_exception();
		break;
	case PWRCTL_CMD_NOTIFY_SENSORHUB_READY:
		xiaomi_notify_sensorhub(1);
		break;
	case PWRCTL_CMD_NOTIFY_SENSORHUB_EXCEPTION:
		xiaomi_notify_sensorhub(0);
		break;
	default:
		dev_err(&mdev->pdev->dev, "Invalid command\n");
		return -EINVAL;
	}
	return ret;
}

static int mtk_pwrctl_dev_gpio_init(struct pwrctl_dev_mngr *dev_mngr)
{
	struct pwrctl_gpio *gpio;
	struct pwrctl_irq *irq;

	gpio = &dev_mngr->gpio;
	irq = &dev_mngr->irq;

	gpio->mode_ctrl = mtk_pwrctl_gpio_request(dev_mngr->dev, PWRCTL_GPIO_MODEM_CTRL);
	gpio->pmic_en = mtk_pwrctl_gpio_request(dev_mngr->dev, PWRCTL_GPIO_PMIC_EN);
	gpio->reboot = mtk_pwrctl_gpio_request(dev_mngr->dev, PWRCTL_GPIO_REBOOT_INT);
#if 0
	irq->reboot = mtk_pwrctl_irq_request(dev_mngr->dev, gpio->reboot,
						  mtk_pwrctl_eint_handler,
						  PWRCTL_REBOOT_TRIGGER_MODE,
						  true);
	INIT_WORK(&dev_mngr->eint_work, mtk_pwrctl_eint_work);
#endif
	gpio->modem_dump = mtk_pwrctl_gpio_request(dev_mngr->dev, PWRCTL_GPIO_MODOME_DUMP);
	gpio->faultb = mtk_pwrctl_gpio_request(dev_mngr->dev, PWRCTL_GPIO_FAULT_BAR);
#if 0
	irq->faultb = mtk_pwrctl_irq_request(dev_mngr->dev, gpio->faultb,
						  mtk_pwrctl_faultb_handler,
						  IRQF_TRIGGER_FALLING,
						  true);
	INIT_WORK(&dev_mngr->faultb_work, mtk_pwrctl_faultb_int_work);
#endif

	gpio->pcie_wake = mtk_pwrctl_gpio_request(dev_mngr->dev, PWRCTL_GPIO_PCIE_WAKE);

	gpio_set_value(gpio->mode_ctrl, 1);
	dev_info(dev_mngr->dev, "gpio init done\n");
	return 0;
}

static void mtk_pwrctl_dev_gpio_uninit(struct pwrctl_dev_mngr *dev_mngr)
{
#if 0
	struct pwrctl_irq *irq = &dev_mngr->irq;

	flush_work(&dev_mngr->eint_work);
	flush_work(&dev_mngr->faultb_work);
	mtk_pwrctl_irq_free(dev_mngr->dev, irq->reboot);
	mtk_pwrctl_irq_free(dev_mngr->dev, irq->faultb);
#endif
	xiaomi_modem_power_irq_unregister();
	dev_info(dev_mngr->dev, "gpio free done\n");
}

static void mtk_pwrctl_dev_param_init(struct pwrctl_mdev *mdev)
{
	dev_mngr = &mdev->dev_mngr;
	dev_mngr->dev = &mdev->pdev->dev;
	dev_mngr->mdev = mdev;

	mutex_init(&dev_mngr->op_lock);
	mutex_init(&dev_mngr->notify_lock);

	clear_bit(PWRCTL_SKIP_SUSPEND_OFF, &mdev->pm.flags);
}

static void mtk_pwrctl_dev_param_uninit(struct pwrctl_mdev *mdev)
{
	dev_mngr->dev = NULL;
	dev_mngr->mdev = NULL;
	dev_mngr = NULL;
}

void mtk_power_irq_register(struct pwrctl_dev_mngr *dev_mngr)
{
	struct pwrctl_gpio *gpio;
	struct pwrctl_irq *irq;

	gpio = &dev_mngr->gpio;
	irq = &dev_mngr->irq;
	irq->reboot = mtk_pwrctl_irq_request(dev_mngr->dev, gpio->reboot,
						  mtk_pwrctl_eint_handler,
						  PWRCTL_REBOOT_TRIGGER_MODE,
						  true);
	INIT_WORK(&dev_mngr->eint_work, mtk_pwrctl_eint_work);
	irq->faultb = mtk_pwrctl_irq_request(dev_mngr->dev, gpio->faultb,
						  mtk_pwrctl_faultb_handler,
						  IRQF_TRIGGER_FALLING,
						  true);
	INIT_WORK(&dev_mngr->faultb_work, mtk_pwrctl_faultb_int_work);

	irq->pcie_wake = mtk_pwrctl_irq_request(dev_mngr->dev, gpio->pcie_wake,
						  mtk_pwrctl_pcie_wake_handler,
						  PWRCTL_PCIE_WAKE_TRIGGER_MODE,
						  true);
	INIT_WORK(&dev_mngr->pcie_wake_work, mtk_pwrctl_pcie_wake_work);

	pr_info("%s done!\n", __func__);
}

void mtk_power_irq_unregister(struct pwrctl_dev_mngr *dev_mngr)
{
	struct pwrctl_irq *irq = &dev_mngr->irq;
	pr_info("%s in \n", __func__);
	flush_work(&dev_mngr->eint_work);
	flush_work(&dev_mngr->faultb_work);
	mtk_pwrctl_irq_free(dev_mngr->dev, irq->reboot);
	mtk_pwrctl_irq_free(dev_mngr->dev, irq->faultb);

}

int mtk_pwrctl_dev_init(struct pwrctl_mdev *mdev)
{
	mtk_pwrctl_dev_param_init(mdev);
	mtk_pwrctl_dev_gpio_init(&mdev->dev_mngr);
	mdm_mdr_exception_register();

	return 0;
}

int mtk_pwrctl_dev_uninit(struct pwrctl_mdev *mdev)
{
	mtk_pwrctl_dev_gpio_uninit(&mdev->dev_mngr);
	mtk_pwrctl_dev_param_uninit(mdev);
	mdm_mdr_exception_unregister();
	return 0;
}
