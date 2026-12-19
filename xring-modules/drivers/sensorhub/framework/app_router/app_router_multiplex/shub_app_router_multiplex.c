// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2022-2025, X-Ring technologies Inc., All rights reserved.
 */

#include "inc/shub_app_router_multiplex.h"
#include "../app_data_transfer/inc/shub_adt.h"
#include "../app_data_transfer/private_inc/shub_buffer.h"
#include <linux/build_bug.h>
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/printk.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/wait.h>

static_assert(offsetof(struct app_router_multiplex, wakeup_cnt) == 0x88,
	      "app_router_multiplex.wakeup_cnt offset must be 0x88");
static_assert(offsetof(struct app_router_multiplex, ws) == 0xa8,
	      "app_router_multiplex.ws offset must be 0xa8");
static_assert(offsetof(struct app_router_multiplex, lock) == 0xe8,
	      "app_router_multiplex.lock offset must be 0xe8");

#define APPROUTER_WS_NAME_LEN 30

static void app_router_wakeup_hold_locked(struct app_router_multiplex *this,
					  uint32_t index)
{
	int cnt;

	if (index >= MAX_MULTIPLEX_CLIENT)
		return;
	cnt = atomic_read(&this->wakeup_cnt[index]);
	if (cnt <= 0) {
		atomic_set(&this->wakeup_cnt[index], 2);
		if (this->ws[index])
			__pm_stay_awake(this->ws[index]);
	} else if (cnt < INT_MAX) {
		atomic_inc(&this->wakeup_cnt[index]);
	}
}

static void app_router_wakeup_dec_locked(struct app_router_multiplex *this,
					 uint32_t index, uint32_t count)
{
	int cnt;
	int next;

	if (index >= MAX_MULTIPLEX_CLIENT || !count)
		return;
	cnt = atomic_read(&this->wakeup_cnt[index]);
	if (cnt <= 0) {
		pr_err("hal client dec to 0!\n");
		return;
	}
	next = (count >= (uint32_t)cnt) ? 0 : (cnt - (int)count);
	atomic_set(&this->wakeup_cnt[index], next);
	if (next == 0) {
		pr_err("hal client dec to 0!\n");
		if (this->ws[index])
			__pm_relax(this->ws[index]);
	}
}

static void app_router_wakeup_force_relax_locked(struct app_router_multiplex *this,
						 uint32_t index)
{
	if (index >= MAX_MULTIPLEX_CLIENT)
		return;
	if (atomic_read(&this->wakeup_cnt[index]) >= 1) {
		if (this->ws[index])
			__pm_relax(this->ws[index]);
		atomic_set(&this->wakeup_cnt[index], 0);
	}
}

void app_router_multiplex_wakeup_dec(struct app_router_multiplex *this,
				     uint32_t index, uint32_t count)
{
	if (!this || index >= MAX_MULTIPLEX_CLIENT || !count)
		return;
	mutex_lock(&this->lock);
	app_router_wakeup_dec_locked(this, index, count);
	mutex_unlock(&this->lock);
}

void app_router_multiplex_wakeup_relax_idle(struct app_router_multiplex *this,
					    uint32_t index)
{
	if (!this || index >= MAX_MULTIPLEX_CLIENT)
		return;
	mutex_lock(&this->lock);
	if (atomic_read(&this->wakeup_cnt[index]) == 1) {
		if (this->ws[index])
			__pm_relax(this->ws[index]);
		atomic_dec(&this->wakeup_cnt[index]);
	}
	mutex_unlock(&this->lock);
}

void app_router_multiplex_wakeup_force_relax(struct app_router_multiplex *this,
					     uint32_t index)
{
	if (!this || index >= MAX_MULTIPLEX_CLIENT)
		return;
	mutex_lock(&this->lock);
	app_router_wakeup_force_relax_locked(this, index);
	mutex_unlock(&this->lock);
}

bool app_router_multiplex_consume_reset(struct app_router_multiplex *this,
					uint32_t index)
{
	bool was_reset = false;

	if (!this || index >= MAX_MULTIPLEX_CLIENT)
		return false;
	mutex_lock(&this->lock);
	if (this->private_datas[index] &&
	    this->private_datas[index]->sensor_reset) {
		this->private_datas[index]->sensor_reset = false;
		app_router_wakeup_dec_locked(this, index, 1);
		was_reset = true;
	}
	mutex_unlock(&this->lock);
	return was_reset;
}

struct packet_warpper {
	struct adt_packet *packet;
	uint32_t packet_size;
};

