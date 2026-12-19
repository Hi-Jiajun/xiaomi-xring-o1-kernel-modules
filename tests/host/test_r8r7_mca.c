// SPDX-License-Identifier: GPL-2.0-only
/*
 * Real-source 3-mode host test suite for R8-r7 MCA kmsg log denoising.
 * Covers pd_get_pd_active, subpmic_chg_get_online, subpmic_power_irq_workfunc,
 * and subpmic_chg_buck_alert_handler (including TSan concurrency).
 */
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef int irqreturn_t;

#define __maybe_unused __attribute__((unused))
#define IRQ_NONE 0
#define IRQ_HANDLED 1
#define HZ 250UL
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define time_after_eq(a, b) ((long)((a) - (b)) >= 0)

typedef pthread_mutex_t spinlock_t;
#define DEFINE_SPINLOCK(x) spinlock_t x = PTHREAD_MUTEX_INITIALIZER
#define spin_lock_irqsave(l, f) do { (f) = 0; pthread_mutex_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); pthread_mutex_unlock(l); } while (0)

static _Atomic unsigned long g_jiffies = 10000UL;
#define jiffies atomic_load_explicit(&g_jiffies, memory_order_acquire)

static _Atomic int g_checks, g_fails;
#define CHECK(cond, msg) do { \
	atomic_fetch_add(&g_checks, 1); \
	if (!(cond)) { \
		fprintf(stderr, "[FAIL] %s:%d: %s\n", __func__, __LINE__, msg); \
		atomic_fetch_add(&g_fails, 1); \
	} \
} while (0)

static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_err_cnt, g_new_err_cnt, g_flush_err_cnt, g_info_cnt, g_dbg_cnt;
static char g_last_err[256];
static char g_err_lines[16][256];
static int g_err_lines_n;
static char g_last_dbg[256];
static uint64_t g_total_suppressed;

static void log_rec(int lvl, const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	pthread_mutex_lock(&g_log_lock);
	if (lvl == 0) {
		bool is_flush = (strstr(buf, " prior)") != NULL || strstr(buf, " before clear)") != NULL);
		g_err_cnt++;
		if (is_flush)
			g_flush_err_cnt++;
		else
			g_new_err_cnt++;
		if (g_err_lines_n < 16) {
			strncpy(g_err_lines[g_err_lines_n], buf, sizeof(g_err_lines[0]) - 1);
			g_err_lines[g_err_lines_n][sizeof(g_err_lines[0]) - 1] = '\0';
			g_err_lines_n++;
		}
		strncpy(g_last_err, buf, sizeof(g_last_err) - 1);
		g_last_err[sizeof(g_last_err) - 1] = '\0';
		const char *sp = strstr(buf, "suppressed ");
		if (sp)
			g_total_suppressed += strtoull(sp + 11, NULL, 10);
	} else if (lvl == 1) {
		g_info_cnt++;
	} else {
		g_dbg_cnt++;
		strncpy(g_last_dbg, buf, sizeof(g_last_dbg) - 1);
		g_last_dbg[sizeof(g_last_dbg) - 1] = '\0';
	}
	pthread_mutex_unlock(&g_log_lock);
}
#define mca_log_err(fmt, ...) log_rec(0, fmt, ##__VA_ARGS__)
#define mca_log_info(fmt, ...) log_rec(1, fmt, ##__VA_ARGS__)
#define mca_log_debug(fmt, ...) log_rec(2, fmt, ##__VA_ARGS__)

static void log_reset(void)
{
	pthread_mutex_lock(&g_log_lock);
	g_err_cnt = g_new_err_cnt = g_flush_err_cnt = g_info_cnt = g_dbg_cnt = g_err_lines_n = 0;
	g_total_suppressed = 0;
	g_last_err[0] = g_last_dbg[0] = '\0';
	pthread_mutex_unlock(&g_log_lock);
}

/* ex_pd_protocol stubs */
struct ext_pd_protocol { void *tcpc; int pd_active; };
static struct ext_pd_protocol *g_ext_pd_protocol;

