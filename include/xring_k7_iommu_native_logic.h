/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Pure C11 freestanding behavioral models for:
 *  1. xring_iommu_dma.c native non-GKI Linux 7.x probe_finalize + bus_notifier
 *     DMA-ops attachment, domain-type filtering, save/restore & teardown.
 *  2. dksm_iommu.c native non-GKI Linux 7.x kprobe dma_buf_release synchronous
 *     unlink + deferred reclaim workqueue + ABA (file, ops, size) fallback.
 *  3. os_cpu_vip_sched.c Linux 6.18+/7.x VIP priority queue, preemption CPU
 *     lookup, anti-starvation wait-time arbitration & perf-actuator ABI.
 */
#ifndef _XRING_K7_IOMMU_NATIVE_LOGIC_H_
#define _XRING_K7_IOMMU_NATIVE_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define XRING_K7_IOMMU_NATIVE_API_REV	1U

/* ========================================================================
 * Part 1: xring_iommu_dma native non-GKI Linux 7.x DMA-ops state machine
 * ======================================================================== */

enum xring_k7_iommu_domain_type {
	XRING_K7_DOM_NONE = 0,
	XRING_K7_DOM_BLOCKED = 1,
	XRING_K7_DOM_IDENTITY = 2,
	XRING_K7_DOM_UNMANAGED = 3,
	XRING_K7_DOM_DMA = 4,
	XRING_K7_DOM_DMA_FQ = 5,
};

enum xring_k7_bus_action {
	XRING_K7_BUS_BIND_DRIVER = 1,
	XRING_K7_BUS_BOUND_DRIVER = 2,
	XRING_K7_BUS_DEL_DEVICE = 3,
	XRING_K7_BUS_REMOVED_DEVICE = 4,
	XRING_K7_BUS_OTHER = 99,
};

struct xring_k7_dma_dev {
	uint64_t dev_id;
	uint64_t iommu_owner_id;
	bool has_iommu_priv;
	enum xring_k7_iommu_domain_type domain_type;
	uint64_t dma_ops_tag;
	bool dma_iommu;
};

#define XRING_K7_DMA_OPS_DEFAULT	0x1000ULL
#define XRING_K7_DMA_OPS_XRING		0x5852494E47ULL
#define XRING_K7_DMA_OWNER_XRING	0x534D4D55ULL
#define XRING_K7_DMA_OWNER_FOREIGN	0x464F5245ULL
#define XRING_K7_DMA_MAX_TRACKED	64U

struct xring_k7_dma_track_entry {
	bool in_use;
	struct xring_k7_dma_dev *dev;
	uint64_t prev_dma_ops;
	bool prev_dma_iommu;
};

struct xring_k7_dma_mgr {
	uint32_t init_refcnt;
	bool active;
	bool platform_nb_registered;
	bool pci_nb_registered;
	uint32_t attach_new_count;
	uint32_t reassert_count;
	uint32_t release_count;
	uint32_t tracked_count;
	struct xring_k7_dma_track_entry entries[XRING_K7_DMA_MAX_TRACKED];
};

static inline void xring_k7_dma_mgr_reset(struct xring_k7_dma_mgr *m)
{
	if (!m)
		return;
	memset(m, 0, sizeof(*m));
}

static inline bool xring_k7_dma_dev_is_managed(const struct xring_k7_dma_dev *dev)
{
	return dev && dev->iommu_owner_id == XRING_K7_DMA_OWNER_XRING && dev->has_iommu_priv;
}

static inline bool xring_k7_dma_domain_uses_xring(enum xring_k7_iommu_domain_type t)
{
	return t == XRING_K7_DOM_DMA || t == XRING_K7_DOM_DMA_FQ;
}

static inline int xring_k7_dma_mgr_init(struct xring_k7_dma_mgr *m,
					bool fail_platform, bool fail_pci)
{
	if (!m)
		return -22;
	if (m->init_refcnt > 0U) {
		m->init_refcnt++;
		return 0;
	}
	m->active = true;
	if (fail_platform) {
		m->active = false;
		return -12;
	}
	m->platform_nb_registered = true;
	if (fail_pci) {
		m->platform_nb_registered = false;
		m->active = false;
		return -12;
	}
	m->pci_nb_registered = true;
	m->init_refcnt = 1U;
	return 0;
}

