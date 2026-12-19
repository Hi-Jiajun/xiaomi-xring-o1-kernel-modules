// SPDX-License-Identifier: GPL-2.0-only
/*
 * Verbatim real-source 3-mode host unit tests for R8-r6 Group A (CRST/Power):
 *   1. TEST_MOD_BQ   - bq27z561 shutdown fence (pre/post delay, lock order, TSan)
 *   2. TEST_MOD_SC   - sc8581 shutdown I2C fence (ADC -> fence -> nlpm, TSan)
 *   3. TEST_MOD_XRSE - xrse alloc_pages_exact / free_pages_exact & rollback
 *   4. TEST_MOD_GIC  - gic_routing store_cpu_class LIFO lock order (TSan)
 *   5. TEST_MOD_FIRQ - xr_firq firq_dev_init local channel_num cache & bounds
 *
 * Compiled in 3 modes (Normal, ASan+UBSan+LSan, TSan) by
 * tests/host/run_fix_r8_r6_crst_power_tests.py.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
typedef unsigned int gfp_t;

#ifndef noinline
#define noinline __attribute__((noinline))
#endif
#ifndef __maybe_unused
#define __maybe_unused __attribute__((unused))
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

static _Atomic int g_failures = 0;
static _Atomic int g_checks = 0;

#define CHECK(cond, fmt, ...) do { \
	atomic_fetch_add(&g_checks, 1); \
	if (!(cond)) { \
		atomic_fetch_add(&g_failures, 1); \
		fprintf(stderr, "[FAIL] %s:%d: " fmt "\n", __func__, __LINE__, ##__VA_ARGS__); \
	} \
} while (0)

#define REQUIRE(cond, fmt, ...) do { \
	bool _req_ok = !!(cond); \
	CHECK(_req_ok, fmt, ##__VA_ARGS__); \
	if (!_req_ok) { \
		fflush(stderr); \
		_Exit(42); \
	} \
} while (0)

/* ========================================================================= */
/* 1. bq27z561                                                               */
/* ========================================================================= */
#ifdef TEST_MOD_BQ

typedef _Atomic int atomic_t;
static inline void atomic_set(atomic_t *v, int i) { atomic_store_explicit(v, i, memory_order_release); }
static inline int atomic_read(const atomic_t *v) { return atomic_load_explicit(v, memory_order_acquire); }

struct mutex {
	pthread_mutex_t m;
	int rank;
	const char *name;
	_Atomic int init_done;
};

static __thread int tls_held_ranks[8];
static __thread int tls_held_depth = 0;

static void bq_mutex_init_ranked(struct mutex *lk, int rank, const char *name)
{
	pthread_mutexattr_t attr;
	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
	REQUIRE(pthread_mutex_init(&lk->m, &attr) == 0, "mutex_init %s", name);
	pthread_mutexattr_destroy(&attr);
	lk->rank = rank;
	lk->name = name;
	atomic_store(&lk->init_done, 1);
}

static void mutex_lock(struct mutex *lk)
{
	REQUIRE(atomic_load(&lk->init_done) == 1, "lock before init");
	if (tls_held_depth > 0) {
		int prev = tls_held_ranks[tls_held_depth - 1];
		REQUIRE(prev < lk->rank, "lock order/self-deadlock violation: prev=%d cur=%d (%s)",
			prev, lk->rank, lk->name);
	}
	int rc = pthread_mutex_lock(&lk->m);
	REQUIRE(rc == 0, "pthread_mutex_lock(%s) rc=%d", lk->name, rc);
	REQUIRE(tls_held_depth < 8, "lock depth overflow");
	tls_held_ranks[tls_held_depth++] = lk->rank;
}

static void mutex_unlock(struct mutex *lk)
{
	REQUIRE(tls_held_depth > 0 && tls_held_ranks[tls_held_depth - 1] == lk->rank,
		"non-LIFO unlock %s (depth=%d)", lk->name, tls_held_depth);
	tls_held_depth--;
	int rc = pthread_mutex_unlock(&lk->m);
	REQUIRE(rc == 0, "pthread_mutex_unlock(%s) rc=%d", lk->name, rc);
}

static bool tls_holds_rank(int rank)
{
	for (int i = 0; i < tls_held_depth; i++) {
		if (tls_held_ranks[i] == rank)
			return true;
	}
	return false;
}

struct ratelimit_state {
	int burst;
	_Atomic int count;
};
#define DEFAULT_RATELIMIT_INTERVAL 5
#define DEFAULT_RATELIMIT_BURST 3
#define DEFINE_RATELIMIT_STATE(name, interval, burst_val) \
	struct ratelimit_state name = { .burst = (burst_val), .count = 0 }

static _Atomic int g_rl_suppressed = 0;
static int __ratelimit(struct ratelimit_state *rs)
{
	int prev = atomic_fetch_add(&rs->count, 1);
	if (prev < rs->burst)
		return 1;
	atomic_fetch_add(&g_rl_suppressed, 1);
	return 0;
}

static _Atomic int g_log_pre_blocked = 0;
static _Atomic int g_log_post_blocked = 0;
static _Atomic int g_log_total = 0;

static void mock_mca_log(const char *fmt, ...)
{
	atomic_fetch_add(&g_log_total, 1);
	if (strstr(fmt, "batt_auth blocked by shutdown after delay"))
		atomic_fetch_add(&g_log_post_blocked, 1);
	else if (strstr(fmt, "batt_auth blocked by shutdown"))
		atomic_fetch_add(&g_log_pre_blocked, 1);
}
#define mca_log_err(fmt, ...) mock_mca_log(fmt, ##__VA_ARGS__)
#define mca_log_info(fmt, ...) mock_mca_log(fmt, ##__VA_ARGS__)

#define fg_log_err_ratelimited(fmt, ...) do { \
	static DEFINE_RATELIMIT_STATE(_rs, DEFAULT_RATELIMIT_INTERVAL, \
				      DEFAULT_RATELIMIT_BURST); \
	if (__ratelimit(&_rs)) \
		mca_log_err(fmt, ##__VA_ARGS__); \
} while (0)

#define BATTERY_DIGEST_LEN 32
#define BATTERY_RANDOM_LEN 64
#define FG_MAC_HEADER_LEN 2
#define FG_MAC_DATA_MAX_LEN 32
#define FG_MAC_TRAILER_LEN 2
#define FG_MAC_FRAME_LEN (FG_MAC_HEADER_LEN + FG_MAC_DATA_MAX_LEN + FG_MAC_TRAILER_LEN)
#define FG_MAC_CMD_UI_SOH 0x007B
#define FG_MAC_CMD_CLEAR_COUNT_DATA 0x1054
#define BYTES_TO_U16(bytes) ((u16)((bytes)[0] | ((bytes)[1] << 8)))

enum {
	BQ_FG_REG_ALT_MAC = 0,
	BQ_FG_REG_MAC_DATA = 1,
	BQ_FG_REG_MAC_CHKSUM = 2,
	BQ_FG_REG_MAC_DATA_LEN = 3,
	NUM_REGS = 4,
};

struct device { int dummy; };
struct i2c_adapter { int dummy; };
struct i2c_client {
	struct device dev;
	struct i2c_adapter *adapter;
	void *drvdata;
};
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))
static inline struct i2c_client *to_i2c_client(struct device *d)
{
	return d ? container_of(d, struct i2c_client, dev) : NULL;
}
static inline void *i2c_get_clientdata(const struct i2c_client *c) { return c->drvdata; }

