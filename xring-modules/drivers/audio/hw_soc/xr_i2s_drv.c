// SPDX-License-Identifier: Dual BSD/GPL
/*
 * Cleanroom XRING O1 audio I2S interface module for xring_audio_hw_soc.ko.
 *
 * Exports the 5 I2S symbols and exposes the 7-callback i2s_drv_ops table with
 * exact KCFI typeids matching OS4.0.5.0. Note: matching stock init_module(),
 * xr_audio_i2s_init() is NOT invoked at module load time, and the 7 low-level
 * i2s_* IP routines are verified 8B/12B no-op stubs in OS4.0.5.0.
 *
 * Cleanroom fixes over stock:
 *  - NULL checks on priv, runtime, and priv->dma_info across all callbacks and
 *    xr_i2s16_use_dma_mode_{get,set}()
 *  - xr_i2s_drv_handler() returns IRQ_NONE instead of -1 when i2s_reg is NULL
 *  - Proper iounmap/dma_release_channel/cancel_work_sync cleanup on error/remove
 */

#include "xr_audio_hw_soc.h"

#ifdef XR_AUDIO_HW_SOC_HOST_TEST
#define XR_STATIC_TESTABLE
#else
#define XR_STATIC_TESTABLE static
#endif

#define XR_I2S_CRG_BASE		0xec001000UL
#define XR_I2S_CRG_SIZE		0x1000UL

static int xr_i2s_drv_startup(xr_i2s_cb cb, void *priv);
static int xr_i2s_drv_shutdown(void *priv);
static int xr_i2s_drv_trigger_start(void *priv);
static int xr_i2s_drv_trigger_stop(void *priv);
static int xr_i2s_drv_write(void *priv, void *buf, phys_addr_t pa, size_t sz);
static int xr_i2s_drv_read(void *priv, void *buf, phys_addr_t pa, size_t sz);
static int xr_i2s_drv_get_fifo_size(void *priv, u32 val);
XR_STATIC_TESTABLE void xr_i2s_fifo_workqueue(struct work_struct *work);

static const struct i2s_drv_ops i2s_drv_ops = {
	.startup = xr_i2s_drv_startup,
	.shutdown = xr_i2s_drv_shutdown,
	.trigger_start = xr_i2s_drv_trigger_start,
	.trigger_stop = xr_i2s_drv_trigger_stop,
	.write = xr_i2s_drv_write,
	.read = xr_i2s_drv_read,
	.get_fifo_size = xr_i2s_drv_get_fifo_size,
};

static struct i2s_drv_priv i2s_drv_priv_table[AP_MI2S_MAX] = {
	[AP_MI2S16] = {
		.lock = __MUTEX_INITIALIZER(i2s_drv_priv_table[AP_MI2S16].lock),
		.mclk = 0x1f4000U,
		.word_len = 0x20U,
		.ch_num = 1U,
		.rx_fifo_wl = 0x140U,
		.tx_fifo_wl = 0x280U,
		.frame_len = 0x140U,
		.mode = 0U,
		.master = 1U,
		.ops = &i2s_drv_ops,
		.work = __WORK_INITIALIZER(i2s_drv_priv_table[AP_MI2S16].work,
					   xr_i2s_fifo_workqueue),
	},
	[AP_MI2S17] = {
		.lock = __MUTEX_INITIALIZER(i2s_drv_priv_table[AP_MI2S17].lock),
		.mclk = 0x1f4000U,
		.word_len = 0x20U,
		.ch_num = 1U,
		.rx_fifo_wl = 0x140U,
		.tx_fifo_wl = 0x140U,
		.frame_len = 0x140U,
		.mode = 0U,
		.master = 1U,
		.ops = &i2s_drv_ops,
		.work = __WORK_INITIALIZER(i2s_drv_priv_table[AP_MI2S17].work,
					   xr_i2s_fifo_workqueue),
	},
};

