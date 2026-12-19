// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2022-2025, X-Ring technologies Inc., All rights reserved.
 */

#include "inc/shub_adt.h"
#include "inc/shub_protocol.h"
#include <linux/align.h>
#include <linux/build_bug.h>
#include <linux/completion.h>
#include <linux/errno.h>
#include <linux/kthread.h>
#include <linux/limits.h>
#include <linux/printk.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/delay.h>

#define MAGIC 0x5
#define LPIS_ALIGN 4
#define ADT_SEND_RETRY_COUNT 5
#define ADT_DRAIN_COMPLETION_MAX 1024U

static_assert(sizeof(struct adt_packet) == 4,
	      "struct adt_packet must be 4 bytes");
static_assert(sizeof(struct msg_meta) == 24,
	      "struct msg_meta must be 24 bytes");
static_assert(offsetof(struct msg_meta, msg) == 0x00,
	      "msg_meta.msg offset must be 0x00");
static_assert(offsetof(struct msg_meta, msg_len) == 0x08,
	      "msg_meta.msg_len offset must be 0x08");
static_assert(offsetof(struct msg_meta, need_rsp) == 0x0a,
	      "msg_meta.need_rsp offset must be 0x0a");
static_assert(offsetof(struct msg_meta, is_response) == 0x0b,
	      "msg_meta.is_response offset must be 0x0b");
static_assert(offsetof(struct msg_meta, max_latency) == 0x0c,
	      "msg_meta.max_latency offset must be 0x0c");
static_assert(offsetof(struct msg_meta, bit_flag) == 0x10,
	      "msg_meta.bit_flag offset must be 0x10");
static_assert(offsetof(struct msg_meta, disconnect) == 0x11,
	      "msg_meta.disconnect offset must be 0x11");
static_assert(offsetof(struct msg_meta, rsvd_attr0) == 0x12,
	      "msg_meta.rsvd_attr0 offset must be 0x12");
static_assert(offsetof(struct msg_meta, rsvd_attr1) == 0x13,
	      "msg_meta.rsvd_attr1 offset must be 0x13");

struct msg_warpper {
	void *msg;
	uint16_t msg_len;
};

static bool data_droped;
static bool need_print;

int adt_write_block(struct buffer_state const *const state,
		    void const *const msg, const uint32_t msg_len)
{
	if (!state || !msg)
		return -EINVAL;
	if (!state->first_clip || !state->second_clip)
		return -EFAULT;

	if (msg_len <= state->first_len) {
		memcpy(state->first_clip, msg, msg_len);
		return msg_len;
	}
	if (msg_len > state->second_len) {
		pr_err("overflow no continuous space first:%d second:%d msg_len:%d\n",
		       state->first_len, state->second_len, msg_len);
		return 0;
	}
	if (state->first_len)
		state->first_clip[0] = (uint8_t)((state->first_clip[0] & ~0x0fU) |
						 DISCARD_PACKET);
	memcpy(state->second_clip, msg, msg_len);
	return state->first_len + msg_len;
}

static uint32_t write_rx(uint8_t *first_clip, uint32_t first_len,
			 uint8_t *second_clip, uint32_t second_len, void *arg)
{
	struct msg_warpper *msg = (struct msg_warpper *)arg;
	struct buffer_state state = { .first_clip = first_clip,
				      .first_len = first_len,
				      .second_clip = second_clip,
				      .second_len = second_len };
	if (!msg->msg_len)
		return 0;
	return adt_write_block(&state, msg->msg, msg->msg_len);
}

