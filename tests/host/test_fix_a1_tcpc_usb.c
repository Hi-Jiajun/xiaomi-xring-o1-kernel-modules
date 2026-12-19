// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for A1:
 *   1) tcpc_sc660x.ko: shutdown owner fence allows external_tcpc's
 *      event_task and timer_task kthreads during tcpm_shutdown() while
 *      blocking external writers, and closes fence cleanly after
 *      SC660X_PHASE_SHUTDOWN_DONE with zero UAF / zero data race.
 *   2) xring_usb.ko: xr_usb_hardware_exit() enters full lpmode (mem_sdds
 *      / usb2_only unvote) without double plat_powerdown, xr_usb_teardown()
 *      unregisters kprobes first (matching OS4 stock 0x442c), and NULL
 *      guards protect depopulate_dwc3 / teardown / shutdown.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define NSEC_PER_USEC 1000ULL
#define SC660X_REG_RST_CTRL 0xa0

/* ---- Failure collector ---- */
static int g_failures = 0;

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

static int count_open_fds(void)
{
	DIR *d = opendir("/proc/self/fd");
	struct dirent *ent;
	int cnt = 0;

	if (!d)
		return -1;
	while ((ent = readdir(d)) != NULL) {
		if (ent->d_name[0] == '.')
			continue;
		cnt++;
	}
	closedir(d);
	return cnt;
}

/* ---- Minimal kernel concurrency & error primitives ---- */
#define MAX_ERRNO 4095
static inline bool IS_ERR_VALUE(unsigned long x)
{
	return unlikely(x >= (unsigned long)-MAX_ERRNO);
}
static inline void *ERR_PTR(long error) { return (void *)error; }
static inline bool IS_ERR(const void *ptr) { return IS_ERR_VALUE((unsigned long)ptr); }
static inline bool IS_ERR_OR_NULL(const void *ptr) { return unlikely(!ptr) || IS_ERR(ptr); }

typedef struct { int counter; } atomic_t;
typedef struct { long counter; } atomic_long_t;

#define ATOMIC_INIT(i) { (i) }
#define ATOMIC_LONG_INIT(i) { (i) }

static inline int atomic_read(const atomic_t *v)
{
	return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST);
}
static inline int atomic_read_acquire(const atomic_t *v)
{
	return __atomic_load_n(&v->counter, __ATOMIC_ACQUIRE);
}
static inline void atomic_set(atomic_t *v, int i)
{
	__atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST);
}
static inline void atomic_set_release(atomic_t *v, int i)
{
	__atomic_store_n(&v->counter, i, __ATOMIC_RELEASE);
}
static inline void atomic_dec(atomic_t *v)
{
	__atomic_sub_fetch(&v->counter, 1, __ATOMIC_SEQ_CST);
}
static inline long atomic_long_read(const atomic_long_t *v)
{
	return __atomic_load_n(&v->counter, __ATOMIC_RELAXED);
}
static inline void atomic_long_set(atomic_long_t *v, long i)
{
	__atomic_store_n(&v->counter, i, __ATOMIC_RELAXED);
}

struct mutex { pthread_mutex_t m; };
#define DEFINE_MUTEX(name) static struct mutex name = { .m = PTHREAD_MUTEX_INITIALIZER }
static inline void mutex_lock(struct mutex *l) { pthread_mutex_lock(&l->m); }
static inline void mutex_unlock(struct mutex *l) { pthread_mutex_unlock(&l->m); }

struct rw_semaphore { pthread_rwlock_t rw; };
#define DECLARE_RWSEM(name) static struct rw_semaphore name = { .rw = PTHREAD_RWLOCK_INITIALIZER }
static inline void down_read(struct rw_semaphore *s) { pthread_rwlock_rdlock(&s->rw); }
static inline void up_read(struct rw_semaphore *s) { pthread_rwlock_unlock(&s->rw); }
static inline void down_write(struct rw_semaphore *s) { pthread_rwlock_wrlock(&s->rw); }
static inline void up_write(struct rw_semaphore *s) { pthread_rwlock_unlock(&s->rw); }

typedef pthread_mutex_t spinlock_t;
static inline void spin_lock(spinlock_t *l) { pthread_mutex_lock(l); }
static inline void spin_unlock(spinlock_t *l) { pthread_mutex_unlock(l); }

struct task_struct {
	const char *comm;
};

