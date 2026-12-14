// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (c) 2023-2023 XRing Technologies Co., Ltd.
 */

#define pr_fmt(fmt) "perf_actuator: " fmt

#include <linux/module.h>
#include <linux/device.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <soc/xring/perf_actuator.h>
#include "perf_common.h"

struct perf_unit {
	unsigned int cmd;
	PERF_ACTUATOR_FUNC func;
};

struct perf_unit g_perf_actuator_table[PERF_ACTUATOR_MAX_NR];

static DECLARE_RWSEM(g_table_rwsem);

int register_perf_actuator(unsigned int cmd, PERF_ACTUATOR_FUNC func)
{
	unsigned int idx = _IOC_NR(cmd);

	if (idx >= PERF_ACTUATOR_MAX_NR ||
	    func == NULL)
		return -EINVAL;

	down_write(&g_table_rwsem);

	if (g_perf_actuator_table[idx].func)
		pr_err("perf_actuator: register %u conflict\n", cmd);

	g_perf_actuator_table[idx].cmd = cmd;
	g_perf_actuator_table[idx].func = func;

	up_write(&g_table_rwsem);

	return 0;
}
EXPORT_SYMBOL_GPL(register_perf_actuator);

int unregister_perf_actuator(unsigned int cmd)
{
	unsigned int idx = _IOC_NR(cmd);

	if (idx >= PERF_ACTUATOR_MAX_NR)
		return -EINVAL;

	down_write(&g_table_rwsem);

	if (g_perf_actuator_table[idx].func == NULL ||
	    g_perf_actuator_table[idx].cmd != cmd)
		pr_err("perf_actuator: unregister %u conflict\n", cmd);

	g_perf_actuator_table[idx].cmd = 0;
	g_perf_actuator_table[idx].func = NULL;

	up_write(&g_table_rwsem);

	return 0;
}
EXPORT_SYMBOL_GPL(unregister_perf_actuator);

static long perf_actuator_ioctl(struct file *file, unsigned int cmd,
			  unsigned long arg)
{
	void __user *uarg = (void __user *)(uintptr_t)arg;
	unsigned int idx = _IOC_NR(cmd);
	int ret;

	if (uarg == NULL) {
		pr_err("perf_actuator: invalid user uarg\n");
		return -EINVAL;
	}

	if (_IOC_TYPE(cmd) != PERF_ACTUATOR_MAGIC) {
		pr_err("perf_actuator: invalid magic %u\n", _IOC_TYPE(cmd));
		return -EINVAL;
	}

	if (idx >= PERF_ACTUATOR_MAX_NR) {
		pr_err("perf_actuator: invalid cmd, %u > %d\n",
		       idx, PERF_ACTUATOR_MAX_NR);
		return -ERANGE;
	}

	down_read(&g_table_rwsem);
	if (g_perf_actuator_table[idx].func == NULL ||
		g_perf_actuator_table[idx].cmd != cmd) {
		pr_err("perf_actuator: cmd not match or not registered!\n");
		ret = -ENOENT;
	} else {
		ret = g_perf_actuator_table[idx].func(uarg);
	}

	up_read(&g_table_rwsem);
	return ret;
}

static int perf_actuator_open(struct inode *inode, struct file *file)
{
	return 0;
}

static int perf_actuator_release(struct inode *inode, struct file *file)
{
	return 0;
}

static const struct file_operations perf_actuator_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = perf_actuator_ioctl,
	.open = perf_actuator_open,
	.release = perf_actuator_release,
};

static struct miscdevice perf_actuator_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "xr_perf_actuator",
	.fops = &perf_actuator_fops,
};

struct xr_fbt_unit {
	unsigned int cmd;
	XR_FBT_FUNC func;
};

static struct xr_fbt_unit g_xr_fbt_table[XR_FBT_MAX_NR];
static DECLARE_RWSEM(g_fbt_table_rwsem);

#define HWC_FENCE_QUEUE_LEN 20
struct hwc_fence_record {
	int64_t timestamp;
	int index;
};
static DEFINE_SPINLOCK(g_hwc_fence_lock);
static struct hwc_fence_record g_hwc_fence_queue[HWC_FENCE_QUEUE_LEN];
static unsigned int g_hwc_fence_head;

