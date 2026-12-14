// SPDX-License-Identifier: GPL-2.0
/*
 *  Command Priority Queueing I/O scheduler (OS4.0.5.0 5-level QoS parity)
 */
#include <linux/atomic.h>
#include <linux/bio.h>
#include <linux/blk-mq.h>
#include <linux/blkdev.h>
#include <linux/cgroup.h>
#include <linux/compiler.h>
#include <linux/ctype.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/ioprio.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/rbtree.h>
#include <linux/rcupdate.h>
#include <linux/sbitmap.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#include <soc/xring/qos_inherit.h>
#include <trace/events/block.h>

#include "elevator.h"
#include "blk.h"
#include "blk-mq.h"
#include "blk-mq-sched.h"

#define CPQ_DIR_READ		0U
#define CPQ_DIR_WRITE		1U
#define CPQ_DIR_COUNT		2U

#define CPQ_LEVEL_COUNT		5U
#define CPQ_QOS_LEVEL0_MIN	7U
#define CPQ_QOS_LEVEL1_MIN	6U
#define CPQ_SYSFS_BUF_MAX	128U

static const int default_writes_starved = 2;
static const int default_fifo_batch = 16;

static const u32 default_level_budget[CPQ_LEVEL_COUNT] = {
	8U, 4U, 2U, 1U, 1U,
};

static const u32 default_level_depth_pct[CPQ_LEVEL_COUNT] = {
	100U, 100U, 100U, 75U, 50U,
};

static const unsigned long default_prio_aging_expire[CPQ_LEVEL_COUNT] = {
	1UL, 2UL, 4UL, 8UL, 16UL,
};

struct io_stats_per_level {
	u32 inserted;
	u32 merged;
	u32 dispatched;
	atomic_t completed;
};

struct cpq_per_level {
	struct list_head dispatch;
	struct rb_root sort_list[CPQ_DIR_COUNT];
	struct list_head fifo_list[CPQ_DIR_COUNT];
	struct io_stats_per_level stats;
	u32 budget;
	u32 budget_used;
};

struct cpq_data {
	struct cpq_per_level per_level[CPQ_LEVEL_COUNT];
	u32 last_dir;
	unsigned int batching;
	unsigned int starved;
	int fifo_batch;
	int writes_starved;
	int front_merges;
	u32 async_depth;
	unsigned long prio_aging_expire[CPQ_LEVEL_COUNT];
	u32 level_depth_pct[CPQ_LEVEL_COUNT];
	int cpq_log;
	spinlock_t lock;
	struct request_queue *queue;
};

static inline unsigned int cpq_rq_dir(const struct request *rq)
{
	return rq_data_dir(rq) == WRITE ? CPQ_DIR_WRITE : CPQ_DIR_READ;
}

static inline unsigned int cpq_bio_dir(const struct bio *bio)
{
	return bio_data_dir(bio) == WRITE ? CPQ_DIR_WRITE : CPQ_DIR_READ;
}

static inline struct rb_root *
cpq_rb_root(struct cpq_per_level *per_level, const struct request *rq)
{
	return &per_level->sort_list[cpq_rq_dir(rq)];
}

static inline u32 cpq_queued(const struct cpq_per_level *per_level)
{
	return per_level->stats.inserted -
	       (u32)atomic_read(&per_level->stats.completed);
}

static bool cpq_is_background_task(struct task_struct *task)
{
	struct cgroup_subsys_state *css;
	const char *name;
	bool is_bg = true;

	if (!task)
		return true;

	rcu_read_lock();
	css = task_css(task, cpuset_cgrp_id);
	if (css && css->cgroup && css->cgroup->kn && css->cgroup->kn->name) {
		name = css->cgroup->kn->name;
		is_bg = strncmp(name, "background", 11) == 0;
	}
	rcu_read_unlock();

	return is_bg;
}

