// SPDX-License-Identifier: GPL-2.0-only
/*
 * Isolated QEMU-only dependency mock for K-6.5b-Batch3B live kernel gate.
 * Provides ONLY the 5 external vendor symbols required by the 38 Batch3B
 * modules outside vmlinux, Batch3B itself, and paired real Batch3A modules
 * (mca_workqueue.ko, external_tcpc.ko). NEVER shipped in production outputs.
 */
#include <linux/errno.h>
#include <linux/module.h>
#include <soc/xring/qos_inherit.h>
#include <soc/xring/display/panel_event_notifier.h>
#include <ufs-xring-fbo.h>
#include <mca/protocol/protocol_pd_class.h>

static int mock_panel_cookie = 1;

u32 get_qos_lvl(struct task_struct *task)
{
	return QOS_NORMAL;
}
EXPORT_SYMBOL(get_qos_lvl);

int mi_ufshcd_read_desc_param(struct ufs_hba *hba, enum desc_idn desc_id,
			      int desc_index, u8 param_offset,
			      u8 *param_read_buf, u8 param_size)
{
	if (!param_read_buf || !param_size)
		return -EINVAL;
	return -ENODEV;
}
EXPORT_SYMBOL(mi_ufshcd_read_desc_param);

int protocol_class_pd_get_pd_active(unsigned int port_num, int *pd_active)
{
	if (!pd_active || port_num >= TYPEC_PORT_MAX)
		return -EINVAL;
	*pd_active = 0;
	return 0;
}
EXPORT_SYMBOL(protocol_class_pd_get_pd_active);

void *xring_panel_event_notifier_register(
		enum xring_panel_event_tag tag,
		enum xring_panel_event_client client,
		struct device_node *panel_node,
		xring_panel_event_handler handler,
		void *priv)
{
	if (!handler)
		return ERR_PTR(-EINVAL);
	return &mock_panel_cookie;
}
EXPORT_SYMBOL(xring_panel_event_notifier_register);

void xring_panel_event_notifier_unregister(void *cookie)
{
	(void)cookie;
}
EXPORT_SYMBOL(xring_panel_event_notifier_unregister);

MODULE_DESCRIPTION("Isolated QEMU-only 5-symbol dependency mock for K-6.5b-Batch3B");
MODULE_LICENSE("GPL");