static _Thread_local struct task_struct *g_tls_current = NULL;
#define current (g_tls_current)

static u64 local_clock(void) { return 100000ULL; }
static void udelay(unsigned long us) { (void)us; }

#define mca_log_info(fmt, ...) ((void)0)
#define mca_log_err(fmt, ...)  ((void)0)
#define dev_info(d, fmt, ...)  ((void)(d))
#define dev_err(d, fmt, ...)   ((void)(d))

/* ---- TCPC SC660X mocks ---- */
struct i2c_client {
	void *drvdata;
};
struct device {
	int id;
};
struct tcpc_device {
	struct task_struct *event_task;
	struct task_struct *timer_task;
};
struct sc660x {
	struct i2c_client *client;
	struct device *dev;
	struct tcpc_device *tcpc;
	int irq;
};

static inline void *i2c_get_clientdata(struct i2c_client *c)
{
	return c ? c->drvdata : NULL;
}

static int g_irq_disabled = 0;
static int g_i2c_block_writes = 0;
static int g_i2c_fallback_reset_writes = 0;
static void disable_irq(int irq) { (void)irq; __atomic_add_fetch(&g_irq_disabled, 1, __ATOMIC_SEQ_CST); }

static int i2c_smbus_write_i2c_block_data(struct i2c_client *c, u32 reg, int len, const void *src)
{
	(void)c; (void)reg; (void)len; (void)src;
	__atomic_add_fetch(&g_i2c_block_writes, 1, __ATOMIC_SEQ_CST);
	return 0;
}

static int i2c_smbus_write_byte_data(struct i2c_client *c, u8 reg, u8 val)
{
	(void)c;
	if (reg == SC660X_REG_RST_CTRL && val == 0x01)
		__atomic_add_fetch(&g_i2c_fallback_reset_writes, 1, __ATOMIC_SEQ_CST);
	return 0;
}

static inline u32 sc660x_peek_log_val(const void *buf, int len)
{
	const u8 *p = (const u8 *)buf;
	if (!p || len <= 0)
		return 0U;
	return (u32)p[0];
}

/* Hook installed by test to drive concurrent event/timer/external threads inside tcpm_shutdown() */
typedef int (*tcpm_shutdown_hook_fn)(struct tcpc_device *tcpc);
static tcpm_shutdown_hook_fn g_tcpm_shutdown_hook = NULL;

static int tcpm_shutdown(struct tcpc_device *tcpc)
{
	if (g_tcpm_shutdown_hook)
		return g_tcpm_shutdown_hook(tcpc);
	return 0;
}

/* ---- XRING USB mocks ---- */
enum usb_mode {
	NC_MODE = 0,
	USB_MODE = 1,
	DP_MODE = 2,
	USBDP_MODE = 3,
	USB_MODE_UNPLUG = 4,
};

enum xr_usb_lpstate {
	LP_NONE = 0,
	LP_POWERDOWN = 1,
	LP_P4PG = 2,
};

enum xr_usb_state {
	USB_STATE_UNDEFINED = 0,
	USB_STATE_POWERDOWN = 1,
	USB_STATE_IDLE = 2,
	USB_STATE_PERIPHERAL = 3,
	USB_STATE_HOST = 4,
	USB_STATE_ADSP_HOST = 5,
};

#define XR_USBDP_VOTER_USB 0
#define VOTER_DOZAP_USB 0

struct platform_device {
	struct device dev;
	void *drvdata;
};
static inline void *platform_get_drvdata(const struct platform_device *pdev)
{
	return pdev ? pdev->drvdata : NULL;
}

struct notifier_block { int dummy; };
struct delayed_work { int dummy; };
struct dentry { int dummy; };
struct reset_control { int dummy; };
struct clk_bulk_data { int dummy; };
struct usb_redriver { int dummy; };

struct usb_event_info {
	int mode;
	int usbdp_mode;
	bool typec_orig;
};

struct xring_usb;
struct xring_usb_plat {
	int (*clk_disable_assert)(struct xring_usb *xr_usb);
};

struct xring_usb {
	struct device *dev;
	struct platform_device *dwc3;
	struct xring_usb_plat *plat;
	struct usb_event_info current_evt;
	struct reset_control *sys_reset;
	struct clk_bulk_data *clks;
	int num_clks;
	enum xr_usb_lpstate lpstate;
	enum xr_usb_state usb_state;
	bool is_usb2_only;
	bool removing;
	atomic_t vote_status;
	spinlock_t lock;
	struct delayed_work state_work;
	struct notifier_block udev_nb;
	struct notifier_block pm_notify;
	struct dentry *debugfs_root;
	struct usb_redriver *redriver;
};

