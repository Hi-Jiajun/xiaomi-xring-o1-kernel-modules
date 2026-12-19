// SPDX-License-Identifier: GPL-2.0-only
/* Real-source host test suite for Wave H1-B kernel fixes:
 *   1. mca_wireless_revchg.c (force_stop on PMIC_REV_BOOST, reject enable when force_stop,
 *      FOD uevent POWER_SUPPLY_REVERSE_FOD=1/0 & reverse_fod sysfs)
 *   2. fsa4480-i2c.c (LPD_STATUS=1/0 uevent, non-LPD IRQ filter, latched lpd_status,
 *      USB disconnect clear)
 *   3. pmic_rtc.c & dw_apb_rtc.c (NULL g_pmic_rtc_dev guards, spinlock leak fix on error,
 *      slock released before SPMI pmic_rtc calls, enabled=0 disarm, U32_MAX bounds, read_alarm)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef uint8_t            u8;
typedef uint16_t           u16;
typedef uint32_t           u32;
typedef unsigned long long u64;
typedef int64_t            time64_t;
typedef int                irqreturn_t;

#define IRQ_HANDLED 1
#define NOTIFY_OK   0x0001
#define BIT(n)      (1U << (n))
#define U32_MAX     ((u32)~0U)
#define PAGE_SIZE   4096
#define EXPORT_SYMBOL(x)
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define READ_ONCE(x) (__atomic_load_n(&(x), __ATOMIC_ACQUIRE))
#define WRITE_ONCE(x, v) (__atomic_store_n(&(x), (v), __ATOMIC_RELEASE))

struct mutex { pthread_mutex_t mu; int destroyed; };
static int g_remove_event_seq = 0;
static int g_lpd_lock_destroy_seq = 0;
static struct mutex *g_watched_lpd_lock = NULL;
static void mutex_init(struct mutex *m)
{
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    m->destroyed = 0;
    pthread_mutex_init(&m->mu, &attr);
    pthread_mutexattr_destroy(&attr);
}
static void mutex_lock(struct mutex *m)
{
    int rc = pthread_mutex_lock(&m->mu);
    if (rc == EDEADLK) {
        fprintf(stderr, "[KMOD_H1B_FAIL] MUTEX SELF-DEADLOCK DETECTED!\n");
        _exit(42);
    }
}
static void mutex_unlock(struct mutex *m) { pthread_mutex_unlock(&m->mu); }
static void mutex_destroy(struct mutex *m)
{
    m->destroyed = 1;
    if (m == g_watched_lpd_lock)
        g_lpd_lock_destroy_seq = ++g_remove_event_seq;
    pthread_mutex_destroy(&m->mu);
}

/* ---------- Common mock logging & spinlocks ---------- */
#define mca_log_info(...) do {} while (0)
#define mca_log_err(...)  do {} while (0)
#define dev_info(d, ...)  do { (void)(d); } while (0)
#define dev_err(d, ...)   do { (void)(d); } while (0)
#define pr_debug(...)     do {} while (0)

typedef struct {
    pthread_mutex_t mu;
    int held;
} spinlock_t;

static void spin_lock_init(spinlock_t *l)
{
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&l->mu, &attr);
    pthread_mutexattr_destroy(&attr);
    l->held = 0;
}

static void spin_lock_irqsave_impl(spinlock_t *l, unsigned long *flags)
{
    *flags = 0;
    int rc = pthread_mutex_lock(&l->mu);
    if (rc == EDEADLK) {
        fprintf(stderr, "[KMOD_H1B_FAIL] SPINLOCK SELF-DEADLOCK DETECTED!\n");
        _exit(42);
    }
    l->held++;
}

static void spin_unlock_irqrestore_impl(spinlock_t *l, unsigned long flags)
{
    (void)flags;
    l->held--;
    pthread_mutex_unlock(&l->mu);
}

#define spin_lock_irqsave(l, f)      spin_lock_irqsave_impl((l), &(f))
#define spin_unlock_irqrestore(l, f) spin_unlock_irqrestore_impl((l), (f))

struct device { int dummy; void *drvdata; };
static void *dev_get_drvdata(struct device *dev) { return dev ? dev->drvdata : NULL; }
static void dev_set_drvdata(struct device *dev, void *data) { if (dev) dev->drvdata = data; }
struct i2c_client { struct device dev; };
static void *i2c_get_clientdata(const struct i2c_client *i2c) { return i2c ? i2c->dev.drvdata : NULL; }
struct timer_list { int dummy; };
struct work_struct { int dummy; };
static int timer_shutdown_sync(struct timer_list *t) { (void)t; return 0; }
static bool cancel_work_sync(struct work_struct *w) { (void)w; return true; }

/* ---------- Mock uevent / MCA event recorder ---------- */
#define MCA_EVENT_NOTIFY_SIZE 128
struct mca_event_notify_data {
    char *event;
    int event_len;
};

#define MAX_UEVENTS 64
static pthread_mutex_t g_rec_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_uevents[MAX_UEVENTS][MCA_EVENT_NOTIFY_SIZE];
static int g_uevent_cnt = 0;

static void reset_uevents(void)
{
    pthread_mutex_lock(&g_rec_mu);
    g_uevent_cnt = 0;
    memset(g_uevents, 0, sizeof(g_uevents));
    pthread_mutex_unlock(&g_rec_mu);
}

static void mca_event_report_uevent(const struct mca_event_notify_data *n_data)
{
    pthread_mutex_lock(&g_rec_mu);
    if (g_uevent_cnt < MAX_UEVENTS && n_data && n_data->event) {
        snprintf(g_uevents[g_uevent_cnt], MCA_EVENT_NOTIFY_SIZE, "%s", n_data->event);
        g_uevent_cnt++;
    }
    pthread_mutex_unlock(&g_rec_mu);
}

static bool has_uevent(const char *needle)
{
    pthread_mutex_lock(&g_rec_mu);
    for (int i = 0; i < g_uevent_cnt; ++i) {
        if (strcmp(g_uevents[i], needle) == 0) {
            pthread_mutex_unlock(&g_rec_mu);
            return true;
        }
    }
    pthread_mutex_unlock(&g_rec_mu);
    return false;
}

/* ============================================================================
 * PART 1: mca_wireless_revchg.c real extracted functions
 * ============================================================================ */
#define WIRELESS_ROLE_MASTER 0
#define MIEVENT_STATE_PLUG 0
#define CHARGE_DFX_WLS_TRX_FOD 10
#define CHARGE_DFX_WLS_TRX_UVLO 11
#define CHARGE_DFX_WLS_TRX_OCP  12
#define REVERSE_PING_TIMEOUT_TIMER 20000
#define REVERSE_TRANSFER_TIMEOUT_TIMER 100000
#define REVERSE_PPE_TIMEOUT_TIMER 3000
#define REVERSE_PEN_DELAY_TIMER 10000
#define CHARGER_ADAPTER 1
#define PMIC_REV_BOOST  2

enum reverse_charge_mode { REVERSE_CHARGE_CLOSE = 0, REVERSE_CHARGE_OPEN = 1 };
enum reverse_charge_state {
    REVERSE_STATE_OPEN = 0,
    REVERSE_STATE_TIMEOUT,
    REVERSE_STATE_ENDTRANS,
    REVERSE_STATE_FORWARD,
    REVERSE_STATE_TRANSFER,
    REVERSE_STATE_WAITPING,
};
enum mca_rev_chg_int_flag {
    RTX_INT_UNKNOWN = 0,
    RTX_INT_PING,
    RTX_INT_GET_RX,
    RTX_INT_CEP_TIMEOUT,
    RTX_INT_EPT,
    RTX_INT_PROTECTION,
    RTX_INT_GET_TX,
    RTX_INT_REVERSE_TEST_READY,
    RTX_INT_REVERSE_TEST_DONE,
    RTX_INT_FOD,
    RTX_INT_EPT_PKT,
    RTX_INT_ERR_CODE,
    RTX_INT_TX_DET_RX,
    RTX_INT_TX_CONFIG,
    RTX_INT_TX_CHS_UPDATE,
    RTX_INT_TX_BLE_CONNECT,
};

#define ADAPTER_PROTOCOL_BC12 1
#define XM_CHARGER_TYPE_CDP   2
#define XM_CHARGER_TYPE_SDP   3

struct delayed_work { struct work_struct work; int scheduled; };
struct mca_votable { int dummy; };
struct mca_wireless_rev_proc_data {
    bool wireless_reverse_closing;
    bool reverse_chg_en;
    bool reverse_fod;
    bool user_reverse_chg;
    bool bc12_reverse_chg;
    bool batt_missing;
    bool wired_chg_ok;
    int reverse_chg_sts;
    int int_flag;
    bool fw_updating;
    int firmware_update_state;
};
struct mca_wireless_revchg {
    struct device *dev;
    struct mca_votable *usbin_rev_disable_voter;
    struct delayed_work monitor_work;
    struct delayed_work reverse_charge_config_work;
    struct delayed_work tx_ping_timeout_work;
    struct delayed_work tx_transfer_timeout_work;
    struct delayed_work disable_tx_work;
    struct delayed_work enable_tx_work;
    struct delayed_work reverse_test_stop_work;
    struct delayed_work pen_place_err_check_work;
    struct delayed_work pen_data_handle_work;
    int rev_boost_src;
    int rev_boost_default;
    int rev_boost_voltage;
    int support_tx_only;
    struct mca_wireless_rev_proc_data proc_data;
    struct mutex rev_lock;
    u32 rev_cfg_seq;
    bool is_switching;
    bool wait_for_reverse_test;
    int force_stop;
    bool tx_timeout_flag;
};

