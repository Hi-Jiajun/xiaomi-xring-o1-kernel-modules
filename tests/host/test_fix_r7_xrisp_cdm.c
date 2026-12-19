// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for Commit 0010 (R7 xr_isp CDM):
 *   xring-modules/drivers/camera/cam_cdm/xrisp_cdm.c
 *
 * Extracts verbatim xrisp_cdm_open() and xrisp_cdm_close() and verifies:
 *   1) First open succeeds returning 0, dev_opened transitions 0 -> 1,
 *      g_provider_pid and user_task are recorded, and opened log emits once.
 *   2) Duplicate open while already open strictly returns -EBUSY (< 0, never
 *      positive +1 which triggers Linux 6.18 fs/open.c:1021 vfs_open WARN),
 *      preserves dev_opened == 1, preserves owner user_task and g_provider_pid,
 *      and does not emit a misleading "xrisp cdm opened by ..." info log.
 *   3) v4l2_fh_open() failure rolls back dev_opened to 0, returns negative errno,
 *      and allows a subsequent open to succeed.
 *   4) Close transitions dev_opened 1 -> 0 and enables clean re-open.
 *   5) Concurrent 8-thread TSan race: strictly 1 winner (rc == 0) and 7 -EBUSY
 *      (0 positive returns), plus fd_delta=0 check.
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
#include <sys/types.h>

#define TEST_FAIL_EXIT_CODE 42

typedef struct { int counter; } atomic_t;

static inline int atomic_read(const atomic_t *v)
{
	return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST);
}

static inline void atomic_set(atomic_t *v, int i)
{
	__atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST);
}

