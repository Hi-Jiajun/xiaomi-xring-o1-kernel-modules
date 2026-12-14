/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Host C11 ASan+UBSan+LSan+TSan unit & concurrency test suite for MT6639 R2:
 *   - Scenarios 1..6: Cross-NetNS veth("wlan0") & netdev_ops ownership isolation,
 *     apucDebugNetdevState bounds check, and prGlueInfo/prAdapter NULL guards.
 *   - Scenarios 7..12: XONV/NVRAM file_buf_handler clearing on exitWlan() and
 *     initWlan() error rollback, concurrent write-vs-unload drain & re-reg
 *     race prevention, g_IsPlatCbsRegistered guard, glResetUninit() work/
 *     kthread/wakeup_source cleanup, and connv3/fw_log workqueue draining.
 */
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void sleep_us(unsigned int usec)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(usec / 1000000U);
    ts.tv_nsec = (long)(usec % 1000000U) * 1000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

#define NOTIFY_DONE 0
#define TRUE 1
#define FALSE 0
#define MAX_BSSID_NUM 4
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define CFG_ENABLE_WIFI_DIRECT 1
#define CFG_SUPPORT_NAN 1
#define CFG_WLAN_ASSISTANT_NVRAM 1
#define CFG_MTK_ANDROID_WMT 1
#define CFG_SUPPORT_XONVRAM 1
#define CFG_TESTMODE_WMT_WIFI_ON_SUPPORT 0
#define CFG_WMT_RESET_API_SUPPORT 1
#define CFG_ENABLE_WAKE_LOCK 1
#define CFG_SUPPORT_PERSIST_NETDEV 1

/* =========================================================================
 * Part A: NetNS & Notifier Models (R1 preserved)
 * ========================================================================= */
struct net {
    int id;
};

static struct net init_net = { .id = 0 };

static bool net_eq(const struct net *a, const struct net *b)
{
    return a == b;
}

struct net_device_ops {
    const char *tag;
};

static const struct net_device_ops wlan_netdev_ops = { .tag = "wlan" };
static const struct net_device_ops p2p_netdev_ops = { .tag = "p2p" };
static const struct net_device_ops nan_netdev_ops = { .tag = "nan" };
static const struct net_device_ops veth_netdev_ops = { .tag = "veth" };
static const struct net_device_ops dummy_netdev_ops = { .tag = "dummy" };

struct net_device {
    char name[16];
    const struct net *nd_net;
    const struct net_device_ops *netdev_ops;
    void *priv_buf;
};

static const struct net *dev_net(const struct net_device *dev)
{
    return dev->nd_net;
}

static void *netdev_priv(const struct net_device *dev)
{
    return dev->priv_buf;
}

struct in_device {
    struct net_device *dev;
};

struct in_ifaddr {
    struct in_device *ifa_dev;
};

struct inet6_dev {
    struct net_device *dev;
};

struct inet6_ifaddr {
    struct inet6_dev *idev;
};

struct netdev_notifier_info {
    struct net_device *dev;
};

struct notifier_block {
    int (*notifier_call)(struct notifier_block *, unsigned long, void *);
};

struct BSS_INFO {
    uint8_t ucBssIdx;
};

struct ADAPTER {
    uint64_t magic;
    struct BSS_INFO *aprBssInfo[MAX_BSSID_NUM + 1];
};

struct GLUE_INFO {
    struct ADAPTER *prAdapter;
    uint8_t fgIsInSuspendMode;
    uint8_t fgIs6Dad;
    uint8_t fgIsRegistered;
};

struct NETDEV_PRIVATE_GLUE_INFO {
    struct GLUE_INFO *prGlueInfo;
    uint64_t workq_pad[4];
    uint8_t ucBssIdx;
    uint8_t ucIsP2p;
    uint8_t ucIsNan;
};

struct fake_veth_priv {
    void *peer_ptr;
};

static const char *const apucDebugNetdevState[] = {
    "NETDEV_UNKNOWN",
    "NETDEV_UP",
    "NETDEV_DOWN",
    "NETDEV_REBOOT",
    "NETDEV_CHANGE",
    "NETDEV_REGISTER",
    "NETDEV_UNREGISTER",
    "NETDEV_CHANGEMTU",
    "NETDEV_CHANGEADDR",
    "NETDEV_PRE_CHANGEADDR",
    "NETDEV_GOING_DOWN",
    "NETDEV_CHANGENAME",
    "NETDEV_FEAT_CHANGE",
    "NETDEV_BONDING_FAILOVER",
    "NETDEV_PRE_UP",
    "NETDEV_PRE_TYPE_CHANGE",
    "NETDEV_POST_TYPE_CHANGE",
    "NETDEV_POST_INIT",
    "NETDEV_RELEASE",
    "NETDEV_NOTIFY_PEERS",
    "NETDEV_JOIN",
    "NETDEV_CHANGEUPPER",
    "NETDEV_RESEND_IGMP",
    "NETDEV_PRECHANGEMTU",
    "NETDEV_CHANGEINFODATA",
    "NETDEV_BONDING_INFO",
    "NETDEV_PRECHANGEUPPER",
    "NETDEV_CHANGELOWERSTATE",
    "NETDEV_UDP_TUNNEL_PUSH_INFO",
    "NETDEV_UNKNOWN",
    "NETDEV_CHANGE_TX_QUEUE_LEN",
    "NETDEV_CVLAN_FILTER_PUSH_INFO",
    "NETDEV_CVLAN_FILTER_DROP_INFO",
    "NETDEV_SVLAN_FILTER_PUSH_INFO",
    "NETDEV_SVLAN_FILTER_DROP_INFO",
};

static int g_kal_set_net_addr_iface_calls = 0;
static int g_kal_set_net_addr_inner_calls = 0;
static struct net_device *g_last_iface_dev = NULL;
static const char *g_last_state_str = NULL;
static int g_netdev_notify_logged = 0;

static void kalSetNetAddress(struct GLUE_INFO *prGlueInfo, uint8_t ucBssIdx)
{
    assert(prGlueInfo != NULL);
    assert(prGlueInfo->prAdapter != NULL);
    assert(ucBssIdx <= MAX_BSSID_NUM);
    g_kal_set_net_addr_inner_calls++;
}

static struct BSS_INFO *get_bss_info_by_index(struct ADAPTER *prAdapter, uint8_t ucBssIdx)
{
    return (ucBssIdx <= MAX_BSSID_NUM) ? prAdapter->aprBssInfo[ucBssIdx] : NULL;
}

