// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only isolated mock provider of external vendor symbols required to load
 * and 20-cycle LIFO insmod/rmmod stress-test all 14 real self-built K-6 modules
 * inside 4-core SMP QEMU Linux 6.18.32-4k (synchronous MTE KASAN + KCFI).
 *
 * NEVER shipped in production k6_kos/.
 */
#include <drm/display/drm_dp_helper.h>
#include <linux/dma-buf.h>
#include <linux/errno.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/types.h>

#include <mca/common/mca_log.h>
#include <mca/protocol/protocol_pd_class.h>
#include <mdr_pub.h>
#include <soc/xring/atf_shmem.h>
#include <soc/xring/ddr_devfreq.h>
#include <soc/xring/ddr_vote_dev.h>
#include <soc/xring/dfx_switch.h>
#include <soc/xring/doze.h>
#include <soc/xring/efuse.h>
#include <soc/xring/flowctrl.h>
#include <soc/xring/fsa4480-i2c.h>
#include <soc/xring/securelib/securec.h>
#include <soc/xring/sensorhub/ipc/shub_ipc_drv.h>
#include <soc/xring/vote_mng.h>
#include <soc/xring/xr-clk-provider.h>
#include <soc/xring/xr_dmabuf_helper.h>
#include <soc/xring/xr_timestamp.h>
#include <soc/xring/xring_smmu_wrapper.h>
#include <tee_drv.h>

/* 1. MCA log & PD class */
void __mca_log_err(const char *format, ...)
{
	(void)format;
}
EXPORT_SYMBOL(__mca_log_err);

int protocol_class_pd_get_has_dp(unsigned int port_num, bool *has_dp)
{
	(void)port_num;
	if (!has_dp)
		return -EINVAL;
	*has_dp = false;
	return 0;
}
EXPORT_SYMBOL(protocol_class_pd_get_has_dp);

int protocol_class_pd_get_typec_cc_orientation(unsigned int port_num, int *cc_orientation)
{
	(void)port_num;
	if (!cc_orientation)
		return -EINVAL;
	*cc_orientation = 0;
	return 0;
}
EXPORT_SYMBOL(protocol_class_pd_get_typec_cc_orientation);

/* 2. efuse & atf_shmem */
ssize_t bl31_efuse_read(u32 filed_id, u32 data_len, u8 *data)
{
	(void)filed_id;
	if (data && data_len > 0)
		memset(data, 0, data_len);
	return -ENODEV;
}
EXPORT_SYMBOL(bl31_efuse_read);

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

/* 3. DDR devfreq / vote / clock / doze / flowctrl / fsa4480 */
int ddr_get_cur_bandwidth(unsigned long *bandwidth_mbytes_ps)
{
	if (!bandwidth_mbytes_ps)
		return -EINVAL;
	*bandwidth_mbytes_ps = 0;
	return 0;
}
EXPORT_SYMBOL(ddr_get_cur_bandwidth);

int ddr_get_max_bandwidth(unsigned long *bandwidth_mbytes_ps)
{
	if (!bandwidth_mbytes_ps)
		return -EINVAL;
	*bandwidth_mbytes_ps = 0;
	return 0;
}
EXPORT_SYMBOL(ddr_get_max_bandwidth);

int ddr_vote_dev_request(unsigned int vote_ch, unsigned int vote_type, unsigned int vote_val)
{
	(void)vote_ch;
	(void)vote_type;
	(void)vote_val;
	return 0;
}
EXPORT_SYMBOL(ddr_vote_dev_request);

int get_dvfs_ok_tout_info(char *buf, unsigned int buf_size)
{
	if (buf && buf_size > 0)
		buf[0] = '\0';
	return 0;
}
EXPORT_SYMBOL(get_dvfs_ok_tout_info);

int dpu_ppll2_vote_bypass(unsigned int flag)
{
	(void)flag;
	return 0;
}
EXPORT_SYMBOL_GPL(dpu_ppll2_vote_bypass);

int get_dpu_avs_volt(unsigned int volt_level, uint8_t *dac_code)
{
	(void)volt_level;
	if (!dac_code)
		return -EINVAL;
	*dac_code = 0;
	return 0;
}
EXPORT_SYMBOL_GPL(get_dpu_avs_volt);

int media_dvs_is_low_temperature(void)
{
	return NORMAL_TEMPRATURE;
}
EXPORT_SYMBOL_GPL(media_dvs_is_low_temperature);

int sys_state_doz2nor_vote(unsigned int voter)
{
	(void)voter;
	return 0;
}
EXPORT_SYMBOL(sys_state_doz2nor_vote);

int sys_state_doz2nor_unvote(unsigned int voter)
{
	(void)voter;
	return 0;
}
EXPORT_SYMBOL(sys_state_doz2nor_unvote);

int xring_flowctrl_usb_qos_cfg(bool usb_audio_mode)
{
	(void)usb_audio_mode;
	return 0;
}
EXPORT_SYMBOL(xring_flowctrl_usb_qos_cfg);

int fsa4480_switch_event_set(enum fsa_function event)
{
	(void)event;
	return 0;
}
EXPORT_SYMBOL_GPL(fsa4480_switch_event_set);

