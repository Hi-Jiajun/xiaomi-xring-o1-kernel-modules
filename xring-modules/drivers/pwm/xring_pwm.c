// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2007 Ben Dooks
 * Copyright (c) 2008 Simtec Electronics
 *     Ben Dooks <ben@simtec.co.uk>, <ben-linux@fluff.org>
 * Copyright (c) 2013 Tomasz Figa <tomasz.figa@gmail.com>
 * Copyright (c) 2017 xring Electronics Co., Ltd.
 *
 * PWM driver for xring SoCs
 */

#include <linux/bitops.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/export.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/overflow.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/pwm.h>
#include <linux/reset.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/time.h>
#include <pwm_reg.h>

#define PWM_CR_POLARITY_HIGH		1U
#define PWM_CR_ENABLE			1U

#define ENLARGEMENT_FACTOR		100ULL
#define CLK_FREQ			278530000UL
#define PWM_FREQ_MIN			100ULL
#define PWM_FREQ_MAX			100000ULL
#define PWM_FREQ_LIMIT			60000ULL
#define PWM_STEP_ACCURACY_MIN		6U
#define PWM_STEP_DEFAULT		8U
#define PWM_STEP_ACCURACY_MAX		12U
#define PWM_STEP_ACCURACY_LIMIT		11U
#define PWM_NUM				1U

#ifdef pr_fmt
#undef pr_fmt
#endif
#define pr_fmt(fmt)  "XR_PWM:%s:%d " fmt, __func__, __LINE__

/**
 * struct xring_pwm_register_data - saved PWM register state across suspend
 * @pwm_period:		saved value of PWM_PWM_PCVR
 * @step_period:	saved value of PWM_PWM_SCVR
 * @pulse_width_value:	saved value of PWM_PWM_PWPCVR
 * @pwm_cr:		saved value of PWM_PWM_CR
 */
struct xring_pwm_register_data {
	u32 pwm_period;
	u32 step_period;
	u32 pulse_width_value;
	u32 pwm_cr;
};

/**
 * struct xring_pwm_chip - private data of PWM chip
 * @dev:		parent platform device
 * @base:		base address of mapped PWM registers
 * @base_clk:		functional clock used to drive the PWM counter
 * @base_pclk:		APB interface clock
 * @rst:		reset control handle
 * @lock:		protects PWM MMIO register sequences
 * @reg_data:		per-instance suspend/resume register snapshot
 * @chip:		generic PWM chip (must remain last due to flexible pwms[])
 */
struct xring_pwm_chip {
	struct device *dev;
	void __iomem *base;
	struct clk *base_clk;
	struct clk *base_pclk;
	struct reset_control *rst;
	spinlock_t lock;
	struct xring_pwm_register_data reg_data;
	struct pwm_chip chip;
};

static inline struct xring_pwm_chip *to_xring_pwm_chip(struct pwm_chip *chip)
{
	return container_of(chip, struct xring_pwm_chip, chip);
}

static int xring_pwm_enable(struct pwm_chip *chip, struct pwm_device *pwm)
{
	struct xring_pwm_chip *xring_chip;
	unsigned long flags;
	u32 tcon;

	if (!chip) {
		pr_err("Structure pointer pwm_chip should not be empty\n");
		return -EINVAL;
	}
	if (!pwm) {
		pr_err("Structure pointer pwm_device should not be empty\n");
		return -EINVAL;
	}

	xring_chip = to_xring_pwm_chip(chip);
	spin_lock_irqsave(&xring_chip->lock, flags);
	tcon = readl(xring_chip->base + PWM_PWM_CR);
	tcon |= BIT(PWM_CR_ENABLE);
	writel(tcon, xring_chip->base + PWM_PWM_CR);
	spin_unlock_irqrestore(&xring_chip->lock, flags);

	return 0;
}

static void xring_pwm_disable(struct pwm_chip *chip, struct pwm_device *pwm)
{
	struct xring_pwm_chip *xring_chip;
	unsigned long flags;
	u32 tcon;

	if (!chip) {
		pr_err("Structure pointer pwm_chip should not be empty\n");
		return;
	}
	if (!pwm) {
		pr_err("Structure pointer pwm_device should not be empty\n");
		return;
	}

	xring_chip = to_xring_pwm_chip(chip);
	spin_lock_irqsave(&xring_chip->lock, flags);
	tcon = readl(xring_chip->base + PWM_PWM_CR);
	tcon &= ~BIT(PWM_CR_ENABLE);
	writel(tcon, xring_chip->base + PWM_PWM_CR);
	spin_unlock_irqrestore(&xring_chip->lock, flags);
}

