// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2022-2025, X-Ring technologies Inc., All rights reserved.
 */

#include "app_router_multiplex/inc/shub_app_router_multiplex.h"
#include "app_data_transfer/inc/shub_shm_ring.h"
#include <soc/xring/sensorhub/app_router/shub_app_router.h>
#include <dt-bindings/xring/platform-specific/ipc_resource.h>
#include <dt-bindings/xring/platform-specific/ipc_tags_sh_ap.h>
#include <soc/xring/sensorhub/shub_notifier.h>
#include <soc/xring/sensorhub/shub_boot_prepare.h>
#include <linux/atomic.h>
#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/semaphore.h>
#include <linux/slab.h>
#include <linux/version.h>
#include <linux/wait.h>
#include <linux/ioctl.h>
#include "soc/xring/sensorhub/sensor_power/shub_sensor_power.h"

#define MERGE_VC_ID_TAG(VC_ID, TAG_ID) (((VC_ID) << 16) | (TAG_ID))
#define CAMERA_INDEX (1)
#define TYPE 0x7A
#define GET_CLIENT_LEFT _IO(TYPE, 1)
#define GET_RX_BUF_SIZE _IO(TYPE, 2)
#define GET_TX_BUF_SIZE _IO(TYPE, 3)
#define GET_PORT_MAX_LEN _IO(TYPE, 4)
#define APT_ACUQIRE _IO(TYPE, 5)

struct app_router_s {
	struct app_router_multiplex *service;
	struct cdev cdev;
};

struct out_warpper {
	char __user *buffer;
	size_t st;
	uint32_t payload;
	struct app_router_multiplex *service;
	uint32_t index;
};

static struct class *dev_class;
static int major;
static int minor;
static dev_t dev;
static struct device *device;
static const char name[] = "app_router_hal";
static struct app_router_s *app_router;
static DEFINE_MUTEX(g_app_router_lock);

static int sh_shub_app_router_cb(struct notifier_block *nb,
				 unsigned long action, void *data)
{
	struct app_router_s *router;

	if (action == ACTION_SH_RESET) {
		pr_info("%s reset receive\n", __func__);
		router = READ_ONCE(app_router);
		if (router && router->service)
			atomic_set(&router->service->sensor_framework_states,
				   STATES_NOT_READY);
#if IS_ENABLED(CONFIG_XRING_SH_APP_ROUTER_RESET_SENSOR_POWER)
		sensor_power_off_all();
		sensor_power_on_all();
#endif
	} else
		pr_warn("%s unknown action[%lu]\n", __func__, action);
	return NOTIFY_DONE;
}

static struct notifier_block sh_reset_notifier = {
	.notifier_call = sh_shub_app_router_cb,
};

static int app_router_open(struct inode *inode, struct file *fp)
{
	pr_info("shub app router open\n");
	fp->private_data = NULL;
	return 0;
}

static int app_router_open_lock(struct inode *inode, struct file *fp)
{
	int res;

	mutex_lock(&g_app_router_lock);
	res = app_router_open(inode, fp);
	mutex_unlock(&g_app_router_lock);

	return res;
}

static int app_router_acquire(struct file *fp, uint32_t index)
{
	uint32_t *idx_ptr;
	int err;

	if (!app_router || !app_router->service)
		return -ENODEV;
	if (index >= MAX_MULTIPLEX_CLIENT)
		return -EINVAL;
	if (fp->private_data)
		return -EBUSY;

	idx_ptr = kmalloc(sizeof(uint32_t), GFP_KERNEL);
	if (!idx_ptr)
		return -ENOMEM;

	err = app_router_multiplex_reg_hal(app_router->service, index);
	if (err) {
		kfree(idx_ptr);
		return err;
	}
	*idx_ptr = index;
	smp_store_release(&fp->private_data, idx_ptr);
	pr_info("open index:%u\n", index);
	return 0;
}

static uint32_t copy_data(uint8_t *first_clip, uint32_t first_len,
			  uint8_t *second_clip, uint32_t second_len, void *arg)
{
	uint32_t all_len = 0;
	uint32_t i;
	uint32_t tmp;
	uint8_t *r_current = first_clip;
	uint32_t len = first_len;

	struct out_warpper *warpper = (struct out_warpper *)arg;
	int clip;
	int err = 0;

	for (clip = 0; clip < 2; clip++) {
		uint32_t wake_cnt = 0;
		bool short_buf = false;

		for (i = 0; i < len;) {
			struct adt_packet hdr;

			if (len - i < sizeof(struct adt_packet))
				break;
			memcpy(&hdr, r_current, sizeof(hdr));
			if (hdr.type == DISCARD_PACKET)
				break;
			tmp = sizeof(struct adt_packet) + hdr.data_len;
			if (tmp > len - i)
				break;
			if (tmp > warpper->st - warpper->payload - all_len) {
				short_buf = true;
				break;
			}
			if (hdr.is_wakeup)
				wake_cnt++;
			all_len += tmp;
			i += tmp;
			r_current += tmp;
		}
		if (all_len) {
			err = copy_to_user(warpper->buffer + warpper->payload,
					   r_current - all_len, all_len);
			if (err && clip)
				return first_len;
			else if (err)
				return 0;
			if (wake_cnt)
				app_router_multiplex_wakeup_dec(warpper->service,
								warpper->index,
								wake_cnt);
		}
		warpper->payload += all_len;
		if (short_buf)
			return clip ? (first_len + i) : i;
		len = second_len;
		r_current = second_clip;
		all_len = 0;
	}
	return first_len + second_len;
}