/* 4. drm_display_helper DP stubs */
int drm_dp_aux_register(struct drm_dp_aux *aux)
{
	(void)aux;
	return 0;
}
EXPORT_SYMBOL(drm_dp_aux_register);

void drm_dp_aux_unregister(struct drm_dp_aux *aux)
{
	(void)aux;
}
EXPORT_SYMBOL(drm_dp_aux_unregister);

bool drm_dp_channel_eq_ok(const u8 link_status[DP_LINK_STATUS_SIZE], int lane_count)
{
	(void)link_status;
	(void)lane_count;
	return false;
}
EXPORT_SYMBOL(drm_dp_channel_eq_ok);

bool drm_dp_clock_recovery_ok(const u8 link_status[DP_LINK_STATUS_SIZE], int lane_count)
{
	(void)link_status;
	(void)lane_count;
	return false;
}
EXPORT_SYMBOL(drm_dp_clock_recovery_ok);

ssize_t drm_dp_dpcd_read(struct drm_dp_aux *aux, unsigned int offset, void *buffer, size_t size)
{
	(void)aux;
	(void)offset;
	if (buffer && size > 0)
		memset(buffer, 0, size);
	return -ENODEV;
}
EXPORT_SYMBOL(drm_dp_dpcd_read);

int drm_dp_dpcd_read_link_status(struct drm_dp_aux *aux, u8 status[DP_LINK_STATUS_SIZE])
{
	(void)aux;
	if (status)
		memset(status, 0, DP_LINK_STATUS_SIZE);
	/* Linux 6.18 returns 0 on 6-byte success, -EPROTO on short read, or negative errno. */
	return -ENODEV;
}
EXPORT_SYMBOL(drm_dp_dpcd_read_link_status);

ssize_t drm_dp_dpcd_write(struct drm_dp_aux *aux, unsigned int offset, void *buffer, size_t size)
{
	(void)aux;
	(void)offset;
	(void)buffer;
	(void)size;
	return -ENODEV;
}
EXPORT_SYMBOL(drm_dp_dpcd_write);

u8 drm_dp_dsc_sink_line_buf_depth(const u8 dsc_dpcd[DP_DSC_RECEIVER_CAP_SIZE])
{
	(void)dsc_dpcd;
	return 0;
}
EXPORT_SYMBOL(drm_dp_dsc_sink_line_buf_depth);

int drm_dp_dsc_sink_supported_input_bpcs(const u8 dsc_dpc[DP_DSC_RECEIVER_CAP_SIZE], u8 dsc_bpc[3])
{
	(void)dsc_dpc;
	if (dsc_bpc)
		memset(dsc_bpc, 0, 3);
	return 0;
}
EXPORT_SYMBOL(drm_dp_dsc_sink_supported_input_bpcs);

u8 drm_dp_get_adjust_request_pre_emphasis(const u8 link_status[DP_LINK_STATUS_SIZE], int lane)
{
	(void)link_status;
	(void)lane;
	return 0;
}
EXPORT_SYMBOL(drm_dp_get_adjust_request_pre_emphasis);

u8 drm_dp_get_adjust_request_voltage(const u8 link_status[DP_LINK_STATUS_SIZE], int lane)
{
	(void)link_status;
	(void)lane;
	return 0;
}
EXPORT_SYMBOL(drm_dp_get_adjust_request_voltage);

void drm_dp_link_train_channel_eq_delay(const struct drm_dp_aux *aux,
					const u8 dpcd[DP_RECEIVER_CAP_SIZE])
{
	(void)aux;
	(void)dpcd;
}
EXPORT_SYMBOL(drm_dp_link_train_channel_eq_delay);

void drm_dp_link_train_clock_recovery_delay(const struct drm_dp_aux *aux,
					    const u8 dpcd[DP_RECEIVER_CAP_SIZE])
{
	(void)aux;
	(void)dpcd;
}
EXPORT_SYMBOL(drm_dp_link_train_clock_recovery_delay);

int drm_dp_lttpr_count(const u8 cap[DP_LTTPR_COMMON_CAP_SIZE])
{
	(void)cap;
	return 0;
}
EXPORT_SYMBOL(drm_dp_lttpr_count);

int drm_dp_read_dpcd_caps(struct drm_dp_aux *aux, u8 dpcd[DP_RECEIVER_CAP_SIZE])
{
	(void)aux;
	if (dpcd)
		memset(dpcd, 0, DP_RECEIVER_CAP_SIZE);
	return -ENODEV;
}
EXPORT_SYMBOL(drm_dp_read_dpcd_caps);

int drm_dp_read_lttpr_common_caps(struct drm_dp_aux *aux,
				  const u8 dpcd[DP_RECEIVER_CAP_SIZE],
				  u8 caps[DP_LTTPR_COMMON_CAP_SIZE])
{
	(void)aux;
	(void)dpcd;
	if (caps)
		memset(caps, 0, DP_LTTPR_COMMON_CAP_SIZE);
	return -ENODEV;
}
EXPORT_SYMBOL(drm_dp_read_lttpr_common_caps);

