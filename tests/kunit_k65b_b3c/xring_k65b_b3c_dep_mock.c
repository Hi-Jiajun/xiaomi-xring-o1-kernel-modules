// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal 11-symbol isolated dependency mock for K-6.5b-Batch3C QEMU L3 gate.
 * Covers ONLY cross-track K-6/B2/B3A exports whose provider hardware modules
 * are not loaded in the MCA/DFX QEMU harness:
 *   - securelib (4): memcpy_s, memmove_s, memset_s, strcpy_s
 *   - xring_usb (3): xr_usb_port_of_get, xr_usb_port_of_put, xr_usb_queue_event
 *   - xr_timestamp (1): xr_timestamp_gettime
 *   - fsa4480-i2c (1): mca_lpd_get_reg
 *   - xr_pmic (1): xr_pmic_gpio_set_value
 *   - xr_dfx (1): is_switch_on
 * NEVER shipped in production k65b_b3c_kos/.
 */
#include <linux/errno.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/string.h>
#include <soc/xring/dfx_switch.h>
#include <soc/xring/securelib/securec.h>
#include <soc/xring/xr_pmic.h>
#include <soc/xring/xr_timestamp.h>
#include <soc/xring/xr_usbdp_event.h>
#include "mca_lpd_detect.h"

errno_t memset_s(void *dest, size_t destMax, int c, size_t count)
{
	if (!dest || destMax == 0 || count > destMax)
		return EINVAL;
	memset(dest, c, count);
	return EOK;
}
EXPORT_SYMBOL(memset_s);

errno_t memcpy_s(void *dest, size_t destMax, const void *src, size_t count)
{
	if (!dest || !src || destMax == 0 || count > destMax)
		return EINVAL;
	memcpy(dest, src, count);
	return EOK;
}
EXPORT_SYMBOL(memcpy_s);

errno_t memmove_s(void *dest, size_t destMax, const void *src, size_t count)
{
	if (!dest || !src || destMax == 0 || count > destMax)
		return EINVAL;
	memmove(dest, src, count);
	return EOK;
}
EXPORT_SYMBOL(memmove_s);

errno_t strcpy_s(char *strDest, size_t destMax, const char *strSrc)
{
	size_t len;

	if (!strDest || !strSrc || destMax == 0)
		return EINVAL;
	len = strnlen(strSrc, destMax);
	if (len >= destMax) {
		strDest[0] = '\0';
		return ERANGE;
	}
	memcpy(strDest, strSrc, len + 1);
	return EOK;
}
EXPORT_SYMBOL(strcpy_s);

struct xring_usb *xr_usb_port_of_get(const struct device_node *node)
{
	return NULL;
}
EXPORT_SYMBOL_GPL(xr_usb_port_of_get);

void xr_usb_port_of_put(struct xring_usb *xr_usb)
{
}
EXPORT_SYMBOL_GPL(xr_usb_port_of_put);

int xr_usb_queue_event(struct xring_usb *xr_usb, union xr_usbdp_event event)
{
	return xr_usb ? 0 : -ENODEV;
}
EXPORT_SYMBOL_GPL(xr_usb_queue_event);

ktime_t xr_timestamp_gettime(void)
{
	return ktime_get_boottime();
}
EXPORT_SYMBOL_GPL(xr_timestamp_gettime);

int mca_lpd_get_reg(enum lpd_attr_list lpd, int *reg)
{
	if (!reg)
		return -EINVAL;
	*reg = 0;
	return 0;
}
EXPORT_SYMBOL(mca_lpd_get_reg);

int xr_pmic_gpio_set_value(int gpio, int value)
{
	return 0;
}
EXPORT_SYMBOL(xr_pmic_gpio_set_value);

bool is_switch_on(u32 switch_name)
{
	return false;
}
EXPORT_SYMBOL(is_switch_on);

MODULE_DESCRIPTION("Isolated QEMU-only 11-symbol dep mock for K-6.5b-Batch3C");
MODULE_LICENSE("GPL");