static inline void xring_k7_dma_restore_dev(struct xring_k7_dma_track_entry *e,
					    bool check_live_domain)
{
	struct xring_k7_dma_dev *dev = e->dev;

	if (dev && dev->dma_ops_tag == XRING_K7_DMA_OPS_XRING) {
		bool restore_iommu = check_live_domain && e->prev_dma_iommu &&
				     xring_k7_dma_domain_uses_xring(dev->domain_type);
		dev->dma_ops_tag = e->prev_dma_ops;
		dev->dma_iommu = restore_iommu;
	}
}

static inline void xring_k7_dma_release_dev(struct xring_k7_dma_mgr *m,
					    struct xring_k7_dma_dev *dev)
{
	uint32_t i;

	if (!m || !dev)
		return;
	for (i = 0; i < XRING_K7_DMA_MAX_TRACKED; i++) {
		if (m->entries[i].in_use && m->entries[i].dev == dev) {
			xring_k7_dma_restore_dev(&m->entries[i], false);
			m->entries[i].in_use = false;
			m->entries[i].dev = NULL;
			m->tracked_count--;
			m->release_count++;
			return;
		}
	}
}

static inline int xring_k7_dma_attach_dev(struct xring_k7_dma_mgr *m,
					  struct xring_k7_dma_dev *dev)
{
	uint32_t i;
	int free_slot = -1;

	if (!m || !dev)
		return 0;
	if (!xring_k7_dma_dev_is_managed(dev))
		return 0;
	if (!xring_k7_dma_domain_uses_xring(dev->domain_type)) {
		xring_k7_dma_release_dev(m, dev);
		return 0;
	}
	if (!m->active)
		return 0;

	for (i = 0; i < XRING_K7_DMA_MAX_TRACKED; i++) {
		if (m->entries[i].in_use) {
			if (m->entries[i].dev == dev) {
				dev->dma_ops_tag = XRING_K7_DMA_OPS_XRING;
				dev->dma_iommu = false;
				m->reassert_count++;
				return 0;
			}
		} else if (free_slot < 0) {
			free_slot = (int)i;
		}
	}
	if (free_slot < 0)
		return -12;

	m->entries[free_slot].in_use = true;
	m->entries[free_slot].dev = dev;
	m->entries[free_slot].prev_dma_ops =
		(dev->dma_ops_tag == XRING_K7_DMA_OPS_XRING) ? XRING_K7_DMA_OPS_DEFAULT : dev->dma_ops_tag;
	m->entries[free_slot].prev_dma_iommu = dev->dma_iommu;
	dev->dma_ops_tag = XRING_K7_DMA_OPS_XRING;
	dev->dma_iommu = false;
	m->tracked_count++;
	m->attach_new_count++;
	return 0;
}

static inline int xring_k7_dma_bus_notify(struct xring_k7_dma_mgr *m,
					  enum xring_k7_bus_action action,
					  struct xring_k7_dma_dev *dev)
{
	if (!m || !dev)
		return 0;
	if (!m->platform_nb_registered && !m->pci_nb_registered)
		return 0;
	switch (action) {
	case XRING_K7_BUS_BIND_DRIVER:
	case XRING_K7_BUS_BOUND_DRIVER:
		return xring_k7_dma_attach_dev(m, dev);
	case XRING_K7_BUS_DEL_DEVICE:
	case XRING_K7_BUS_REMOVED_DEVICE:
		xring_k7_dma_release_dev(m, dev);
		return 0;
	default:
		return 0;
	}
}

static inline void xring_k7_dma_mgr_exit(struct xring_k7_dma_mgr *m)
{
	uint32_t i;

	if (!m || m->init_refcnt == 0U)
		return;
	m->init_refcnt--;
	if (m->init_refcnt > 0U)
		return;

	m->active = false;
	m->pci_nb_registered = false;
	m->platform_nb_registered = false;

	for (i = 0; i < XRING_K7_DMA_MAX_TRACKED; i++) {
		if (m->entries[i].in_use) {
			xring_k7_dma_restore_dev(&m->entries[i], true);
			m->entries[i].in_use = false;
			m->entries[i].dev = NULL;
			m->tracked_count--;
			m->release_count++;
		}
	}
}

/* ========================================================================
 * Part 2: dksm_iommu native non-GKI Linux 7.x kprobe + reclaim + ABA model
 * ======================================================================== */

#define XRING_K7_DKSM_MAX_NODES		512U

struct xring_k7_dksm_dmabuf {
	uint64_t addr_key;
	uint64_t file_id;
	uint64_t ino;
	uint64_t ops_id;
	uint64_t size;
};