static unsigned int cpq_classify_task_level(struct task_struct *task)
{
	if (task) {
		u32 qos = get_qos_lvl(task);

		if (qos >= CPQ_QOS_LEVEL0_MIN)
			return 0U;
		if (qos >= CPQ_QOS_LEVEL1_MIN)
			return 1U;
	}

	return cpq_is_background_task(task) ? 3U : 2U;
}

static unsigned int cpq_classify_rq_level(struct task_struct *task,
					  const struct request *rq)
{
	if (task) {
		u32 qos = get_qos_lvl(task);

		if (qos >= CPQ_QOS_LEVEL0_MIN)
			return 0U;
		if (qos >= CPQ_QOS_LEVEL1_MIN)
			return 1U;
	}

	if (rq && rq->bio) {
		u8 ioclass = IOPRIO_PRIO_CLASS(rq->bio->bi_ioprio);

		if (ioclass == IOPRIO_CLASS_RT)
			return 0U;
		if (ioclass == IOPRIO_CLASS_IDLE &&
		    cpq_is_background_task(task))
			return 4U;
	}

	return cpq_is_background_task(task) ? 3U : 2U;
}

static inline struct cpq_per_level *
cpq_level_from_rq(struct cpq_data *cpqd, const struct request *rq)
{
	uintptr_t level = (uintptr_t)rq->elv.priv[1];

	if (level >= CPQ_LEVEL_COUNT)
		return NULL;
	return &cpqd->per_level[level];
}

static void cpq_remove_request(struct request_queue *q,
			       struct cpq_per_level *per_level,
			       struct request *rq)
{
	list_del_init(&rq->queuelist);

	if (!RB_EMPTY_NODE(&rq->rb_node))
		elv_rb_del(cpq_rb_root(per_level, rq), rq);

	elv_rqhash_del(q, rq);
	if (q->last_merge == rq)
		q->last_merge = NULL;
}

static void cpq_request_merged(struct request_queue *q, struct request *req,
			       enum elv_merge type)
{
	struct cpq_data *cpqd = q->elevator->elevator_data;
	struct cpq_per_level *per_level = cpq_level_from_rq(cpqd, req);

	if (!per_level)
		return;

	if (type == ELEVATOR_FRONT_MERGE) {
		struct rb_root *root = cpq_rb_root(per_level, req);

		elv_rb_del(root, req);
		elv_rb_add(root, req);
	}
}

static void cpq_merged_requests(struct request_queue *q, struct request *req,
				struct request *next)
{
	struct cpq_data *cpqd = q->elevator->elevator_data;
	struct cpq_per_level *per_level = cpq_level_from_rq(cpqd, next);

	lockdep_assert_held(&cpqd->lock);

	if (!per_level)
		return;

	per_level->stats.merged++;

	if (req->elv.priv[1] == next->elv.priv[1] &&
	    !list_empty(&req->queuelist) && !list_empty(&next->queuelist)) {
		if (time_before((unsigned long)next->fifo_time,
				(unsigned long)req->fifo_time)) {
			list_move(&req->queuelist, &next->queuelist);
			req->fifo_time = next->fifo_time;
		}
	}

	cpq_remove_request(q, per_level, next);
}

static inline struct request *
cpq_fifo_head(struct cpq_per_level *per_level, unsigned int data_dir)
{
	if (data_dir >= CPQ_DIR_COUNT ||
	    list_empty(&per_level->fifo_list[data_dir]))
		return NULL;

	return rq_entry_fifo(per_level->fifo_list[data_dir].next);
}

