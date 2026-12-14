// SPDX-License-Identifier: Dual BSD/GPL
/*
 * Cleanroom module entry/exit for XRING O1 xring_audio_hw_soc.ko.
 *
 * Mirrors OS4.0.5.0 init_module()/cleanup_module(): registers xr-audif and
 * xr-audio-regulator (xr-i2s stays compiled-in and unregistered, matching
 * stock behavior on O1 silicon).
 */

#include "xr_audio_hw_soc.h"

static bool g_audif_registered;
static bool g_reg_registered;

static int __init xr_audio_hw_soc_init(void)
{
	int ret;

	ret = xr_audif_init();
	if (ret)
		pr_err("%s: xr_audif_init failed (%d)\n", __func__, ret);
	else
		g_audif_registered = true;

	ret = xr_aud_regulator_init();
	if (ret)
		pr_err("%s: xr_aud_regulator_init failed (%d)\n", __func__, ret);
	else
		g_reg_registered = true;

	return 0;
}

static void __exit xr_audio_hw_soc_exit(void)
{
	if (g_audif_registered) {
		xr_audif_exit();
		g_audif_registered = false;
	}
	if (g_reg_registered) {
		xr_aud_regulator_exit();
		g_reg_registered = false;
	}
}

module_init(xr_audio_hw_soc_init);
module_exit(xr_audio_hw_soc_exit);

MODULE_SOFTDEP("pre: xr_ipc");
MODULE_DESCRIPTION("XRING O1 Audio SoC hardware cleanroom driver");
MODULE_LICENSE("Dual BSD/GPL");