struct xring_k7_dksm_node {
	bool in_tree;
	bool in_reclaim;
	bool allocated;
	uint64_t key;
	uint64_t file_id;
	uint64_t ino;
	uint64_t ops_id;
	uint64_t size;
	uint64_t iova;
	uint64_t refcnt;
};

struct xring_k7_dksm_ctx {
	bool inited;
	bool active;
	bool kprobe_armed;
	uint64_t next_iova;
	uint32_t live_allocs;
	uint32_t tree_count;
	uint32_t reclaim_pending;
	uint64_t kprobe_reclaims;
	uint64_t aba_evictions;
	uint64_t destroyed_total;
	struct xring_k7_dksm_node slots[XRING_K7_DKSM_MAX_NODES];
};

static inline void xring_k7_dksm_init(struct xring_k7_dksm_ctx *c, bool arm_kprobe)
{
	if (!c)
		return;
	memset(c, 0, sizeof(*c));
	c->inited = true;
	c->active = true;
	c->kprobe_armed = arm_kprobe;
	c->next_iova = 0x10000000ULL;
}

static inline bool xring_k7_dksm_node_matches(const struct xring_k7_dksm_node *n,
					      const struct xring_k7_dksm_dmabuf *db)
{
	return n->file_id == db->file_id && n->ino == db->ino &&
	       n->ops_id == db->ops_id && n->size == db->size;
}

static inline void xring_k7_dksm_destroy_slot(struct xring_k7_dksm_ctx *c, uint32_t idx)
{
	if (!c->slots[idx].allocated)
		return;
	c->slots[idx].allocated = false;
	c->slots[idx].in_tree = false;
	c->slots[idx].in_reclaim = false;
	c->live_allocs--;
	c->destroyed_total++;
}

static inline int xring_k7_dksm_map(struct xring_k7_dksm_ctx *c,
				    const struct xring_k7_dksm_dmabuf *db,
				    uint64_t *out_iova)
{
	uint32_t i;
	int free_slot = -1;

	if (!c || !db || !db->addr_key || !db->size)
		return -22;
	if (!c->inited || !c->active)
		return -19; /* -ENODEV */

	for (i = 0; i < XRING_K7_DKSM_MAX_NODES; i++) {
		if (c->slots[i].in_tree && c->slots[i].key == db->addr_key) {
			if (xring_k7_dksm_node_matches(&c->slots[i], db)) {
				c->slots[i].refcnt++;
				if (out_iova)
					*out_iova = c->slots[i].iova;
				return 0;
			}
			/* ABA recycled dmabuf address: evict stale entry before remap */
			c->slots[i].in_tree = false;
			c->tree_count--;
			c->aba_evictions++;
			xring_k7_dksm_destroy_slot(c, i);
			break;
		}
	}

	for (i = 0; i < XRING_K7_DKSM_MAX_NODES; i++) {
		if (!c->slots[i].allocated) {
			free_slot = (int)i;
			break;
		}
	}
	if (free_slot < 0)
		return -12;

	c->slots[free_slot].allocated = true;
	c->slots[free_slot].in_tree = true;
	c->slots[free_slot].in_reclaim = false;
	c->slots[free_slot].key = db->addr_key;
	c->slots[free_slot].file_id = db->file_id;
	c->slots[free_slot].ino = db->ino;
	c->slots[free_slot].ops_id = db->ops_id;
	c->slots[free_slot].size = db->size;
	c->slots[free_slot].iova = c->next_iova;
	c->slots[free_slot].refcnt = 1ULL;
	c->next_iova += ((db->size + 0x3FFFULL) & ~0x3FFFULL);
	c->live_allocs++;
	c->tree_count++;
	if (out_iova)
		*out_iova = c->slots[free_slot].iova;
	return 0;
}

static inline void xring_k7_dksm_unmap(struct xring_k7_dksm_ctx *c, uint64_t addr_key)
{
	uint32_t i;

	if (!c || !addr_key)
		return;
	for (i = 0; i < XRING_K7_DKSM_MAX_NODES; i++) {
		if (c->slots[i].in_tree && c->slots[i].key == addr_key) {
			c->slots[i].in_tree = false;
			c->tree_count--;
			xring_k7_dksm_destroy_slot(c, i);
			return;
		}
	}
}