static int xring_pwm_calc_params(struct device *dev, u64 clk_rate,
				 u64 duty_ns, u64 period_ns, u32 step_accuracy,
				 u32 *pwm_period_out, u32 *step_period_out,
				 u32 *pulse_width_out)
{
	u64 pwm_freq, steps, denom, pwm_period, step_period, ratio;
	u64 ratio_period, pulse_width;

	if (!pwm_period_out || !step_period_out || !pulse_width_out)
		return -EINVAL;

	if (period_ns == 0 || period_ns > NSEC_PER_SEC || duty_ns > period_ns) {
		if (dev)
			dev_err(dev,
				"Invalid period_ns(%llu) or duty_ns(%llu), please check it\n",
				period_ns, duty_ns);
		return -EINVAL;
	}

	if (step_accuracy < PWM_STEP_ACCURACY_MIN ||
	    step_accuracy > PWM_STEP_ACCURACY_MAX) {
		if (dev)
			dev_err(dev,
				"Invalid step_accuracy(%u), please check it\n",
				step_accuracy);
		return -EINVAL;
	}

	if (clk_rate == 0) {
		if (dev)
			dev_err(dev, "Invalid base clock rate 0\n");
		return -EINVAL;
	}

	pwm_freq = div64_u64(NSEC_PER_SEC, period_ns);
	if (pwm_freq < PWM_FREQ_MIN || pwm_freq > PWM_FREQ_MAX) {
		if (dev)
			dev_err(dev, "Invalid pwm_freq(%llx), please check it\n",
				pwm_freq);
		return -EINVAL;
	}

	if (step_accuracy == PWM_STEP_ACCURACY_MAX &&
	    pwm_freq > PWM_FREQ_LIMIT) {
		if (dev)
			dev_err(dev,
				"When the duty cycle accuracy is %ubit, the PWM frequency cannot be greater than %lluHz\n",
				step_accuracy, PWM_FREQ_LIMIT);
		return -EINVAL;
	}

	if (pwm_freq >= PWM_FREQ_LIMIT && pwm_freq <= PWM_FREQ_MAX &&
	    step_accuracy > PWM_STEP_ACCURACY_LIMIT) {
		if (dev)
			dev_err(dev,
				"When the PWM frequency is %lluHz-%lluHz, duty cycle accuracy cannot exceed %ubit\n",
				PWM_FREQ_LIMIT, PWM_FREQ_MAX,
				PWM_STEP_ACCURACY_LIMIT);
		return -EINVAL;
	}

	steps = (1ULL << step_accuracy) - 1ULL;
	if (check_mul_overflow(pwm_freq, steps, &denom) || denom == 0) {
		pr_err("The dividend cannot be 0\n");
		return -EINVAL;
	}

	pwm_period = div64_u64(clk_rate, pwm_freq);
	step_period = div64_u64(clk_rate, denom);
	if (pwm_period == 0 || step_period == 0) {
		pr_err("The dividend cannot be 0\n");
		return -EINVAL;
	}

	if ((pwm_period - 1ULL) > PWM_PWM_PCVR_PWM_PERIOD_MASK ||
	    (step_period - 1ULL) > PWM_PWM_SCVR_STEP_PERIOD_MASK) {
		if (dev)
			dev_err(dev,
				"PWM divider overflow: period=%llu step=%llu\n",
				pwm_period, step_period);
		return -ERANGE;
	}

	/* duty_ns <= NSEC_PER_SEC (1e9), so duty_ns * 100 <= 1e11 fits u64. */
	ratio = div64_u64(duty_ns * ENLARGEMENT_FACTOR, period_ns);
	if (check_mul_overflow(ratio, pwm_period, &ratio_period))
		return -ERANGE;

	pulse_width = div64_u64(div64_u64(ratio_period, step_period),
				ENLARGEMENT_FACTOR);
	if (pulse_width > PWM_PWM_PWPCVR_PULSE_WIDTH_VALUE_MASK)
		pulse_width = PWM_PWM_PWPCVR_PULSE_WIDTH_VALUE_MASK;

	*pwm_period_out = (u32)pwm_period;
	*step_period_out = (u32)step_period;
	*pulse_width_out = (u32)pulse_width;
	return 0;
}

