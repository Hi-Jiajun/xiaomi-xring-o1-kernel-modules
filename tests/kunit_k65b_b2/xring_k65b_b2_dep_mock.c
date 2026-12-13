// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only isolated mock provider for the 39 external vendor symbols required
 * to live-load and stress-test ALL 41 real self-built K-6.5b-Batch2 modules
 * (plus paired Batch1 shub_conn_ipc_if.ko) inside 4-core SMP QEMU Linux
 * 6.18.32-4k (synchronous MTE KASAN + KCFI).
 *
 * NEVER shipped in production k65b_b2_kos/.
 */
#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/string.h>
#include <linux/types.h>

#include <mdr_pub.h>
#include <firq.h>
#include <soc/xring/atf_shmem.h>
#include <soc/xring/dfx_switch.h>
#include <soc/xring/display/panel_event_notifier.h>
#include <soc/xring/dmd.h>
#include <soc/xring/sched.h>
#include <soc/xring/securelib/securec.h>
#include <soc/xring/sensorhub/ipc/shub_ipc_drv.h>
#include <soc/xring/sensorhub/shub_boot_prepare.h>
#include <soc/xring/sensorhub/shub_notifier.h>
#include <dt-bindings/xring/platform-specific/ipc_tags_sh_ap.h>
#include <soc/xring/vote_mng.h>
#include <soc/xring/xr_timestamp.h>

/* 1. dmd */
static struct dmd_client g_mock_dmd_client;

struct dmd_client *dmd_register_client(struct dmd_dev *dev)
{
	(void)dev;
	return &g_mock_dmd_client;
}
EXPORT_SYMBOL(dmd_register_client);

int dmd_client_record(struct dmd_client *client, int error_no, const char *fmt, ...)
{
	(void)client;
	(void)error_no;
	(void)fmt;
	return 0;
}
EXPORT_SYMBOL(dmd_client_record);

void dmd_unregister_client(struct dmd_client *dmd_client, struct dmd_dev *dev)
{
	(void)dmd_client;
	(void)dev;
}
EXPORT_SYMBOL(dmd_unregister_client);

/* 2. sched-walt pingpong flags (for xring_thermal.ko walt_thermal.c) */
static atomic_t g_mock_pingpong_flags = ATOMIC_INIT(0);

void set_pingpong_flag(int type)
{
	if (type >= 0 && type < 31)
		atomic_or(BIT(type), &g_mock_pingpong_flags);
}
EXPORT_SYMBOL(set_pingpong_flag);

void clear_pingpong_flag(int type)
{
	if (type >= 0 && type < 31)
		atomic_andnot(BIT(type), &g_mock_pingpong_flags);
}
EXPORT_SYMBOL(clear_pingpong_flag);

/* 3. securelib */
errno_t memcpy_s(void *dest, size_t destMax, const void *src, size_t count)
{
	if (!dest || destMax == 0)
		return EINVAL;
	if (count == 0)
		return EOK;
	if (!src || count > destMax) {
		memset(dest, 0, destMax);
		return ERANGE;
	}
	memcpy(dest, src, count);
	return EOK;
}
EXPORT_SYMBOL(memcpy_s);

errno_t memset_s(void *dest, size_t destMax, int c, size_t count)
{
	if (!dest || destMax == 0)
		return EINVAL;
	if (count > destMax) {
		memset(dest, c, destMax);
		return ERANGE;
	}
	memset(dest, c, count);
	return EOK;
}
EXPORT_SYMBOL(memset_s);

int snprintf_s(char *strDest, size_t destMax, size_t count, const char *format, ...)
{
	va_list args;
	size_t lim;
	int ret;

	if (!strDest || !format || destMax == 0)
		return -1;
	lim = (count + 1 < destMax) ? (count + 1) : destMax;
	va_start(args, format);
	ret = vsnprintf(strDest, lim, format, args);
	va_end(args);
	return ret;
}
EXPORT_SYMBOL(snprintf_s);