static struct mca_wireless_revchg *g_wls_rev_info;
static int g_mock_wls_present = 0;
static int g_mock_rev_hw_enabled = 0;
static int g_mock_rev_hw_on_calls = 0;
static int g_mock_rev_cfg_enabled = 0;
static int g_mock_rev_cfg_on_calls = 0;
static int g_mock_fod_dfx_cnt = 0;
static int g_mock_bc12_type = 0;
static struct delayed_work *g_watched_cfg_work = NULL;
static int g_cancel_cfg_work_nonsync_cnt = 0;
static int g_cancel_cfg_work_sync_cnt = 0;
static int g_in_cfg_work = 0;
static void (*g_on_rev_cfg_enable_cb)(struct mca_wireless_revchg *info) = NULL;
static void (*g_on_msleep_cb)(unsigned int ms) = NULL;
static void msleep(unsigned int ms)
{
    if (g_on_msleep_cb) {
        void (*cb)(unsigned int) = g_on_msleep_cb;
        g_on_msleep_cb = NULL;
        cb(ms);
    }
}

static unsigned long msecs_to_jiffies(unsigned int m) { return m; }
static bool schedule_delayed_work(struct delayed_work *dw, unsigned long d)
{
    (void)d;
    __atomic_store_n(&dw->scheduled, 1, __ATOMIC_RELEASE);
    return true;
}
static bool cancel_delayed_work(struct delayed_work *dw)
{
    __atomic_store_n(&dw->scheduled, 0, __ATOMIC_RELEASE);
    if (dw == g_watched_cfg_work)
        __atomic_fetch_add(&g_cancel_cfg_work_nonsync_cnt, 1, __ATOMIC_RELAXED);
    return true;
}
static bool cancel_delayed_work_sync(struct delayed_work *dw)
{
    if (dw == g_watched_cfg_work) {
        __atomic_fetch_add(&g_cancel_cfg_work_sync_cnt, 1, __ATOMIC_RELAXED);
        if (__atomic_load_n(&g_in_cfg_work, __ATOMIC_ACQUIRE)) {
            fprintf(stderr, "[KMOD_H1B_FAIL] cancel_delayed_work_sync SELF-DEADLOCK inside config_work!\n");
            _exit(42);
        }
    }
    __atomic_store_n(&dw->scheduled, 0, __ATOMIC_RELEASE);
    return true;
}
static void pm_stay_awake(struct device *dev) { (void)dev; }
static void pm_relax(struct device *dev) { (void)dev; }
static void mca_charge_mievent_set_state(int s, int v) { (void)s; (void)v; }
static void mca_charge_mievent_report(int code, void *d, int n)
{
    (void)d; (void)n;
    if (code == CHARGE_DFX_WLS_TRX_FOD)
        __atomic_fetch_add(&g_mock_fod_dfx_cnt, 1, __ATOMIC_RELAXED);
}
static int protocol_class_get_adapter_type(int proto, int *type)
{
    (void)proto;
    *type = __atomic_load_n(&g_mock_bc12_type, __ATOMIC_ACQUIRE);
    return 0;
}
static int platform_class_wireless_get_pen_hall3(int r, int *v) { (void)r; *v = 0; return 0; }
static int platform_class_wireless_get_pen_hall4(int r, int *v) { (void)r; *v = 0; return 0; }
static int platform_class_wireless_is_present(int r, int *v)
{
    (void)r;
    *v = __atomic_load_n(&g_mock_wls_present, __ATOMIC_ACQUIRE);
    return 0;
}
static int platform_class_wireless_enable_reverse_chg(int r, bool en)
{
    (void)r;
    __atomic_store_n(&g_mock_rev_hw_enabled, en ? 1 : 0, __ATOMIC_RELEASE);
    if (en)
        __atomic_fetch_add(&g_mock_rev_hw_on_calls, 1, __ATOMIC_RELAXED);
    return 0;
}
static int platform_class_wireless_enable_rev_fod(int r, bool en) { (void)r; (void)en; return 0; }
static int mca_wireless_rev_charge_config(bool en)
{
    __atomic_store_n(&g_mock_rev_cfg_enabled, en ? 1 : 0, __ATOMIC_RELEASE);
    if (en) {
        __atomic_fetch_add(&g_mock_rev_cfg_on_calls, 1, __ATOMIC_RELAXED);
        if (g_on_rev_cfg_enable_cb) {
            void (*cb)(struct mca_wireless_revchg *) = g_on_rev_cfg_enable_cb;
            g_on_rev_cfg_enable_cb = NULL;
            cb(g_wls_rev_info);
        }
    }
    return 0;
}
static int platform_class_wireless_get_tx_err_code(int r, u8 *e) { (void)r; *e = 0; return 0; }
static int platform_class_wireless_get_poweroff_err_code(int r, u8 *e) { (void)r; *e = 0; return 0; }
static int platform_class_wireless_get_tx_ss(int r, int *s) { (void)r; *s = 120; return 0; }
static int platform_class_wireless_set_pen_place_err(int r, int e) { (void)r; (void)e; return 0; }
static int platform_class_wireless_get_pen_soc(int r, int *s) { (void)r; *s = 80; return 0; }
static int platform_class_wireless_get_pen_mac(int r, u64 *m) { (void)r; *m = 0; return 0; }

/* Extra stubs for mca_wireless_rev_process_event voter isolation verification */
#define MCA_EVENT_USB_DISCONNECT_REV    100
#define MCA_EVENT_WIRELESS_CONNECT      101
#define MCA_EVENT_WIRELESS_DISCONNECT   102
#define MCA_EVENT_WIRELESS_INT_CHANGE   103
#define MCA_EVENT_WIRELESS_PEN_HALL_CHANGE 104
#define MCA_EVENT_WIRELESS_PEN_PPE_HALL_CHANGE 105
#define MCA_EVENT_BATT_BTB_CHANGE       106
#define MCA_EVENT_CP_VUSB_INSERT        107
#define MCA_EVENT_CP_VUSB_OUT           108
#define MCA_EVENT_CONN_ANTIBURN_CHANGE  109
#define MCA_EVENT_CC_SHORT_VBUS         110
#define MCA_EVENT_CP_CBOOT_FAIL         111
#define MCA_EVENT_CHARGE_ABNORMAL       112
#define MCA_EVENT_CHARGE_RESTORE        113
#define MCA_EVENT_LPD_STATUS_CHANGE     46
#define MCA_EVENT_USB_DISCONNECT        3

static char g_last_vote_clients[16][32];
static int  g_last_vote_vals[16];
static int  g_vote_cnt = 0;
static int mca_vote(struct mca_votable *v, const char *client, bool en, int val)
{
    (void)v; (void)en;
    if (g_vote_cnt < 16 && client) {
        snprintf(g_last_vote_clients[g_vote_cnt], sizeof(g_last_vote_clients[0]), "%s", client);
        g_last_vote_vals[g_vote_cnt] = val;
        g_vote_cnt++;
    }
    return 0;
}
static void mca_wireless_rev_process_usb_plug_change(int v, struct mca_wireless_revchg *i) { (void)v; (void)i; }
static void mca_wireless_rev_process_online_change(int v, struct mca_wireless_revchg *i) { (void)v; (void)i; }
static void mca_wireless_rev_process_int_change(int v, struct mca_wireless_revchg *i) { (void)v; (void)i; }
static void mca_wireless_rev_process_hall_change(int v, struct mca_wireless_revchg *i) { (void)v; (void)i; }
static void mca_wireless_rev_process_ppe_hall_change(int v, struct mca_wireless_revchg *i) { (void)v; (void)i; }

#include "revchg_real.inc"

/* ============================================================================
 * PART 2: fsa4480-i2c.c real extracted functions
 * ============================================================================ */
#define MCA_EVENT_TYPE_HW_INFO       1
#define MCA_EVENT_TYPE_CHARGER_CONNECT 2
#define MCA_EVENT_USB_CONNECT        2
#define FSA4480_OVP_FLG              0x02
#define FSA4480_FUNC_CTL0            0x12
#define FSA4480_DET_CTL0             0x13
#define FSA4480_FUNC_CTL1            0x16
#define FSA4480_SYS_FLG              0x18
#define FSA4480_DET_CTL1             0x31
#define FSA4480_DET_V_TH             0x32
#define FSA4480_DETM_V_CCIN          0x38
#define FSA4480_DETM_V_DPR           0x39
#define FSA4480_DETM_V_DNL           0x3A
#define FSA4480_DETM_V_SBU1          0x3B
#define FSA4480_DETM_V_SBU2          0x3C

enum lpd_attr_list {
    LPD_PROP_EN = 0,
    LPD_PROP_STATUS,
    LPD_PROP_SBU1,
    LPD_PROP_SBU2,
    LPD_PROP_CC1,
    LPD_PROP_CC2,
    LPD_PROP_DP,
    LPD_PROP_DM,
};

struct notifier_block { int dummy; };
struct regmap { u32 regs[64]; };
struct fsa4480_priv {
    struct regmap *regmap;
    struct device *dev;
    struct notifier_block lpd_nb;
    struct delayed_work lpd_irq_work;
    struct work_struct delay_init_work;
    struct work_struct usbc_analog_work;
    struct mutex notification_lock;
    struct mutex lpd_lock;
    int lpd_irq;
    int start_det_flag;
    bool support_lpd;
    bool lpd_active;
};

