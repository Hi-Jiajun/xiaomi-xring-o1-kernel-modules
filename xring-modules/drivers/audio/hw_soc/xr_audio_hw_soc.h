/* SPDX-License-Identifier: Dual BSD/GPL */
/*
 * Cleanroom header for XRING O1 xring_audio_hw_soc.ko.
 *
 * Self-contained ABI definitions verified against OS4.0.5.0 xring_audio_hw_soc.ko
 * and Linux 6.18.32-4k (boot_b v337) KCFI / gendwarfksyms contracts.
 */

#ifndef _XR_AUDIO_HW_SOC_H_
#define _XR_AUDIO_HW_SOC_H_

#ifdef XR_AUDIO_HW_SOC_HOST_TEST
#include "xr_audio_hw_soc_host_shims.h"
#else
#include <linux/atomic.h>
#include <linux/build_bug.h>
#include <linux/compiler.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/dmaengine.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/list.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/printk.h>
#include <linux/ratelimit.h>
#include <linux/regulator/driver.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/stdarg.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/workqueue.h>
#include <sound/pcm.h>
#endif

/* Audio log module identifiers */
enum aud_log_module {
	AUD_SOC = 0,
	AUD_CORE = 1,
	AUD_COMM = 2,
	AUD_DSP = 3,
	AUD_MAX = 4,
};

struct aud_log_info {
	int id;
	char name[6];
	int en;
	int lev_up;
};

#ifndef XR_AUDIO_HW_SOC_HOST_TEST
static_assert(sizeof(struct aud_log_info) == 20);
#endif

/* AUDIF channel indices */
enum xr_audif_chan {
	AUDIF_AP = 0,
	AUDIF_AR = 1,
	AUDIF_DA3 = 2,
	AUDIF_CHAN_MAX = 3,
};

/* ADSP scene IDs routed to AUDIF */
#define XR_AUDIF_SCENE_AR		0x04
#define XR_AUDIF_SCENE_AP		0x07
#define XR_AUDIF_SCENE_DA3		0x1c

/* Stream directions and run state */
#define XR_AUDIF_DIR_PLAYBACK		0
#define XR_AUDIF_DIR_CAPTURE		1
#define XR_AUDIF_STATE_RUN		3

/* Encoded sample rate / format values */
enum xr_audif_rate_code {
	AUDIF_RATE_8K = 0,
	AUDIF_RATE_12K = 1,
	AUDIF_RATE_16K = 2,
	AUDIF_RATE_24K = 3,
	AUDIF_RATE_32K = 4,
	AUDIF_RATE_44K1 = 5,
	AUDIF_RATE_48K = 6,
};

enum xr_audif_fmt_code {
	AUDIF_FMT_8BIT = 0,
	AUDIF_FMT_16BIT = 1,
	AUDIF_FMT_24BIT = 2,
	AUDIF_FMT_32BIT = 3,
};

/* AUDIF MMIO register offsets (base 0xe1310000 on XRING O1) */
#define AUDIF_REG_AP_FIFO_L		0x000
#define AUDIF_REG_AP_FIFO_R		0x004
#define AUDIF_REG_AR_FIFO_L		0x008
#define AUDIF_REG_AR_FIFO_R		0x00c
#define AUDIF_REG_DAC_FORMAT_CFG	0x050
#define AUDIF_REG_FS_MODE_CFG		0x054
#define AUDIF_REG_DAC_SRC_CFG		0x058
#define AUDIF_REG_AP_DG_CFG		0x068
#define AUDIF_REG_AR_MUX_SRC_CFG	0x540
#define AUDIF_REG_SRC_M2_COEF		0x548
#define AUDIF_REG_SRC_M0_COEF		0x54c
#define AUDIF_REG_SRC_M1_COEF		0x550
#define AUDIF_REG_SRC_M3_COEF		0x554
#define AUDIF_REG_SRC_M2_FRAC0		0x558
#define AUDIF_REG_SRC_M2_FRAC1		0x55c
#define AUDIF_REG_SRC_M2_FRAC2		0x560
#define AUDIF_REG_SRC_M0_FRAC0		0x564
#define AUDIF_REG_SRC_M0_FRAC1		0x568
#define AUDIF_REG_SRC_M0_FRAC2		0x56c
#define AUDIF_REG_SRC_M1_FRAC0		0x570
#define AUDIF_REG_SRC_M1_FRAC1		0x574
#define AUDIF_REG_SRC_M1_FRAC2		0x578
#define AUDIF_REG_IRQ_MASK		0x584
#define AUDIF_REG_AR_FIFO_EN		0x58c
#define AUDIF_REG_AP_EMPTY_WM		0x590
#define AUDIF_REG_AR_FULL_WM		0x594
#define AUDIF_REG_AP_FIFO_CLR		0x5b8
#define AUDIF_REG_AP_FIFO_L_STAT	0x5d4
#define AUDIF_REG_AP_FIFO_R_STAT	0x5d8
#define AUDIF_REG_AR_FIFO_L_STAT	0x5dc
#define AUDIF_REG_ALL_SLOT_UPDATE	0x624