enum usb_trace_ev {
	UEV_PM_GET = 1,
	UEV_UNREG_KPROBES = 2,
	UEV_SYSFS_EXIT = 3,
	UEV_USB_UNREG_NOTIFY = 4,
	UEV_UNREG_PM_NOTIFY = 5,
	UEV_DEBUGFS_EXIT = 6,
	UEV_PLAT_POWERDOWN = 7,
	UEV_ENTER_STANDBY = 8,
	UEV_ENTER_MEM_SDDS = 9,
	UEV_USBDP_UNVOTE = 10,
	UEV_DOZ2NOR_UNVOTE = 11,
};

static int g_utrace[64];
static int g_utrace_len = 0;
static void utrace_push(int ev)
{
	if (g_utrace_len < 64)
		g_utrace[g_utrace_len++] = ev;
}

static int g_usb_release_drv_calls = 0;
static int g_usb_put_dev_calls = 0;
static int g_usb_plat_powerdown_calls = 0;
static int g_usb_enter_standby_calls = 0;
static int g_usb_enter_standby_ret = 0;
static int g_usb_enter_mem_sdds_calls = 0;
static bool g_usb_last_mem_sdds_exit = true;
static int g_usb_usbdp_unvote_calls = 0;
static int g_usb_doz2nor_unvote_calls = 0;
static int g_usb_of_depopulate_calls = 0;

static void device_release_driver(struct device *d) { (void)d; g_usb_release_drv_calls++; }
static void put_device(struct device *d) { (void)d; g_usb_put_dev_calls++; }
static void pm_relax(struct device *d) { (void)d; }
static void device_init_wakeup(struct device *d, bool e) { (void)d; (void)e; }
static int xr_usb_dp_poweron(struct xring_usb *u, bool on, bool orig, int mode)
{
	(void)u; (void)on; (void)orig; (void)mode; return 0;
}
static void xr_usb_reset(struct xring_usb *u) { (void)u; }
static void xr_usb_plat_exit_bus_idle(struct xring_usb_plat *p, struct xring_usb *u, bool exit)
{
	(void)p; (void)u; (void)exit;
}
static void xr_usb_phy_exit(struct xring_usb *u) { (void)u; }
static void xr_usb_plat_powerdown(struct xring_usb_plat *p, struct xring_usb *u)
{
	(void)p; (void)u;
	g_usb_plat_powerdown_calls++;
	utrace_push(UEV_PLAT_POWERDOWN);
}
static int xr_usb_plat_clk_disable_assert(struct xring_usb_plat *p, struct xring_usb *u)
{
	return (p && p->clk_disable_assert) ? p->clk_disable_assert(u) : 0;
}
static void clk_bulk_disable_unprepare(int n, struct clk_bulk_data *c) { (void)n; (void)c; }
static int reset_control_assert(struct reset_control *r) { (void)r; return 0; }
static int xr_usb_enter_standby(struct xring_usb *u)
{
	(void)u;
	g_usb_enter_standby_calls++;
	utrace_push(UEV_ENTER_STANDBY);
	if (g_usb_enter_standby_ret) {
		/* Real xr_usb_enter_standby calls xr_usb_plat_powerdown on its error path */
		xr_usb_plat_powerdown(u->plat, u);
	}
	return g_usb_enter_standby_ret;
}
static int usbdp_global_setting_unvote(struct xring_usb *u, int voter)
{
	(void)u; (void)voter;
	g_usb_usbdp_unvote_calls++;
	utrace_push(UEV_USBDP_UNVOTE);
	return 0;
}
static int xr_usb_plat_enter_mem_sdds(struct xring_usb_plat *p, struct xring_usb *u, bool exit_sdds)
{
	(void)p; (void)u;
	g_usb_enter_mem_sdds_calls++;
	g_usb_last_mem_sdds_exit = exit_sdds;
	utrace_push(UEV_ENTER_MEM_SDDS);
	return 0;
}
static void sys_state_doz2nor_unvote(int voter)
{
	(void)voter;
	g_usb_doz2nor_unvote_calls++;
	utrace_push(UEV_DOZ2NOR_UNVOTE);
}
static void pm_runtime_get_sync(struct device *d) { (void)d; utrace_push(UEV_PM_GET); }
static void xr_usb_unregister_kprobes(struct xring_usb *u) { (void)u; utrace_push(UEV_UNREG_KPROBES); }
static void xr_usb_sysfs_exit(struct device *d) { (void)d; utrace_push(UEV_SYSFS_EXIT); }
static void usb_unregister_notify(struct notifier_block *nb) { (void)nb; utrace_push(UEV_USB_UNREG_NOTIFY); }
static void unregister_pm_notifier(struct notifier_block *nb) { (void)nb; utrace_push(UEV_UNREG_PM_NOTIFY); }
static void xr_usb_debugfs_exit(struct dentry **r) { (void)r; utrace_push(UEV_DEBUGFS_EXIT); }
static void cancel_delayed_work_sync(struct delayed_work *w) { (void)w; }
static int xr_usb_start_peripheral(struct xring_usb *u, bool on, struct usb_event_info ev)
{
	(void)u; (void)on; (void)ev; return 0;
}
static int xr_usb_start_host(struct xring_usb *u, bool on, struct usb_event_info ev)
{
	(void)u; (void)on; (void)ev; return 0;
}
static int xr_usb_start_adsp_host(struct xring_usb *u, bool on) { (void)u; (void)on; return 0; }
static void of_platform_depopulate(struct device *d) { (void)d; g_usb_of_depopulate_calls++; }
static void xr_usb_exit_gadget_ops(struct xring_usb *u) { (void)u; }
static void xr_usb_plat_remove(struct xring_usb_plat *p, struct xring_usb *u) { (void)p; (void)u; }
static void pm_runtime_disable(struct device *d) { (void)d; }
static void pm_runtime_put_noidle(struct device *d) { (void)d; }
static void pm_runtime_set_suspended(struct device *d) { (void)d; }
static void usb_put_redriver(struct usb_redriver *r) { (void)r; }

