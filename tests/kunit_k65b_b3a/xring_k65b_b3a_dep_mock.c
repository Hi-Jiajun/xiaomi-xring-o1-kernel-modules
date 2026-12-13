// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only isolated mock provider for external vendor symbols + RAM-overlapping
 * xr_dfx.ko symbols needed to live-load real K-6.5b-Batch3A modules (plus paired
 * real Batch2 xiaomi_touch_dijun.ko <-> synaptics_tcm2.ko) inside 4-core SMP QEMU
 * Linux 6.18.32-4k (synchronous MTE KASAN + KCFI).
 *
 * NEVER shipped in production k65b_b3a_kos/.
 */
#include <linux/device.h>
#include <linux/dma-buf.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/rtc.h>
#include <linux/string.h>
#include <linux/types.h>

#include <mdr_pub.h>
#define CONFIG_XRING_DOZE_MODULE 1
#include <soc/xring/dfx_switch.h>
#include <soc/xring/doze.h>
#include <soc/xring/display/panel_event_notifier.h>
#include <soc/xring/flush_cache.h>
#include <soc/xring/ipc/xr_ipc_prot.h>
#include <soc/xring/securelib/securec.h>
#include <soc/xring/sensorhub/ipc/shub_ipc_drv.h>
#include <soc/xring/xr-pmic-spmi.h>
#include <soc/xring/xr_dmabuf_helper.h>
#include <soc/xring/xr_pmic_rtc.h>
#include <soc/xring/xr_timestamp.h>
#include <soc/xring/xr_tsens.h>
#include <soc/xring/xr_usbdp_event.h>
#include <soc/xring/xring_smmu_wrapper.h>
#include <display/display_tui.h>
#include <mca/common/mca_log.h>
#include <tee_drv.h>
#include <mitee_smc_notify.h>
#include <mitee_tui.h>

/* 1. mca_log */
void __mca_log_debug(const char *format, ...) { (void)format; }
EXPORT_SYMBOL(__mca_log_debug);
void __mca_log_err(const char *format, ...) { (void)format; }
EXPORT_SYMBOL(__mca_log_err);
void __mca_log_info(const char *format, ...) { (void)format; }
EXPORT_SYMBOL(__mca_log_info);

/* 2. audio accdet */
void accdet_madera_report(int which, bool attached) { (void)which; (void)attached; }
EXPORT_SYMBOL(accdet_madera_report);

/* 3. xr_ipc (Batch2) */
int ap_ipc_recv_register(u8 vc_id, u16 ipc_tag, notifier_handler_t nb, void *arg)
{
	(void)vc_id; (void)ipc_tag; (void)nb; (void)arg;
	return 0;
}
EXPORT_SYMBOL(ap_ipc_recv_register);

int ap_ipc_recv_unregister(u8 vc_id, u16 ipc_tag, notifier_handler_t nb)
{
	(void)vc_id; (void)ipc_tag; (void)nb;
	return 0;
}
EXPORT_SYMBOL(ap_ipc_recv_unregister);

int ap_ipc_send_sync(u8 vc_id, u16 ipc_tag, u8 cmd, void *tx_buff, size_t tx_len)
{
	(void)vc_id; (void)ipc_tag; (void)cmd; (void)tx_buff; (void)tx_len;
	return 0;
}
EXPORT_SYMBOL(ap_ipc_send_sync);

/* 4. display TUI */
void display_callback_regist(ree_power_off_notify callback) { (void)callback; }
EXPORT_SYMBOL(display_callback_regist);
int display_enter_tui(void) { return 0; }
EXPORT_SYMBOL(display_enter_tui);
void display_exit_tui(void) {}
EXPORT_SYMBOL(display_exit_tui);

/* 5. xring-hpc (K-6) */
struct hpc_device;
int hdev_boot(struct hpc_device *hdev) { (void)hdev; return -ENODEV; }
EXPORT_SYMBOL(hdev_boot);
int hdev_shutdown(struct hpc_device *hdev) { (void)hdev; return 0; }
EXPORT_SYMBOL(hdev_shutdown);

/* 6. securelib (K-3) */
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