#define AUDIF_DEFAULT_EMPTY_MS		5
#define AUDIF_DEFAULT_AR_WM		384
#define AUDIF_MAX_AR_WM_EXACT		511

/* Shared ABI types (KCFI type names and byte offsets match OS4.0.5.0) */
enum op_code {
	OP_PLAYBACK_COPY = 0x25,
	OP_CAPTURE_COPY = 0x26,
};

struct buf_blk {
	void *vir_addr;
	phys_addr_t phy_addr;
	uint32_t size;
	uint32_t result;
};

union u_rsp_info {
	struct buf_blk buf_info;
};

struct rsp_payload {
	enum op_code opCode;
	union u_rsp_info payload;
};

struct stream_format {
	uint32_t samples;
	uint32_t channels;
	uint32_t bit_width;
	uint32_t codec_type;
};

typedef void (*audif_data_cb)(void *priv);
typedef void (*fk_acore_cb)(uint16_t session_id, void *priv,
			    struct rsp_payload payload);

struct audif_buf_node {
	struct list_head list;
	struct buf_blk buf;
};

struct acore_stream {
	u8 _pad0[0x10];
	uint16_t sess_id;
	u8 _pad1[0x0a];
	int adsp_sc_t;
	u8 _pad2[0x08];
	struct mutex cap_lock;
	struct mutex play_lock;
	fk_acore_cb cb;
	void *priv;
	u8 _pad3[0x04];
	struct stream_format fmt;
	u8 _pad4[0x68];
	int state;
	int strm_dir;
	atomic_t put_block_no;
	atomic_t rel_block_no;
	u8 _pad5[0x04];
	int total_len;
	u8 _pad6[0x1c];
	uint32_t periods_size;
	uint32_t periods_num;
	u8 _pad7[0x58];
	struct list_head strm_data_list;
	struct buf_blk cur_buf;
};

struct audif_data_type {
	int sample_rate;
	int format;
	int channels;
};

struct xr_audif_dev_info {
	int irqno;
	int irq_enable;
	struct mutex lock;
	audif_data_cb cb;
	struct work_struct work;
	struct audif_data_type dt;
	u32 _pad0;
	void *strm;
	struct dma_chan *chan;
	u8 _dma_reserved[0x68];
	dma_addr_t dma_phy;
	void *dma_vir;
	atomic_t wr_cnt;
	atomic_t rd_cnt;
	uint32_t xfer_cnt;
	u32 _pad1;
	uint64_t period_bytes;
	uint16_t period_num;
	u8 _pad2[0x06];
	struct mutex dma_lock;
	bool dma_active;
	u8 _pad3[0x03];
	uint32_t dma_state;
};

struct xr_audif_dev {
	struct device *dev;
	void __iomem *reg;
	void __iomem *audsys_poweroff_state;
	void __iomem *audif_clk_state;
	uint16_t use_dma_mode;
	u8 _pad0[0x06];
	struct xr_audif_dev_info dev_info[AUDIF_CHAN_MAX];
};

/* I2S interface ABI types */
enum i2s_port_type {
	AP_MI2S16 = 0,
	AP_MI2S17 = 1,
	AP_MI2S_MAX = 2,
};

typedef void (*xr_i2s_cb)(void *);