/* Verified OS4.0.5.0 O1 low-level I2S no-op stubs (8B/12B in stock binary) */
void i2s_ip_init(void)
{
}

int i2s_startup(struct xr_i2s_hw_ctx *ctx)
{
	(void)ctx;
	return 0;
}

int i2s_shutdown(struct xr_i2s_hw_ctx *ctx)
{
	(void)ctx;
	return 0;
}

int i2s_trigger_start(struct xr_i2s_hw_ctx *ctx)
{
	(void)ctx;
	return 0;
}

int i2s_trigger_stop(struct xr_i2s_hw_ctx *ctx)
{
	(void)ctx;
	return 0;
}

int i2s_write(struct xr_i2s_hw_ctx *ctx)
{
	(void)ctx;
	return 0;
}

int i2s_read(struct xr_i2s_hw_ctx *ctx)
{
	(void)ctx;
	return 0;
}

/* ---------------- Exported I2S symbols (5) ---------------- */

void xr_i2s_para_set(struct snd_pcm_runtime *runtime, void *priv)
{
	struct i2s_drv_priv *ip = priv;
	u16 period_size, periods;
	u32 period_bytes, buf_bytes;

	if (!runtime || !ip)
		return;

	if (runtime->period_size > U16_MAX || runtime->periods > U16_MAX) {
		pr_err("%s: period geometry overflow size=%lu periods=%u\n",
		       __func__, runtime->period_size, runtime->periods);
		return;
	}

	period_size = (u16)runtime->period_size;
	periods = (u16)runtime->periods;
	period_bytes = (u32)period_size << 3;
	if (periods > 0 && period_bytes > UINT_MAX / (u32)periods) {
		pr_err("%s: dma_buf_bytes overflow\n", __func__);
		return;
	}
	buf_bytes = period_bytes * (u32)periods;

	ip->period_size = period_size;
	ip->periods = periods;
	ip->dma_buf_bytes = buf_bytes;
	ip->dma_period_bytes = period_bytes;
	ip->dma_area = runtime->dma_area;
	ip->dma_addr = runtime->dma_addr;
}
EXPORT_SYMBOL(xr_i2s_para_set);

int xr_i2s_register(xr_i2s_cb cb, void *priv)
{
	WRITE_ONCE(i2s_drv_priv_table[AP_MI2S16].reg_cb, cb);
	WRITE_ONCE(i2s_drv_priv_table[AP_MI2S16].reg_priv, priv);
	return 0;
}
EXPORT_SYMBOL(xr_i2s_register);

struct i2s_drv_priv *i2s_drv_get(enum i2s_port_type port_id)
{
	if ((unsigned int)port_id >= AP_MI2S_MAX) {
		pr_err("%s: invalid port_id=%d\n", __func__, (int)port_id);
		return NULL;
	}

	return &i2s_drv_priv_table[port_id];
}
EXPORT_SYMBOL(i2s_drv_get);

uint16_t xr_i2s16_use_dma_mode_get(void)
{
	struct xr_i2s_dma_info *dma_info =
		READ_ONCE(i2s_drv_priv_table[AP_MI2S16].dma_info);

	if (!dma_info)
		return 0;
	return (uint16_t)READ_ONCE(dma_info->use_dma_mode);
}
EXPORT_SYMBOL(xr_i2s16_use_dma_mode_get);

void xr_i2s16_use_dma_mode_set(uint16_t val)
{
	struct xr_i2s_dma_info *dma_info =
		READ_ONCE(i2s_drv_priv_table[AP_MI2S16].dma_info);

	if (!dma_info)
		return;
	WRITE_ONCE(dma_info->use_dma_mode, (u32)val);
}
EXPORT_SYMBOL(xr_i2s16_use_dma_mode_set);

/* ---------------- Internal DMA & callback helpers ---------------- */

static void xr_i2s_dma_callback(void *arg)
{
	struct i2s_drv_priv *ip = arg;

	if (!ip)
		return;
	schedule_work(&ip->work);
}