static inline int atomic_cmpxchg(atomic_t *v, int oldv, int newv)
{
	int expected = oldv;
	__atomic_compare_exchange_n(&v->counter, &expected, newv, false,
				    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	return expected;
}

struct mutex {
	pthread_mutex_t m;
};

static inline void mutex_init(struct mutex *l)
{
	pthread_mutex_init(&l->m, NULL);
}

static inline void mutex_lock(struct mutex *l)
{
	pthread_mutex_lock(&l->m);
}

static inline void mutex_unlock(struct mutex *l)
{
	pthread_mutex_unlock(&l->m);
}

struct mm_struct {
	unsigned long total_vm;
	unsigned long rss;
};

struct task_struct {
	char comm[32];
	pid_t pid;
	struct mm_struct *mm;
};

static _Thread_local struct mm_struct tls_mm = { .total_vm = 1024, .rss = 256 };
static _Thread_local struct task_struct tls_task = { .comm = "cam_main", .pid = 1001, .mm = NULL };

#define current (&tls_task)

static inline unsigned long get_mm_rss(struct mm_struct *mm)
{
	return mm ? mm->rss : 0;
}

struct v4l2_fh {
	int handle_id;
};

struct xrisp_cdm_data {
	struct mutex dev_lock;
	atomic_t dev_opened;
	struct v4l2_fh *eventq;
};

struct file {
	struct xrisp_cdm_data *drvdata;
	void *private_data;
};

static inline struct xrisp_cdm_data *video_drvdata(struct file *filep)
{
	return filep ? filep->drvdata : NULL;
}

pid_t g_provider_pid = 0;

static int g_failures = 0;
static pthread_mutex_t g_mock_lock = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_sys_user_task_pid = 0;
static int g_sys_set_calls = 0;
static int g_info_opened_logs = 0;
static int g_err_busy_logs = 0;
static int g_res_close_calls = 0;
static int g_v4l2_open_inject_err = 0;
static struct v4l2_fh g_dummy_fh = { .handle_id = 7 };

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

static void reset_mocks(void)
{
	pthread_mutex_lock(&g_mock_lock);
	g_sys_user_task_pid = 0;
	g_sys_set_calls = 0;
	g_info_opened_logs = 0;
	g_err_busy_logs = 0;
	g_res_close_calls = 0;
	g_v4l2_open_inject_err = 0;
	pthread_mutex_unlock(&g_mock_lock);
	g_provider_pid = 0;
}

static void xrisp_sys_set_user_task(void)
{
	pthread_mutex_lock(&g_mock_lock);
	g_sys_user_task_pid = current->pid;
	g_sys_set_calls++;
	pthread_mutex_unlock(&g_mock_lock);
}

static void xrisp_cdm_res_close(struct xrisp_cdm_data *priv)
{
	(void)priv;
	pthread_mutex_lock(&g_mock_lock);
	g_sys_user_task_pid = 0;
	g_res_close_calls++;
	pthread_mutex_unlock(&g_mock_lock);
}

static int v4l2_fh_open(struct file *filep)
{
	int err;

	pthread_mutex_lock(&g_mock_lock);
	err = g_v4l2_open_inject_err;
	pthread_mutex_unlock(&g_mock_lock);
	if (err)
		return err;
	filep->private_data = &g_dummy_fh;
	return 0;
}

static int v4l2_fh_release(struct file *filep)
{
	(void)filep;
	return 0;
}

static void xrisp_privacy_reminder_led_disable(void)
{
}

static void xrisp_log_record(int is_err, const char *fmt, ...)
{
	char buf[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);

	pthread_mutex_lock(&g_mock_lock);
	if (is_err && strstr(buf, "xrisp_cdm busy") != NULL)
		g_err_busy_logs++;
	if (!is_err && strstr(buf, "xrisp cdm opened by") != NULL)
		g_info_opened_logs++;
	pthread_mutex_unlock(&g_mock_lock);
}

#define XRISP_PR_ERROR(fmt, ...) xrisp_log_record(1, fmt, ##__VA_ARGS__)
#define XRISP_PR_WARN(fmt, ...)  xrisp_log_record(0, fmt, ##__VA_ARGS__)
#define XRISP_PR_INFO(fmt, ...)  xrisp_log_record(0, fmt, ##__VA_ARGS__)

/* Include verbatim xrisp_cdm_open() and xrisp_cdm_close() from xrisp_cdm.c */
#include "r7_xrisp_cdm_extracted.inc"

struct race_arg {
	struct xrisp_cdm_data *priv;
	pthread_barrier_t *bar;
	pid_t pid;
	int rc;
};

static void *race_open_worker(void *arg)
{
	struct race_arg *ra = (struct race_arg *)arg;
	struct file f = { .drvdata = ra->priv, .private_data = NULL };

	snprintf(tls_task.comm, sizeof(tls_task.comm), "cam_th_%d", (int)ra->pid);
	tls_task.pid = ra->pid;
	tls_task.mm = &tls_mm;

	pthread_barrier_wait(ra->bar);
	ra->rc = xrisp_cdm_open(&f);
	return NULL;
}

int main(void)
{
	int fd_before = count_open_fds();
	struct xrisp_cdm_data priv;

	memset(&priv, 0, sizeof(priv));
	mutex_init(&priv.dev_lock);
	atomic_set(&priv.dev_opened, 0);

	/* Test 1: NULL priv returns -ENODEV */
	{
		struct file fnull = { .drvdata = NULL, .private_data = NULL };
		int rc = xrisp_cdm_open(&fnull);
		EXPECT_TRUE("R7_CDM_NULL_PRIV_ENODEV",
			    rc == -ENODEV,
			    "NULL priv must return -ENODEV, got %d", rc);
	}

	/* Test 2: First open succeeds -> 0; duplicate open strictly returns -EBUSY (< 0) */
	reset_mocks();
	tls_task.pid = 2001;
	snprintf(tls_task.comm, sizeof(tls_task.comm), "camera_host");
	tls_task.mm = &tls_mm;

	struct file f1 = { .drvdata = &priv, .private_data = NULL };
	int rc1 = xrisp_cdm_open(&f1);
	EXPECT_TRUE("R7_CDM_FIRST_OPEN_OK",
		    rc1 == 0 && atomic_read(&priv.dev_opened) == 1 &&
		    g_provider_pid == 2001 && g_sys_user_task_pid == 2001 &&
		    g_info_opened_logs == 1,
		    "first open failed: rc=%d opened=%d pid=%d utask=%d logs=%d",
		    rc1, atomic_read(&priv.dev_opened), (int)g_provider_pid,
		    (int)g_sys_user_task_pid, g_info_opened_logs);

	/* Second process attempts duplicate open */
	tls_task.pid = 2002;
	snprintf(tls_task.comm, sizeof(tls_task.comm), "camera_dup");
	struct file f2 = { .drvdata = &priv, .private_data = NULL };
	int rc2 = xrisp_cdm_open(&f2);

	EXPECT_TRUE("R7_CDM_DUP_OPEN_RETURNS_EBUSY",
		    rc2 == -EBUSY && rc2 < 0,
		    "duplicate open must strictly return -EBUSY (-16), got %d (positive triggers vfs_open WARN)",
		    rc2);
	EXPECT_TRUE("R7_CDM_DUP_OPEN_PRESERVES_DEV_OPENED",
		    atomic_read(&priv.dev_opened) == 1 && g_provider_pid == 2001,
		    "duplicate open must keep dev_opened=1 and owner pid=2001 (opened=%d pid=%d)",
		    atomic_read(&priv.dev_opened), (int)g_provider_pid);
	EXPECT_TRUE("R7_CDM_DUP_OPEN_PRESERVES_USER_TASK",
		    g_sys_user_task_pid == 2001 && g_sys_set_calls == 1,
		    "duplicate open must not clobber owner user_task pid=2001 (got %d, calls=%d)",
		    (int)g_sys_user_task_pid, g_sys_set_calls);
	EXPECT_TRUE("R7_CDM_DUP_OPEN_NO_MISLEADING_LOG",
		    g_err_busy_logs == 1 && g_info_opened_logs == 1,
		    "duplicate open must log busy error and skip misleading opened info (busy=%d opened=%d)",
		    g_err_busy_logs, g_info_opened_logs);

	/* Test 3: Close resets dev_opened -> 0 and allows clean reopen */
	int rc_close = xrisp_cdm_close(&f1);
	EXPECT_TRUE("R7_CDM_CLOSE_RESETS_STATE",
		    rc_close == 0 && atomic_read(&priv.dev_opened) == 0 &&
		    g_provider_pid == 0 && g_res_close_calls == 1,
		    "close must reset state (rc=%d opened=%d pid=%d res_close=%d)",
		    rc_close, atomic_read(&priv.dev_opened), (int)g_provider_pid, g_res_close_calls);

	/* Test 4: v4l2_fh_open failure rolls back dev_opened=0 without clobbering state */
	reset_mocks();
	g_v4l2_open_inject_err = -ENOMEM;
	tls_task.pid = 2003;
	struct file f3 = { .drvdata = &priv, .private_data = NULL };
	int rc_fh_err = xrisp_cdm_open(&f3);
	EXPECT_TRUE("R7_CDM_V4L2_FH_FAIL_ROLLBACK",
		    rc_fh_err == -ENOMEM && atomic_read(&priv.dev_opened) == 0 &&
		    g_provider_pid == 0 && g_info_opened_logs == 0,
		    "v4l2_fh_open failure must return -ENOMEM and roll back (rc=%d opened=%d logs=%d)",
		    rc_fh_err, atomic_read(&priv.dev_opened), g_info_opened_logs);

	/* Test 5: Concurrent 8-thread TSan race */
	reset_mocks();
	enum { NTHREADS = 8 };
	pthread_t th[NTHREADS];
	struct race_arg ra[NTHREADS];
	pthread_barrier_t bar;

	pthread_barrier_init(&bar, NULL, NTHREADS);
	for (int i = 0; i < NTHREADS; i++) {
		ra[i].priv = &priv;
		ra[i].bar = &bar;
		ra[i].pid = 3000 + i;
		ra[i].rc = 999;
		pthread_create(&th[i], NULL, race_open_worker, &ra[i]);
	}
	for (int i = 0; i < NTHREADS; i++)
		pthread_join(th[i], NULL);
	pthread_barrier_destroy(&bar);

	int wins = 0, ebusy = 0, positive_bugs = 0, other = 0;
	pid_t winner_pid = 0;
	for (int i = 0; i < NTHREADS; i++) {
		if (ra[i].rc == 0) {
			wins++;
			winner_pid = ra[i].pid;
		} else if (ra[i].rc == -EBUSY) {
			ebusy++;
		} else if (ra[i].rc > 0) {
			positive_bugs++;
		} else {
			other++;
		}
	}

	EXPECT_TRUE("R7_CDM_CONCURRENT_RACE_EXACTLY_ONE_WINNER",
		    wins == 1 && ebusy == (NTHREADS - 1) && positive_bugs == 0 && other == 0 &&
		    atomic_read(&priv.dev_opened) == 1 && g_provider_pid == winner_pid &&
		    g_sys_user_task_pid == winner_pid && g_info_opened_logs == 1,
		    "8-thread race invariant broken: wins=%d ebusy=%d pos=%d other=%d opened=%d pid=%d utask=%d logs=%d",
		    wins, ebusy, positive_bugs, other, atomic_read(&priv.dev_opened),
		    (int)g_provider_pid, (int)g_sys_user_task_pid, g_info_opened_logs);

	/* Final cleanup close */
	struct file fclean = { .drvdata = &priv, .private_data = &g_dummy_fh };
	(void)xrisp_cdm_close(&fclean);

	int fd_after = count_open_fds();
	int fd_delta = (fd_before >= 0 && fd_after >= 0) ? (fd_after - fd_before) : -1;
	EXPECT_TRUE("R7_CDM_FD_DELTA_ZERO", fd_delta == 0, "fd_delta=%d", fd_delta);

	if (g_failures > 0) {
		printf("R7_XRISP_CDM_SUITE_FAILED failures=%d fd_delta=%d\n", g_failures, fd_delta);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("R7_XRISP_CDM_SUITE_PASS fd_delta=%d\n", fd_delta);
	return 0;
}