void on_hwc_fence_signal(int64_t timestamp, int index)
{
	unsigned long flags;

	spin_lock_irqsave(&g_hwc_fence_lock, flags);
	g_hwc_fence_queue[g_hwc_fence_head].timestamp = timestamp;
	g_hwc_fence_queue[g_hwc_fence_head].index = index;
	g_hwc_fence_head = (g_hwc_fence_head + 1) % HWC_FENCE_QUEUE_LEN;
	spin_unlock_irqrestore(&g_hwc_fence_lock, flags);
}
EXPORT_SYMBOL_GPL(on_hwc_fence_signal);

int register_xr_fbt(unsigned int cmd, XR_FBT_FUNC func)
{
	unsigned int idx = _IOC_NR(cmd);

	if (idx >= XR_FBT_MAX_NR || func == NULL)
		return -EINVAL;

	down_write(&g_fbt_table_rwsem);
	if (g_xr_fbt_table[idx].func) {
		pr_err("xr_fbt: register %u conflict\n", cmd);
		up_write(&g_fbt_table_rwsem);
		return -EEXIST;
	}
	g_xr_fbt_table[idx].cmd = cmd;
	g_xr_fbt_table[idx].func = func;
	up_write(&g_fbt_table_rwsem);
	return 0;
}
EXPORT_SYMBOL_GPL(register_xr_fbt);

int unregister_xr_fbt(unsigned int cmd)
{
	unsigned int idx = _IOC_NR(cmd);

	if (idx >= XR_FBT_MAX_NR)
		return -EINVAL;

	down_write(&g_fbt_table_rwsem);
	if (g_xr_fbt_table[idx].func == NULL) {
		pr_err("xr_fbt: unregister %u not registered\n", cmd);
		up_write(&g_fbt_table_rwsem);
		return -ENOENT;
	}
	if (g_xr_fbt_table[idx].cmd != cmd) {
		pr_err("xr_fbt: unregister %u mismatch (registered %u)\n",
		       cmd, g_xr_fbt_table[idx].cmd);
		up_write(&g_fbt_table_rwsem);
		return -EINVAL;
	}
	g_xr_fbt_table[idx].cmd = 0;
	g_xr_fbt_table[idx].func = NULL;
	up_write(&g_fbt_table_rwsem);
	return 0;
}
EXPORT_SYMBOL_GPL(unregister_xr_fbt);

static long xr_fbt_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)(uintptr_t)arg;
	unsigned int idx = _IOC_NR(cmd);
	int ret;

	if (!uarg || _IOC_TYPE(cmd) != PERF_ACTUATOR_MAGIC)
		return -EINVAL;
	if (idx >= XR_FBT_MAX_NR)
		return -ERANGE;

	down_read(&g_fbt_table_rwsem);
	if (!g_xr_fbt_table[idx].func || g_xr_fbt_table[idx].cmd != cmd)
		ret = -ENOENT;
	else
		ret = g_xr_fbt_table[idx].func(uarg);
	up_read(&g_fbt_table_rwsem);
	return ret;
}

static const struct file_operations xr_fbt_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = xr_fbt_ioctl,
	.open = perf_actuator_open,
	.release = perf_actuator_release,
};

static struct miscdevice xr_fbt_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "xr_fbt",
	.fops = &xr_fbt_fops,
};

static int __init perf_actuator_dev_init(void)
{
	int err;

	perf_actuator_common_init();
	err = misc_register(&perf_actuator_device);
	if (err != 0)
		return err;

	err = misc_register(&xr_fbt_device);
	if (err != 0) {
		misc_deregister(&perf_actuator_device);
		return err;
	}

	return 0;
}

static void __exit perf_actuator_dev_exit(void)
{
	misc_deregister(&xr_fbt_device);
	misc_deregister(&perf_actuator_device);
}

module_init(perf_actuator_dev_init);
module_exit(perf_actuator_dev_exit);
MODULE_DESCRIPTION("XRing performance actuator driver");
MODULE_LICENSE("GPL v2");