/* ---- Include verbatim extracted A1 functions ---- */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "a1_tcpc_usb_extracted.inc"
#pragma GCC diagnostic pop

/* ---- TCPC concurrency test fixtures ---- */
static struct task_struct g_owner_task = { .comm = "reboot" };
static struct task_struct g_event_task = { .comm = "tcpc_event_type_c_port0" };
static struct task_struct g_timer_task = { .comm = "tcpc_timer_type_c_port0" };
static struct task_struct g_ext_task   = { .comm = "charger_poller" };

struct tcpc_worker_arg {
	struct task_struct *task;
	struct i2c_client *client;
	int iters;
	int ok_cnt;
	int blocked_cnt;
};

static void *tcpc_write_worker(void *arg)
{
	struct tcpc_worker_arg *a = (struct tcpc_worker_arg *)arg;
	u8 val = 0x01;

	g_tls_current = a->task;
	a->ok_cnt = 0;
	a->blocked_cnt = 0;
	for (int i = 0; i < a->iters; i++) {
		int r = sc660x_write_device(a->client, 0x1a, 1, &val);
		if (r == 0)
			a->ok_cnt++;
		else
			a->blocked_cnt++;
	}
	return NULL;
}

static struct i2c_client *g_active_client = NULL;
static int g_hook_evt_ok = 0;
static int g_hook_tmr_ok = 0;
static int g_hook_owner_ok = 0;
static int g_hook_ext_blocked = 0;
static int g_hook_ext_ok = 0;

static int test_tcpm_shutdown_concurrency_hook(struct tcpc_device *tcpc)
{
	pthread_t t_evt, t_tmr, t_ext;
	struct tcpc_worker_arg a_evt = { .task = tcpc->event_task, .client = g_active_client, .iters = 6 };
	struct tcpc_worker_arg a_tmr = { .task = tcpc->timer_task, .client = g_active_client, .iters = 6 };
	struct tcpc_worker_arg a_ext = { .task = &g_ext_task, .client = g_active_client, .iters = 12 };
	u8 rst = 0x01;

	pthread_create(&t_evt, NULL, tcpc_write_worker, &a_evt);
	pthread_create(&t_tmr, NULL, tcpc_write_worker, &a_tmr);
	pthread_create(&t_ext, NULL, tcpc_write_worker, &a_ext);

	/* Owner thread itself also writes reset register during tcpm_shutdown */
	g_hook_owner_ok = (sc660x_write_device(g_active_client, SC660X_REG_RST_CTRL, 1, &rst) == 0) ? 1 : 0;

	pthread_join(t_evt, NULL);
	pthread_join(t_tmr, NULL);
	pthread_join(t_ext, NULL);

	g_hook_evt_ok = a_evt.ok_cnt;
	g_hook_tmr_ok = a_tmr.ok_cnt;
	g_hook_ext_blocked = a_ext.blocked_cnt;
	g_hook_ext_ok = a_ext.ok_cnt;
	return 0;
}