static int recv_data(void *msg, uint16_t msg_len, void *arg)
{
	struct adt_instance *this = (struct adt_instance *)arg;
	struct msg_warpper warpper = { .msg = msg, .msg_len = 0 };
	uint8_t *r_current = (uint8_t *)msg;
	uint32_t left;
	uint32_t payload_len = 0;
	uint32_t i;
	uint32_t tmp;

	if (!msg || !this || !this->rx || msg_len < sizeof(struct adt_packet))
		return true;
	left = buffer_left(this->rx);

	for (i = 0; i < msg_len;) {
		struct adt_packet hdr;

		if (msg_len - i < sizeof(struct adt_packet))
			break;
		memcpy(&hdr, r_current, sizeof(hdr));
		if (hdr.magic != MAGIC)
			break;
		tmp = sizeof(struct adt_packet) + hdr.data_len;
		if (tmp > msg_len - i)
			break;
		i += tmp;
		r_current += tmp;
		payload_len += tmp;
	}
	if (!payload_len)
		return true;
	warpper.msg_len = (uint16_t)payload_len;
	if (left < payload_len) {
		WRITE_ONCE(this->data_missed_num,
			   READ_ONCE(this->data_missed_num) + 1);
		if (!READ_ONCE(data_droped)) {
			WRITE_ONCE(need_print, true);
			WRITE_ONCE(data_droped, true);
		}
		return true;
	}
	WRITE_ONCE(data_droped, false);
	if (buffer_write_with_lock(this->rx, write_rx, (void *)&warpper) > 0) {
		/*
		 * Order ring-buffer end update before checking completion_done();
		 * handle_rx_data() drains surplus tokens, issues smp_mb(), and
		 * re-reads the ring buffer so no wakeup can be lost.
		 */
		smp_mb();
		if (!completion_done(&this->rx->ready))
			complete(&this->rx->ready);
	}
	return true;
}

static void handle_event(struct adt_instance *this, struct adt_packet *packet,
			 uint16_t packet_size)
{
	struct adt_packet hdr;

	if (packet_size < sizeof(hdr))
		return;
	memcpy(&hdr, packet, sizeof(hdr));
	switch (hdr.type) {
	case DISCONNECT_PACKET:
	case NORMAL_PACKET:
	case REQUEST_PACKET:
	case CONNECT_PACKET:
		if (this->api.event_cb)
			this->api.event_cb(packet, packet_size, this->arg);
		break;
	case RSP_PACKET:
		if (this->api.rsp_cb)
			this->api.rsp_cb(packet, packet_size, this->arg);
		break;
	default:
		break;
	}
}

static uint32_t read_rx(uint8_t *first_clip, uint32_t first_len,
			uint8_t *second_clip, uint32_t second_len, void *arg)
{
	struct adt_instance *this = (struct adt_instance *)arg;
	uint8_t *r_current = first_clip;
	uint32_t packet_size;
	uint32_t len = first_len;
	int clip;
	uint32_t i;

	for (clip = 0; clip < 2; clip++) {
		for (i = 0; i < len;) {
			struct adt_packet hdr;

			if (len - i < sizeof(struct adt_packet))
				break;
			memcpy(&hdr, r_current, sizeof(hdr));
			if (hdr.magic != MAGIC)
				break;
			if (hdr.type == DISCARD_PACKET)
				break;
			packet_size =
				sizeof(struct adt_packet) + hdr.data_len;

			if (packet_size > len - i || packet_size > U16_MAX)
				break;
			handle_event(this, (struct adt_packet *)r_current,
				     (uint16_t)packet_size);
			i += packet_size;
			r_current += packet_size;
		}
		r_current = second_clip;
		len = second_len;
	}
	return first_len + second_len;
}

static void adt_drain_completion(struct adt_instance *this,
				 struct completion *ready)
{
	unsigned int drained = 0;

	/*
	 * Coalesce surplus counting-completion tokens accumulated while the
	 * worker thread was busy or asleep. Guard against stopping because
	 * complete_all() sets done = UINT_MAX.
	 */
	while (drained < ADT_DRAIN_COMPLETION_MAX &&
	       !kthread_should_stop() &&
	       !atomic_read(&this->stopping) &&
	       try_wait_for_completion(ready))
		drained++;
}