static uint32_t write_data(uint8_t *first_clip, uint32_t first_len,
			   uint8_t *second_clip, uint32_t second_len, void *arg)
{
	struct packet_warpper *warpper = (struct packet_warpper *)arg;
	struct buffer_state state = { .first_clip = first_clip,
				      .first_len = first_len,
				      .second_clip = second_clip,
				      .second_len = second_len };
	return adt_write_block(&state, warpper->packet, warpper->packet_size);
}

static void handle_event(struct adt_packet *packet, uint16_t packet_size,
			 void *arg)
{
	struct app_router_multiplex *this = (struct app_router_multiplex *)arg;
	uint8_t index = 0;
	int res = 0;
	int i;
	int tmp_states;
	struct buffer_s *buffer;
	struct adt_packet hdr;
	struct packet_warpper warpper = { .packet = packet,
					  .packet_size = packet_size };

	if (!packet || packet_size < sizeof(hdr))
		return;
	memcpy(&hdr, packet, sizeof(hdr));
	if (hdr.type == CONNECT_PACKET) {
		tmp_states = atomic_read(&this->sensor_framework_states);
		atomic_set(&this->sensor_framework_states, STATES_READY);
		pr_info("%s get sh ok event and set sensor_fw ready. first_connect:%d (prev:%d)\n",
			__func__, this->first_flag, tmp_states);
		if (!this->first_flag)
			app_router_multiplex_report_exception(this);
		this->first_flag = false;

		return;
	}

	if (this->first_flag) {
		pr_info("%s missed first connect packet, must set first_flag false\n",
			__func__);
		atomic_set(&this->sensor_framework_states, STATES_READY);
		this->first_flag = false;
	}

	mutex_lock(&this->lock);
	for (i = 0; i < MAX_MULTIPLEX_CLIENT; i++) {
		index = 1u << i;

		if (hdr.bit_flag & index) {
			buffer = this->buffers[i];
			if (!buffer || !this->private_datas[i])
				continue;
			if (buffer_left(buffer) < packet_size)
				continue;
			res = buffer_write(buffer, write_data,
					   (void *)&warpper);
			if (res > 0) {
				if (hdr.is_wakeup)
					app_router_wakeup_hold_locked(this, i);
				wake_up_interruptible(
					&this->private_datas[i]->ready);
			}
		}
	}
	mutex_unlock(&this->lock);
}

int app_router_multiplex_client_left(struct app_router_multiplex *this)
{
	int i;
	int all_num = 0;

	for (i = 0; i < MAX_MULTIPLEX_CLIENT; i++) {
		if (this->buffers[i])
			all_num++;
	}
	return MAX_MULTIPLEX_CLIENT - all_num;
}

int app_router_multiplex_init(struct app_router_multiplex **this,
			      struct port_ops *port, const uint32_t tx_buf_size,
			      const uint32_t rx_buf_size, const int service_id)
{
	int err = 0;
	int i;
	char ws_name[APPROUTER_WS_NAME_LEN];
	struct adt_api api = { .event_cb = handle_event,
			       .rsp_cb = handle_event };
	struct app_router_multiplex *tmp;
	struct adt_meta_s adt_meta;

	if (!this || !port || !service_id)
		return -EINVAL;

	tmp = kmalloc(sizeof(struct app_router_multiplex), GFP_KERNEL);
	if (!tmp) {
		err = -ENOMEM;
		goto fail;
	}
	memset(tmp, 0, sizeof(struct app_router_multiplex));
	tmp->first_flag = true;
	mutex_init(&tmp->lock);
	atomic_set(&tmp->sensor_framework_states, STATES_READY);
	for (i = 0; i < MAX_MULTIPLEX_CLIENT; i++) {
		atomic_set(&tmp->wakeup_cnt[i], 0);
		snprintf(ws_name, sizeof(ws_name), "approuter_event_wakeup%d", i);
		tmp->ws[i] = wakeup_source_register(NULL, ws_name);
		if (!tmp->ws[i]) {
			err = -ENOMEM;
			goto ws_fail;
		}
	}

	*this = tmp;
	adt_meta.api = &api;
	adt_meta.port = port;
	adt_meta.service_id = service_id;
	adt_meta.tx_buf_size = tx_buf_size;
	adt_meta.rx_buf_size = rx_buf_size;

	err = adt_create(&tmp->service, &adt_meta, (void *)*this);
	if (err)
		goto ws_fail;

	return 0;

ws_fail:
	for (i = 0; i < MAX_MULTIPLEX_CLIENT; i++) {
		if (tmp->ws[i]) {
			wakeup_source_unregister(tmp->ws[i]);
			tmp->ws[i] = NULL;
		}
	}
	mutex_destroy(&tmp->lock);
fail:
	kfree(tmp);
	*this = NULL;
	return err;
}