static void kalSetNetAddressFromInterface(struct GLUE_INFO *prGlueInfo,
                                          struct net_device *prDev,
                                          uint8_t fgSet)
{
    struct NETDEV_PRIVATE_GLUE_INFO *prNetDevPrivate = NULL;
    struct BSS_INFO *prBssInfo = NULL;

    (void)fgSet;
    g_kal_set_net_addr_iface_calls++;
    g_last_iface_dev = prDev;

    if (prGlueInfo == NULL || prGlueInfo->prAdapter == NULL || prDev == NULL)
        return;

    prNetDevPrivate = (struct NETDEV_PRIVATE_GLUE_INFO *)netdev_priv(prDev);
    if (prNetDevPrivate == NULL)
        return;

    prBssInfo = get_bss_info_by_index(prGlueInfo->prAdapter, prNetDevPrivate->ucBssIdx);
    if (prBssInfo == NULL)
        return;

    kalSetNetAddress(prGlueInfo, prNetDevPrivate->ucBssIdx);
}

static bool wlanIsOwnedNetdev(const struct net_device *prDev)
{
    const struct net_device_ops *ops;

    if (prDev == NULL)
        return false;

    if (!net_eq(dev_net(prDev), &init_net))
        return false;

    ops = prDev->netdev_ops;
    if (ops == &wlan_netdev_ops)
        return true;
#if CFG_ENABLE_WIFI_DIRECT
    if (ops == &p2p_netdev_ops)
        return true;
#endif
#if CFG_SUPPORT_NAN
    if (ops == &nan_netdev_ops)
        return true;
#endif
    return false;
}

static int netdev_event(struct notifier_block *nb,
                        unsigned long notification,
                        void *ptr)
{
    struct in_ifaddr *ifa = (struct in_ifaddr *)ptr;
    struct net_device *prDev;
    struct GLUE_INFO *prGlueInfo = NULL;

    (void)nb;
    (void)notification;

    if (ifa == NULL || ifa->ifa_dev == NULL)
        return NOTIFY_DONE;

    prDev = ifa->ifa_dev->dev;
    if (!wlanIsOwnedNetdev(prDev))
        return NOTIFY_DONE;

    prGlueInfo = *((struct GLUE_INFO **)netdev_priv(prDev));
    if (prGlueInfo == NULL || prGlueInfo->prAdapter == NULL)
        return NOTIFY_DONE;

    kalSetNetAddressFromInterface(prGlueInfo, prDev, TRUE);
    return NOTIFY_DONE;
}

static int net6dev_event(struct notifier_block *nb,
                         unsigned long notification,
                         void *ptr)
{
    struct inet6_ifaddr *ifa = (struct inet6_ifaddr *)ptr;
    struct net_device *prDev;
    struct GLUE_INFO *prGlueInfo = NULL;

    (void)nb;
    (void)notification;

    if (ifa == NULL || ifa->idev == NULL)
        return NOTIFY_DONE;

    prDev = ifa->idev->dev;
    if (!wlanIsOwnedNetdev(prDev))
        return NOTIFY_DONE;

    prGlueInfo = *((struct GLUE_INFO **)netdev_priv(prDev));
    if (prGlueInfo == NULL || prGlueInfo->prAdapter == NULL)
        return NOTIFY_DONE;

    prGlueInfo->fgIs6Dad = FALSE;
    return NOTIFY_DONE;
}

static int wlan_netdev_notifier_call(struct notifier_block *nb,
                                     unsigned long state,
                                     void *ndev)
{
    struct netdev_notifier_info *dev_notif_info = (struct netdev_notifier_info *)ndev;
    struct net_device *dev = dev_notif_info != NULL ? dev_notif_info->dev : NULL;

    (void)nb;

    if (!wlanIsOwnedNetdev(dev))
        return NOTIFY_DONE;

    g_last_state_str = state < ARRAY_SIZE(apucDebugNetdevState)
        ? apucDebugNetdevState[state]
        : "NETDEV_UNKNOWN";
    g_netdev_notify_logged++;
    return NOTIFY_DONE;
}

static void reset_netdev_counters(void)
{
    g_kal_set_net_addr_iface_calls = 0;
    g_kal_set_net_addr_inner_calls = 0;
    g_last_iface_dev = NULL;
    g_last_state_str = NULL;
    g_netdev_notify_logged = 0;
}

static struct net_device *make_fake_veth(const char *name, const struct net *ns,
                                         const struct net_device_ops *ops)
{
    struct net_device *dev = calloc(1, sizeof(*dev));
    struct fake_veth_priv *vp = calloc(1, sizeof(*vp));
    assert(dev != NULL && vp != NULL);
    strncpy(dev->name, name, sizeof(dev->name) - 1);
    dev->nd_net = ns;
    dev->netdev_ops = ops;
    vp->peer_ptr = (void *)(uintptr_t)0xdeadbeefULL;
    dev->priv_buf = vp;
    return dev;
}

static struct net_device *make_mtk_dev(const char *name, const struct net *ns,
                                       const struct net_device_ops *ops,
                                       struct GLUE_INFO *glue, uint8_t bss_idx)
{
    struct net_device *dev = calloc(1, sizeof(*dev));
    struct NETDEV_PRIVATE_GLUE_INFO *priv = calloc(1, sizeof(*priv));
    assert(dev != NULL && priv != NULL);
    strncpy(dev->name, name, sizeof(dev->name) - 1);
    dev->nd_net = ns;
    dev->netdev_ops = ops;
    priv->prGlueInfo = glue;
    priv->ucBssIdx = bss_idx;
    dev->priv_buf = priv;
    return dev;
}

static void free_dev(struct net_device *dev)
{
    free(dev->priv_buf);
    free(dev);
}

/* =========================================================================
 * Part B: R2 Adaptor Callback, Concurrency Drain, & Unload Cleanup Models
 * ========================================================================= */
enum ENUM_BUF_TYPE {
    ENUM_BUF_TYPE_NVRAM = 0,
    ENUM_BUF_TYPE_DRV_CFG,
    ENUM_BUF_TYPE_FW_CFG,
    ENUM_BUF_TYPE_XONV,
    ENUM_BUF_TYPE_NUM
};

typedef uint8_t (*file_buf_handler)(void *ctx, const char *buf, uint16_t length);
typedef int (*set_p2p_mode_cb)(void *netdev, int mode);

/* Simulates persistent wmt_chrdev_wifi_connac3.ko state across gen4m rmmod/insmod */
struct sim_wmt_adaptor {
    _Atomic(file_buf_handler) buf_handler[ENUM_BUF_TYPE_NUM];
    _Atomic(void *) buf_handler_ctx[ENUM_BUF_TYPE_NUM];
    _Atomic(set_p2p_mode_cb) pf_set_p2p_mode;
};

static struct sim_wmt_adaptor g_adaptor;

static void register_file_buf_handler(file_buf_handler handler, void *handler_ctx, uint8_t ucType)
{
    if (ucType < ENUM_BUF_TYPE_NUM) {
        atomic_store_explicit(&g_adaptor.buf_handler[ucType], handler, memory_order_release);
        atomic_store_explicit(&g_adaptor.buf_handler_ctx[ucType], handler_ctx, memory_order_release);
    }
}