static void xr_i2s_drv_dma_config(struct i2s_drv_priv *ip)
{
	struct xr_i2s_dma_info *dma_info;
	struct dma_async_tx_descriptor *desc;
	dma_cookie_t cookie;

	if (!ip || !ip->dma_info)
		return;

	dma_info = ip->dma_info;
	pr_info("%s: addr=%pad buf=%u period=%u\n", __func__,
		&ip->dma_addr, ip->dma_buf_bytes, ip->dma_period_bytes);

	if (!dma_info->rx_chan) {
		dma_info->rx_desc = NULL;
		pr_err("%s: rx_chan is NULL\n", __func__);
		return;
	}

	if (ip->dma_period_bytes == 0 || ip->dma_buf_bytes == 0) {
		dma_info->rx_desc = NULL;
		pr_err("%s: zero dma buffer geometry\n", __func__);
		return;
	}

	desc = dmaengine_prep_dma_cyclic(dma_info->rx_chan, ip->dma_addr,
					 ip->dma_buf_bytes,
					 ip->dma_period_bytes,
					 DMA_DEV_TO_MEM,
					 DMA_PREP_INTERRUPT | DMA_CTRL_ACK);
	dma_info->rx_desc = desc;
	if (!desc) {
		pr_err("%s: dmaengine_prep_dma_cyclic failed\n", __func__);
		return;
	}

	desc->callback = xr_i2s_dma_callback;
	desc->callback_param = ip;
	cookie = dmaengine_submit(desc);
	if (dma_submit_error(cookie)) {
		dmaengine_terminate_sync(dma_info->rx_chan);
		pr_err("%s: dmaengine_submit failed\n", __func__);
		dma_info->rx_desc = NULL;
		return;
	}

	pr_info("%s: exit\n", __func__);
}

static void xr_i2s_drv_dma_deconfig(struct i2s_drv_priv *ip)
{
	pr_info("%s: enter\n", __func__);
	if (!ip || !ip->dma_info || !ip->dma_info->rx_chan)
		return;

	dmaengine_terminate_sync(ip->dma_info->rx_chan);
	ip->dma_info->rx_desc = NULL;
	pr_info("%s: exit\n", __func__);
}

static int xr_i2s_drv_startup(xr_i2s_cb cb, void *priv)
{
	struct i2s_drv_priv *ip = priv;
	struct xr_i2s_hw_ctx ctx;

	memset(&ctx, 0, sizeof(ctx));
	pr_info("%s: enter\n", __func__);

	if (!ip) {
		pr_err("%s: priv is NULL\n", __func__);
		return -EINVAL;
	}
	if (!cb) {
		pr_err("%s: cb is NULL\n", __func__);
		return -EINVAL;
	}
	if (!ip->i2s_reg || !ip->crg_reg)
		return -EINVAL;

	ctx.crg_reg = ip->crg_reg;
	ctx.i2s_reg = ip->i2s_reg;
	ctx.frame_len = ip->frame_len;
	ctx.mode = ip->mode;
	ctx.master = ip->master;
	ctx.rx_fifo_wl = ip->rx_fifo_wl;
	ctx.tx_fifo_wl = ip->tx_fifo_wl;
	ctx.clk_cfg = &ip->mclk;
	ctx.use_dma_mode = ip->dma_info ? READ_ONCE(ip->dma_info->use_dma_mode) : 0U;

	WRITE_ONCE(ip->startup_cb, cb);
	i2s_startup(&ctx);
	pr_info("%s: exit\n", __func__);
	return 0;
}

