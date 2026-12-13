// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room mi_thermal_interface driver for XRING O1 (o2s) Linux 6.18.32-4k.
 * Implements /sys/class/mi_thermal/thermal_message sysfs controls including
 * ipa_cdev_limits validation via xring_k6_logic.h, with optional board-sensor
 * DT lookup (compatible = "thermal-message") and strict LIFO teardown.
 */
#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/thermal.h>
#include <xring_k6_logic.h>

#define MI_THERM_MAX_STR   64
#define MI_THERM_DEFAULT_BOARD_TEMP 30000

struct mi_therm_state {
	struct mutex lock;
	struct class *cls;
	struct device *dev;
	char board_sensor[MI_THERM_MAX_STR];
	char ipa_cdev_str[128];
	int sconfig;
	int screen_state;
	int balance_mode;
	int temp_state;
	int board_sensor_temp;
	int boost;
	int modem_limit;
	int wifi_limit;
	int market_download_limit;
	int flash_state;
	struct xring_ipa_cdev_limits ipa_limits;
};

static struct mi_therm_state *g_therm;

static ssize_t board_sensor_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct mi_therm_state *st = g_therm;
	ssize_t ret;

	if (!st)
		return -ENODEV;
	mutex_lock(&st->lock);
	ret = sysfs_emit(buf, "%s\n", st->board_sensor);
	mutex_unlock(&st->lock);
	return ret;
}
static DEVICE_ATTR_RO(board_sensor);

static ssize_t board_sensor_temp_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct mi_therm_state *st = g_therm;
	struct thermal_zone_device *tzd;
	int temp = MI_THERM_DEFAULT_BOARD_TEMP;

	if (!st)
		return -ENODEV;

	mutex_lock(&st->lock);
	if (st->board_sensor[0] != '\0') {
		tzd = thermal_zone_get_zone_by_name(st->board_sensor);
		if (!IS_ERR_OR_NULL(tzd)) {
			if (thermal_zone_get_temp(tzd, &temp) == 0)
				st->board_sensor_temp = temp;
		}
	}
	temp = st->board_sensor_temp;
	mutex_unlock(&st->lock);
	return sysfs_emit(buf, "%d\n", temp);
}
static DEVICE_ATTR_RO(board_sensor_temp);

#define MI_THERM_INT_ATTR(_name, _field, _min, _max) \
static ssize_t _name##_show(struct device *dev, \
			    struct device_attribute *attr, char *buf) \
{ \
	struct mi_therm_state *st = g_therm; \
	int v; \
	if (!st) \
		return -ENODEV; \
	mutex_lock(&st->lock); \
	v = st->_field; \
	mutex_unlock(&st->lock); \
	return sysfs_emit(buf, "%d\n", v); \
} \
static ssize_t _name##_store(struct device *dev, \
			     struct device_attribute *attr, \
			     const char *buf, size_t count) \
{ \
	struct mi_therm_state *st = g_therm; \
	int v = 0; \
	if (!st) \
		return -ENODEV; \
	if (!buf || count == 0 || count > MI_THERM_MAX_STR) \
		return -EINVAL; \
	if (kstrtoint(buf, 10, &v) != 0 || v < (_min) || v > (_max)) \
		return -EINVAL; \
	mutex_lock(&st->lock); \
	st->_field = v; \
	mutex_unlock(&st->lock); \
	return count; \
} \
static DEVICE_ATTR_RW(_name)

MI_THERM_INT_ATTR(sconfig, sconfig, -1, 1024);
MI_THERM_INT_ATTR(screen_state, screen_state, 0, 1);
MI_THERM_INT_ATTR(balance_mode, balance_mode, 0, 16);
MI_THERM_INT_ATTR(temp_state, temp_state, 0, 64);
MI_THERM_INT_ATTR(boost, boost, 0, 16);
MI_THERM_INT_ATTR(modem_limit, modem_limit, 0, 1024);
MI_THERM_INT_ATTR(wifi_limit, wifi_limit, 0, 1024);
MI_THERM_INT_ATTR(market_download_limit, market_download_limit, 0, 1024);
MI_THERM_INT_ATTR(flash_state, flash_state, 0, 16);