static void register_set_p2p_mode_handler(set_p2p_mode_cb handler)
{
    atomic_store_explicit(&g_adaptor.pf_set_p2p_mode, handler, memory_order_release);
}

/* Simulates gen4m module text residency: calling gen4m text after rmmod aborts immediately! */
static atomic_bool g_gen4m_module_mapped = true;

#define ASSERT_GEN4M_TEXT_MAPPED() do { \
    if (!atomic_load_explicit(&g_gen4m_module_mapped, memory_order_acquire)) { \
        fprintf(stderr, "FATAL UAF/Oops: called gen4m function after module unload!\n"); \
        abort(); \
    } \
} while (0)

static atomic_int g_wlanExiting = 0;
static atomic_int g_wlanFileBufActive = 0;
static atomic_bool g_IsPlatCbsRegistered = false;
static pthread_mutex_t g_PlatCbsMutex = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_plat_reg_count = 0;
static atomic_int g_plat_unreg_count = 0;
static atomic_int g_p2p_unreg_count = 0;
static atomic_int g_connv3_unreg_count = 0;
static atomic_bool g_inject_slow_buf_copy = false;
static atomic_int g_nvram_writes_ok = 0;
static atomic_int g_nvram_writes_rejected = 0;
static atomic_int g_xonv_writes_ok = 0;
static atomic_int g_xonv_writes_rejected = 0;
static uint8_t g_aucNvram[256];
static uint8_t g_aucXonv[64];

static struct {
    bool inited;
    atomic_bool scheduled;
    atomic_bool running;
    pthread_t tid;
    pthread_mutex_t mu;
    pthread_cond_t cv;
} g_pwr_on_notify_work = {
    .inited = false,
    .scheduled = false,
    .running = false,
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .cv = PTHREAD_COND_INITIALIZER,
};

static struct {
    bool inited;
    atomic_bool scheduled;
    atomic_bool running;
    pthread_t tid;
    pthread_mutex_t mu;
    pthread_cond_t cv;
} g_fw_ver_work = {
    .inited = false,
    .scheduled = false,
    .running = false,
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .cv = PTHREAD_COND_INITIALIZER,
};

static void *sim_work_fn(void *arg)
{
    if (arg == &g_pwr_on_notify_work) {
        sleep_us(1500);
        /* Model __wlan_pwr_on_notify -> wlanProbe -> glLoadNvram locking g_PlatCbsMutex.
         * If exitWlan() wrongly held g_PlatCbsMutex across unregister_plat_connsys_cbs(),
         * cancel_work_sync() would ABBA-deadlock right here! */
        pthread_mutex_lock(&g_PlatCbsMutex);
        if (!atomic_load_explicit(&g_IsPlatCbsRegistered, memory_order_acquire) &&
            !atomic_load_explicit(&g_wlanExiting, memory_order_acquire)) {
            atomic_store_explicit(&g_IsPlatCbsRegistered, true, memory_order_release);
        }
        pthread_mutex_unlock(&g_PlatCbsMutex);
        pthread_mutex_lock(&g_pwr_on_notify_work.mu);
        atomic_store(&g_pwr_on_notify_work.running, false);
        pthread_cond_broadcast(&g_pwr_on_notify_work.cv);
        pthread_mutex_unlock(&g_pwr_on_notify_work.mu);
    } else {
        sleep_us(1000);
        pthread_mutex_lock(&g_fw_ver_work.mu);
        atomic_store(&g_fw_ver_work.running, false);
        pthread_cond_broadcast(&g_fw_ver_work.cv);
        pthread_mutex_unlock(&g_fw_ver_work.mu);
    }
    return NULL;
}

static void sim_schedule_pwr_work(void)
{
    assert(g_pwr_on_notify_work.inited);
    pthread_mutex_lock(&g_pwr_on_notify_work.mu);
    if (!atomic_load(&g_pwr_on_notify_work.scheduled)) {
        atomic_store(&g_pwr_on_notify_work.scheduled, true);
        atomic_store(&g_pwr_on_notify_work.running, true);
        int rc = pthread_create(&g_pwr_on_notify_work.tid, NULL, sim_work_fn, &g_pwr_on_notify_work);
        assert(rc == 0);
    }
    pthread_mutex_unlock(&g_pwr_on_notify_work.mu);
}

static void sim_cancel_pwr_work_sync(void)
{
    if (!g_pwr_on_notify_work.inited) {
        fprintf(stderr, "FATAL: cancel_work_sync called on uninitialized pwr_on_notify_work!\n");
        abort();
    }
    pthread_t join_tid;
    bool need_join = false;
    memset(&join_tid, 0, sizeof(join_tid));
    pthread_mutex_lock(&g_pwr_on_notify_work.mu);
    if (atomic_load(&g_pwr_on_notify_work.scheduled)) {
        join_tid = g_pwr_on_notify_work.tid;
        atomic_store(&g_pwr_on_notify_work.scheduled, false);
        need_join = true;
    }
    pthread_mutex_unlock(&g_pwr_on_notify_work.mu);
    if (need_join) {
        pthread_join(join_tid, NULL);
    }
    assert(!atomic_load(&g_pwr_on_notify_work.scheduled));
}

static void sim_schedule_fw_ver_work(void)
{
    assert(g_fw_ver_work.inited);
    pthread_mutex_lock(&g_fw_ver_work.mu);
    if (!atomic_load(&g_fw_ver_work.scheduled)) {
        atomic_store(&g_fw_ver_work.scheduled, true);
        atomic_store(&g_fw_ver_work.running, true);
        int rc = pthread_create(&g_fw_ver_work.tid, NULL, sim_work_fn, &g_fw_ver_work);
        assert(rc == 0);
    }
    pthread_mutex_unlock(&g_fw_ver_work.mu);
}

static void sim_cancel_fw_ver_work_sync(void)
{
    assert(g_fw_ver_work.inited);
    pthread_t join_tid;
    bool need_join = false;
    memset(&join_tid, 0, sizeof(join_tid));
    pthread_mutex_lock(&g_fw_ver_work.mu);
    if (atomic_load(&g_fw_ver_work.scheduled)) {
        join_tid = g_fw_ver_work.tid;
        atomic_store(&g_fw_ver_work.scheduled, false);
        need_join = true;
    }
    pthread_mutex_unlock(&g_fw_ver_work.mu);
    if (need_join) {
        pthread_join(join_tid, NULL);
    }
    assert(!atomic_load(&g_fw_ver_work.scheduled));
}

static void register_plat_connsys_cbs(void)
{
    ASSERT_GEN4M_TEXT_MAPPED();
    atomic_fetch_add(&g_plat_reg_count, 1);
    g_pwr_on_notify_work.inited = true;
}