static int xr_i2s_drv_shutdown(void *priv)
{
	struct i2s_drv_priv *ip = priv;
	struct xr_i2s_hw_ctx ctx;
	void __iomem *i2s_reg;

	memset(&ctx, 0, sizeof(ctx));
	pr_info("%s: enter\n", __func__);

	if (!ip) {
		pr_err("%s: invalid priv\n", __func__);
		return -EINVAL;
	}
	i2s_reg = READ_ONCE(ip->i2s_reg);
	if (!i2s_reg) {
		pr_err("%s: invalid i2s_reg\n", __func__);
		return -EINVAL;
	}

	ctx.i2s_reg = i2s_reg;
	i2s_shutdown(&ctx);

	/* Disable any armed IRQ even if use_dma_mode toggled 0 -> 1. */
	mutex_lock(&ip->lock);
	if (ip->irq > 0 && ip->irq_enable) {
		disable_irq_nosync(ip->irq);
		ip->irq_enable = 0;
	}
	mutex_unlock(&ip->lock);

	pr_info("%s: exit\n", __func__);
	return 0;
}

static int xr_i2s_drv_trigger_start(void *priv)
{
	struct i2s_drv_priv *ip = priv;
	struct xr_i2s_hw_ctx ctx;
	struct xr_i2s_dma_info *dma_info;
	void __iomem *i2s_reg;
	u32 use_dma;

	memset(&ctx, 0, sizeof(ctx));
	pr_info("%s: enter\n", __func__);

	if (!ip)
		return -EINVAL;
	i2s_reg = READ_ONCE(ip->i2s_reg);
	if (!i2s_reg) {
		pr_err("%s: invalid i2s_reg\n", __func__);
		return -EINVAL;
	}

	dma_info = READ_ONCE(ip->dma_info);
	use_dma = dma_info ? READ_ONCE(dma_info->use_dma_mode) : 0U;
	mutex_lock(&ip->lock);
	if (ip->irq > 0) {
		if (!use_dma) {
			if (!ip->irq_enable) {
				enable_irq(ip->irq);
				ip->irq_enable = 1;
			}
		} else {
			if (ip->irq_enable) {
				disable_irq_nosync(ip->irq);
				ip->irq_enable = 0;
			}
		}
	}
	mutex_unlock(&ip->lock);

	if (use_dma)
		xr_i2s_drv_dma_config(ip);

	ctx.i2s_reg = i2s_reg;
	i2s_trigger_start(&ctx);

	if (use_dma && dma_info && dma_info->rx_chan && dma_info->rx_desc)
		dma_async_issue_pending(dma_info->rx_chan);

	pr_info("%s: exit\n", __func__);
	return 0;
}

static int xr_i2s_drv_trigger_stop(void *priv)
{
	struct i2s_drv_priv *ip = priv;
	struct xr_i2s_hw_ctx ctx;
	struct xr_i2s_dma_info *dma_info;
	void __iomem *i2s_reg;
	u32 use_dma;

	memset(&ctx, 0, sizeof(ctx));
	pr_info("%s: enter\n", __func__);

	if (!ip) {
		pr_err("%s: invalid priv\n", __func__);
		return -EINVAL;
	}
	i2s_reg = READ_ONCE(ip->i2s_reg);
	if (!i2s_reg) {
		pr_err("%s: invalid i2s_reg\n", __func__);
		return -EINVAL;
	}

	ctx.i2s_reg = i2s_reg;
	i2s_trigger_stop(&ctx);

	dma_info = READ_ONCE(ip->dma_info);
	use_dma = dma_info ? READ_ONCE(dma_info->use_dma_mode) : 0U;
	/* Also terminate active cyclic DMA if use_dma_mode toggled 1 -> 0. */
	if (use_dma || (dma_info && READ_ONCE(dma_info->rx_desc)))
		xr_i2s_drv_dma_deconfig(ip);

	pr_info("%s: exit\n", __func__);
	return 0;
}

static int xr_i2s_drv_write(void *priv, void *buf, phys_addr_t pa, size_t sz)
{
	struct i2s_drv_priv *ip = priv;
	struct xr_i2s_hw_ctx ctx;

	(void)buf;
	(void)pa;
	(void)sz;
	if (!ip)
		return -EINVAL;

	memset(&ctx, 0, sizeof(ctx));
	ctx.i2s_reg = ip->i2s_reg;
	i2s_write(&ctx);
	return 0;
}