static ssize_t ipa_cdev_limits_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct mi_therm_state *st = g_therm;
	ssize_t ret;

	if (!st)
		return -ENODEV;
	mutex_lock(&st->lock);
	ret = sysfs_emit(buf, "%s\n", st->ipa_cdev_str);
	mutex_unlock(&st->lock);
	return ret;
}

static ssize_t ipa_cdev_limits_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct mi_therm_state *st = g_therm;
	char tmp[128] = { 0 };
	char *trimmed;
	struct xring_ipa_cdev_limits parsed = { 0 };
	int rc;

	if (!st)
		return -ENODEV;
	if (!buf || count == 0 || count >= sizeof(tmp))
		return -EINVAL;

	memcpy(tmp, buf, count);
	tmp[count] = '\0';
	trimmed = strim(tmp);

	rc = xring_k6_thermal_parse_ipa_limits(trimmed, &parsed);
	if (rc != 0)
		return rc;

	mutex_lock(&st->lock);
	st->ipa_limits = parsed;
	strscpy(st->ipa_cdev_str, trimmed, sizeof(st->ipa_cdev_str));
	mutex_unlock(&st->lock);
	return count;
}
static DEVICE_ATTR_RW(ipa_cdev_limits);

static struct attribute *g_therm_attrs[] = {
	&dev_attr_board_sensor.attr,
	&dev_attr_board_sensor_temp.attr,
	&dev_attr_sconfig.attr,
	&dev_attr_screen_state.attr,
	&dev_attr_balance_mode.attr,
	&dev_attr_temp_state.attr,
	&dev_attr_boost.attr,
	&dev_attr_modem_limit.attr,
	&dev_attr_wifi_limit.attr,
	&dev_attr_market_download_limit.attr,
	&dev_attr_flash_state.attr,
	&dev_attr_ipa_cdev_limits.attr,
	NULL,
};

static const struct attribute_group g_therm_attr_group = {
	.attrs = g_therm_attrs,
};

static const struct attribute_group *g_therm_attr_groups[] = {
	&g_therm_attr_group,
	NULL,
};

static int __init mi_thermal_interface_init(void)
{
	struct mi_therm_state *st;
	struct device_node *np;
	const char *sensor = NULL;

	st = kzalloc(sizeof(*st), GFP_KERNEL);
	if (!st)
		return -ENOMEM;

	mutex_init(&st->lock);
	st->sconfig = 0;
	st->board_sensor_temp = MI_THERM_DEFAULT_BOARD_TEMP;
	strscpy(st->board_sensor, "VIRTUAL-SENSOR0", sizeof(st->board_sensor));
	strscpy(st->ipa_cdev_str, "cpu0:0 cpu2:0 cpu4:0 cpu8:0 gpu:0",
		sizeof(st->ipa_cdev_str));

	np = of_find_node_by_name(NULL, "thermal-message");
	if (np) {
		if (of_property_read_string(np, "board-sensor", &sensor) == 0 && sensor)
			strscpy(st->board_sensor, sensor, sizeof(st->board_sensor));
		of_node_put(np);
	}

	st->cls = class_create("mi_thermal");
	if (IS_ERR(st->cls)) {
		int err = PTR_ERR(st->cls);

		mutex_destroy(&st->lock);
		kfree(st);
		return err;
	}

	g_therm = st;
	st->dev = device_create_with_groups(st->cls, NULL, MKDEV(0, 0), st,
					    g_therm_attr_groups, "thermal_message");
	if (IS_ERR(st->dev)) {
		int err = PTR_ERR(st->dev);

		g_therm = NULL;
		class_destroy(st->cls);
		mutex_destroy(&st->lock);
		kfree(st);
		return err;
	}

	return 0;
}

static void __exit mi_thermal_interface_exit(void)
{
	struct mi_therm_state *st = g_therm;

	if (!st)
		return;

	if (st->dev)
		device_unregister(st->dev);
	g_therm = NULL;
	if (st->cls)
		class_destroy(st->cls);
	mutex_destroy(&st->lock);
	kfree(st);
}

module_init(mi_thermal_interface_init);
module_exit(mi_thermal_interface_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Clean-room Xiaomi thermal message interface for XRING O1 (o2s)");