struct i2s_drv_ops {
	int (*startup)(xr_i2s_cb cb, void *priv);
	int (*shutdown)(void *priv);
	int (*trigger_start)(void *priv);
	int (*trigger_stop)(void *priv);
	int (*write)(void *priv, void *buf, phys_addr_t pa, size_t sz);
	int (*read)(void *priv, void *buf, phys_addr_t pa, size_t sz);
	int (*get_fifo_size)(void *priv, u32 val);
};

struct xr_i2s_dma_info {
	u32 use_dma_mode;
	u8 _pad0[0x0c];
	struct dma_chan *rx_chan;
	u8 _pad1[0x1c8];
	struct dma_slave_config rx_cfg;
	struct dma_async_tx_descriptor *rx_desc;
	u64 _pad2;
};

struct i2s_drv_priv {
	struct device *dev;
	void __iomem *crg_reg;
	void __iomem *i2s_reg;
	int irq;
	int irq_enable;
	struct mutex lock;
	u32 _pad0;
	u32 mclk;
	u16 word_len;
	u16 ch_num;
	u16 rx_fifo_wl;
	u16 tx_fifo_wl;
	u16 frame_len;
	u16 period_size;
	u16 periods;
	u16 _pad1;
	u32 mode;
	u32 master;
	struct xr_i2s_dma_info *dma_info;
	u32 dma_buf_bytes;
	u32 dma_period_bytes;
	dma_addr_t dma_addr;
	void *dma_area;
	u64 _pad2;
	const struct i2s_drv_ops *ops;
	xr_i2s_cb startup_cb;
	xr_i2s_cb reg_cb;
	void *reg_priv;
	u64 _pad3;
	struct work_struct work;
};

struct xr_i2s_dev_data {
	struct device *dev;
	void __iomem *crg_reg;
	void __iomem *i2s_reg;
	u64 _pad0;
	int irq;
	u32 _pad1;
	struct xr_i2s_dma_info *dma_info;
	u64 _pad2;
};

struct xr_i2s_hw_ctx {
	void __iomem *crg_reg;
	void __iomem *i2s_reg;
	u16 frame_len;
	u16 period_size;
	u32 mode;
	u32 master;
	u8 _pad0[0x0e];
	u16 rx_fifo_wl;
	u16 tx_fifo_wl;
	u8 _pad1[0x0a];
	void *clk_cfg;
	u32 use_dma_mode;
	u32 _pad2;
	void *buf;
	u16 size;
	u8 _pad3[0x06];
};

#ifndef XR_AUDIO_HW_SOC_HOST_TEST
static_assert(sizeof(struct buf_blk) == 0x18);
static_assert(sizeof(struct audif_buf_node) == 0x28);
static_assert(sizeof(struct rsp_payload) == 0x20);
static_assert(offsetof(struct rsp_payload, opCode) == 0x00);
static_assert(offsetof(struct rsp_payload, payload.buf_info.vir_addr) == 0x08);
static_assert(offsetof(struct rsp_payload, payload.buf_info.phy_addr) == 0x10);
static_assert(offsetof(struct rsp_payload, payload.buf_info.size) == 0x18);
static_assert(offsetof(struct rsp_payload, payload.buf_info.result) == 0x1c);

static_assert(offsetof(struct acore_stream, sess_id) == 0x10);
static_assert(offsetof(struct acore_stream, adsp_sc_t) == 0x1c);
static_assert(offsetof(struct acore_stream, cap_lock) == 0x28);
static_assert(offsetof(struct acore_stream, play_lock) == 0x50);
static_assert(offsetof(struct acore_stream, cb) == 0x78);
static_assert(offsetof(struct acore_stream, priv) == 0x80);
static_assert(offsetof(struct acore_stream, fmt) == 0x8c);
static_assert(offsetof(struct acore_stream, state) == 0x104);
static_assert(offsetof(struct acore_stream, strm_dir) == 0x108);
static_assert(offsetof(struct acore_stream, put_block_no) == 0x10c);
static_assert(offsetof(struct acore_stream, rel_block_no) == 0x110);
static_assert(offsetof(struct acore_stream, total_len) == 0x118);
static_assert(offsetof(struct acore_stream, periods_size) == 0x138);
static_assert(offsetof(struct acore_stream, periods_num) == 0x13c);
static_assert(offsetof(struct acore_stream, strm_data_list) == 0x198);
static_assert(offsetof(struct acore_stream, cur_buf) == 0x1a8);

