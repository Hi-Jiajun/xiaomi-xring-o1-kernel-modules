// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for SGM37864 flashlight driver fixes:
 *   - xring-modules/drivers/camera/cam_flash/xrisp_flash_sgm37864_dev.c
 *   - xring-modules/drivers/camera/cam_flash/xrisp_flash_core.c
 *   - xring-modules/drivers/camera/cam_flash/xrisp_flash_core.h
 *
 * Expects extracted verbatim functions/macros in flash_dev.inc and flash_core.inc
 * passed via -I<inc_dir>.
 *
 * Covers:
 *   1) xrisp_flash_power_up(): 0->1 pinctrl("default") + usleep_range(2000, 3000),
 *      1->2 zero extra sleep, failure rollback of power_cnt with zero sleep.
 *   2) xrisp_flash_power_down(): idempotent at 0 (never negative, no redundant sleep),
 *      2->1->0 refcount semantics, force_power_down_flag, sleep failure keeps cnt=1.
 *   3) Concurrent 8-thread power_up serialization: strictly 1 pinctrl("default"),
 *      strictly 1 usleep_range, no caller returns before HWEN settle completes.
 *   4) flash_reg_read()/flash_reg_write(): bounded retry (max 3) with
 *      usleep_range(1000, 1500) on transient I2C errors, immediate fail on
 *      non-transient errors, original errno/reg/attempt logged on exhaustion,
 *      no trailing sleep after 3rd failure, NULL regm guard.
 *   5) debug_torch_enable(): 1 0 2 0 writes 0x00, FLASH_MODE -> TORCH_MODE clears
 *      stale mode bits without retaining 0b11, single LED keep-alive works.
 *   6) store_torch_enable(): unpowered all-off returns count idempotently,
 *      unpowered on/mixed/invalid-id returns -EINVAL, powered read failure
 *      returns -EINVAL, NULL is_powered fails closed, invalid args free p_args.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#define TEST_FAIL_EXIT_CODE 42

#ifndef BIT
#define BIT(nr) (1UL << (nr))
#endif

#ifndef GENMASK
#define GENMASK(h, l) (((~0UL) - (1UL << (l)) + 1) & (~0UL >> (64 - 1 - (h))))
#endif

#ifndef FIELD_PREP
#define FIELD_PREP(_mask, _val) (((unsigned long)(_val) << __builtin_ctzl(_mask)) & (_mask))
#endif

#define GFP_KERNEL 0

typedef struct {
	int counter;
} atomic_t;

static inline int atomic_read(const atomic_t *v)
{
	return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST);
}

static inline void atomic_set(atomic_t *v, int i)
{
	__atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST);
}

static inline __attribute__((unused)) void atomic_dec(atomic_t *v)
{
	__atomic_sub_fetch(&v->counter, 1, __ATOMIC_SEQ_CST);
}

static inline int atomic_inc_return(atomic_t *v)
{
	return __atomic_add_fetch(&v->counter, 1, __ATOMIC_SEQ_CST);
}

static inline int atomic_dec_return(atomic_t *v)
{
	return __atomic_sub_fetch(&v->counter, 1, __ATOMIC_SEQ_CST);
}

struct mutex {
	pthread_mutex_t m;
};

#define DEFINE_MUTEX(name) struct mutex name = { .m = PTHREAD_MUTEX_INITIALIZER }

static inline void mutex_lock(struct mutex *l)
{
	pthread_mutex_lock(&l->m);
}

static inline void mutex_unlock(struct mutex *l)
{
	pthread_mutex_unlock(&l->m);
}

struct pinctrl {
	int id;
};

struct regmap {
	int id;
};

struct device {
	void *drvdata;
};

static inline void *dev_get_drvdata(const struct device *dev)
{
	return dev ? dev->drvdata : NULL;
}

struct kobject {
	int dummy;
};

struct kobj_attribute {
	int dummy;
};

#define FLASH_MAX_NUM 2

struct xrisp_flash_data {
	struct device *dev;
	struct regmap *regm;
	struct pinctrl *pinctrl;
	uint32_t flash_dev_id[FLASH_MAX_NUM];
	atomic_t power_cnt;
};

enum flash_led_flag {
	XRISP_FLASH_LED1 = 0,
	XRISP_FLASH_LED2,
	XRISP_FLASH_LED,
};

enum flash_current_opration_flag {
	FLASH_LED1_CURR = 0,
	FLASH_LED2_CURR,
	TORCH_LED1_CURR,
	TORCH_LED2_CURR,
};

enum flash_mode_flag {
	XRISP_FLASH_MODE = 0,
	XRISP_TORCH_MODE,
};

struct xrisp_flash_core_ops {
	int (*debug_leds_read)(struct device *dev, int *val);
	int (*debug_leds_power_up)(struct device *dev);
	int (*debug_leds_power_down)(struct device *dev, bool force_power_down_flag);
	bool (*debug_leds_is_powered)(struct device *dev);
	int (*debug_leds_determ_led_num)(struct device *dev);
	int (*debug_leds_get_use_num)(struct device *dev, enum flash_led_flag led_num);
	int (*debug_get_leds_torch_enable_num)(int en, int val, enum flash_led_flag led_flag);
	int (*debug_leds_torch_enable)(struct device *dev, int val);
};