struct bq_fg_chip {
	struct device *dev;
	struct i2c_client *client;
	struct mutex i2c_rw_lock;
	struct mutex data_lock;
	atomic_t digest_in_process;
	u8 regs[NUM_REGS];
	u8 digest[BATTERY_DIGEST_LEN];
	bool shutdown_mode;
};

static _Atomic int g_i2c_calls = 0;
static _Atomic int g_i2c_write_block_calls = 0;
static _Atomic int g_i2c_read_block_calls = 0;
static _Atomic int g_i2c_active = 0;
static _Atomic int g_shutdown_completed = 0;
static _Atomic int g_i2c_after_shutdown = 0;
static _Atomic int g_i2c_concurrent_err = 0;
static _Atomic int g_fail_next_write = 0;
static u16 g_last_mac_cmd = 0;

static void record_i2c_enter(void)
{
	if (atomic_load_explicit(&g_shutdown_completed, memory_order_acquire))
		atomic_fetch_add(&g_i2c_after_shutdown, 1);
	int act = atomic_fetch_add(&g_i2c_active, 1) + 1;
	if (act != 1)
		atomic_fetch_add(&g_i2c_concurrent_err, 1);
	atomic_fetch_add(&g_i2c_calls, 1);
}
static void record_i2c_exit(void) { atomic_fetch_sub(&g_i2c_active, 1); }

static int __fg_write_byte(struct i2c_client *c, u8 reg, u8 val)
{
	(void)c; (void)reg; (void)val;
	record_i2c_enter();
	record_i2c_exit();
	return 0;
}
static int __fg_read_byte(struct i2c_client *c, u8 reg, u8 *val)
{
	(void)c; (void)reg;
	record_i2c_enter();
	*val = 0x5A;
	record_i2c_exit();
	return 0;
}
static int __fg_read_word(struct i2c_client *c, u8 reg, u16 *val)
{
	(void)c; (void)reg;
	record_i2c_enter();
	*val = 0x1234;
	record_i2c_exit();
	return 0;
}
static int __fg_write_word(struct i2c_client *c, u8 reg, u16 val)
{
	(void)c; (void)reg; (void)val;
	record_i2c_enter();
	record_i2c_exit();
	return 0;
}
static int __fg_write_block(struct i2c_client *c, u8 reg, u8 *buf, u8 len)
{
	(void)c; (void)reg;
	record_i2c_enter();
	atomic_fetch_add(&g_i2c_write_block_calls, 1);
	if (len >= 2)
		g_last_mac_cmd = (u16)(buf[0] | (buf[1] << 8));
	int rc = atomic_exchange(&g_fail_next_write, 0) ? -EIO : 1;
	record_i2c_exit();
	return rc;
}
static int __fg_read_block(struct i2c_client *c, u8 reg, u8 *buf, u8 len)
{
	(void)c; (void)reg;
	record_i2c_enter();
	atomic_fetch_add(&g_i2c_read_block_calls, 1);
	if (len == 36) {
		memset(buf, 0, 36);
		buf[0] = (u8)(g_last_mac_cmd & 0xFF);
		buf[1] = (u8)(g_last_mac_cmd >> 8);
		buf[2] = 0xAB;
		buf[3] = 0xCD;
		u16 sum = buf[0] + buf[1] + buf[2] + buf[3];
		buf[34] = (u8)(0xFF - (sum & 0xFF));
		buf[35] = 6;
	} else {
		memset(buf, 0x33, len);
	}
	record_i2c_exit();
	return 2;
}
static int i2c_smbus_read_i2c_block_data(struct i2c_client *c, u8 reg, unsigned short len, u8 *buf)
{
	(void)c; (void)reg;
	record_i2c_enter();
	memset(buf, 0x77, len);
	record_i2c_exit();
	return (int)len;
}
static void usleep_range(unsigned long a, unsigned long b) { (void)a; (void)b; }

static _Atomic(void (*)(unsigned int)) g_msleep_hook = NULL;
static void msleep(unsigned int ms)
{
	void (*fn)(unsigned int) = atomic_load_explicit(&g_msleep_hook, memory_order_acquire);
	if (fn)
		fn(ms);
}