errno_t strncpy_s(char *strDest, size_t destMax, const char *strSrc, size_t count)
{
	size_t n;

	if (!strDest || destMax == 0)
		return EINVAL;
	if (!strSrc) {
		strDest[0] = '\0';
		return EINVAL;
	}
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

/* 7. mitee TEE client (K-4) */
void mitee_rpc_register_callback(uint32_t module_id, uint32_t cmd,
				 uint32_t (*callback)(struct optee_msg_param_value *value,
						      void *buf, uint32_t size_in, uint32_t *size_out))
{
	(void)module_id; (void)cmd; (void)callback;
}
EXPORT_SYMBOL(mitee_rpc_register_callback);

unsigned int mitee_smc_notify_connect(uint8_t module_id, unsigned int magic_num)
{
	(void)module_id; (void)magic_num;
	return 1U;
}
EXPORT_SYMBOL_GPL(mitee_smc_notify_connect);

int mitee_smc_notify_signal(uint8_t module_id, unsigned int token, const uint8_t challenge)
{
	(void)module_id; (void)token; (void)challenge;
	return 0;
}
EXPORT_SYMBOL_GPL(mitee_smc_notify_signal);

struct tee_context *tee_client_open_context(
	struct tee_context *start,
	int (*match)(struct tee_ioctl_version_data *, const void *),
	const void *data, struct tee_ioctl_version_data *vers)
{
	(void)start; (void)match; (void)data; (void)vers;
	return ERR_PTR(-ENODEV);
}
EXPORT_SYMBOL_GPL(tee_client_open_context);

void tee_client_close_context(struct tee_context *ctx) { (void)ctx; }
EXPORT_SYMBOL_GPL(tee_client_close_context);

int tee_client_open_session(struct tee_context *ctx,
			    struct tee_ioctl_open_session_arg *arg,
			    struct tee_param *param)
{
	(void)ctx; (void)arg; (void)param;
	return -ENODEV;
}
EXPORT_SYMBOL_GPL(tee_client_open_session);

int tee_client_close_session(struct tee_context *ctx, u32 session)
{
	(void)ctx; (void)session;
	return 0;
}
EXPORT_SYMBOL_GPL(tee_client_close_session);

int tee_client_invoke_func(struct tee_context *ctx,
			   struct tee_ioctl_invoke_arg *arg,
			   struct tee_param *param)
{
	(void)ctx; (void)arg; (void)param;
	return -ENODEV;
}
EXPORT_SYMBOL_GPL(tee_client_invoke_func);

struct tee_shm *tee_shm_register(struct tee_context *ctx, unsigned long addr,
				 size_t length, u32 flags)
{
	(void)ctx; (void)addr; (void)length; (void)flags;
	return ERR_PTR(-ENODEV);
}
EXPORT_SYMBOL_GPL(tee_shm_register);

void tee_shm_free(struct tee_shm *shm) { (void)shm; }
EXPORT_SYMBOL_GPL(tee_shm_free);

/* 8. xr_pmic / pmic_rtc (Batch2) */
int pmic_rtc_gettime(struct rtc_time *tm)
{
	if (tm)
		memset(tm, 0, sizeof(*tm));
	return 0;
}
EXPORT_SYMBOL(pmic_rtc_gettime);

int pmic_rtc_settime(struct rtc_time *tm) { (void)tm; return 0; }
EXPORT_SYMBOL(pmic_rtc_settime);

int pmic_rtc_setwkalarm(struct rtc_wkalrm *alarm) { (void)alarm; return 0; }
EXPORT_SYMBOL(pmic_rtc_setwkalarm);

int pmic_rtc_poweroffalarm_enable(bool enabled) { (void)enabled; return 0; }
EXPORT_SYMBOL(pmic_rtc_poweroffalarm_enable);

int xr_pmic_reg_read(unsigned int reg, unsigned int *val)
{
	(void)reg;
	if (val)
		*val = 0U;
	return 0;
}
EXPORT_SYMBOL(xr_pmic_reg_read);

int xr_pmic_reg_write(unsigned int reg, unsigned int val)
{
	(void)reg; (void)val;
	return 0;
}
EXPORT_SYMBOL(xr_pmic_reg_write);

/* 9. xr_mem_s1 / xr_timestamp / xring_thermal / xring_usb / display / smmu */
u64 xr_dmabuf_helper_get_sfd(struct dma_buf *dmabuf) { (void)dmabuf; return 0ULL; }
EXPORT_SYMBOL(xr_dmabuf_helper_get_sfd);

int xr_dmabuf_kernel_account(struct dma_buf *dmabuf, enum xr_dmabuf_kernel_type type)
{
	(void)dmabuf; (void)type;
	return 0;
}
EXPORT_SYMBOL(xr_dmabuf_kernel_account);

int xr_dmabuf_kernel_unaccount(struct dma_buf *dmabuf, enum xr_dmabuf_kernel_type type)
{
	(void)dmabuf; (void)type;
	return 0;
}
EXPORT_SYMBOL(xr_dmabuf_kernel_unaccount);

ktime_t xr_timestamp_gettime(void) { return ktime_get(); }
EXPORT_SYMBOL(xr_timestamp_gettime);

int xr_tsens_read_temp(int id, int *temp)
{
	(void)id;
	if (temp)
		*temp = 35000;
	return 0;
}
EXPORT_SYMBOL(xr_tsens_read_temp);

int xr_usb_adsp_ops_register(struct xring_usb *xr_usb, const struct xr_usb_adsp_ops *ops)
{
	(void)xr_usb; (void)ops;
	return 0;
}
EXPORT_SYMBOL(xr_usb_adsp_ops_register);

void xr_usb_adsp_ops_unregister(struct xring_usb *xr_usb) { (void)xr_usb; }
EXPORT_SYMBOL(xr_usb_adsp_ops_unregister);

struct xring_usb *xr_usb_port_of_get(const struct device_node *node)
{
	(void)node;
	return NULL;
}
EXPORT_SYMBOL(xr_usb_port_of_get);

void xr_usb_port_of_put(struct xring_usb *xr_usb) { (void)xr_usb; }
EXPORT_SYMBOL(xr_usb_port_of_put);

void *xring_panel_event_notifier_register(enum xring_panel_event_tag tag,
					  enum xring_panel_event_client client,
					  struct device_node *panel_node,
					  xring_panel_event_handler handler,
					  void *priv)
{
	(void)tag; (void)client; (void)panel_node; (void)handler; (void)priv;
	return (void *)0x1;
}
EXPORT_SYMBOL(xring_panel_event_notifier_register);

void xring_panel_event_notifier_unregister(void *cookie) { (void)cookie; }
EXPORT_SYMBOL(xring_panel_event_notifier_unregister);

int xring_smmu_tbu_ctrl(struct device *dev, char *tbu_name, enum xring_smmu_tbu_option option)
{
	(void)dev; (void)tbu_name; (void)option;
	return 0;
}
EXPORT_SYMBOL(xring_smmu_tbu_ctrl);

int xring_smmu_tcu_ctrl(struct device *dev, enum xring_smmu_tcu_option option)
{
	(void)dev; (void)option;
	return 0;
}
EXPORT_SYMBOL(xring_smmu_tcu_ctrl);

/* 10. shub_ipc_drv minimal stubs for paired real Batch2 xiaomi_touch_dijun.ko */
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
	(void)vc_id; (void)tag; (void)notify_info;
	return 0;
}
EXPORT_SYMBOL(sh_register_recv_notifier);