static struct request *__cpq_dispatch_request(struct cpq_data *cpqd,
					      struct cpq_per_level *per_level,
					      unsigned long latest_start)
{
	struct request *rq;
	unsigned int data_dir;
	unsigned int last_dir = cpqd->last_dir < CPQ_DIR_COUNT ?
				cpqd->last_dir : CPQ_DIR_WRITE;
	int fifo_batch = READ_ONCE(cpqd->fifo_batch);
	int writes_starved = READ_ONCE(cpqd->writes_starved);

	lockdep_assert_held(&cpqd->lock);

	if (!list_empty(&per_level->dispatch)) {
		rq = list_first_entry(&per_level->dispatch, struct request,
				      queuelist);
		if (time_after((unsigned long)rq->fifo_time, latest_start))
			return NULL;
		list_del_init(&rq->queuelist);
		goto done;
	}

	rq = cpq_fifo_head(per_level, last_dir);
	if (rq && fifo_batch > 0 && cpqd->batching < (unsigned int)fifo_batch)
		goto dispatch_request;

	if (!list_empty(&per_level->fifo_list[CPQ_DIR_READ])) {
		if (unlikely(RB_EMPTY_ROOT(&per_level->sort_list[CPQ_DIR_READ]))) {
			pr_warn_once("cpq: read fifo non-empty with empty rbtree\n");
			return NULL;
		}

		if (cpq_fifo_head(per_level, CPQ_DIR_WRITE) &&
		    (writes_starved <= 0 ||
		     cpqd->starved++ >= (unsigned int)writes_starved))
			goto dispatch_writes;

		data_dir = CPQ_DIR_READ;
		goto dispatch_find_request;
	}

	if (!list_empty(&per_level->fifo_list[CPQ_DIR_WRITE])) {
dispatch_writes:
		if (unlikely(RB_EMPTY_ROOT(&per_level->sort_list[CPQ_DIR_WRITE]))) {
			pr_warn_once("cpq: write fifo non-empty with empty rbtree\n");
			return NULL;
		}

		cpqd->starved = 0U;
		data_dir = CPQ_DIR_WRITE;
		goto dispatch_find_request;
	}

	return NULL;

dispatch_find_request:
	rq = cpq_fifo_head(per_level, data_dir);
	if (!rq)
		return NULL;

	cpqd->last_dir = data_dir;
	cpqd->batching = 0U;

dispatch_request:
	if (time_after((unsigned long)rq->fifo_time, latest_start))
		return NULL;

	cpqd->batching++;
	cpq_remove_request(rq->q, per_level, rq);
done:
	per_level->stats.dispatched++;
	rq->rq_flags |= RQF_STARTED;
	return rq;
}

static inline bool cpq_level_has_queued(const struct cpq_per_level *pl)
{
	return !list_empty(&pl->dispatch) ||
	       !list_empty(&pl->fifo_list[CPQ_DIR_READ]) ||
	       !list_empty(&pl->fifo_list[CPQ_DIR_WRITE]);
}

static struct request *cpq_dispatch_request(struct blk_mq_hw_ctx *hctx)
{
	struct cpq_data *cpqd = hctx->queue->elevator->elevator_data;
	unsigned int fallback_lvl = CPQ_LEVEL_COUNT;
	struct request *rq = NULL;
	const unsigned long now = jiffies;
	unsigned int level;

	spin_lock_irq(&cpqd->lock);

	/* Phase 1: dispatch any request past its per-level aging deadline. */
	for (level = 0U; level < CPQ_LEVEL_COUNT; level++) {
		struct cpq_per_level *pl = &cpqd->per_level[level];

		if (cpq_queued(pl) == 0U)
			continue;
		rq = __cpq_dispatch_request(cpqd, pl,
					    now - cpqd->prio_aging_expire[level]);
		if (rq)
			goto account;
	}

	/* Phase 2: strict priority for level 0 (critical QoS / RT). */
	if (cpq_queued(&cpqd->per_level[0]) != 0U) {
		rq = __cpq_dispatch_request(cpqd, &cpqd->per_level[0], now);
		if (rq)
			goto account;
	}