static void reset_tcpc_globals(void)
{
	atomic_set(&sc660x_shutdown_state, SC660X_PHASE_ACTIVE);
	atomic_long_set(&sc660x_shutdown_owner, 0);
#ifdef HAS_SC660X_EVENT_TIMER_SNAPSHOTS
	atomic_long_set(&sc660x_shutdown_event_task, 0);
	atomic_long_set(&sc660x_shutdown_timer_task, 0);
#endif
	g_irq_disabled = 0;
	g_i2c_block_writes = 0;
	g_i2c_fallback_reset_writes = 0;
	g_hook_evt_ok = 0;
	g_hook_tmr_ok = 0;
	g_hook_owner_ok = 0;
	g_hook_ext_blocked = 0;
	g_hook_ext_ok = 0;
	g_tcpm_shutdown_hook = NULL;
}

static void test_tcpc_shutdown_fence(void)
{
	struct tcpc_device tcpc = {
		.event_task = &g_event_task,
		.timer_task = &g_timer_task,
	};
	struct sc660x sc = {
		.tcpc = &tcpc,
		.irq = 42,
	};
	struct i2c_client client = { .drvdata = &sc };
	u8 val = 0x55;

	sc.client = &client;
	g_active_client = &client;
	g_tls_current = &g_owner_task;

	/* 1. Active phase allows external writer */
	reset_tcpc_globals();
	g_tls_current = &g_ext_task;
	int r_active = sc660x_write_device(&client, 0x10, 1, &val);
	EXPECT_TRUE("A1_TCPC_ACTIVE_ALLOWS_WRITE", r_active == 0, "ret=%d", r_active);

	/* 2. Shutdown phase: allow owner + event_task + timer_task, block external */
	g_tls_current = &g_owner_task;
	g_tcpm_shutdown_hook = test_tcpm_shutdown_concurrency_hook;
	sc660x_shutdown(&client);

	EXPECT_TRUE("A1_TCPC_SHUTDOWN_ALLOWS_OWNER", g_hook_owner_ok == 1,
		    "owner_ok=%d", g_hook_owner_ok);
	EXPECT_TRUE("A1_TCPC_SHUTDOWN_ALLOWS_EVENT_TASK", g_hook_evt_ok == 6,
		    "evt_ok=%d (expected 6)", g_hook_evt_ok);
	EXPECT_TRUE("A1_TCPC_SHUTDOWN_ALLOWS_TIMER_TASK", g_hook_tmr_ok == 6,
		    "tmr_ok=%d (expected 6)", g_hook_tmr_ok);
	EXPECT_TRUE("A1_TCPC_SHUTDOWN_BLOCKS_EXTERNAL",
		    g_hook_ext_ok == 0 && g_hook_ext_blocked == 12,
		    "ext_ok=%d ext_blocked=%d", g_hook_ext_ok, g_hook_ext_blocked);

	/* 3. Post-shutdown (SHUTDOWN_DONE): ALL tasks blocked & snapshots zeroed */
	g_tls_current = &g_owner_task;
	int post_owner = sc660x_write_device(&client, 0x10, 1, &val);
	g_tls_current = &g_event_task;
	int post_evt = sc660x_write_device(&client, 0x10, 1, &val);
	g_tls_current = &g_timer_task;
	int post_tmr = sc660x_write_device(&client, 0x10, 1, &val);
	g_tls_current = &g_ext_task;
	int post_ext = sc660x_write_device(&client, 0x10, 1, &val);
	long snap_ok = (atomic_long_read(&sc660x_shutdown_owner) == 0);
#ifdef HAS_SC660X_EVENT_TIMER_SNAPSHOTS
	snap_ok = snap_ok &&
		  (atomic_long_read(&sc660x_shutdown_event_task) == 0) &&
		  (atomic_long_read(&sc660x_shutdown_timer_task) == 0);
#endif
	EXPECT_TRUE("A1_TCPC_POST_SHUTDOWN_BLOCKS_ALL",
		    post_owner == -1 && post_evt == -1 && post_tmr == -1 && post_ext == -1 && snap_ok,
		    "owner=%d evt=%d tmr=%d ext=%d snap_ok=%ld",
		    post_owner, post_evt, post_tmr, post_ext, snap_ok);

	/* 4. ERR_PTR event_task + NULL timer_task never falsely matches NULL current */
	reset_tcpc_globals();
	tcpc.event_task = (struct task_struct *)ERR_PTR(-ENOMEM);
	tcpc.timer_task = NULL;
	g_tls_current = &g_owner_task;
	sc660x_shutdown(&client);
	EXPECT_TRUE("A1_TCPC_ERR_PTR_TASK_SAFE",
		    atomic_read(&sc660x_shutdown_state) == SC660X_PHASE_SHUTDOWN_DONE &&
		    g_irq_disabled == 1,
		    "state=%d irq=%d", atomic_read(&sc660x_shutdown_state), g_irq_disabled);

	/* 5. Fallback reset when sc->tcpc == NULL */
	reset_tcpc_globals();
	sc.tcpc = NULL;
	g_tls_current = &g_owner_task;
	sc660x_shutdown(&client);
	EXPECT_TRUE("A1_TCPC_FALLBACK_NULL_TCPC",
		    g_i2c_fallback_reset_writes == 1 &&
		    atomic_read(&sc660x_shutdown_state) == SC660X_PHASE_SHUTDOWN_DONE,
		    "fallback_writes=%d state=%d", g_i2c_fallback_reset_writes,
		    atomic_read(&sc660x_shutdown_state));
}

