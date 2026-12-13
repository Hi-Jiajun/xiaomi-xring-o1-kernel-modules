// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only isolated mock provider of external vendor symbols required to load
 * and stress-test ALL 17 real self-built K-6.5b-Batch1 modules inside 4-core SMP
 * QEMU Linux 6.18.32-4k (synchronous MTE KASAN + KCFI).
 *
 * NEVER shipped in production k65b_b1_kos/.
 */
#include <linux/dma-buf.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/vmalloc.h>

#include <mdr_pub.h>
#include <soc/xring/atf_shmem.h>
#include <soc/xring/ipc/xr_rproc.h>
#include <soc/xring/ocm_wrapper.h>
#include <soc/xring/perf_actuator.h>
#include <soc/xring/securelib/securec.h>
#include <soc/xring/sensorhub/app_router/shub_app_router.h>
#include <soc/xring/sensorhub/ipc/shub_ipc_drv.h>
#include <soc/xring/sensorhub/shub_notifier.h>
#include <soc/xring/vote_mng.h>
#include <soc/xring/xr_dmabuf_helper.h>
#include <soc/xring/xr_timestamp.h>
#include <soc/xring/xring_smmu_wrapper.h>
#include <tee_drv.h>

#define CREATE_TRACE_POINTS
#include <soc/xring/xr_clk_trace.h>
EXPORT_TRACEPOINT_SYMBOL_GPL(clock_set_rate);

/* 1. xr_timestamp */
ktime_t xr_timestamp_gettime(void)
{
	return ktime_get();
}
EXPORT_SYMBOL(xr_timestamp_gettime);

u64 xr_timestamp_getcount(void)
{
	return ktime_get_ns();
}
EXPORT_SYMBOL(xr_timestamp_getcount);

u64 xr_timestamp_count2ns(u64 count)
{
	return count;
}
EXPORT_SYMBOL(xr_timestamp_count2ns);

/* 2. atf_shmem */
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

/* 3. vote_mng */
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

int vote_mng_mode2_get_dmd(struct vote_mng *vote_mng, uint32_t ch, uint32_t *val)
{
	(void)vote_mng;
	(void)ch;
	if (val)
		*val = 0;
	return 0;
}
EXPORT_SYMBOL(vote_mng_mode2_get_dmd);

int vote_mng_vote_dmd(struct vote_mng *vote_mng, uint32_t ch, uint32_t dmd)
{
	(void)vote_mng;
	(void)ch;
	(void)dmd;
	return 0;
}
EXPORT_SYMBOL(vote_mng_vote_dmd);

/* 4. securelib */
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

int sscanf_s(const char *buffer, const char *format, ...)
{
	if (!buffer || !format)
		return -1;
	return 0;
}
EXPORT_SYMBOL(sscanf_s);

errno_t strncpy_s(char *strDest, size_t destMax, const char *strSrc, size_t count)
{
	size_t n;

	if (!strDest || !strSrc || destMax == 0)
		return EINVAL;
	n = strnlen(strSrc, count);
	if (n >= destMax) {
		strDest[0] = '\0';
		return ERANGE;
	}
	memcpy(strDest, strSrc, n);
	strDest[n] = '\0';
	return EOK;
}
EXPORT_SYMBOL(strncpy_s);

/* 5. SensorHub IPC & recovery & app_router */
int sh_ipc_send_msg_sync(u8 vc_id, u16 tag, u8 cmd, void *msg, u16 msg_size)
{
	(void)vc_id;
	(void)tag;
	(void)cmd;
	(void)msg;
	(void)msg_size;
	return 0;
}
EXPORT_SYMBOL(sh_ipc_send_msg_sync);

int sh_register_recv_notifier(u8 vc_id, u16 tag, struct ipc_notifier_info *notify_info)
{
	(void)vc_id;
	(void)tag;
	(void)notify_info;
	return 0;
}
EXPORT_SYMBOL(sh_register_recv_notifier);