static_assert(sizeof(struct audif_data_type) == 0x0c);
static_assert(sizeof(struct xr_audif_dev_info) == 0x140);
static_assert(sizeof(struct xr_audif_dev) == 0x3e8);
static_assert(offsetof(struct xr_audif_dev, use_dma_mode) == 0x20);
static_assert(offsetof(struct xr_audif_dev, dev_info[AUDIF_AP]) == 0x28);
static_assert(offsetof(struct xr_audif_dev, dev_info[AUDIF_AR]) == 0x168);
static_assert(offsetof(struct xr_audif_dev, dev_info[AUDIF_DA3]) == 0x2a8);
static_assert(offsetof(struct xr_audif_dev_info, lock) == 0x08);
static_assert(offsetof(struct xr_audif_dev_info, cb) == 0x30);
static_assert(offsetof(struct xr_audif_dev_info, work) == 0x38);
static_assert(offsetof(struct xr_audif_dev_info, dt) == 0x58);
static_assert(offsetof(struct xr_audif_dev_info, strm) == 0x68);
static_assert(offsetof(struct xr_audif_dev_info, chan) == 0x70);
static_assert(offsetof(struct xr_audif_dev_info, dma_phy) == 0xe0);
static_assert(offsetof(struct xr_audif_dev_info, dma_vir) == 0xe8);
static_assert(offsetof(struct xr_audif_dev_info, wr_cnt) == 0xf0);
static_assert(offsetof(struct xr_audif_dev_info, rd_cnt) == 0xf4);
static_assert(offsetof(struct xr_audif_dev_info, period_bytes) == 0x100);
static_assert(offsetof(struct xr_audif_dev_info, period_num) == 0x108);
static_assert(offsetof(struct xr_audif_dev_info, dma_lock) == 0x110);
static_assert(offsetof(struct xr_audif_dev_info, dma_active) == 0x138);
static_assert(offsetof(struct xr_audif_dev_info, dma_state) == 0x13c);

static_assert(sizeof(struct i2s_drv_ops) == 0x38);
static_assert(sizeof(struct i2s_drv_priv) == 0xd8);
static_assert(offsetof(struct i2s_drv_priv, lock) == 0x20);
static_assert(offsetof(struct i2s_drv_priv, mclk) == 0x4c);
static_assert(offsetof(struct i2s_drv_priv, period_size) == 0x5a);
static_assert(offsetof(struct i2s_drv_priv, periods) == 0x5c);
static_assert(offsetof(struct i2s_drv_priv, dma_info) == 0x68);
static_assert(offsetof(struct i2s_drv_priv, dma_buf_bytes) == 0x70);
static_assert(offsetof(struct i2s_drv_priv, dma_period_bytes) == 0x74);
static_assert(offsetof(struct i2s_drv_priv, dma_addr) == 0x78);
static_assert(offsetof(struct i2s_drv_priv, dma_area) == 0x80);
static_assert(offsetof(struct i2s_drv_priv, ops) == 0x90);
static_assert(offsetof(struct i2s_drv_priv, startup_cb) == 0x98);
static_assert(offsetof(struct i2s_drv_priv, reg_cb) == 0xa0);
static_assert(offsetof(struct i2s_drv_priv, reg_priv) == 0xa8);
static_assert(offsetof(struct i2s_drv_priv, work) == 0xb8);
static_assert(sizeof(struct xr_i2s_dma_info) == 0x238);
static_assert(offsetof(struct xr_i2s_dma_info, rx_chan) == 0x10);
static_assert(offsetof(struct xr_i2s_dma_info, rx_cfg) == 0x1e0);
static_assert(offsetof(struct xr_i2s_dma_info, rx_desc) == 0x228);
static_assert(sizeof(struct xr_i2s_dev_data) == 0x38);
static_assert(offsetof(struct xr_i2s_hw_ctx, frame_len) == 0x10);
static_assert(offsetof(struct xr_i2s_hw_ctx, period_size) == 0x12);
static_assert(offsetof(struct xr_i2s_hw_ctx, rx_fifo_wl) == 0x2a);
static_assert(offsetof(struct xr_i2s_hw_ctx, clk_cfg) == 0x38);
static_assert(offsetof(struct xr_i2s_hw_ctx, use_dma_mode) == 0x40);
static_assert(offsetof(struct xr_i2s_hw_ctx, buf) == 0x48);
static_assert(offsetof(struct xr_i2s_hw_ctx, size) == 0x50);