static ssize_t app_router_read(struct file *fp, char __user *buffer, size_t st,
			       loff_t *pos)
{
	uint32_t index;
	struct out_warpper warpper = { .buffer = buffer,
				       .st = st,
				       .payload = 0 };

	if (!app_router || !app_router->service)
		return -ENODEV;
	if (!fp->private_data)
		return -EFAULT;
	if (st < app_router->service->service->rx->size)
		return -EINVAL;
	index = *(uint32_t *)fp->private_data;
	if (index >= MAX_MULTIPLEX_CLIENT || !app_router->service->buffers[index])
		return -EINVAL;

	if (buffer_empty(app_router->service->buffers[index]))
		return 0;
	warpper.service = app_router->service;
	warpper.index = index;
	buffer_read(app_router->service->buffers[index], copy_data,
		    (void *)&warpper);
	return warpper.payload;
}

static ssize_t app_router_read_lock(struct file *fp, char __user *buffer,
				    size_t st, loff_t *pos)
{
	ssize_t res;

	mutex_lock(&g_app_router_lock);
	res = app_router_read(fp, buffer, st, pos);
	mutex_unlock(&g_app_router_lock);

	return res;
}

static ssize_t app_router_write(struct file *fp, const char __user *buffer,
				size_t write_size, loff_t *pos)
{
	uint8_t raw_meta[sizeof(struct msg_meta)];
	struct msg_meta meta;
	int err;
	uint32_t index;
	struct private_data_s *private_data;
	int written_size;

	if (!app_router || !app_router->service)
		return -ENODEV;
	if (!is_shub_boot_done())
		return -EAGAIN;
	if (!fp->private_data)
		return -EFAULT;
	if (write_size != sizeof(meta))
		return -EINVAL;
	if (!buffer)
		return -EINVAL;

	if (atomic_read(&app_router->service->sensor_framework_states) !=
	    STATES_READY)
		return -EAGAIN;

	index = *(uint32_t *)fp->private_data;
	if (index >= MAX_MULTIPLEX_CLIENT)
		return -EINVAL;
	private_data = app_router->service->private_datas[index];
	if (!private_data || !private_data->buffer)
		return -ENODEV;
	memset(raw_meta, 0, sizeof(raw_meta));
	if (copy_from_user(raw_meta, buffer, sizeof(raw_meta)))
		return -EFAULT;
	if (raw_meta[offsetof(struct msg_meta, need_rsp)] > 1U ||
	    raw_meta[offsetof(struct msg_meta, is_response)] > 1U ||
	    raw_meta[offsetof(struct msg_meta, disconnect)] > 1U ||
	    raw_meta[offsetof(struct msg_meta, rsvd_attr0)] > 1U ||
	    raw_meta[offsetof(struct msg_meta, rsvd_attr1)] > 1U) {
		pr_err("invalid packet attr fields\n");
		return -EINVAL;
	}
	memcpy(&meta, raw_meta, sizeof(meta));
	if (!meta.bit_flag) {
		pr_err("bit_flag is zero, no target client\n");
		return -EINVAL;
	}
	if ((meta.msg && meta.msg_len == 0) ||
	    (!meta.msg && meta.msg_len > 0)) {
		pr_err("invalid msg param. msg:%pK, msg_len:%u\n",
		       meta.msg, meta.msg_len);
		return -EINVAL;
	}

	if (app_router->service->service->tx->size <= sizeof(struct adt_packet) ||
	    meta.msg_len >
	    app_router->service->service->tx->size - sizeof(struct adt_packet)) {
		pr_err("attr.msg_len over tx size.\n");
		return -EINVAL;
	}

	if (meta.msg_len > 0) {
		err = copy_from_user(private_data->buffer, meta.msg, meta.msg_len);
		if (err)
			return -EFAULT;
		meta.msg = private_data->buffer;
	} else {
		meta.msg = NULL;
	}

	written_size = app_router_multiplex_send(app_router->service, &meta);

	return written_size <= 0 ? written_size : sizeof(meta);
}