int sh_unregister_recv_notifier(u8 vc_id, u16 tag, struct ipc_notifier_info *notify_info)
{
	(void)vc_id;
	(void)tag;
	(void)notify_info;
	return 0;
}
EXPORT_SYMBOL(sh_unregister_recv_notifier);

int sh_recovery_notifier_register(struct notifier_block *nb)
{
	(void)nb;
	return 0;
}
EXPORT_SYMBOL(sh_recovery_notifier_register);

int sh_recovery_notifier_unregister(struct notifier_block *nb)
{
	(void)nb;
	return 0;
}
EXPORT_SYMBOL(sh_recovery_notifier_unregister);

int app_router_notify_exit(unsigned int index)
{
	(void)index;
	return 0;
}
EXPORT_SYMBOL(app_router_notify_exit);

/* 6. MDR / DFX (returns valid non-NULL buffer sized cleanly for edr-event init) */
static u8 g_mock_mdr_area[PAGE_SIZE * 4];

void *mdr_map(phys_addr_t paddr, size_t size)
{
	(void)paddr;
	(void)size;
	return g_mock_mdr_area;
}
EXPORT_SYMBOL(mdr_map);

u32 mdr_register_exception(struct mdr_exception_info_s *e)
{
	return e ? (e->e_modid ? e->e_modid : 1U) : 0U;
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
	if (!ops || !retinfo)
		return -EINVAL;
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

/* 7. perf_actuator (tracks mali_kbase smart_gaming registration!) */
static atomic_t g_perf_act_reg_cnt = ATOMIC_INIT(0);

int register_perf_actuator(unsigned int cmd, PERF_ACTUATOR_FUNC func)
{
	(void)cmd;
	if (!func)
		return -EINVAL;
	atomic_inc(&g_perf_act_reg_cnt);
	return 0;
}
EXPORT_SYMBOL_GPL(register_perf_actuator);

int unregister_perf_actuator(unsigned int cmd)
{
	(void)cmd;
	atomic_dec(&g_perf_act_reg_cnt);
	return 0;
}
EXPORT_SYMBOL_GPL(unregister_perf_actuator);

int xring_k65b_mock_perf_act_count(void)
{
	return atomic_read(&g_perf_act_reg_cnt);
}
EXPORT_SYMBOL_GPL(xring_k65b_mock_perf_act_count);

/* 8. xr_dmabuf_helper & OCM */
long long xr_dmabuf_get_headersize(struct dma_buf *dmabuf)
{
	(void)dmabuf;
	return 0;
}
EXPORT_SYMBOL(xr_dmabuf_get_headersize);

u64 xr_dmabuf_helper_get_sfd(struct dma_buf *dmabuf)
{
	(void)dmabuf;
	return 0;
}
EXPORT_SYMBOL(xr_dmabuf_helper_get_sfd);

int xr_dmabuf_kernel_account(struct dma_buf *dmabuf, enum xr_dmabuf_kernel_type type)
{
	(void)dmabuf;
	(void)type;
	return 0;
}
EXPORT_SYMBOL_GPL(xr_dmabuf_kernel_account);

int xr_dmabuf_kernel_unaccount(struct dma_buf *dmabuf, enum xr_dmabuf_kernel_type type)
{
	(void)dmabuf;
	(void)type;
	return 0;
}
EXPORT_SYMBOL_GPL(xr_dmabuf_kernel_unaccount);

struct ocm_buffer *ocm_buf_get(int fd)
{
	(void)fd;
	return ERR_PTR(-ENODEV);
}
EXPORT_SYMBOL(ocm_buf_get);

void ocm_buf_put(int fd)
{
	(void)fd;
}
EXPORT_SYMBOL(ocm_buf_put);

/* 9. xr_rproc IPC */
int xr_rproc_send_sync(unsigned int ipc_id, unsigned int *tx_buffer, unsigned int len)
{
	(void)ipc_id;
	(void)tx_buffer;
	(void)len;
	return -ENODEV;
}
EXPORT_SYMBOL(xr_rproc_send_sync);

int xr_rproc_fast_ack_recv_register(unsigned int ipc_id, fast_ack_callback_t cb, void *arg)
{
	(void)ipc_id;
	(void)cb;
	(void)arg;
	return 0;
}
EXPORT_SYMBOL(xr_rproc_fast_ack_recv_register);

int xr_rproc_fast_ack_recv_unregister(unsigned int ipc_id)
{
	(void)ipc_id;
	return 0;
}
EXPORT_SYMBOL(xr_rproc_fast_ack_recv_unregister);

/* 10. xring_smmu_wrapper (5-arg CONFIG_XRING_SMMU_DOMAIN_SHARE=1) */
int xring_smmu_tcu_ctrl(struct device *dev, enum xring_smmu_tcu_option option)
{
	(void)dev;
	(void)option;
	return 0;
}
EXPORT_SYMBOL(xring_smmu_tcu_ctrl);

int xring_smmu_tbu_ctrl(struct device *dev, char *tbu_name, enum xring_smmu_tbu_option option)
{
	(void)dev;
	(void)tbu_name;
	(void)option;
	return 0;
}
EXPORT_SYMBOL(xring_smmu_tbu_ctrl);

int xring_smmu_sid_set(struct device *dev, char *sid_name, int sid, int ssid, int ssidv)
{
	(void)dev;
	(void)sid_name;
	(void)sid;
	(void)ssid;
	(void)ssidv;
	return 0;
}
EXPORT_SYMBOL(xring_smmu_sid_set);

/* 11. MITEE TEE client */
struct tee_context *tee_client_open_context(
		struct tee_context *start,
		int (*match)(struct tee_ioctl_version_data *, const void *),
		const void *data, struct tee_ioctl_version_data *vers)
{
	(void)start;
	(void)match;
	(void)data;
	(void)vers;
	return ERR_PTR(-ENODEV);
}
EXPORT_SYMBOL_GPL(tee_client_open_context);

void tee_client_close_context(struct tee_context *ctx)
{
	(void)ctx;
}
EXPORT_SYMBOL_GPL(tee_client_close_context);

int tee_client_open_session(struct tee_context *ctx,
			    struct tee_ioctl_open_session_arg *arg,
			    struct tee_param *param)
{
	(void)ctx;
	(void)arg;
	(void)param;
	return -ENODEV;
}
EXPORT_SYMBOL_GPL(tee_client_open_session);

int tee_client_close_session(struct tee_context *ctx, u32 session)
{
	(void)ctx;
	(void)session;
	return 0;
}
EXPORT_SYMBOL_GPL(tee_client_close_session);

int tee_client_invoke_func(struct tee_context *ctx,
			   struct tee_ioctl_invoke_arg *arg,
			   struct tee_param *param)
{
	(void)ctx;
	(void)arg;
	(void)param;
	return -ENODEV;
}
EXPORT_SYMBOL_GPL(tee_client_invoke_func);

struct tee_shm *tee_shm_register(struct tee_context *ctx, unsigned long addr,
				 size_t length, u32 flags)
{
	(void)ctx;
	(void)addr;
	(void)length;
	(void)flags;
	return ERR_PTR(-ENODEV);
}
EXPORT_SYMBOL_GPL(tee_shm_register);

void tee_shm_free(struct tee_shm *shm)
{
	(void)shm;
}
EXPORT_SYMBOL_GPL(tee_shm_free);

/* 12. hwid (OS4.0.5.0 string hw_version matching entry05 distinct_hwid) */
uint32_t get_hw_id_value(void)
{
	return 0U;
}
EXPORT_SYMBOL(get_hw_id_value);

const char *get_hw_version(void)
{
	return "1.2.0";
}
EXPORT_SYMBOL(get_hw_version);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only isolated vendor symbol mock for K-6.5b-Batch1");
