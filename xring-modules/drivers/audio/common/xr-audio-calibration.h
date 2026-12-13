/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room XRING O1 OS4.0.5.0 audio calibration (/dev/xring_audio_cal),
 * audio-ipc-drv / audio-mbx-drv DT platform shells, and OS4 exported symbol
 * aliases consumed by xring_usb_adsp_v1.ko.
 */
#ifndef _XR_AUDIO_CALIBRATION_H_
#define _XR_AUDIO_CALIBRATION_H_

int xr_audio_calibration_init(void);
void xr_audio_calibration_exit(void);
int xr_audio_dt_shells_init(void);
void xr_audio_dt_shells_exit(void);

#endif /* _XR_AUDIO_CALIBRATION_H_ */