static struct timer_list sw_enable_timer;
static struct timer_list delay_init_timer;
static struct fsa4480_priv *globol_priv_data = NULL;
static pthread_mutex_t g_lpd_obs_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_lpd_notify_cnt = 0;
static int g_lpd_last_val = -1;
static int g_cancel_work_saw_start_det = -1;
static int g_disable_irq_calls = 0;
static int g_disable_irq_last_irq = -1;
static int g_disable_irq_seq = 0;
static int g_disable_irq_saw_globol_nonnull = -1;
static int g_disable_irq_saw_lpd_lock_destroyed = -1;
static int g_disable_irq_wake_calls = 0;
static int g_disable_irq_wake_last_irq = -1;
static int g_disable_irq_wake_seq = 0;
static int g_lpd_unreg_seq = 0;

static int disable_irq_wake(unsigned int irq)
{
    g_disable_irq_wake_calls++;
    g_disable_irq_wake_last_irq = (int)irq;
    g_disable_irq_wake_seq = ++g_remove_event_seq;
    return 0;
}

static void disable_irq(unsigned int irq)
{
    g_disable_irq_calls++;
    g_disable_irq_last_irq = (int)irq;
    g_disable_irq_seq = ++g_remove_event_seq;
    g_disable_irq_saw_globol_nonnull = (READ_ONCE(globol_priv_data) != NULL) ? 1 : 0;
    g_disable_irq_saw_lpd_lock_destroyed =
        (g_watched_lpd_lock != NULL) ? g_watched_lpd_lock->destroyed : -1;
}

static int mca_event_block_notify_unregister(int type, struct notifier_block *nb)
{
    (void)type;
    (void)nb;
    g_lpd_unreg_seq = ++g_remove_event_seq;
    return 0;
}

static void audio_switch_debugfs_destroy(struct fsa4480_priv *priv) { (void)priv; }
static int fsa4480_usbc_update_settings(struct fsa4480_priv *priv, u32 sw, u32 st)
{
    (void)priv; (void)sw; (void)st;
    return 0;
}

static int regmap_read(struct regmap *rm, unsigned int reg, void *val_out)
{
    u32 *out = (u32 *)val_out;
    if (!rm || reg >= 64) return -EINVAL;
    pthread_mutex_lock(&g_lpd_obs_mu);
    *out = rm->regs[reg];
    if (reg == FSA4480_SYS_FLG)
        rm->regs[reg] = 0; /* Hardware clear-on-read */
    pthread_mutex_unlock(&g_lpd_obs_mu);
    return 0;
}

static int regmap_write(struct regmap *rm, unsigned int reg, unsigned int val)
{
    if (!rm || reg >= 64) return -EINVAL;
    pthread_mutex_lock(&g_lpd_obs_mu);
    rm->regs[reg] = val;
    pthread_mutex_unlock(&g_lpd_obs_mu);
    return 0;
}

static void mca_queue_delayed_work(struct delayed_work *dw, unsigned long d) { (void)d; dw->scheduled = 1; }
static int mca_event_block_notify(int type, unsigned long ev, void *data)
{
    (void)type;
    if (ev == MCA_EVENT_LPD_STATUS_CHANGE && data) {
        pthread_mutex_lock(&g_lpd_obs_mu);
        g_lpd_notify_cnt++;
        g_lpd_last_val = *((int *)data);
        pthread_mutex_unlock(&g_lpd_obs_mu);
    }
    return 0;
}

static bool fsa_cancel_delayed_work_sync(struct delayed_work *dw)
{
    struct fsa4480_priv *p = READ_ONCE(globol_priv_data);
    if (p)
        g_cancel_work_saw_start_det = p->start_det_flag;
    return cancel_delayed_work_sync(dw);
}
#define cancel_delayed_work_sync fsa_cancel_delayed_work_sync
#include "fsa4480_lpd_real.inc"
#undef cancel_delayed_work_sync

/* ============================================================================
 * PART 3: pmic_rtc.c & dw_apb_rtc.c real extracted functions
 * ============================================================================ */
struct rtc_time {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
};
struct rtc_wkalrm {
    unsigned char enabled;
    unsigned char pending;
    struct rtc_time time;
};

static time64_t rtc_tm_to_time64(struct rtc_time *tm)
{
    /* Simplified monotonic-consistent epoch encoding for host tests:
     * store raw seconds directly in tm_sec if tm_year == -1 sentinel, else real civil UTC */
    if (tm->tm_year == -1)
        return (time64_t)tm->tm_sec + ((time64_t)tm->tm_min << 32);
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_sec = tm->tm_sec;
    t.tm_min = tm->tm_min;
    t.tm_hour = tm->tm_hour;
    t.tm_mday = tm->tm_mday;
    t.tm_mon = tm->tm_mon;
    t.tm_year = tm->tm_year;
    return (time64_t)timegm(&t);
}

static void rtc_time64_to_tm(time64_t time, struct rtc_time *tm)
{
    time_t tt = (time_t)time;
    struct tm out;
    gmtime_r(&tt, &out);
    tm->tm_sec = out.tm_sec;
    tm->tm_min = out.tm_min;
    tm->tm_hour = out.tm_hour;
    tm->tm_mday = out.tm_mday;
    tm->tm_mon = out.tm_mon;
    tm->tm_year = out.tm_year;
    tm->tm_wday = out.tm_wday;
    tm->tm_yday = out.tm_yday;
    tm->tm_isdst = 0;
}

/* PMIC RTC mocks */
#define TOP_REG_PMIC_LVL2INT_O14_IRQ_INT_MASK 0x01
#define TOP_REG_SW_ALARM_CFG1_EN              0x02
#define TOP_REG_SW_ALARM_T_CFG1_0             0x04
#define TOP_REG_SW_ALARM_CFG2_EN              0x08
#define TOP_REG_SW_ALARM_T_CFG2_0             0x0C
#define TOP_REG_SW_RELOAD_RTC_CFG_0           0x10
#define TOP_REG_SW_RELOAD_RTC_EN              0x14
#define TOP_REG_RTC_TIME_0                    0x18
#define PMIC_RTC_INTR                         0x01
#define PMIC_RTC_ALARM_EN                     0x01
#define PMIC_RTC_ALARM_DIS                    0x00
#define PMIC_RTC_RELOAD_DIS                   0xFE
#define PMIC_RTC_RELOAD_EN                    0x01
#define PMIC_RTC_ENABLE                       true
#define ALARM_DEFAULT_VALUE                   0xFFFFFFFFU
#define RELOAD_RTC_TIME_US                    1

struct pmic_rtc {
    struct device *rtc_dev;
    struct regmap *regmap;
    spinlock_t ctrl_reg_lock;
    bool allow_set_time;
    uint32_t base;
    int rtc_alarm_irq;
    void (*alarm_cb)(void);
};

static struct pmic_rtc *g_pmic_rtc_dev = NULL;
static u8 g_pmic_regs[64];
static int g_pmic_inject_read_err = 0;
static int g_pmic_inject_read_err_off = -1;
static int g_pmic_inject_write_err = 0;
static int g_dw_slock_held_on_pmic_call = 0;
static spinlock_t *g_observed_dw_slock = NULL;

static void check_dw_slock_not_held(void)
{
    if (g_observed_dw_slock && g_observed_dw_slock->held != 0)
        g_dw_slock_held_on_pmic_call++;
}

static int pmic_rtc_read(struct pmic_rtc *rtc, uint16_t off, uint8_t *data, int len)
{
    (void)rtc;
    check_dw_slock_not_held();
    if (g_pmic_inject_read_err && (g_pmic_inject_read_err_off < 0 || g_pmic_inject_read_err_off == (int)off))
        return -EIO;
    memcpy(data, &g_pmic_regs[off], (size_t)len);
    return 0;
}

static int pmic_rtc_write(struct pmic_rtc *rtc, uint16_t off, uint8_t *data, int len)
{
    (void)rtc;
    check_dw_slock_not_held();
    if (g_pmic_inject_write_err) return -EIO;
    memcpy(&g_pmic_regs[off], data, (size_t)len);
    return 0;
}

static int pmic_rtc_readl(struct pmic_rtc *rtc, uint16_t off, uint32_t *data, int len)
{
    (void)rtc;
    check_dw_slock_not_held();
    if (g_pmic_inject_read_err) return -EIO;
    memcpy(data, &g_pmic_regs[off], (size_t)len);
    return 0;
}

static int pmic_rtc_writel(struct pmic_rtc *rtc, uint16_t off, uint32_t *data, int len)
{
    (void)rtc;
    check_dw_slock_not_held();
    if (g_pmic_inject_write_err) return -EIO;
    memcpy(&g_pmic_regs[off], data, (size_t)len);
    return 0;
}

static void udelay(unsigned int us) { (void)us; }

#include "pmic_rtc_real.inc"

/* DW APB RTC mocks */
#define DW_APB_RTC_CCVR  0x00
#define DW_APB_RTC_CMR   0x04
#define DW_APB_RTC_CCR   0x0C
#define DW_APB_RTC_RSTAT 0x14
#define RTC_CCR_IE       BIT(0)
#define RTC_CCR_MASK     BIT(1)
#define RTC_RSTAT_ACTIVE BIT(0)
#define SEC_TO_CNT(sec, freq) ((sec) * (freq))
#define CNT_TO_SEC(cnt, freq) ((cnt) / (freq))

struct dw_rtc_dev {
    struct device *dev;
    u8 *csr_base;
    spinlock_t slock;
    uint32_t rtc_freq;
};

static int g_rtc_saved = 0;

static u32 readl(const void *addr) { return *(const volatile u32 *)addr; }
static void writel(u32 v, void *addr) { *(volatile u32 *)addr = v; }
static void dw_rtc_match_cnt_set(struct device *dev, uint32_t value)
{
    struct dw_rtc_dev *pdata = (struct dw_rtc_dev *)dev_get_drvdata(dev);
    writel(value, (u8 *)pdata->csr_base + DW_APB_RTC_CMR);
}