struct xrisp_flash_core {
	struct device *dev;
	struct xrisp_flash_core_ops *ops;
};

static struct xrisp_flash_core *g_test_flash_core;

static inline struct xrisp_flash_core *xrisp_get_flash_core(void)
{
	return g_test_flash_core;
}

/* Mock state */
static int g_failures;
static pthread_mutex_t g_mock_lock = PTHREAD_MUTEX_INITIALIZER;

static int g_event_seq;
static int g_pinctrl_default_calls;
static int g_pinctrl_sleep_calls;
static int g_pinctrl_default_seq;
static int g_pinctrl_default_ret;
static int g_pinctrl_sleep_ret;
static int g_pinctrl_default_delay_us;

static int g_usleep_calls;
static int g_usleep_last_min;
static int g_usleep_last_max;
static int g_usleep_first_seq;
static int g_hwen_settled;

static int g_reg_read_calls;
static int g_reg_read_plan[8];
static int g_reg_read_plan_len;
static int g_reg_read_val;
static int g_reg_read_fallback_ret;
static int g_reg_read_last_addr;

static int g_reg_write_calls;
static int g_reg_write_plan[8];
static int g_reg_write_plan_len;
static int g_reg_write_fallback_ret;
static int g_reg_write_last_addr;
static int g_reg_write_last_val;

static int g_err_log_calls;
static char g_last_err_log[256];

static int g_live_allocs;

static void record_failure(const char *tag, const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "[FAIL] %s: ", tag);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	__atomic_add_fetch(&g_failures, 1, __ATOMIC_SEQ_CST);
}

