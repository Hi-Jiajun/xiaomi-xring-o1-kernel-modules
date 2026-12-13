// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room per-process RSS memory delta tracker via kernel tracepoints and
 * Generic Netlink multicast ("RSS_MONITOR" family, "events" group).
 * Binary-compatible with OS4.0.5.0 mi_rss_monitor.ko.
 *
 * Dynamically binds kernel tracepoints "rss_stat" and "sched_process_exit",
 * tracks per-tgid RSS baselines in a 1024-bucket RCU hash table backed by
 * dedicated kmem_cache slabs, enforces per-process time cooldown and global
 * per-second rate limiting, and exposes /proc/rss_monitor/{enable,
 * rss_threshold,time_threshold,debug,event_threshold,max_pending_works,stats}.
 */
#define pr_fmt(fmt) "rss_monitor: " fmt

#include <linux/atomic.h>
#include <linux/hash.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/rculist.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/tracepoint.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <net/genetlink.h>

#define RSS_HT_BITS			10
#define RSS_HT_BUCKETS			(1U << RSS_HT_BITS)
#define RSS_NR_MEMBERS			4
#define RSS_EVENT_ID_SPIKE		50004U
#define RSS_DEFAULT_THRESHOLD_KB	3072UL
#define RSS_DEFAULT_TIME_MS		2500UL
#define RSS_DEFAULT_EVENT_LIMIT		10UL
#define RSS_DEFAULT_MAX_PENDING		256UL

enum rss_mon_nla {
	RSS_NLA_UNSPEC = 0,
	RSS_NLA_EVENT_ID = 1,
	RSS_NLA_TGID = 2,
	RSS_NLA_MEMBER = 3,
	RSS_NLA_DELTA_PAGES = 4,
	RSS_NLA_COMM = 5,
	RSS_NLA_PREV_BYTES = 6,
	RSS_NLA_CUR_BYTES = 7,
	__RSS_NLA_MAX,
};
#define RSS_NLA_MAX (__RSS_NLA_MAX - 1)

struct rss_track_entry {
	struct hlist_node node;
	struct rcu_head rcu;
	pid_t tgid;
	s32 baseline[RSS_NR_MEMBERS];
	unsigned long last_report_jiffies;
};

struct rss_nl_work_item {
	struct work_struct work;
	pid_t tgid;
	s32 member;
	s32 delta_pages;
	char comm[TASK_COMM_LEN];
	s32 prev_pages[RSS_NR_MEMBERS];
	s32 cur_pages[RSS_NR_MEMBERS];
};

static const struct genl_multicast_group rss_mon_mcgrps[] = {
	{ .name = "events" },
};

static struct genl_family rss_mon_genl_family = {
	.name = "RSS_MONITOR",
	.version = 1,
	.maxattr = RSS_NLA_MAX,
	.module = THIS_MODULE,
	.mcgrps = rss_mon_mcgrps,
	.n_mcgrps = ARRAY_SIZE(rss_mon_mcgrps),
};

static struct hlist_head g_rss_ht[RSS_HT_BUCKETS];
static DEFINE_SPINLOCK(g_ht_lock);
static DEFINE_SPINLOCK(g_rate_lock);

static unsigned long g_rss_threshold_kb = RSS_DEFAULT_THRESHOLD_KB;
static unsigned long g_rss_threshold_pages = RSS_DEFAULT_THRESHOLD_KB >> (PAGE_SHIFT - 10);
static unsigned long g_time_threshold_ms = RSS_DEFAULT_TIME_MS;
static unsigned long g_time_threshold_jiffies;
static unsigned long g_event_threshold = RSS_DEFAULT_EVENT_LIMIT;
static unsigned long g_max_pending_works = RSS_DEFAULT_MAX_PENDING;

static atomic_t g_enabled = ATOMIC_INIT(0);
static atomic_t g_debug = ATOMIC_INIT(0);
static atomic_t g_entry_count = ATOMIC_INIT(0);
static atomic_t g_pending_works = ATOMIC_INIT(0);
static atomic_t g_dropped_events = ATOMIC_INIT(0);
static atomic64_t g_probe_calls = ATOMIC64_INIT(0);
static atomic64_t g_probe_total_ns = ATOMIC64_INIT(0);

static unsigned long g_rate_window_jiffies;
static int g_events_this_sec;