static int xr_i2s_drv_read(void *priv, void *buf, phys_addr_t pa, size_t sz)
{
	struct i2s_drv_priv *ip = priv;
	struct xr_i2s_hw_ctx ctx;

	(void)pa;
	if (!ip)
		return -EINVAL;

	memset(&ctx, 0, sizeof(ctx));
	ctx.i2s_reg = ip->i2s_reg;
	ctx.period_size = ip->period_size;
	ctx.buf = buf;
	ctx.size = (u16)sz;
	return i2s_read(&ctx);
}

static int xr_i2s_drv_get_fifo_size(void *priv, u32 val)
{
	(void)priv;
	(void)val;
	pr_info("%s: enter\n", __func__);
	return 0;
}

XR_STATIC_TESTABLE irqreturn_t xr_i2s_drv_handler(int irq, void *dev_id)
{
	struct i2s_drv_priv *ip = &i2s_drv_priv_table[AP_MI2S16];
	struct xr_i2s_hw_ctx ctx;

	void __iomem *i2s_reg = READ_ONCE(ip->i2s_reg);

	(void)irq;
	(void)dev_id;
	memset(&ctx, 0, sizeof(ctx));

	if (!i2s_reg) {
		/* Cleanroom fix: stock returned -1 instead of IRQ_NONE */
		pr_err("%s: invalid i2s_reg\n", __func__);
		return IRQ_NONE;
	}

	ctx.i2s_reg = i2s_reg;
	i2s_trigger_stop(&ctx);
	schedule_work(&ip->work);
	return IRQ_HANDLED;
}

XR_STATIC_TESTABLE void xr_i2s_fifo_workqueue(struct work_struct *work)
{
	struct i2s_drv_priv *ip = &i2s_drv_priv_table[AP_MI2S16];
	struct xr_i2s_hw_ctx ctx;
	void __iomem *i2s_reg = READ_ONCE(ip->i2s_reg);
	xr_i2s_cb cb;
	u32 use_dma;

	(void)work;
	memset(&ctx, 0, sizeof(ctx));

	if (!i2s_reg) {
		pr_err("%s: invalid i2s_reg\n", __func__);
		return;
	}

	ctx.i2s_reg = i2s_reg;
	cb = READ_ONCE(ip->startup_cb);
	if (!cb)
		return;

	cb(ip);

	use_dma = ip->dma_info ? READ_ONCE(ip->dma_info->use_dma_mode) : 0U;
	if (!use_dma)
		i2s_trigger_start(&ctx);
}

static void xr_i2s_dma_init(struct xr_i2s_dev_data *pdata)
{
	struct xr_i2s_dma_info *dma_info;
	int ret;

	pr_info("%s: enter\n", __func__);
	if (!pdata || !pdata->dev || !pdata->dev->of_node) {
		pr_err("%s: invalid of_node\n", __func__);
		return;
	}

	dma_info = devm_kzalloc(pdata->dev, sizeof(*dma_info), GFP_KERNEL);
	if (!dma_info)
		return;
	pdata->dma_info = dma_info;

	if (of_property_count_strings(pdata->dev->of_node, "dma-names") < 0)
		return;

	dma_info->rx_chan = dma_request_chan(pdata->dev, "rx");
	if (IS_ERR(dma_info->rx_chan)) {
		pr_err("%s: request rx chan failed (%ld)\n", __func__,
		       PTR_ERR(dma_info->rx_chan));
		dma_info->rx_chan = NULL;
		return;
	}

	dma_info->rx_cfg.direction = DMA_DEV_TO_MEM;
	dma_info->rx_cfg.src_addr = 0;
	dma_info->rx_cfg.src_addr_width = DMA_SLAVE_BUSWIDTH_4_BYTES;

	ret = dmaengine_slave_config(dma_info->rx_chan, &dma_info->rx_cfg);
	if (ret < 0) {
		pr_err("%s: dmaengine_slave_config failed (%d)\n", __func__,
		       ret);
		dma_release_channel(dma_info->rx_chan);
		dma_info->rx_chan = NULL;
		return;
	}

	WRITE_ONCE(dma_info->use_dma_mode, 1U);
}

