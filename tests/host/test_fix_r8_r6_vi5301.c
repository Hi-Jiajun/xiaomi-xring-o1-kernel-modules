// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host unit tests for vi5301 ToF driver OS4.0.5.0 parity:
 *   - v4 firmware name & size == 0 / 8193 rejection before memcpy
 *   - init_firmware error propagation & kfree (no leak)
 *   - tof_parse_dt avdd + iovdd phandle put & -EPROBE_DEFER preservation
 *   - OS4 voltages (avdd 3300000 uV, iovdd 1200000 uV), symmetric power
 *     on/off order, and full error rollback on iovdd/xshut failure
 *   - wait_for_cpu_ready STOP_RANGE_CMD (0x1F) busy recovery
 *   - v4 two's-complement checksum writes (0x0C/0x0D) and check_sum()
 */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define abs(x) ((x) < 0 ? -(x) : (x))
#define GFP_KERNEL 0
#ifndef EPROBE_DEFER
#define EPROBE_DEFER 517
#endif
#define MAX_ERRNO 4095
#define IS_ERR_VALUE(x) ((unsigned long)(void *)(x) >= (unsigned long)-MAX_ERRNO)
static inline void *ERR_PTR(long error) { return (void *)error; }
static inline long PTR_ERR(const void *ptr) { return (long)ptr; }
static inline bool IS_ERR(const void *ptr) { return IS_ERR_VALUE((unsigned long)ptr); }
static inline bool IS_ERR_OR_NULL(const void *ptr) { return !ptr || IS_ERR(ptr); }
static inline int PTR_ERR_OR_ZERO(const void *ptr) { return IS_ERR(ptr) ? (int)PTR_ERR(ptr) : 0; }

static int g_last_err_flag = -1;
static int g_last_info_flag = -1;
static void log_err_capture(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	const char *p = strstr(buf, "flag = ");
	if (p)
		g_last_err_flag = atoi(p + 7);
}
static void log_info_capture(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	const char *p = strstr(buf, "flag=");
	if (p)
		g_last_info_flag = atoi(p + 5);
}
#define XRISP_PR_ERROR(fmt, ...) log_err_capture(fmt, ##__VA_ARGS__)
#define XRISP_PR_WARN(fmt, ...) do { (void)sizeof(fmt); } while (0)
#define XRISP_PR_INFO(fmt, ...) log_info_capture(fmt, ##__VA_ARGS__)
#define XRISP_PR_DEBUG(fmt, ...) do { (void)sizeof(fmt); } while (0)

#define XRISP_TOF_REG_MCU_CFG 0x00
#define XRISP_TOF_REG_SYS_CFG 0x01
#define XRISP_TOF_REG_DEV_STAT 0x02
#define XRISP_TOF_REG_INTR_STAT 0x03
#define XRISP_TOF_REG_PW_CTRL 0x07
#define XRISP_TOF_REG_SPCIAL_PURP 0x08
#define XRISP_TOF_REG_CMD 0x0A
#define XRISP_TOF_REG_SIZE 0x0B
#define XRISP_TOF_REG_SCRATCH_PAD_BASE 0x0C
#define XRISP_TOF_REG_PD_RESET 0x3B
#define XRISP_TOF_WRITEFW_CMD 0x03
#define XRISP_TOF_SINGLE_RANGE_CMD 0x0E
#define XRISP_TOF_CONTINOUS_RANGE_CMD 0x0F
#define XRISP_TOF_STOP_RANGE_CMD 0x01F
#define XRISP_TOF_MAX_WAIT_RETRY 5

struct device_node {
	int id;
};

struct device {
	struct device_node *of_node;
};

struct i2c_client {
	struct device dev;
};

struct regulator {
	const char *name;
	int refcnt;
	int last_min_uv;
	int last_max_uv;
	int set_voltage_calls;
	int set_voltage_fail_ret;
	int enable_fail_ret;
	int disable_fail_ret;
};

struct mutex {
	pthread_mutex_t lock;
};
static inline void mutex_init(struct mutex *m) { pthread_mutex_init(&m->lock, NULL); }
static inline void mutex_destroy(struct mutex *m) { pthread_mutex_destroy(&m->lock); }
static inline void mutex_lock(struct mutex *m) { pthread_mutex_lock(&m->lock); }
static inline void mutex_unlock(struct mutex *m) { pthread_mutex_unlock(&m->lock); }

struct xrisp_cam_tof_range_data {
	int16_t distance;
	uint32_t peak;
	uint32_t confidence;
	uint32_t noise;
	uint32_t ambient_rate;
	uint32_t integral_times;
	long long time_ns;
};