static struct kmem_cache *g_entry_cache;
static struct kmem_cache *g_work_cache;
static struct workqueue_struct *g_rss_wq;
static struct proc_dir_entry *g_proc_dir;
static struct tracepoint *g_tp_rss_stat;
static struct tracepoint *g_tp_proc_exit;
static bool g_tp_registered;
static bool g_genl_registered;
static DEFINE_MUTEX(g_toggle_mutex);

static bool rss_comm_filtered(const char *comm)
{
	if (!comm)
		return true;
	return !strcmp(comm, "dumpsys") || !strcmp(comm, "sh");
}

static bool rss_rate_allow(void)
{
	unsigned long now = jiffies;
	unsigned long flags;
	bool allowed = false;

	spin_lock_irqsave(&g_rate_lock, flags);
	if (time_after_eq(now, g_rate_window_jiffies + HZ)) {
		g_rate_window_jiffies = now;
		g_events_this_sec = 0;
	}
	if ((unsigned long)g_events_this_sec < READ_ONCE(g_event_threshold)) {
		g_events_this_sec++;
		allowed = true;
	}
	spin_unlock_irqrestore(&g_rate_lock, flags);
	return allowed;
}

static void rss_track_entry_free_rcu(struct rcu_head *rcu)
{
	struct rss_track_entry *e =
		container_of(rcu, struct rss_track_entry, rcu);

	kmem_cache_free(g_entry_cache, e);
}

static void rss_nl_send_work(struct work_struct *work)
{
	struct rss_nl_work_item *item =
		container_of(work, struct rss_nl_work_item, work);
	struct sk_buff *skb;
	void *hdr;
	u64 prev_bytes[RSS_NR_MEMBERS];
	u64 cur_bytes[RSS_NR_MEMBERS];
	u32 ev_id = RSS_EVENT_ID_SPIKE;
	int i, ret;

	for (i = 0; i < RSS_NR_MEMBERS; i++) {
		prev_bytes[i] = ((u64)(u32)max_t(s32, item->prev_pages[i], 0)) << PAGE_SHIFT;
		cur_bytes[i] = ((u64)(u32)max_t(s32, item->cur_pages[i], 0)) << PAGE_SHIFT;
	}

	skb = genlmsg_new(256, GFP_KERNEL);
	if (!skb) {
		pr_err("send failed tgid=%d ret=-ENOMEM\n", item->tgid);
		goto out_free;
	}

	hdr = genlmsg_put(skb, 0, 0, &rss_mon_genl_family, 0, 0);
	if (!hdr) {
		nlmsg_free(skb);
		goto out_free;
	}

	if (nla_put_u32(skb, RSS_NLA_EVENT_ID, ev_id) ||
	    nla_put_s32(skb, RSS_NLA_TGID, item->tgid) ||
	    nla_put_s32(skb, RSS_NLA_MEMBER, item->member) ||
	    nla_put_s32(skb, RSS_NLA_DELTA_PAGES, item->delta_pages) ||
	    nla_put(skb, RSS_NLA_COMM, TASK_COMM_LEN, item->comm) ||
	    nla_put(skb, RSS_NLA_PREV_BYTES, sizeof(prev_bytes), prev_bytes) ||
	    nla_put(skb, RSS_NLA_CUR_BYTES, sizeof(cur_bytes), cur_bytes)) {
		nlmsg_free(skb);
		pr_err("send failed tgid=%d ret=-EMSGSIZE\n", item->tgid);
		goto out_free;
	}

	genlmsg_end(skb, hdr);
	ret = genlmsg_multicast(&rss_mon_genl_family, skb, 0, 0, GFP_KERNEL);
	if (ret == -ESRCH) {
		if (atomic_read(&g_debug))
			pr_info("no listener, skip send\n");
	} else if (ret) {
		pr_err("send failed tgid=%d ret=%d\n", item->tgid, ret);
	} else if (atomic_read(&g_debug)) {
		pr_info("sent tgid=%d\n", item->tgid);
	}

out_free:
	atomic_dec(&g_pending_works);
	kmem_cache_free(g_work_cache, item);
}

