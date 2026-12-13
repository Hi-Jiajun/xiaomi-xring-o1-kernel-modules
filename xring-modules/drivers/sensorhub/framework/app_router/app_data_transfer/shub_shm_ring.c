// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room OS4.0.5.0 SensorHub 32 KiB shared-memory ring (0x45478000).
 *
 * Layout locked by static_assert against xring_o1_abi_contracts.h:
 *   - +0x0000..+0x003F (64 B): struct xring_shub_shm_manager
 *   - +0x0040..+0x7FFF (32704 B): packet ring data area
 *   - Each packet starts with 32 B struct xring_shub_shm_pkt_hdr:
 *       magic == 0xAA1234BB, wrap_marker == 0xFF1234EE (or data_len == 0).
 */
#include <linux/atomic.h>
#include <asm/barrier.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/string.h>
#include <linux/types.h>
#include <xring_o1_abi_contracts.h>
#include "inc/shub_shm_ring.h"

static_assert(sizeof(struct xring_shub_shm_manager) == 64,
	      "shub_shm_manager must be 64 bytes");
static_assert(sizeof(struct xring_shub_shm_pkt_hdr) == 32,
	      "shub_shm_pkt_hdr must be 32 bytes");

#define SHUB_SHM_INIT_POLL_TRIES 100
#define SHUB_SHM_INIT_POLL_MS    20

static DEFINE_MUTEX(g_shm_init_lock);
static void __iomem *g_ap_shm_manager_base;
static void __iomem *g_ap_shm_data_base;
static atomic_t g_shm_read_lock = ATOMIC_INIT(0);
static atomic_t g_shm_tx_initialized = ATOMIC_INIT(0);

int shm_manager_init(void)
{
	void __iomem *base;
	int i;

	mutex_lock(&g_shm_init_lock);
	base = READ_ONCE(g_ap_shm_manager_base);
	if (atomic_read(&g_shm_tx_initialized) == 1 && base) {
		mutex_unlock(&g_shm_init_lock);
		return 0;
	}

	if (!base) {
		base = ioremap_wc(XRING_SHUB_SHM_PHYS, XRING_SHUB_SHM_SIZE);
		if (!base) {
			mutex_unlock(&g_shm_init_lock);
			return -ENOMEM;
		}
		WRITE_ONCE(g_ap_shm_manager_base, base);
		WRITE_ONCE(g_ap_shm_data_base, base + XRING_SHUB_SHM_HDR_SIZE);
	}

	for (i = 0; i < SHUB_SHM_INIT_POLL_TRIES; i++) {
		if (readl(base + offsetof(struct xring_shub_shm_manager, shub_init_ready)) == 1U) {
			atomic_set_release(&g_shm_tx_initialized, 1);
			break;
		}
		msleep(SHUB_SHM_INIT_POLL_MS);
	}

	pr_info("shub_shm: init ready=%d hw_ready=%u\n",
		atomic_read(&g_shm_tx_initialized),
		readl(base + offsetof(struct xring_shub_shm_manager, shub_init_ready)));
	mutex_unlock(&g_shm_init_lock);
	return 0;
}

void shm_manager_uninit(void)
{
	void __iomem *base;

	mutex_lock(&g_shm_init_lock);
	atomic_set(&g_shm_tx_initialized, 0);
	while (atomic_cmpxchg(&g_shm_read_lock, 0, 1) != 0)
		cpu_relax();
	base = xchg(&g_ap_shm_manager_base, NULL);
	WRITE_ONCE(g_ap_shm_data_base, NULL);
	atomic_set_release(&g_shm_read_lock, 0);
	if (base)
		iounmap(base);
	mutex_unlock(&g_shm_init_lock);
}

int shub_shm_get_manager_info(struct xring_shub_shm_manager *out)
{
	void __iomem *base;

	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));

	if (atomic_read_acquire(&g_shm_tx_initialized) != 1)
		return -ENODEV;
	if (atomic_cmpxchg(&g_shm_read_lock, 0, 1) != 0)
		return -EBUSY;

	base = READ_ONCE(g_ap_shm_manager_base);
	if (!base) {
		atomic_set_release(&g_shm_read_lock, 0);
		return -ENODEV;
	}

	rmb();
	out->ver_or_total = readl(base + offsetof(struct xring_shub_shm_manager, ver_or_total));
	out->buffer_size  = readl(base + offsetof(struct xring_shub_shm_manager, buffer_size));
	out->stat_14      = readl(base + offsetof(struct xring_shub_shm_manager, stat_14));
	out->write_pos    = readl(base + offsetof(struct xring_shub_shm_manager, write_pos));
	out->read_pos     = readl(base + offsetof(struct xring_shub_shm_manager, read_pos));
	out->write_cnt    = readl(base + offsetof(struct xring_shub_shm_manager, write_cnt));
	out->read_cnt     = readl(base + offsetof(struct xring_shub_shm_manager, read_cnt));
	out->stat_28      = readl(base + offsetof(struct xring_shub_shm_manager, stat_28));
	out->shub_init_ready = readl(base + offsetof(struct xring_shub_shm_manager, shub_init_ready));
	atomic_set_release(&g_shm_read_lock, 0);
	return 0;
}