errno_t strcat_s(char *strDest, size_t destMax, const char *strSrc)
{
	size_t dlen, slen;

	if (!strDest || !strSrc || destMax == 0)
		return EINVAL;
	dlen = strnlen(strDest, destMax);
	if (dlen >= destMax)
		return EINVAL;
	slen = strlen(strSrc);
	if (slen >= destMax - dlen) {
		strDest[0] = '\0';
		return ERANGE;
	}
	memcpy(strDest + dlen, strSrc, slen + 1);
	return EOK;
}
EXPORT_SYMBOL(strcat_s);

/* 4. shub_boot_prepare notifiers */
static BLOCKING_NOTIFIER_HEAD(g_mock_sh_reset_nh);
static BLOCKING_NOTIFIER_HEAD(g_mock_sh_recovery_nh);
static ATOMIC_NOTIFIER_HEAD(g_mock_sh_boot_nh);

int sh_reset_notifier_register(struct notifier_block *nb)
{
	return nb ? blocking_notifier_chain_register(&g_mock_sh_reset_nh, nb) : -EINVAL;
}
EXPORT_SYMBOL(sh_reset_notifier_register);

int sh_reset_notifier_unregister(struct notifier_block *nb)
{
	return nb ? blocking_notifier_chain_unregister(&g_mock_sh_reset_nh, nb) : -EINVAL;
}
EXPORT_SYMBOL(sh_reset_notifier_unregister);

int sh_reset_notifier_call_chain(unsigned long value)
{
	return blocking_notifier_call_chain(&g_mock_sh_reset_nh, value, NULL);
}
EXPORT_SYMBOL(sh_reset_notifier_call_chain);

int sh_recovery_notifier_register(struct notifier_block *nb)
{
	return nb ? blocking_notifier_chain_register(&g_mock_sh_recovery_nh, nb) : -EINVAL;
}
EXPORT_SYMBOL(sh_recovery_notifier_register);

int sh_recovery_notifier_unregister(struct notifier_block *nb)
{
	return nb ? blocking_notifier_chain_unregister(&g_mock_sh_recovery_nh, nb) : -EINVAL;
}
EXPORT_SYMBOL(sh_recovery_notifier_unregister);

int sh_recovery_notifier_call_chain(unsigned long value)
{
	return blocking_notifier_call_chain(&g_mock_sh_recovery_nh, value, NULL);
}
EXPORT_SYMBOL(sh_recovery_notifier_call_chain);

int shub_boot_atomic_notifier_call_chain(unsigned long value)
{
	return atomic_notifier_call_chain(&g_mock_sh_boot_nh, value, NULL);
}
EXPORT_SYMBOL(shub_boot_atomic_notifier_call_chain);

struct sh_bsp_dts *shub_get_bsp_dts(void)
{
	return NULL;
}
EXPORT_SYMBOL(shub_get_bsp_dts);

/* 5. xr_dfx / mdr / noc */
bool is_switch_on(u32 switch_name)
{
	(void)switch_name;
	return false;
}
EXPORT_SYMBOL(is_switch_on);

u32 mdr_register_exception(struct mdr_exception_info_s *e)
{
	return e ? e->e_modid_end : 0;
}
EXPORT_SYMBOL(mdr_register_exception);

int mdr_unregister_exception(u32 modid)
{
	(void)modid;
	return 0;
}
EXPORT_SYMBOL(mdr_unregister_exception);

int mdr_register_module_ops(u64 coreid, struct mdr_module_ops *ops,
			    struct mdr_register_module_result *retinfo)
{
	(void)coreid;
	(void)ops;
	if (retinfo)
		memset(retinfo, 0, sizeof(*retinfo));
	return 0;
}
EXPORT_SYMBOL(mdr_register_module_ops);

int mdr_unregister_module_ops(u64 coreid)
{
	(void)coreid;
	return 0;
}
EXPORT_SYMBOL(mdr_unregister_module_ops);

void mdr_system_error(u32 modid, u32 arg1, u32 arg2)
{
	(void)modid;
	(void)arg1;
	(void)arg2;
}
EXPORT_SYMBOL(mdr_system_error);

void mdr_syserr_process_for_ap(u32 modid, u64 arg1, u64 arg2)
{
	(void)modid;
	(void)arg1;
	(void)arg2;
}
EXPORT_SYMBOL(mdr_syserr_process_for_ap);

int noc_register_exception(struct mdr_exception_info_s *e)
{
	(void)e;
	return 0;
}
EXPORT_SYMBOL(noc_register_exception);

