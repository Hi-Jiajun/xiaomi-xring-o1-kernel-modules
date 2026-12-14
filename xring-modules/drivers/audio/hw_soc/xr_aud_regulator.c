// SPDX-License-Identifier: Dual BSD/GPL
/*
 * Cleanroom XRING O1 always-on audio regulator driver for xring_audio_hw_soc.ko.
 *
 * Cleanroom fix over OS4.0.5.0:
 *  - Stock registered the regulator via devm_regulator_register() and also
 *    called regulator_unregister() manually in my_regulator_remove(), causing
 *    a double-unregister bug on unbind/unload. Managed devm teardown handles
 *    unregistration automatically.
 */

#include "xr_audio_hw_soc.h"

#ifdef XR_AUDIO_HW_SOC_HOST_TEST
#define XR_STATIC_TESTABLE
#else
#define XR_STATIC_TESTABLE static
#endif

static int my_regulator_enable(struct regulator_dev *rdev)
{
	(void)rdev;
	return 0;
}

static int my_regulator_disable(struct regulator_dev *rdev)
{
	(void)rdev;
	return 0;
}

static int my_regulator_is_enabled(struct regulator_dev *rdev)
{
	(void)rdev;
	return 1;
}

static const struct regulator_ops my_regulator_ops = {
	.enable = my_regulator_enable,
	.disable = my_regulator_disable,
	.is_enabled = my_regulator_is_enabled,
};

static const struct regulator_desc my_regulator_desc = {
	.name = "vdd_aud_always_on",
	.ops = &my_regulator_ops,
	.type = REGULATOR_VOLTAGE,
};

XR_STATIC_TESTABLE int my_regulator_probe(struct platform_device *pdev)
{
	struct regulator_config cfg = { };
	struct regulator_dev *rdev;

	if (!pdev)
		return -EINVAL;

	dev_info(&pdev->dev, "audio always on regulator probe enter!\n");
	cfg.dev = &pdev->dev;
	cfg.of_node = pdev->dev.of_node;

	rdev = devm_regulator_register(&pdev->dev, &my_regulator_desc, &cfg);
	if (IS_ERR(rdev)) {
		dev_err(&pdev->dev, "Failed to register regulator: %ld\n",
			PTR_ERR(rdev));
		return (int)PTR_ERR(rdev);
	}

	platform_set_drvdata(pdev, rdev);
	dev_info(&pdev->dev, "audio always on regulator probe end!\n");
	return 0;
}

XR_STATIC_TESTABLE void my_regulator_remove(struct platform_device *pdev)
{
	if (!pdev)
		return;
	/* Unregistration is managed by devm_regulator_register(). */
	platform_set_drvdata(pdev, NULL);
}

static const struct of_device_id xr_aud_regulator_of_match[] = {
	{ .compatible = "xring,aud-always-on-regulator" },
	{ }
};

static struct platform_driver xr_aud_regulator_driver = {
	.probe = my_regulator_probe,
	.remove = my_regulator_remove,
	.driver = {
		.name = "xr-audio-regulator",
		.owner = THIS_MODULE,
		.of_match_table = xr_aud_regulator_of_match,
	},
};

int xr_aud_regulator_init(void)
{
	return platform_driver_register(&xr_aud_regulator_driver);
}

void xr_aud_regulator_exit(void)
{
	platform_driver_unregister(&xr_aud_regulator_driver);
}