static void xr_i2s_pdata_init(struct xr_i2s_dev_data *pdata)
{
	struct i2s_drv_priv *ip = &i2s_drv_priv_table[AP_MI2S16];

	pr_info("%s: enter\n", __func__);
	/* lock and work are statically initialized at module load. */
	mutex_lock(&ip->lock);
	ip->crg_reg = pdata->crg_reg;
	ip->irq = pdata->irq;
	WRITE_ONCE(ip->dma_info, pdata->dma_info);
	ip->dev = pdata->dev;
	ip->irq_enable = 1;
	WRITE_ONCE(ip->i2s_reg, pdata->i2s_reg);
	mutex_unlock(&ip->lock);
}

XR_STATIC_TESTABLE int xr_i2s_dev_probe(struct platform_device *pdev)
{
	struct xr_i2s_dev_data *pdata;
	int ret;

	if (!pdev)
		return -EINVAL;

	pr_info("%s: dev=%s\n", __func__, dev_name(&pdev->dev));
	pdata = devm_kzalloc(&pdev->dev, sizeof(*pdata), GFP_KERNEL);
	if (!pdata)
		return -ENOMEM;

	platform_set_drvdata(pdev, pdata);
	pdata->dev = &pdev->dev;

	pdata->crg_reg = ioremap(XR_I2S_CRG_BASE, XR_I2S_CRG_SIZE);
	pr_info("%s: crg_reg=%p\n", __func__, pdata->crg_reg);
	if (IS_ERR_OR_NULL(pdata->crg_reg)) {
		pr_err("%s: crg ioremap failed\n", __func__);
		ret = IS_ERR(pdata->crg_reg) ? (int)PTR_ERR(pdata->crg_reg) : -ENOMEM;
		pdata->crg_reg = NULL;
		return ret;
	}

	pdata->i2s_reg = ioremap(0, 0);
	pr_info("%s: i2s_reg=%p\n", __func__, pdata->i2s_reg);
	if (IS_ERR_OR_NULL(pdata->i2s_reg)) {
		pr_err("%s: i2s ioremap failed\n", __func__);
		ret = IS_ERR(pdata->i2s_reg) ? (int)PTR_ERR(pdata->i2s_reg) : -ENOMEM;
		pdata->i2s_reg = NULL;
		goto err_unmap_crg;
	}

	pdata->irq = irq_of_parse_and_map(pdev->dev.of_node, 0);
	pr_info("%s: irq=%d\n", __func__, pdata->irq);
	if (pdata->irq <= 0 ||
	    request_irq(pdata->irq, xr_i2s_drv_handler, IRQF_TRIGGER_HIGH,
			"xring-audio-i2s-drv", &pdev->dev)) {
		pr_err("%s: request_irq failed\n", __func__);
		ret = -EINVAL;
		goto err_unmap_i2s;
	}

	xr_i2s_dma_init(pdata);
	xr_i2s_pdata_init(pdata);
	pr_info("%s: probe done\n", __func__);
	return 0;

err_unmap_i2s:
	if (pdata->i2s_reg) {
		iounmap(pdata->i2s_reg);
		pdata->i2s_reg = NULL;
	}
err_unmap_crg:
	if (pdata->crg_reg) {
		iounmap(pdata->crg_reg);
		pdata->crg_reg = NULL;
	}
	return ret;
}