static size_t strscpy(char *dst, const char *src, size_t size)
{
	size_t n = strlen(src);
	if (n >= size)
		n = size - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
	return n;
}
static int StringToHex(char *str, unsigned char *out, int *outlen)
{
	(void)str;
	memset(out, 0x11, 32);
	if (outlen)
		*outlen = 32;
	return 32;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wpointer-sign"
#pragma clang diagnostic ignored "-Wunused-parameter"
#include "bq_extracted.inc"
#pragma clang diagnostic pop

struct mid_delay_ctx {
	struct i2c_client *client;
	pthread_t tid;
	int started;
};
static struct mid_delay_ctx g_md_ctx;

static void *mid_delay_shutdown_thread(void *arg)
{
	struct i2c_client *client = (struct i2c_client *)arg;
	bq_fg_shutdown(client);
	atomic_store_explicit(&g_shutdown_completed, 1, memory_order_release);
	return NULL;
}

static void hook_trigger_shutdown_during_msleep(unsigned int ms)
{
	if (ms != 400)
		return;
	/* During msleep(400), i2c_rw_lock (rank 2) MUST be unlocked! */
	CHECK(!tls_holds_rank(2), "i2c_rw_lock still held across msleep(400)");
	REQUIRE(pthread_create(&g_md_ctx.tid, NULL, mid_delay_shutdown_thread, g_md_ctx.client) == 0,
		"pthread_create mid_delay");
	REQUIRE(pthread_join(g_md_ctx.tid, NULL) == 0, "pthread_join mid_delay");
	g_md_ctx.started = 1;
}

struct stress_ctx {
	struct bq_fg_chip *bq;
	int id;
};
static _Atomic int g_stress_go = 0;

static void *bq_stress_worker(void *arg)
{
	struct stress_ctx *sc = (struct stress_ctx *)arg;
	u8 b = 0, buf[32] = {0};
	u16 w = 0;
	u8 rand_num[32] = {0};

	while (!atomic_load_explicit(&g_stress_go, memory_order_acquire))
		sched_yield();

	for (int i = 0; i < 400; i++) {
		int rc = 0;
		switch ((i + sc->id) % 5) {
		case 0: rc = fg_read_byte(sc->bq, 0x06, &b); break;
		case 1: rc = fg_write_byte(sc->bq, 0x00, 0x01); break;
		case 2: rc = fg_mac_read_block(sc->bq, 0x0055, buf, 2); break;
		case 3: rc = fg_mac_write_block(sc->bq, 0x003E, buf, 2); break;
		case 4: rc = fg_sha256_auth(sc->bq, rand_num, 32); break;
		}
		if (rc < 0)
			CHECK(rc == -ESHUTDOWN, "unexpected err %d", rc);
		if (i % 50 == 0)
			(void)fg_read_word(sc->bq, 0x08, &w);
		CHECK(tls_held_depth == 0, "leaked lock in worker");
	}
	return NULL;
}

int main(void)
{
	struct i2c_adapter adap = {0};
	struct i2c_client client = { .adapter = &adap };
	struct bq_fg_chip bq;
	memset(&bq, 0, sizeof(bq));
	bq.dev = &client.dev;
	bq.client = &client;
	bq.regs[BQ_FG_REG_ALT_MAC] = 0x3E;
	bq.regs[BQ_FG_REG_MAC_DATA] = 0x40;
	bq.regs[BQ_FG_REG_MAC_CHKSUM] = 0x60;
	bq.regs[BQ_FG_REG_MAC_DATA_LEN] = 0x61;
	bq_mutex_init_ranked(&bq.data_lock, 1, "data_lock");
	bq_mutex_init_ranked(&bq.i2c_rw_lock, 2, "i2c_rw_lock");
	client.drvdata = &bq;

	/* Null safety */
	bq_fg_shutdown(NULL);
	struct i2c_client empty = {0};
	bq_fg_shutdown(&empty);
	CHECK(!bq.shutdown_mode, "shutdown_mode unaffected by null");

	/* Pre-shutdown normal calls */
	u8 bv = 0, buf[32] = {0};
	u16 wv = 0;
	CHECK(fg_write_byte(&bq, 0x00, 0x01) == 0, "write_byte");
	CHECK(fg_read_byte(&bq, 0x06, &bv) == 0 && bv == 0x5A, "read_byte");
	CHECK(fg_read_word(&bq, 0x08, &wv) == 0 && wv == 0x1234, "read_word");
	CHECK(fg_write_word(&bq, 0x00, 0x0001) == 0, "write_word");
	CHECK(fg_write_block(&bq, 0x3E, buf, 2) == 1, "write_block");
	CHECK(fg_read_block(&bq, 0x40, buf, 4) == 2, "read_block");
	CHECK(fg_mac_read_block(&bq, 0x0055, buf, 2) == 0 && buf[0] == 0xAB, "mac_read");
	CHECK(fg_mac_read_block_strict(&bq, 0x0055, buf, 2) == 0 && buf[1] == 0xCD, "mac_read_strict");
	CHECK(fg_mac_write_block(&bq, 0x003E, buf, 2) >= 0, "mac_write");
	mutex_lock(&bq.i2c_rw_lock);
	CHECK(fg_read_i2c_block_data(&bq, 0x06, 16, buf) == 16, "read_i2c_block");
	mutex_unlock(&bq.i2c_rw_lock);
	u8 rand_hex[65];
	memset(rand_hex, 'A', 64);
	rand_hex[64] = '\0';
	CHECK(set_verify_digest(&bq, rand_hex) == 0, "set_verify_digest ok");
	CHECK(atomic_read(&bq.digest_in_process) == 0, "digest_in_process cleared");
	CHECK(tls_held_depth == 0, "no leaked locks");

	/* Mid-delay shutdown: separate pthread sets shutdown_mode during msleep(400) */
	atomic_store(&g_i2c_write_block_calls, 0);
	atomic_store(&g_i2c_read_block_calls, 0);
	atomic_store(&g_shutdown_completed, 0);
	atomic_store(&g_i2c_after_shutdown, 0);
	g_md_ctx.client = &client;
	g_md_ctx.started = 0;
	atomic_store_explicit(&g_msleep_hook, hook_trigger_shutdown_during_msleep, memory_order_release);
	int md_rc = set_verify_digest(&bq, rand_hex);
	atomic_store_explicit(&g_msleep_hook, NULL, memory_order_release);
	CHECK(g_md_ctx.started == 1, "mid_delay shutdown ran");
	CHECK(md_rc == -ESHUTDOWN, "mid_delay expected -ESHUTDOWN got %d", md_rc);
	CHECK(atomic_load(&g_i2c_write_block_calls) == 1, "1 pre-delay write");
	CHECK(atomic_load(&g_i2c_read_block_calls) == 0, "0 post-delay reads");
	CHECK(atomic_load(&g_i2c_after_shutdown) == 0, "0 i2c after shutdown");
	CHECK(atomic_load(&g_log_post_blocked) == 1, "logged after delay block");
	CHECK(atomic_read(&bq.digest_in_process) == 0, "digest_in_process cleared after delay block");
	CHECK(tls_held_depth == 0, "no leaked locks after delay block");

	/* Post-shutdown: all helpers return -ESHUTDOWN with 0 I2C */
	int before = atomic_load(&g_i2c_calls);
	CHECK(fg_write_byte(&bq, 0x00, 0x01) == -ESHUTDOWN, "post write_byte");
	CHECK(fg_read_byte(&bq, 0x06, &bv) == -ESHUTDOWN, "post read_byte");
	CHECK(fg_read_word(&bq, 0x08, &wv) == -ESHUTDOWN, "post read_word");
	CHECK(fg_write_word(&bq, 0x00, 0x0001) == -ESHUTDOWN, "post write_word");
	CHECK(fg_write_block(&bq, 0x3E, buf, 2) == -ESHUTDOWN, "post write_block");
	CHECK(fg_read_block(&bq, 0x40, buf, 4) == -ESHUTDOWN, "post read_block");
	CHECK(fg_mac_read_block(&bq, 0x0055, buf, 2) == -ESHUTDOWN, "post mac_read");
	CHECK(fg_mac_read_block_strict(&bq, 0x0055, buf, 2) == -ESHUTDOWN, "post mac_read_strict");
	CHECK(fg_mac_write_block(&bq, 0x003E, buf, 2) == -ESHUTDOWN, "post mac_write");
	mutex_lock(&bq.i2c_rw_lock);
	CHECK(fg_read_i2c_block_data(&bq, 0x06, 16, buf) == -ESHUTDOWN, "post read_i2c_block");
	mutex_unlock(&bq.i2c_rw_lock);
	for (int k = 0; k < 10; k++) {
		CHECK(set_verify_digest(&bq, rand_hex) == -ESHUTDOWN, "post digest %d", k);
	}
	CHECK(atomic_load(&g_i2c_calls) == before, "0 i2c calls post shutdown");
	CHECK(atomic_load(&g_log_pre_blocked) == DEFAULT_RATELIMIT_BURST,
	      "ratelimited pre-delay log got %d", atomic_load(&g_log_pre_blocked));
	CHECK(atomic_load(&g_rl_suppressed) == 10 - DEFAULT_RATELIMIT_BURST, "ratelimit suppressed");
	CHECK(tls_held_depth == 0, "no leaked locks post shutdown");

	/* Multi-threaded TSan stress */
	bq.shutdown_mode = false;
	atomic_store(&g_shutdown_completed, 0);
	atomic_store(&g_i2c_after_shutdown, 0);
	atomic_store(&g_i2c_concurrent_err, 0);
	atomic_store(&g_stress_go, 0);
	pthread_t wt[4];
	struct stress_ctx sctx[4];
	for (int t = 0; t < 4; t++) {
		sctx[t].bq = &bq;
		sctx[t].id = t;
		REQUIRE(pthread_create(&wt[t], NULL, bq_stress_worker, &sctx[t]) == 0, "spawn");
	}
	atomic_store_explicit(&g_stress_go, 1, memory_order_release);
	struct timespec ts = { .tv_sec = 0, .tv_nsec = 200000 };
	nanosleep(&ts, NULL);
	bq_fg_shutdown(&client);
	atomic_store_explicit(&g_shutdown_completed, 1, memory_order_release);
	for (int t = 0; t < 4; t++)
		pthread_join(wt[t], NULL);
	CHECK(atomic_load(&g_i2c_after_shutdown) == 0, "stress: 0 i2c after shutdown");
	CHECK(atomic_load(&g_i2c_concurrent_err) == 0, "stress: 0 concurrent i2c");

	printf("TEST_MOD_BQ checks=%d failures=%d\n",
	       atomic_load(&g_checks), atomic_load(&g_failures));
	return atomic_load(&g_failures) == 0 ? 0 : 1;
}

/* ========================================================================= */
/* 2. sc8581                                                                 */
/* ========================================================================= */
#elif defined(TEST_MOD_SC)

struct mutex {
	pthread_mutex_t m;
	_Atomic int init_done;
};
static __thread int tls_sc_depth = 0;
static void mutex_init(struct mutex *lk)
{
	pthread_mutexattr_t attr;
	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
	REQUIRE(pthread_mutex_init(&lk->m, &attr) == 0, "mutex_init");
	pthread_mutexattr_destroy(&attr);
	atomic_store(&lk->init_done, 1);
}
static void mutex_lock(struct mutex *lk)
{
	REQUIRE(atomic_load(&lk->init_done) == 1, "lock before init");
	REQUIRE(tls_sc_depth == 0, "recursive lock");
	REQUIRE(pthread_mutex_lock(&lk->m) == 0, "lock");
	tls_sc_depth++;
}
static void mutex_unlock(struct mutex *lk)
{
	REQUIRE(tls_sc_depth == 1, "unbalanced unlock");
	tls_sc_depth--;
	REQUIRE(pthread_mutex_unlock(&lk->m) == 0, "unlock");
}

#define mca_log_err(fmt, ...) ((void)0)
#define mca_log_info(fmt, ...) ((void)0)

struct work_struct { int dummy; };
struct delayed_work { struct work_struct work; };
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))