	/* Phase 3: weighted budget dispatch across levels 1..4. */
	for (level = 1U; level < CPQ_LEVEL_COUNT; level++) {
		struct cpq_per_level *pl = &cpqd->per_level[level];

		if (cpq_queued(pl) == 0U || !cpq_level_has_queued(pl))
			continue;
		if (pl->budget_used < pl->budget) {
			rq = __cpq_dispatch_request(cpqd, pl, now);
			if (rq)
				goto account;
		} else if (fallback_lvl == CPQ_LEVEL_COUNT) {
			fallback_lvl = level;
		}
	}

	/* Phase 4: all active levels exhausted budgets; refill and retry. */
	if (fallback_lvl < CPQ_LEVEL_COUNT) {
		for (level = 0U; level < CPQ_LEVEL_COUNT; level++)
			cpqd->per_level[level].budget_used = 0U;
		for (level = fallback_lvl; level < CPQ_LEVEL_COUNT; level++) {
			struct cpq_per_level *pl = &cpqd->per_level[level];

			if (!cpq_level_has_queued(pl))
				continue;
			rq = __cpq_dispatch_request(cpqd, pl, now);
			if (rq)
				break;
		}
	}

account:
	if (rq) {
		struct cpq_per_level *owner = rq->elv.priv[0];

		if (owner)
			owner->budget_used++;
	}

	spin_unlock_irq(&cpqd->lock);
	return rq;
}

static void cpq_limit_depth(blk_opf_t opf, struct blk_mq_alloc_data *data)
{
	struct cpq_data *cpqd = data->q->elevator->elevator_data;
	u32 depth = READ_ONCE(cpqd->async_depth);
	unsigned int level;
	u32 pct;

	/* Do not throttle synchronous reads. */
	if (op_is_sync(opf) && !op_is_write(opf))
		return;

	level = cpq_classify_task_level(current);
	pct = READ_ONCE(cpqd->level_depth_pct[level]);
	if (pct > 100U)
		pct = 100U;

	/*
	 * Never leave shallow_depth == 0: Linux 6.18 __blk_mq_get_tag() treats
	 * shallow_depth == 0 as unlimited (disabling throttling entirely).
	 */
	data->shallow_depth = max(1U, (u32)(((u64)depth * pct) / 100ULL));
}

static void cpq_depth_updated(struct request_queue *q)
{
	struct cpq_data *cpqd = q->elevator->elevator_data;
	struct blk_mq_hw_ctx *hctx;
	unsigned long i;
	u32 nr = (u32)min_t(unsigned long, q->nr_requests,
			    (unsigned long)INT_MAX);

	WRITE_ONCE(cpqd->async_depth, max(1U, nr));

	queue_for_each_hw_ctx(q, hctx, i) {
		if (hctx && hctx->sched_tags)
			sbitmap_queue_min_shallow_depth(
				&hctx->sched_tags->bitmap_tags, 1U);
	}
}

static void cpq_exit_sched(struct elevator_queue *e)
{
	struct cpq_data *cpqd = e->elevator_data;
	unsigned int level;

	for (level = 0U; level < CPQ_LEVEL_COUNT; level++) {
		struct cpq_per_level *pl = &cpqd->per_level[level];
		const struct io_stats_per_level *stats = &pl->stats;
		u32 queued;

		if (!list_empty(&pl->dispatch))
			pr_warn_once("cpq: non-empty dispatch list on exit level %u\n",
				     level);
		if (!list_empty(&pl->fifo_list[CPQ_DIR_READ]))
			pr_warn_once("cpq: non-empty read fifo on exit level %u\n",
				     level);
		if (!list_empty(&pl->fifo_list[CPQ_DIR_WRITE]))
			pr_warn_once("cpq: non-empty write fifo on exit level %u\n",
				     level);

		spin_lock_irq(&cpqd->lock);
		queued = cpq_queued(pl);
		spin_unlock_irq(&cpqd->lock);

		if (queued != 0U)
			pr_warn_once("statistics for level %u: i %u m %u d %u c %u\n",
				     level, stats->inserted, stats->merged,
				     stats->dispatched,
				     (u32)atomic_read(&stats->completed));
	}

	kfree(cpqd);
}