static_assert(offsetof(struct snd_pcm_runtime, period_size) == 0x78);
static_assert(offsetof(struct snd_pcm_runtime, periods) == 0x80);
static_assert(offsetof(struct snd_pcm_runtime, dma_area) == 0x2f0);
static_assert(offsetof(struct snd_pcm_runtime, dma_addr) == 0x2f8);
#endif

/* Logging macros matching fk-audio-log.h */
#define AUD_LOG_ERR(id, fmt, args...) \
	pr_err("[E][aud][%s]:%s:" fmt "\n", \
	       aud_log_mod_name(id), __func__, ##args)

#define AUD_LOG_INFO(id, fmt, args...) do { \
	int _lev = aud_log_lev_up_get(id); \
	if (_lev == 0) \
		pr_info("[I][aud][%s]:%s:" fmt "\n", \
			aud_log_mod_name(id), __func__, ##args); \
	else \
		pr_err("[I][aud][%s]:%s:" fmt "\n", \
		       aud_log_mod_name(id), __func__, ##args); \
} while (0)

#define AUD_LOG_DBG(id, fmt, args...) do { \
	int _lev = aud_log_lev_up_get(id); \
	if (_lev == 0) \
		pr_debug("[D][aud][%s]:%s:" fmt "\n", \
			 aud_log_mod_name(id), __func__, ##args); \
	else if (_lev == 1) \
		pr_info("[D][aud][%s]:%s:" fmt "\n", \
			aud_log_mod_name(id), __func__, ##args); \
	else \
		pr_err("[D][aud][%s]:%s:" fmt "\n", \
		       aud_log_mod_name(id), __func__, ##args); \
} while (0)

#define AUD_LOG_ERR_LIM(id, fmt, args...) \
	pr_err_ratelimited("[E][aud][%s]:%s:" fmt "\n", \
			   aud_log_mod_name(id), __func__, ##args)

#define AUD_LOG_INFO_LIM(id, fmt, args...) do { \
	int _lev = aud_log_lev_up_get(id); \
	if (_lev == 0) \
		pr_info_ratelimited("[I][aud][%s]:%s:" fmt "\n", \
				    aud_log_mod_name(id), __func__, ##args); \
	else \
		pr_err_ratelimited("[I][aud][%s]:%s:" fmt "\n", \
				   aud_log_mod_name(id), __func__, ##args); \
} while (0)

#define AUD_LOG_DBG_LIM(id, fmt, args...) do { \
	int _lev = aud_log_lev_up_get(id); \
	if (_lev == 0) \
		pr_debug_ratelimited("[D][aud][%s]:%s:" fmt "\n", \
				     aud_log_mod_name(id), __func__, ##args); \
	else if (_lev == 1) \
		pr_info_ratelimited("[D][aud][%s]:%s:" fmt "\n", \
				    aud_log_mod_name(id), __func__, ##args); \
	else \
		pr_err_ratelimited("[D][aud][%s]:%s:" fmt "\n", \
				   aud_log_mod_name(id), __func__, ##args); \
} while (0)

/* Exported log interface (7 symbols) */
void aud_log_info_query(void);
int aud_log_check(int id);
void aud_log_enable(int id, int val);
int aud_log_lev_up_get(int id);
void aud_log_lev_up_set(int id, int lev);
char *aud_log_mod_name(int id);
void aud_dbg_trace(void (*trace)(struct va_format *), const char *fmt, ...);

/* Exported AUDIF interface (17 symbols) */
uint16_t xr_audif_ap_fifo_empty_ms_get(void);
void xr_audif_ap_fifo_empty_ms_set(uint16_t val);
uint16_t xr_audif_use_dma_mode_get(void);
void xr_audif_use_dma_mode_set(uint16_t val);
int xr_audif_ap_dma_alloc(struct acore_stream *ac_strm);
void xr_audif_ap_dma_free(void);
int xr_audif_ap_buf_put(struct acore_stream *ac_strm, struct buf_blk p_buf);
int xr_audif_ar_dma_alloc(struct acore_stream *ac_strm);
void xr_audif_ar_dma_free(void);
int xr_audif_ar_buf_put(struct acore_stream *ac_strm, struct buf_blk p_buf);
int xr_audif_da3_dma_alloc(struct acore_stream *ac_strm);
void xr_audif_da3_dma_free(void);
int xr_audif_da3_buf_put(struct acore_stream *ac_strm, struct buf_blk p_buf);
int xr_audif_open(struct acore_stream *ac_strm);
int xr_audif_close(struct acore_stream *ac_strm);
void xr_audif_start(struct acore_stream *ac_strm);
void xr_audif_stop(struct acore_stream *ac_strm);

/* Exported I2S interface (5 symbols) */
void xr_i2s_para_set(struct snd_pcm_runtime *runtime, void *priv);
int xr_i2s_register(xr_i2s_cb cb, void *priv);
struct i2s_drv_priv *i2s_drv_get(enum i2s_port_type port_id);
uint16_t xr_i2s16_use_dma_mode_get(void);
void xr_i2s16_use_dma_mode_set(uint16_t val);

/* Internal AUDIF core / HAL functions */
struct xr_audif_dev *xr_audif_dev_get(void);
void __iomem *xr_audif_reg_get(void);
void xr_audif_data_type_fill(const struct stream_format *fmt,
			     struct audif_data_type *dt);
void xr_audif_dma_ap_lock(void);
void xr_audif_dma_ap_unlock(void);
void xr_audif_dma_ar_lock(void);
void xr_audif_dma_ar_unlock(void);
void xr_audif_ap_register(audif_data_cb cb, void *strm);
int xr_audif_ap_unregister(void);
int xr_audif_ap_data_flush(struct acore_stream *ac_strm);
int xr_audif_ap_dma_data_set(void *buf);
int xr_audif_ap_cpu_write_data(void *buf, phys_addr_t pa, size_t frames);
void xr_audif_ap_cpu_trigger(void *priv);
void xr_audif_ap_dma_handle(void *priv);
void xr_audif_ap_fifo_workqueue(struct work_struct *work);
irqreturn_t xr_audif_ap_handler(int irq, void *dev_id);

void xr_audif_ar_register(audif_data_cb cb, void *strm);
int xr_audif_ar_unregister(void);
int xr_audif_ar_data_flush(struct acore_stream *ac_strm);
int xr_audif_ar_dma_data_set(void *buf, phys_addr_t pa, size_t bytes);
int xr_audif_ar_cpu_read_data(void *buf, phys_addr_t pa, size_t bytes);
void xr_audif_ar_cpu_trigger(void *priv);
void xr_audif_ar_dma_handle(void *priv);
void xr_audif_ar_fifo_workqueue(struct work_struct *work);
irqreturn_t xr_audif_ar_handler(int irq, void *dev_id);

int xr_audif_da3_register(audif_data_cb cb, void *strm);
int xr_audif_da3_unregister(void);
int xr_audif_da3_data_flush(struct acore_stream *ac_strm);
int xr_audif_da3_dma_data_set(void *buf);
int xr_audif_da3_cpu_write_data(void *buf, phys_addr_t pa, size_t frames);
void xr_audif_da3_cpu_trigger(void *priv);
void xr_audif_da3_dma_handle(void *priv);
void xr_audif_da3_fifo_workqueue(struct work_struct *work);
irqreturn_t xr_audif_da3_handler(int irq, void *dev_id);

int xr_audif_clk_status_read(void);
int xr_audif_dma_init(struct platform_device *pdev);
int xr_audif_init(void);
void xr_audif_exit(void);

/* AUDIF low-level MMIO HAL */
void audif_bit_set(void __iomem *reg, u32 bit);
void audif_bit_clr(void __iomem *reg, u32 bit);
int audif_bit_read(void __iomem *reg, u32 bit);
void audif_reg_set(void __iomem *reg, u32 mask);
void audif_reg_clr(void __iomem *reg, u32 mask);
void audif_reg_val_write(void __iomem *reg, u32 mask, u32 shift, u32 val);
void audif_all_slot_update(void);
void audif_fifo_empty_watermark_ap_set(uint16_t wm);
void audif_fifo_full_watermark_ar_set(uint16_t wm);
void audif_aempty_ap_mask_enable(bool enable);
void audif_afull_ar_mask_enable(bool enable);
void audif_fifo_clr_ap_enable(void);
void audif_ad_fifo_enable_ar(bool enable);
bool audif_ap_fifo_full(void);
void audif_dac_src_module_config(int mode, uint16_t src_mode, uint16_t enable);
void audif_dac_format_set(const struct audif_data_type *dt);
void audif_src_daap_set(bool enable, uint16_t src_mode);
void audif_ar_control_mux_src_set(bool enable, uint16_t mux, uint16_t src_mode);
void audif_daap_dg_control_set(bool enable, uint8_t dg_l, uint8_t dg_r);
uint16_t audif_fifo_status_ap_l_get(void);
uint16_t audif_fifo_status_ar_l_get(void);
void audif_ap_format_config(const struct audif_data_type *dt);
void audif_ar_format_config(const struct audif_data_type *dt);
void audif_ap_fifo_write(u32 data_l, u32 data_r);
void audif_ar_fifo_read(u32 *data_l, u32 *data_r);

/* OS4.0.5.0 XRING O1 stock hardware no-op stubs (explicitly verified 8B/12B) */
void __iomem *audsys_power_state_get(void);
void __iomem *audif_clk_state_get(void);
int audif_clk_status_read(void __iomem *pwr, void __iomem *clk);
void audif_fifo_empty_watermark_da3_set(uint16_t wm);
void audif_da3_fifo_write(u32 data);
bool audif_da3_fifo_full(void);
void audif_da3_i2s_tx_cfg(void);
void audif_aempty_da3_mask_enable(bool enable);
void audif_enable_dma(void);
void audif_disable_dma(void);
int xr_audif_ap_handle_chan(void);
int xr_audif_ap_dma_start(int chan);
void xr_audif_ap_dma_stop(void);
void xr_audif_ar_handle_chan(void);
int xr_audif_ar_dma_start(int chan);
void xr_audif_ar_dma_stop(void);
int xr_audif_da3_config_dma_chan(void);
int xr_audif_da3_dma_start(void);
void xr_audif_da3_dma_stop(void);

/* I2S internal & stock O1 stub helpers */
void i2s_ip_init(void);
int i2s_startup(struct xr_i2s_hw_ctx *ctx);
int i2s_shutdown(struct xr_i2s_hw_ctx *ctx);
int i2s_trigger_start(struct xr_i2s_hw_ctx *ctx);
int i2s_trigger_stop(struct xr_i2s_hw_ctx *ctx);
int i2s_write(struct xr_i2s_hw_ctx *ctx);
int i2s_read(struct xr_i2s_hw_ctx *ctx);
int xr_audio_i2s_init(void);
void xr_audio_i2s_exit(void);

/* Audio always-on regulator init/exit */
int xr_aud_regulator_init(void);
void xr_aud_regulator_exit(void);


#ifdef XR_AUDIO_HW_SOC_HOST_TEST
int xr_audif_probe(struct platform_device *pdev);
void xr_audif_remove(struct platform_device *pdev);
int xr_i2s_dev_probe(struct platform_device *pdev);
void xr_i2s_dev_remove(struct platform_device *pdev);
irqreturn_t xr_i2s_drv_handler(int irq, void *dev_id);
void xr_i2s_fifo_workqueue(struct work_struct *work);
int my_regulator_probe(struct platform_device *pdev);
void my_regulator_remove(struct platform_device *pdev);
void xr_audio_hw_soc_host_reset_audif(void);
void xr_audio_hw_soc_host_reset_i2s(void);
#endif

#endif /* _XR_AUDIO_HW_SOC_H_ */