struct xrisp_cam_tof_calib_data {
	int8_t xtalk_cal;
	int16_t offset_cal;
	int16_t offset_mili;
};

struct work_struct {
	int dummy;
};

struct xrisp_tof_data {
	struct xrisp_cam_tof_range_data range_data;
	struct xrisp_cam_tof_calib_data calib_data;
	struct i2c_client *client;
	struct regulator *dev_regulator;
	struct regulator *iovdd_regulator;
	struct work_struct tof_work;
	struct mutex range_mutex;
	int inter_gpio;
	int xshut_gpio;
	int irq;
	bool fw_loaded;
	uint32_t ma_sum;
	uint32_t enable_debug;
};

struct firmware {
	size_t size;
	const u8 *data;
};

static char g_trace[64][48];
static int g_trace_cnt;

static void trace_add(const char *ev)
{
	if (g_trace_cnt < 64) {
		snprintf(g_trace[g_trace_cnt], sizeof(g_trace[g_trace_cnt]), "%s", ev);
		g_trace_cnt++;
	}
}

static int regulator_set_voltage(struct regulator *r, int min_uv, int max_uv)
{
	char buf[48];
	r->set_voltage_calls++;
	r->last_min_uv = min_uv;
	r->last_max_uv = max_uv;
	snprintf(buf, sizeof(buf), "setv:%s:%d", r->name, min_uv);
	trace_add(buf);
	return r->set_voltage_fail_ret;
}

static int regulator_enable(struct regulator *r)
{
	char buf[48];
	snprintf(buf, sizeof(buf), "en:%s", r->name);
	trace_add(buf);
	if (r->enable_fail_ret)
		return r->enable_fail_ret;
	r->refcnt++;
	return 0;
}

static int regulator_disable(struct regulator *r)
{
	char buf[48];
	snprintf(buf, sizeof(buf), "dis:%s", r->name);
	trace_add(buf);
	if (r->disable_fail_ret)
		return r->disable_fail_ret;
	r->refcnt--;
	return 0;
}

static int g_xshut_fail_val = -1;
static int gpio_direction_output(int gpio, int val)
{
	char buf[48];
	(void)gpio;
	snprintf(buf, sizeof(buf), "xshut:%d", val);
	trace_add(buf);
	if (g_xshut_fail_val == val)
		return -EIO;
	return 0;
}

static void enable_irq(int irq)
{
	(void)irq;
	trace_add("en_irq");
}

static void disable_irq(int irq)
{
	(void)irq;
	trace_add("dis_irq");
}

static bool cancel_work_sync(struct work_struct *w)
{
	(void)w;
	trace_add("cancel_work");
	return true;
}

static int g_mdelay_calls;
static int g_last_mdelay;
static void mdelay(unsigned int ms)
{
	g_mdelay_calls++;
	g_last_mdelay = (int)ms;
}

static void udelay(unsigned int us)
{
	(void)us;
}

static void msleep(unsigned int ms)
{
	(void)ms;
}

static long long g_timestamp_ns = 1000000LL;
static long long xr_timestamp_gettime(void)
{
	return g_timestamp_ns;
}

static int g_temp_en_calls;
static int g_temp_last_val = -1;
static int temperature_enable(struct xrisp_tof_data *dev, uint8_t en)
{
	(void)dev;
	g_temp_en_calls++;
	g_temp_last_val = en;
	return 0;
}

static void *kzalloc(size_t sz, int flags)
{
	(void)flags;
	return calloc(1, sz);
}

static void kfree(const void *p)
{
	free((void *)p);
}

static struct device_node g_phandle_avdd = { .id = 1 };
static struct device_node g_phandle_iovdd = { .id = 2 };
static bool g_has_avdd_phandle = true;
static bool g_has_iovdd_phandle = true;
static int g_of_node_get_cnt;
static int g_of_node_put_cnt;
static struct regulator *g_get_avdd_ret;
static struct regulator *g_get_iovdd_ret;

static int of_get_named_gpio(struct device_node *np, const char *prop, int idx)
{
	(void)np;
	(void)idx;
	return strcmp(prop, "inter-gpio") == 0 ? 10 : 11;
}

static bool gpio_is_valid(int gpio)
{
	return gpio >= 0;
}

static struct device_node *of_parse_phandle(struct device_node *np, const char *prop, int idx)
{
	(void)np;
	(void)idx;
	if (strcmp(prop, "avdd-supply") == 0 && g_has_avdd_phandle) {
		g_of_node_get_cnt++;
		return &g_phandle_avdd;
	}
	if (strcmp(prop, "iovdd-supply") == 0 && g_has_iovdd_phandle) {
		g_of_node_get_cnt++;
		return &g_phandle_iovdd;
	}
	return NULL;
}