/* subpmic stubs */
#define CP_ROLE_MASTER 0
#define VUSB_PRESENT_STAT 0
#define WIRELESS_ROLE_MASTER 0
#define TYPEC_PORT_0 0
#define RESUME_BUCK_VBUS_GPIO_VAL 1
#define XM_CHARGER_TYPE_UNKNOW 0
#define XM_CHARGER_TYPE_FLOAT 1
#define XM_CHARGER_TYPE_DCP 2
#define SUBPMIC_STATUS_PLUGIN 1
#define SUBPMIC_REG_CHG_FLT_STAT 0x50
#define SUBPMIC_REG_CHG_FLT_FLG 0x52
#define SUBPMIC_REG_CHG_INT_STAT 0x41
#define SUBPMIC_BUCK_FLAG_BOOST_GOOD (1U << 12)
#define SUBPMIC_BUCK_GET_CHG_STATE(s) (((s) >> 13) & 0x7)

struct work_struct { int dummy; };
struct delayed_work { struct work_struct work; };
struct subpmic_state { int online; _Atomic bool boost_good; _Atomic int chg_state; };
struct buck_init_cfg { int vindpm; };
struct subpmic_chg_device {
	struct subpmic_state state;
	struct delayed_work irq_work;
	struct delayed_work usb_type_work;
	struct work_struct adapter_in_work;
	struct work_struct adapter_out_work;
	struct buck_init_cfg buck_init;
	int vbus_type;
	int status;
};

static int g_otg_ret;
static int platform_class_cp_get_int_stat(int r, int s, bool *p) { (void)r; (void)s; *p = false; return 0; }
static int platform_class_wireless_is_present(int r, int *p) { (void)r; *p = 0; return 0; }
static int protocol_class_pd_get_pd_active(int port, int *p) { (void)port; *p = 1; return 0; }
static int sc6601_get_otg_en_status(struct subpmic_chg_device *sc, int *p) { (void)sc; *p = 0; return g_otg_ret; }
static int sc6601_get_vbus_mos_gpio(struct subpmic_chg_device *sc) { (void)sc; return 0; }
static void sc6601_ctrl_vbus_path(struct subpmic_chg_device *sc, int v) { (void)sc; (void)v; }
static int sc6601_get_vbus_type(int *t, struct subpmic_chg_device *sc) { (void)sc; *t = XM_CHARGER_TYPE_UNKNOW; return 0; }
static int sc6601_get_online(struct subpmic_chg_device *sc, int *o) { (void)sc; *o = 0; return 0; }
static void mca_queue_delayed_work(struct delayed_work *w, unsigned long d) { (void)w; (void)d; }
static void mca_queue_work(struct work_struct *w) { (void)w; }
static unsigned long msecs_to_jiffies(unsigned long m) { return m; }
static void msleep(unsigned int m) { (void)m; }
static void usleep_range(unsigned long a, unsigned long b) { (void)a; (void)b; }
static void sc6601_set_input_volt_lmt(struct subpmic_chg_device *sc, int v) { (void)sc; (void)v; }
static int sc6601_force_dpdm(struct subpmic_chg_device *sc, bool en) { (void)sc; (void)en; return 0; }
static void sc6601_qc_identify(struct subpmic_chg_device *sc) { (void)sc; }

static _Thread_local u32 tls_flt;
static _Thread_local u32 tls_flt_stat;
static _Thread_local u32 tls_stat = 0x008401;
static _Thread_local int tls_flg_ret;
static _Thread_local int tls_flt_stat_ret;
static _Thread_local int tls_int_stat_ret;
static _Atomic int g_flt_stat_reads;
static int subpmic_chg_bulk_read(struct subpmic_chg_device *sc, u8 reg, u8 *val, int len)
{
	(void)sc;
	if (reg == SUBPMIC_REG_CHG_FLT_FLG && len == 2) {
		if (tls_flg_ret < 0)
			return tls_flg_ret;
		val[0] = (u8)(tls_flt & 0xff);
		val[1] = (u8)((tls_flt >> 8) & 0xff);
		return 0;
	}
	if (reg == SUBPMIC_REG_CHG_FLT_STAT && len == 2) {
		atomic_fetch_add(&g_flt_stat_reads, 1);
		if (tls_flt_stat_ret < 0)
			return tls_flt_stat_ret;
		val[0] = (u8)(tls_flt_stat & 0xff);
		val[1] = (u8)((tls_flt_stat >> 8) & 0xff);
		return 0;
	}
	if (reg == SUBPMIC_REG_CHG_INT_STAT && len == 3) {
		if (tls_int_stat_ret < 0)
			return tls_int_stat_ret;
		val[0] = (u8)(tls_stat & 0xff);
		val[1] = (u8)((tls_stat >> 8) & 0xff);
		val[2] = (u8)((tls_stat >> 16) & 0xff);
		return 0;
	}
	return -EINVAL;
}

