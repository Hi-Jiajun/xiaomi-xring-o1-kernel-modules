// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2022-2023, X-Ring technologies Inc., All rights reserved.
 */
#include <linux/module.h>
#include <linux/init.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/devfreq.h>
#include <linux/pm_opp.h>
#include <linux/pm_qos.h>
#include <linux/units.h>
#include <soc/xring/vote_mng.h>
#include <governor.h>
#include <linux/arm-smccc.h>
#include <linux/math64.h>
#include <soc/xring/atf_shmem.h>
#include <dt-bindings/xring/platform-specific/common/smc_id/bl31_smc_id.h>
#include <linux/errno.h>
#include <linux/printk.h>

#define XR_NPU_SMC_PROFILE_INFO_GET	0xc3002501U
#define XR_NPU_SMC_USAGE_GET		0xc3002502U
#define XR_NPU_USAGE_SHM_TYPE		0x5f375a87U
#define XR_NPU_USAGE_SHM_MIN_SIZE	0x80U
#define XR_NPU_USAGE_SHM_MAX_SIZE	(1024U * 1024U)
#define XR_NPU_USAGE_MAX_ENTRIES	8U
#define XR_NPU_USAGE_TICK_HZ_DIV	2730375ULL

struct npu_profile_info {
	u32 val[4];
};
static_assert(sizeof(struct npu_profile_info) == 16);

int xr_npu_profile_info_get(struct npu_profile_info *info);

int xr_npu_profile_info_get(struct npu_profile_info *info)
{
	struct arm_smccc_1_2_regs msg = { 0 };
	struct arm_smccc_1_2_regs res = { 0 };

	if (!info)
		return -EINVAL;

	msg.a0 = XR_NPU_SMC_PROFILE_INFO_GET;
	arm_smccc_1_2_smc(&msg, &res);
	if (res.a0 != 0)
		return -ECOMM;

	info->val[0] = (u32)res.a1;
	info->val[1] = (u32)res.a2;
	info->val[2] = (u32)res.a3;
	info->val[3] = (u32)res.a4;
	return 0;
}
EXPORT_SYMBOL(xr_npu_profile_info_get);

static ssize_t npufreq_usage_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	u64 shm_size = 0;
	u8 *shm_buf;
	u32 count, i;
	ssize_t len = 0;
	int ret;

	ret = get_atf_shm_size(&shm_size);
	if (ret != 0 || shm_size < XR_NPU_USAGE_SHM_MIN_SIZE ||
	    shm_size > XR_NPU_USAGE_SHM_MAX_SIZE)
		return -EIO;

	shm_buf = kzalloc((size_t)shm_size, GFP_KERNEL);
	if (IS_ERR_OR_NULL(shm_buf))
		return -ENOMEM;

	ret = smc_shm_mode(XR_NPU_SMC_USAGE_GET, (char *)shm_buf,
			   (size_t)shm_size,
			   (enum shmem_type)XR_NPU_USAGE_SHM_TYPE, 0);
	if (ret != 0) {
		len = -EIO;
		goto out_free;
	}

	memcpy(&count, shm_buf, sizeof(count));
	if (count > XR_NPU_USAGE_MAX_ENTRIES) {
		len = -EIO;
		goto out_free;
	}

	for (i = 0; i < count; i++) {
		u32 freq = 0;
		u64 ticks = 0;
		u64 ms;

		memcpy(&freq, shm_buf + 0x04 + i * sizeof(u32), sizeof(freq));
		memcpy(&ticks, shm_buf + 0x40 + i * sizeof(u64), sizeof(ticks));
		if (ticks <= U64_MAX / 1000ULL) {
			ms = div64_u64(ticks * 1000ULL, XR_NPU_USAGE_TICK_HZ_DIV);
		} else {
			u64 rem = 0;
			u64 q = div64_u64_rem(ticks, XR_NPU_USAGE_TICK_HZ_DIV, &rem);

			ms = q * 1000ULL + div64_u64(rem * 1000ULL, XR_NPU_USAGE_TICK_HZ_DIV);
		}
		len += scnprintf(buf + len, PAGE_SIZE - (size_t)len,
				 "%u %llu\n", freq, (unsigned long long)ms);
	}

out_free:
	kfree(shm_buf);
	return len;
}
static DEVICE_ATTR_RO(npufreq_usage);

static struct attribute *npufreq_attrs[] = {
	&dev_attr_npufreq_usage.attr,
	NULL,
};

static const struct attribute_group npufreq_attr_group = {
	.attrs = npufreq_attrs,
};

