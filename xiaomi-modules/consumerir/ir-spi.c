/*
 * Copyright (c) 2016 Samsung Electronics Co., Ltd.
 * Author: Andi Shyti <andi.shyti@samsung.it>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * SPI driven IR LED device driver
 */
#include <linux/init.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/list.h>
#include <linux/errno.h>
#include <linux/compat.h>
#include <linux/delay.h>
#include <linux/kthread.h>

#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/types.h>

#ifdef CONFIG_OF
#include <linux/of_device.h>
#include <linux/of.h>
#endif
#include <linux/gpio.h>

#include <asm/delay.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of_gpio.h>
#include <linux/regulator/consumer.h>
#include <linux/spi/spi.h>
#include <linux/miscdevice.h>
#include <uapi/linux/lirc.h>
#include <asm/uaccess.h>

#define IR_SPI_DRIVER_NAME		"ir-spi"

#define IR_SPI_DEFAULT_FREQUENCY	1920000
#define IR_SPI_BIT_PER_WORD		    32
#define IR_SPI_DATA_BUFFER		    150000
#define IR_SPI_MAX_BUFSIZE		    (4 * 1024 * 1024)

struct ir_spi_data *ir_spi_data_g;

struct ir_spi_data {
	u16 nusers;
	int power_gpio;
	int buffer_size;

	u8 *buffer;

	dev_t devt;
	struct spi_device *spi;
	struct spi_transfer xfer;
	struct mutex mutex;
	struct regulator *regulator;
};

static ssize_t ir_spi_chardev_write(struct file *file,
					const char __user *buffer,
					size_t length, loff_t *offset)
{
	struct ir_spi_data *idata = file->private_data;
	u8 *tx_buf = NULL;
	bool please_free = false;
	int ret = 0;

	if (!idata || length == 0 || length > IR_SPI_MAX_BUFSIZE)
		return -EINVAL;

	mutex_lock(&idata->mutex);

	if (idata->xfer.len) {
		if (idata->xfer.len != length || !idata->buffer ||
		    length > (size_t)idata->buffer_size) {
			ret = -EINVAL;
			goto out_unlock;
		}
		tx_buf = idata->buffer;
	} else {
		tx_buf = kmalloc(length, GFP_KERNEL | GFP_DMA);
		if (!tx_buf) {
			ret = -ENOMEM;
			goto out_unlock;
		}
		idata->xfer.len = length;
		please_free = true;
	}

	if (copy_from_user(tx_buf, buffer, length)) {
		ret = -EFAULT;
		goto out_free;
	}
	idata->xfer.tx_buf = tx_buf;
	dev_warn(&idata->spi->dev, "xfer.len%d buffer_size %d\n",(int)idata->xfer.len,idata->buffer_size);
	ret = spi_sync_transfer(idata->spi, &idata->xfer, 1);
	if (ret)
		dev_err(&idata->spi->dev, "unable to deliver the signal\n");
out_free:
	if (please_free) {
		kfree(tx_buf);
		idata->xfer.len = 0;
		idata->xfer.tx_buf = NULL;
	}

out_unlock:
	mutex_unlock(&idata->mutex);

	return ret ? ret : (ssize_t)length;
}

static int ir_spi_chardev_open(struct inode *inode, struct file *file)
{
	struct ir_spi_data *idata = READ_ONCE(ir_spi_data_g);

	if (!idata)
		return -ENODEV;

	mutex_lock(&idata->mutex);
	if (unlikely(idata->nusers >= SHRT_MAX)) {
		mutex_unlock(&idata->mutex);
		dev_err(&idata->spi->dev, "device busy\n");
		return -EBUSY;
	}

	file->private_data = idata;
	idata->nusers++;
	mutex_unlock(&idata->mutex);

	return 0;
}

static int ir_spi_chardev_close(struct inode *inode, struct file *file)
{
	struct ir_spi_data *idata = file->private_data;

	if (!idata)
		return 0;

	mutex_lock(&idata->mutex);
	if (idata->nusers > 0)
		idata->nusers--;

	/*
	 * check if someone else is using the driver,
	 * if not, then:
	 *
	 *  - reset length and frequency values to default
	 *  - shut down the LED
	 *  - free the buffer (NULL or ZERO_SIZE_PTR are noop)
	 */
	if (!idata->nusers) {
		idata->xfer.len = 0;
		idata->xfer.speed_hz = IR_SPI_DEFAULT_FREQUENCY;
	}

	mutex_unlock(&idata->mutex);

	return 0;
}