static struct rss_track_entry *rss_ht_try_insert(pid_t tgid,
						 const s32 snap[RSS_NR_MEMBERS])
{
	struct rss_track_entry *e, *cur;
	u32 bkt = hash_32((u32)tgid, RSS_HT_BITS);
	unsigned long flags;

	e = kmem_cache_alloc(g_entry_cache, GFP_ATOMIC);
	if (!e)
		return NULL;
	e->tgid = tgid;
	memcpy(e->baseline, snap, sizeof(e->baseline));
	e->last_report_jiffies = 0;

	spin_lock_irqsave(&g_ht_lock, flags);
	hlist_for_each_entry(cur, &g_rss_ht[bkt], node) {
		if (cur->tgid == tgid) {
			spin_unlock_irqrestore(&g_ht_lock, flags);
			kmem_cache_free(g_entry_cache, e);
			return cur;
		}
	}
	hlist_add_head_rcu(&e->node, &g_rss_ht[bkt]);
	atomic_inc(&g_entry_count);
	spin_unlock_irqrestore(&g_ht_lock, flags);
	return e;
}

static void rss_check_and_report(struct rss_track_entry *e,
				 struct mm_struct *mm, int member,
				 s32 old_pages, s32 new_pages)
{
	unsigned long now = jiffies;
	unsigned long cooldown = READ_ONCE(g_time_threshold_jiffies);
	unsigned long prev_rep = READ_ONCE(e->last_report_jiffies);
	struct rss_nl_work_item *item;
	int i;

	if (prev_rep && time_before(now, prev_rep + cooldown))
		return;
	if (cmpxchg(&e->last_report_jiffies, prev_rep, now ? now : 1UL) != prev_rep)
		return;

	if (!rss_rate_allow()) {
		atomic_inc(&g_dropped_events);
		return;
	}

	if ((unsigned long)atomic_read(&g_pending_works) >=
	    READ_ONCE(g_max_pending_works)) {
		atomic_inc(&g_dropped_events);
		return;
	}

	item = kmem_cache_alloc(g_work_cache, GFP_ATOMIC);
	if (!item) {
		atomic_inc(&g_dropped_events);
		return;
	}

	INIT_WORK(&item->work, rss_nl_send_work);
	item->tgid = e->tgid;
	item->member = member;
	item->delta_pages = (s32)clamp_t(s64, (s64)new_pages - (s64)old_pages,
					 S32_MIN, S32_MAX);
	memcpy(item->comm, current->comm, TASK_COMM_LEN);
	for (i = 0; i < RSS_NR_MEMBERS; i++) {
		long v = get_mm_counter(mm, i);

		item->prev_pages[i] = READ_ONCE(e->baseline[i]);
		item->cur_pages[i] = v > 0 ? (s32)min_t(long, v, S32_MAX) : 0;
		WRITE_ONCE(e->baseline[i], item->cur_pages[i]);
	}

	atomic_inc(&g_pending_works);
	if (!queue_work(g_rss_wq, &item->work)) {
		atomic_dec(&g_pending_works);
		kmem_cache_free(g_work_cache, item);
	}
}

static void rss_stat_probe(void *data, struct mm_struct *mm, int member)
{
	struct task_struct *t = current;
	struct rss_track_entry *e = NULL, *cur;
	u64 t0, abs_delta;
	u32 bkt;
	long cur_val;
	s32 cur_pages, prev_pages;
	s64 diff;
	unsigned long thresh;

	if (!atomic_read(&g_enabled) || !mm || t->mm != mm)
		return;
	if (t->flags & PF_KTHREAD)
		return;
	if (t->pid != t->tgid)
		return;
	if (member < 0 || member >= RSS_NR_MEMBERS)
		return;
	if (rss_comm_filtered(t->comm))
		return;

	t0 = ktime_get_ns();
	bkt = hash_32((u32)t->tgid, RSS_HT_BITS);

	rcu_read_lock();
	hlist_for_each_entry_rcu(cur, &g_rss_ht[bkt], node) {
		if (cur->tgid == t->tgid) {
			e = cur;
			break;
		}
	}
	if (!e) {
		s32 snap[RSS_NR_MEMBERS];
		int i;

		for (i = 0; i < RSS_NR_MEMBERS; i++) {
			long v = get_mm_counter(mm, i);

			snap[i] = v > 0 ? (s32)min_t(long, v, S32_MAX) : 0;
		}
		rcu_read_unlock();
		rss_ht_try_insert(t->tgid, snap);
		goto out_acct;
	}

	cur_val = get_mm_counter(mm, member);
	cur_pages = cur_val > 0 ? (s32)min_t(long, cur_val, S32_MAX) : 0;
	prev_pages = READ_ONCE(e->baseline[member]);
	diff = (s64)cur_pages - (s64)prev_pages;
	abs_delta = diff < 0 ? (u64)(-diff) : (u64)diff;
	thresh = READ_ONCE(g_rss_threshold_pages);
	if (abs_delta >= thresh)
		rss_check_and_report(e, mm, member, prev_pages, cur_pages);
	rcu_read_unlock();

out_acct:
	atomic64_inc(&g_probe_calls);
	atomic64_add(ktime_get_ns() - t0, &g_probe_total_ns);
}