int noc_unregister_exception(struct mdr_exception_info_s *e)
{
	(void)e;
	return 0;
}
EXPORT_SYMBOL(noc_unregister_exception);

/* 6. xr_firq */
int firq_sh_recv_cb_register(int chan, firq_recv_callback_t recv_callback)
{
	(void)chan;
	(void)recv_callback;
	return 0;
}
EXPORT_SYMBOL(firq_sh_recv_cb_register);

int firq_sh_recv_cb_unregister(int chan)
{
	(void)chan;
	return 0;
}
EXPORT_SYMBOL(firq_sh_recv_cb_unregister);

/* 7. xr_timestamp */
ktime_t xr_timestamp_gettime(void)
{
	return ktime_get();
}
EXPORT_SYMBOL(xr_timestamp_gettime);

/* 8. xr_vote_mng */
struct vote_mng *vote_mng_get(struct device *dev, const char *con_id)
{
	(void)dev;
	(void)con_id;
	return ERR_PTR(-ENODEV);
}
EXPORT_SYMBOL(vote_mng_get);

int vote_mng_put(struct device *dev, struct vote_mng *core)
{
	(void)dev;
	(void)core;
	return 0;
}
EXPORT_SYMBOL(vote_mng_put);

int vote_mng_mode2_result_dump(struct vote_mng *votemng, struct vote_mng_mode2_result *res)
{
	(void)votemng;
	if (res)
		memset(res, 0, sizeof(*res));
	return 0;
}
EXPORT_SYMBOL(vote_mng_mode2_result_dump);

int vote_mng_msg_send(struct vote_mng *vote_mng, uint32_t *data, uint32_t size, uint32_t sync)
{
	(void)vote_mng;
	(void)data;
	(void)size;
	(void)sync;
	return 0;
}
EXPORT_SYMBOL(vote_mng_msg_send);

int vote_mng_vote_dmd(struct vote_mng *vote_mng, uint32_t ch, uint32_t dmd)
{
	(void)vote_mng;
	(void)ch;
	(void)dmd;
	return 0;
}
EXPORT_SYMBOL(vote_mng_vote_dmd);

int vote_mng_vote_max(struct vote_mng *vote_mng, uint32_t ch, uint32_t max)
{
	(void)vote_mng;
	(void)ch;
	(void)max;
	return 0;
}
EXPORT_SYMBOL(vote_mng_vote_max);

int vote_mng_vote_min(struct vote_mng *vote_mng, uint32_t ch, uint32_t min)
{
	(void)vote_mng;
	(void)ch;
	(void)min;
	return 0;
}
EXPORT_SYMBOL(vote_mng_vote_min);

int vote_mng_vote_onoff(struct vote_mng *vote_mng, uint32_t ch, uint32_t onoff)
{
	(void)vote_mng;
	(void)ch;
	(void)onoff;
	return 0;
}
EXPORT_SYMBOL(vote_mng_vote_onoff);

/* 9. xring-drm panel event notifier */
static int g_mock_panel_cookie;

void *xring_panel_event_notifier_register(
	enum xring_panel_event_tag tag,
	enum xring_panel_event_client client,
	struct device_node *panel_node,
	xring_panel_event_handler handler,
	void *priv)
{
	(void)tag;
	(void)client;
	(void)panel_node;
	(void)handler;
	(void)priv;
	return &g_mock_panel_cookie;
}
EXPORT_SYMBOL(xring_panel_event_notifier_register);

void xring_panel_event_notifier_unregister(void *cookie)
{
	(void)cookie;
}
EXPORT_SYMBOL(xring_panel_event_notifier_unregister);

/* 10. atf_shmem QEMU-only stub (real atf_shmem.ko issues raw EL3 smc #0 in module_init) */
s32 get_atf_shm_size(u64 *size)
{
	if (!size)
		return -EINVAL;
	*size = 0;
	return -ENODEV;
}
EXPORT_SYMBOL(get_atf_shm_size);

s32 smc_shm_mode(u64 fid, char *addr, size_t size, enum shmem_type shmem_type, u64 x4)
{
	(void)fid;
	(void)addr;
	(void)size;
	(void)shmem_type;
	(void)x4;
	return -ENODEV;
}
EXPORT_SYMBOL(smc_shm_mode);