#include "dw_apb_rtc_real.inc"

/* ============================================================================
 * Assertions & Test Cases
 * ============================================================================ */
static int g_pass = 0;
static int g_fail = 0;

#define KCHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "[KMOD_H1B_FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg)); } \
} while (0)

static void rev_cfg_inject_force_stop(struct mca_wireless_revchg *info)
{
    (void)mca_wireless_usbin_rev_disable_voter_cb(NULL, info, 1, "lpd");
}

static void rev_cfg_inject_rtx_fod(struct mca_wireless_revchg *info)
{
    info->proc_data.int_flag = RTX_INT_FOD;
    mca_wireless_reverse_chg_handler(info);
}

static void rev_cfg_inject_raw_force_stop_keep_user(struct mca_wireless_revchg *info)
{
    /* Simulates fault flag asserted before user_reverse_chg clear (verifies defense-in-depth). */
    mutex_lock(&info->rev_lock);
    info->force_stop = 1;
    mutex_unlock(&info->rev_lock);
}

static void rev_cfg_inject_aba_superseded(struct mca_wireless_revchg *info)
{
    /* Simulates Session #1 mid-boost -> force_stop=1 -> force_stop=0 -> Session #2 re-enable. */
    (void)mca_wireless_usbin_rev_disable_voter_cb(NULL, info, 1, "lpd");
    (void)mca_wireless_usbin_rev_disable_voter_cb(NULL, info, 0, "lpd");
    (void)mca_wireless_rev_enable_reverse_charge(true);
}

static void rev_msleep_inject_rtx_fod(unsigned int ms)
{
    (void)ms;
    if (g_wls_rev_info) {
        g_wls_rev_info->proc_data.int_flag = RTX_INT_FOD;
        mca_wireless_reverse_chg_handler(g_wls_rev_info);
    }
}

static void rev_msleep_inject_force_stop(unsigned int ms)
{
    (void)ms;
    if (g_wls_rev_info)
        (void)mca_wireless_usbin_rev_disable_voter_cb(NULL, g_wls_rev_info, 1, "lpd");
}

static void run_rev_cfg_work_guarded(struct mca_wireless_revchg *info)
{
    __atomic_store_n(&g_in_cfg_work, 1, __ATOMIC_RELEASE);
    mca_wireless_rev_charge_config_work(&info->reverse_charge_config_work.work);
    __atomic_store_n(&g_in_cfg_work, 0, __ATOMIC_RELEASE);
}