/*
 * Exact Linux 6.18.32 TP_PROTO from include/trace/events/sched.h:
 *   TP_PROTO(struct task_struct *p, bool group_dead)
 * Required for KCFI-safe indirect call through tracepoint callback.
 */
static void process_exit_probe(void *data, struct task_struct *p, bool group_dead)
{
	struct rss_track_entry *cur;
	struct hlist_node *tmp;
	u32 bkt;
	unsigned long flags;

	if (!p || p->pid != p->tgid)
		return;

	bkt = hash_32((u32)p->tgid, RSS_HT_BITS);
	spin_lock_irqsave(&g_ht_lock, flags);
	hlist_for_each_entry_safe(cur, tmp, &g_rss_ht[bkt], node) {
		if (cur->tgid == p->tgid) {
			hlist_del_rcu(&cur->node);
			atomic_dec(&g_entry_count);
			call_rcu(&cur->rcu, rss_track_entry_free_rcu);
			break;
		}
	}
	spin_unlock_irqrestore(&g_ht_lock, flags);
}

static void lookup_tracepoints(struct tracepoint *tp, void *priv)
{
	if (!strcmp(tp->name, "rss_stat"))
		g_tp_rss_stat = tp;
	else if (!strcmp(tp->name, "sched_process_exit"))
		g_tp_proc_exit = tp;
}

static void rss_ht_clear_all(void)
{
	struct rss_track_entry *cur;
	struct hlist_node *tmp;
	unsigned long flags;
	unsigned int bkt;

	spin_lock_irqsave(&g_ht_lock, flags);
	for (bkt = 0; bkt < RSS_HT_BUCKETS; bkt++) {
		hlist_for_each_entry_safe(cur, tmp, &g_rss_ht[bkt], node) {
			hlist_del_rcu(&cur->node);
			atomic_dec(&g_entry_count);
			call_rcu(&cur->rcu, rss_track_entry_free_rcu);
		}
	}
	spin_unlock_irqrestore(&g_ht_lock, flags);
}

static int rss_set_enabled_locked(bool on)
{
	int ret;

	if (on) {
		if (g_tp_registered) {
			atomic_set(&g_enabled, 1);
			return 0;
		}
		if (g_tp_rss_stat) {
			ret = tracepoint_probe_register(g_tp_rss_stat,
							rss_stat_probe, NULL);
			if (ret)
				return ret;
		}
		if (g_tp_proc_exit) {
			ret = tracepoint_probe_register(g_tp_proc_exit,
							process_exit_probe, NULL);
			if (ret) {
				if (g_tp_rss_stat)
					tracepoint_probe_unregister(g_tp_rss_stat,
								    rss_stat_probe, NULL);
				return ret;
			}
		}
		g_tp_registered = true;
		atomic_set(&g_enabled, 1);
		pr_info("enabled\n");
	} else {
		atomic_set(&g_enabled, 0);
		if (g_tp_registered) {
			if (g_tp_rss_stat)
				tracepoint_probe_unregister(g_tp_rss_stat,
							    rss_stat_probe, NULL);
			if (g_tp_proc_exit)
				tracepoint_probe_unregister(g_tp_proc_exit,
							    process_exit_probe, NULL);
			tracepoint_synchronize_unregister();
			g_tp_registered = false;
		}
		rss_ht_clear_all();
		pr_info("disabled\n");
	}
	return 0;
}

static int proc_enable_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", atomic_read(&g_enabled));
	return 0;
}

static int proc_enable_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_enable_show, NULL);
}

static ssize_t proc_enable_write(struct file *file, const char __user *buf,
				 size_t count, loff_t *ppos)
{
	unsigned int val = 0;
	int ret;

	ret = kstrtouint_from_user(buf, count, 10, &val);
	if (ret || val > 1)
		return ret ? ret : -EINVAL;

	mutex_lock(&g_toggle_mutex);
	ret = rss_set_enabled_locked(val != 0);
	mutex_unlock(&g_toggle_mutex);
	return ret ? ret : count;
}

static int proc_rss_threshold_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%lu\n", READ_ONCE(g_rss_threshold_kb));
	return 0;
}