/* 5. hpc_mem */
int hpc_mem_map_al_iova(u64 pa, size_t size, unsigned long iova, int prot);
int hpc_mem_unmap_al_iova(unsigned long iova, size_t size);
void set_npu_excp_false(void);
void set_npu_excp_true(void);

int hpc_mem_map_al_iova(u64 pa, size_t size, unsigned long iova, int prot)
{
	(void)pa;
	(void)size;
	(void)iova;
	(void)prot;
	return -ENODEV;
}
EXPORT_SYMBOL_GPL(hpc_mem_map_al_iova);

int hpc_mem_unmap_al_iova(unsigned long iova, size_t size)
{
	(void)iova;
	(void)size;
	return 0;
}
EXPORT_SYMBOL_GPL(hpc_mem_unmap_al_iova);

void set_npu_excp_false(void) {}
EXPORT_SYMBOL_GPL(set_npu_excp_false);

void set_npu_excp_true(void) {}
EXPORT_SYMBOL_GPL(set_npu_excp_true);

/* 6. xr_dfx / MDR / NOC */
bool is_switch_on(u32 switch_name)
{
	(void)switch_name;
	return false;
}
EXPORT_SYMBOL(is_switch_on);

void *mdr_map(phys_addr_t paddr, size_t size)
{
	(void)paddr;
	(void)size;
	return NULL;
}
EXPORT_SYMBOL(mdr_map);

void mdr_unmap(const void *vaddr)
{
	(void)vaddr;
}
EXPORT_SYMBOL(mdr_unmap);

u32 mdr_register_exception(struct mdr_exception_info_s *e)
{
	return e ? (e->e_modid ? e->e_modid : 1U) : 0U;
}
EXPORT_SYMBOL(mdr_register_exception);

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

void mdr_system_error(u32 modid, u32 arg1, u32 arg2)
{
	(void)modid;
	(void)arg1;
	(void)arg2;
}
EXPORT_SYMBOL(mdr_system_error);

int mdr_unregister_module_ops(u64 coreid)
{
	(void)coreid;
	return 0;
}
EXPORT_SYMBOL(mdr_unregister_module_ops);

int noc_register_exception(struct mdr_exception_info_s *e)
{
	(void)e;
	return 0;
}
EXPORT_SYMBOL(noc_register_exception);

/* 7. securelib (real bounds-checked implementations) */
errno_t memcpy_s(void *dest, size_t destMax, const void *src, size_t count)
{
	if (!dest || destMax == 0)
		return EINVAL;
	if (count == 0)
		return EOK;
	if (!src || count > destMax) {
		memset(dest, 0, destMax);
		return src ? ERANGE : EINVAL;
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

errno_t strcpy_s(char *strDest, size_t destMax, const char *strSrc)
{
	size_t n;

	if (!strDest || !strSrc || destMax == 0)
		return EINVAL;
	n = strnlen(strSrc, destMax);
	if (n >= destMax) {
		strDest[0] = '\0';
		return ERANGE;
	}
	memcpy(strDest, strSrc, n + 1);
	return EOK;
}
EXPORT_SYMBOL(strcpy_s);

/* 8. shub_ipc_drv */
struct ipc_shm *sh_ipc_get_shm(struct ipc_shm_pkt *shm_pkt)
{
	(void)shm_pkt;
	return NULL;
}
EXPORT_SYMBOL(sh_ipc_get_shm);

int sh_ipc_send_msg_sync(u8 vc_id, u16 tag, u8 cmd, void *msg, u16 msg_size)
{
	(void)vc_id;
	(void)tag;
	(void)cmd;
	(void)msg;
	(void)msg_size;
	return -ENODEV;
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

/* 9. mitee */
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

/* 10. vote_mng / dmabuf_helper / timestamp / smmu */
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

int vote_mng_mode2_result_dump(struct vote_mng *votemng,
			       struct vote_mng_mode2_result *res)
{
	(void)votemng;
	if (res)
		memset(res, 0, sizeof(*res));
	return 0;
}
EXPORT_SYMBOL(vote_mng_mode2_result_dump);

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

ktime_t xr_timestamp_gettime(void)
{
	return ktime_get();
}
EXPORT_SYMBOL(xr_timestamp_gettime);

int xring_smmu_tcu_ctrl(struct device *dev, enum xring_smmu_tcu_option option)
{
	(void)dev;
	(void)option;
	return 0;
}
EXPORT_SYMBOL(xring_smmu_tcu_ctrl);

/* Camera EDR sync submit mock for xring-ade.ko (OS4 CRC 0x39bc4e1a) */
int edr_drv_submit_api_sync(uint16_t type, uint16_t subtype, uint32_t loginfo, char *path);
int edr_drv_submit_api_sync(uint16_t type, uint16_t subtype, uint32_t loginfo, char *path)
{
	(void)type;
	(void)subtype;
	(void)loginfo;
	(void)path;
	return 0;
}
EXPORT_SYMBOL_GPL(edr_drv_submit_api_sync);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only isolated vendor symbol mock for K-6 batch");