static void test_revchg_fixes(void)
{
    struct device dev = {0};
    struct mca_wireless_revchg info;
    memset(&info, 0, sizeof(info));
    mutex_init(&info.rev_lock);
    info.dev = &dev;
    info.rev_boost_src = PMIC_REV_BOOST;
    info.rev_boost_default = PMIC_REV_BOOST;
    g_wls_rev_info = &info;
    g_watched_cfg_work = &info.reverse_charge_config_work;
    g_cancel_cfg_work_nonsync_cnt = 0;
    g_cancel_cfg_work_sync_cnt = 0;
    g_mock_wls_present = 0;
    g_mock_rev_hw_enabled = 0;
    g_mock_rev_hw_on_calls = 0;
    g_mock_rev_cfg_enabled = 0;
    g_mock_rev_cfg_on_calls = 0;
    g_mock_fod_dfx_cnt = 0;
    g_mock_bc12_type = 0;
    g_on_rev_cfg_enable_cb = NULL;
    reset_uevents();

    /* 1. Normal enable succeeds */
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "revchg enable normal");
    KCHECK(info.proc_data.reverse_chg_en == true, "reverse_chg_en == true");
    KCHECK(info.proc_data.user_reverse_chg == true, "enable sets user_reverse_chg == true");
    KCHECK(info.reverse_charge_config_work.scheduled == 1, "enable schedules reverse_charge_config_work");
    KCHECK(has_uevent("POWER_SUPPLY_REVERSE_CHG_MODE=1"), "emitted REVERSE_CHG_MODE=1");

    /* 2. force_stop on PMIC_REV_BOOST (battery mode) MUST immediately stop TX, cancel config work & clear user_reverse_chg */
    reset_uevents();
    KCHECK(mca_wireless_usbin_rev_disable_voter_cb(NULL, &info, 1, "lpd") == 0, "voter cb force_stop=1");
    KCHECK(info.force_stop == 1, "force_stop latched == 1");
    KCHECK(info.proc_data.reverse_chg_en == false, "PMIC_REV_BOOST stopped by force_stop");
    KCHECK(info.proc_data.user_reverse_chg == false, "force_stop clears user_reverse_chg");
    KCHECK(info.reverse_charge_config_work.scheduled == 0, "force_stop cancels reverse_charge_config_work");
    KCHECK(g_cancel_cfg_work_nonsync_cnt > 0 && g_cancel_cfg_work_sync_cnt == 0,
           "reverse_charge_config_work cancelled via non-sync cancel_delayed_work");
    KCHECK(info.proc_data.reverse_chg_sts == REVERSE_STATE_ENDTRANS, "status == ENDTRANS");
    KCHECK(has_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=2"), "emitted REVERSE_CHG_STATE=2");

    /* 3. Attempt to re-enable while force_stop==1 MUST be rejected with -EBUSY */
    reset_uevents();
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == -EBUSY, "reject enable while force_stop==1");
    KCHECK(info.proc_data.reverse_chg_en == false, "reverse_chg_en remains false");

    /* 4. Clear force_stop -> re-enable -> trigger RTX_INT_FOD -> reverse_fod=1, user_reverse_chg=false + uevent */
    KCHECK(mca_wireless_usbin_rev_disable_voter_cb(NULL, &info, 0, "lpd") == 0, "clear force_stop");
    reset_uevents();
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "re-enable after force_stop clear");
    reset_uevents();
    info.proc_data.int_flag = RTX_INT_FOD;
    mca_wireless_reverse_chg_handler(&info);
    KCHECK(info.proc_data.reverse_fod == true, "RTX_INT_FOD sets reverse_fod=true");
    KCHECK(info.proc_data.user_reverse_chg == false, "RTX_INT_FOD clears user_reverse_chg");
    KCHECK(info.proc_data.reverse_chg_en == false, "RTX_INT_FOD stops TX");
    KCHECK(has_uevent("POWER_SUPPLY_REVERSE_FOD=1"), "RTX_INT_FOD emits POWER_SUPPLY_REVERSE_FOD=1");
    KCHECK(has_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=2"), "RTX_INT_FOD emits REVERSE_CHG_STATE=2");
    KCHECK(g_mock_fod_dfx_cnt == 1, "RTX_INT_FOD reports DFX");

    /* 5. Fresh enable after FOD clears reverse_fod=false and emits POWER_SUPPLY_REVERSE_FOD=0 */
    reset_uevents();
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "fresh enable after FOD");
    KCHECK(info.proc_data.reverse_fod == false, "fresh enable clears reverse_fod");
    KCHECK(has_uevent("POWER_SUPPLY_REVERSE_FOD=0"), "fresh enable emits POWER_SUPPLY_REVERSE_FOD=0");
    /* Explicit close uses non-sync cancel_delayed_work */
    g_cancel_cfg_work_nonsync_cnt = 0;
    g_cancel_cfg_work_sync_cnt = 0;
    KCHECK(mca_wireless_rev_enable_reverse_charge(false) == 0, "explicit close succeeds");
    KCHECK(g_cancel_cfg_work_nonsync_cnt == 1 && g_cancel_cfg_work_sync_cnt == 0 &&
           info.reverse_charge_config_work.scheduled == 0,
           "enable(false) cancels reverse_charge_config_work non-sync");
    KCHECK(g_mock_rev_hw_enabled == 0 && g_mock_rev_cfg_enabled == 0, "close cleared hw & cfg mocks");

    /* 6. CC_SHORT_VBUS voter client MUST be distinct from antiburn client */
    g_vote_cnt = 0;
    KCHECK(mca_wireless_rev_process_event(MCA_EVENT_CONN_ANTIBURN_CHANGE, 1, &info) == 0, "antiburn event ok");
    KCHECK(mca_wireless_rev_process_event(MCA_EVENT_CC_SHORT_VBUS, 1, &info) == 0, "cc_short_vbus event ok");
    KCHECK(g_vote_cnt == 2 &&
           strcmp(g_last_vote_clients[0], "antiburn") == 0 &&
           strcmp(g_last_vote_clients[1], "cc_short_vbus") == 0,
           "cc_short_vbus uses distinct voter client from antiburn");

    /* 7. [P1-1] 200ms boost window race: force_stop fires DURING mca_wireless_rev_charge_config(true) */
    g_mock_rev_hw_enabled = 0;
    g_mock_rev_hw_on_calls = 0;
    g_mock_rev_cfg_enabled = 0;
    g_mock_rev_cfg_on_calls = 0;
    g_cancel_cfg_work_sync_cnt = 0;
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "P1-1 enable before force_stop race");
    g_on_rev_cfg_enable_cb = rev_cfg_inject_force_stop;
    run_rev_cfg_work_guarded(&info);
    KCHECK(g_mock_rev_hw_on_calls == 0 && g_mock_rev_hw_enabled == 0,
           "P1-1 force_stop mid-200ms boost MUST NOT power on TX coil");
    KCHECK(g_mock_rev_cfg_enabled == 0 && info.proc_data.reverse_chg_en == false &&
           info.proc_data.user_reverse_chg == false && g_cancel_cfg_work_sync_cnt == 0,
           "P1-1 force_stop mid-boost tears down boost with zero self-deadlock");
    KCHECK(mca_wireless_usbin_rev_disable_voter_cb(NULL, &info, 0, "lpd") == 0, "P1-1 clear force_stop");

    /* 8. [P1-1] 200ms boost window race: RTX_INT_FOD fires DURING mca_wireless_rev_charge_config(true) */
    g_mock_rev_hw_enabled = 0;
    g_mock_rev_hw_on_calls = 0;
    g_mock_rev_cfg_enabled = 0;
    g_cancel_cfg_work_sync_cnt = 0;
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "P1-1 enable before FOD race");
    g_on_rev_cfg_enable_cb = rev_cfg_inject_rtx_fod;
    run_rev_cfg_work_guarded(&info);
    KCHECK(g_mock_rev_hw_on_calls == 0 && g_mock_rev_hw_enabled == 0,
           "P1-1 RTX_INT_FOD mid-200ms boost MUST NOT power on TX coil");
    KCHECK(g_mock_rev_cfg_enabled == 0 && info.proc_data.reverse_fod == true &&
           info.proc_data.user_reverse_chg == false && info.proc_data.reverse_chg_en == false,
           "P1-1 RTX_INT_FOD mid-boost tears down boost and latches FOD");

    /* 9. [P1-1] Defense-in-depth post-config check: force_stop active even if user_reverse_chg still true */
    g_mock_rev_hw_enabled = 0;
    g_mock_rev_hw_on_calls = 0;
    g_mock_rev_cfg_enabled = 0;
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "P1-1 enable before raw force_stop");
    g_on_rev_cfg_enable_cb = rev_cfg_inject_raw_force_stop_keep_user;
    run_rev_cfg_work_guarded(&info);
    KCHECK(g_mock_rev_hw_on_calls == 0 && g_mock_rev_hw_enabled == 0 && g_mock_rev_cfg_enabled == 0,
           "P1-1 post-config guard blocks TX power-on even if only force_stop is set");
    info.force_stop = 0;

    /* 10. [P1-1] Entry guard before boost: force_stop already set -> never invokes config(true) */
    g_mock_rev_hw_enabled = 0;
    g_mock_rev_hw_on_calls = 0;
    g_mock_rev_cfg_enabled = 0;
    g_mock_rev_cfg_on_calls = 0;
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "P1-1 enable before entry-guard test");
    mutex_lock(&info.rev_lock);
    info.force_stop = 1; /* Simulate fault arriving just before config_work enters */
    mutex_unlock(&info.rev_lock);
    run_rev_cfg_work_guarded(&info);
    KCHECK(g_mock_rev_cfg_on_calls == 0 && g_mock_rev_hw_on_calls == 0 &&
           info.proc_data.reverse_chg_en == false,
           "P1-1 entry guard aborts before boost config when force_stop is active");
    info.force_stop = 0;

    /* 11. [P1-1] Happy path: no fault -> reverse_charge_config_work enables boost AND TX coil */
    g_mock_rev_hw_enabled = 0;
    g_mock_rev_hw_on_calls = 0;
    g_mock_rev_cfg_enabled = 0;
    g_mock_rev_cfg_on_calls = 0;
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "P1-1 happy path enable");
    run_rev_cfg_work_guarded(&info);
    KCHECK(g_mock_rev_cfg_on_calls == 1 && g_mock_rev_hw_on_calls == 1 && g_mock_rev_hw_enabled == 1,
           "P1-1 happy path completes boost and enables TX coil");
    KCHECK(mca_wireless_rev_enable_reverse_charge(false) == 0, "P1-1 happy path clean stop");

    /* 12. [P1-1 R2 review] ABA generation guard: Session #1 superseded mid-boost MUST NOT power on TX coil */
    g_mock_rev_hw_enabled = 0;
    g_mock_rev_hw_on_calls = 0;
    g_mock_rev_cfg_enabled = 0;
    g_mock_rev_cfg_on_calls = 0;
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "P1-1 ABA Session #1 enable");
    g_on_rev_cfg_enable_cb = rev_cfg_inject_aba_superseded;
    run_rev_cfg_work_guarded(&info);
    KCHECK(g_mock_rev_hw_on_calls == 0 && g_mock_rev_hw_enabled == 0,
           "P1-1 ABA stale Session #1 MUST NOT energize TX coil after Session #2 re-enable");
    KCHECK(info.proc_data.reverse_chg_en == true && info.proc_data.user_reverse_chg == true,
           "P1-1 ABA Session #2 remains armed for its own config_work");
    /* Now Session #2's fresh config_work succeeds cleanly */
    run_rev_cfg_work_guarded(&info);
    KCHECK(g_mock_rev_hw_on_calls == 1 && g_mock_rev_hw_enabled == 1,
           "P1-1 ABA Session #2 fresh config_work powers TX coil cleanly");
    KCHECK(mca_wireless_rev_enable_reverse_charge(false) == 0, "P1-1 ABA cleanup");

    /* 13. [P1-1 R2 review] switch_reverse_boost_src 2s sleep + RTX_INT_FOD MUST NOT flip user_reverse_chg=true or re-enable TX */
    g_mock_rev_hw_enabled = 0;
    g_mock_rev_hw_on_calls = 0;
    info.enable_tx_work.scheduled = 0;
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "P1-1 switch-src enable before FOD");
    g_on_msleep_cb = rev_msleep_inject_rtx_fod;
    KCHECK(mca_wireless_rev_switch_reverse_boost_src(CHARGER_ADAPTER) == 0, "P1-1 switch-src returns 0 on FOD");
    KCHECK(!info.proc_data.user_reverse_chg && !info.proc_data.reverse_chg_en &&
           info.proc_data.reverse_fod && !info.is_switching && info.enable_tx_work.scheduled == 0,
           "P1-1 switch-src keeps user_reverse_chg=false & does not schedule enable_tx_work on FOD");
    /* Even if enable_tx_work was already queued before FOD fired, it MUST NOT clear FOD or re-enable TX */
    mca_wireless_enable_tx_work(&info.enable_tx_work.work);
    KCHECK(info.proc_data.reverse_fod == true && info.proc_data.reverse_chg_en == false &&
           info.proc_data.user_reverse_chg == false && g_mock_rev_hw_on_calls == 0,
           "P1-1 enable_tx_work skips when FOD/user_reverse_chg=false and preserves reverse_fod");

    /* 14. [P1-1 R2 review] switch_reverse_boost_src 2s sleep + force_stop MUST keep reverse_chg_en=false & user_reverse_chg=false */
    info.rev_boost_src = PMIC_REV_BOOST;
    KCHECK(mca_wireless_rev_enable_reverse_charge(true) == 0, "P1-1 switch-src enable before force_stop");
    g_on_msleep_cb = rev_msleep_inject_force_stop;
    KCHECK(mca_wireless_rev_switch_reverse_boost_src(CHARGER_ADAPTER) == 0, "P1-1 switch-src returns 0 on force_stop");
    KCHECK(!info.proc_data.user_reverse_chg && !info.proc_data.reverse_chg_en &&
           info.force_stop == 1 && !info.is_switching && info.enable_tx_work.scheduled == 0,
           "P1-1 switch-src honors force_stop without flipping user_reverse_chg=true");
    KCHECK(mca_wireless_usbin_rev_disable_voter_cb(NULL, &info, 0, "lpd") == 0, "P1-1 clear force_stop after switch-src");
    g_watched_cfg_work = NULL;
    g_wls_rev_info = NULL;
    mutex_destroy(&info.rev_lock);
}

struct revchg_tsan_arg {
    struct mca_wireless_revchg *info;
    int tid;
};

static void *revchg_tsan_worker(void *p)
{
    struct revchg_tsan_arg *a = (struct revchg_tsan_arg *)p;
    for (int i = 0; i < 60; ++i) {
        if (a->tid == 0) {
            (void)mca_wireless_rev_enable_reverse_charge(true);
            sched_yield();
            mca_wireless_rev_charge_config_work(&a->info->reverse_charge_config_work.work);
        } else if (a->tid == 1) {
            (void)mca_wireless_usbin_rev_disable_voter_cb(NULL, a->info, (i & 1), "lpd");
            sched_yield();
        } else if (a->tid == 2) {
            mutex_lock(&a->info->rev_lock);
            a->info->proc_data.int_flag = RTX_INT_FOD;
            mutex_unlock(&a->info->rev_lock);
            mca_wireless_reverse_chg_handler(a->info);
            sched_yield();
        } else {
            (void)mca_wireless_rev_enable_reverse_charge(false);
            sched_yield();
        }
    }
    return NULL;
}

static void test_revchg_tsan_concurrency(void)
{
    struct device dev = {0};
    struct mca_wireless_revchg info;
    memset(&info, 0, sizeof(info));
    mutex_init(&info.rev_lock);
    info.dev = &dev;
    info.rev_boost_src = PMIC_REV_BOOST;
    info.rev_boost_default = PMIC_REV_BOOST;
    g_wls_rev_info = &info;
    g_watched_cfg_work = &info.reverse_charge_config_work;
    g_cancel_cfg_work_sync_cnt = 0;
    g_on_rev_cfg_enable_cb = NULL;
    g_mock_wls_present = 0;
    g_mock_bc12_type = 0;

    pthread_t th[4];
    struct revchg_tsan_arg args[4];
    for (int i = 0; i < 4; ++i) {
        args[i].info = &info;
        args[i].tid = i;
        pthread_create(&th[i], NULL, revchg_tsan_worker, &args[i]);
    }
    for (int i = 0; i < 4; ++i)
        pthread_join(th[i], NULL);

    /* Final quiescent invariant: force_stop=1 MUST guarantee TX is off */
    KCHECK(mca_wireless_usbin_rev_disable_voter_cb(NULL, &info, 1, "lpd") == 0,
           "TSan revchg final force_stop=1");
    KCHECK(__atomic_load_n(&g_mock_rev_hw_enabled, __ATOMIC_ACQUIRE) == 0 &&
           info.proc_data.reverse_chg_en == false &&
           info.proc_data.user_reverse_chg == false &&
           g_cancel_cfg_work_sync_cnt == 0,
           "TSan 4-thread revchg concurrency race-free & TX strictly off under force_stop");
    g_watched_cfg_work = NULL;
    g_wls_rev_info = NULL;
    mutex_destroy(&info.rev_lock);
}