static int proc_rss_threshold_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_rss_threshold_show, NULL);
}

static ssize_t proc_rss_threshold_write(struct file *file,
					const char __user *buf,
					size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret = kstrtoul_from_user(buf, count, 10, &val);

	if (ret || val < 4 || val > (1UL << 24))
		return ret ? ret : -EINVAL;
	WRITE_ONCE(g_rss_threshold_kb, val);
	WRITE_ONCE(g_rss_threshold_pages, max_t(unsigned long, val >> (PAGE_SHIFT - 10), 1UL));
	return count;
}

static int proc_time_threshold_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%lu\n", READ_ONCE(g_time_threshold_ms));
	return 0;
}

static int proc_time_threshold_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_time_threshold_show, NULL);
}

static ssize_t proc_time_threshold_write(struct file *file,
					 const char __user *buf,
					 size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret = kstrtoul_from_user(buf, count, 10, &val);

	if (ret || val > 3600000UL)
		return ret ? ret : -EINVAL;
	WRITE_ONCE(g_time_threshold_ms, val);
	WRITE_ONCE(g_time_threshold_jiffies, msecs_to_jiffies(val));
	return count;
}

static int proc_debug_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", atomic_read(&g_debug));
	return 0;
}

static int proc_debug_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_debug_show, NULL);
}

static ssize_t proc_debug_write(struct file *file, const char __user *buf,
				size_t count, loff_t *ppos)
{
	unsigned int val = 0;
	int ret = kstrtouint_from_user(buf, count, 10, &val);

	if (ret || val > 1)
		return ret ? ret : -EINVAL;
	atomic_set(&g_debug, (int)val);
	return count;
}

static int proc_event_threshold_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%lu\n", READ_ONCE(g_event_threshold));
	return 0;
}

static int proc_event_threshold_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_event_threshold_show, NULL);
}

static ssize_t proc_event_threshold_write(struct file *file,
					  const char __user *buf,
					  size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret = kstrtoul_from_user(buf, count, 10, &val);

	if (ret || val == 0 || val > 10000UL)
		return ret ? ret : -EINVAL;
	WRITE_ONCE(g_event_threshold, val);
	return count;
}

static int proc_max_pending_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%lu\n", READ_ONCE(g_max_pending_works));
	return 0;
}

static int proc_max_pending_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_max_pending_show, NULL);
}

static ssize_t proc_max_pending_write(struct file *file,
				      const char __user *buf,
				      size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret = kstrtoul_from_user(buf, count, 10, &val);

	if (ret || val == 0 || val > 4096UL)
		return ret ? ret : -EINVAL;
	WRITE_ONCE(g_max_pending_works, val);
	return count;
}

static int proc_stats_show(struct seq_file *m, void *v)
{
	s64 calls = atomic64_read(&g_probe_calls);
	s64 total_ns = atomic64_read(&g_probe_total_ns);
	s64 avg_ns = calls > 0 ? div64_s64(total_ns, calls) : 0;
	size_t mem_bytes = (size_t)atomic_read(&g_entry_count) *
			   sizeof(struct rss_track_entry);

	seq_printf(m, "entry_count: %d\n", atomic_read(&g_entry_count));
	seq_printf(m, "memory_bytes: %zu\n", mem_bytes);
	seq_printf(m, "events_this_sec: %d\n", READ_ONCE(g_events_this_sec));
	seq_printf(m, "pending_works: %d\n", atomic_read(&g_pending_works));
	seq_printf(m, "dropped_events: %d\n", atomic_read(&g_dropped_events));
	seq_printf(m, "probe_avg_ns: %lld\n", (long long)avg_ns);
	return 0;
}

static int proc_stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_stats_show, NULL);
}

static ssize_t proc_stats_write(struct file *file, const char __user *buf,
				size_t count, loff_t *ppos)
{
	atomic_set(&g_dropped_events, 0);
	atomic64_set(&g_probe_calls, 0);
	atomic64_set(&g_probe_total_ns, 0);
	return count;
}

#define DEFINE_RSS_PROC_OPS(name, open_fn, write_fn)			\
static const struct proc_ops name = {					\
	.proc_open = open_fn,						\
	.proc_read = seq_read,						\
	.proc_write = write_fn,						\
	.proc_lseek = seq_lseek,					\
	.proc_release = single_release,					\
}