static void of_node_put(struct device_node *np)
{
	if (np)
		g_of_node_put_cnt++;
}

static struct regulator *devm_regulator_get(struct device *dev, const char *id)
{
	(void)dev;
	if (strcmp(id, "avdd") == 0)
		return g_get_avdd_ret;
	if (strcmp(id, "iovdd") == 0)
		return g_get_iovdd_ret;
	return NULL;
}

static int g_req_fw_ret;
static const struct firmware *g_req_fw_ptr;
static char g_req_fw_name[128];
static int g_rel_fw_cnt;

static int request_firmware(const struct firmware **fw, const char *name, struct device *dev)
{
	(void)dev;
	snprintf(g_req_fw_name, sizeof(g_req_fw_name), "%s", name);
	*fw = g_req_fw_ptr;
	return g_req_fw_ret;
}

static void release_firmware(const struct firmware *fw)
{
	if (fw)
		g_rel_fw_cnt++;
}

struct reg_write {
	uint8_t reg;
	uint8_t val;
};

static struct reg_write g_writes[64];
static int g_write_cnt;
static uint8_t g_read_byte_seq[32];
static int g_read_byte_idx;
static int g_read_byte_len;
static uint8_t g_multi_buf[0x50];
static int g_multi_read_cnt;
static int g_multi_read_00_cnt;
static uint8_t g_reftof_reg_val;
static int g_reftof_read_ret;
static int g_reftof_read_cnt;
static uint8_t g_intr_stat_val;
static int g_intr_stat_read_ret;

static int xrisp_tof_write_byte(struct xrisp_tof_data *dev, uint8_t reg, uint8_t data)
{
	(void)dev;
	if (g_write_cnt < 64) {
		g_writes[g_write_cnt].reg = reg;
		g_writes[g_write_cnt].val = data;
	}
	g_write_cnt++;
	return 0;
}

static int xrisp_tof_write_reg_offset(struct xrisp_tof_data *dev, uint8_t reg,
				      uint8_t offset, uint8_t data)
{
	return xrisp_tof_write_byte(dev, (uint8_t)(reg + offset), data);
}

static int xrisp_tof_write_multibytes(struct xrisp_tof_data *dev, uint8_t reg,
				      uint8_t *data, int32_t count)
{
	(void)dev;
	(void)reg;
	(void)data;
	(void)count;
	return 0;
}

static int xrisp_tof_read_byte(struct xrisp_tof_data *dev, uint8_t reg, uint8_t *data)
{
	(void)dev;
	if (reg == 0x09) {
		g_reftof_read_cnt++;
		if (g_reftof_read_ret)
			return g_reftof_read_ret;
		*data = g_reftof_reg_val;
		return 0;
	}
	if (reg == XRISP_TOF_REG_INTR_STAT) {
		if (g_intr_stat_read_ret)
			return g_intr_stat_read_ret;
		*data = g_intr_stat_val;
		return 0;
	}
	if (g_read_byte_idx < g_read_byte_len)
		*data = g_read_byte_seq[g_read_byte_idx++];
	else
		*data = 0;
	return 0;
}

static int xrisp_tof_read_multibytes(struct xrisp_tof_data *dev, uint8_t reg,
				     uint8_t *data, int32_t count)
{
	(void)dev;
	g_multi_read_cnt++;
	if (reg == 0x00)
		g_multi_read_00_cnt++;
	memset(data, 0, (size_t)count);
	if (count <= (int32_t)sizeof(g_multi_buf))
		memcpy(data, g_multi_buf, (size_t)count);
	return 0;
}

#include "extracted_vi5301_core.inc"
#include "extracted_vi5301_api.inc"

static void reset_io(void)
{
	g_trace_cnt = 0;
	g_xshut_fail_val = -1;
	g_mdelay_calls = 0;
	g_last_mdelay = 0;
	g_write_cnt = 0;
	g_read_byte_idx = 0;
	g_read_byte_len = 0;
	g_multi_read_cnt = 0;
	g_multi_read_00_cnt = 0;
	memset(g_multi_buf, 0, sizeof(g_multi_buf));
	g_rel_fw_cnt = 0;
	g_req_fw_name[0] = '\0';
	g_last_err_flag = -1;
	g_last_info_flag = -1;
	g_reftof_reg_val = 0;
	g_reftof_read_ret = 0;
	g_reftof_read_cnt = 0;
	g_intr_stat_val = 0;
	g_intr_stat_read_ret = 0;
	g_timestamp_ns = 1000000LL;
}