static long ir_spi_chardev_ioctl(struct file *file, unsigned int cmd,
						unsigned long arg)
{
	__u32 p;
	s32 ret;
	struct ir_spi_data *idata = file->private_data;

	switch (cmd) {
		case LIRC_SET_SEND_MODE: {
			void *new;

			ret = get_user(p, (__u32 __user *) arg);
			if (ret)
				return ret;

			if (!idata || p > IR_SPI_MAX_BUFSIZE)
				return -EINVAL;

			mutex_lock(&idata->mutex);

			/*
			 * the user is trying to set the same
			 * length of the current value
			 */
			if (idata->xfer.len == p) {
				mutex_unlock(&idata->mutex);
				return 0;
			}

			/*
			 * multiple users should use the driver with the
			 * length, otherwise return EPERM same data
			 */
			if (idata->nusers > 1) {
				mutex_unlock(&idata->mutex);
				return -EPERM;
			}

			/*
			 * Serialize buffer resize under idata->mutex; handle p == 0
			 * and assign/check krealloc() result to prevent UAF/double-free.
			 */
			if (p == 0) {
				kfree(idata->buffer);
				idata->buffer = NULL;
				idata->buffer_size = 0;
			} else if (idata->xfer.len) {
				new = krealloc(idata->buffer, p, GFP_KERNEL | GFP_DMA);
				if (!new) {
					mutex_unlock(&idata->mutex);
					return -ENOMEM;
				}
				idata->buffer = new;
				idata->buffer_size = (int)p;
			} else if ((p > (u32)idata->buffer_size) || (idata->buffer == NULL)) {
				new = kmalloc(p, GFP_KERNEL | GFP_DMA);
				if (!new) {
					mutex_unlock(&idata->mutex);
					return -ENOMEM;
				}
				kfree(idata->buffer);
				idata->buffer = new;
				idata->buffer_size = (int)p;
			}

			idata->xfer.len = p;
			mutex_unlock(&idata->mutex);

			return 0;
		}
	}

	return -EINVAL;
}

static const struct file_operations ir_spi_fops = {
	.owner   = THIS_MODULE,
	.write   = ir_spi_chardev_write,
	.open    = ir_spi_chardev_open,
	.release = ir_spi_chardev_close,
	.llseek  = noop_llseek,
	.unlocked_ioctl = ir_spi_chardev_ioctl,
	.compat_ioctl   = ir_spi_chardev_ioctl,
};

static struct miscdevice ir_spi_dev_drv = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "ir_spi",
	.fops = &ir_spi_fops,
	.nodename = "ir_spi",
	.mode = 0666,
};

static int ir_spi_probe(struct spi_device *spi)
{
	struct ir_spi_data *idata;
	u8 *buffer = NULL;
	idata = devm_kzalloc(&spi->dev, sizeof(*idata), GFP_KERNEL);
	if (!idata)
		return -ENOMEM;

	mutex_init(&idata->mutex);

	idata->spi = spi;
	spi_set_drvdata(spi, idata);
	ir_spi_data_g = idata;

	idata->xfer.bits_per_word = IR_SPI_BIT_PER_WORD;
	idata->xfer.speed_hz = IR_SPI_DEFAULT_FREQUENCY;
	buffer = kmalloc(IR_SPI_DATA_BUFFER, GFP_KERNEL | GFP_DMA);
	if (!buffer) {
		WRITE_ONCE(ir_spi_data_g, NULL);
		return -ENOMEM;
	}
	idata->buffer = buffer;
	idata->buffer_size = IR_SPI_DATA_BUFFER;
	{
		int rc = misc_register(&ir_spi_dev_drv);

		if (rc) {
			kfree(idata->buffer);
			idata->buffer = NULL;
			idata->buffer_size = 0;
			WRITE_ONCE(ir_spi_data_g, NULL);
			return rc;
		}
	}
	return 0;
}

static void ir_spi_remove(struct spi_device *spi)
{
	struct ir_spi_data *idata = spi_get_drvdata(spi);

	misc_deregister(&ir_spi_dev_drv);
	WRITE_ONCE(ir_spi_data_g, NULL);
	if (idata) {
		mutex_lock(&idata->mutex);
		kfree(idata->buffer);
		idata->buffer = NULL;
		idata->buffer_size = 0;
		idata->xfer.len = 0;
		mutex_unlock(&idata->mutex);
	}
}

static const struct of_device_id ir_spi_of_match[] = {
	{ .compatible = "ir-spi" },
	{},
};
MODULE_DEVICE_TABLE(of, ir_spi_of_match);

static struct spi_driver ir_spi_driver = {
	.probe = ir_spi_probe,
	.remove = ir_spi_remove,
	.driver = {
		.name = IR_SPI_DRIVER_NAME,
		.of_match_table = ir_spi_of_match,
	},
};

module_spi_driver(ir_spi_driver);

MODULE_AUTHOR("Andi Shyti <andi.shyti@samsung.com>");
MODULE_DESCRIPTION("SPI IR LED");
MODULE_LICENSE("GPL v2");