/* Synchronous kprobe pre_handler: unlinks from tree BEFORE dmabuf kfree, defers destroy */
static inline bool xring_k7_dksm_kprobe_release_pre(struct xring_k7_dksm_ctx *c,
						    uint64_t addr_key)
{
	uint32_t i;

	if (!c || !c->active || !c->kprobe_armed || !addr_key)
		return false;
	for (i = 0; i < XRING_K7_DKSM_MAX_NODES; i++) {
		if (c->slots[i].in_tree && c->slots[i].key == addr_key) {
			c->slots[i].in_tree = false;
			c->tree_count--;
			c->slots[i].in_reclaim = true;
			c->reclaim_pending++;
			c->kprobe_reclaims++;
			return true;
		}
	}
	return false;
}

static inline uint32_t xring_k7_dksm_reclaim_worker(struct xring_k7_dksm_ctx *c)
{
	uint32_t i, reclaimed = 0U;

	if (!c)
		return 0U;
	for (i = 0; i < XRING_K7_DKSM_MAX_NODES; i++) {
		if (c->slots[i].in_reclaim) {
			c->slots[i].in_reclaim = false;
			c->reclaim_pending--;
			xring_k7_dksm_destroy_slot(c, i);
			reclaimed++;
		}
	}
	return reclaimed;
}

static inline void xring_k7_dksm_deinit(struct xring_k7_dksm_ctx *c)
{
	uint32_t i;

	if (!c || !c->inited)
		return;
	c->active = false;
	c->kprobe_armed = false;
	(void)xring_k7_dksm_reclaim_worker(c);
	for (i = 0; i < XRING_K7_DKSM_MAX_NODES; i++) {
		if (c->slots[i].in_tree) {
			c->slots[i].in_tree = false;
			c->tree_count--;
			xring_k7_dksm_destroy_slot(c, i);
		}
	}
	c->inited = false;
}

/* ========================================================================
 * Part 3: os_cpu_vip_sched OS4 ABI constants & scheduling arbitration model
 * ======================================================================== */

#define XRING_VIP_DEFAULT_WAIT_THRES_NS		50000000ULL
#define XRING_VIP_DEFAULT_VIP_WAIT_THRES_NS	3000000ULL
#define XRING_VIP_STARVE_GRACE_NS		1000000ULL
#define XRING_VIP_OPT_WAIT_UTIL_THRES		256UL /* SCHED_CAPACITY_SCALE >> 2 */
#define XRING_VIP_CMD_SET_PRIO			0x4008781eU
#define XRING_VIP_CMD_SET_WAIT_THRES		0x40107824U
#define XRING_VIP_TASK_VENDOR_LAST_WAKE_OFF	0x120U
#define XRING_VIP_TASK_VENDOR_LAST_ENQ_OFF	0x130U
#define XRING_VIP_TASK_VENDOR_VIP_OFF		0x210U

struct xring_vip_io_cfg_abi {
	int32_t pid;
	uint32_t prio;
};

struct xring_vip_wait_thres_abi {
	uint64_t wait_time_thres;
	uint64_t vip_wait_time_thres;
};

static inline uint64_t xring_vip_calc_wait_ns(uint64_t now, uint64_t last_wake_ts,
					      uint64_t last_enq_ts, bool is_curr,
					      uint64_t starve_ts)
{
	uint64_t last_ts;

	if (is_curr && now >= starve_ts && (now - starve_ts) > XRING_VIP_STARVE_GRACE_NS)
		return 0ULL;
	last_ts = (last_wake_ts > last_enq_ts) ? last_wake_ts : last_enq_ts;
	return (now > last_ts) ? (now - last_ts) : 0ULL;
}

/* Returns true if VIP replacement should be skipped to avoid starving orig_task */
static inline bool xring_vip_should_yield_starved(uint64_t orig_wait_ns,
						  uint64_t vip_wait_ns,
						  uint64_t wait_thres_ns,
						  uint64_t vip_wait_thres_ns)
{
	return orig_wait_ns > wait_thres_ns && vip_wait_ns < vip_wait_thres_ns;
}

static inline bool xring_vip_optimistic_wait(uint64_t next_util, uint64_t opt_wait_util)
{
	return next_util < opt_wait_util;
}

static inline int xring_vip_find_preempt_cpu(uint32_t cpumask_bits,
					     const uint32_t *preempt_state, int ncpus)
{
	int cpu;

	if (!preempt_state || ncpus <= 0 || ncpus > 32)
		return -1;
	for (cpu = 0; cpu < ncpus; cpu++) {
		if (!(cpumask_bits & (1U << (uint32_t)cpu)))
			continue;
		if (preempt_state[cpu] != 0U) /* != VIP_PREEMPT_NONE */
			return cpu;
	}
	return -1;
}

#endif /* _XRING_K7_IOMMU_NATIVE_LOGIC_H_ */
