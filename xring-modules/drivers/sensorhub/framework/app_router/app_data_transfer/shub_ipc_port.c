// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2022-2025, X-Ring technologies Inc., All rights reserved.
 */

#include <linux/types.h>
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "inc/shub_port.h"
#include "inc/shub_protocol.h"
#include "soc/xring/sensorhub/ipc/shub_ipc_drv.h"

#define GET_VC_ID(id) ((id) >> 16)
#define GET_TAG(id) ((id) & 0x00ff)
#define IPC_ALIGN (4)

static LIST_HEAD(channels);
static DEFINE_MUTEX(channels_lock);

struct recv_warpper {
	rsp_cb cb;
	void *arg;
	uint8_t vc_id;
	uint16_t tag;
	struct list_head list;
};

static int ipc_warpper(struct ipc_pkt *pkt, u16 tag, u8 cmd, void *arg)
{
	struct recv_warpper *recv = (struct recv_warpper *)arg;
	struct ipc_shm *shm_pkt;
	uint8_t *data = NULL;
	uint16_t data_len = 0;

	if (!pkt || !recv || !recv->cb)
		return 0;
	if (pkt->header.control.type == IPC_SHORT_PKT) {
		data_len = pkt->header.data_len;
		if (data_len > IPC_SHORT_PKT_DATA_SIZE) {
			pr_err("ipc short pkt len over cap:%u\n", data_len);
			return 0;
		}
		data = (uint8_t *)((void *)pkt) + sizeof(struct ipc_pkt_header);
	} else if (pkt->header.control.type == IPC_LONG_PKT) {
		data_len = pkt->header.data_len;
		if (data_len > IPC_LONG_PKT_DATA_SIZE) {
			pr_err("ipc long pkt len over cap:%u\n", data_len);
			return 0;
		}
		data = (uint8_t *)((void *)pkt) + sizeof(struct ipc_pkt_header);
	} else if (pkt->header.control.type == IPC_SHM_PKT) {
		shm_pkt = sh_ipc_get_shm((struct ipc_shm_pkt *)pkt);
		if (!shm_pkt) {
			pr_err("ipc shm pkt is null\n");
			return 0;
		}
		data_len = shm_pkt->data_len;
		if (data_len > IPC_SHM_PKT_DATA_SIZE) {
			pr_err("ipc shm pkt len over cap:%u\n", data_len);
			return 0;
		}
		data = (uint8_t *)((void *)shm_pkt) + sizeof(struct ipc_shm);
	} else
		return 0;

	if (cmd >= data_len) {
		pr_err("ipc recv invalid padding:%u len:%u\n", cmd, data_len);
		return 0;
	}

	pr_debug("ipc recv [l:%u][pading:%u]\n", data_len, cmd);
	recv->cb(data + cmd, (uint16_t)(data_len - cmd), recv->arg);
	return 0;
}

static int ipc_lookup(const int id)
{
	return sh_ipc_send_msg_sync(GET_VC_ID(id), GET_TAG(id), 0, NULL, 0);
}

static int ipc_open(const int id, rsp_cb cb, void *arg)
{
	struct ipc_notifier_info info;
	int err;
	struct recv_warpper *recv =
		kmalloc(sizeof(struct recv_warpper), GFP_KERNEL);
	if (!recv)
		return -ENOMEM;
	recv->arg = arg;
	recv->cb = cb;
	recv->vc_id = GET_VC_ID(id);
	recv->tag = GET_TAG(id);
	info.callback = ipc_warpper;
	info.arg = recv;
	err = sh_register_recv_notifier(recv->vc_id, recv->tag, &info);
	pr_debug("ipc open:%d %d %d [recv:%pK]\n", recv->vc_id, recv->tag, err,
		 recv);
	if (err) {
		kfree(recv);
	} else {
		mutex_lock(&channels_lock);
		list_add(&recv->list, &channels);
		mutex_unlock(&channels_lock);
	}
	return err;
}

static int ipc_close(const int id, void **arg)
{
	struct ipc_notifier_info info = {
		.callback = ipc_warpper,
		.arg = NULL,
	};
	struct recv_warpper *pos;
	struct list_head *cur, *bak;
	int err;

	err = sh_unregister_recv_notifier(GET_VC_ID(id), GET_TAG(id), &info);
	pr_info("ipc close:%d %d err:%d\n", GET_VC_ID(id), GET_TAG(id), err);
	if (err)
		return err;

	mutex_lock(&channels_lock);
	list_for_each_safe(cur, bak, &channels) {
		pos = list_entry(cur, struct recv_warpper, list);
		if (pos->vc_id == GET_VC_ID(id) && pos->tag == GET_TAG(id)) {
			list_del(cur);
			mutex_unlock(&channels_lock);
			if (arg)
				*arg = pos->arg;
			pr_info("ipc close:[warpper:%pK]\n", pos);
			kfree(pos);
			return 0;
		}
	}
	mutex_unlock(&channels_lock);
	return 0;
}

static int ipc_send(const int id, void *msg, uint16_t msg_len)
{
	uint64_t msg_align;
	uint8_t padding;

	if (!msg)
		return -EINVAL;
	msg_align = ALIGN_DOWN((uint64_t)msg, IPC_ALIGN);
	padding = (uint8_t)((uint64_t)msg - msg_align);
	if (msg_len > U16_MAX - padding)
		return -EINVAL;

	pr_debug("ipc send [VC_ID:%d][TAG:%d] [align:%u][len:%u]\n",
		 GET_VC_ID(id), GET_TAG(id), padding, msg_len);
	return sh_ipc_send_msg_sync(GET_VC_ID(id), GET_TAG(id), padding,
				    ((uint8_t *)msg - padding),
				    (u16)(msg_len + padding));
}

static struct port_ops ipc_port = {
	.lookup = ipc_lookup,
	.open = ipc_open,
	.close = ipc_close,
	.send = ipc_send,
	.align = IPC_ALIGN,
	.max_len = (0xffff >> 2),
};

struct port_ops *get_ipc_port(void)
{
	return &ipc_port;
}