bool shub_shm_has_packet(void)
{
	void __iomem *base;
	u32 wcnt, rcnt;

	if (atomic_read_acquire(&g_shm_tx_initialized) != 1)
		return false;
	if (atomic_cmpxchg(&g_shm_read_lock, 0, 1) != 0)
		return false;
	base = READ_ONCE(g_ap_shm_manager_base);
	if (!base) {
		atomic_set_release(&g_shm_read_lock, 0);
		return false;
	}
	rmb();
	wcnt = readl(base + offsetof(struct xring_shub_shm_manager, write_cnt));
	rcnt = readl(base + offsetof(struct xring_shub_shm_manager, read_cnt));
	atomic_set_release(&g_shm_read_lock, 0);
	return wcnt != rcnt;
}

static void shub_shm_drain_io(void __iomem *base, u32 wpos, u32 wcnt, u32 data_cap)
{
	u32 safe_wpos = (wpos < data_cap) ? wpos : 0U;

	writel(safe_wpos, base + offsetof(struct xring_shub_shm_manager, read_pos));
	writel(wcnt, base + offsetof(struct xring_shub_shm_manager, read_cnt));
	wmb();
}

int shub_shm_read_packet(u8 *out_buf, u32 out_cap, u32 *out_len)
{
	void __iomem *base;
	void __iomem *data_base;
	struct xring_shub_shm_pkt_hdr hdr;
	u32 rpos, wpos, wcnt, rcnt, data_cap, next_pos;
	bool wrapped = false;
	int ret = 0;

	if (!out_buf || !out_len)
		return -EINVAL;
	if (atomic_read_acquire(&g_shm_tx_initialized) != 1)
		return -ENODEV;
	if (atomic_cmpxchg(&g_shm_read_lock, 0, 1) != 0)
		return -EBUSY;

	base = READ_ONCE(g_ap_shm_manager_base);
	data_base = READ_ONCE(g_ap_shm_data_base);
	if (!base || !data_base) {
		ret = -ENODEV;
		goto out_unlock;
	}

	rmb();
	rpos = readl(base + offsetof(struct xring_shub_shm_manager, read_pos));
	wpos = readl(base + offsetof(struct xring_shub_shm_manager, write_pos));
	wcnt = readl(base + offsetof(struct xring_shub_shm_manager, write_cnt));
	rcnt = readl(base + offsetof(struct xring_shub_shm_manager, read_cnt));
	data_cap = readl(base + offsetof(struct xring_shub_shm_manager, buffer_size));

	if (data_cap < sizeof(hdr) || data_cap > XRING_SHUB_SHM_DATA_CAP) {
		ret = -EINVAL;
		goto out_unlock;
	}
	if (wcnt == rcnt) {
		if (rpos != wpos)
			shub_shm_drain_io(base, wpos, wcnt, data_cap);
		ret = -ENODATA;
		goto out_unlock;
	}
	if (rpos >= data_cap) {
		shub_shm_drain_io(base, wpos, wcnt, data_cap);
		ret = -EFAULT;
		goto out_unlock;
	}

	for (;;) {
		if (data_cap - rpos < sizeof(hdr)) {
			if (wrapped) {
				shub_shm_drain_io(base, wpos, wcnt, data_cap);
				ret = -EFAULT;
				goto out_unlock;
			}
			writel(0U, base + offsetof(struct xring_shub_shm_manager, read_pos));
			wmb();
			rpos = 0U;
			wrapped = true;
			continue;
		}
		memset(&hdr, 0, sizeof(hdr));
		memcpy_fromio(&hdr, data_base + rpos, sizeof(hdr));
		if (hdr.magic != XRING_SHUB_PKT_MAGIC) {
			shub_shm_drain_io(base, wpos, wcnt, data_cap);
			ret = wrapped ? -EFAULT : -EIO;
			goto out_unlock;
		}
		if (hdr.data_len == 0U || hdr.wrap_marker == XRING_SHUB_PKT_WRAP_MARKER) {
			if (wrapped) {
				shub_shm_drain_io(base, wpos, wcnt, data_cap);
				ret = -EFAULT;
				goto out_unlock;
			}
			writel(0U, base + offsetof(struct xring_shub_shm_manager, read_pos));
			wmb();
			rpos = 0U;
			wrapped = true;
			continue;
		}
		break;
	}

	/* Overflow-safe bounds check against mapped 32 KiB ring region */
	if (hdr.data_len > data_cap - rpos - (u32)sizeof(hdr)) {
		shub_shm_drain_io(base, wpos, wcnt, data_cap);
		ret = -EFAULT;
		goto out_unlock;
	}
	if (hdr.data_len > out_cap) {
		ret = -ENOMEM;
		goto out_unlock;
	}

	memcpy_fromio(out_buf, data_base + rpos + sizeof(hdr), hdr.data_len);
	*out_len = hdr.data_len;

	next_pos = rpos + (u32)sizeof(hdr) + hdr.data_len;
	writel((next_pos < data_cap) ? next_pos : 0U,
	       base + offsetof(struct xring_shub_shm_manager, read_pos));
	writel(rcnt + 1U, base + offsetof(struct xring_shub_shm_manager, read_cnt));
	wmb();

out_unlock:
	atomic_set_release(&g_shm_read_lock, 0);
	return ret;
}