#ifdef NPU_FREQ_DEBUG
#define npu_freq_debug(fmt, ...)         \
	pr_err("[%s][D]: " fmt, __func__, ##__VA_ARGS__)
#else
#define npu_freq_debug(fmt, ...)
#endif

struct npu_device_data {
	struct devfreq *devfreq;
	struct vote_mng *npu_vote;
	const char *governor_name;
};

#define NPU_DEVFREQ_MAX_VOTE_CH	2
#define HZ_TO_MHZ(freq_hz)	((freq_hz) / 1000000)
#define MHZ_TO_HZ(freq_mhz)	((unsigned long)(freq_mhz) * 1000000)

static const struct of_device_id g_npu_freq_of_match[] = {
	{
		.compatible = "xring,npu_freq",
	},
	{},
};
MODULE_DEVICE_TABLE(of, g_npu_freq_of_match);

static void npu_update_max_freq(struct device *dev, struct npu_device_data *npu_data)
{
	int ret;
	unsigned long min_freq = 0;
	unsigned long max_freq = 0;
	struct devfreq *devfreq = npu_data->devfreq;

	if (devfreq == NULL) {
		dev_err(dev, "npu devfreq data null\n");
		return;
	}

	devfreq_get_freq_range(devfreq, &min_freq, &max_freq);

	ret = vote_mng_vote_max(npu_data->npu_vote,
				NPU_DEVFREQ_MAX_VOTE_CH,
				HZ_TO_MHZ(max_freq));
	if (ret != 0)
		dev_err(dev, "vote npu freq max fail: %d\n", ret);
}

static int npu_set_target_freq(struct device *dev, unsigned long *freq, u32 flags)
{
	struct platform_device *pdev = container_of(dev, struct platform_device, dev);
	struct npu_device_data *npu_data = NULL;
	int ret;

	npu_data = platform_get_drvdata(pdev);
	if (npu_data == NULL) {
		dev_err(dev, "invalid pointer %d\n", __LINE__);
		return -EINVAL;
	}

	npu_freq_debug(" to %lu Mhz\n", HZ_TO_MHZ(*freq));

	npu_update_max_freq(dev, npu_data);

	ret = vote_mng_vote_min(npu_data->npu_vote, 0, HZ_TO_MHZ(*freq));
	if (ret != 0)
		dev_err(dev, "vote npu freq fail: %d\n", ret);

	return ret;
}

static int npu_get_cur_freq(struct device *dev, unsigned long *freq)
{
	struct vote_mng_mode2_result res;
	struct platform_device *pdev = container_of(dev, struct platform_device, dev);
	struct npu_device_data *npu_data = NULL;

	npu_data = platform_get_drvdata(pdev);
	if (npu_data == NULL) {
		dev_err(dev, "invalid pointer %d\n", __LINE__);
		return -EINVAL;
	}

	if (vote_mng_mode2_result_dump(npu_data->npu_vote, &res) < 0)
		return -EINVAL;

	npu_freq_debug(": min-%d Mhz max-%d Mhz dmd-%d Mhz\n",
			res.min,
			res.max,
			res.dmd);

	*freq = MHZ_TO_HZ(res.max < res.min ? res.max : res.min);

	return 0;
}

static int npu_get_dev_status(struct device *dev, struct devfreq_dev_status *stat)
{
	pr_debug("%s %d\n", __func__, __LINE__);

	return 0;
}

static struct devfreq_dev_profile g_npu_devfreq_profile = {
	.initial_freq   = 0,
	.polling_ms     = 20,
	.target         = npu_set_target_freq,
	.get_dev_status = npu_get_dev_status,
	.get_cur_freq   = npu_get_cur_freq,
	.freq_table     = NULL,
	.max_state      = 0,
	.is_cooling_device = true,
};

static int npu_freq_probe(struct platform_device *plat_dev)
{
	struct device *dev = &plat_dev->dev;
	struct npu_device_data *npu_data = NULL;
	struct devfreq *devfreq = NULL;
	int ret;

	npu_data = kzalloc(sizeof(struct npu_device_data), GFP_KERNEL);
	if (npu_data == NULL)
		return -ENOMEM;

	ret = of_property_read_string(dev->of_node, "governor_name", &npu_data->governor_name);
	if (ret != 0) {
		dev_err(dev, "Failed get npu freq governor name\n");
		goto err_out;
	}

	ret = dev_pm_opp_of_add_table(dev);
	if (ret != 0) {
		dev_err(dev, "Failed get npu freq table\n");
		goto err_out;
	}

	npu_data->npu_vote = vote_mng_get(dev, "npu_freq_vote");
	if (IS_ERR_OR_NULL(npu_data->npu_vote)) {
		dev_err(dev, "Failed get npu vote mng\n");
		npu_data->npu_vote = NULL;
		goto err_opp;
	}

	devfreq = devm_devfreq_add_device(dev, &g_npu_devfreq_profile,
					  npu_data->governor_name, NULL);
	if (IS_ERR_OR_NULL(devfreq)) {
		dev_err(dev, "Failed to init npu devfreq\n");
		goto err_vote;
	}
	npu_data->devfreq = devfreq;

	platform_set_drvdata(plat_dev, npu_data);

	ret = sysfs_create_group(&dev->kobj, &npufreq_attr_group);
	if (ret) {
		dev_err(dev, "Failed to create npufreq sysfs group: %d\n", ret);
		platform_set_drvdata(plat_dev, NULL);
		devm_devfreq_remove_device(dev, npu_data->devfreq);
		goto err_vote;
	}

	return 0;

err_vote:
	vote_mng_put(dev, npu_data->npu_vote);
err_opp:
	dev_pm_opp_of_remove_table(dev);
err_out:
	kfree(npu_data);
	return -ENODEV;
}

static void npu_freq_remove(struct platform_device *plat_dev)
{
	struct device *dev = &plat_dev->dev;
	struct npu_device_data *npu_data = platform_get_drvdata(plat_dev);

	if (npu_data == NULL)
		return;

	sysfs_remove_group(&dev->kobj, &npufreq_attr_group);
	devm_devfreq_remove_device(dev, npu_data->devfreq);
	platform_set_drvdata(plat_dev, NULL);
	vote_mng_put(dev, npu_data->npu_vote);
	dev_pm_opp_of_remove_table(dev);
	kfree(npu_data);
}

static struct platform_driver g_npu_freq_driver = {
	.probe = npu_freq_probe,
	.remove = npu_freq_remove,
	.driver = {
		.name = "npu_freq",
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(g_npu_freq_of_match),
	},
};
module_platform_driver(g_npu_freq_driver);

MODULE_SOFTDEP("pre: npu_freq_qos");
MODULE_AUTHOR("Hao Wang <wanghao69@xiaomi.com>");
MODULE_DESCRIPTION("XRing NPU Freq Driver");
MODULE_LICENSE("GPL v2");