static int xring_pwm_prepare_config(struct xring_pwm_chip *xring_chip,
				    u64 duty_ns, u64 period_ns,
				    u32 *pwm_period_out, u32 *step_period_out,
				    u32 *pulse_width_out)
{
	u32 step_accuracy = PWM_STEP_DEFAULT;
	unsigned long clk_rate;
	int ret;

	if (device_property_read_u32(xring_chip->dev, "accuracy",
				     &step_accuracy))
		step_accuracy = PWM_STEP_DEFAULT;

	clk_rate = clk_get_rate(xring_chip->base_clk);
	ret = xring_pwm_calc_params(xring_chip->dev, clk_rate, duty_ns,
				    period_ns, step_accuracy,
				    pwm_period_out, step_period_out,
				    pulse_width_out);
	if (ret)
		return ret;

	dev_dbg(xring_chip->dev,
		"clk_rate:%lu, step_accuracy:%u, pwm_period=%u, step_period=%u, pulse_width_value=%u\n",
		clk_rate, step_accuracy, *pwm_period_out, *step_period_out,
		*pulse_width_out);
	return 0;
}

static void xring_pwm_write_config(struct xring_pwm_chip *xring_chip,
				   u32 pwm_period, u32 step_period,
				   u32 pulse_width_value)
{
	unsigned long flags;

	spin_lock_irqsave(&xring_chip->lock, flags);
	writel(pwm_period - 1U, xring_chip->base + PWM_PWM_PCVR);
	writel(step_period - 1U, xring_chip->base + PWM_PWM_SCVR);
	writel(pulse_width_value, xring_chip->base + PWM_PWM_PWPCVR);
	spin_unlock_irqrestore(&xring_chip->lock, flags);
}

static int xring_pwm_set_polarity(struct pwm_chip *chip,
				  struct pwm_device *pwm,
				  enum pwm_polarity polarity)
{
	struct xring_pwm_chip *xring_chip;
	unsigned long flags;
	u32 val;

	if (!chip) {
		pr_err("Structure pointer pwm_chip should not be empty\n");
		return -EINVAL;
	}
	if (!pwm) {
		pr_err("Structure pointer pwm_device should not be empty\n");
		return -EINVAL;
	}

	xring_chip = to_xring_pwm_chip(chip);
	spin_lock_irqsave(&xring_chip->lock, flags);
	val = readl(xring_chip->base + PWM_PWM_CR);
	/* Match OS4.0.5.0 xring_pwm.ko: NORMAL drives high during duty cycle. */
	if (polarity != PWM_POLARITY_INVERSED)
		val |= PWM_CR_POLARITY_HIGH;
	else
		val &= ~PWM_CR_POLARITY_HIGH;
	writel(val, xring_chip->base + PWM_PWM_CR);
	spin_unlock_irqrestore(&xring_chip->lock, flags);
	return 0;
}

static int xring_pwm_apply(struct pwm_chip *chip, struct pwm_device *pwm,
			   const struct pwm_state *state)
{
	struct xring_pwm_chip *xring_chip;
	u32 pwm_period = 0U, step_period = 0U, pulse_width_value = 0U;
	bool need_cfg;
	int err;

	if (!chip || !pwm || !state)
		return -EINVAL;

	/* Linux 6.18 PWM contract: disabled states ignore period/duty_cycle. */
	if (!state->enabled) {
		if (pwm->state.enabled) {
			xring_pwm_disable(chip, pwm);
			pwm->state.enabled = false;
		}
		return 0;
	}

	xring_chip = to_xring_pwm_chip(chip);
	need_cfg = !pwm->state.enabled ||
		   state->period != pwm->state.period ||
		   state->duty_cycle != pwm->state.duty_cycle;
	if (need_cfg) {
		err = xring_pwm_prepare_config(xring_chip, state->duty_cycle,
					       state->period, &pwm_period,
					       &step_period,
					       &pulse_width_value);
		if (err)
			return err;
	}

	if (state->polarity != pwm->state.polarity) {
		if (pwm->state.enabled) {
			xring_pwm_disable(chip, pwm);
			pwm->state.enabled = false;
		}

		err = xring_pwm_set_polarity(chip, pwm, state->polarity);
		if (err)
			return err;

		pwm->state.polarity = state->polarity;
	}

	if (need_cfg) {
		xring_pwm_write_config(xring_chip, pwm_period, step_period,
				       pulse_width_value);
		pwm->state.duty_cycle = state->duty_cycle;
		pwm->state.period = state->period;
	}

	if (!pwm->state.enabled) {
		err = xring_pwm_enable(chip, pwm);
		if (err)
			return err;
		pwm->state.enabled = true;
	}

	return 0;
}