static int cpq_init_sched(struct request_queue *q, struct elevator_queue *eq)
{
	struct cpq_data *cpqd;
	unsigned int level;

	cpqd = kzalloc_node(sizeof(*cpqd), GFP_KERNEL, q->node);
	if (!cpqd)
		return -ENOMEM;

	eq->elevator_data = cpqd;
	cpqd->queue = q;

	for (level = 0U; level < CPQ_LEVEL_COUNT; level++) {
		struct cpq_per_level *pl = &cpqd->per_level[level];

		INIT_LIST_HEAD(&pl->dispatch);
		INIT_LIST_HEAD(&pl->fifo_list[CPQ_DIR_READ]);
		INIT_LIST_HEAD(&pl->fifo_list[CPQ_DIR_WRITE]);
		pl->sort_list[CPQ_DIR_READ] = RB_ROOT;
		pl->sort_list[CPQ_DIR_WRITE] = RB_ROOT;
		atomic_set(&pl->stats.completed, 0);
		pl->budget = default_level_budget[level];
		pl->budget_used = 0U;
		cpqd->prio_aging_expire[level] = default_prio_aging_expire[level];
		cpqd->level_depth_pct[level] = default_level_depth_pct[level];
	}

	cpqd->last_dir = CPQ_DIR_WRITE;
	cpqd->fifo_batch = default_fifo_batch;
	cpqd->writes_starved = default_writes_starved;
	cpqd->front_merges = 1;
	cpqd->cpq_log = 0;

	spin_lock_init(&cpqd->lock);

	/* We dispatch request-queue wide instead of per hardware queue. */
	blk_queue_flag_set(QUEUE_FLAG_SQ_SCHED, q);

	q->elevator = eq;
	cpq_depth_updated(q);
	return 0;
}

static int cpq_request_merge(struct request_queue *q, struct request **rq,
			     struct bio *bio)
{
	struct cpq_data *cpqd = q->elevator->elevator_data;
	unsigned int data_dir = cpq_bio_dir(bio);
	sector_t sector = bio_end_sector(bio);
	unsigned int level;

	if (!READ_ONCE(cpqd->front_merges))
		return ELEVATOR_NO_MERGE;

	for (level = 0U; level < CPQ_LEVEL_COUNT; level++) {
		struct request *cand = elv_rb_find(
			&cpqd->per_level[level].sort_list[data_dir], sector);

		if (!cand)
			continue;
		if (unlikely(sector != blk_rq_pos(cand))) {
			pr_warn_once("cpq: rbtree sector mismatch\n");
			continue;
		}
		if (elv_bio_merge_ok(cand, bio)) {
			*rq = cand;
			if (blk_discard_mergable(cand))
				return ELEVATOR_DISCARD_MERGE;
			return ELEVATOR_FRONT_MERGE;
		}
	}

	return ELEVATOR_NO_MERGE;
}

static bool cpq_bio_merge(struct request_queue *q, struct bio *bio,
			  unsigned int nr_segs)
{
	struct cpq_data *cpqd = q->elevator->elevator_data;
	struct request *free = NULL;
	bool ret;

	spin_lock_irq(&cpqd->lock);
	ret = blk_mq_sched_try_merge(q, bio, nr_segs, &free);
	spin_unlock_irq(&cpqd->lock);

	if (free)
		blk_mq_free_request(free);

	return ret;
}

static void cpq_insert_requests(struct blk_mq_hw_ctx *hctx,
				struct list_head *list, blk_insert_t flags)
{
	struct request_queue *q = hctx->queue;
	struct cpq_data *cpqd = q->elevator->elevator_data;
	LIST_HEAD(free);