/* 11. shub_ipc_drv QEMU-only stub (real shub_ipc_drv.ko ioremaps 0x45310000 reserved DDR carveout,
 *     which overlaps QEMU virt system RAM 0x40000000..0xc0000000 and triggers arch/arm64 WARN_ON).
 *     Captures TAG_SH_CONNECTIVITY callback so live_probe exercises shub_conn_ipc_if <-> gps_scp loopback!
 */
static DEFINE_SPINLOCK(g_mock_shub_cb_lock);
static ipc_notifier_callback_t g_mock_conn_cb;
static void *g_mock_conn_arg;

int sh_ipc_send_msg_sync(u8 vc_id, u16 tag, u8 cmd, void *msg, u16 msg_size)
{
	(void)vc_id; (void)tag; (void)cmd; (void)msg; (void)msg_size;
	return 0;
}
EXPORT_SYMBOL(sh_ipc_send_msg_sync);

int sh_ipc_send_msg_async(u8 vc_id, u16 tag, u8 cmd, void *msg, u16 msg_size,
			  void (*complete)(int result, void *arg), void *arg)
{
	(void)vc_id; (void)tag; (void)cmd; (void)msg; (void)msg_size;
	(void)complete; (void)arg;
	return 0;
}
EXPORT_SYMBOL(sh_ipc_send_msg_async);

int sh_ipc_send_with_resp_msg(u8 vc_id, u16 tag, u8 cmd, void *msg, u16 msg_size,
			      void *rx_buff, u16 rx_len)
{
	(void)vc_id; (void)tag; (void)cmd; (void)msg; (void)msg_size;
	if (rx_buff && rx_len > 0)
		memset(rx_buff, 0, rx_len);
	return 0;
}
EXPORT_SYMBOL(sh_ipc_send_with_resp_msg);

int sh_register_recv_notifier(u8 vc_id, u16 tag, struct ipc_notifier_info *notify_info)
{
	unsigned long flags;

	(void)vc_id;
	if (tag == TAG_SH_CONNECTIVITY && notify_info) {
		spin_lock_irqsave(&g_mock_shub_cb_lock, flags);
		g_mock_conn_cb = notify_info->callback;
		g_mock_conn_arg = notify_info->arg;
		spin_unlock_irqrestore(&g_mock_shub_cb_lock, flags);
	}
	return 0;
}
EXPORT_SYMBOL(sh_register_recv_notifier);

int sh_unregister_recv_notifier(u8 vc_id, u16 tag, struct ipc_notifier_info *notify_info)
{
	unsigned long flags;

	(void)vc_id;
	(void)notify_info;
	if (tag == TAG_SH_CONNECTIVITY) {
		spin_lock_irqsave(&g_mock_shub_cb_lock, flags);
		g_mock_conn_cb = NULL;
		g_mock_conn_arg = NULL;
		spin_unlock_irqrestore(&g_mock_shub_cb_lock, flags);
	}
	return 0;
}
EXPORT_SYMBOL(sh_unregister_recv_notifier);

struct ipc_shm *sh_ipc_get_shm(struct ipc_shm_pkt *shm_pkt)
{
	(void)shm_pkt;
	return NULL;
}
EXPORT_SYMBOL(sh_ipc_get_shm);

int xring_b2_mock_inject_shub_conn_cmd(u8 module, u8 req_cmd)
{
	unsigned long flags;
	ipc_notifier_callback_t cb;
	void *arg;
	u8 raw_cmd = (u8)(((module & 0x0FU) << 4) | (req_cmd & 0x0FU));

	spin_lock_irqsave(&g_mock_shub_cb_lock, flags);
	cb = g_mock_conn_cb;
	arg = g_mock_conn_arg;
	spin_unlock_irqrestore(&g_mock_shub_cb_lock, flags);
	if (!cb)
		return -ENODEV;
	return cb(NULL, TAG_SH_CONNECTIVITY, raw_cmd, arg);
}
EXPORT_SYMBOL(xring_b2_mock_inject_shub_conn_cmd);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Isolated QEMU-only external vendor symbol mock for K-6.5b-Batch2");