static void unregister_connv3_cbs(void)
{
    ASSERT_GEN4M_TEXT_MAPPED();
    atomic_fetch_add(&g_connv3_unreg_count, 1);
    if (g_pwr_on_notify_work.inited) {
        sim_cancel_pwr_work_sync();
        g_pwr_on_notify_work.inited = false;
    }
}

static void unregister_plat_connsys_cbs(void)
{
    ASSERT_GEN4M_TEXT_MAPPED();
    atomic_fetch_add(&g_plat_unreg_count, 1);
    unregister_connv3_cbs();
}

static int dummy_p2p_mode_cb(void *netdev, int mode)
{
    ASSERT_GEN4M_TEXT_MAPPED();
    (void)netdev;
    (void)mode;
    return 0;
}

static uint8_t wlanNvramBufHandler(void *ctx, const char *buf, uint16_t length)
{
    ASSERT_GEN4M_TEXT_MAPPED();
    int ret = 0;
    (void)ctx;

    atomic_fetch_add_explicit(&g_wlanFileBufActive, 1, memory_order_acq_rel);
    if (atomic_load_explicit(&g_wlanExiting, memory_order_acquire)) {
        ret = -ENODEV;
        goto out;
    }
    if (buf == NULL || length == 0) {
        ret = -EFAULT;
        goto out;
    }
    if (length > sizeof(g_aucNvram)) {
        ret = -EINVAL;
        goto out;
    }
    if (atomic_load_explicit(&g_inject_slow_buf_copy, memory_order_acquire)) {
        sleep_us(500);
    }
    memcpy(g_aucNvram, buf, length);
#if CFG_MTK_ANDROID_WMT
    pthread_mutex_lock(&g_PlatCbsMutex);
    if (!atomic_load_explicit(&g_IsPlatCbsRegistered, memory_order_acquire) &&
        !atomic_load_explicit(&g_wlanExiting, memory_order_acquire)) {
        register_plat_connsys_cbs();
        atomic_store_explicit(&g_IsPlatCbsRegistered, true, memory_order_release);
    }
    pthread_mutex_unlock(&g_PlatCbsMutex);
#endif
out:
    atomic_fetch_sub_explicit(&g_wlanFileBufActive, 1, memory_order_acq_rel);
    return (uint8_t)ret;
}

static uint8_t wlanXonvBufHandler(void *ctx, const char *buf, uint16_t length)
{
    ASSERT_GEN4M_TEXT_MAPPED();
    int ret = 0;
    (void)ctx;

    atomic_fetch_add_explicit(&g_wlanFileBufActive, 1, memory_order_acq_rel);
    if (atomic_load_explicit(&g_wlanExiting, memory_order_acquire)) {
        ret = -ENODEV;
        goto out;
    }
#if CFG_SUPPORT_XONVRAM
    if (buf == NULL || length == 0) {
        ret = -EFAULT;
        goto out;
    }
    if (length > sizeof(g_aucXonv)) {
        ret = -EINVAL;
        goto out;
    }
    if (atomic_load_explicit(&g_inject_slow_buf_copy, memory_order_acquire)) {
        sleep_us(500);
    }
    memcpy(g_aucXonv, buf, length);
#endif
out:
    atomic_fetch_sub_explicit(&g_wlanFileBufActive, 1, memory_order_acq_rel);
    return (uint8_t)ret;
}

static void wlanUnregisterFileBufHandlers(void)
{
    atomic_store_explicit(&g_wlanExiting, 1, memory_order_release);
#if CFG_WLAN_ASSISTANT_NVRAM
    register_file_buf_handler(NULL, NULL, ENUM_BUF_TYPE_XONV);
    register_file_buf_handler(NULL, NULL, ENUM_BUF_TYPE_NVRAM);
#endif
    uint32_t wait_cnt = 0;
    while (atomic_load_explicit(&g_wlanFileBufActive, memory_order_acquire) > 0 && wait_cnt < 5000U) {
        sleep_us(100);
        wait_cnt++;
    }
    assert(atomic_load_explicit(&g_wlanFileBufActive, memory_order_acquire) == 0);
}

/* =========================================================================
 * Part C: glResetUninit wakeup_source + kthread + work + pending_req Model
 * ========================================================================= */
struct wakeup_source {
    char *name;
    atomic_bool active;
};

static atomic_int g_live_wakeup_sources = 0;

static struct wakeup_source *wakeup_source_register(void *dev, const char *name)
{
    (void)dev;
    struct wakeup_source *ws = calloc(1, sizeof(*ws));
    assert(ws != NULL);
    ws->name = strdup(name);
    assert(ws->name != NULL);
    atomic_store(&ws->active, false);
    atomic_fetch_add(&g_live_wakeup_sources, 1);
    return ws;
}

static void wakeup_source_unregister(struct wakeup_source *ws)
{
    if (ws) {
        free(ws->name);
        free(ws);
        atomic_fetch_sub(&g_live_wakeup_sources, 1);
    }
}

#define KAL_WAKE_LOCK_INIT(_ad, _wl, _name) do { (_wl) = wakeup_source_register(NULL, _name); } while (0)
#define KAL_WAKE_LOCK(_ad, _wl) do { if (_wl) atomic_store(&(_wl)->active, true); } while (0)
#define KAL_WAKE_UNLOCK(_ad, _wl) do { if (_wl) atomic_store(&(_wl)->active, false); } while (0)
#define KAL_WAKE_LOCK_ACTIVE(_ad, _wl) ((_wl) && atomic_load(&(_wl)->active))
#define KAL_WAKE_LOCK_DESTROY(_ad, _wl) do { \
    if (_wl) { \
        wakeup_source_unregister(_wl); \
        (_wl) = NULL; \
    } \
} while (0)

struct reset_pending_req {
    uint32_t flag;
};

struct RESET_STRUCT {
    bool fgIsInitialized;
    atomic_bool halt_flag;
    atomic_bool halt_done;
    struct reset_pending_req *pending_req;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool rst_work_pending;
    pthread_t rst_work_tid;
};

static struct RESET_STRUCT wifi_rst = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .cv = PTHREAD_COND_INITIALIZER,
};
static struct wakeup_source *g_IntrWakeLock = NULL;
static pthread_t g_wlan_reset_thread_tid;
static bool g_has_reset_thread = false;

static void *sim_reset_thread_main(void *arg)
{
    struct RESET_STRUCT *rst = (struct RESET_STRUCT *)arg;
    pthread_mutex_lock(&rst->mu);
    while (!atomic_load(&rst->halt_flag)) {
        /* Touch pending_req if present while running (catches premature kfree!) */
        if (rst->pending_req != NULL) {
            volatile uint32_t f = rst->pending_req->flag;
            (void)f;
        }
        pthread_cond_wait(&rst->cv, &rst->mu);
    }
    atomic_store(&rst->halt_done, true);
    pthread_cond_broadcast(&rst->cv);
    pthread_mutex_unlock(&rst->mu);
    return NULL;
}