	spin_lock_irq(&cpqd->lock);
	while (!list_empty(list)) {
		struct request *rq = list_first_entry(list, struct request,
						      queuelist);
		unsigned int data_dir = cpq_rq_dir(rq);
		unsigned int level;
		struct cpq_per_level *per_level;
		struct cpq_per_level *prev_level;

		list_del_init(&rq->queuelist);

		level = cpq_classify_rq_level(current, rq);
		rq->elv.priv[1] = (void *)(uintptr_t)level;
		per_level = &cpqd->per_level[level];

		prev_level = rq->elv.priv[0];
		if (prev_level != per_level) {
			if (prev_level)
				prev_level->stats.inserted--;
			per_level->stats.inserted++;
			rq->elv.priv[0] = per_level;
		}

		if (blk_mq_sched_try_insert_merge(q, rq, &free))
			continue;

		trace_block_rq_insert(rq);

		if (flags & BLK_MQ_INSERT_AT_HEAD) {
			list_add(&rq->queuelist, &per_level->dispatch);
			rq->fifo_time = jiffies;
		} else {
			elv_rb_add(&per_level->sort_list[data_dir], rq);

			if (rq_mergeable(rq)) {
				elv_rqhash_add(q, rq);
				if (!q->last_merge)
					q->last_merge = rq;
			}

			rq->fifo_time = jiffies;
			list_add_tail(&rq->queuelist,
				      &per_level->fifo_list[data_dir]);
		}
	}
	spin_unlock_irq(&cpqd->lock);

	while (!list_empty(&free)) {
		struct request *rq = list_first_entry(&free, struct request,
						      queuelist);

		list_del_init(&rq->queuelist);
		blk_mq_free_request(rq);
	}
}

static void cpq_prepare_request(struct request *rq)
{
	rq->elv.priv[0] = NULL;
	rq->elv.priv[1] = NULL;
}

static void cpq_finish_request(struct request *rq)
{
	struct cpq_per_level *per_level = rq->elv.priv[0];

	if (!per_level)
		return;

	atomic_inc(&per_level->stats.completed);
}

static bool cpq_has_work_for_level(struct cpq_per_level *per_level)
{
	return !list_empty_careful(&per_level->dispatch) ||
	       !list_empty_careful(&per_level->fifo_list[CPQ_DIR_READ]) ||
	       !list_empty_careful(&per_level->fifo_list[CPQ_DIR_WRITE]);
}

static bool cpq_has_work(struct blk_mq_hw_ctx *hctx)
{
	struct cpq_data *cpqd = hctx->queue->elevator->elevator_data;
	unsigned int level;

	for (level = 0U; level < CPQ_LEVEL_COUNT; level++) {
		if (cpq_has_work_for_level(&cpqd->per_level[level]))
			return true;
	}

	return false;
}

static int cpq_parse_u32_tuple5(const char *page, size_t count,
				u32 out[CPQ_LEVEL_COUNT])
{
	char buf[CPQ_SYSFS_BUF_MAX];
	char *p;
	size_t copy_len;
	unsigned int i;

	if (!page || count == 0 || count >= sizeof(buf))
		return -EINVAL;

	for (copy_len = 0; copy_len < count && copy_len < sizeof(buf) - 1; copy_len++) {
		if (page[copy_len] == '\0')
			break;
		buf[copy_len] = page[copy_len];
	}
	buf[copy_len] = '\0';

	while (copy_len > 0) {
		size_t idx = copy_len - 1;

		if (idx >= sizeof(buf) - 1 || !isspace((unsigned char)buf[idx]))
			break;
		buf[idx] = '\0';
		copy_len = idx;
	}

	p = buf;
	for (i = 0U; i < CPQ_LEVEL_COUNT; i++) {
		char *tok = strsep(&p, ",");
		int ret;

		if (!tok || !*tok)
			return -EINVAL;
		ret = kstrtou32(tok, 10, &out[i]);
		if (ret)
			return ret;
	}

	if (p != NULL)
		return -EINVAL;

	return 0;
}