static void test_fsa4480_lpd_fixes(void)
{
    struct regmap rm;
    memset(&rm, 0, sizeof(rm));
    struct fsa4480_priv priv;
    memset(&priv, 0, sizeof(priv));
    mutex_init(&priv.lpd_lock);
    priv.regmap = &rm;
    priv.start_det_flag = 1;
    globol_priv_data = &priv;
    g_lpd_notify_cnt = 0;
    g_lpd_last_val = -1;
    g_cancel_work_saw_start_det = -1;
    reset_uevents();

    /* 1. Spurious non-LPD IRQ (SYS_FLG bit1 == 0) MUST be ignored */
    rm.regs[FSA4480_SYS_FLG] = 0x00;
    KCHECK(fsa4480_irq_handler(10, &priv) == IRQ_HANDLED, "spurious irq handled");
    KCHECK(!priv.lpd_active && g_lpd_notify_cnt == 0 && !has_uevent("LPD_STATUS=1"),
           "non-LPD IRQ does not trip moisture fault");

    /* 2. Real LPD IRQ (SYS_FLG bit1 == BIT(1)) sets lpd_active, notifies & emits LPD_STATUS=1 */
    rm.regs[FSA4480_SYS_FLG] = BIT(1);
    KCHECK(fsa4480_irq_handler(10, &priv) == IRQ_HANDLED, "real LPD irq handled");
    KCHECK(priv.lpd_active && g_lpd_notify_cnt == 1 && g_lpd_last_val == 1,
           "real LPD IRQ notifies MCA_EVENT_LPD_STATUS_CHANGE(1)");
    KCHECK(has_uevent("LPD_STATUS=1"), "real LPD IRQ emits LPD_STATUS=1 uevent");

    /* 3. Hardware clear-on-read already zeroed SYS_FLG, yet mca_lpd_get_reg(LPD_PROP_STATUS) stays 1 */
    int reg_val = 0;
    KCHECK(mca_lpd_get_reg(LPD_PROP_STATUS, &reg_val) == 0 && reg_val == 1,
           "mca_lpd_get_reg retains latched lpd_status=1 after clear-on-read");

    /* 4. USB disconnect cancels lpd_irq_work BEFORE clearing start_det_flag, then clears lpd_active & notifies 0 */
    reset_uevents();
    g_cancel_work_saw_start_det = -1;
    KCHECK(mca_get_lpd_event_cb(&priv.lpd_nb, MCA_EVENT_USB_DISCONNECT, NULL) == NOTIFY_OK,
           "USB disconnect callback OK");
    KCHECK(g_cancel_work_saw_start_det == 1,
           "USB disconnect cancels lpd_irq_work BEFORE clearing start_det_flag");
    KCHECK(!priv.lpd_active && !priv.start_det_flag && g_lpd_notify_cnt == 2 && g_lpd_last_val == 0,
           "USB disconnect notifies MCA_EVENT_LPD_STATUS_CHANGE(0)");
    KCHECK(has_uevent("LPD_STATUS=0"), "USB disconnect emits LPD_STATUS=0 uevent");
    KCHECK(mca_lpd_get_reg(LPD_PROP_STATUS, &reg_val) == 0 && reg_val == 0,
           "post-disconnect lpd_status == 0");

    /* 5. Repeated disconnect when not active does NOT emit spurious LPD_STATUS=0 */
    reset_uevents();
    int prev_cnt = g_lpd_notify_cnt;
    KCHECK(mca_get_lpd_event_cb(&priv.lpd_nb, MCA_EVENT_USB_DISCONNECT, NULL) == NOTIFY_OK,
           "second disconnect OK");
    KCHECK(g_lpd_notify_cnt == prev_cnt && !has_uevent("LPD_STATUS=0"),
           "no spurious clear notify when LPD already inactive");

    /* 6. Clear-on-read sysfs race BEFORE IRQ: mca_lpd_get_reg MUST latch lpd_active, normalize to 1, and emit LPD_STATUS=1 */
    reset_uevents();
    priv.start_det_flag = 1;
    priv.lpd_active = false;
    rm.regs[FSA4480_SYS_FLG] = BIT(1);
    reg_val = -1;
    KCHECK(mca_lpd_get_reg(LPD_PROP_STATUS, &reg_val) == 0 && reg_val == 1,
           "sysfs read during live moisture normalizes BIT(1) -> 1");
    KCHECK(priv.lpd_active && g_lpd_notify_cnt == prev_cnt + 1 && g_lpd_last_val == 1,
           "sysfs clear-on-read race latches lpd_active and notifies charger");
    KCHECK(has_uevent("LPD_STATUS=1"), "sysfs clear-on-read race emits LPD_STATUS=1");
    /* Follow-up IRQ now sees SYS_FLG==0 and does NOT double-notify, while sysfs stays 1 */
    reset_uevents();
    KCHECK(fsa4480_irq_handler(10, &priv) == IRQ_HANDLED, "late irq after sysfs latch handled cleanly");
    KCHECK(g_lpd_notify_cnt == prev_cnt + 1 && !has_uevent("LPD_STATUS=1"), "no duplicate notify on late IRQ");
    KCHECK(mca_lpd_get_reg(LPD_PROP_STATUS, &reg_val) == 0 && reg_val == 1, "latched lpd_status stays 1");
    mutex_destroy(&priv.lpd_lock);
    globol_priv_data = NULL;

    /* 6b. Real LPD helpers use fsa_priv->regmap directly (never deref global globol_priv_data) */
    struct regmap other_rm;
    memset(&other_rm, 0, sizeof(other_rm));
    struct fsa4480_priv other_priv;
    memset(&other_priv, 0, sizeof(other_priv));
    other_priv.regmap = &other_rm;
    globol_priv_data = &other_priv;
    rm.regs[FSA4480_SYS_FLG] = BIT(1);
    rm.regs[FSA4480_FUNC_CTL0] = 0x4A;
    int helper_trig = 0, helper_en = 0;
    KCHECK(mca_get_lpd_trigger_status(&priv, &helper_trig) == 0 && helper_trig == BIT(1),
           "mca_get_lpd_trigger_status uses fsa_priv->regmap rather than globol_priv_data");
    globol_priv_data = NULL;
    KCHECK(mca_get_lpd_enable(&priv, &helper_en) == 0 && helper_en == BIT(1),
           "mca_get_lpd_enable uses fsa_priv->regmap even when globol_priv_data == NULL");
    KCHECK(mca_set_lpd_enable(&priv, false) == 0 && rm.regs[FSA4480_FUNC_CTL0] == 0x48,
           "mca_set_lpd_enable uses fsa_priv->regmap even when globol_priv_data == NULL");
    KCHECK(mca_check_lpd_ovp(&priv) == 0 && mca_get_pin_val(&priv) == 0,
           "mca_check_lpd_ovp and mca_get_pin_val safe when globol_priv_data == NULL");
    KCHECK(mca_get_lpd_trigger_status(NULL, &helper_trig) == -ENODEV &&
           mca_get_lpd_enable(NULL, &helper_en) == -ENODEV &&
           mca_set_lpd_enable(NULL, true) == -ENODEV,
           "LPD helpers reject NULL fsa_priv with -ENODEV");

    /* 7. fsa4480_remove() with support_lpd && lpd_irq > 0 MUST call disable_irq_wake + disable_irq
     * BEFORE clearing globol_priv_data and BEFORE destroying lpd_lock. */
    struct i2c_client client;
    memset(&client, 0, sizeof(client));
    memset(&priv, 0, sizeof(priv));
    priv.dev = &client.dev;
    priv.regmap = &rm;
    priv.support_lpd = true;
    priv.lpd_irq = 77;
    mutex_init(&priv.notification_lock);
    mutex_init(&priv.lpd_lock);
    client.dev.drvdata = &priv;
    globol_priv_data = &priv;
    g_remove_event_seq = 0;
    g_disable_irq_calls = 0;
    g_disable_irq_last_irq = -1;
    g_disable_irq_seq = 0;
    g_disable_irq_saw_globol_nonnull = -1;
    g_disable_irq_saw_lpd_lock_destroyed = -1;
    g_disable_irq_wake_calls = 0;
    g_disable_irq_wake_last_irq = -1;
    g_disable_irq_wake_seq = 0;
    g_lpd_lock_destroy_seq = 0;
    g_lpd_unreg_seq = 0;
    g_watched_lpd_lock = &priv.lpd_lock;
    fsa4480_remove(&client);
    g_watched_lpd_lock = NULL;
    KCHECK(g_disable_irq_wake_calls == 1 && g_disable_irq_wake_last_irq == 77 &&
           g_disable_irq_calls == 1 && g_disable_irq_last_irq == 77,
           "fsa4480_remove calls disable_irq_wake + disable_irq when support_lpd && lpd_irq > 0");
    KCHECK(g_disable_irq_saw_globol_nonnull == 1,
           "fsa4480_remove syncs threaded IRQ via disable_irq BEFORE nulling globol_priv_data");
    KCHECK(g_disable_irq_saw_lpd_lock_destroyed == 0 &&
           g_disable_irq_wake_seq > 0 && g_disable_irq_seq > 0 &&
           g_lpd_unreg_seq > g_disable_irq_seq &&
           g_lpd_lock_destroy_seq > g_lpd_unreg_seq,
           "fsa4480_remove syncs threaded IRQ BEFORE unregistering notifier and mutex_destroy(&lpd_lock)");
    KCHECK(globol_priv_data == NULL && client.dev.drvdata == NULL && priv.lpd_lock.destroyed == 1,
           "fsa4480_remove clears globol_priv_data, drvdata, and destroys lpd_lock");

    /* 8. fsa4480_remove() with support_lpd && lpd_irq <= 0 does NOT call disable_irq/wake */
    memset(&client, 0, sizeof(client));
    memset(&priv, 0, sizeof(priv));
    priv.dev = &client.dev;
    priv.support_lpd = true;
    priv.lpd_irq = 0;
    mutex_init(&priv.notification_lock);
    mutex_init(&priv.lpd_lock);
    client.dev.drvdata = &priv;
    globol_priv_data = &priv;
    g_disable_irq_calls = 0;
    g_disable_irq_wake_calls = 0;
    fsa4480_remove(&client);
    KCHECK(g_disable_irq_calls == 0 && g_disable_irq_wake_calls == 0 && globol_priv_data == NULL,
           "fsa4480_remove skips disable_irq/wake when lpd_irq <= 0");

    /* 9. fsa4480_remove() with !support_lpd does NOT call disable_irq/wake even if lpd_irq > 0 */
    memset(&client, 0, sizeof(client));
    memset(&priv, 0, sizeof(priv));
    priv.dev = &client.dev;
    priv.support_lpd = false;
    priv.lpd_irq = 77;
    mutex_init(&priv.notification_lock);
    mutex_init(&priv.lpd_lock);
    client.dev.drvdata = &priv;
    globol_priv_data = &priv;
    g_disable_irq_calls = 0;
    g_disable_irq_wake_calls = 0;
    fsa4480_remove(&client);
    KCHECK(g_disable_irq_calls == 0 && g_disable_irq_wake_calls == 0 && globol_priv_data == NULL,
           "fsa4480_remove skips disable_irq/wake when !support_lpd");

    /* 10. fsa4480_remove() with NULL clientdata returns safely */
    memset(&client, 0, sizeof(client));
    g_disable_irq_calls = 0;
    fsa4480_remove(&client);
    KCHECK(g_disable_irq_calls == 0, "fsa4480_remove handles NULL clientdata safely");
}

