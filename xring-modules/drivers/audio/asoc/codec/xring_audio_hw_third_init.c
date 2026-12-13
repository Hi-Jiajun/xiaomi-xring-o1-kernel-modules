// SPDX-License-Identifier: GPL-2.0-only
/*
 * Unified init/exit entry for xring_audio_hw_third.ko (strict LIFO teardown).
 */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

int __init madera_codec_subinit(void);
void madera_codec_subexit(void);
int __init xring_codec_subinit(void);
void xring_codec_subexit(void);
int __init xring_smartpa_subinit(void);
void xring_smartpa_subexit(void);

static int __init xring_audio_hw_third_init(void)
{
	int ret;

	ret = madera_codec_subinit();
	if (ret)
		return ret;

	ret = xring_codec_subinit();
	if (ret)
		goto err_madera;

	ret = xring_smartpa_subinit();
	if (ret)
		goto err_codec;

	return 0;

err_codec:
	xring_codec_subexit();
err_madera:
	madera_codec_subexit();
	return ret;
}

static void __exit xring_audio_hw_third_exit(void)
{
	/* Strict LIFO teardown matching xring_audio_hw_third_init() */
	xring_smartpa_subexit();
	xring_codec_subexit();
	madera_codec_subexit();
}

module_init(xring_audio_hw_third_init);
module_exit(xring_audio_hw_third_exit);

MODULE_DESCRIPTION("XRING O1 Third-Party Audio Codec & SmartPA Unified Driver");
MODULE_LICENSE("GPL");
MODULE_SOFTDEP("pre: xring_i2c");