static void *sim_rst_work_fn(void *arg)
{
    struct RESET_STRUCT *rst = (struct RESET_STRUCT *)arg;
    (void)rst;
    sleep_us(1000);
    ASSERT_GEN4M_TEXT_MAPPED();
    return NULL;
}

static void glResetInit_sim(bool start_thread, bool hold_wakelock, bool queue_rst_work, bool alloc_pending)
{
    pthread_mutex_lock(&wifi_rst.mu);
    wifi_rst.fgIsInitialized = false;
    atomic_store(&wifi_rst.halt_flag, false);
    atomic_store(&wifi_rst.halt_done, false);
    wifi_rst.pending_req = NULL;
    wifi_rst.rst_work_pending = false;
    pthread_mutex_unlock(&wifi_rst.mu);

    KAL_WAKE_LOCK_INIT(NULL, g_IntrWakeLock, "WLAN Reset");
    if (hold_wakelock) {
        KAL_WAKE_LOCK(NULL, g_IntrWakeLock);
    }
    if (alloc_pending) {
        wifi_rst.pending_req = calloc(1, sizeof(*wifi_rst.pending_req));
        assert(wifi_rst.pending_req != NULL);
        wifi_rst.pending_req->flag = 1U;
    }
    if (queue_rst_work) {
        wifi_rst.rst_work_pending = true;
        int rc = pthread_create(&wifi_rst.rst_work_tid, NULL, sim_rst_work_fn, &wifi_rst);
        assert(rc == 0);
    }
    g_has_reset_thread = start_thread;
    if (start_thread) {
        int rc = pthread_create(&g_wlan_reset_thread_tid, NULL, sim_reset_thread_main, &wifi_rst);
        assert(rc == 0);
    }
    wifi_rst.fgIsInitialized = true;
}

static void glResetUninit_sim(void)
{
    struct RESET_STRUCT *rst = &wifi_rst;

    wifi_rst.fgIsInitialized = false;

    bool need_join_work = false;
    pthread_t work_tid;
    memset(&work_tid, 0, sizeof(work_tid));
    pthread_mutex_lock(&rst->mu);
    if (rst->rst_work_pending) {
        need_join_work = true;
        work_tid = rst->rst_work_tid;
        rst->rst_work_pending = false;
    }
    pthread_mutex_unlock(&rst->mu);
    if (need_join_work) {
        pthread_join(work_tid, NULL);
    }

    if (g_has_reset_thread) {
        pthread_mutex_lock(&rst->mu);
        atomic_store(&rst->halt_flag, true);
        pthread_cond_broadcast(&rst->cv);
        while (!atomic_load(&rst->halt_done)) {
            pthread_cond_wait(&rst->cv, &rst->mu);
        }
        pthread_mutex_unlock(&rst->mu);
        pthread_join(g_wlan_reset_thread_tid, NULL);
        g_has_reset_thread = false;
    }

    if (rst->pending_req) {
        free(rst->pending_req);
        rst->pending_req = NULL;
    }

#if CFG_ENABLE_WAKE_LOCK
    if (KAL_WAKE_LOCK_ACTIVE(NULL, g_IntrWakeLock))
        KAL_WAKE_UNLOCK(NULL, g_IntrWakeLock);
    KAL_WAKE_LOCK_DESTROY(NULL, g_IntrWakeLock);
#endif
}

static void initWlan_sim(bool fail_after_create_wdev, bool register_plat_cbs)
{
    atomic_store_explicit(&g_gen4m_module_mapped, true, memory_order_release);
    atomic_store_explicit(&g_wlanExiting, 0, memory_order_release);
    atomic_store_explicit(&g_wlanFileBufActive, 0, memory_order_release);
    atomic_store_explicit(&g_IsPlatCbsRegistered, false, memory_order_release);

    register_file_buf_handler(wlanXonvBufHandler, NULL, ENUM_BUF_TYPE_XONV);
    register_file_buf_handler(wlanNvramBufHandler, NULL, ENUM_BUF_TYPE_NVRAM);
    register_set_p2p_mode_handler(dummy_p2p_mode_cb);

    g_fw_ver_work.inited = true;

    if (fail_after_create_wdev) {
        /* Matches INIT_WLAN_RETURN rollback in gl_init.c */
        wlanUnregisterFileBufHandlers();
        return;
    }

    glResetInit_sim(true, true, false, true);
    if (register_plat_cbs) {
        register_plat_connsys_cbs();
        atomic_store_explicit(&g_IsPlatCbsRegistered, true, memory_order_release);
    }
}

static void exitWlan_sim(struct GLUE_INFO *prGlueInfo, bool clear_p2p_fallback)
{
    wlanUnregisterFileBufHandlers();

#if CFG_MTK_ANDROID_WMT
    {
        bool need_unreg_plat_cbs = false;

        pthread_mutex_lock(&g_PlatCbsMutex);
        if (atomic_load_explicit(&g_IsPlatCbsRegistered, memory_order_acquire)) {
            atomic_store_explicit(&g_IsPlatCbsRegistered, false, memory_order_release);
            need_unreg_plat_cbs = true;
        }
        pthread_mutex_unlock(&g_PlatCbsMutex);
        if (need_unreg_plat_cbs) {
            unregister_plat_connsys_cbs();
        }
    }
#endif
    glResetUninit_sim();
    if (clear_p2p_fallback) {
        register_set_p2p_mode_handler(NULL);
        atomic_fetch_add(&g_p2p_unreg_count, 1);
    }
    sim_cancel_fw_ver_work_sync();
    g_fw_ver_work.inited = false;
    if (prGlueInfo) {
        prGlueInfo->fgIsRegistered = FALSE;
    }
    /* Simulate kernel freeing module text immediately after exitWlan returns */
    atomic_store_explicit(&g_gen4m_module_mapped, false, memory_order_release);
}

static int sim_wmt_wifi_write_buf(uint8_t type, const char *data, uint16_t len)
{
    file_buf_handler h = atomic_load_explicit(&g_adaptor.buf_handler[type], memory_order_acquire);
    void *ctx = atomic_load_explicit(&g_adaptor.buf_handler_ctx[type], memory_order_acquire);
    if (!h) {
        return -ENOTSUP;
    }
    if (h(ctx, data, len) == 0) {
        return (int)len;
    }
    return -ENOTSUP;
}

struct race_worker_args {
    atomic_bool *stop_flag;
    uint8_t buf_type;
};

