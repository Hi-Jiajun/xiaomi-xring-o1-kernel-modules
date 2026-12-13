// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room workqueue dynamic priority booster for block IO & kverityd/loop.
 * Binary-compatible with OS4.0.5.0 mi_wq_dynamic_priority.ko.
 *
 * Routes high-priority task block-mq requeue/delay work to dedicated
 * high-priority workqueue "mikblockd", tags matching kverityd/loop workqueues
 * with WQ_MI_VIP_FLAG (bit 14 -> nice -1000 sentinel -> FIFO_LOW + nice -20),
 * and exposes /proc/mikblockd_enable (0664, default 1).
 */
#define pr_fmt(fmt) "mi_wq_dynamic_priority: " fmt

#include <linux/atomic.h>
#include <linux/blk-mq.h>
#include <linux/blkdev.h>
#include <linux/cache.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/preempt.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/blk.h>
#include <trace/hooks/wqlockup.h>
#else
#include <linux/tracepoint.h>
#endif

#define WQ_MI_VIP_BIT		14
#define WQ_MI_VIP_FLAG		BIT(WQ_MI_VIP_BIT)
#define WQ_MI_KVERITYD_FLAGS	(WQ_UNBOUND | WQ_MEM_RECLAIM | WQ_HIGHPRI | WQ_MI_VIP_FLAG)
#define WQ_MI_LOOP_FLAGS	(WQ_UNBOUND | WQ_FREEZABLE | WQ_MI_VIP_FLAG)
#define WQ_MI_QOS_VIP_THRESH	5
#define WQ_MI_NICE_SENTINEL	(-1000)
#define MIKBLOCKD_WQ_FLAGS	(WQ_MEM_RECLAIM | WQ_HIGHPRI | WQ_UNBOUND | WQ_MI_VIP_FLAG)
#ifndef WQ_NAME_LEN
#define WQ_NAME_LEN		32
#endif

/*
 * Exact Linux 6.18 layout mirror of private struct workqueue_struct
 * (kernel/workqueue.c:345) up to cacheline-aligned flags.
 */
struct mi_wq_layout {
	struct list_head	pwqs;
	struct list_head	list;
	struct mutex		mutex;
	int			work_color;
	int			flush_color;
	atomic_t		nr_pwqs_to_flush;
	void			*first_flusher;
	struct list_head	flusher_queue;
	struct list_head	flusher_overflow;
	struct list_head	maydays;
	void			*rescuer;
	int			nr_drainers;
	int			max_active;
	int			min_active;
	int			saved_max_active;
	int			saved_min_active;
	struct workqueue_attrs	*unbound_attrs;
	void __rcu		*dfl_pwq;
#ifdef CONFIG_SYSFS
	void			*wq_dev;
#endif
#ifdef CONFIG_LOCKDEP
	char			*lock_name;
	struct lock_class_key	key;
	struct lockdep_map	__lockdep_map;
	struct lockdep_map	*lockdep_map;
#endif
	char			name[WQ_NAME_LEN];
	struct rcu_head		rcu;
	unsigned int		flags ____cacheline_aligned;
};

#ifndef CONFIG_LOCKDEP
static_assert(offsetof(struct mi_wq_layout, flags) == 0x100,
	      "mi_wq_layout::flags must match Linux 6.18 workqueue_struct offset 0x100");
#endif

typedef int (*mi_get_qos_lvl_fn)(struct task_struct *p);
typedef unsigned long (*kallsyms_lookup_name_fn)(const char *name);

static atomic_t g_mikblockd_enable = ATOMIC_INIT(1);
static struct workqueue_struct *g_mikblockd_wq;
static struct proc_dir_entry *g_proc_enable;
static mi_get_qos_lvl_fn g_get_qos_lvl_fn;
static atomic_t g_qos_resolved = ATOMIC_INIT(0);
static bool g_kp_registered;