/* 11. xr_dfx QEMU-only stubs (real xr_dfx.ko ioremaps DFX_RESERVED_MEM 0x43480000,
 *     overlapping QEMU virt RAM 0x40000000..0xc0000000 -> WARN_ON pfn_is_map_memory).
 */
void flush_cache_all_by_setway(void) {}
EXPORT_SYMBOL(flush_cache_all_by_setway);
void flush_dfx_cache(void) {}
EXPORT_SYMBOL(flush_dfx_cache);
unsigned int get_reboot_reason(void) { return 0U; }
EXPORT_SYMBOL(get_reboot_reason);
void set_subtype_exception(unsigned int subtype, bool save_value)
{
	(void)subtype; (void)save_value;
}
EXPORT_SYMBOL(set_subtype_exception);
bool is_switch_on(u32 switch_name) { (void)switch_name; return false; }
EXPORT_SYMBOL(is_switch_on);
bool is_mdr_nlpid_valid(void) { return false; }
EXPORT_SYMBOL(is_mdr_nlpid_valid);
u32 mdr_get_tick(void) { return 1U; }
EXPORT_SYMBOL(mdr_get_tick);
static char g_mock_mdr_ts[] = "19700101000000";
char *mdr_get_timestamp(void) { return g_mock_mdr_ts; }
EXPORT_SYMBOL(mdr_get_timestamp);
int mdr_send_nl(void *info, u32 size) { (void)info; (void)size; return 0; }
EXPORT_SYMBOL(mdr_send_nl);
void *mdr_map(phys_addr_t paddr, size_t size) { (void)paddr; (void)size; return NULL; }
EXPORT_SYMBOL(mdr_map);
void mdr_unmap(const void *vaddr) { (void)vaddr; }
EXPORT_SYMBOL(mdr_unmap);
u32 mdr_register_exception(struct mdr_exception_info_s *e) { return e ? e->e_modid_end : 0U; }
EXPORT_SYMBOL(mdr_register_exception);
int mdr_unregister_exception(u32 modid) { (void)modid; return 0; }
EXPORT_SYMBOL(mdr_unregister_exception);
int mdr_register_module_ops(u64 coreid, struct mdr_module_ops *ops,
			    struct mdr_register_module_result *retinfo)
{
	(void)coreid; (void)ops;
	if (retinfo)
		memset(retinfo, 0, sizeof(*retinfo));
	return 0;
}
EXPORT_SYMBOL(mdr_register_module_ops);
int mdr_unregister_module_ops(u64 coreid) { (void)coreid; return 0; }
EXPORT_SYMBOL(mdr_unregister_module_ops);
void mdr_system_error(u32 modid, u32 arg1, u32 arg2) { (void)modid; (void)arg1; (void)arg2; }
EXPORT_SYMBOL(mdr_system_error);
void mdr_syserr_process_for_ap(u32 modid, u64 arg1, u64 arg2) { (void)modid; (void)arg1; (void)arg2; }
EXPORT_SYMBOL(mdr_syserr_process_for_ap);

/* xr_doze (Batch1) */
int sys_state_doz2nor_vote(unsigned int voter) { (void)voter; return 0; }
EXPORT_SYMBOL(sys_state_doz2nor_vote);
int sys_state_doz2nor_unvote(unsigned int voter) { (void)voter; return 0; }
EXPORT_SYMBOL(sys_state_doz2nor_unvote);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Isolated QEMU-only external vendor symbol mock for K-6.5b-Batch3A");
