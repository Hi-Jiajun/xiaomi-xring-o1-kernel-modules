// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room optional read-only/sink compatibility stub for XRING O1 (o2s).
 * Provides deterministic, zero-MMIO sysfs/procfs placeholders when closed-source
 * telemetry/QoS/memory accounting vendor modules are omitted.
 */
#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sysfs.h>

#define MI_COMPAT_STUB_MAX_BUF 128

static struct class *g_compat_class;
static struct device *g_compat_dev;
static DEFINE_MUTEX(g_compat_lock);
static atomic_t g_compat_sink_writes = ATOMIC_INIT(0);
static u32 g_compat_mode;

static ssize_t status_show(struct device *dev,
			   struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "stub_active=1 sink_writes=%d mode=%u\n",
			  atomic_read(&g_compat_sink_writes),
			  READ_ONCE(g_compat_mode));
}
static DEVICE_ATTR_RO(status);

static ssize_t mode_show(struct device *dev,
			 struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(g_compat_mode));
}

static ssize_t mode_store(struct device *dev,
			  struct device_attribute *attr,
			  const char *buf, size_t count)
{
	u32 val = 0;

	if (!buf || count == 0 || count > MI_COMPAT_STUB_MAX_BUF)
		return -EINVAL;
	if (kstrtou32(buf, 0, &val) != 0)
		return -EINVAL;

	mutex_lock(&g_compat_lock);
	WRITE_ONCE(g_compat_mode, val);
	atomic_inc(&g_compat_sink_writes);
	mutex_unlock(&g_compat_lock);
	return count;
}
static DEVICE_ATTR_RW(mode);

static ssize_t telemetry_sink_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "0\n");
}

static ssize_t telemetry_sink_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	if (!buf || count == 0 || count > PAGE_SIZE)
		return -EINVAL;
	atomic_inc(&g_compat_sink_writes);
	return count;
}
static DEVICE_ATTR_RW(telemetry_sink);

static struct attribute *g_compat_attrs[] = {
	&dev_attr_status.attr,
	&dev_attr_mode.attr,
	&dev_attr_telemetry_sink.attr,
	NULL,
};

static const struct attribute_group g_compat_attr_group = {
	.attrs = g_compat_attrs,
};

static const struct attribute_group *g_compat_attr_groups[] = {
	&g_compat_attr_group,
	NULL,
};

static int __init mi_compat_stub_init(void)
{
	struct class *cls;
	struct device *dev;

	cls = class_create("mi_compat_stub");
	if (IS_ERR(cls))
		return PTR_ERR(cls);

	dev = device_create_with_groups(cls, NULL, MKDEV(0, 0), NULL,
					g_compat_attr_groups, "stub0");
	if (IS_ERR(dev)) {
		class_destroy(cls);
		return PTR_ERR(dev);
	}

	g_compat_class = cls;
	g_compat_dev = dev;
	return 0;
}

static void __exit mi_compat_stub_exit(void)
{
	if (g_compat_dev) {
		device_unregister(g_compat_dev);
		g_compat_dev = NULL;
	}
	if (g_compat_class) {
		class_destroy(g_compat_class);
		g_compat_class = NULL;
	}
	mutex_destroy(&g_compat_lock);
}

module_init(mi_compat_stub_init);
module_exit(mi_compat_stub_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Clean-room optional HyperOS 4 read-only/sink compatibility stub");