static int handle_rx_data(void *arg)
{
	struct adt_instance *this = (struct adt_instance *)arg;
	int res;

	allow_signal(SIGKILL);
	while (!kthread_should_stop() && !atomic_read(&this->stopping)) {
		res = wait_for_completion_interruptible(&this->rx->ready);
		if (kthread_should_stop() || atomic_read(&this->stopping))
			break;
		if (res) {
			pr_info("rx sema %d", res);
			break;
		}
		for (;;) {
			adt_drain_completion(this, &this->rx->ready);
			if (kthread_should_stop() ||
			    atomic_read(&this->stopping))
				break;
			smp_mb();
			if (READ_ONCE(need_print)) {
				pr_err_ratelimited("rx overflow missed num:%d\n",
						   READ_ONCE(this->data_missed_num));
				WRITE_ONCE(need_print, false);
			}
			if (buffer_read(this->rx, read_rx, arg) <= 0)
				break;
		}
	}
	pr_info("rx thread exit\n");
	return 0;
}

static uint32_t read_tx(uint8_t *first_clip, uint32_t first_len,
			uint8_t *second_clip, uint32_t second_len, void *arg)
{
	struct adt_instance *this = (struct adt_instance *)arg;
	uint32_t all_data = 0;
	uint32_t tmp;
	int clip;
	uint32_t i;
	int res;
	uint8_t *r_current = first_clip;
	uint32_t len = first_len;

	for (clip = 0; clip < 2; clip++) {
		bool truncated = false;

		for (i = 0; i < len;) {
			struct adt_packet hdr;

			if (len - i < sizeof(struct adt_packet))
				break;
			memcpy(&hdr, r_current, sizeof(hdr));
			if (hdr.type == DISCARD_PACKET)
				break;
			tmp = sizeof(struct adt_packet) + hdr.data_len;
			if (tmp > len - i)
				break;
			if (tmp > U16_MAX - all_data) {
				truncated = true;
				break;
			}
			r_current += tmp;
			all_data += tmp;
			i += tmp;
		}
		res = 0;
		int retry_cnt = ADT_SEND_RETRY_COUNT;

		while (retry_cnt) {
			if (all_data && this->port && this->port->send)
				res = this->port->send(this->service_id,
						       r_current - all_data,
						       (uint16_t)all_data);

			if (res == -EAGAIN || res == -EBUSY) {
				msleep(1);
				retry_cnt--;
				pr_err("send fail %d, retry:%d times left\n", res, retry_cnt);
			} else {
				if (res < 0)
					pr_err("send fail %d, no retry\n", res);
				break;
			}
		}
		if (truncated)
			return clip ? (first_len + i) : i;
		all_data = 0;
		len = second_len;
		r_current = second_clip;
	}
	return first_len + second_len;
}

static int handle_tx_data(void *arg)
{
	struct adt_instance *this = (struct adt_instance *)arg;
	int res;

	allow_signal(SIGKILL);
	while (!kthread_should_stop() && !atomic_read(&this->stopping)) {
		res = wait_for_completion_interruptible(&this->tx->ready);
		if (kthread_should_stop() || atomic_read(&this->stopping))
			break;
		if (res) {
			pr_info("tx sema %d", res);
			break;
		}
		for (;;) {
			adt_drain_completion(this, &this->tx->ready);
			if (kthread_should_stop() ||
			    atomic_read(&this->stopping))
				break;
			smp_mb();
			if (buffer_read(this->tx, read_tx, arg) <= 0)
				break;
		}
	}
	pr_info("tx thread exit\n");
	return 0;
}

int adt_lookup(struct adt_instance *this, const int service_id)
{
	if (!this)
		return -EINVAL;
	if (!this->port || !this->port->lookup)
		return -EFAULT;

	return this->port->lookup(service_id);
}
EXPORT_SYMBOL(adt_lookup);

static int open(struct adt_instance *this, const int channel_id)
{
	if (!this)
		return -EINVAL;
	if (!this->port || !this->port->open)
		return -EFAULT;

	return this->port->open(channel_id, recv_data, (void *)this);
}

static int close(struct adt_instance *this, const int channel_id, void **arg)
{
	int res;

	if (!this || !channel_id)
		return -EINVAL;
	if (!this->port || !this->port->close)
		return -EFAULT;

	res = this->port->close(channel_id, arg);
	if (res)
		return res;
	pr_info("adt clear: %d\n", channel_id);
	return 0;
}

