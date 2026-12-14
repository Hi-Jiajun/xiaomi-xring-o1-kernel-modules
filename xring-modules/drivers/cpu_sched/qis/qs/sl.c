// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room OS-CPU Speedlock rwsem reader boost for XRING O1
 * (OS4.0.5.0 / Linux 6.18.32-4k).
 *
 * Boosts non-QoS threads of high-QoS processes (proc static QoS >= 7) to
 * g_sl_prio while waiting on a reader rwsem, restoring VIP priority on release.
 */

#define pr_fmt(fmt) "sl: " fmt

#ifndef OS_CPU_QS_HOST_TEST
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/rwsem.h>
#include <linux/sched.h>
#include <linux/sysfs.h>
#if defined(__has_include) && __has_include("xring_k7_vh_compat.h")
#include "xring_k7_vh_compat.h"
#elif IS_ENABLED(CONFIG_ANDROID_VENDOR_HOOKS)
#define XRING_K7_USE_VENDOR_HOOKS	1
#define XRING_VH_REGISTER(hook, probe, data)	register_trace_##hook((probe), (data))
#define XRING_VH_UNREGISTER(hook, probe, data)	unregister_trace_##hook((probe), (data))
#else
#define XRING_K7_USE_VENDOR_HOOKS	0
#define XRING_VH_REGISTER(hook, probe, data)	((void)(probe), (void)(data), 0)
#define XRING_VH_UNREGISTER(hook, probe, data)	((void)(probe), (void)(data), 0)
#endif
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/dtask.h>
#endif

#include "os_cpu_qs.h"
#include "trace_os_cpu_qs.h"

#define SL_STATIC static
#else /* OS_CPU_QS_HOST_TEST */
#define SL_STATIC
#endif /* !OS_CPU_QS_HOST_TEST */

SL_STATIC u32 g_sl_enable;
SL_STATIC unsigned int g_sl_prio = SL_DEFAULT_VIP_PRIO;

SL_STATIC void sl_vh_rwsem_read_wait_start(void *data, struct rw_semaphore *sem)
{
	struct task_struct *tsk = current;
	struct qs_struct *qs;
	int prio;

	(void)data;
	if (!READ_ONCE(g_sl_enable))
		return;
	if (is_qos_task(tsk))
		return;
	if (get_proc_static_qos_lvl(tsk) < QS_QOS_LVL_SL_PROC_MIN)
		return;

	qs = task_to_qs(tsk);
	if (!qs)
		return;
	if (qs_word_read(qs) & QS_BIT_VIP_SCHED)
		return;

	prio = (int)READ_ONCE(g_sl_prio);
	if (set_vip_prio(tsk, prio, false) == 0) {
		trace_sl_set(tsk, prio, (unsigned long)sem);
		qs_word_update(qs, 0U, QS_BIT_SPEEDLOCK);
	}
}

SL_STATIC void sl_vh_rwsem_lock_released(void *data, struct rw_semaphore *sem)
{
	struct task_struct *tsk = current;
	struct qs_struct *qs;
	u32 old;

	(void)data;
	qs = task_to_qs(tsk);
	if (!qs)
		return;

	old = qs_word_fetch_update(qs, QS_BIT_SPEEDLOCK, 0U);
	if (!(old & QS_BIT_SPEEDLOCK))
		return;

	/* Preserve overlapping QoS VIP boost until UNSET/UNINHERIT restores it. */
	if (!(old & QS_BIT_VIP_SCHED))
		restore_vip_prio(tsk);
	trace_sl_reset(tsk, (unsigned long)sem);
}

SL_STATIC ssize_t sl_enable_show(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 char *buf)
{
	(void)kobj;
	(void)attr;
	return scnprintf(buf, PAGE_SIZE, "enable:\t%d\n",
			 READ_ONCE(g_sl_enable));
}

SL_STATIC ssize_t sl_enable_store(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	unsigned int val = 0;

	(void)kobj;
	(void)attr;
	if (kstrtouint(buf, 0, &val)) {
		pr_err("speedlock store: parse enable failed\n");
		return -EINVAL;
	}
	WRITE_ONCE(g_sl_enable, val ? 1U : 0U);
	return count;
}

SL_STATIC ssize_t sl_prio_show(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       char *buf)
{
	(void)kobj;
	(void)attr;
	return snprintf(buf, PAGE_SIZE, "sl prio:\t%d\n",
			READ_ONCE(g_sl_prio));
}

SL_STATIC ssize_t sl_prio_store(struct kobject *kobj,
				struct kobj_attribute *attr,
				const char *buf, size_t count)
{
	unsigned int val = 0;

	(void)kobj;
	(void)attr;
	if (kstrtouint(buf, 0, &val)) {
		pr_err("sl prio store: parse value failed\n");
		return -EINVAL;
	}
	if (val < SL_PRIO_MIN || val > SL_PRIO_MAX) {
		pr_err("sl prio store: invalid value[%u]\n", val);
		return -EINVAL;
	}
	WRITE_ONCE(g_sl_prio, val);
	return count;
}

#ifndef OS_CPU_QS_HOST_TEST
static struct kobj_attribute sl_enable_attr =
	__ATTR(sl_enable, QS_SYSFS_MODE, sl_enable_show, sl_enable_store);
static struct kobj_attribute sl_prio_attr =
	__ATTR(sl_prio, QS_SYSFS_MODE, sl_prio_show, sl_prio_store);

static struct attribute *sl_attrs[] = {
	&sl_enable_attr.attr,
	&sl_prio_attr.attr,
	NULL,
};

static struct attribute_group sl_attr_group = {
	.attrs = sl_attrs,
};

int sl_init(void)
{
	struct kobject *sl_kobj;
	int ret;

	ret = XRING_VH_REGISTER(android_vh_rwsem_lock_released,
				sl_vh_rwsem_lock_released, NULL);
	if (ret < 0)
		return ret;

	ret = XRING_VH_REGISTER(android_vh_rwsem_read_wait_start,
				sl_vh_rwsem_read_wait_start, NULL);
	if (ret < 0)
		goto err_unreg_rel;

	sl_kobj = kobject_create_and_add("speedlock", kernel_kobj);
	if (!sl_kobj) {
		ret = -ENOMEM;
		goto err_unreg_wait;
	}

	ret = sysfs_create_group(sl_kobj, &sl_attr_group);
	if (ret) {
		kobject_put(sl_kobj);
		pr_err("speedlock init: failed to create sys node\n");
		goto err_unreg_wait;
	}

	return 0;

err_unreg_wait:
	XRING_VH_UNREGISTER(android_vh_rwsem_read_wait_start,
			    sl_vh_rwsem_read_wait_start, NULL);
err_unreg_rel:
	XRING_VH_UNREGISTER(android_vh_rwsem_lock_released,
			    sl_vh_rwsem_lock_released, NULL);
	return ret;
}
#endif /* !OS_CPU_QS_HOST_TEST */
