// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2022-2025, X-Ring technologies Inc., All rights reserved.
 */

#include "private_inc/shub_buffer.h"
#include <asm/barrier.h>
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/string.h>

static inline uint32_t buffer_usage_pair(struct buffer_s const *const buffer,
					 uint8_t const *beg, uint8_t const *end)
{
	if (beg <= end)
		return (uint32_t)(end - beg);
	return (uint32_t)(end - buffer->buffer) +
	       (buffer->size - (uint32_t)(beg - buffer->buffer) + 1U);
}

bool buffer_empty(struct buffer_s const *const buffer)
{
	if (!buffer)
		return true;
	return READ_ONCE(buffer->begin) == smp_load_acquire(&buffer->end);
}

uint32_t buffer_usage(struct buffer_s const *const buffer)
{
	uint8_t *beg;
	uint8_t *end;

	if (!buffer)
		return 0;
	beg = smp_load_acquire(&buffer->begin);
	end = smp_load_acquire(&buffer->end);
	return buffer_usage_pair(buffer, beg, end);
}

bool buffer_full(struct buffer_s const *const buffer)
{
	if (!buffer)
		return true;
	return buffer_usage(buffer) == buffer->size;
}

uint32_t buffer_left(struct buffer_s const *const buffer)
{
	uint32_t used;

	if (!buffer)
		return 0;
	used = buffer_usage(buffer);
	return used >= buffer->size ? 0U : (buffer->size - used);
}

int buffer_init(struct buffer_s **buffer, const uint32_t size)
{
	struct buffer_s *tmp;

	if (!buffer || !size)
		return -EINVAL;
	if (size >= BUFFER_MAX)
		return -EINVAL;

	tmp = kmalloc(sizeof(struct buffer_s), GFP_KERNEL);
	if (!tmp)
		goto fail;

	tmp->buffer = kmalloc(sizeof(uint8_t) * size + 1, GFP_KERNEL);
	if (!tmp->buffer)
		goto fail;

	tmp->size = size;
	tmp->begin = tmp->buffer;
	tmp->end = tmp->buffer;
	init_completion(&tmp->ready);
	spin_lock_init(&tmp->read_lock);
	spin_lock_init(&tmp->write_lock);
	*buffer = tmp;
	return 0;
fail:
	if (!tmp)
		return -ENOMEM;
	kfree(tmp->buffer);
	kfree(tmp);
	return -ENOMEM;
}

int buffer_deinit(struct buffer_s *buffer)
{
	if (!buffer)
		return -EINVAL;
	kfree(buffer->buffer);
	kfree(buffer);
	return 0;
}

int buffer_reset(struct buffer_s *buffer)
{
	if (!buffer)
		return -EINVAL;
	WRITE_ONCE(buffer->begin, buffer->buffer);
	smp_store_release(&buffer->end, buffer->buffer);
	return 0;
}

static inline uint32_t handle_read(struct buffer_s const *const buffer,
				   uint8_t *beg, uint8_t *end,
				   rw_data read_cb, void *arg)
{
	if (beg <= end)
		return read_cb(beg, (uint32_t)(end - beg), beg, 0U, arg);
	return read_cb(beg,
		       (buffer->size - (uint32_t)(beg - buffer->buffer) + 1U),
		       buffer->buffer, (uint32_t)(end - buffer->buffer), arg);
}

int buffer_read(struct buffer_s *buffer, rw_data read_cb, void *arg)
{
	uint8_t *beg;
	uint8_t *end;
	uint32_t avail;
	uint32_t num;
	uint32_t tmp;

	if (!buffer || !read_cb)
		return -EINVAL;
	beg = READ_ONCE(buffer->begin);
	end = smp_load_acquire(&buffer->end);
	if (beg == end)
		return -ENODATA;
	avail = buffer_usage_pair(buffer, beg, end);
	num = handle_read(buffer, beg, end, read_cb, arg);
	if (num > avail)
		return -ENOSPC;

	tmp = (uint32_t)(beg - buffer->buffer);
	tmp = (tmp + num) % (buffer->size + 1U);
	smp_store_release(&buffer->begin, buffer->buffer + tmp);
	return (int)num;
}