XR_STATIC_TESTABLE void xr_i2s_dev_remove(struct platform_device *pdev)
{
	struct i2s_drv_priv *ip = &i2s_drv_priv_table[AP_MI2S16];
	struct xr_i2s_dev_data *pdata;

	if (!pdev)
		return;

	pdata = platform_get_drvdata(pdev);
	if (!pdata)
		return;

	if (pdata->irq > 0) {
		free_irq(pdata->irq, &pdev->dev);
		pdata->irq = 0;
		ip->irq = 0;
		ip->irq_enable = 0;
	}

	if (pdata->dma_info && pdata->dma_info->rx_chan) {
		if (pdata->dma_info->rx_desc)
			xr_i2s_drv_dma_deconfig(ip);
		dma_release_channel(pdata->dma_info->rx_chan);
		pdata->dma_info->rx_chan = NULL;
	}
	cancel_work_sync(&ip->work);
	WRITE_ONCE(ip->dma_info, NULL);

	if (pdata->i2s_reg) {
		iounmap(pdata->i2s_reg);
		pdata->i2s_reg = NULL;
		WRITE_ONCE(ip->i2s_reg, NULL);
	}
	if (pdata->crg_reg) {
		iounmap(pdata->crg_reg);
		pdata->crg_reg = NULL;
		ip->crg_reg = NULL;
	}
	ip->dev = NULL;
}

static const struct of_device_id xr_i2s_of_match[] = {
	{ .compatible = "xring,audio-i2s-drv" },
	{ }
};

static struct platform_driver xr_audio_i2s_driver = {
	.probe = xr_i2s_dev_probe,
	.remove = xr_i2s_dev_remove,
	.driver = {
		.name = "xr-i2s",
		.owner = THIS_MODULE,
		.of_match_table = xr_i2s_of_match,
	},
};

int xr_audio_i2s_init(void)
{
	return platform_driver_register(&xr_audio_i2s_driver);
}

void xr_audio_i2s_exit(void)
{
	platform_driver_unregister(&xr_audio_i2s_driver);
}


#ifdef XR_AUDIO_HW_SOC_HOST_TEST
void xr_audio_hw_soc_host_reset_i2s(void)
{
	memset(i2s_drv_priv_table, 0, sizeof(i2s_drv_priv_table));
	i2s_drv_priv_table[AP_MI2S16].mclk = 0x1f4000U;
	i2s_drv_priv_table[AP_MI2S16].word_len = 0x20U;
	i2s_drv_priv_table[AP_MI2S16].ch_num = 1U;
	i2s_drv_priv_table[AP_MI2S16].rx_fifo_wl = 0x140U;
	i2s_drv_priv_table[AP_MI2S16].tx_fifo_wl = 0x280U;
	i2s_drv_priv_table[AP_MI2S16].frame_len = 0x140U;
	i2s_drv_priv_table[AP_MI2S16].master = 1U;
	i2s_drv_priv_table[AP_MI2S16].ops = &i2s_drv_ops;
	mutex_init(&i2s_drv_priv_table[AP_MI2S16].lock);
	INIT_WORK(&i2s_drv_priv_table[AP_MI2S16].work, xr_i2s_fifo_workqueue);

	i2s_drv_priv_table[AP_MI2S17].mclk = 0x1f4000U;
	i2s_drv_priv_table[AP_MI2S17].word_len = 0x20U;
	i2s_drv_priv_table[AP_MI2S17].ch_num = 1U;
	i2s_drv_priv_table[AP_MI2S17].rx_fifo_wl = 0x140U;
	i2s_drv_priv_table[AP_MI2S17].tx_fifo_wl = 0x140U;
	i2s_drv_priv_table[AP_MI2S17].frame_len = 0x140U;
	i2s_drv_priv_table[AP_MI2S17].master = 1U;
	i2s_drv_priv_table[AP_MI2S17].ops = &i2s_drv_ops;
	mutex_init(&i2s_drv_priv_table[AP_MI2S17].lock);
	INIT_WORK(&i2s_drv_priv_table[AP_MI2S17].work, xr_i2s_fifo_workqueue);
}
#endif
