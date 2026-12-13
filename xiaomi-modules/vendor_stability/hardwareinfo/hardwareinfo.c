#include <linux/errno.h>
#include <linux/uaccess.h>
#include <asm/io.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/string.h>
#include <asm/setup.h>
#include <linux/kobject.h>
#include <linux/slab.h>
#include <linux/bitops.h>

#define MAX_HARDWAREINFO_LEN	4*1024
#define DATABUF_LEN		256
#define OFFSET(x)		strlen(x)

static DEFINE_MUTEX(hwinfo_mutex);
char *hardwareinfo_buff = NULL;

static ssize_t read_xiaomi_hardw_info(struct kobject* kodjs,struct kobj_attribute *attr,char *buf)
{
	ssize_t n;

	mutex_lock(&hwinfo_mutex);
	n = sysfs_emit(buf, "%s\n", hardwareinfo_buff ? hardwareinfo_buff : "");
	mutex_unlock(&hwinfo_mutex);
	return n;
}

static ssize_t write_xiaomi_hardw_info(struct kobject *kobj, struct kobj_attribute *attr,const char *buf, size_t len)
{
	char *mid_buff = NULL;
	size_t cur_len;
	size_t add_len;
	ssize_t ret = -EINVAL;

	if (!buf || len == 0)
		return -EINVAL;

	mutex_lock(&hwinfo_mutex);
	if (!hardwareinfo_buff) {
		ret = -ENODEV;
		goto fail_end;
	}
	mid_buff = kzalloc(DATABUF_LEN, GFP_KERNEL);
	if (!mid_buff) {
		ret = -ENOMEM;
		goto fail_end;
	}
	add_len = min_t(size_t, strnlen(buf, len), DATABUF_LEN - 1);
	memcpy(mid_buff, buf, add_len);
	mid_buff[add_len] = '\0';

	if (!add_len) {
		pr_err("mid_buff is empty\n");
		goto fail_end;
	}
	cur_len = strnlen(hardwareinfo_buff, MAX_HARDWAREINFO_LEN - 1);
	/* Reserve 2 bytes (trailing '\n' in sysfs_emit + NUL) inside PAGE_SIZE */
	if (add_len >= (MAX_HARDWAREINFO_LEN - 1 - cur_len)) {
		pr_err("Fail get data {%s},Out of hardwareinfo_buff MAX.\n", mid_buff);
		ret = -ENOSPC;
		goto fail_end;
	}
	memcpy(hardwareinfo_buff + cur_len, mid_buff, add_len);
	hardwareinfo_buff[cur_len + add_len] = '\0';

	kfree(mid_buff);
	mutex_unlock(&hwinfo_mutex);
	return len;
fail_end:
	kfree(mid_buff);
	mutex_unlock(&hwinfo_mutex);
	return ret;
}
static struct kobj_attribute hardw_info_attr = __ATTR(hardw_info, S_IWUSR|S_IRUSR, read_xiaomi_hardw_info, write_xiaomi_hardw_info);

static struct attribute *xiaomi_hardwareinfo_attrs[] = {
	&hardw_info_attr.attr,
   NULL,
};

static struct attribute_group attr_hardwareinfo_group = {
   .attrs = xiaomi_hardwareinfo_attrs,
};

static struct kobject *hardware_info_to_dump_kobj;

static int __init hardware_info_to_dump_init(void)
{
	int ret;

	/*Allocate memory*/
	hardwareinfo_buff = kzalloc(MAX_HARDWAREINFO_LEN, GFP_KERNEL);
	if(!hardwareinfo_buff)
	{
		pr_err("Failed to kzalloc hardwareinfo_buff\n");
		ret = -ENOMEM;
		goto build_fail;
	}


	hardware_info_to_dump_kobj = kobject_create_and_add("hardware_info_to_dump", kernel_kobj);
	if(!hardware_info_to_dump_kobj){
		pr_err("hardware_info_to_dump create fail \n");
		kfree(hardwareinfo_buff);
		hardwareinfo_buff = NULL;
		return -ENOMEM;
	}

	ret = sysfs_create_group(hardware_info_to_dump_kobj, &attr_hardwareinfo_group);
	if (ret){
		kobject_put(hardware_info_to_dump_kobj);
		hardware_info_to_dump_kobj = NULL;
		kfree(hardwareinfo_buff);
		hardwareinfo_buff = NULL;
		pr_err("sysfs_create_group create fail \n");
	}

build_fail:
	return ret;
}

static void __exit hardware_info_to_dump_exit(void)
{
	if(hardware_info_to_dump_kobj){
		sysfs_remove_group(hardware_info_to_dump_kobj, &attr_hardwareinfo_group);
		kobject_put(hardware_info_to_dump_kobj);
		hardware_info_to_dump_kobj = NULL;
	}
	if (hardwareinfo_buff) {
		kfree(hardwareinfo_buff);
		hardwareinfo_buff = NULL;
	}
}

module_init(hardware_info_to_dump_init);
module_exit(hardware_info_to_dump_exit);
MODULE_DESCRIPTION("Xiaomi vendor hardwareinfo driver");
MODULE_LICENSE("GPL");