int buffer_read_with_lock(struct buffer_s *buffer, rw_data read_cb, void *arg)
{
	uint8_t *beg;
	uint8_t *end;
	uint32_t avail;
	uint32_t num;
	uint32_t tmp;
	int ret;

	if (!buffer || !read_cb)
		return -EINVAL;
	spin_lock(&buffer->read_lock);
	beg = READ_ONCE(buffer->begin);
	end = smp_load_acquire(&buffer->end);
	if (beg == end) {
		ret = -EAGAIN;
		goto fail;
	}
	avail = buffer_usage_pair(buffer, beg, end);
	num = handle_read(buffer, beg, end, read_cb, arg);
	if (num > avail) {
		ret = -ENOSPC;
		goto fail;
	}
	tmp = (uint32_t)(beg - buffer->buffer);
	tmp = (tmp + num) % (buffer->size + 1U);
	smp_store_release(&buffer->begin, buffer->buffer + tmp);
	ret = (int)num;
fail:
	spin_unlock(&buffer->read_lock);
	return ret;
}

static inline uint32_t handle_write(struct buffer_s const *const buffer,
				    uint8_t *beg, uint8_t *end,
				    rw_data write_cb, void *arg)
{
	if (beg > end)
		return write_cb(end, (uint32_t)(beg - end - 1), end, 0U, arg);
	if (beg == buffer->buffer)
		return write_cb(end,
				buffer->size - (uint32_t)(end - buffer->buffer),
				buffer->buffer, 0U, arg);
	return write_cb(end,
			(buffer->size - (uint32_t)(end - buffer->buffer) + 1U),
			buffer->buffer, (uint32_t)(beg - buffer->buffer - 1),
			arg);
}

int buffer_write(struct buffer_s *buffer, rw_data write_cb, void *arg)
{
	uint8_t *beg;
	uint8_t *end;
	uint32_t used;
	uint32_t avail;
	uint32_t num;
	uint32_t tmp;

	if (!buffer || !write_cb)
		return -EINVAL;
	beg = smp_load_acquire(&buffer->begin);
	end = READ_ONCE(buffer->end);
	used = buffer_usage_pair(buffer, beg, end);
	if (used >= buffer->size)
		return -ENOSPC;
	avail = buffer->size - used;

	num = handle_write(buffer, beg, end, write_cb, arg);
	if (num > avail)
		return -ENOSPC;
	tmp = (uint32_t)(end - buffer->buffer);
	tmp = (tmp + num) % (buffer->size + 1U);
	smp_store_release(&buffer->end, buffer->buffer + tmp);
	return (int)num;
}

int buffer_write_with_lock(struct buffer_s *buffer, rw_data write_cb, void *arg)
{
	uint8_t *beg;
	uint8_t *end;
	uint32_t used;
	uint32_t avail;
	uint32_t num;
	uint32_t tmp;
	int ret;

	if (!buffer || !write_cb)
		return -EINVAL;
	spin_lock(&buffer->write_lock);
	beg = smp_load_acquire(&buffer->begin);
	end = READ_ONCE(buffer->end);
	used = buffer_usage_pair(buffer, beg, end);
	if (used >= buffer->size) {
		ret = -ENOSPC;
		goto fail;
	}
	avail = buffer->size - used;

	num = handle_write(buffer, beg, end, write_cb, arg);
	if (num > avail) {
		ret = -ENOSPC;
		goto fail;
	}

	tmp = (uint32_t)(end - buffer->buffer);
	tmp = (tmp + num) % (buffer->size + 1U);
	smp_store_release(&buffer->end, buffer->buffer + tmp);
	ret = (int)num;

fail:
	spin_unlock(&buffer->write_lock);
	return ret;
}