static void resolve_optional_qos_fn(void)
{
	struct kprobe kp = { .symbol_name = "kallsyms_lookup_name" };
	kallsyms_lookup_name_fn lookup_fn;
	unsigned long addr;

	if (atomic_xchg(&g_qos_resolved, 1) != 0)
		return;

	if (register_kprobe(&kp) == 0) {
		lookup_fn = (kallsyms_lookup_name_fn)kp.addr;
		unregister_kprobe(&kp);
		if (lookup_fn) {
			addr = lookup_fn("get_qos_lvl");
			if (addr)
				WRITE_ONCE(g_get_qos_lvl_fn,
					   (mi_get_qos_lvl_fn)addr);
		}
	}
}

static bool is_high_prio_task(struct task_struct *p)
{
	mi_get_qos_lvl_fn qos_fn;

	if (!p)
		return false;

	qos_fn = READ_ONCE(g_get_qos_lvl_fn);
	if (qos_fn && qos_fn(p) > WQ_MI_QOS_VIP_THRESH)
		return true;

	return p->prio < MAX_RT_PRIO;
}

static void vh_blk_mq_delay_run_hw_queue(void *data,
					 int cpu,
					 struct blk_mq_hw_ctx *hctx,
					 unsigned long delay,
					 bool *skip)
{
	if (!skip)
		return;
	*skip = false;
	if (delay != 0 || !atomic_read(&g_mikblockd_enable) ||
	    !g_mikblockd_wq || !hctx || !in_task())
		return;
	if (!is_high_prio_task(current))
		return;

	*skip = queue_work_on(WORK_CPU_UNBOUND, g_mikblockd_wq,
			      &hctx->run_work.work);
}

static void vh_blk_mq_kick_requeue_list(void *data,
					struct request_queue *q,
					unsigned long delay,
					bool *skip)
{
	if (!skip)
		return;
	*skip = false;
	if (delay != 0 || !atomic_read(&g_mikblockd_enable) ||
	    !g_mikblockd_wq || !q || !in_task())
		return;
	if (!is_high_prio_task(current))
		return;

	*skip = queue_work_on(WORK_CPU_UNBOUND, g_mikblockd_wq,
			      &q->requeue_work.work);
}

static void rvh_alloc_and_link_pwqs(void *data, struct workqueue_struct *wq,
				    int *ret, bool *skip)
{
	struct mi_wq_layout *wql = (struct mi_wq_layout *)wq;
	struct workqueue_attrs *attrs;

	if (!wql || !ret || !skip)
		return;
	if (!(wql->flags & WQ_MI_VIP_FLAG)) {
		*skip = false;
		return;
	}

	attrs = alloc_workqueue_attrs();
	if (!attrs) {
		pr_err("failed to alloc workqueue_attrs for VIP wq\n");
		*skip = false;
		return;
	}
	attrs->nice = WQ_MI_NICE_SENTINEL;
	*ret = apply_workqueue_attrs_locked(wq, attrs);
	*skip = true;
	free_workqueue_attrs(attrs);
}

static void rvh_create_worker(void *data, struct task_struct *task,
			      struct workqueue_attrs *attrs)
{
	if (!task || !attrs)
		return;
	if (attrs->nice == WQ_MI_NICE_SENTINEL) {
		sched_set_fifo_low(task);
		set_user_nice(task, MIN_NICE);
	}
}

static int kp_alloc_wq_pre(struct kprobe *p, struct pt_regs *regs)
{
	const char *fmt;

	if (!atomic_read(&g_mikblockd_enable))
		return 0;

#if defined(CONFIG_ARM64)
	fmt = (const char *)regs->regs[0];
	if (fmt) {
		if (!strncmp(fmt, "kverityd", 8))
			regs->regs[1] = WQ_MI_KVERITYD_FLAGS;
		else if (!strncmp(fmt, "loop", 4))
			regs->regs[1] = WQ_MI_LOOP_FLAGS;
	}
#endif
	return 0;
}

static struct kprobe g_alloc_wq_kp = {
	.symbol_name = "alloc_workqueue_noprof",
	.pre_handler = kp_alloc_wq_pre,
};