static ssize_t app_router_write_lock(struct file *fp, const char __user *buffer,
				     size_t write_size, loff_t *pos)
{
	ssize_t res;

	mutex_lock(&g_app_router_lock);
	res = app_router_write(fp, buffer, write_size, pos);
	mutex_unlock(&g_app_router_lock);

	return res;
}

static int app_router_release(struct inode *inode, struct file *fp)
{
	uint32_t index;

	pr_info("shub app router release\n");
	if (!fp->private_data)
		return 0;

	index = *(uint32_t *)fp->private_data;
	if (app_router && app_router->service && index < MAX_MULTIPLEX_CLIENT) {
		if (index != CAMERA_INDEX)
			app_router_multiplex_notify_exit(app_router->service, index);
		app_router_multiplex_unreg_hal(app_router->service, index);
		app_router_multiplex_wakeup_force_relax(app_router->service, index);
	}
	kfree(fp->private_data);
	fp->private_data = NULL;
	pr_info("shub app router release done\n");
	return 0;
}

static int app_router_release_lock(struct inode *inode, struct file *fp)
{
	int res;

	mutex_lock(&g_app_router_lock);
	res = app_router_release(inode, fp);
	mutex_unlock(&g_app_router_lock);

	return res;
}

int app_router_notify_exit(unsigned int index)
{
	int ret;

	if (index >= MAX_MULTIPLEX_CLIENT)
		return -EINVAL;
	mutex_lock(&g_app_router_lock);
	if (!app_router || !app_router->service)
		ret = -ENODEV;
	else
		ret = app_router_multiplex_notify_exit(app_router->service, index);
	mutex_unlock(&g_app_router_lock);
	return ret;
}
EXPORT_SYMBOL(app_router_notify_exit);

static long app_router_ioctl(struct file *fp, unsigned int cmd,
			     unsigned long arg)
{
	int left = 0;
	int err = 0;
	uint32_t len = 0;
	uint32_t index = 0;

	if (!app_router || !app_router->service)
		return -ENODEV;
	if (!arg)
		return -EINVAL;

	switch (cmd) {
	case GET_CLIENT_LEFT:
		left = app_router_multiplex_client_left(app_router->service);
		err = copy_to_user((void __user *)arg, &left, sizeof(left)) ? -EFAULT : 0;
		break;
	case GET_RX_BUF_SIZE:
		if (!app_router->service->service || !app_router->service->service->rx) {
			err = -ENODEV;
			break;
		}
		err = copy_to_user((void __user *)arg,
				   &app_router->service->service->rx->size,
				   sizeof(uint32_t)) ? -EFAULT : 0;
		break;
	case GET_TX_BUF_SIZE:
		if (!app_router->service->service || !app_router->service->service->tx ||
		    app_router->service->service->tx->size < sizeof(struct adt_packet)) {
			err = -ENODEV;
			break;
		}
		len = app_router->service->service->tx->size -
		      sizeof(struct adt_packet);
		err = copy_to_user((void __user *)arg, &len, sizeof(uint32_t)) ? -EFAULT : 0;
		break;
	case GET_PORT_MAX_LEN:
		if (!app_router->service->service || !app_router->service->service->port) {
			err = -ENODEV;
			break;
		}
		err = copy_to_user((void __user *)arg,
				   &app_router->service->service->port->max_len,
				   sizeof(uint32_t)) ? -EFAULT : 0;
		break;
	case APT_ACUQIRE:
		if (copy_from_user(&index, (void __user *)arg, sizeof(uint32_t))) {
			err = -EFAULT;
			break;
		}
		err = app_router_acquire(fp, index);
		break;
	default:
		err = -ENOTTY;
		break;
	}
	return err;
}

static long app_router_ioctl_lock(struct file *fp, unsigned int cmd,
				  unsigned long arg)
{
	long res;

	mutex_lock(&g_app_router_lock);
	res = app_router_ioctl(fp, cmd, arg);
	mutex_unlock(&g_app_router_lock);

	return res;
}

static unsigned int app_router_poll(struct file *fp, poll_table *wait)
{
	unsigned int mask = 0;
	uint32_t *idx_ptr;
	uint32_t index;
	struct private_data_s *private_data;

	mutex_lock(&g_app_router_lock);
	idx_ptr = smp_load_acquire(&fp->private_data);
	if (unlikely(!app_router || !app_router->service || !idx_ptr)) {
		mutex_unlock(&g_app_router_lock);
		return EPOLLERR;
	}
	index = *idx_ptr;
	if (unlikely(index >= MAX_MULTIPLEX_CLIENT)) {
		mutex_unlock(&g_app_router_lock);
		return EPOLLERR;
	}
	private_data = app_router->service->private_datas[index];
	if (unlikely(!private_data || !app_router->service->buffers[index])) {
		mutex_unlock(&g_app_router_lock);
		return EPOLLERR;
	}

	app_router_multiplex_wakeup_relax_idle(app_router->service, index);
	poll_wait(fp, &private_data->ready, wait);
	if (unlikely(app_router_multiplex_consume_reset(app_router->service, index)))
		mask |= POLLPRI;
	if (!buffer_empty(app_router->service->buffers[index]))
		mask |= POLLIN | POLLRDNORM;
	mutex_unlock(&g_app_router_lock);
	return mask;
}