struct i2c_client { void *drvdata; };
static inline void *i2c_get_clientdata(const struct i2c_client *c) { return c->drvdata; }

struct sc8581_device {
	struct i2c_client *client;
	char log_tag[8];
	struct delayed_work irq_handle_work;
	int nlpm_gpio;
	bool i2c_is_working;
	bool shutdown;
	struct mutex i2c_rw_lock;
};

#define SC8581_REG_10 0x10
#define SC8581_REG_15 0x15
#define SC8581_VOUT_OK_REV_STAT_MASK 0x01
#define SC8581_VOUT_OK_CHG_STAT_MASK 0x02
#define SC8581_VOUT_INSERT_STAT_MASK 0x04
#define SC8581_VBUS_PRESENT_STAT_MASK 0x08
#define SC8581_VWPC_INSERT_STAT_MASK 0x10
#define SC8581_VUSB_INSERT_STAT_MASK 0x20
enum {
	VOUT_OK_REV_STAT, VOUT_OK_CHG_STAT, VOUT_INSERT_STAT,
	VBUS_PRESENT_STAT, VWPC_PRESENT_STAT, VUSB_PRESENT_STAT,
};
#define MCA_EVENT_TYPE_CP_INFO 1
#define MCA_EVENT_CP_VUSB_INSERT 2
#define MCA_EVENT_CP_VUSB_OUT 3

static struct sc8581_device *g_active_bq = NULL;
static _Atomic int g_i2c_calls = 0;
static _Atomic int g_i2c_active = 0;
static _Atomic int g_i2c_max_active = 0;
static _Atomic int g_nlpm_pulled_low = 0;
static _Atomic int g_i2c_after_nlpm = 0;
static _Atomic int g_nlpm_saw_shutdown = 0;
static _Atomic int g_adc_disable_calls = 0;
static _Atomic int g_adc_saw_shutdown = 0;
static _Atomic int g_adc_fail = 0;
static _Atomic int g_event_count = 0;
static _Atomic int g_dump_count = 0;
static _Atomic int g_order_seq = 0;
static _Atomic int g_adc_seq = 0;
static _Atomic int g_nlpm_seq = 0;

static void sc_i2c_enter(void)
{
	if (atomic_load_explicit(&g_nlpm_pulled_low, memory_order_acquire))
		atomic_fetch_add(&g_i2c_after_nlpm, 1);
	int act = atomic_fetch_add(&g_i2c_active, 1) + 1;
	int cur = atomic_load(&g_i2c_max_active);
	while (act > cur && !atomic_compare_exchange_weak(&g_i2c_max_active, &cur, act))
		;
	atomic_fetch_add(&g_i2c_calls, 1);
}
static void sc_i2c_exit(void) { atomic_fetch_sub(&g_i2c_active, 1); }

static s32 i2c_smbus_read_word_data(struct i2c_client *c, u8 reg)
{ (void)c; (void)reg; sc_i2c_enter(); sc_i2c_exit(); return 0x2211; }
static s32 i2c_smbus_read_byte_data(struct i2c_client *c, u8 reg)
{ (void)c; (void)reg; sc_i2c_enter(); sc_i2c_exit(); return 0x20; }
static s32 i2c_smbus_write_byte_data(struct i2c_client *c, u8 reg, u8 val)
{ (void)c; (void)reg; (void)val; sc_i2c_enter(); sc_i2c_exit(); return 0; }
static int i2c_smbus_read_i2c_block_data(struct i2c_client *c, u8 reg, u16 len, u8 *buf)
{ (void)c; (void)reg; sc_i2c_enter(); memset(buf, 0x42, len); sc_i2c_exit(); return (int)len; }

static int cp_update_bits(struct i2c_client *client, u8 reg, u8 mask, u8 val);

static int cp_enable_adc(struct sc8581_device *bq, bool enable)
{
	(void)enable;
	atomic_fetch_add(&g_adc_disable_calls, 1);
	atomic_store(&g_adc_seq, atomic_fetch_add(&g_order_seq, 1) + 1);
	mutex_lock(&bq->i2c_rw_lock);
	atomic_store(&g_adc_saw_shutdown, bq->shutdown ? 1 : 0);
	mutex_unlock(&bq->i2c_rw_lock);
	if (atomic_load(&g_adc_fail))
		return -EIO;
	return cp_update_bits(bq->client, SC8581_REG_15, 0x80, 0x00);
}

static int gpio_direction_output(int gpio, int val)
{
	CHECK(gpio == 42 && val == 0, "unexpected nlpm gpio=%d val=%d", gpio, val);
	mutex_lock(&g_active_bq->i2c_rw_lock);
	atomic_store(&g_nlpm_saw_shutdown, g_active_bq->shutdown ? 1 : 0);
	CHECK(atomic_load(&g_i2c_active) == 0, "active i2c when nlpm pulled low");
	atomic_store_explicit(&g_nlpm_pulled_low, 1, memory_order_release);
	mutex_unlock(&g_active_bq->i2c_rw_lock);
	atomic_store(&g_nlpm_seq, atomic_fetch_add(&g_order_seq, 1) + 1);
	return 0;
}