static int init_private_data(struct app_router_multiplex *this,
			     struct private_data_s **private_data)
{
	struct private_data_s *tmp =
		kmalloc(sizeof(struct private_data_s), GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	tmp->buffer = kmalloc(this->service->tx->size, GFP_KERNEL);
	if (!tmp->buffer) {
		kfree(tmp);
		return -ENOMEM;
	}
	memset(tmp->buffer, 0, this->service->tx->size);
	tmp->sensor_reset = false;
	init_waitqueue_head(&tmp->ready);
	*private_data = tmp;
	return 0;
}

static int deinit_private_data(struct private_data_s *private_data)
{
	if (!private_data)
		return 0;
	kfree(private_data->buffer);
	kfree(private_data);
	return 0;
}

int app_router_multiplex_deinit(struct app_router_multiplex *this)
{
	int i;

	if (!this)
		return 0;
	adt_release(this->service, NULL);
	for (i = 0; i < MAX_MULTIPLEX_CLIENT; i++) {
		app_router_wakeup_force_relax_locked(this, i);
		if (this->ws[i]) {
			wakeup_source_unregister(this->ws[i]);
			this->ws[i] = NULL;
		}
		buffer_deinit(this->buffers[i]);
		deinit_private_data(this->private_datas[i]);
	}
	mutex_destroy(&this->lock);
	kfree(this);
	return 0;
}

int app_router_multiplex_add_monitor(struct app_router_multiplex *this,
				     const int channel_id)
{
	if (!this)
		return -EINVAL;
	return adt_add_monitor(this->service, channel_id);
}

int app_router_multiplex_del_monitor(struct app_router_multiplex *this,
				     const int channel_id)
{
	if (!this)
		return -EINVAL;
	return adt_del_monitor(this->service, channel_id);
}

int app_router_multiplex_send(struct app_router_multiplex *this,
			      struct msg_meta const *const meta)
{
	int res;

	if (!this || !meta)
		return -EINVAL;
	mutex_lock(&this->lock);
	res = adt_send(this->service, meta);
	mutex_unlock(&this->lock);
	return res;
}

int app_router_multiplex_reg_hal(struct app_router_multiplex *this,
				 uint32_t index)
{
	int err = 0;

	if (!this)
		return -EINVAL;
	if (index >= MAX_MULTIPLEX_CLIENT)
		return -EINVAL;

	mutex_lock(&this->lock);
	if (this->buffers[index]) {
		err = -EEXIST;
		goto buffer_init_fail;
	}
	err = buffer_init(&this->buffers[index], this->service->rx->size);
	if (err)
		goto buffer_init_fail;
	err = init_private_data(this, &this->private_datas[index]);
	if (err)
		goto fail;
	app_router_wakeup_force_relax_locked(this, index);
	atomic_set(&this->wakeup_cnt[index], 0);
	mutex_unlock(&this->lock);
	return err;

fail:
	buffer_deinit(this->buffers[index]);
	this->buffers[index] = NULL;
buffer_init_fail:
	mutex_unlock(&this->lock);
	return err;
}

int app_router_multiplex_unreg_hal(struct app_router_multiplex *this,
				   uint32_t index)
{
	if (!this)
		return -EINVAL;
	if (index >= MAX_MULTIPLEX_CLIENT)
		return -EINVAL;

	mutex_lock(&this->lock);
	if (this->private_datas[index]) {
		deinit_private_data(this->private_datas[index]);
		this->private_datas[index] = NULL;
	}
	if (this->buffers[index])
		buffer_deinit(this->buffers[index]);
	this->buffers[index] = NULL;
	app_router_wakeup_force_relax_locked(this, index);
	mutex_unlock(&this->lock);
	return 0;
}

int app_router_multiplex_report_exception(struct app_router_multiplex *this)
{
	int i;

	mutex_lock(&this->lock);
	for (i = 0; i < MAX_MULTIPLEX_CLIENT; i++) {
		if (this->private_datas[i]) {
			if (!this->private_datas[i]->sensor_reset) {
				this->private_datas[i]->sensor_reset = true;
				app_router_wakeup_hold_locked(this, i);
			}
			wake_up_interruptible(&this->private_datas[i]->ready);
		}
	}
	mutex_unlock(&this->lock);
	return 0;
}

int app_router_multiplex_notify_exit(struct app_router_multiplex *this,
				     uint32_t index)
{
	struct msg_meta meta = {
		.msg = NULL,
		.msg_len = 0,
		.need_rsp = false,
		.is_response = false,
		.max_latency = 0,
		.bit_flag = (uint8_t)(1U << index),
		.disconnect = true,
		.rsvd_attr0 = false,
		.rsvd_attr1 = false,
	};

	if (!this || index >= MAX_MULTIPLEX_CLIENT)
		return -EINVAL;

	pr_info("hal client %u exit!\n", index);
	return app_router_multiplex_send(this, &meta);
}