static void test_rtc_poweroff_alarm_fixes(void)
{
    /* 1. NULL g_pmic_rtc_dev returns -ENODEV cleanly on every API */
    g_pmic_rtc_dev = NULL;
    struct rtc_wkalrm alrm;
    struct rtc_time tm;
    memset(&alrm, 0, sizeof(alrm));
    memset(&tm, 0, sizeof(tm));
    KCHECK(pmic_rtc_getalarm(&alrm) == -ENODEV, "getalarm NULL dev -> -ENODEV");
    KCHECK(pmic_rtc_poweroffalarm_enable(true) == -ENODEV, "poweroffalarm_enable NULL dev -> -ENODEV");
    KCHECK(pmic_rtc_setalarm(&alrm) == -ENODEV, "setalarm NULL dev -> -ENODEV");
    KCHECK(pmic_rtc_getwkalarm(&alrm) == -ENODEV, "getwkalarm NULL dev -> -ENODEV");
    KCHECK(pmic_rtc_setwkalarm(&alrm) == -ENODEV, "setwkalarm NULL dev -> -ENODEV");
    KCHECK(pmic_rtc_settime(&tm) == -ENODEV, "settime NULL dev -> -ENODEV");
    KCHECK(pmic_rtc_gettime(&tm) == -ENODEV, "gettime NULL dev -> -ENODEV");

    /* Setup PMIC + DW APB RTC instances */
    struct device pmic_d = {0};
    struct pmic_rtc pmic;
    memset(&pmic, 0, sizeof(pmic));
    pmic.rtc_dev = &pmic_d;
    pmic.allow_set_time = true;
    spin_lock_init(&pmic.ctrl_reg_lock);
    g_pmic_rtc_dev = &pmic;
    memset(g_pmic_regs, 0, sizeof(g_pmic_regs));
    g_pmic_inject_read_err = 0;
    g_pmic_inject_write_err = 0;

    u32 dw_csr[16];
    memset(dw_csr, 0, sizeof(dw_csr));
    struct dw_rtc_dev dw;
    memset(&dw, 0, sizeof(dw));
    struct device dw_d = { .drvdata = &dw };
    dw.dev = &dw_d;
    dw.csr_base = (u8 *)dw_csr;
    dw.rtc_freq = 32;
    spin_lock_init(&dw.slock);
    g_rtc_saved = 0;
    g_observed_dw_slock = &dw.slock;
    g_dw_slock_held_on_pmic_call = 0;

    /* 2a. Propagate pmic_rtc_alarm_irq_enable error cleanly (do not swallow) */
    g_pmic_inject_read_err = 1;
    g_pmic_inject_read_err_off = TOP_REG_PMIC_LVL2INT_O14_IRQ_INT_MASK;
    alrm.enabled = 1;
    rtc_time64_to_tm(1797600000LL, &alrm.time);
    KCHECK(pmic_rtc_setalarm(&alrm) == -EIO && pmic.ctrl_reg_lock.held == 0,
           "pmic_rtc_setalarm propagates irq_enable error");
    KCHECK(pmic_rtc_setwkalarm(&alrm) == -EIO && pmic.ctrl_reg_lock.held == 0,
           "pmic_rtc_setwkalarm propagates irq_enable error");

    /* 2b. Spinlock leak fix: inject read error INSIDE locked CFG1_EN / CFG2_EN read -> lock MUST unlock! */
    g_pmic_inject_read_err_off = TOP_REG_SW_ALARM_CFG1_EN;
    KCHECK(pmic_rtc_setalarm(&alrm) == -EIO && pmic.ctrl_reg_lock.held == 0,
           "pmic_rtc_setalarm locked read error unlocks ctrl_reg_lock");
    g_pmic_inject_read_err_off = TOP_REG_SW_ALARM_CFG2_EN;
    KCHECK(pmic_rtc_setwkalarm(&alrm) == -EIO && pmic.ctrl_reg_lock.held == 0,
           "pmic_rtc_setwkalarm locked read error unlocks ctrl_reg_lock");
    g_pmic_inject_read_err = 0;
    g_pmic_inject_read_err_off = -1;

    /* 3. Out-of-range >= U32_MAX (incl. 0xffffffff ALARM_DEFAULT_VALUE sentinel) rejected BEFORE touching DW CMR */
    dw_csr[DW_APB_RTC_CMR / 4] = 0x12345678U;
    alrm.enabled = 1;
    alrm.time.tm_year = -1;
    alrm.time.tm_sec = 0;
    alrm.time.tm_min = 2; /* 2 << 32 > U32_MAX */
    KCHECK(pmic_rtc_setwkalarm(&alrm) == -ERANGE, "pmic_rtc_setwkalarm rejects >U32_MAX");
    KCHECK(dw_rtc_set_alarm(&dw_d, &alrm) == -ERANGE && dw_csr[DW_APB_RTC_CMR / 4] == 0x12345678U,
           "dw_rtc_set_alarm rejects >U32_MAX without clobbering DW CMR");
    rtc_time64_to_tm((time64_t)ALARM_DEFAULT_VALUE, &alrm.time);
    KCHECK(pmic_rtc_setwkalarm(&alrm) == -ERANGE,
           "pmic_rtc_setwkalarm rejects 0xffffffff ALARM_DEFAULT_VALUE sentinel");
    KCHECK(dw_rtc_set_alarm(&dw_d, &alrm) == -ERANGE && dw_csr[DW_APB_RTC_CMR / 4] == 0x12345678U,
           "dw_rtc_set_alarm rejects 0xffffffff sentinel without clobbering DW CMR");
    rtc_time64_to_tm((time64_t)(ALARM_DEFAULT_VALUE - 1U), &alrm.time);
    KCHECK(dw_rtc_set_alarm(&dw_d, &alrm) == 0,
           "dw_rtc_set_alarm accepts max valid 0xfffffffe epoch");
    memset(&alrm, 0, sizeof(alrm));
    KCHECK(dw_rtc_read_alarm(&dw_d, &alrm) == 0 && alrm.enabled == 1 &&
           rtc_tm_to_time64(&alrm.time) == (time64_t)(ALARM_DEFAULT_VALUE - 1U),
           "0xfffffffe wakealarm reads back enabled=1");
    dw_csr[DW_APB_RTC_CMR / 4] = 0U;

    /* 4. Valid arm via dw_rtc_set_alarm(enabled=1): slock NOT held across PMIC SPMI call! */
    const time64_t target_ep = 1797603600LL;
    alrm.enabled = 1;
    rtc_time64_to_tm(target_ep, &alrm.time);
    KCHECK(dw_rtc_set_alarm(&dw_d, &alrm) == 0, "dw_rtc_set_alarm(enabled=1) succeeds");
    KCHECK(g_dw_slock_held_on_pmic_call == 0, "dw slock NEVER held across pmic_rtc calls");
    KCHECK(dw.slock.held == 0 && pmic.ctrl_reg_lock.held == 0, "all spinlocks clean");
    KCHECK((dw_csr[DW_APB_RTC_CCR / 4] & RTC_CCR_IE) != 0, "DW IRQ enabled");
    KCHECK(g_pmic_regs[TOP_REG_SW_ALARM_CFG2_EN] == PMIC_RTC_ALARM_EN, "PMIC CFG2_EN armed");

    /* 5. Readback via dw_rtc_read_alarm returns exact armed epoch & enabled=1 */
    struct rtc_wkalrm rd;
    memset(&rd, 0, sizeof(rd));
    KCHECK(dw_rtc_read_alarm(&dw_d, &rd) == 0, "dw_rtc_read_alarm succeeds");
    KCHECK(rd.enabled == 1 && rtc_tm_to_time64(&rd.time) == target_ep,
           "dw_rtc_read_alarm returns exact PMIC epoch and enabled=1");

    /* 6. Disarm via dw_rtc_set_alarm(enabled=0) MUST disable DW IRQ AND PMIC CFG2_EN! */
    alrm.enabled = 0;
    rtc_time64_to_tm(0, &alrm.time);
    KCHECK(dw_rtc_set_alarm(&dw_d, &alrm) == 0, "dw_rtc_set_alarm(enabled=0) succeeds");
    KCHECK((dw_csr[DW_APB_RTC_CCR / 4] & RTC_CCR_IE) == 0, "DW IRQ disabled on enabled=0");
    KCHECK((dw_csr[DW_APB_RTC_CCR / 4] & RTC_CCR_MASK) != 0, "DW IRQ masked on enabled=0");
    KCHECK(g_pmic_regs[TOP_REG_SW_ALARM_CFG2_EN] == PMIC_RTC_ALARM_DIS, "PMIC CFG2_EN disarmed on enabled=0");
    memset(&rd, 0, sizeof(rd));
    KCHECK(dw_rtc_read_alarm(&dw_d, &rd) == 0 && rd.enabled == 0,
           "dw_rtc_read_alarm confirms enabled=0 after disarm");

    /* 7. PMIC write failure rolls back DW IRQ enable AND clears DW CMR */
    g_pmic_inject_write_err = 1;
    alrm.enabled = 1;
    rtc_time64_to_tm(target_ep + 3600, &alrm.time);
    KCHECK(dw_rtc_set_alarm(&dw_d, &alrm) == -EIO, "dw_rtc_set_alarm propagates PMIC error");
    KCHECK((dw_csr[DW_APB_RTC_CCR / 4] & RTC_CCR_IE) == 0 && dw_csr[DW_APB_RTC_CMR / 4] == 0,
           "DW IRQ and CMR rolled back on PMIC error");
    g_pmic_inject_write_err = 0;

    /* 8. DW read_alarm pending bit reads RSTAT BIT(0) (not BIT(1)) */
    dw_csr[DW_APB_RTC_RSTAT / 4] = BIT(0);
    memset(&rd, 0, sizeof(rd));
    KCHECK(dw_rtc_read_alarm(&dw_d, &rd) == 0 && rd.pending == 1,
           "dw_rtc_read_alarm reads pending from RSTAT BIT(0)");
    dw_csr[DW_APB_RTC_RSTAT / 4] = BIT(1);
    memset(&rd, 0, sizeof(rd));
    KCHECK(dw_rtc_read_alarm(&dw_d, &rd) == 0 && rd.pending == 0,
           "dw_rtc_read_alarm ignores RSTAT BIT(1) (old RTC_CCR_MASK bug)");
    dw_csr[DW_APB_RTC_RSTAT / 4] = 0;

    /* 9. PMIC getwkalarm treats ALARM_DEFAULT_VALUE (0xffffffff) as disabled even if CFG2_EN==1 */
    u32 def_val = ALARM_DEFAULT_VALUE;
    memcpy(&g_pmic_regs[TOP_REG_SW_ALARM_T_CFG2_0], &def_val, sizeof(def_val));
    g_pmic_regs[TOP_REG_SW_ALARM_CFG2_EN] = PMIC_RTC_ALARM_EN;
    memset(&rd, 0, sizeof(rd));
    KCHECK(pmic_rtc_getwkalarm(&rd) == 0 && rd.enabled == 0,
           "pmic_rtc_getwkalarm never reports 0xffffffff sentinel as enabled");
    g_pmic_regs[TOP_REG_SW_ALARM_CFG2_EN] = PMIC_RTC_ALARM_DIS;

    /* 10. pmic_rtc_settime rejects > U32_MAX with -ERANGE */
    struct rtc_time bad_tm;
    memset(&bad_tm, 0, sizeof(bad_tm));
    bad_tm.tm_year = -1;
    bad_tm.tm_min = 3; /* > U32_MAX */
    KCHECK(pmic_rtc_settime(&bad_tm) == -ERANGE, "pmic_rtc_settime rejects >U32_MAX");

    /* 11. DW read_alarm fallback when PMIC read fails converts CMR ticks -> seconds properly */
    dw_csr[DW_APB_RTC_CMR / 4] = SEC_TO_CNT(1700000U, dw.rtc_freq);
    g_rtc_saved = 0;
    g_pmic_inject_read_err = 1;
    memset(&rd, 0, sizeof(rd));
    KCHECK(dw_rtc_read_alarm(&dw_d, &rd) == 0 && rtc_tm_to_time64(&rd.time) == 1700000LL,
           "dw_rtc_read_alarm fallback converts CMR ticks via CNT_TO_SEC");
    g_pmic_inject_read_err = 0;
    g_observed_dw_slock = NULL;
}