static void mca_event_block_notify(int type, int evt, void *data)
{
	(void)type; (void)evt; (void)data;
	atomic_fetch_add(&g_event_count, 1);
}
static int sc8581_dump_important_regs(struct sc8581_device *bq, void *val)
{
	(void)bq; (void)val;
	atomic_fetch_add(&g_dump_count, 1);
	return 0;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#include "sc_extracted.inc"
#pragma clang diagnostic pop

struct sc_worker_arg {
	struct sc8581_device *bq;
	int id;
};
static _Atomic int g_sc_go = 0;

static void *sc_stress_worker(void *arg)
{
	struct sc_worker_arg *wa = (struct sc_worker_arg *)arg;
	u8 b = 0, buf[16] = {0};
	u16 w = 0;

	while (!atomic_load_explicit(&g_sc_go, memory_order_acquire))
		sched_yield();

	for (int i = 0; i < 600; i++) {
		int rc = 0;
		switch ((i + wa->id) % 5) {
		case 0: rc = cp_read_byte(wa->bq->client, 0x10, &b); break;
		case 1: rc = cp_write_byte(wa->bq->client, 0x15, 0x00); break;
		case 2: rc = cp_read_word(wa->bq->client, 0x17, &w); break;
		case 3: rc = cp_read_i2c_block_data(wa->bq->client, 0x00, 16, buf); break;
		case 4: rc = cp_update_bits(wa->bq->client, 0x15, 0x80, 0x00); break;
		}
		if (rc < 0)
			CHECK(rc == -ESHUTDOWN, "unexpected err %d", rc);
		CHECK(tls_sc_depth == 0, "leaked lock");
	}
	return NULL;
}

static void *sc_irq_worker(void *arg)
{
	struct sc8581_device *bq = (struct sc8581_device *)arg;
	while (!atomic_load_explicit(&g_sc_go, memory_order_acquire))
		sched_yield();
	for (int i = 0; i < 200; i++) {
		sc8581_irq_handler(&bq->irq_handle_work.work);
		CHECK(tls_sc_depth == 0, "leaked lock in irq_handler");
	}
	return NULL;
}

int main(void)
{
	struct i2c_client client = {0};
	struct sc8581_device bq;
	memset(&bq, 0, sizeof(bq));
	bq.client = &client;
	strcpy(bq.log_tag, "[0]");
	bq.nlpm_gpio = 42;
	bq.i2c_is_working = true;
	bq.shutdown = false;
	mutex_init(&bq.i2c_rw_lock);
	client.drvdata = &bq;
	g_active_bq = &bq;

	/* Null guards */
	u8 bv = 0, buf[16] = {0};
	u16 wv = 0;
	struct i2c_client nodata = { .drvdata = NULL };
	CHECK(cp_read_byte(NULL, 0, &bv) == -EINVAL, "null client read_byte");
	CHECK(cp_read_byte(&client, 0, NULL) == -EINVAL, "null val read_byte");
	CHECK(cp_write_byte(NULL, 0, 0) == -EINVAL, "null client write_byte");
	CHECK(cp_read_word(NULL, 0, &wv) == -EINVAL, "null client read_word");
	CHECK(cp_read_word(&client, 0, NULL) == -EINVAL, "null val read_word");
	CHECK(cp_read_i2c_block_data(NULL, 0, 4, buf) == -EINVAL, "null client block");
	CHECK(cp_read_byte(&nodata, 0, &bv) == -ENODEV, "nodata read_byte");
	CHECK(cp_write_byte(&nodata, 0, 0) == -ENODEV, "nodata write_byte");
	CHECK(cp_read_word(&nodata, 0, &wv) == -ENODEV, "nodata read_word");
	CHECK(cp_read_i2c_block_data(&nodata, 0, 4, buf) == -ENODEV, "nodata block");
#ifndef NEG_MUTATION
	sc8581_shutdown(NULL);
	sc8581_shutdown(&nodata);
#endif

	/* Pre-shutdown normal */
	CHECK(cp_read_byte(&client, 0x10, &bv) == 0 && bv == 0x20, "read_byte ok");
	CHECK(cp_write_byte(&client, 0x15, 0x01) == 0, "write_byte ok");
	CHECK(cp_read_word(&client, 0x17, &wv) == 0 && wv == 0x2211, "read_word ok");
	CHECK(cp_read_i2c_block_data(&client, 0x00, 16, buf) == 16, "block ok");
	CHECK(cp_update_bits(&client, 0x15, 0x01, 0x01) == 0, "update_bits ok");
	CHECK(tls_sc_depth == 0, "no leaked lock");

	/* Shutdown ordering: ADC disable (shutdown==false) -> shutdown=true -> nlpm low */
	sc8581_shutdown(&client);
	CHECK(atomic_load(&g_adc_disable_calls) == 1, "adc disabled once");
	CHECK(atomic_load(&g_adc_saw_shutdown) == 0, "adc disabled before fence");
	CHECK(atomic_load(&g_nlpm_pulled_low) == 1, "nlpm pulled low");
	CHECK(atomic_load(&g_nlpm_saw_shutdown) == 1, "fence latched before nlpm low");
	CHECK(atomic_load(&g_adc_seq) < atomic_load(&g_nlpm_seq), "adc before nlpm");

	/* Post-shutdown all blocked */
	int before = atomic_load(&g_i2c_calls);
	int ev_before = atomic_load(&g_event_count);
	int dp_before = atomic_load(&g_dump_count);
	CHECK(cp_read_byte(&client, 0x10, &bv) == -ESHUTDOWN, "post read_byte");
	CHECK(cp_write_byte(&client, 0x15, 0x01) == -ESHUTDOWN, "post write_byte");
	CHECK(cp_read_word(&client, 0x17, &wv) == -ESHUTDOWN, "post read_word");
	CHECK(cp_read_i2c_block_data(&client, 0x00, 16, buf) == -ESHUTDOWN, "post block");
	CHECK(cp_update_bits(&client, 0x15, 0x01, 0x01) == -ESHUTDOWN, "post update_bits");
	sc8581_irq_handler(&bq.irq_handle_work.work);
	CHECK(atomic_load(&g_i2c_calls) == before, "0 i2c post shutdown");
	CHECK(atomic_load(&g_event_count) == ev_before, "0 spurious events post shutdown");
	CHECK(atomic_load(&g_dump_count) == dp_before, "0 dump calls post shutdown");

	/* Shutdown still latches fence even when cp_enable_adc fails */
	bq.shutdown = false;
	atomic_store(&g_nlpm_pulled_low, 0);
	atomic_store(&g_nlpm_saw_shutdown, 0);
	atomic_store(&g_adc_fail, 1);
	sc8581_shutdown(&client);
	atomic_store(&g_adc_fail, 0);
	CHECK(bq.shutdown && atomic_load(&g_nlpm_saw_shutdown) == 1, "fence set on adc fail");

	/* Concurrency stress (5 I2C workers + 1 irq_handler worker + shutdown) */
	bq.shutdown = false;
	atomic_store(&g_nlpm_pulled_low, 0);
	atomic_store(&g_i2c_after_nlpm, 0);
	atomic_store(&g_i2c_max_active, 0);
	atomic_store(&g_sc_go, 0);
	pthread_t wt[5], irqt;
	struct sc_worker_arg wa[5];
	for (int t = 0; t < 5; t++) {
		wa[t].bq = &bq;
		wa[t].id = t;
		REQUIRE(pthread_create(&wt[t], NULL, sc_stress_worker, &wa[t]) == 0, "spawn");
	}
	REQUIRE(pthread_create(&irqt, NULL, sc_irq_worker, &bq) == 0, "spawn irq");
	atomic_store_explicit(&g_sc_go, 1, memory_order_release);
	struct timespec ts = { .tv_sec = 0, .tv_nsec = 150000 };
	nanosleep(&ts, NULL);
	sc8581_shutdown(&client);
	for (int t = 0; t < 5; t++)
		pthread_join(wt[t], NULL);
	pthread_join(irqt, NULL);
	CHECK(atomic_load(&g_i2c_max_active) <= 1, "i2c serialized max=%d", atomic_load(&g_i2c_max_active));
	CHECK(atomic_load(&g_i2c_after_nlpm) == 0, "0 i2c after nlpm low");

	printf("TEST_MOD_SC checks=%d failures=%d\n",
	       atomic_load(&g_checks), atomic_load(&g_failures));
	return atomic_load(&g_failures) == 0 ? 0 : 1;
}

/* ========================================================================= */
/* 3. xrse                                                                   */
/* ========================================================================= */
#elif defined(TEST_MOD_XRSE)

#define PAGE_SIZE ((size_t)4096)
#define PAGE_ALIGN(x) (((x) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))
#define GFP_KERNEL 0x1U
#define __GFP_ZERO 0x100U
#define ADDR_NUM 2
#define TEE_NUM_PARAMS 4
#define TEE_ERROR_TARGET_DEAD 0xFFFF3024U
#define TEE_SHM_DMA_BUF 0x2U
#define TEE_SHM_KERNEL_MAPPED 0x40U

#define MAX_ERRNO 4095
static inline void *ERR_PTR(long error) { return (void *)error; }
static inline bool IS_ERR(const void *ptr)
{ return (unsigned long)ptr >= (unsigned long)-MAX_ERRNO; }
static inline bool IS_ERR_OR_NULL(const void *ptr) { return !ptr || IS_ERR(ptr); }

#define xrse_err(fmt, ...) ((void)0)

struct tee_context { int id; };
struct tee_shm { int id; unsigned long addr; size_t size; };
struct sb_addr_info { u64 addr; u64 size; u32 in_ddr; u32 pad; };
struct tee_ioctl_invoke_arg { u32 func; u32 session; u32 num_params; u32 ret; u32 ret_origin; };
struct tee_param { int dummy; };
struct secboot_verify_ca_private { struct tee_context *ctx; u32 session; };
static struct secboot_verify_ca_private g_sbver_prv;
static struct tee_context g_ctx = { .id = 1 };
static struct tee_shm g_shm_slot = { .id = 7 };

struct alloc_rec { void *ptr; size_t size; };
static struct alloc_rec g_live[64];
static int g_live_cnt = 0;
static int g_exact_alloc_calls = 0;
static int g_exact_free_calls = 0;
static int g_kzalloc_calls = 0;
static int g_kfree_calls = 0;
static int g_shm_reg_calls = 0;
static int g_shm_free_calls = 0;
static int g_shm_live = 0;
static int g_fail_alloc = 0;
static void *g_shm_reg_override = NULL;
static int g_use_shm_override = 0;
static int g_invoke_mode = 0; /* 0=ok, 1=dead-then-ok, 2=dead-then-reinit-fail */
static int g_invoke_calls = 0;
static int g_reinit_fail = 0;
static size_t g_last_alloc_size = 0;
static gfp_t g_last_alloc_flags = 0;

static __maybe_unused void *kzalloc(size_t s, gfp_t f)
{
	(void)s; (void)f;
	g_kzalloc_calls++;
	return NULL;
}
static __maybe_unused void kfree(const void *p)
{
	(void)p;
	g_kfree_calls++;
}

static void *alloc_pages_exact(size_t size, gfp_t flags)
{
	g_exact_alloc_calls++;
	g_last_alloc_size = size;
	g_last_alloc_flags = flags;
	if (g_fail_alloc)
		return NULL;
	REQUIRE(size > 0 && (size % PAGE_SIZE) == 0, "unaligned/zero exact alloc %zu", size);
	void *p = NULL;
	REQUIRE(posix_memalign(&p, PAGE_SIZE, size) == 0 && p != NULL, "posix_memalign");
	memset(p, (flags & __GFP_ZERO) ? 0x00 : 0xA5, size);
	REQUIRE(g_live_cnt < 64, "live table full");
	g_live[g_live_cnt++] = (struct alloc_rec){ .ptr = p, .size = size };
	return p;
}

static void free_pages_exact(void *virt, size_t size)
{
	g_exact_free_calls++;
	if (!virt)
		return;
	int found = -1;
	for (int i = 0; i < g_live_cnt; i++) {
		if (g_live[i].ptr == virt) {
			found = i;
			break;
		}
	}
	REQUIRE(found >= 0, "free_pages_exact unknown ptr %p", virt);
	REQUIRE(g_live[found].size == size, "size mismatch alloc=%zu free=%zu", g_live[found].size, size);
	free(virt);
	g_live[found] = g_live[--g_live_cnt];
}

static struct tee_shm *tee_shm_register(struct tee_context *ctx, unsigned long addr, size_t len, u32 flags)
{
	(void)ctx; (void)flags;
	g_shm_reg_calls++;
	CHECK((addr % PAGE_SIZE) == 0, "tee_shm_register addr not page-aligned");
	if (g_use_shm_override)
		return (struct tee_shm *)g_shm_reg_override;
	g_shm_slot.addr = addr;
	g_shm_slot.size = len;
	g_shm_live++;
	return &g_shm_slot;
}
static void tee_shm_free(struct tee_shm *shm)
{
	g_shm_free_calls++;
	REQUIRE(shm == &g_shm_slot && g_shm_live > 0, "invalid tee_shm_free");
	g_shm_live--;
}
static int memcpy_s(void *dst, size_t dmax, const void *src, size_t count)
{
	REQUIRE(count <= dmax, "memcpy_s overflow");
	memcpy(dst, src, count);
	return 0;
}
static void secboot_set_invoke_arg(struct tee_ioctl_invoke_arg *a, u8 cmd)
{ memset(a, 0, sizeof(*a)); a->func = cmd; a->num_params = TEE_NUM_PARAMS; }
static void secboot_pack_params(struct tee_param *p, struct tee_shm *s, u32 sz, u32 i, u32 si)
{ (void)p; (void)s; (void)sz; (void)i; (void)si; }
static void finish_private_data(void) { g_sbver_prv.ctx = NULL; }
static int initialize_private_data(void)
{
	if (g_reinit_fail)
		return -ENODEV;
	g_sbver_prv.ctx = &g_ctx;
	return 0;
}
static int tee_client_invoke_func(struct tee_context *ctx, struct tee_ioctl_invoke_arg *a, struct tee_param *p)
{
	(void)ctx; (void)p;
	g_invoke_calls++;
	if (g_invoke_mode >= 1 && g_invoke_calls == 1) {
		a->ret = TEE_ERROR_TARGET_DEAD;
		return 0;
	}
	a->ret = 0;
	return 0;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#include "xrse_extracted.inc"
#pragma clang diagnostic pop

int main(void)
{
	g_sbver_prv.ctx = &g_ctx;

	/* Zero and overflow guards */
	CHECK(alloc_pages_exact_zeroed(0, GFP_KERNEL) == NULL, "size=0");
	CHECK(alloc_pages_exact_zeroed(SIZE_MAX, GFP_KERNEL) == NULL, "SIZE_MAX");
	CHECK(alloc_pages_exact_zeroed(SIZE_MAX - 1, GFP_KERNEL) == NULL, "SIZE_MAX-1");
	CHECK(alloc_pages_exact_zeroed(SIZE_MAX - PAGE_SIZE + 2, GFP_KERNEL) == NULL, "overflow boundary");
	CHECK(g_exact_alloc_calls == 0, "0 alloc calls on invalid sizes");

	/* Valid sizes: page-aligned, __GFP_ZERO, symmetric free */
	const size_t sizes[] = { 1, 32, 48, 4096, 4097, 8192 };
	for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
		u8 *p = (u8 *)alloc_pages_exact_zeroed(sizes[i], GFP_KERNEL);
		REQUIRE(p != NULL, "alloc size=%zu", sizes[i]);
		CHECK(((uintptr_t)p % PAGE_SIZE) == 0, "aligned size=%zu", sizes[i]);
		CHECK(g_last_alloc_size == PAGE_ALIGN(sizes[i]), "exact aligned size=%zu", sizes[i]);
		CHECK((g_last_alloc_flags & __GFP_ZERO) != 0, "__GFP_ZERO set");
		bool all_zero = true;
		for (size_t k = 0; k < PAGE_ALIGN(sizes[i]); k++) {
			if (p[k] != 0) { all_zero = false; break; }
		}
		CHECK(all_zero, "buffer zeroed size=%zu", sizes[i]);
		free_pages_exact_align(p, sizes[i]);
	}
	CHECK(g_live_cnt == 0, "all freed");

	/* free_pages_exact_align no-ops on invalid args */
	int fc_before = g_exact_free_calls;
	u8 dummy = 0;
	free_pages_exact_align(NULL, 4096);
	free_pages_exact_align(&dummy, 0);
	free_pages_exact_align(&dummy, SIZE_MAX);
	CHECK(g_exact_free_calls == fc_before, "free no-op on invalid args");

	/* secboot_alloc_shared_mem error paths */
	u8 *buf = (u8 *)&dummy;
	struct tee_shm *shm = (struct tee_shm *)&dummy;
	CHECK(secboot_alloc_shared_mem(NULL, 32, NULL, &shm) == -EINVAL, "null pbuf");
	CHECK(secboot_alloc_shared_mem(NULL, 32, &buf, NULL) == -EINVAL, "null pshm");
	CHECK(secboot_alloc_shared_mem(NULL, 0, &buf, &shm) == -EINVAL, "zero size");

	g_fail_alloc = 1;
	CHECK(secboot_alloc_shared_mem(NULL, 32, &buf, &shm) == -ENOMEM, "oom");
	CHECK(buf == NULL && shm == NULL, "oom clears outputs");
	g_fail_alloc = 0;

	g_use_shm_override = 1;
	g_shm_reg_override = ERR_PTR(-EIO);
	CHECK(secboot_alloc_shared_mem(NULL, 64, &buf, &shm) == -EINVAL, "reg err_ptr");
	CHECK(buf == NULL && shm == NULL && g_live_cnt == 0, "reg err_ptr rollback");

	g_shm_reg_override = NULL;
	CHECK(secboot_alloc_shared_mem(NULL, 64, &buf, &shm) == -EINVAL, "reg null");
	CHECK(buf == NULL && shm == NULL && g_live_cnt == 0, "reg null rollback");
	g_use_shm_override = 0;

	/* Success + retry + retry-init-fail through xrse_secboot_verify_core */
	struct sb_addr_info src = { .addr = 0x1000, .size = 0x200, .in_ddr = 1 };
	struct sb_addr_info dst = { .addr = 0x2000, .size = 0x200, .in_ddr = 1 };
	g_invoke_mode = 0; g_invoke_calls = 0; g_reinit_fail = 0;
	CHECK(xrse_secboot_verify_core(1, 2, 0, &src, &dst) == 0, "core ok");
	CHECK(g_live_cnt == 0 && g_shm_live == 0, "core ok balanced");

	g_invoke_mode = 1; g_invoke_calls = 0; g_reinit_fail = 0;
	CHECK(xrse_secboot_verify_core(1, 2, 0, &src, &dst) == 0 && g_invoke_calls == 2, "core retry ok");
	CHECK(g_live_cnt == 0 && g_shm_live == 0, "core retry ok balanced");

	g_invoke_mode = 2; g_invoke_calls = 0; g_reinit_fail = 1;
	CHECK(xrse_secboot_verify_core(1, 2, 0, &src, &dst) == -ENODEV, "core retry reinit fail");
	CHECK(g_live_cnt == 0 && g_shm_live == 0, "core retry fail balanced");

	CHECK(g_kzalloc_calls == 0 && g_kfree_calls == 0, "zero slab calls");
	CHECK(g_shm_reg_calls == 5 && g_shm_free_calls == 3,
	      "shm reg=%d free=%d", g_shm_reg_calls, g_shm_free_calls);
	printf("TEST_MOD_XRSE checks=%d failures=%d\n",
	       atomic_load(&g_checks), atomic_load(&g_failures));
	return atomic_load(&g_failures) == 0 ? 0 : 1;
}

/* ========================================================================= */
/* 4. gic_routing                                                            */
/* ========================================================================= */
#elif defined(TEST_MOD_GIC)

#define TAG "gic_routing: "
#define pr_err(fmt, ...) ((void)0)
struct kobject { int d; };
struct kobj_attribute { int d; };
typedef struct { unsigned long bits[1]; } cpumask_t;
#define CPU_BITS_NONE { 0UL }
static unsigned long *cpumask_bits(const cpumask_t *m) { return (unsigned long *)m->bits; }
static void cpumask_set_cpu(unsigned int cpu, cpumask_t *m) { m->bits[0] |= (1UL << cpu); }
static bool cpumask_intersects(const cpumask_t *a, const cpumask_t *b) { return (a->bits[0] & b->bits[0]) != 0; }
static void cpumask_copy(cpumask_t *d, const cpumask_t *s) { d->bits[0] = s->bits[0]; }
static void cpumask_and(cpumask_t *d, const cpumask_t *a, const cpumask_t *b) { d->bits[0] = a->bits[0] & b->bits[0]; }
static void cpumask_andnot(cpumask_t *d, const cpumask_t *a, const cpumask_t *b) { d->bits[0] = a->bits[0] & ~b->bits[0]; }
#define for_each_possible_cpu(cpu) for ((cpu) = 0; (cpu) < 8; (cpu)++)

static cpumask_t g_possible = { { 0xFFUL } };
static cpumask_t g_online = { { 0x0FUL } };
#define cpu_possible_mask (&g_possible)
#define cpu_online_mask (&g_online)

static struct {
	cpumask_t gic_routing_class0_cpus;
	cpumask_t gic_routing_class1_cpus;
	cpumask_t class0_active_cpus;
} gic_routing_data;

typedef pthread_mutex_t spinlock_t;
static spinlock_t gic_class_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_rwlock_t g_cpu_hotplug_lock = PTHREAD_RWLOCK_INITIALIZER;

static __thread int tls_spin_held = 0;
static __thread int tls_cpus_held = 0;
static __thread int tls_ev_cnt = 0;
static __thread int tls_evs[16]; /* 1=cpus_lock 2=spin_lock 3=spin_unlock 4=cpus_unlock */

static void cpus_read_lock(void)
{
	REQUIRE(tls_spin_held == 0, "sleeping cpus_read_lock while holding spinlock!");
	REQUIRE(pthread_rwlock_rdlock(&g_cpu_hotplug_lock) == 0, "rdlock");
	tls_cpus_held++;
	if (tls_ev_cnt < 16) tls_evs[tls_ev_cnt++] = 1;
}
static void cpus_read_unlock(void)
{
	REQUIRE(tls_spin_held == 0, "non-LIFO cpus_read_unlock while holding spinlock!");
	REQUIRE(tls_cpus_held == 1, "unbalanced cpus_read_unlock");
	tls_cpus_held--;
	if (tls_ev_cnt < 16) tls_evs[tls_ev_cnt++] = 4;
	REQUIRE(pthread_rwlock_unlock(&g_cpu_hotplug_lock) == 0, "rwunlock");
}
#define spin_lock_irqsave(lk, flags) do { \
	(flags) = 0; \
	REQUIRE(pthread_mutex_lock(lk) == 0, "spin_lock"); \
	tls_spin_held++; \
	if (tls_ev_cnt < 16) tls_evs[tls_ev_cnt++] = 2; \
} while (0)
#define spin_unlock_irqrestore(lk, flags) do { \
	(void)(flags); \
	REQUIRE(tls_spin_held == 1, "unbalanced spin_unlock"); \
	tls_spin_held--; \
	if (tls_ev_cnt < 16) tls_evs[tls_ev_cnt++] = 3; \
	REQUIRE(pthread_mutex_unlock(lk) == 0, "spin_unlock"); \
} while (0)