static int adt_create_head(struct msg_meta const *const meta, void *begin)
{
	struct adt_packet packet;

	memset(&packet, 0, sizeof(packet));
	packet.magic = MAGIC;
	packet.is_wakeup = 0;
	packet.data_len = meta->msg_len;
	if (meta->need_rsp)
		packet.type = REQUEST_PACKET;
	else if (meta->is_response)
		packet.type = RSP_PACKET;
	else if (meta->disconnect)
		packet.type = DISCONNECT_PACKET;
	else
		packet.type = NORMAL_PACKET;
	packet.bit_flag = meta->bit_flag;
	memcpy(begin, &packet, sizeof(packet));

	return 0;
}

static uint32_t write_tx(uint8_t *first_clip, uint32_t first_len,
			 uint8_t *second_clip, uint32_t second_len, void *arg)
{
	struct msg_meta *meta = (struct msg_meta *)arg;
	int all_len = sizeof(struct adt_packet) + meta->msg_len;

	if (meta->disconnect)
		pr_info("ap2sh disconnect. bit_flag:%d\n", meta->bit_flag);

	if (first_len >= all_len) {
		adt_create_head(meta, first_clip);
		if (meta->msg_len && meta->msg)
			memcpy(first_clip + sizeof(struct adt_packet),
			       meta->msg, meta->msg_len);
		return all_len;
	}
	if (second_len < all_len)
		return 0;
	if (first_len)
		first_clip[0] = (uint8_t)((first_clip[0] & ~0x0fU) |
					  DISCARD_PACKET);
	adt_create_head(meta, second_clip);
	if (meta->msg_len && meta->msg)
		memcpy(second_clip + sizeof(struct adt_packet),
		       meta->msg, meta->msg_len);
	return all_len + first_len;
}

static void timer_callback(struct timer_list *timer)
{
	struct adt_instance *this = timer_container_of(this, timer, timer);

	adt_flush_tx(this);
}

int adt_send(struct adt_instance *this, struct msg_meta const *const meta)
{
	int res = 0;
	unsigned long tmp_time;

	if (!this || !this->tx || !meta)
		return -EINVAL;
	if ((meta->msg && meta->msg_len == 0) ||
	    (!meta->msg && meta->msg_len > 0))
		return -EINVAL;
	if (meta->need_rsp && meta->is_response)
		return -EINVAL;
	if (meta->msg_len & (LPIS_ALIGN - 1))
		return -EINVAL;

	res = buffer_write(this->tx, write_tx, (void *)meta);
	if (res < 0)
		return res;
	if (res == 0 || meta->max_latency == 0) {
		adt_flush_tx(this);
		return res;
	}

	tmp_time = jiffies + msecs_to_jiffies(meta->max_latency);
	if (timer_pending(&this->timer) && time_after_eq(tmp_time, this->time))
		return res;
	mod_timer(&this->timer, tmp_time);
	this->time = tmp_time;

	return res;
}
EXPORT_SYMBOL(adt_send);

int adt_flush_tx(struct adt_instance *this)
{
	if (!this || !this->tx)
		return -EINVAL;
	complete(&this->tx->ready);
	return 0;
}
EXPORT_SYMBOL(adt_flush_tx);

int adt_create(struct adt_instance **this,
	       struct adt_meta_s const *const adt_meta, void *arg)
{
	struct adt_instance *tmp;
	int err = 0;

	if (!this || !adt_meta)
		return -EINVAL;
	if (!adt_meta->api || !adt_meta->port)
		return -EINVAL;

	tmp = kmalloc(sizeof(struct adt_instance), GFP_KERNEL);
	if (!tmp) {
		err = -ENOMEM;
		goto fail;
	}
	memset(tmp, 0, sizeof(struct adt_instance));
	atomic_set(&tmp->stopping, 0);
	INIT_LIST_HEAD(&tmp->channel_ids);
	timer_setup(&tmp->timer, timer_callback, 0);

	err = buffer_init(&tmp->rx, adt_meta->rx_buf_size);
	if (err)
		goto fail;
	err = buffer_init(&tmp->tx, adt_meta->tx_buf_size);
	if (err)
		goto fail;