static int g_pass;
#define CHECK(cond, msg)                                                      \
	do {                                                                  \
		if (!(cond)) {                                                \
			fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
			return 42;                                            \
		}                                                             \
		g_pass++;                                                     \
	} while (0)

int main(void)
{
	struct device_node dn = { .id = 0 };
	struct i2c_client client = { .dev = { .of_node = &dn } };
	struct regulator avdd = { .name = "avdd" };
	struct regulator iovdd = { .name = "iovdd" };
	struct xrisp_tof_data dev = {
		.client = &client,
		.dev_regulator = &avdd,
		.iovdd_regulator = &iovdd,
		.xshut_gpio = 11,
		.irq = 42,
		.fw_loaded = false,
		.ma_sum = 1,
		.enable_debug = 0,
	};
	mutex_init(&dev.range_mutex);

	/* 1. v4 firmware name & load_firmware bounds */
	CHECK(strcmp(XRISP_TOF_FIRMWARE_NAME, "com.xring.cam_tof.vi5301_v4_20250523.bin") == 0,
	      "firmware name updated to v4_20250523");
	uint8_t *fw_buf = malloc(XRISP_TOF_FIRMWARE_NUM);
	uint8_t *big_src = malloc(XRISP_TOF_FIRMWARE_NUM + 16);
	memset(big_src, 0x5A, XRISP_TOF_FIRMWARE_NUM + 16);
	memset(fw_buf, 0xCC, XRISP_TOF_FIRMWARE_NUM);

	struct firmware fw_zero = { .size = 0, .data = big_src };
	reset_io();
	g_req_fw_ret = 0;
	g_req_fw_ptr = &fw_zero;
	CHECK(load_firmware(&dev, fw_buf) == -EINVAL, "size==0 rejected with -EINVAL");
	CHECK(g_rel_fw_cnt == 1, "release_firmware called on size==0");
	CHECK(fw_buf[0] == 0xCC, "fw_buf untouched on size==0");

	struct firmware fw_over = { .size = XRISP_TOF_FIRMWARE_NUM + 1, .data = big_src };
	reset_io();
	g_req_fw_ret = 0;
	g_req_fw_ptr = &fw_over;
	CHECK(load_firmware(&dev, fw_buf) == -EINVAL, "size==8193 rejected with -EINVAL");
	CHECK(g_rel_fw_cnt == 1, "release_firmware called on size==8193");
	CHECK(fw_buf[0] == 0xCC, "fw_buf untouched on size==8193");

	struct firmware fw_v4 = { .size = 8013, .data = big_src };
	reset_io();
	g_req_fw_ptr = &fw_v4;
	CHECK(load_firmware(&dev, fw_buf) == 8013, "size==8013 accepted");
	CHECK(g_rel_fw_cnt == 1 && fw_buf[0] == 0x5A && fw_buf[8012] == 0x5A,
	      "8013 bytes copied and released");
	CHECK(strcmp(g_req_fw_name, "com.xring.cam_tof.vi5301_v4_20250523.bin") == 0,
	      "requested exact v4 filename");

	struct firmware fw_exact = { .size = 8192, .data = big_src };
	reset_io();
	g_req_fw_ptr = &fw_exact;
	CHECK(load_firmware(&dev, fw_buf) == 8192, "size==8192 accepted");
	CHECK(g_rel_fw_cnt == 1 && fw_buf[8191] == 0x5A, "8192 bytes copied");

	reset_io();
	g_req_fw_ret = -ENOENT;
	g_req_fw_ptr = NULL;
	CHECK(load_firmware(&dev, fw_buf) == -ENOENT, "request_firmware error propagated");
	g_req_fw_ret = 0;
	g_req_fw_ptr = NULL;
	CHECK(load_firmware(&dev, fw_buf) == -EINVAL, "null firmware ptr returns -EINVAL");

	/* init_firmware propagates -EINVAL and frees kzalloc buffer */
	reset_io();
	g_req_fw_ret = 0;
	g_req_fw_ptr = &fw_over;
	CHECK(init_firmware(&dev) == -EINVAL, "init_firmware propagates -EINVAL on oversize fw");
	free(fw_buf);
	free(big_src);

	/* 2. tof_parse_dt phandle put & -EPROBE_DEFER */
	g_of_node_get_cnt = g_of_node_put_cnt = 0;
	g_has_avdd_phandle = g_has_iovdd_phandle = true;
	g_get_avdd_ret = &avdd;
	g_get_iovdd_ret = &iovdd;
	CHECK(tof_parse_dt(&dev) == 0, "tof_parse_dt succeeds for avdd+iovdd");
	CHECK(dev.dev_regulator == &avdd && dev.iovdd_regulator == &iovdd, "both regulators stored");
	CHECK(g_of_node_get_cnt == 2 && g_of_node_put_cnt == 2, "of_parse_phandle refs balanced");

	g_get_iovdd_ret = ERR_PTR(-EPROBE_DEFER);
	CHECK(tof_parse_dt(&dev) == -EPROBE_DEFER, "iovdd -EPROBE_DEFER preserved");
	CHECK(dev.iovdd_regulator == NULL, "iovdd ptr cleared on error");

	g_get_iovdd_ret = ERR_PTR(-ENOENT);
	CHECK(tof_parse_dt(&dev) == -ENODEV, "iovdd non-defer error maps to -ENODEV");
	CHECK(g_of_node_get_cnt == g_of_node_put_cnt, "phandle refs balanced on error");
	dev.dev_regulator = &avdd;
	dev.iovdd_regulator = &iovdd;

	/* 3. Power-on order, OS4 voltages (3.3V / 1.2V), and symmetric power-off */
	reset_io();
	CHECK(__power_on(&dev) == 0, "__power_on succeeds");
	CHECK(avdd.last_min_uv == 3300000 && avdd.last_max_uv == 3300000, "avdd set to 3.3V");
	CHECK(iovdd.last_min_uv == 1200000 && iovdd.last_max_uv == 1200000, "iovdd set to 1.2V");
	CHECK(avdd.refcnt == 1 && iovdd.refcnt == 1, "both regulators enabled");
	CHECK(g_trace_cnt == 7 &&
	      strcmp(g_trace[0], "setv:avdd:3300000") == 0 &&
	      strcmp(g_trace[1], "en:avdd") == 0 &&
	      strcmp(g_trace[2], "setv:iovdd:1200000") == 0 &&
	      strcmp(g_trace[3], "en:iovdd") == 0 &&
	      strcmp(g_trace[4], "xshut:0") == 0 &&
	      strcmp(g_trace[5], "xshut:1") == 0 &&
	      strcmp(g_trace[6], "en_irq") == 0,
	      "power-on sequence matches OS4");

	dev.fw_loaded = true;
	int avdd_setv_before = avdd.set_voltage_calls;
	int iovdd_setv_before = iovdd.set_voltage_calls;
	reset_io();
	CHECK(__power_off(&dev) == 0, "__power_off succeeds");
	CHECK(avdd.refcnt == 0 && iovdd.refcnt == 0 && !dev.fw_loaded, "power-off balances & resets fw_loaded");
	CHECK(avdd.set_voltage_calls == avdd_setv_before && iovdd.set_voltage_calls == iovdd_setv_before,
	      "disable does not call regulator_set_voltage");
	CHECK(g_trace_cnt == 5 &&
	      strcmp(g_trace[0], "xshut:0") == 0 &&
	      strcmp(g_trace[1], "dis:iovdd") == 0 &&
	      strcmp(g_trace[2], "dis:avdd") == 0 &&
	      strcmp(g_trace[3], "dis_irq") == 0 &&
	      strcmp(g_trace[4], "cancel_work") == 0,
	      "power-off reverse order xshut->iovdd->avdd->irq");

	/* 4. Rollback on iovdd set_voltage / enable / xshut failure */
	reset_io();
	iovdd.set_voltage_fail_ret = -EINVAL;
	CHECK(__power_on(&dev) == -EINVAL, "iovdd set_voltage failure propagated");
	CHECK(avdd.refcnt == 0 && iovdd.refcnt == 0, "avdd rolled back on iovdd set_voltage failure");
	iovdd.set_voltage_fail_ret = 0;

	reset_io();
	iovdd.enable_fail_ret = -EIO;
	CHECK(__power_on(&dev) == -EIO, "iovdd enable failure propagated");
	CHECK(avdd.refcnt == 0 && iovdd.refcnt == 0, "avdd rolled back on iovdd enable failure");
	iovdd.enable_fail_ret = 0;

	reset_io();
	g_xshut_fail_val = 0;
	CHECK(__power_on(&dev) == -EIO, "xshut(0) failure propagated");
	CHECK(avdd.refcnt == 0 && iovdd.refcnt == 0, "both rails rolled back on xshut(0) failure");

	reset_io();
	g_xshut_fail_val = 1;
	CHECK(__power_on(&dev) == -EIO, "xshut(1) failure propagated");
	CHECK(avdd.refcnt == 0 && iovdd.refcnt == 0, "both rails rolled back on xshut(1) failure");

	/* Partial failure in __power_off still disables avdd and returns first error */
	reset_io();
	avdd.refcnt = 1;
	iovdd.refcnt = 1;
	dev.fw_loaded = true;
	iovdd.disable_fail_ret = -EBUSY;
	CHECK(__power_off(&dev) == -EBUSY, "__power_off returns first error");
	CHECK(avdd.refcnt == 0 && !dev.fw_loaded, "__power_off still disables avdd and clears fw_loaded");
	iovdd.disable_fail_ret = 0;
	iovdd.refcnt = 0;

	/* 5. wait_for_cpu_ready sends STOP_RANGE_CMD (0x1F) when busy, NOT PW_CTRL */
	reset_io();
	for (int i = 0; i < 6; i++)
		g_read_byte_seq[i] = 0x01;
	g_read_byte_seq[6] = 0x00;
	g_read_byte_len = 7;
	CHECK(wait_for_cpu_ready(&dev) == 0, "wait_for_cpu_ready recovers after STOP_RANGE_CMD");
	CHECK(g_write_cnt == 1 && g_writes[0].reg == 0x0A && g_writes[0].val == 0x1F,
	      "busy recovery writes 0x1F to reg 0x0A");

	/* 6. v4 command checksum writes & check_sum() */
	reset_io();
	CHECK(xrisp_tof_single_measure(&dev) == 0, "single_measure succeeds");
	CHECK(g_write_cnt == 3 &&
	      g_writes[0].reg == 0x0C && g_writes[0].val == 0x00 &&
	      g_writes[1].reg == 0x0D && g_writes[1].val == 0xF2 &&
	      g_writes[2].reg == 0x0A && g_writes[2].val == 0x0E &&
	      g_multi_read_cnt == 0 && g_last_mdelay == 5,
	      "single_measure writes 0x00/0xF2/0x0E + 5ms without check_sum");

	reset_io();
	g_multi_buf[2] = 0x00;
	CHECK(xrisp_tof_start_continuous_measure(&dev) == 0, "start_continuous ok on flag 0x00");
	CHECK(g_write_cnt == 3 &&
	      g_writes[0].reg == 0x0C && g_writes[0].val == 0x00 &&
	      g_writes[1].reg == 0x0D && g_writes[1].val == 0xF1 &&
	      g_writes[2].reg == 0x0A && g_writes[2].val == 0x0F,
	      "start_continuous writes 0x00/0xF1/0x0F");

	reset_io();
	g_multi_buf[2] = 0x33;
	CHECK(xrisp_tof_start_continuous_measure(&dev) == -EFAULT, "start_continuous rejects 0x33");
	CHECK(g_multi_read_00_cnt == 1, "check_sum error dumps regs");
	CHECK(g_last_err_flag == 3, "P2-8: start_continuous check_sum failure logs flag=3");

	reset_io();
	g_multi_buf[2] = 0x44;
	CHECK(xrisp_tof_stop_continuous_measure(&dev) == -EFAULT, "stop_continuous rejects 0x44");
	CHECK(g_last_err_flag == 3, "P2-8: stop_continuous check_sum failure logs flag=3");
	CHECK(g_writes[0].reg == 0x0C && g_writes[0].val == 0x00 &&
	      g_writes[1].reg == 0x0D && g_writes[1].val == 0xE1 &&
	      g_writes[2].reg == 0x0A && g_writes[2].val == 0x1F,
	      "stop_continuous writes 0x00/0xE1/0x1F");

	reset_io();
	g_multi_buf[2] = 0x55;
	CHECK(xrisp_tof_stop_continuous_measure(&dev) == 0, "stop_continuous accepts non-error flag");

	/* 7. P1-2: v4 xrisp_tof_get_measure_data offsets, reg 0x09, ambient_rate, peak==0, buf[16] */
	reset_io();
	dev.ma_sum = 1;
	dev.calib_data.xtalk_cal = 0;
	dev.calib_data.offset_cal = 0;
	dev.enable_debug = 1;
	g_reftof_reg_val = 20;
	/* Poison legacy v3 positions buf[0..3] */
	g_multi_buf[0] = 99;
	g_multi_buf[1] = 0x34;
	g_multi_buf[2] = 0x12; /* 0x1234 = 4660 (poison v3 tof2) */
	g_multi_buf[3] = 200;  /* poison v3 confidence byte */
	/* Valid v4 positions: tof2_bin=buf[5], tof2=buf[6..7]=500 */
	g_multi_buf[5] = 21;
	g_multi_buf[6] = (uint8_t)(500 & 0xff);
	g_multi_buf[7] = (uint8_t)((500 >> 8) & 0xff);
	/* peak2 = buf[8..11] = 80000 (chosen because tof1_bin<=xtalk+2 & peak1<3000) */
	g_multi_buf[8] = (uint8_t)(80000U & 0xff);
	g_multi_buf[9] = (uint8_t)((80000U >> 8) & 0xff);
	g_multi_buf[10] = (uint8_t)((80000U >> 16) & 0xff);
	g_multi_buf[11] = 0;
	/* tof1 = buf[12..13] = 100 */
	g_multi_buf[12] = 100;
	g_multi_buf[13] = 0;
	/* ambient_rate = (buf[15]<<11)|(buf[14]<<3) = (0x02<<11)|(0x15<<3) = 4096+168 = 4264 */
	g_multi_buf[14] = 0x15;
	g_multi_buf[15] = 0x02;
	g_multi_buf[16] = 0xAB; /* must NOT affect ambient_rate */
	g_multi_buf[17] = 20;   /* tof1_bin <= reftof_bin(20)+2 */
	/* integral_times = buf[22..24] = 1024 */
	g_multi_buf[22] = 0x00;
	g_multi_buf[23] = 0x04;
	g_multi_buf[24] = 0x00;
	/* noise = buf[25..27] = 100 */
	g_multi_buf[25] = 100;
	/* peak1 = buf[28..31] = 100 < 3000 */
	g_multi_buf[28] = 100;
	int32_t exp_bias = calculate_pileup_bias(&dev, 80000U, 100U, 1024U);
	CHECK(xrisp_tof_get_measure_data(&dev) == 0, "P1-2: v4 get_measure_data succeeds");
	CHECK(g_reftof_read_cnt == 1, "P1-2: reads reftof_bin from reg 0x09");
	CHECK(dev.range_data.distance == (int16_t)(500 + exp_bias),
	      "P1-2: distance uses v4 tof2=buf[6..7], not v3 buf[1..2]");
	CHECK(dev.range_data.ambient_rate == ((0x02U << 11) | (0x15U << 3)),
	      "P1-2: ambient_rate uses (buf[15]<<11)|(buf[14]<<3) ignoring buf[16]");
	CHECK(dev.range_data.confidence > 0, "P1-2: valid v4 frame keeps positive confidence");

	/* reg 0x09 read error propagates */
	g_reftof_read_ret = -EIO;
	CHECK(xrisp_tof_get_measure_data(&dev) == -EIO, "P1-2: reg 0x09 read failure propagates");
	g_reftof_read_ret = 0;

	/* tof2_bin = buf[5] triggers flag=1 when tof1 chosen, buf[0] poisoned far away */
	g_reftof_reg_val = 20;
	g_multi_buf[0] = 200; /* v3 poison */
	g_multi_buf[5] = 20;  /* v4 tof2_bin == xtalk_bin */
	g_multi_buf[12] = (uint8_t)(400 & 0xff);
	g_multi_buf[13] = (uint8_t)((400 >> 8) & 0xff);
	g_multi_buf[17] = 50; /* tof1_bin > xtalk+2 -> pick tof1, tmp_bin=tof2_bin */
	g_multi_buf[28] = (uint8_t)(80000U & 0xff);
	g_multi_buf[29] = (uint8_t)((80000U >> 8) & 0xff);
	g_multi_buf[30] = (uint8_t)((80000U >> 16) & 0xff);
	g_last_info_flag = -1;
	CHECK(xrisp_tof_get_measure_data(&dev) == 0 && g_last_info_flag == 1,
	      "P1-2: tmp_bin=buf[5] sets flag=1 when matching xtalk_bin");
	g_multi_buf[0] = 20;
	g_multi_buf[5] = 200;
	g_last_info_flag = -1;
	CHECK(xrisp_tof_get_measure_data(&dev) == 0 && g_last_info_flag == 0,
	      "P1-2: buf[0] does not trigger flag=1 when buf[5] mismatches");

	/* High-noise gate: buf[16] <= 50 clears confidence; buf[16] == 51 keeps it (buf[3] inverted!) */
	reset_io();
	g_reftof_reg_val = 10;
	g_multi_buf[17] = 50;
	g_multi_buf[12] = 0xE8; g_multi_buf[13] = 0x03; /* tof1 = 1000 */
	/* noise = 100000 (>90000), peak1 = 50000000 -> ratio = 100*100000/50000000 = 0 < 850 */
	g_multi_buf[25] = (uint8_t)(100000U & 0xff);
	g_multi_buf[26] = (uint8_t)((100000U >> 8) & 0xff);
	g_multi_buf[27] = (uint8_t)((100000U >> 16) & 0xff);
	uint32_t big_peak = 50000000U;
	g_multi_buf[28] = (uint8_t)(big_peak & 0xff);
	g_multi_buf[29] = (uint8_t)((big_peak >> 8) & 0xff);
	g_multi_buf[30] = (uint8_t)((big_peak >> 16) & 0xff);
	g_multi_buf[31] = (uint8_t)((big_peak >> 24) & 0xff);
	g_multi_buf[22] = 0x00; g_multi_buf[23] = 0x10; g_multi_buf[24] = 0x00; /* 4096 */
	g_multi_buf[3] = 200;  /* inverted v3 byte (>50) */
	g_multi_buf[16] = 50;  /* v4 <= 50 -> confidence must be 0 */
	CHECK(xrisp_tof_get_measure_data(&dev) == 0 && dev.range_data.confidence == 0,
	      "P1-2: high-noise buf[16]==50 clears confidence despite buf[3]==200");
	g_multi_buf[3] = 10;   /* inverted v3 byte (<=50) */
	g_multi_buf[16] = 51;  /* v4 > 50 -> confidence must stay > 0 */
	CHECK(xrisp_tof_get_measure_data(&dev) == 0 && dev.range_data.confidence == 100,
	      "P1-2: high-noise buf[16]==51 keeps confidence despite buf[3]==10");

	/* peak == 0 and integral_times == 0 division-by-zero guards */
	g_multi_buf[28] = g_multi_buf[29] = g_multi_buf[30] = g_multi_buf[31] = 0;
	CHECK(xrisp_tof_get_measure_data(&dev) == 0 && dev.range_data.confidence == 0,
	      "P1-2: peak==0 sets confidence=0 without div-by-zero");
	g_multi_buf[22] = g_multi_buf[23] = g_multi_buf[24] = 0;
	CHECK(xrisp_tof_get_measure_data(&dev) == 0 && dev.range_data.confidence == 0,
	      "P1-2: integral_times==0 safe without div-by-zero");

	/* Negative signed int16 tof2 = -50 (0xFFCE) UBSan-clean unsigned shift */
	reset_io();
	g_reftof_reg_val = 20;
	g_multi_buf[17] = 20;
	g_multi_buf[6] = 0xCE;
	g_multi_buf[7] = 0xFF;
	g_multi_buf[22] = 0x00; g_multi_buf[23] = 0x04;
	CHECK(xrisp_tof_get_measure_data(&dev) == 0 && dev.range_data.distance < 0 &&
	      dev.range_data.confidence == 0, "P1-2: negative tof2 decoded without UB");

	/* 8. P1-2: xrisp_tof_offset_calibration uses v4 tof2=buf[6..7] */
	reset_io();
	dev.ma_sum = 1;
	dev.calib_data.offset_mili = 100;
	dev.calib_data.offset_cal = 0;
	g_intr_stat_val = 0x01;
	g_multi_buf[1] = 0x90; g_multi_buf[2] = 0x01; /* v3 poison = 400 (note buf[2]=0x01 passes check_sum) */
	g_multi_buf[6] = 120;  g_multi_buf[7] = 0x00; /* v4 tof2 = 120 */
	g_multi_buf[8] = 0x00; g_multi_buf[9] = 0x01; /* peak2 = 256 */
	g_multi_buf[12] = 20;  g_multi_buf[13] = 0;   /* tof1 = 20 <= 35 */
	g_multi_buf[28] = 50;                         /* peak1 = 50 < 10000 -> choose tof2 */
	g_multi_buf[22] = 0x00; g_multi_buf[23] = 0x04;
	g_multi_buf[25] = 0;
	int32_t cal_bias = calculate_pileup_bias(&dev, 256U, 0U, 1024U);
	CHECK(xrisp_tof_offset_calibration(&dev) == 0, "P1-2: offset_calibration succeeds");
	CHECK(dev.calib_data.offset_cal == (int16_t)(120 + cal_bias - 100),
	      "P1-2: offset_calibration averages v4 buf[6..7], not v3 buf[1..2]");

	mutex_destroy(&dev.range_mutex);
	(void)g_temp_en_calls;
	(void)g_temp_last_val;
	(void)g_mdelay_calls;
	printf("VI5301_HOST_TEST_PASS checks=%d\n", g_pass);
	return 0;
}