static int kstrtouint(const char *s, unsigned int base, unsigned int *res)
{
	char *end = NULL;
	unsigned long v = strtoul(s, &end, (int)base);
	if (end == s || v > UINT_MAX)
		return -EINVAL;
	*res = (unsigned int)v;
	return 0;
}
static unsigned int g_last_updated_mask = 0;
static void gic_update_cpu_class(unsigned int mask) { g_last_updated_mask = mask; }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#include "gic_extracted.inc"
#pragma clang diagnostic pop

static _Atomic int g_gic_go = 0;
static void *gic_store_thread(void *arg)
{
	(void)arg;
	while (!atomic_load_explicit(&g_gic_go, memory_order_acquire))
		sched_yield();
	for (int i = 0; i < 400; i++) {
		tls_ev_cnt = 0;
		const char *s = (i & 1) ? "0x03" : "0x30";
		CHECK(store_cpu_class(NULL, NULL, s, 4) == 4, "store ok");
		CHECK(tls_ev_cnt == 4 && tls_evs[0] == 1 && tls_evs[1] == 2 &&
		      tls_evs[2] == 3 && tls_evs[3] == 4, "LIFO order");
	}
	return NULL;
}
static void *gic_hotplug_thread(void *arg)
{
	(void)arg;
	while (!atomic_load_explicit(&g_gic_go, memory_order_acquire))
		sched_yield();
	for (int i = 0; i < 400; i++) {
		pthread_rwlock_wrlock(&g_cpu_hotplug_lock);
		pthread_mutex_lock(&gic_class_lock);
		g_online.bits[0] = (i & 1) ? 0x0FUL : 0x03UL;
		pthread_mutex_unlock(&gic_class_lock);
		pthread_rwlock_unlock(&g_cpu_hotplug_lock);
	}
	return NULL;
}