	tmp->arg = arg;
	tmp->api = *adt_meta->api;
	tmp->port = adt_meta->port;
	tmp->service_id = adt_meta->service_id;
	*this = tmp;

	tmp->read_thread = kthread_run(handle_rx_data, (void *)tmp,
				       "service_%d_read", adt_meta->service_id);
	if (IS_ERR_OR_NULL(tmp->read_thread)) {
		err = tmp->read_thread ? PTR_ERR(tmp->read_thread) : -ECHILD;
		tmp->read_thread = NULL;
		goto fail;
	}
	tmp->send_thread = kthread_run(handle_tx_data, (void *)tmp,
				       "service_%d_send", adt_meta->service_id);
	if (IS_ERR_OR_NULL(tmp->send_thread)) {
		err = tmp->send_thread ? PTR_ERR(tmp->send_thread) : -ECHILD;
		tmp->send_thread = NULL;
		goto fail;
	}

	return 0;

fail:
	if (!tmp)
		return err;
	atomic_set(&tmp->stopping, 1);
	timer_delete_sync(&tmp->timer);
	if (tmp->send_thread) {
		if (tmp->tx)
			complete_all(&tmp->tx->ready);
		kthread_stop(tmp->send_thread);
		tmp->send_thread = NULL;
	}
	if (tmp->read_thread) {
		if (tmp->rx)
			complete_all(&tmp->rx->ready);
		kthread_stop(tmp->read_thread);
		tmp->read_thread = NULL;
	}
	if (tmp->tx)
		buffer_deinit(tmp->tx);
	if (tmp->rx)
		buffer_deinit(tmp->rx);
	kfree(tmp);
	*this = NULL;
	return err;
}
EXPORT_SYMBOL(adt_create);

int adt_release(struct adt_instance *this, void **arg)
{
	int res = 0;
	struct list_head *cur, *cur_bak;
	struct channels *channel;

	if (!this)
		return -EINVAL;
	if (arg)
		*arg = this->arg;

	atomic_set(&this->stopping, 1);
	timer_delete_sync(&this->timer);
	list_for_each_safe(cur, cur_bak, &this->channel_ids) {
		channel = list_entry(cur, struct channels, list);
		res |= close(this, channel->id, NULL);
		list_del(cur);
		kfree(channel);
	}
	if (this->send_thread) {
		if (this->tx)
			complete_all(&this->tx->ready);
		kthread_stop(this->send_thread);
		this->send_thread = NULL;
	}
	if (this->read_thread) {
		if (this->rx)
			complete_all(&this->rx->ready);
		kthread_stop(this->read_thread);
		this->read_thread = NULL;
	}
	if (this->tx)
		buffer_deinit(this->tx);
	if (this->rx)
		buffer_deinit(this->rx);

	kfree(this);

	return res;
}
EXPORT_SYMBOL(adt_release);

int adt_add_monitor(struct adt_instance *this, const int channel_id)
{
	int res;
	struct channels *channel = NULL;

	if (!this || !channel_id)
		return -EINVAL;

	list_for_each_entry(channel, &this->channel_ids, list) {
		if (channel->id == channel_id)
			return -EEXIST;
	}

	channel = kmalloc(sizeof(struct channels), GFP_KERNEL);
	if (!channel)
		return -ENOMEM;
	channel->id = channel_id;

	res = open(this, channel_id);
	if (res) {
		kfree(channel);
		pr_err("open fail %d\n", channel_id);
		return res;
	}
	list_add(&channel->list, &this->channel_ids);
	return 0;
}
EXPORT_SYMBOL(adt_add_monitor);

int adt_del_monitor(struct adt_instance *this, const int channel_id)
{
	struct list_head *cur, *bak;
	struct channels *channel;
	int res;

	if (!this || !channel_id)
		return -EINVAL;

	list_for_each_safe(cur, bak, &this->channel_ids) {
		channel = list_entry(cur, struct channels, list);
		if (channel->id == channel_id) {
			res = close(this, channel_id, NULL);
			list_del(cur);
			kfree(channel);
			return res;
		}
	}
	return -ENXIO;
}
EXPORT_SYMBOL(adt_del_monitor);