static void *concurrent_wmt_writer(void *arg)
{
    struct race_worker_args *wa = (struct race_worker_args *)arg;
    char payload[32] = "MT6639_CAL_DATA";
    while (!atomic_load_explicit(wa->stop_flag, memory_order_acquire)) {
        int rc = sim_wmt_wifi_write_buf(wa->buf_type, payload, (uint16_t)sizeof(payload));
        if (wa->buf_type == ENUM_BUF_TYPE_NVRAM) {
            if (rc > 0)
                atomic_fetch_add(&g_nvram_writes_ok, 1);
            else
                atomic_fetch_add(&g_nvram_writes_rejected, 1);
        } else {
            if (rc > 0)
                atomic_fetch_add(&g_xonv_writes_ok, 1);
            else
                atomic_fetch_add(&g_xonv_writes_rejected, 1);
        }
        sched_yield();
    }
    return NULL;
}

int main(void)
{
    struct net child_net = { .id = 42 };
    struct BSS_INFO bss0 = { .ucBssIdx = 0 };
    struct BSS_INFO bss1 = { .ucBssIdx = 1 };
    struct BSS_INFO bss2 = { .ucBssIdx = 2 };
    struct ADAPTER adapter;
    memset(&adapter, 0, sizeof(adapter));
    adapter.magic = 0x6639ULL;
    adapter.aprBssInfo[0] = &bss0;
    adapter.aprBssInfo[1] = &bss1;
    adapter.aprBssInfo[2] = &bss2;

    struct GLUE_INFO glue = { .prAdapter = &adapter, .fgIsInSuspendMode = FALSE, .fgIs6Dad = TRUE, .fgIsRegistered = TRUE };
    struct GLUE_INFO glue_null_adapter = { .prAdapter = NULL, .fgIsInSuspendMode = FALSE, .fgIs6Dad = TRUE, .fgIsRegistered = TRUE };

    /* 1. Container child netns veth("wlan0") -> exact #613 silicon panic reproducer */
    {
        reset_netdev_counters();
        struct net_device *veth_wlan0 = make_fake_veth("wlan0", &child_net, &veth_netdev_ops);
        struct in_device idev = { .dev = veth_wlan0 };
        struct in_ifaddr ifa = { .ifa_dev = &idev };
        struct inet6_dev idev6 = { .dev = veth_wlan0 };
        struct inet6_ifaddr ifa6 = { .idev = &idev6 };
        struct netdev_notifier_info ninfo = { .dev = veth_wlan0 };

        assert(netdev_event(NULL, 1, &ifa) == NOTIFY_DONE);
        assert(net6dev_event(NULL, 1, &ifa6) == NOTIFY_DONE);
        assert(wlan_netdev_notifier_call(NULL, 1, &ninfo) == NOTIFY_DONE);
        assert(g_kal_set_net_addr_iface_calls == 0);
        assert(g_kal_set_net_addr_inner_calls == 0);
        assert(g_netdev_notify_logged == 0);
        free_dev(veth_wlan0);
    }

    /* 2. init_net fake veth/dummy named wlan0/wlan1/p2p0/ap0/aware0 */
    {
        const char *fake_names[] = { "wlan0", "wlan1", "p2p0", "ap0", "aware0", "eth0" };
        const struct net_device_ops *fake_ops[] = { &veth_netdev_ops, &dummy_netdev_ops, NULL };
        for (size_t i = 0; i < ARRAY_SIZE(fake_names); i++) {
            for (size_t j = 0; j < ARRAY_SIZE(fake_ops); j++) {
                reset_netdev_counters();
                struct net_device *fdev = make_fake_veth(fake_names[i], &init_net, fake_ops[j]);
                struct in_device idev = { .dev = fdev };
                struct in_ifaddr ifa = { .ifa_dev = &idev };
                struct inet6_dev idev6 = { .dev = fdev };
                struct inet6_ifaddr ifa6 = { .idev = &idev6 };
                struct netdev_notifier_info ninfo = { .dev = fdev };

                assert(netdev_event(NULL, 1, &ifa) == NOTIFY_DONE);
                assert(net6dev_event(NULL, 1, &ifa6) == NOTIFY_DONE);
                assert(wlan_netdev_notifier_call(NULL, 1, &ninfo) == NOTIFY_DONE);
                assert(g_kal_set_net_addr_iface_calls == 0);
                assert(g_netdev_notify_logged == 0);
                free_dev(fdev);
            }
        }
    }

    /* 3. Real gen4m wlan0 moved into child netns -> rejected cleanly across ALL 3 notifiers */
    {
        reset_netdev_counters();
        glue.fgIs6Dad = TRUE;
        struct net_device *moved = make_mtk_dev("wlan0", &child_net, &wlan_netdev_ops, &glue, 0);
        struct in_device idev = { .dev = moved };
        struct in_ifaddr ifa = { .ifa_dev = &idev };
        struct inet6_dev idev6 = { .dev = moved };
        struct inet6_ifaddr ifa6 = { .idev = &idev6 };
        struct netdev_notifier_info ninfo = { .dev = moved };
        assert(netdev_event(NULL, 1, &ifa) == NOTIFY_DONE);
        assert(net6dev_event(NULL, 1, &ifa6) == NOTIFY_DONE);
        assert(wlan_netdev_notifier_call(NULL, 1, &ninfo) == NOTIFY_DONE);
        assert(g_kal_set_net_addr_iface_calls == 0);
        assert(glue.fgIs6Dad == TRUE);
        assert(g_netdev_notify_logged == 0);
        free_dev(moved);
    }

    /* 4. wlan_netdev_notifier_call out-of-bounds state + NULL info/dev */
    {
        reset_netdev_counters();
        struct net_device *wlan0 = make_mtk_dev("wlan0", &init_net, &wlan_netdev_ops, &glue, 0);
        struct netdev_notifier_info ninfo = { .dev = wlan0 };
        struct netdev_notifier_info ninfo_null = { .dev = NULL };

        assert(wlan_netdev_notifier_call(NULL, 1, NULL) == NOTIFY_DONE);
        assert(wlan_netdev_notifier_call(NULL, 1, &ninfo_null) == NOTIFY_DONE);
        assert(g_netdev_notify_logged == 0);

        unsigned long oob_states[] = {
            ARRAY_SIZE(apucDebugNetdevState),
            ARRAY_SIZE(apucDebugNetdevState) + 1,
            37UL,
            9999UL,
            ULONG_MAX,
        };
        for (size_t i = 0; i < ARRAY_SIZE(oob_states); i++) {
            g_last_state_str = NULL;
            assert(wlan_netdev_notifier_call(NULL, oob_states[i], &ninfo) == NOTIFY_DONE);
            assert(g_last_state_str != NULL && strcmp(g_last_state_str, "NETDEV_UNKNOWN") == 0);
        }
        assert(wlan_netdev_notifier_call(NULL, 1UL, &ninfo) == NOTIFY_DONE);
        assert(strcmp(g_last_state_str, "NETDEV_UP") == 0);
        free_dev(wlan0);
    }

    /* 5. ALL legitimate gen4m interfaces PASS */
    {
        struct {
            const char *name;
            const struct net_device_ops *ops;
            uint8_t bss_idx;
        } legit[] = {
            { "wlan0",       &wlan_netdev_ops, 0 },
            { "wlan1",       &wlan_netdev_ops, 0 },
            { "p2p0",        &p2p_netdev_ops,  1 },
            { "p2p-wlan0-0", &p2p_netdev_ops,  1 },
            { "ap0",         &p2p_netdev_ops,  1 },
            { "wlan1",       &p2p_netdev_ops,  1 },
            { "aware0",      &nan_netdev_ops,  2 },
        };
        for (size_t i = 0; i < ARRAY_SIZE(legit); i++) {
            reset_netdev_counters();
            glue.fgIs6Dad = TRUE;
            struct net_device *dev = make_mtk_dev(legit[i].name, &init_net, legit[i].ops, &glue, legit[i].bss_idx);
            struct in_device idev = { .dev = dev };
            struct in_ifaddr ifa = { .ifa_dev = &idev };
            struct inet6_dev idev6 = { .dev = dev };
            struct inet6_ifaddr ifa6 = { .idev = &idev6 };
            struct netdev_notifier_info ninfo = { .dev = dev };

            assert(netdev_event(NULL, 1, &ifa) == NOTIFY_DONE);
            assert(g_kal_set_net_addr_iface_calls == 1);
            assert(g_kal_set_net_addr_inner_calls == 1);
            assert(g_last_iface_dev == dev);

            assert(net6dev_event(NULL, 1, &ifa6) == NOTIFY_DONE);
            assert(glue.fgIs6Dad == FALSE);

            assert(wlan_netdev_notifier_call(NULL, 1, &ninfo) == NOTIFY_DONE);
            assert(g_netdev_notify_logged == 1);
            free_dev(dev);
        }
    }

    /* 6. NULL prGlueInfo / prGlueInfo->prAdapter / NULL ifa / invalid ucBssIdx */
    {
        reset_netdev_counters();
        struct net_device *dev_null_glue = make_mtk_dev("wlan0", &init_net, &wlan_netdev_ops, NULL, 0);
        struct net_device *dev_null_adap = make_mtk_dev("wlan0", &init_net, &wlan_netdev_ops, &glue_null_adapter, 0);
        struct net_device *dev_bad_bss = make_mtk_dev("wlan0", &init_net, &wlan_netdev_ops, &glue, MAX_BSSID_NUM + 1);
        struct net_device dev_null_priv;
        memset(&dev_null_priv, 0, sizeof(dev_null_priv));
        strncpy(dev_null_priv.name, "wlan0", sizeof(dev_null_priv.name) - 1);
        dev_null_priv.nd_net = &init_net;
        dev_null_priv.netdev_ops = &wlan_netdev_ops;
        dev_null_priv.priv_buf = NULL;

        struct in_device idev_null_dev = { .dev = NULL };
        struct in_ifaddr ifa_null_idev = { .ifa_dev = NULL };
        struct in_ifaddr ifa_null_dev = { .ifa_dev = &idev_null_dev };

        assert(netdev_event(NULL, 1, NULL) == NOTIFY_DONE);
        assert(netdev_event(NULL, 1, &ifa_null_idev) == NOTIFY_DONE);
        assert(netdev_event(NULL, 1, &ifa_null_dev) == NOTIFY_DONE);

        struct in_device id1 = { .dev = dev_null_glue };
        struct in_ifaddr if1 = { .ifa_dev = &id1 };
        assert(netdev_event(NULL, 1, &if1) == NOTIFY_DONE);
        assert(g_kal_set_net_addr_iface_calls == 0);

        struct in_device id2 = { .dev = dev_null_adap };
        struct in_ifaddr if2 = { .ifa_dev = &id2 };
        assert(netdev_event(NULL, 1, &if2) == NOTIFY_DONE);
        assert(g_kal_set_net_addr_iface_calls == 0);

        struct inet6_dev idev6_null_dev = { .dev = NULL };
        struct inet6_ifaddr ifa6_null_idev = { .idev = NULL };
        struct inet6_ifaddr ifa6_null_dev = { .idev = &idev6_null_dev };
        struct inet6_dev id6_null_glue = { .dev = dev_null_glue };
        struct inet6_ifaddr if6_null_glue = { .idev = &id6_null_glue };
        struct inet6_dev id6_null_adap = { .dev = dev_null_adap };
        struct inet6_ifaddr if6_null_adap = { .idev = &id6_null_adap };

        glue_null_adapter.fgIs6Dad = TRUE;
        assert(net6dev_event(NULL, 1, NULL) == NOTIFY_DONE);
        assert(net6dev_event(NULL, 1, &ifa6_null_idev) == NOTIFY_DONE);
        assert(net6dev_event(NULL, 1, &ifa6_null_dev) == NOTIFY_DONE);
        assert(net6dev_event(NULL, 1, &if6_null_glue) == NOTIFY_DONE);
        assert(net6dev_event(NULL, 1, &if6_null_adap) == NOTIFY_DONE);
        assert(glue_null_adapter.fgIs6Dad == TRUE);

        kalSetNetAddressFromInterface(NULL, dev_null_adap, TRUE);
        kalSetNetAddressFromInterface(&glue_null_adapter, dev_null_adap, TRUE);
        kalSetNetAddressFromInterface(&glue, NULL, TRUE);
        kalSetNetAddressFromInterface(&glue, &dev_null_priv, TRUE);
        kalSetNetAddressFromInterface(&glue, dev_bad_bss, TRUE);
        assert(g_kal_set_net_addr_inner_calls == 0);

        free_dev(dev_null_glue);
        free_dev(dev_null_adap);
        free_dev(dev_bad_bss);
    }

    /* 7. exitWlan() clears XONV & NVRAM buf_handlers + p2p handler -> post-unload /dev/wmtWifi writes return -ENOTSUP without UAF */
    {
        initWlan_sim(false, true);
        assert(atomic_load(&g_adaptor.buf_handler[ENUM_BUF_TYPE_XONV]) == wlanXonvBufHandler);
        assert(atomic_load(&g_adaptor.buf_handler[ENUM_BUF_TYPE_NVRAM]) == wlanNvramBufHandler);
        assert(atomic_load(&g_adaptor.pf_set_p2p_mode) == dummy_p2p_mode_cb);

        exitWlan_sim(&glue, true);

        assert(atomic_load(&g_adaptor.buf_handler[ENUM_BUF_TYPE_XONV]) == NULL);
        assert(atomic_load(&g_adaptor.buf_handler[ENUM_BUF_TYPE_NVRAM]) == NULL);
        assert(atomic_load(&g_adaptor.pf_set_p2p_mode) == NULL);
        assert(glue.fgIsRegistered == FALSE);

        /* Must NOT jump into unmapped gen4m text (ASSERT_GEN4M_TEXT_MAPPED would abort!) */
        char xdata[16] = "XO_DATA";
        char ndata[16] = "NV_DATA";
        assert(sim_wmt_wifi_write_buf(ENUM_BUF_TYPE_XONV, xdata, sizeof(xdata)) == -ENOTSUP);
        assert(sim_wmt_wifi_write_buf(ENUM_BUF_TYPE_NVRAM, ndata, sizeof(ndata)) == -ENOTSUP);
    }

    /* 8. Early unload when g_IsPlatCbsRegistered == FALSE does NOT call unregister_plat_connsys_cbs or touch uninited work */
    {
        atomic_store(&g_plat_reg_count, 0);
        atomic_store(&g_plat_unreg_count, 0);
        atomic_store(&g_connv3_unreg_count, 0);
        g_pwr_on_notify_work.inited = false;
        initWlan_sim(false, false);
        assert(atomic_load(&g_IsPlatCbsRegistered) == false);
        exitWlan_sim(NULL, true);
        assert(atomic_load(&g_plat_unreg_count) == 0);
        assert(atomic_load(&g_connv3_unreg_count) == 0);
        assert(atomic_load(&g_live_wakeup_sources) == 0);
    }

    /* 9. Multi-threaded stress race: 4 concurrent WR-BUF:NVRAM/XONV writers vs exitWlan() drain & no plat_cbs re-reg */
    {
        atomic_store(&g_nvram_writes_ok, 0);
        atomic_store(&g_nvram_writes_rejected, 0);
        atomic_store(&g_xonv_writes_ok, 0);
        atomic_store(&g_xonv_writes_rejected, 0);
        atomic_store(&g_inject_slow_buf_copy, true);

        for (int round = 0; round < 12; round++) {
            initWlan_sim(false, false);
            atomic_store(&g_plat_reg_count, 0);
            atomic_store(&g_plat_unreg_count, 0);

            atomic_bool stop_writers = false;
            pthread_t th[4];
            struct race_worker_args wa[4] = {
                { &stop_writers, ENUM_BUF_TYPE_NVRAM },
                { &stop_writers, ENUM_BUF_TYPE_NVRAM },
                { &stop_writers, ENUM_BUF_TYPE_XONV },
                { &stop_writers, ENUM_BUF_TYPE_XONV },
            };
            for (int k = 0; k < 4; k++) {
                assert(pthread_create(&th[k], NULL, concurrent_wmt_writer, &wa[k]) == 0);
            }
            sleep_us(1200);
            exitWlan_sim(&glue, true);
            /* Writers continue hammering AFTER gen4m text is unmapped to verify zero UAF! */
            sleep_us(500);
            atomic_store(&stop_writers, true);
            for (int k = 0; k < 4; k++) {
                pthread_join(th[k], NULL);
            }

            assert(atomic_load(&g_adaptor.buf_handler[ENUM_BUF_TYPE_XONV]) == NULL);
            assert(atomic_load(&g_adaptor.buf_handler[ENUM_BUF_TYPE_NVRAM]) == NULL);
            assert(atomic_load(&g_wlanFileBufActive) == 0);
            assert(atomic_load(&g_IsPlatCbsRegistered) == false);
            assert(atomic_load(&g_plat_reg_count) == atomic_load(&g_plat_unreg_count));
        }
        atomic_store(&g_inject_slow_buf_copy, false);
        assert(atomic_load(&g_nvram_writes_ok) > 0 && atomic_load(&g_nvram_writes_rejected) > 0);
        assert(atomic_load(&g_xonv_writes_ok) > 0 && atomic_load(&g_xonv_writes_rejected) > 0);
    }

    /* 10. initWlan() failure rollback after wlanCreateWirelessDevice() clears both XONV & NVRAM handlers */
    {
        initWlan_sim(true, false);
        assert(atomic_load(&g_adaptor.buf_handler[ENUM_BUF_TYPE_XONV]) == NULL);
        assert(atomic_load(&g_adaptor.buf_handler[ENUM_BUF_TYPE_NVRAM]) == NULL);
    }

    /* 11. glResetUninit() clears active g_IntrWakeLock, cancels rst_work, halts kthread, frees pending_req, handles NULL kthread */
    {
        atomic_store(&g_gen4m_module_mapped, true);
        glResetInit_sim(true, true, true, true);
        assert(atomic_load(&g_live_wakeup_sources) == 1);
        assert(KAL_WAKE_LOCK_ACTIVE(NULL, g_IntrWakeLock));
        glResetUninit_sim();
        assert(g_IntrWakeLock == NULL);
        assert(atomic_load(&g_live_wakeup_sources) == 0);
        assert(wifi_rst.pending_req == NULL);
        assert(!wifi_rst.rst_work_pending);
        assert(!g_has_reset_thread);

        /* Edge case: NULL kthread + inactive wakelock */
        glResetInit_sim(false, false, false, false);
        assert(atomic_load(&g_live_wakeup_sources) == 1);
        glResetUninit_sim();
        assert(g_IntrWakeLock == NULL);
        assert(atomic_load(&g_live_wakeup_sources) == 0);
    }

    /* 12. unregister_connv3_cbs() and fw_log_wifi_inf_deinit() cancel pending workqueues cleanly, are idempotent, and do not deadlock with g_PlatCbsMutex */
    {
        atomic_store(&g_gen4m_module_mapped, true);
        g_pwr_on_notify_work.inited = true;
        g_fw_ver_work.inited = true;
        sim_schedule_pwr_work();
        sim_schedule_fw_ver_work();
        unregister_connv3_cbs();
        unregister_connv3_cbs();
        sim_cancel_fw_ver_work_sync();
        sim_cancel_fw_ver_work_sync();
        g_fw_ver_work.inited = false;
        assert(!atomic_load(&g_pwr_on_notify_work.scheduled));
        assert(!atomic_load(&g_fw_ver_work.scheduled));

        /* Lock-order regression guard: exitWlan() must unlock g_PlatCbsMutex BEFORE unregister_plat_connsys_cbs() */
        initWlan_sim(false, true);
        sim_schedule_pwr_work();
        exitWlan_sim(&glue, true);
        assert(!atomic_load(&g_pwr_on_notify_work.scheduled));
        assert(atomic_load(&g_IsPlatCbsRegistered) == false);
        assert(atomic_load(&g_live_wakeup_sources) == 0);
    }

    printf("TEST_MT6639_NETNS_AND_UNLOAD_PASS: 12/12 scenarios (6 NetNS + 6 R2 XONV/NVRAM/Race/Reset/Workqueue)\n");
    return 0;
}