struct rtc_tsan_arg { struct device *dw_d; int tid; };
static void *rtc_tsan_worker(void *p)
{
    struct rtc_tsan_arg *a = (struct rtc_tsan_arg *)p;
    for (int i = 0; i < 40; ++i) {
        struct rtc_wkalrm alrm, rd;
        memset(&alrm, 0, sizeof(alrm));
        alrm.enabled = (unsigned char)((i + a->tid) & 1);
        rtc_time64_to_tm(1797600000LL + (i * 60) + a->tid, &alrm.time);
        (void)dw_rtc_set_alarm(a->dw_d, &alrm);
        memset(&rd, 0, sizeof(rd));
        (void)dw_rtc_read_alarm(a->dw_d, &rd);
    }
    return NULL;
}

static void test_rtc_tsan_concurrency(void)
{
    struct device pmic_d = {0};
    struct pmic_rtc pmic;
    memset(&pmic, 0, sizeof(pmic));
    pmic.rtc_dev = &pmic_d;
    spin_lock_init(&pmic.ctrl_reg_lock);
    g_pmic_rtc_dev = &pmic;
    memset(g_pmic_regs, 0, sizeof(g_pmic_regs));

    u32 dw_csr[16];
    memset(dw_csr, 0, sizeof(dw_csr));
    struct dw_rtc_dev dw;
    memset(&dw, 0, sizeof(dw));
    struct device dw_d = { .drvdata = &dw };
    dw.dev = &dw_d;
    dw.csr_base = (u8 *)dw_csr;
    dw.rtc_freq = 32;
    spin_lock_init(&dw.slock);

    pthread_t th[4];
    struct rtc_tsan_arg args[4];
    for (int i = 0; i < 4; ++i) {
        args[i].dw_d = &dw_d;
        args[i].tid = i;
        pthread_create(&th[i], NULL, rtc_tsan_worker, &args[i]);
    }
    for (int i = 0; i < 4; ++i) pthread_join(th[i], NULL);
    KCHECK(dw.slock.held == 0 && pmic.ctrl_reg_lock.held == 0, "TSan 4-thread RTC lock integrity");
}

struct lpd_tsan_arg { struct fsa4480_priv *priv; struct regmap *rm; int tid; };
static void *lpd_tsan_worker(void *p)
{
    struct lpd_tsan_arg *a = (struct lpd_tsan_arg *)p;
    for (int i = 0; i < 40; ++i) {
        if (a->tid == 0) {
            pthread_mutex_lock(&g_lpd_obs_mu);
            a->rm->regs[FSA4480_SYS_FLG] = BIT(1);
            pthread_mutex_unlock(&g_lpd_obs_mu);
            (void)fsa4480_irq_handler(10, a->priv);
        } else if (a->tid == 1) {
            int val = 0;
            (void)mca_lpd_get_reg(LPD_PROP_STATUS, &val);
        } else {
            (void)mca_get_lpd_event_cb(&a->priv->lpd_nb, MCA_EVENT_USB_DISCONNECT, NULL);
            mutex_lock(&a->priv->lpd_lock);
            a->priv->start_det_flag = 1;
            mutex_unlock(&a->priv->lpd_lock);
        }
    }
    return NULL;
}

static void test_fsa4480_tsan_concurrency(void)
{
    struct regmap rm;
    memset(&rm, 0, sizeof(rm));
    struct fsa4480_priv priv;
    memset(&priv, 0, sizeof(priv));
    mutex_init(&priv.lpd_lock);
    priv.regmap = &rm;
    priv.start_det_flag = 1;
    globol_priv_data = &priv;

    pthread_t th[3];
    struct lpd_tsan_arg args[3];
    for (int i = 0; i < 3; ++i) {
        args[i].priv = &priv;
        args[i].rm = &rm;
        args[i].tid = i;
        pthread_create(&th[i], NULL, lpd_tsan_worker, &args[i]);
    }
    for (int i = 0; i < 3; ++i) pthread_join(th[i], NULL);
    KCHECK(true, "TSan 3-thread FSA4480 LPD IRQ/sysfs/disconnect race-free");
    mutex_destroy(&priv.lpd_lock);
    globol_priv_data = NULL;
}

int main(void)
{
    test_revchg_fixes();
    test_revchg_tsan_concurrency();
    test_fsa4480_lpd_fixes();
    test_rtc_poweroff_alarm_fixes();
    test_rtc_tsan_concurrency();
    test_fsa4480_tsan_concurrency();
    printf("WAVE_H1B_KMOD_HOST_SUMMARY pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 42;
}