static void reset_usb_globals(void)
{
	g_utrace_len = 0;
	g_usb_release_drv_calls = 0;
	g_usb_put_dev_calls = 0;
	g_usb_plat_powerdown_calls = 0;
	g_usb_enter_standby_calls = 0;
	g_usb_enter_standby_ret = 0;
	g_usb_enter_mem_sdds_calls = 0;
	g_usb_last_mem_sdds_exit = true;
	g_usb_usbdp_unvote_calls = 0;
	g_usb_doz2nor_unvote_calls = 0;
	g_usb_of_depopulate_calls = 0;
}

static int find_utrace_idx(int ev)
{
	for (int i = 0; i < g_utrace_len; i++) {
		if (g_utrace[i] == ev)
			return i;
	}
	return -1;
}

static void test_xr_usb_shutdown_and_lpmode(void)
{
	struct device dev = { .id = 1 };
	struct platform_device dwc3 = { .dev = { .id = 2 } };
	struct xring_usb_plat plat = { 0 };
	struct xring_usb xr_usb;
	struct platform_device pdev = { .dev = { .id = 3 }, .drvdata = &xr_usb };

	/* 1. xr_usb_hardware_exit with LP_POWERDOWN: calls enter_lpmode -> mem_sdds(false), single powerdown */
	reset_usb_globals();
	memset(&xr_usb, 0, sizeof(xr_usb));
	xr_usb.dev = &dev;
	xr_usb.plat = &plat;
	xr_usb.lpstate = LP_POWERDOWN;
	xr_usb.is_usb2_only = false;
	atomic_set(&xr_usb.vote_status, 1);
	pthread_mutex_init(&xr_usb.lock, NULL);

	xr_usb_hardware_exit(&xr_usb);
	EXPECT_TRUE("A1_USB_HW_EXIT_CALLS_LPMODE_AND_MEM_SDDS",
		    g_usb_plat_powerdown_calls == 1 &&
		    g_usb_enter_mem_sdds_calls == 1 &&
		    g_usb_last_mem_sdds_exit == false &&
		    atomic_read(&xr_usb.vote_status) == 0 &&
		    g_usb_doz2nor_unvote_calls == 1,
		    "pd=%d sdds=%d sdds_exit=%d vote=%d unvote=%d",
		    g_usb_plat_powerdown_calls, g_usb_enter_mem_sdds_calls,
		    g_usb_last_mem_sdds_exit, atomic_read(&xr_usb.vote_status),
		    g_usb_doz2nor_unvote_calls);

	/* 2. xr_usb_hardware_exit with is_usb2_only: unvotes usbdp_global_setting */
	reset_usb_globals();
	xr_usb.is_usb2_only = true;
	atomic_set(&xr_usb.vote_status, 1);
	xr_usb_hardware_exit(&xr_usb);
	EXPECT_TRUE("A1_USB_HW_EXIT_USB2_ONLY_UNVOTES",
		    g_usb_usbdp_unvote_calls == 1 && g_usb_enter_mem_sdds_calls == 0 &&
		    g_usb_plat_powerdown_calls == 1,
		    "unvote=%d sdds=%d pd=%d",
		    g_usb_usbdp_unvote_calls, g_usb_enter_mem_sdds_calls, g_usb_plat_powerdown_calls);

	/* 3. xr_usb_enter_lpmode LP_P4PG standby failure must NOT double-call plat_powerdown */
	reset_usb_globals();
	xr_usb.is_usb2_only = false;
	xr_usb.lpstate = LP_P4PG;
	g_usb_enter_standby_ret = -EIO;
	xr_usb_enter_lpmode(&xr_usb);
	EXPECT_TRUE("A1_USB_LPMODE_P4PG_FAIL_NO_DOUBLE_POWERDOWN",
		    g_usb_enter_standby_calls == 1 &&
		    g_usb_plat_powerdown_calls == 1 &&
		    g_usb_enter_mem_sdds_calls == 0,
		    "standby=%d pd=%d sdds=%d",
		    g_usb_enter_standby_calls, g_usb_plat_powerdown_calls, g_usb_enter_mem_sdds_calls);

	/* 4. xr_usb_teardown unregisters kprobes BEFORE sysfs / usb_notify / pm_notifier */
	reset_usb_globals();
	xr_usb.dwc3 = &dwc3;
	xr_usb.usb_state = USB_STATE_PERIPHERAL;
	xr_usb_shutdown(&pdev);
	{
		int idx_pm = find_utrace_idx(UEV_PM_GET);
		int idx_kp = find_utrace_idx(UEV_UNREG_KPROBES);
		int idx_sf = find_utrace_idx(UEV_SYSFS_EXIT);
		int idx_un = find_utrace_idx(UEV_USB_UNREG_NOTIFY);
		int idx_pn = find_utrace_idx(UEV_UNREG_PM_NOTIFY);
		EXPECT_TRUE("A1_USB_TEARDOWN_UNREGISTERS_KPROBES_FIRST",
			    idx_pm == 0 && idx_kp == 1 && idx_sf > idx_kp &&
			    idx_un > idx_kp && idx_pn > idx_kp &&
			    xr_usb.removing && xr_usb.dwc3 == NULL &&
			    xr_usb.usb_state == USB_STATE_UNDEFINED &&
			    g_usb_of_depopulate_calls == 1,
			    "pm=%d kp=%d sf=%d un=%d pn=%d depop=%d",
			    idx_pm, idx_kp, idx_sf, idx_un, idx_pn, g_usb_of_depopulate_calls);
	}

	/* 5. NULL guards on depopulate_dwc3, teardown, and shutdown */
#ifdef HAS_XR_USB_NULL_GUARDS
	reset_usb_globals();
	xr_usb.dwc3 = NULL;
	xr_usb_depopulate_dwc3(NULL);
	xr_usb_depopulate_dwc3(&xr_usb);
	xr_usb_teardown(NULL);
	pdev.drvdata = NULL;
	xr_usb_shutdown(&pdev);
	EXPECT_TRUE("A1_USB_NULL_GUARDS",
		    g_usb_release_drv_calls == 0 && g_usb_put_dev_calls == 0 && g_utrace_len == 0,
		    "rel=%d put=%d trace=%d",
		    g_usb_release_drv_calls, g_usb_put_dev_calls, g_utrace_len);
#else
	record_failure("A1_USB_NULL_GUARDS", "missing NULL guards in xr_usb_depopulate_dwc3/xr_usb_shutdown");
#endif
}

int main(void)
{
	int fd_before = count_open_fds();

	test_tcpc_shutdown_fence();
	test_xr_usb_shutdown_and_lpmode();

	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "fd_before=%d fd_after=%d", fd_before, fd_after);

	if (g_failures > 0) {
		fprintf(stderr, "A1_TCPC_USB_SUITE_FAILED failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("A1_TCPC_USB_SUITE_PASS fd_delta=0\n");
	return 0;
}