#define EXPECT_TRUE(tag, cond, fmt, ...) \
	do { \
		if (!(cond)) \
			record_failure((tag), fmt, ##__VA_ARGS__); \
	} while (0)

static void reset_mocks(struct xrisp_flash_data *fd, struct regmap *regm,
			struct pinctrl *pc, struct device *dev,
			struct xrisp_flash_core *core,
			struct xrisp_flash_core_ops *ops)
{
	pthread_mutex_lock(&g_mock_lock);
	g_event_seq = 0;
	g_pinctrl_default_calls = 0;
	g_pinctrl_sleep_calls = 0;
	g_pinctrl_default_seq = 0;
	g_pinctrl_default_ret = 0;
	g_pinctrl_sleep_ret = 0;
	g_pinctrl_default_delay_us = 0;
	g_usleep_calls = 0;
	g_usleep_last_min = 0;
	g_usleep_last_max = 0;
	g_usleep_first_seq = 0;
	g_hwen_settled = 0;
	g_reg_read_calls = 0;
	memset(g_reg_read_plan, 0, sizeof(g_reg_read_plan));
	g_reg_read_plan_len = 0;
	g_reg_read_val = 0;
	g_reg_read_fallback_ret = 0;
	g_reg_read_last_addr = -1;
	g_reg_write_calls = 0;
	memset(g_reg_write_plan, 0, sizeof(g_reg_write_plan));
	g_reg_write_plan_len = 0;
	g_reg_write_fallback_ret = 0;
	g_reg_write_last_addr = -1;
	g_reg_write_last_val = -1;
	g_err_log_calls = 0;
	g_last_err_log[0] = '\0';
	g_live_allocs = 0;
	pthread_mutex_unlock(&g_mock_lock);

	memset(fd, 0, sizeof(*fd));
	fd->dev = dev;
	fd->regm = regm;
	fd->pinctrl = pc;
	fd->flash_dev_id[0] = 1;
	fd->flash_dev_id[1] = 2;
	atomic_set(&fd->power_cnt, 0);

	dev->drvdata = fd;
	core->dev = dev;
	core->ops = ops;
	g_test_flash_core = core;
}

static void capture_err_log(const char *fmt, ...)
{
	va_list ap;

	pthread_mutex_lock(&g_mock_lock);
	g_err_log_calls++;
	va_start(ap, fmt);
	vsnprintf(g_last_err_log, sizeof(g_last_err_log), fmt, ap);
	va_end(ap);
	pthread_mutex_unlock(&g_mock_lock);
}

#define XRISP_PR_ERROR(fmt, ...) capture_err_log(fmt, ##__VA_ARGS__)
#define XRISP_PR_INFO(fmt, ...)  do { (void)(fmt); } while (0)
#define XRISP_PR_DEBUG(fmt, ...) do { (void)(fmt); } while (0)

static void usleep_range(unsigned long min, unsigned long max)
{
	pthread_mutex_lock(&g_mock_lock);
	g_event_seq++;
	g_usleep_calls++;
	g_usleep_last_min = (int)min;
	g_usleep_last_max = (int)max;
	if (g_usleep_first_seq == 0)
		g_usleep_first_seq = g_event_seq;
	if (min >= 2000 && max >= min)
		g_hwen_settled = 1;
	pthread_mutex_unlock(&g_mock_lock);
}

static int xrisp_pinctrl_state_set(struct pinctrl *pinctrl, char *name)
{
	int delay_us = 0;
	int ret = 0;

	(void)pinctrl;
	pthread_mutex_lock(&g_mock_lock);
	g_event_seq++;
	if (strcmp(name, "default") == 0) {
		g_pinctrl_default_calls++;
		if (g_pinctrl_default_seq == 0)
			g_pinctrl_default_seq = g_event_seq;
		ret = g_pinctrl_default_ret;
		delay_us = g_pinctrl_default_delay_us;
	} else if (strcmp(name, "sleep") == 0) {
		g_pinctrl_sleep_calls++;
		ret = g_pinctrl_sleep_ret;
		if (ret >= 0)
			g_hwen_settled = 0;
	} else {
		ret = -EINVAL;
	}
	pthread_mutex_unlock(&g_mock_lock);

	if (delay_us > 0) {
		struct timespec ts = { .tv_sec = 0, .tv_nsec = (long)delay_us * 1000L };

		nanosleep(&ts, NULL);
	}
	return ret;
}

static int regmap_read(struct regmap *map, unsigned int reg, unsigned int *val)
{
	int ret;

	(void)map;
	pthread_mutex_lock(&g_mock_lock);
	g_reg_read_last_addr = (int)reg;
	if (g_reg_read_calls < g_reg_read_plan_len)
		ret = g_reg_read_plan[g_reg_read_calls];
	else
		ret = g_reg_read_fallback_ret;
	g_reg_read_calls++;
	if (ret >= 0)
		*val = (unsigned int)g_reg_read_val;
	pthread_mutex_unlock(&g_mock_lock);
	return ret;
}

static int regmap_write(struct regmap *map, unsigned int reg, unsigned int val)
{
	int ret;

	(void)map;
	pthread_mutex_lock(&g_mock_lock);
	g_reg_write_last_addr = (int)reg;
	g_reg_write_last_val = (int)val;
	if (g_reg_write_calls < g_reg_write_plan_len)
		ret = g_reg_write_plan[g_reg_write_calls];
	else
		ret = g_reg_write_fallback_ret;
	g_reg_write_calls++;
	if (ret >= 0)
		g_reg_read_val = (int)val;
	pthread_mutex_unlock(&g_mock_lock);
	return ret;
}

static char *kstrndup(const char *s, size_t max, int gfp)
{
	size_t len = 0;
	char *p;

	(void)gfp;
	if (!s)
		return NULL;
	while (len < max && s[len] != '\0')
		len++;
	p = malloc(len + 1);
	if (!p)
		return NULL;
	memcpy(p, s, len);
	p[len] = '\0';
	pthread_mutex_lock(&g_mock_lock);
	g_live_allocs++;
	pthread_mutex_unlock(&g_mock_lock);
	return p;
}

static void kfree(void *p)
{
	if (!p)
		return;
	pthread_mutex_lock(&g_mock_lock);
	g_live_allocs--;
	pthread_mutex_unlock(&g_mock_lock);
	free(p);
}

static char *strim(char *s)
{
	size_t size;
	char *end;

	size = strlen(s);
	if (!size)
		return s;
	end = s + size - 1;
	while (end >= s && isspace((unsigned char)*end))
		end--;
	*(end + 1) = '\0';
	while (*s && isspace((unsigned char)*s))
		s++;
	return s;
}

static int kstrtoint(const char *s, unsigned int base, int *res)
{
	char *end = NULL;
	long v;

	if (!s || !*s || !res)
		return -EINVAL;
	errno = 0;
	v = strtol(s, &end, (int)base);
	if (errno != 0 || end == s || *end != '\0')
		return -EINVAL;
	if (v < INT32_MIN || v > INT32_MAX)
		return -ERANGE;
	*res = (int)v;
	return 0;
}

/* Extracted real functions from xrisp_flash_sgm37864_dev.c and xrisp_flash_core.c */
#include "flash_dev.inc"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "flash_core.inc"
#pragma GCC diagnostic pop

static struct xrisp_flash_core_ops g_ops = {
	.debug_leds_read = flash_get_enable_reg,
	.debug_leds_power_up = xrisp_flash_power_up,
	.debug_leds_power_down = xrisp_flash_power_down,
	.debug_leds_is_powered = xrisp_flash_is_powered,
	.debug_leds_determ_led_num = xrisp_determ_led_num,
	.debug_leds_get_use_num = xrisp_get_use_led_num,
	.debug_get_leds_torch_enable_num = debug_get_torch_enable_num,
	.debug_leds_torch_enable = debug_torch_enable,
};

struct conc_arg {
	struct device *dev;
	pthread_barrier_t *bar;
	int rc;
	int settled_on_return;
};

static void *conc_power_up_worker(void *p)
{
	struct conc_arg *a = p;

	pthread_barrier_wait(a->bar);
	a->rc = xrisp_flash_power_up(a->dev);
	a->settled_on_return = __atomic_load_n(&g_hwen_settled, __ATOMIC_SEQ_CST);
	return NULL;
}

static void test_power_fsm(void)
{
	struct xrisp_flash_data fd;
	struct regmap regm = { .id = 1 };
	struct pinctrl pc = { .id = 1 };
	struct device dev;
	struct xrisp_flash_core core;
	int rc;

	/* 1. 0->1 waits 2000..3000 us after pinctrl("default"), 1->2 has zero sleep */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	rc = xrisp_flash_power_up(&dev);
	EXPECT_TRUE("T1_pu_0_1", rc == 0 && atomic_read(&fd.power_cnt) == 1 &&
		    g_pinctrl_default_calls == 1 && g_usleep_calls == 1 &&
		    g_usleep_last_min == 2000 && g_usleep_last_max == 3000 &&
		    g_pinctrl_default_seq > 0 && g_usleep_first_seq > g_pinctrl_default_seq &&
		    xrisp_flash_is_powered(&dev),
		    "rc=%d cnt=%d pc=%d sleep=%d(%d,%d) seq=%d/%d pwr=%d",
		    rc, atomic_read(&fd.power_cnt), g_pinctrl_default_calls,
		    g_usleep_calls, g_usleep_last_min, g_usleep_last_max,
		    g_pinctrl_default_seq, g_usleep_first_seq,
		    xrisp_flash_is_powered(&dev));

	rc = xrisp_flash_power_up(&dev);
	EXPECT_TRUE("T1_pu_1_2_no_sleep", rc == 0 && atomic_read(&fd.power_cnt) == 2 &&
		    g_pinctrl_default_calls == 1 && g_usleep_calls == 1,
		    "rc=%d cnt=%d pc=%d sleep=%d",
		    rc, atomic_read(&fd.power_cnt), g_pinctrl_default_calls, g_usleep_calls);

	/* 2. power_down 2->1->0 and idempotent at 0 */
	rc = xrisp_flash_power_down(&dev, false);
	EXPECT_TRUE("T2_pd_2_1", rc == 0 && atomic_read(&fd.power_cnt) == 1 &&
		    g_pinctrl_sleep_calls == 0,
		    "rc=%d cnt=%d sleep_pc=%d", rc, atomic_read(&fd.power_cnt), g_pinctrl_sleep_calls);

	rc = xrisp_flash_power_down(&dev, false);
	EXPECT_TRUE("T2_pd_1_0", rc == 0 && atomic_read(&fd.power_cnt) == 0 &&
		    g_pinctrl_sleep_calls == 1 && !xrisp_flash_is_powered(&dev),
		    "rc=%d cnt=%d sleep_pc=%d", rc, atomic_read(&fd.power_cnt), g_pinctrl_sleep_calls);

	rc = xrisp_flash_power_down(&dev, false);
	rc |= xrisp_flash_power_down(&dev, false);
	EXPECT_TRUE("T2_pd_idempotent_0", rc == 0 && atomic_read(&fd.power_cnt) == 0 &&
		    g_pinctrl_sleep_calls == 1,
		    "rc=%d cnt=%d sleep_pc=%d", rc, atomic_read(&fd.power_cnt), g_pinctrl_sleep_calls);

	/* 3. power_up pinctrl failure rolls back power_cnt with zero sleep */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_pinctrl_default_ret = -EIO;
	rc = xrisp_flash_power_up(&dev);
	EXPECT_TRUE("T3_pu_fail_rollback", rc == -EINVAL && atomic_read(&fd.power_cnt) == 0 &&
		    g_usleep_calls == 0 && !xrisp_flash_is_powered(&dev),
		    "rc=%d cnt=%d sleep=%d", rc, atomic_read(&fd.power_cnt), g_usleep_calls);

	g_pinctrl_default_ret = 0;
	rc = xrisp_flash_power_up(&dev);
	EXPECT_TRUE("T3_pu_retry_after_fail", rc == 0 && atomic_read(&fd.power_cnt) == 1 &&
		    g_usleep_calls == 1,
		    "rc=%d cnt=%d sleep=%d", rc, atomic_read(&fd.power_cnt), g_usleep_calls);

	/* 4. power_down sleep failure preserves power_cnt == 1 */
	g_pinctrl_sleep_ret = -EIO;
	rc = xrisp_flash_power_down(&dev, false);
	EXPECT_TRUE("T4_pd_fail_keeps_cnt", rc == -EINVAL && atomic_read(&fd.power_cnt) == 1,
		    "rc=%d cnt=%d", rc, atomic_read(&fd.power_cnt));

	g_pinctrl_sleep_ret = 0;
	rc = xrisp_flash_power_up(&dev);
	EXPECT_TRUE("T4_re_pu", rc == 0 && atomic_read(&fd.power_cnt) == 2,
		    "rc=%d cnt=%d", rc, atomic_read(&fd.power_cnt));
	rc = xrisp_flash_power_down(&dev, true);
	EXPECT_TRUE("T4_force_pd", rc == 0 && atomic_read(&fd.power_cnt) == 0 &&
		    g_pinctrl_sleep_calls == 2,
		    "rc=%d cnt=%d sleep_pc=%d", rc, atomic_read(&fd.power_cnt), g_pinctrl_sleep_calls);

	/* 5. Concurrent 8-thread power_up waits for HWEN settle before returning */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_pinctrl_default_delay_us = 2000;
	pthread_t th[8];
	struct conc_arg args[8];
	pthread_barrier_t bar;

	pthread_barrier_init(&bar, NULL, 8);
	for (int i = 0; i < 8; i++) {
		args[i].dev = &dev;
		args[i].bar = &bar;
		args[i].rc = -999;
		args[i].settled_on_return = 0;
		pthread_create(&th[i], NULL, conc_power_up_worker, &args[i]);
	}
	for (int i = 0; i < 8; i++)
		pthread_join(th[i], NULL);
	pthread_barrier_destroy(&bar);

	int all_ok = 1;
	int all_settled = 1;

	for (int i = 0; i < 8; i++) {
		if (args[i].rc != 0)
			all_ok = 0;
		if (!args[i].settled_on_return)
			all_settled = 0;
	}
	EXPECT_TRUE("T5_conc_pu_serialized", all_ok && all_settled &&
		    atomic_read(&fd.power_cnt) == 8 &&
		    g_pinctrl_default_calls == 1 && g_usleep_calls == 1,
		    "ok=%d settled=%d cnt=%d pc=%d sleep=%d",
		    all_ok, all_settled, atomic_read(&fd.power_cnt),
		    g_pinctrl_default_calls, g_usleep_calls);
}

static void test_reg_retry(void)
{
	struct xrisp_flash_data fd;
	struct regmap regm = { .id = 1 };
	struct pinctrl pc = { .id = 1 };
	struct device dev;
	struct xrisp_flash_core core;
	int val;
	int rc;

	/* read: 1 transient failure then success */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_reg_read_plan[0] = -EREMOTEIO;
	g_reg_read_plan[1] = 0;
	g_reg_read_plan_len = 2;
	g_reg_read_val = 0x0B;
	val = 0x55;
	rc = flash_reg_read(&dev, 0x01, &val);
	EXPECT_TRUE("T6_read_retry_1", rc == 0 && val == 0x0B &&
		    g_reg_read_last_addr == 0x01 &&
		    g_reg_read_calls == 2 && g_usleep_calls == 1 &&
		    g_usleep_last_min == 1000 && g_usleep_last_max == 1500 &&
		    g_err_log_calls == 0,
		    "rc=%d val=0x%x calls=%d sleep=%d(%d,%d) errs=%d",
		    rc, val, g_reg_read_calls, g_usleep_calls,
		    g_usleep_last_min, g_usleep_last_max, g_err_log_calls);

	/* read: 2 transient failures then success */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_reg_read_plan[0] = -ENXIO;
	g_reg_read_plan[1] = -EAGAIN;
	g_reg_read_plan[2] = 0;
	g_reg_read_plan_len = 3;
	g_reg_read_val = 0x09;
	val = 0;
	rc = flash_reg_read(&dev, 0x01, &val);
	EXPECT_TRUE("T6_read_retry_2", rc == 0 && val == 0x09 &&
		    g_reg_read_calls == 3 && g_usleep_calls == 2 &&
		    g_err_log_calls == 0,
		    "rc=%d val=0x%x calls=%d sleep=%d errs=%d",
		    rc, val, g_reg_read_calls, g_usleep_calls, g_err_log_calls);

	/* read: 3 transient failures exhausted (no 3rd sleep, exact log) */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_reg_read_fallback_ret = -ETIMEDOUT;
	val = 0x5A;
	rc = flash_reg_read(&dev, 0x01, &val);
	EXPECT_TRUE("T6_read_exhaust_3", rc == -EINVAL && val == 0x5A &&
		    g_reg_read_calls == 3 && g_usleep_calls == 2 &&
		    g_err_log_calls == 1 &&
		    strstr(g_last_err_log, "0x1") != NULL &&
		    strstr(g_last_err_log, "3 attempt") != NULL &&
		    strstr(g_last_err_log, "-110") != NULL,
		    "rc=%d val=0x%x calls=%d sleep=%d log=[%s]",
		    rc, val, g_reg_read_calls, g_usleep_calls, g_last_err_log);

	/* read: non-transient error fails immediately without retry */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_reg_read_fallback_ret = -EPERM;
	val = 0x5A;
	rc = flash_reg_read(&dev, 0x01, &val);
	EXPECT_TRUE("T6_read_non_transient", rc == -EINVAL && val == 0x5A &&
		    g_reg_read_calls == 1 && g_usleep_calls == 0 &&
		    g_err_log_calls == 1 &&
		    strstr(g_last_err_log, "1 attempt") != NULL &&
		    strstr(g_last_err_log, "-1") != NULL,
		    "rc=%d calls=%d sleep=%d log=[%s]",
		    rc, g_reg_read_calls, g_usleep_calls, g_last_err_log);

	/* write: 1 transient failure then success */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_reg_write_plan[0] = -EIO;
	g_reg_write_plan[1] = 0;
	g_reg_write_plan_len = 2;
	rc = flash_reg_write(&dev, 0x05, 0x33);
	EXPECT_TRUE("T7_write_retry_1", rc == 0 && g_reg_write_calls == 2 &&
		    g_usleep_calls == 1 && g_usleep_last_min == 1000 &&
		    g_usleep_last_max == 1500 && g_reg_write_last_val == 0x33,
		    "rc=%d calls=%d sleep=%d val=0x%x",
		    rc, g_reg_write_calls, g_usleep_calls, g_reg_write_last_val);

	/* write: 2 transient failures then success */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_reg_write_plan[0] = -EBUSY;
	g_reg_write_plan[1] = -EREMOTEIO;
	g_reg_write_plan[2] = 0;
	g_reg_write_plan_len = 3;
	rc = flash_reg_write(&dev, 0x05, 0x44);
	EXPECT_TRUE("T7_write_retry_2", rc == 0 && g_reg_write_calls == 3 &&
		    g_usleep_calls == 2 && g_reg_write_last_val == 0x44,
		    "rc=%d calls=%d sleep=%d", rc, g_reg_write_calls, g_usleep_calls);

	/* write: 3 failures exhausted */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_reg_write_fallback_ret = -EREMOTEIO;
	rc = flash_reg_write(&dev, 0x05, 0x44);
	EXPECT_TRUE("T7_write_exhaust_3", rc == -EINVAL &&
		    g_reg_write_calls == 3 && g_usleep_calls == 2 &&
		    g_err_log_calls == 1 &&
		    strstr(g_last_err_log, "0x5") != NULL &&
		    strstr(g_last_err_log, "3 attempt") != NULL &&
		    strstr(g_last_err_log, "-121") != NULL,
		    "rc=%d calls=%d sleep=%d log=[%s]",
		    rc, g_reg_write_calls, g_usleep_calls, g_last_err_log);

	/* write: non-transient error fails immediately */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	g_reg_write_fallback_ret = -ENOMEM;
	rc = flash_reg_write(&dev, 0x05, 0x44);
	EXPECT_TRUE("T7_write_non_transient", rc == -EINVAL &&
		    g_reg_write_calls == 1 && g_usleep_calls == 0 &&
		    g_err_log_calls == 1 &&
		    strstr(g_last_err_log, "-12") != NULL,
		    "rc=%d calls=%d sleep=%d log=[%s]",
		    rc, g_reg_write_calls, g_usleep_calls, g_last_err_log);

	/* NULL regm guard */
	reset_mocks(&fd, NULL, &pc, &dev, &core, &g_ops);
	rc = flash_reg_read(&dev, 0x01, &val);
	EXPECT_TRUE("T7_null_regm_read", rc == -EINVAL, "rc=%d", rc);
	rc = flash_reg_write(&dev, 0x01, 0);
	EXPECT_TRUE("T7_null_regm_write", rc == -EINVAL, "rc=%d", rc);
}

static void test_torch_state_machine_and_sysfs(void)
{
	struct xrisp_flash_data fd;
	struct regmap regm = { .id = 1 };
	struct pinctrl pc = { .id = 1 };
	struct device dev;
	struct xrisp_flash_core core;
	struct xrisp_flash_core_ops ops_no_pwr = g_ops;
	ssize_t sret;
	int rc;

	/* debug_torch_enable direct mode transitions */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	rc = debug_torch_enable(&dev, 0x0C);
	EXPECT_TRUE("T8_direct_flash_no_en", rc == 0 && g_reg_write_last_val == 0x00,
		    "rc=%d val=0x%x", rc, g_reg_write_last_val);

	rc = debug_torch_enable(&dev, 0x0D);
	EXPECT_TRUE("T8_direct_flash_to_torch_l1", rc == 0 && g_reg_write_last_val == 0x09,
		    "rc=%d val=0x%x", rc, g_reg_write_last_val);

	rc = debug_torch_enable(&dev, 0x0F);
	EXPECT_TRUE("T8_direct_flash_to_torch_both", rc == 0 && g_reg_write_last_val == 0x0B,
		    "rc=%d val=0x%x", rc, g_reg_write_last_val);

	rc = debug_torch_enable(&dev, 0x02);
	EXPECT_TRUE("T8_direct_torch_l2", rc == 0 && g_reg_write_last_val == 0x0A,
		    "rc=%d val=0x%x", rc, g_reg_write_last_val);

	/* store_torch_enable powered transitions */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	atomic_set(&fd.power_cnt, 1);
	g_reg_read_val = 0x0B;
	sret = store_torch_enable(NULL, NULL, "1 0 2 0\n", 8);
	EXPECT_TRUE("T9_off_writes_0x00", sret == 8 && g_reg_write_last_addr == 0x01 &&
		    g_reg_write_last_val == 0x00 && g_live_allocs == 0,
		    "ret=%zd val=0x%x live=%d", sret, g_reg_write_last_val, g_live_allocs);

	g_reg_read_val = 0x0D;
	sret = store_torch_enable(NULL, NULL, "1 1\n", 4);
	EXPECT_TRUE("T9_flash_to_torch_l1", sret == 4 && g_reg_write_last_val == 0x09 &&
		    g_live_allocs == 0,
		    "ret=%zd val=0x%x live=%d", sret, g_reg_write_last_val, g_live_allocs);

	g_reg_read_val = 0x0F;
	sret = store_torch_enable(NULL, NULL, "1 1 2 1\n", 8);
	EXPECT_TRUE("T9_flash_to_torch_both", sret == 8 && g_reg_write_last_val == 0x0B &&
		    g_live_allocs == 0,
		    "ret=%zd val=0x%x live=%d", sret, g_reg_write_last_val, g_live_allocs);

	g_reg_read_val = 0x0B;
	sret = store_torch_enable(NULL, NULL, "1 0\n", 4);
	EXPECT_TRUE("T9_single_off_keeps_l2", sret == 4 && g_reg_write_last_val == 0x0A &&
		    g_live_allocs == 0,
		    "ret=%zd val=0x%x live=%d", sret, g_reg_write_last_val, g_live_allocs);

	/* store_torch_enable unpowered all-off is idempotent */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	atomic_set(&fd.power_cnt, 0);
	g_reg_read_fallback_ret = -EREMOTEIO;
	sret = store_torch_enable(NULL, NULL, "1 0 2 0\n", 8);
	EXPECT_TRUE("T10_unpwr_all_off_double", sret == 8 && g_reg_write_calls == 0 &&
		    g_live_allocs == 0,
		    "ret=%zd wcalls=%d live=%d", sret, g_reg_write_calls, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "1 0\n", 4);
	EXPECT_TRUE("T10_unpwr_off_l1", sret == 4 && g_reg_write_calls == 0 &&
		    g_live_allocs == 0,
		    "ret=%zd wcalls=%d live=%d", sret, g_reg_write_calls, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "2 0\n", 4);
	EXPECT_TRUE("T10_unpwr_off_l2", sret == 4 && g_reg_write_calls == 0 &&
		    g_live_allocs == 0,
		    "ret=%zd wcalls=%d live=%d", sret, g_reg_write_calls, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "1 1 2 0\n", 8);
	EXPECT_TRUE("T10_unpwr_mixed_on_fails", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "1 0 2 1\n", 8);
	EXPECT_TRUE("T10_unpwr_mixed_on2_fails", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "1 0 9 0\n", 8);
	EXPECT_TRUE("T10_unpwr_bad_id_fails", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	/* store_torch_enable powered read failure still returns -EINVAL */
	atomic_set(&fd.power_cnt, 1);
	sret = store_torch_enable(NULL, NULL, "1 0 2 0\n", 8);
	EXPECT_TRUE("T11_pwr_read_fail_einval", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	/* NULL debug_leds_is_powered fails closed */
	atomic_set(&fd.power_cnt, 0);
	ops_no_pwr.debug_leds_is_powered = NULL;
	core.ops = &ops_no_pwr;
	sret = store_torch_enable(NULL, NULL, "1 0 2 0\n", 8);
	EXPECT_TRUE("T11_null_ispwr_fail_closed", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	/* Invalid inputs zero leak check */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	atomic_set(&fd.power_cnt, 1);
	g_reg_read_val = 0x08;
	sret = store_torch_enable(NULL, NULL, "1 0 2\n", 6);
	EXPECT_TRUE("T12_id3_no_leak", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "1 -1\n", 5);
	EXPECT_TRUE("T12_neg_single_no_leak", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "1 -1 2 0\n", 9);
	EXPECT_TRUE("T12_neg_double1_no_leak", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "1 0 2 -1\n", 9);
	EXPECT_TRUE("T12_neg_double2_no_leak", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "1\n", 2);
	EXPECT_TRUE("T12_id1_no_leak", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	sret = store_torch_enable(NULL, NULL, "abc def\n", 8);
	EXPECT_TRUE("T12_bad_int_no_leak", sret == -EINVAL && g_live_allocs == 0,
		    "ret=%zd live=%d", sret, g_live_allocs);

	/* Double LED with only LED2 populated preserves val */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	fd.flash_dev_id[0] = 0;
	fd.flash_dev_id[1] = 2;
	atomic_set(&fd.power_cnt, 1);
	g_reg_read_val = 0x0A;
	sret = store_torch_enable(NULL, NULL, "1 0 2 1\n", 8);
	EXPECT_TRUE("T12_only_led2_preserves_val", sret == 8 && g_reg_write_last_val == 0x0A &&
		    g_live_allocs == 0,
		    "ret=%zd val=0x%x live=%d", sret, g_reg_write_last_val, g_live_allocs);

	/* Standard double-LED off still succeeds with only LED2 populated */
	atomic_set(&fd.power_cnt, 0);
	g_reg_read_fallback_ret = -EREMOTEIO;
	g_reg_write_calls = 0;
	sret = store_torch_enable(NULL, NULL, "1 0 2 0\n", 8);
	EXPECT_TRUE("T12_only_led2_unpwr_double_off_ok", sret == 8 && g_reg_write_calls == 0 &&
		    g_live_allocs == 0,
		    "ret=%zd wcalls=%d live=%d", sret, g_reg_write_calls, g_live_allocs);
}

static void test_torch_validation_negative(void)
{
	struct xrisp_flash_data fd;
	struct regmap regm = { .id = 1 };
	struct pinctrl pc = { .id = 1 };
	struct device dev;
	struct xrisp_flash_core core;
	const char *bad_cmds[] = {
		"3 0\n",
		"2 0 1 0\n",
		"1 0 1 0\n",
		"2 0 2 0\n",
		"1 0 2 0 999\n",
	};
	size_t n_bad = sizeof(bad_cmds) / sizeof(bad_cmds[0]);
	ssize_t sret;

	/* Only LED2 populated (flash_dev_id = {0, 2}): "1 0\n" rejected unpowered & powered */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	fd.flash_dev_id[0] = 0;
	fd.flash_dev_id[1] = 2;
	atomic_set(&fd.power_cnt, 0);
	g_reg_read_fallback_ret = -EREMOTEIO;
	sret = store_torch_enable(NULL, NULL, "1 0\n", 4);
	EXPECT_TRUE("T13_only_led2_unpwr_cmd_l1_off", sret == -EINVAL &&
		    g_reg_read_calls == 0 && g_reg_write_calls == 0 && g_live_allocs == 0,
		    "ret=%zd r=%d w=%d live=%d", sret, g_reg_read_calls, g_reg_write_calls, g_live_allocs);

	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	fd.flash_dev_id[0] = 0;
	fd.flash_dev_id[1] = 2;
	atomic_set(&fd.power_cnt, 1);
	g_reg_read_val = 0x0A;
	sret = store_torch_enable(NULL, NULL, "1 0\n", 4);
	EXPECT_TRUE("T13_only_led2_pwr_cmd_l1_off_no_clobber", sret == -EINVAL &&
		    g_reg_read_calls == 0 && g_reg_write_calls == 0 &&
		    g_reg_read_val == 0x0A && g_live_allocs == 0,
		    "ret=%zd r=%d w=%d reg=0x%x live=%d",
		    sret, g_reg_read_calls, g_reg_write_calls, g_reg_read_val, g_live_allocs);

	/* Only LED1 populated (flash_dev_id = {1, 0}): "2 0\n" rejected unpowered & powered */
	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	fd.flash_dev_id[0] = 1;
	fd.flash_dev_id[1] = 0;
	atomic_set(&fd.power_cnt, 0);
	g_reg_read_fallback_ret = -EREMOTEIO;
	sret = store_torch_enable(NULL, NULL, "2 0\n", 4);
	EXPECT_TRUE("T13_only_led1_unpwr_cmd_l2_off", sret == -EINVAL &&
		    g_reg_read_calls == 0 && g_reg_write_calls == 0 && g_live_allocs == 0,
		    "ret=%zd r=%d w=%d live=%d", sret, g_reg_read_calls, g_reg_write_calls, g_live_allocs);

	reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
	fd.flash_dev_id[0] = 1;
	fd.flash_dev_id[1] = 0;
	atomic_set(&fd.power_cnt, 1);
	g_reg_read_val = 0x09;
	sret = store_torch_enable(NULL, NULL, "2 0\n", 4);
	EXPECT_TRUE("T13_only_led1_pwr_cmd_l2_off_no_clobber", sret == -EINVAL &&
		    g_reg_read_calls == 0 && g_reg_write_calls == 0 &&
		    g_reg_read_val == 0x09 && g_live_allocs == 0,
		    "ret=%zd r=%d w=%d reg=0x%x live=%d",
		    sret, g_reg_read_calls, g_reg_write_calls, g_reg_read_val, g_live_allocs);

	/* Both LEDs populated: invalid/reordered/duplicate/overlong inputs rejected */
	for (size_t i = 0; i < n_bad; i++) {
		size_t len = strlen(bad_cmds[i]);

		reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
		atomic_set(&fd.power_cnt, 0);
		g_reg_read_fallback_ret = -EREMOTEIO;
		sret = store_torch_enable(NULL, NULL, bad_cmds[i], len);
		EXPECT_TRUE("T14_unpwr_bad_cmd", sret == -EINVAL &&
			    g_reg_read_calls == 0 && g_reg_write_calls == 0 && g_live_allocs == 0,
			    "cmd=[%s] ret=%zd r=%d w=%d live=%d",
			    bad_cmds[i], sret, g_reg_read_calls, g_reg_write_calls, g_live_allocs);

		reset_mocks(&fd, &regm, &pc, &dev, &core, &g_ops);
		atomic_set(&fd.power_cnt, 1);
		g_reg_read_val = 0x0A;
		sret = store_torch_enable(NULL, NULL, bad_cmds[i], len);
		EXPECT_TRUE("T14_pwr_bad_cmd_no_clobber", sret == -EINVAL &&
			    g_reg_read_calls == 0 && g_reg_write_calls == 0 &&
			    g_reg_read_val == 0x0A && g_live_allocs == 0,
			    "cmd=[%s] ret=%zd r=%d w=%d reg=0x%x live=%d",
			    bad_cmds[i], sret, g_reg_read_calls, g_reg_write_calls,
			    g_reg_read_val, g_live_allocs);
	}
}

int main(void)
{
	test_power_fsm();
	test_reg_retry();
	test_torch_state_machine_and_sysfs();
	test_torch_validation_negative();

	if (g_failures > 0) {
		fprintf(stderr, "RESULT=FAIL failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("RESULT=PASS failures=0\n");
	return 0;
}