static ssize_t mikblockd_enable_read(struct file *file, char __user *buf,
				     size_t count, loff_t *ppos)
{
	char kbuf[4];
	int len = scnprintf(kbuf, sizeof(kbuf), "%d\n",
			    atomic_read(&g_mikblockd_enable));

	return simple_read_from_buffer(buf, count, ppos, kbuf, len);
}

static ssize_t mikblockd_enable_write(struct file *file,
				      const char __user *buf,
				      size_t count, loff_t *ppos)
{
	unsigned int val = 0;
	int ret;

	ret = kstrtouint_from_user(buf, count, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	atomic_set(&g_mikblockd_enable, (int)val);
	return count;
}

static const struct proc_ops mikblockd_enable_ops = {
	.proc_read = mikblockd_enable_read,
	.proc_write = mikblockd_enable_write,
	.proc_lseek = default_llseek,
};

static int __init mi_wq_dynamic_priority_init(void)
{
	int ret;

	resolve_optional_qos_fn();

	/*
	 * Create proc entry before registering non-unregisterable restricted
	 * vendor hooks so a proc_create failure can still unwind cleanly.
	 */
	g_proc_enable = proc_create("mikblockd_enable", 0664, NULL,
				    &mikblockd_enable_ops);
	if (!g_proc_enable)
		return -ENOMEM;

	ret = XRING_VH_REGISTER(android_rvh_alloc_and_link_pwqs,
			rvh_alloc_and_link_pwqs, NULL);
	if (ret) {
		proc_remove(g_proc_enable);
		g_proc_enable = NULL;
		return ret;
	}

	/*
	 * Once any restricted vendor hook is registered it can never be
	 * unregistered; never return an error below (do_init_module frees
	 * module .text on non-zero return regardless of refcount).
	 */
	__module_get(THIS_MODULE);

	ret = XRING_VH_REGISTER(android_rvh_create_worker,
			rvh_create_worker, NULL);
	if (ret)
		pr_err("create_worker hook failed (%d), keeping pinned\n", ret);

	g_mikblockd_wq = alloc_workqueue("mikblockd", MIKBLOCKD_WQ_FLAGS, 0);
	if (!g_mikblockd_wq) {
		pr_err("alloc_workqueue(mikblockd) failed, running degraded\n");
		return 0;
	}

	ret = XRING_VH_REGISTER(android_vh_blk_mq_delay_run_hw_queue,
			vh_blk_mq_delay_run_hw_queue, NULL);
	if (ret)
		pr_warn("blk_mq_delay_run_hw_queue hook unavailable: %d\n", ret);

	ret = XRING_VH_REGISTER(android_vh_blk_mq_kick_requeue_list,
			vh_blk_mq_kick_requeue_list, NULL);
	if (ret)
		pr_warn("blk_mq_kick_requeue_list hook unavailable: %d\n", ret);

	if (register_kprobe(&g_alloc_wq_kp) == 0)
		g_kp_registered = true;

	return 0;
}

static void __exit mi_wq_dynamic_priority_exit(void)
{
	if (g_kp_registered) {
		unregister_kprobe(&g_alloc_wq_kp);
		g_kp_registered = false;
	}
	XRING_VH_UNREGISTER(android_vh_blk_mq_delay_run_hw_queue,
			vh_blk_mq_delay_run_hw_queue, NULL);
	XRING_VH_UNREGISTER(android_vh_blk_mq_kick_requeue_list,
			vh_blk_mq_kick_requeue_list, NULL);
	tracepoint_synchronize_unregister();
	if (g_proc_enable) {
		proc_remove(g_proc_enable);
		g_proc_enable = NULL;
	}
	if (g_mikblockd_wq) {
		flush_workqueue(g_mikblockd_wq);
		destroy_workqueue(g_mikblockd_wq);
		g_mikblockd_wq = NULL;
	}
}

module_init(mi_wq_dynamic_priority_init);
module_exit(mi_wq_dynamic_priority_exit);

MODULE_DESCRIPTION("Xiaomi workqueue dynamic priority booster");
MODULE_LICENSE("GPL v2");