static const struct pwm_ops xring_pwm_ops = {
	.apply = xring_pwm_apply,
};

static int xring_pwm_crg_config(struct device *dev)
{
	struct xring_pwm_chip *chip = dev_get_drvdata(dev);
	int ret;

	ret = reset_control_deassert(chip->rst);
	if (ret < 0) {
		dev_err(dev, "%s Couldn't deassert rst control: %d\n",
			__func__, ret);
		return ret;
	}

	ret = clk_prepare_enable(chip->base_pclk);
	if (ret < 0) {
		dev_err(dev, "failed to enable pwm_pclk\n");
		reset_control_assert(chip->rst);
		return ret;
	}

	ret = clk_prepare_enable(chip->base_clk);
	if (ret < 0) {
		dev_err(dev, "failed to enable pwm_clk\n");
		clk_disable_unprepare(chip->base_pclk);
		reset_control_assert(chip->rst);
		return ret;
	}

	ret = clk_set_rate(chip->base_clk, CLK_FREQ);
	if (ret < 0) {
		dev_err(dev, "failed to set pwm_clk rate\n");
		clk_disable_unprepare(chip->base_clk);
		clk_disable_unprepare(chip->base_pclk);
		reset_control_assert(chip->rst);
		return ret;
	}

	return 0;
}

static struct pwm_device *xring_pwm_xlate(struct pwm_chip *chip,
					  const struct of_phandle_args *args)
{
	if (!chip || !args || args->args_count < 1 || args->args[0] >= chip->npwm)
		return ERR_PTR(-EINVAL);

	return of_pwm_xlate_with_flags(chip, args);
}

static int xring_pwm_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct xring_pwm_chip *chip;
	size_t alloc_sz;
	int ret;

	/*
	 * GKI 6.18.32 symbol-list trimming omits devm_pwmchip_alloc() and
	 * pwmchip_alloc() (only __pwmchip_add, pwmchip_remove, and
	 * of_pwm_xlate_with_flags are exported under namespace PWM).
	 * Allocate trailing pwms[PWM_NUM] storage with devm_kzalloc() to match
	 * OS4.0.5.0 xring_pwm.ko and leave chip->chip.uses_pwmchip_alloc false
	 * (never forge it without device_initialize/pwm_class) so pwmchip_add()
	 * fails closed with -EINVAL unless devm_pwmchip_alloc is later exported.
	 * On dijun (o2s), pwm@EC121000 is status = "disabled" in base.dts.
	 */
	alloc_sz = size_add(offsetof(struct xring_pwm_chip, chip),
			    struct_size(&chip->chip, pwms, PWM_NUM));
	chip = devm_kzalloc(dev, alloc_sz, GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	spin_lock_init(&chip->lock);
	chip->dev = dev;
	chip->chip.ops = &xring_pwm_ops;
	chip->chip.npwm = PWM_NUM;
	chip->chip.of_xlate = xring_pwm_xlate;

	chip->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(chip->base))
		return PTR_ERR(chip->base);

	chip->base_pclk = devm_clk_get(dev, "pclk_pwm1_abrg");
	if (IS_ERR(chip->base_pclk)) {
		dev_err(dev, "failed to get pwm pclk\n");
		return PTR_ERR(chip->base_pclk);
	}

	chip->base_clk = devm_clk_get(dev, "clk_pwm1");
	if (IS_ERR(chip->base_clk)) {
		dev_err(dev, "failed to get pwm clk\n");
		return PTR_ERR(chip->base_clk);
	}

	chip->rst = devm_reset_control_get_exclusive(dev, "rst");
	if (IS_ERR(chip->rst)) {
		dev_err(dev, "Couldn't get rst control\n");
		return PTR_ERR(chip->rst);
	}

	platform_set_drvdata(pdev, chip);
	ret = xring_pwm_crg_config(dev);
	if (ret < 0)
		return ret;

	ret = pwmchip_add(&chip->chip);
	if (ret < 0) {
		dev_err(dev, "failed to register PWM chip\n");
		clk_disable_unprepare(chip->base_clk);
		clk_disable_unprepare(chip->base_pclk);
		reset_control_assert(chip->rst);
		return ret;
	}

	dev_dbg(dev, "base_clk at %lu\n", clk_get_rate(chip->base_clk));
	return 0;
}