DEFINE_RSS_PROC_OPS(g_ops_enable, proc_enable_open, proc_enable_write);
DEFINE_RSS_PROC_OPS(g_ops_rss_thresh, proc_rss_threshold_open, proc_rss_threshold_write);
DEFINE_RSS_PROC_OPS(g_ops_time_thresh, proc_time_threshold_open, proc_time_threshold_write);
DEFINE_RSS_PROC_OPS(g_ops_debug, proc_debug_open, proc_debug_write);
DEFINE_RSS_PROC_OPS(g_ops_event_thresh, proc_event_threshold_open, proc_event_threshold_write);
DEFINE_RSS_PROC_OPS(g_ops_max_pending, proc_max_pending_open, proc_max_pending_write);
DEFINE_RSS_PROC_OPS(g_ops_stats, proc_stats_open, proc_stats_write);

static int __init rss_monitor_init(void)
{
	int ret;

	g_time_threshold_jiffies = msecs_to_jiffies(g_time_threshold_ms);
	g_rate_window_jiffies = jiffies;
	memset(g_rss_ht, 0, sizeof(g_rss_ht));

	g_entry_cache = kmem_cache_create("rss_track_entry",
					  sizeof(struct rss_track_entry),
					  0, 0, NULL);
	if (!g_entry_cache)
		return -ENOMEM;

	g_work_cache = kmem_cache_create("rss_nl_work",
					 sizeof(struct rss_nl_work_item),
					 0, 0, NULL);
	if (!g_work_cache) {
		ret = -ENOMEM;
		goto err_entry_cache;
	}

	g_rss_wq = alloc_ordered_workqueue("rss_mon_wq", 0);
	if (!g_rss_wq) {
		ret = -ENOMEM;
		goto err_work_cache;
	}

	ret = genl_register_family(&rss_mon_genl_family);
	if (ret)
		goto err_wq;
	g_genl_registered = true;

	for_each_kernel_tracepoint(lookup_tracepoints, NULL);

	g_proc_dir = proc_mkdir("rss_monitor", NULL);
	if (!g_proc_dir) {
		ret = -ENOMEM;
		goto err_genl;
	}
	if (!proc_create("enable", 0660, g_proc_dir, &g_ops_enable) ||
	    !proc_create("rss_threshold", 0660, g_proc_dir, &g_ops_rss_thresh) ||
	    !proc_create("time_threshold", 0660, g_proc_dir, &g_ops_time_thresh) ||
	    !proc_create("debug", 0660, g_proc_dir, &g_ops_debug) ||
	    !proc_create("event_threshold", 0660, g_proc_dir, &g_ops_event_thresh) ||
	    !proc_create("max_pending_works", 0660, g_proc_dir, &g_ops_max_pending) ||
	    !proc_create("stats", 0660, g_proc_dir, &g_ops_stats)) {
		proc_remove(g_proc_dir);
		g_proc_dir = NULL;
		ret = -ENOMEM;
		goto err_genl;
	}

	pr_info("loaded\n");
	return 0;

err_genl:
	genl_unregister_family(&rss_mon_genl_family);
	g_genl_registered = false;
err_wq:
	destroy_workqueue(g_rss_wq);
	g_rss_wq = NULL;
err_work_cache:
	kmem_cache_destroy(g_work_cache);
	g_work_cache = NULL;
err_entry_cache:
	kmem_cache_destroy(g_entry_cache);
	g_entry_cache = NULL;
	return ret;
}

static void __exit rss_monitor_exit(void)
{
	if (g_proc_dir) {
		proc_remove(g_proc_dir);
		g_proc_dir = NULL;
	}
	mutex_lock(&g_toggle_mutex);
	rss_set_enabled_locked(false);
	mutex_unlock(&g_toggle_mutex);

	if (g_rss_wq) {
		flush_workqueue(g_rss_wq);
		destroy_workqueue(g_rss_wq);
		g_rss_wq = NULL;
	}
	if (g_genl_registered) {
		genl_unregister_family(&rss_mon_genl_family);
		g_genl_registered = false;
	}
	rcu_barrier();
	kmem_cache_destroy(g_work_cache);
	g_work_cache = NULL;
	kmem_cache_destroy(g_entry_cache);
	g_entry_cache = NULL;
	pr_info("unloaded\n");
}

module_init(rss_monitor_init);
module_exit(rss_monitor_exit);

MODULE_DESCRIPTION("Per-process RSS memory change tracking via tracepoints");
MODULE_LICENSE("GPL v2");