int main(void)
{
	tls_ev_cnt = 0;
	CHECK(store_cpu_class(NULL, NULL, "0x1ff", 5) == -EINVAL, "mask > possible rejected");
	CHECK(tls_ev_cnt == 0, "0 locks on invalid input");

	tls_ev_cnt = 0;
	CHECK(store_cpu_class(NULL, NULL, "0x03", 4) == 4, "online mask ok");
	CHECK(tls_ev_cnt == 4 && tls_evs[0] == 1 && tls_evs[1] == 2 &&
	      tls_evs[2] == 3 && tls_evs[3] == 4, "exact LIFO");
	CHECK(g_last_updated_mask == 0x03, "updated online mask");
	CHECK(gic_routing_data.class0_active_cpus.bits[0] == 0x03, "active=0x03");

	tls_ev_cnt = 0;
	CHECK(store_cpu_class(NULL, NULL, "0x30", 4) == 4, "offline mask fallback ok");
	CHECK(g_last_updated_mask == (unsigned int)(~0x30U & 0xFFU), "inverted fallback mask");
	CHECK(gic_routing_data.class0_active_cpus.bits[0] == 0x0F, "active=class1&online");

	pthread_t t1, t2;
	REQUIRE(pthread_create(&t1, NULL, gic_store_thread, NULL) == 0, "spawn store");
	REQUIRE(pthread_create(&t2, NULL, gic_hotplug_thread, NULL) == 0, "spawn hp");
	atomic_store_explicit(&g_gic_go, 1, memory_order_release);
	pthread_join(t1, NULL);
	pthread_join(t2, NULL);

	printf("TEST_MOD_GIC checks=%d failures=%d\n",
	       atomic_load(&g_checks), atomic_load(&g_failures));
	return atomic_load(&g_failures) == 0 ? 0 : 1;
}