static void xring_pwm_remove(struct platform_device *pdev)
{
	struct xring_pwm_chip *chip = platform_get_drvdata(pdev);

	if (!chip)
		return;

	pwmchip_remove(&chip->chip);
	if (!IS_ERR_OR_NULL(chip->base_clk))
		clk_disable_unprepare(chip->base_clk);
	if (!IS_ERR_OR_NULL(chip->base_pclk))
		clk_disable_unprepare(chip->base_pclk);
	if (!IS_ERR_OR_NULL(chip->rst))
		reset_control_assert(chip->rst);
}

#ifdef CONFIG_PM_SLEEP
static int xring_pwm_suspend(struct device *dev)
{
	struct xring_pwm_chip *our_chip = dev_get_drvdata(dev);
	unsigned long flags;

	if (!our_chip)
		return -EINVAL;

	dev_info(dev, "%s ++\n", __func__);

	spin_lock_irqsave(&our_chip->lock, flags);
	our_chip->reg_data.pwm_cr = readl(our_chip->base + PWM_PWM_CR);
	our_chip->reg_data.pwm_period = readl(our_chip->base + PWM_PWM_PCVR);
	our_chip->reg_data.step_period = readl(our_chip->base + PWM_PWM_SCVR);
	our_chip->reg_data.pulse_width_value =
		readl(our_chip->base + PWM_PWM_PWPCVR);
	spin_unlock_irqrestore(&our_chip->lock, flags);

	if (!IS_ERR_OR_NULL(our_chip->base_clk))
		clk_disable_unprepare(our_chip->base_clk);
	if (!IS_ERR_OR_NULL(our_chip->base_pclk))
		clk_disable_unprepare(our_chip->base_pclk);

	dev_info(dev, "%s --\n", __func__);
	return 0;
}

static int xring_pwm_resume(struct device *dev)
{
	struct xring_pwm_chip *our_chip = dev_get_drvdata(dev);
	unsigned long flags;
	int ret;

	if (!our_chip)
		return -EINVAL;

	dev_info(dev, "%s ++\n", __func__);

	ret = xring_pwm_crg_config(dev);
	if (ret < 0)
		return ret;

	spin_lock_irqsave(&our_chip->lock, flags);
	writel(our_chip->reg_data.pwm_period, our_chip->base + PWM_PWM_PCVR);
	writel(our_chip->reg_data.step_period, our_chip->base + PWM_PWM_SCVR);
	writel(our_chip->reg_data.pulse_width_value,
	       our_chip->base + PWM_PWM_PWPCVR);
	writel(our_chip->reg_data.pwm_cr, our_chip->base + PWM_PWM_CR);
	spin_unlock_irqrestore(&our_chip->lock, flags);

	dev_info(dev, "%s --\n", __func__);
	return 0;
}
#endif
static DEFINE_SIMPLE_DEV_PM_OPS(xring_pwm_pm_ops, xring_pwm_suspend,
				xring_pwm_resume);

#ifdef CONFIG_OF
static const struct of_device_id xring_pwm_matches[] = {
	{ .compatible = "xring,pwm" },
	{}
};
MODULE_DEVICE_TABLE(of, xring_pwm_matches);
#endif

static struct platform_driver xring_pwm_driver = {
	.driver = {
		.name = "xring-pwm",
		.pm = pm_sleep_ptr(&xring_pwm_pm_ops),
		.of_match_table = of_match_ptr(xring_pwm_matches),
	},
	.probe = xring_pwm_probe,
	.remove = xring_pwm_remove,
};
module_platform_driver(xring_pwm_driver);

/* Namespace "PWM" is already imported by <linux/pwm.h> in Linux 6.18. */
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("PWM driver");
MODULE_ALIAS("platform:xring-pwm");