#define SHOW_INT(__FUNC, __VAR)						\
static ssize_t __FUNC(struct elevator_queue *e, char *page)		\
{									\
	struct cpq_data *cpqd = e->elevator_data;			\
									\
	return sysfs_emit(page, "%d\n", READ_ONCE(__VAR));		\
}

SHOW_INT(cpq_writes_starved_show, cpqd->writes_starved);
SHOW_INT(cpq_front_merges_show, cpqd->front_merges);
SHOW_INT(cpq_async_depth_show, cpqd->async_depth);
SHOW_INT(cpq_fifo_batch_show, cpqd->fifo_batch);
SHOW_INT(cpq_cpq_log_show, cpqd->cpq_log);
#undef SHOW_INT

#define STORE_INT(__FUNC, __PTR, MIN, MAX)				\
static ssize_t __FUNC(struct elevator_queue *e, const char *page,	\
		      size_t count)					\
{									\
	struct cpq_data *cpqd = e->elevator_data;			\
	int val, ret;							\
									\
	ret = kstrtoint(page, 0, &val);					\
	if (ret < 0)							\
		return ret;						\
	if (val < (MIN))						\
		val = (MIN);						\
	else if (val > (MAX))						\
		val = (MAX);						\
	WRITE_ONCE(*(__PTR), val);					\
	return count;							\
}

STORE_INT(cpq_writes_starved_store, &cpqd->writes_starved, INT_MIN, INT_MAX);
STORE_INT(cpq_front_merges_store, &cpqd->front_merges, 0, 1);
STORE_INT(cpq_async_depth_store, &cpqd->async_depth, 1, INT_MAX);
STORE_INT(cpq_fifo_batch_store, &cpqd->fifo_batch, 0, INT_MAX);
STORE_INT(cpq_cpq_log_store, &cpqd->cpq_log, 0, INT_MAX);
#undef STORE_INT

static ssize_t cpq_prio_aging_expire_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cpqd = e->elevator_data;

	return sysfs_emit(page, "%u,%u,%u,%u,%u\n",
			  jiffies_to_msecs(READ_ONCE(cpqd->prio_aging_expire[0])),
			  jiffies_to_msecs(READ_ONCE(cpqd->prio_aging_expire[1])),
			  jiffies_to_msecs(READ_ONCE(cpqd->prio_aging_expire[2])),
			  jiffies_to_msecs(READ_ONCE(cpqd->prio_aging_expire[3])),
			  jiffies_to_msecs(READ_ONCE(cpqd->prio_aging_expire[4])));
}

static ssize_t cpq_prio_aging_expire_store(struct elevator_queue *e,
					   const char *page, size_t count)
{
	struct cpq_data *cpqd = e->elevator_data;
	u32 vals[CPQ_LEVEL_COUNT];
	unsigned int i;
	int ret;

	ret = cpq_parse_u32_tuple5(page, count, vals);
	if (ret)
		return ret;

	spin_lock_irq(&cpqd->lock);
	for (i = 0U; i < CPQ_LEVEL_COUNT; i++)
		WRITE_ONCE(cpqd->prio_aging_expire[i],
			   msecs_to_jiffies(vals[i]));
	spin_unlock_irq(&cpqd->lock);
	return count;
}

static ssize_t cpq_level_budget_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cpqd = e->elevator_data;

	return sysfs_emit(page, "%u,%u,%u,%u,%u\n",
			  READ_ONCE(cpqd->per_level[0].budget),
			  READ_ONCE(cpqd->per_level[1].budget),
			  READ_ONCE(cpqd->per_level[2].budget),
			  READ_ONCE(cpqd->per_level[3].budget),
			  READ_ONCE(cpqd->per_level[4].budget));
}