#include "mca_r8r7.inc"
#include "mca_r8r7_sat.inc"

struct worker_arg { struct subpmic_chg_device *sc; int tid; int nonzero; };
static void *buck_worker(void *p)
{
	struct worker_arg *a = p;
	for (int i = 0; i < 400; i++) {
		u32 f = (i % 5 == 0) ? 0x00 : ((a->tid & 1) ? 0x10 : 0x10);
		if (f) a->nonzero++;
		tls_flt = f;
		tls_stat = 0x000204;
		(void)subpmic_chg_buck_alert_handler(158, a->sc);
	}
	return NULL;
}

int main(void)
{
	/* 1. pd_get_pd_active */
	int act = -1;
	int dummy_tcpc = 1;
	struct ext_pd_protocol pd = { .tcpc = &dummy_tcpc, .pd_active = 2 };
	g_ext_pd_protocol = &pd;
	log_reset();
	CHECK(pd_get_pd_active(&act, NULL) == 0 && act == 2, "pd_get_pd_active returns value");
	CHECK(g_err_cnt == 0 && g_dbg_cnt == 1, "pd_get_pd_active logs debug, 0 err");
	g_ext_pd_protocol = NULL;
	CHECK(pd_get_pd_active(&act, NULL) == -EINVAL, "pd_get_pd_active NULL guard");

	/* 2. subpmic_chg_get_online */
	struct subpmic_chg_device sc = { 0 };
	sc.state.online = 1;
	int en = 0;
	log_reset();
	g_otg_ret = 0;
	CHECK(subpmic_chg_get_online(&sc, &en) == 0 && en == 1, "get_online returns 1");
	CHECK(g_err_cnt == 0 && g_dbg_cnt == 1, "get_online logs debug, 0 err");
	log_reset();
	g_otg_ret = -EIO;
	CHECK(subpmic_chg_get_online(&sc, &en) == 0 && g_err_cnt == 1, "get_online keeps err on otg read fail");
	g_otg_ret = 0;

	/* 3. subpmic_power_irq_workfunc */
	log_reset();
	subpmic_power_irq_workfunc(&sc.irq_work.work);
	CHECK(g_err_cnt == 0 && g_dbg_cnt == 1 && strstr(g_last_dbg, "after qc identify") != NULL,
	      "power_irq_workfunc logs debug for after qc identify, 0 err");

	/* 4. subpmic_chg_buck_alert_handler: first, suppress, RC-flap, expire, mask change, clear->reappear */
	log_reset();
	atomic_store(&g_flt_stat_reads, 0);
	atomic_store(&g_jiffies, 10000UL);
	tls_flt = 0x10;
	tls_flt_stat = 0x00;
	tls_stat = 0x019401; /* bit 16 VINDPM, bit 12 BOOST_GOOD, chg_state=4 (CV) */
	CHECK(subpmic_chg_buck_alert_handler(158, &sc) == IRQ_HANDLED, "buck alert 1 ok");
	CHECK(g_err_cnt == 1 && strstr(g_last_err, "0x10 stat=0x0 state=0x19401") != NULL &&
	      strstr(g_last_err, "suppressed") == NULL,
	      "first 0x10 prints immediately with stat/state and without suppressed");
	CHECK(atomic_load(&g_flt_stat_reads) == 1, "FLT_STAT read once when logging");
	CHECK(atomic_load(&sc.state.boost_good) == true && atomic_load(&sc.state.chg_state) == 4,
	      "buck alert still updates state");

	/* 3 repeats within 10s window -> zero extra FLT_STAT reads */
	atomic_store(&g_jiffies, 10000UL + 1 * HZ);
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	atomic_store(&g_jiffies, 10000UL + 5 * HZ);
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	atomic_store(&g_jiffies, 10000UL + 9 * HZ);
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_err_cnt == 1 && atomic_load(&g_flt_stat_reads) == 1,
	      "3 repeats within 10s are suppressed without extra FLT_STAT reads");

	/* Expire at +10s */
	atomic_store(&g_jiffies, 10000UL + 10 * HZ);
	tls_flt_stat = 0x10;
	tls_stat = 0x006401; /* chg_state=3 (CC), boost_good=0 */
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_err_cnt == 2 && strstr(g_last_err, "0x10 (suppressed 3) stat=0x10 state=0x6401") != NULL,
	      "window expiry prints suppressed count 3 with live stat and state");
	CHECK(atomic_load(&sc.state.boost_good) == false && atomic_load(&sc.state.chg_state) == 3,
	      "state updated on expiry");

	/* PlanC-5: RC-flap 0x10 <-> 0x00 inside 10s window (104 repeats simulating b000019 storm) */
	log_reset();
	atomic_store(&g_flt_stat_reads, 0);
	atomic_store(&g_jiffies, 10000UL + 20 * HZ);
	tls_flt = 0x10;
	tls_flt_stat = 0x00;
	tls_stat = 0x016401;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	for (int k = 1; k <= 104; k++) {
		unsigned long t = 10000UL + 20 * HZ + (unsigned long)k * 20UL; /* 80ms step (<10s) */
		atomic_store(&g_jiffies, t);
		tls_flt = 0x00; /* non-fault IRQ or RC clear reads 0 */
		(void)subpmic_chg_buck_alert_handler(158, &sc);
		atomic_store(&g_jiffies, t + 10UL);
		tls_flt = 0x10; /* VINDPM exit pulses 0x10 again */
		(void)subpmic_chg_buck_alert_handler(158, &sc);
	}
	CHECK(g_err_cnt == 1 && atomic_load(&g_flt_stat_reads) == 1,
	      "PlanC-5: 104 RC-flap 0x10<->0x00 cycles within 10s stay ratelimited to 1 log");
	atomic_store(&g_jiffies, 10000UL + 30 * HZ);
	tls_flt = 0x10;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_err_cnt == 2 && strstr(g_last_err, "0x10 (suppressed 104)") != NULL,
	      "PlanC-5: expiry after RC-flap reports exact suppressed 104");

	/* 2 repeats of 0x10 then transient 0x00 then mask change to 0x20 inside 10s:
	 * flush 0x10 prior, print distinct 0x20 immediately with zero misattribution */
	log_reset();
	atomic_store(&g_jiffies, 10000UL + 31 * HZ);
	tls_flt = 0x10;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	tls_flt = 0x00;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	tls_flt = 0x20;
	tls_flt_stat = 0x20;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_err_cnt == 2 && g_err_lines_n == 2 &&
	      strstr(g_err_lines[0], "0x10 (suppressed 2 prior)") != NULL &&
	      strstr(g_err_lines[1], "0x20 stat=0x20 state=0x16401") != NULL &&
	      strstr(g_err_lines[1], "suppressed") == NULL,
	      "P2-7+PlanC-5: 0x10->0x00->0x20 inside window flushes 2 to 0x10 and prints 0x20 immediately");

	/* Clear 0x20 inside window keeps cooldown; after window expires closes cleanly -> reappear prints cleanly */
	log_reset();
	tls_flt = 0x00;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_err_cnt == 0, "clear 0x00 inside window with 0 suppressed emits no err");
	atomic_store(&g_jiffies, 10000UL + 41 * HZ); /* +10s after 0x20 logged at +31s */
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_err_cnt == 0, "clear 0x00 after window expiry with 0 suppressed emits no err");
	tls_flt = 0x20;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_err_cnt == 1 && strstr(g_last_err, "0x20") != NULL && strstr(g_last_err, "suppressed") == NULL,
	      "reappear after expired clear prints immediately");

	/* 0x10 -> 2 repeats -> 0x00 (inside window: stays held) -> 0x00 (expired: flushes before clear) -> 0x30 */
	log_reset();
	atomic_store(&g_jiffies, 10000UL + 52 * HZ);
	tls_flt = 0x10;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	tls_flt = 0x00;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_err_cnt == 1, "PlanC-5: 0x00 inside window does not prematurely flush");
	atomic_store(&g_jiffies, 10000UL + 62 * HZ);
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	tls_flt = 0x30;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_err_cnt == 3 && g_err_lines_n == 3 &&
	      strstr(g_err_lines[0], "0x10") != NULL && strstr(g_err_lines[0], "suppressed") == NULL &&
	      strstr(g_err_lines[1], "0x10 (suppressed 2 before clear)") != NULL &&
	      strstr(g_err_lines[2], "0x30") != NULL && strstr(g_err_lines[2], "suppressed") == NULL,
	      "P2-7+PlanC-5: expired 0x00 flushes suppressed 2 before clear and prints clean 0x30");

	/* I2C error paths: return IRQ_NONE, never drop fault log on stat/state read error, never corrupt state */
	log_reset();
	atomic_store(&g_jiffies, 10000UL + 75 * HZ);
	tls_flg_ret = -EIO;
	CHECK(subpmic_chg_buck_alert_handler(158, &sc) == IRQ_NONE && g_err_cnt == 0,
	      "PlanC-5: FLT_FLG read error returns IRQ_NONE");
	tls_flg_ret = 0;

	tls_flt = 0x40;
	tls_flt_stat_ret = -EIO;
	CHECK(subpmic_chg_buck_alert_handler(158, &sc) == IRQ_HANDLED && g_err_cnt == 1 &&
	      strstr(g_last_err, "0x40 stat_ret=-5") != NULL,
	      "PlanC-5: FLT_STAT read error still logs fault with stat_ret");
	tls_flt_stat_ret = 0;

	atomic_store(&sc.state.boost_good, true);
	atomic_store(&sc.state.chg_state, 5);
	tls_flt = 0x50;
	tls_int_stat_ret = -EIO;
	CHECK(subpmic_chg_buck_alert_handler(158, &sc) == IRQ_NONE && g_err_cnt == 2 &&
	      strstr(g_last_err, "0x50") != NULL && strstr(g_last_err, "state_ret=-5") != NULL &&
	      atomic_load(&sc.state.boost_good) == true && atomic_load(&sc.state.chg_state) == 5,
	      "PlanC-5: INT_STAT read error still logs fault, keeps state, returns IRQ_NONE");
	tls_int_stat_ret = 0;

	/* UINT_MAX saturation check (seeded UINT_MAX - 1 via real extracted copy) */
	log_reset();
	atomic_store(&g_jiffies, 10000UL + 1 * HZ);
	tls_flt = 0x10;
	(void)subpmic_chg_buck_alert_handler_sat(158, &sc); /* UINT_MAX - 1 -> UINT_MAX */
	(void)subpmic_chg_buck_alert_handler_sat(158, &sc); /* saturates at UINT_MAX */
	(void)subpmic_chg_buck_alert_handler_sat(158, &sc); /* saturates at UINT_MAX */
	CHECK(g_err_cnt == 0, "P2-7: saturated repeats stay suppressed");
	tls_flt = 0x00;
	(void)subpmic_chg_buck_alert_handler_sat(158, &sc);
	CHECK(g_err_cnt == 0, "PlanC-5: sat clear inside window stays held");
	atomic_store(&g_jiffies, 10000UL + 10 * HZ);
	(void)subpmic_chg_buck_alert_handler_sat(158, &sc);
	CHECK(g_err_cnt == 1 && strstr(g_last_err, "0x10 (suppressed 4294967295 before clear)") != NULL &&
	      g_total_suppressed == (uint64_t)UINT_MAX,
	      "P2-7: buck_flt_suppressed saturates at UINT_MAX without wraparound");

	/* 5. TSan concurrency: exact accounting of new_err + suppressed across RC clears */
	atomic_store(&g_jiffies, 10000UL + 85 * HZ);
	tls_flt = 0x00;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	log_reset();
	pthread_t th[4];
	struct worker_arg wa[4];
	for (int i = 0; i < 4; i++) {
		wa[i].sc = &sc; wa[i].tid = i; wa[i].nonzero = 0;
		pthread_create(&th[i], NULL, buck_worker, &wa[i]);
	}
	int expected_nz = 0;
	for (int i = 0; i < 4; i++) {
		pthread_join(th[i], NULL);
		expected_nz += wa[i].nonzero;
	}
	/* Flush any remaining suppressed via expired clear */
	atomic_store(&g_jiffies, 10000UL + 96 * HZ);
	tls_flt = 0x00;
	(void)subpmic_chg_buck_alert_handler(158, &sc);
	CHECK(g_new_err_cnt == 1, "TSan: flapping 0x10 across 4 threads emits exactly 1 new err in window");
	CHECK((uint64_t)g_new_err_cnt + g_total_suppressed == (uint64_t)expected_nz,
	      "TSan: new_err_cnt + total_suppressed == exact nonzero fault count");

	printf("TEST_R8R7_MCA checks=%d failures=%d\n", atomic_load(&g_checks), atomic_load(&g_fails));
	return atomic_load(&g_fails) ? 42 : 0;
}