/* ========================================================================= */
/* 5. xr_firq                                                                */
/* ========================================================================= */
#elif defined(TEST_MOD_FIRQ)

#define FIRQ_MAX_CHANNELS 16
#define GFP_KERNEL 0
#define pr_err(fmt, ...) ((void)0)
struct work_struct { int d; };
#define INIT_WORK(w, fn) do { (w)->d = 1; (void)(fn); } while (0)
static void firq_recv_message_worker(struct work_struct *w) { (void)w; }
typedef int irqreturn_t;
static irqreturn_t firq_recv_data_isr(int irq, void *devid) { (void)irq; (void)devid; return 1; }
struct device { int d; };
struct platform_device { struct device dev; };
typedef void (*firq_recv_callback_t)(u32, u32);
struct firq_dev_s {
	int channel;
	int irq;
	u32 data_length;
	u32 data_addr;
	firq_recv_callback_t recv_callback;
	struct work_struct work;
};
struct firq_dev_chan {
	int channel_num;
	struct firq_dev_s *devs;
};
static struct firq_dev_chan *g_firq_dev_chans;
#define smp_store_release(p, v) do { *(p) = (v); } while (0)

static int g_alloc_calls = 0;
static size_t g_alloc_n = 0;
static void *g_last_alloc = NULL;
static int g_fail_irq_at = -1;
static int g_mutate_ch_at = -1;
static int g_mutate_ch_val = 999;
static int g_req_cnt = 0;
static int g_free_cnt = 0;

static void *devm_kcalloc(struct device *d, size_t n, size_t sz, int gfp)
{
	(void)d; (void)gfp;
	g_alloc_calls++;
	g_alloc_n = n;
	free(g_last_alloc);
	g_last_alloc = calloc(n, sz);
	return g_last_alloc;
}
static int platform_get_irq_optional(struct platform_device *p, int idx)
{ (void)p; return 100 + idx; }
static int devm_request_irq(struct device *d, int irq, irqreturn_t (*fn)(int, void *),
			    unsigned long flags, const char *name, void *dev)
{
	(void)d; (void)fn; (void)flags; (void)name;
	struct firq_dev_s *fd = (struct firq_dev_s *)dev;
	if (fd->channel == g_mutate_ch_at)
		g_firq_dev_chans->channel_num = g_mutate_ch_val;
	if (fd->channel == g_fail_irq_at)
		return -EBUSY;
	(void)irq;
	g_req_cnt++;
	return 0;
}
static void devm_free_irq(struct device *d, int irq, void *dev)
{ (void)d; (void)irq; (void)dev; g_free_cnt++; }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#include "firq_extracted.inc"
#pragma clang diagnostic pop

int main(void)
{
	struct platform_device pdev = {0};
	struct firq_dev_chan chans = {0};
	g_firq_dev_chans = &chans;

	/* Negative-mutation probe: f86eb4d lacks channel_num == 0 guard and passes 0 to calloc */
	const int bad[] = { -1, 0, 17, 1000 };
	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		chans.channel_num = bad[i];
		chans.devs = NULL;
		CHECK(firq_dev_init(&pdev) == -EINVAL, "bad ch_num=%d", bad[i]);
	}
	CHECK(g_alloc_calls == 0, "0 allocs for bad channel_num");

	/* Normal with mid-loop global mutation */
	chans.channel_num = 4;
	chans.devs = NULL;
	g_fail_irq_at = -1;
	g_mutate_ch_at = 1;
	g_mutate_ch_val = 999;
	g_req_cnt = g_free_cnt = 0;
	CHECK(firq_dev_init(&pdev) == 0, "init ok despite global mutation");
	CHECK(g_alloc_n == 4 && g_req_cnt == 4 && chans.devs != NULL, "exact 4 irqs requested");

	/* Failure rollback with mid-loop global mutation */
	chans.channel_num = 4;
	chans.devs = NULL;
	g_fail_irq_at = 2;
	g_mutate_ch_at = 1;
	g_mutate_ch_val = 999;
	g_req_cnt = g_free_cnt = 0;
	CHECK(firq_dev_init(&pdev) == -EBUSY, "init returns -EBUSY");
	CHECK(g_req_cnt == 2 && g_free_cnt == 2 && chans.devs == NULL, "exact 2 irqs rolled back");

	free(g_last_alloc);
	printf("TEST_MOD_FIRQ checks=%d failures=%d\n",
	       atomic_load(&g_checks), atomic_load(&g_failures));
	return atomic_load(&g_failures) == 0 ? 0 : 1;
}

#else
#error "Define one of TEST_MOD_BQ, TEST_MOD_SC, TEST_MOD_XRSE, TEST_MOD_GIC, TEST_MOD_FIRQ"
#endif