static ssize_t cpq_level_budget_store(struct elevator_queue *e,
				      const char *page, size_t count)
{
	struct cpq_data *cpqd = e->elevator_data;
	u32 vals[CPQ_LEVEL_COUNT];
	unsigned int i;
	int ret;

	ret = cpq_parse_u32_tuple5(page, count, vals);
	if (ret)
		return ret;

	for (i = 0U; i < CPQ_LEVEL_COUNT; i++) {
		if (vals[i] == 0U)
			return -EINVAL;
	}

	spin_lock_irq(&cpqd->lock);
	for (i = 0U; i < CPQ_LEVEL_COUNT; i++)
		WRITE_ONCE(cpqd->per_level[i].budget, vals[i]);
	spin_unlock_irq(&cpqd->lock);
	return count;
}

static ssize_t cpq_level_depth_pct_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cpqd = e->elevator_data;

	return sysfs_emit(page, "%u,%u,%u,%u,%u\n",
			  READ_ONCE(cpqd->level_depth_pct[0]),
			  READ_ONCE(cpqd->level_depth_pct[1]),
			  READ_ONCE(cpqd->level_depth_pct[2]),
			  READ_ONCE(cpqd->level_depth_pct[3]),
			  READ_ONCE(cpqd->level_depth_pct[4]));
}

static ssize_t cpq_level_depth_pct_store(struct elevator_queue *e,
					 const char *page, size_t count)
{
	struct cpq_data *cpqd = e->elevator_data;
	u32 vals[CPQ_LEVEL_COUNT];
	unsigned int i;
	int ret;

	ret = cpq_parse_u32_tuple5(page, count, vals);
	if (ret)
		return ret;

	for (i = 0U; i < CPQ_LEVEL_COUNT; i++) {
		if (vals[i] > 100U)
			return -EINVAL;
	}

	spin_lock_irq(&cpqd->lock);
	for (i = 0U; i < CPQ_LEVEL_COUNT; i++)
		WRITE_ONCE(cpqd->level_depth_pct[i], vals[i]);
	spin_unlock_irq(&cpqd->lock);
	return count;
}

#define CPQ_ATTR(name) \
	__ATTR(name, 0644, cpq_##name##_show, cpq_##name##_store)

static const struct elv_fs_entry cpq_attrs[] = {
	CPQ_ATTR(writes_starved),
	CPQ_ATTR(front_merges),
	CPQ_ATTR(async_depth),
	CPQ_ATTR(fifo_batch),
	CPQ_ATTR(prio_aging_expire),
	CPQ_ATTR(level_budget),
	CPQ_ATTR(level_depth_pct),
	CPQ_ATTR(cpq_log),
	__ATTR_NULL
};

static struct elevator_type iosched_cpq_mq = {
	.ops = {
		.depth_updated		= cpq_depth_updated,
		.limit_depth		= cpq_limit_depth,
		.insert_requests	= cpq_insert_requests,
		.dispatch_request	= cpq_dispatch_request,
		.prepare_request	= cpq_prepare_request,
		.finish_request		= cpq_finish_request,
		.next_request		= elv_rb_latter_request,
		.former_request		= elv_rb_former_request,
		.bio_merge		= cpq_bio_merge,
		.request_merge		= cpq_request_merge,
		.requests_merged	= cpq_merged_requests,
		.request_merged		= cpq_request_merged,
		.has_work		= cpq_has_work,
		.init_sched		= cpq_init_sched,
		.exit_sched		= cpq_exit_sched,
	},
	.elevator_attrs = cpq_attrs,
	.elevator_name = "cpq",
	.elevator_alias = "cpq",
	.elevator_owner = THIS_MODULE,
};
MODULE_ALIAS("cpq-iosched");

static int __init cpq_init(void)
{
	return elv_register(&iosched_cpq_mq);
}

static void __exit cpq_exit(void)
{
	elv_unregister(&iosched_cpq_mq);
}

module_init(cpq_init);
module_exit(cpq_exit);

MODULE_AUTHOR("wangshuai12@xiaomi.com");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("CPQ IO scheduler");