static const struct file_operations fops = {
	.owner = THIS_MODULE,
	.open = app_router_open_lock,
	.read = app_router_read_lock,
	.write = app_router_write_lock,
	.release = app_router_release_lock,
	.unlocked_ioctl = app_router_ioctl_lock,
	.poll = app_router_poll,
};

static int shub_app_router_init(void)
{
	int err = 0;
	struct port_ops *ipc_port = get_ipc_port();
	const uint32_t rx_buf_size = ipc_port->max_len * 2;
	const uint32_t tx_buf_size = ipc_port->max_len;
	const int ipc_channel = MERGE_VC_ID_TAG(IPC_VC_AO_NS_SH_AP_DATA_TRANS,
						TAG_SH_SENSOR_FRAMEWORK);

	err = alloc_chrdev_region(&dev, minor, 1, name);
	major = MAJOR(dev);

	if (err < 0) {
		pr_err("register dev error!\n");
		return err;
	}

	app_router = kzalloc(sizeof(struct app_router_s), GFP_KERNEL);
	if (!app_router) {
		err = -ENOMEM;
		goto fail;
	}

	err = app_router_multiplex_init(&app_router->service, ipc_port,
					tx_buf_size, rx_buf_size, ipc_channel);
	if (err)
		goto fail;
	err = app_router_multiplex_add_monitor(app_router->service,
					       ipc_channel);
	if (err)
		goto add_monitor_fail;
	err = sh_reset_notifier_register(&sh_reset_notifier);
	if (err)
		goto add_monitor_fail;

	cdev_init(&app_router->cdev, &fops);
	app_router->cdev.owner = THIS_MODULE;
	app_router->cdev.ops = &fops;

	err = cdev_add(&app_router->cdev, dev, 1);
	if (err) {
		pr_err("ERROR: cdev_add\n");
		goto dev_add_fail;
	}
	dev_class = class_create(name);

	if (IS_ERR(dev_class)) {
		err = PTR_ERR(dev_class);
		dev_class = NULL;
		pr_err("Unable to class_create\n");
		goto class_create_fail;
	}
	device = device_create(dev_class, NULL, dev, NULL, name);
	if (IS_ERR(device)) {
		err = PTR_ERR(device);
		device = NULL;
		pr_err("Unable to device_create\n");
		goto device_create_fail;
	}

	if (is_shub_dts_enable())
		(void)shm_manager_init();

	pr_info("%s init, major = %d\n", name, major);
	return 0;

device_create_fail:
	class_destroy(dev_class);
	dev_class = NULL;

class_create_fail:
	cdev_del(&app_router->cdev);

dev_add_fail:
	sh_reset_notifier_unregister(&sh_reset_notifier);

add_monitor_fail:
	app_router_multiplex_del_monitor(app_router->service, ipc_channel);
	app_router_multiplex_deinit(app_router->service);

fail:
	kfree(app_router);
	app_router = NULL;
	unregister_chrdev_region(dev, 1);
	return err;
}

static void shub_app_router_exit(void)
{
	struct app_router_s *router;
	const int ipc_channel = MERGE_VC_ID_TAG(IPC_VC_AO_NS_SH_AP_DATA_TRANS,
						TAG_SH_SENSOR_FRAMEWORK);

	if (dev_class) {
		device_destroy(dev_class, dev);
		class_destroy(dev_class);
		dev_class = NULL;
		device = NULL;
	}
	shm_manager_uninit();
	mutex_lock(&g_app_router_lock);
	router = app_router;
	WRITE_ONCE(app_router, NULL);
	mutex_unlock(&g_app_router_lock);
	if (router) {
		cdev_del(&router->cdev);
		sh_reset_notifier_unregister(&sh_reset_notifier);
		if (router->service) {
			app_router_multiplex_del_monitor(router->service, ipc_channel);
			app_router_multiplex_deinit(router->service);
		}
		kfree(router);
	}
	unregister_chrdev_region(dev, 1);

	pr_info("%s exit!\n", name);
}

module_init(shub_app_router_init);
module_exit(shub_app_router_exit);

MODULE_AUTHOR("X-Ring technologies Inc");
MODULE_DESCRIPTION("XRing App Router Hal Entry");
MODULE_LICENSE("GPL v2");
