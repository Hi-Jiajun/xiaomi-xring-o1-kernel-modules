/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA XRING USB bridge header verified against
 * mca_xring_usb.c and OS4.0.5.0 mca_xring_usb.ko symvers.
 */
#ifndef _MCA_HARDWARE_MCA_XRING_USB_H_
#define _MCA_HARDWARE_MCA_XRING_USB_H_

#include <linux/types.h>
#include <linux/workqueue.h>
#include <soc/xring/xr_usbdp_event.h>

enum dr {
	DR_IDLE,
	DR_DEVICE,
	DR_HOST,
	DR_DEVICE_TO_HOST,
	DR_HOST_TO_DEVICE,
	DR_MAX,
};

struct mca_xring_usb {
	struct device *dev;
	enum dr usb_dr;
	struct xring_usb *xr_usb;
	struct delayed_work xr_usb_dwork;
};

extern struct mca_xring_usb *ppm_global;

int mca_xring_usb_host_on(enum dr dr);
int mca_xring_usb_host_off(enum dr dr);
int mca_xr_usb_queue_host_on(uint8_t polarity, unsigned int dp_mode,
			     enum dp_hpd_event hpd_event);
int mca_xr_usb_queue_dp_hpd(enum dp_hpd_event hpd_event);
int mca_xr_usb_data_role_to_device(void);
int mca_xr_usb_data_role_to_host(void);

#endif /* _MCA_HARDWARE_MCA_XRING_USB_H_ */
