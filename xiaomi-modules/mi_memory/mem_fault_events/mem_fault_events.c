// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room Memory Fault Events Coordinator for XRING O1 Linux 6.18.32-4k.
 * Binary-compatible with OS4.0.5.0 mem_fault_events.ko.
 *
 * Coordinates asynchronous trace dumps with userspace via
 * /sys/kernel/mem_fault_events/mem_event_notify (blocking read -> write
 * "event_code error_code") and /sys/kernel/mem_fault_events/trigger_fault_event
 * (single and concurrent test harness emitting MiSight event 902006702 with
 * the 24 exact memory metrics).
 */
#define pr_fmt(fmt) "mem_fault_events: " fmt

#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <miev/mievent.h>

#include "mem_fault_events.h"

#define MEM_FAULT_CB_POOL_SIZE		8U
#define MEM_FAULT_MAX_TEST_THREADS	8

enum mem_fault_state {
	MEM_FAULT_IDLE = 0,
	MEM_FAULT_DUMPING = 1,
};

struct mem_fault_cb_slot {
	struct work_struct work;
	atomic_t in_use;
	mem_fault_cb_t cb;
	void *data;
	int error_code;
};

struct mem_fault_cb_dyn_item {
	struct work_struct work;
	mem_fault_cb_t cb;
	void *data;
	int error_code;
};

static const char *const mem_fault_param_names[MEM_FAULT_MAX_PARAMS] = {
	"TargetSize",
	"RefillTime",
	"FromPool",
	"TotalReleased",
	"BypassReleased",
	"DirectFree",
	"BFree",
	"BActiveAnon",
	"BInactiveAnon",
	"BActiveFile",
	"BInactiveFile",
	"BFreeSwap",
	"BFileDirty",
	"BAnonMapped",
	"BFileMapped",
	"AFree",
	"AActiveAnon",
	"AInactiveAnon",
	"AActiveFile",
	"AInactiveFile",
	"AFreeSwap",
	"AFileDirty",
	"AAnonMapped",
	"AFileMapped",
};

static DEFINE_MUTEX(g_read_mutex);
static DEFINE_SPINLOCK(g_state_lock);
static DECLARE_WAIT_QUEUE_HEAD(g_notify_wq);
static atomic_t g_state = ATOMIC_INIT(MEM_FAULT_IDLE);
static atomic_t g_exiting = ATOMIC_INIT(0);

static int g_pending_event_code;
static void *g_pending_data;
static mem_fault_cb_t g_pending_cb;
static bool g_event_ready;
static struct delayed_work g_timeout_work;
static struct workqueue_struct *g_cb_wq;
static struct mem_fault_cb_slot g_cb_pool[MEM_FAULT_CB_POOL_SIZE];
static struct kobject *g_fault_kobj;

static void mem_fault_cb_dyn_work_fn(struct work_struct *work)
{
	struct mem_fault_cb_dyn_item *item =
		container_of(work, struct mem_fault_cb_dyn_item, work);
	mem_fault_cb_t cb = item->cb;
	void *data = item->data;
	int err = item->error_code;

	kfree(item);
	if (cb)
		cb(data, err);
}

static void mem_fault_cb_work_fn(struct work_struct *work)
{
	struct mem_fault_cb_slot *slot =
		container_of(work, struct mem_fault_cb_slot, work);
	mem_fault_cb_t cb = slot->cb;
	void *data = slot->data;
	int err = slot->error_code;

	slot->cb = NULL;
	slot->data = NULL;
	slot->error_code = 0;
	smp_wmb();
	atomic_set(&slot->in_use, 0);

	if (cb)
		cb(data, err);
}

static void schedule_cb_work(mem_fault_cb_t cb, void *data, int error_code)
{
	struct mem_fault_cb_dyn_item *dyn;
	unsigned int i;

	if (!cb)
		return;
	if (!g_cb_wq || atomic_read(&g_exiting)) {
		/* Process context guaranteed (IRQ/NMI rejected at entry); never leak data */
		cb(data, error_code);
		return;
	}

	dyn = kzalloc(sizeof(*dyn), GFP_ATOMIC);
	if (dyn) {
		INIT_WORK(&dyn->work, mem_fault_cb_dyn_work_fn);
		dyn->cb = cb;
		dyn->data = data;
		dyn->error_code = error_code;
		if (queue_work(g_cb_wq, &dyn->work))
			return;
		kfree(dyn);
	}

	for (i = 0; i < MEM_FAULT_CB_POOL_SIZE; i++) {
		if (atomic_cmpxchg(&g_cb_pool[i].in_use, 0, 1) == 0) {
			g_cb_pool[i].cb = cb;
			g_cb_pool[i].data = data;
			g_cb_pool[i].error_code = error_code;
			if (queue_work(g_cb_wq, &g_cb_pool[i].work))
				return;
			g_cb_pool[i].cb = NULL;
			g_cb_pool[i].data = NULL;
			g_cb_pool[i].error_code = 0;
			atomic_set(&g_cb_pool[i].in_use, 0);
		}
	}
	pr_warn("cb_work pool exhausted, invoking callback synchronously to avoid leak\n");
	cb(data, error_code);
}

static void mem_fault_timeout_fn(struct work_struct *work)
{
	unsigned long flags;
	mem_fault_cb_t cb = NULL;
	void *data = NULL;
	int ev_code = 0;

	spin_lock_irqsave(&g_state_lock, flags);
	if (atomic_read(&g_state) == MEM_FAULT_DUMPING) {
		atomic_set(&g_state, MEM_FAULT_IDLE);
		ev_code = g_pending_event_code;
		cb = g_pending_cb;
		data = g_pending_data;
		g_pending_cb = NULL;
		g_pending_data = NULL;
		g_event_ready = false;
	}
	spin_unlock_irqrestore(&g_state_lock, flags);

	if (cb) {
		pr_err("dumpTrace timeout for event_code %d\n", ev_code);
		schedule_cb_work(cb, data, -ETIMEDOUT);
	}
}

int dump_trace_and_send_event(int event_code, int timeout_second,
			      void *data, mem_fault_cb_t cb)
{
	unsigned long flags;
	int eff_timeout;
	bool busy = false;
	int cur_state = MEM_FAULT_IDLE;

	if (in_interrupt() || in_nmi()) {
		pr_err("Cannot call dump_trace_and_send_event from IRQ/NMI context\n");
		return -EACCES;
	}
	if (!cb) {
		pr_err("Invalid callback parameter\n");
		return -EINVAL;
	}
	if (timeout_second < -1 || timeout_second > MEM_FAULT_MAX_TIMEOUT_SEC) {
		pr_err("Invalid timeout_second=%d (valid range: -1 to %d)\n",
		       timeout_second, MEM_FAULT_MAX_TIMEOUT_SEC);
		return -EINVAL;
	}
	if (atomic_read(&g_exiting))
		return -ENODEV;

	eff_timeout = (timeout_second == -1) ?
		      MEM_FAULT_DEFAULT_TIMEOUT_SEC : timeout_second;

	if (!mutex_is_locked(&g_read_mutex)) {
		pr_warn("read_mutex is unlocked, no reader waiting, send event_code %d busy\n",
			event_code);
		schedule_cb_work(cb, data, -EBUSY);
		return 0;
	}

	spin_lock_irqsave(&g_state_lock, flags);
	cur_state = atomic_read(&g_state);
	if (cur_state != MEM_FAULT_IDLE || atomic_read(&g_exiting) || !g_cb_wq) {
		busy = true;
	} else {
		atomic_set(&g_state, MEM_FAULT_DUMPING);
		g_pending_event_code = event_code;
		g_pending_data = data;
		g_pending_cb = cb;
		g_event_ready = true;
		/*
		 * Arm timeout while holding g_state_lock so module exit and
		 * immediate mem_event_notify_store cannot race ahead of queueing.
		 */
		mod_delayed_work(g_cb_wq, &g_timeout_work,
				 (unsigned long)eff_timeout * HZ);
	}
	spin_unlock_irqrestore(&g_state_lock, flags);

	if (busy) {
		pr_warn("dump_trace already in progress (state=%d), event_code %d busy\n",
			cur_state, event_code);
		schedule_cb_work(cb, data, -EBUSY);
		return 0;
	}

	pr_info("Triggering dumpTrace for event_code %d, timeout %ds\n",
		event_code, eff_timeout);
	wake_up_interruptible(&g_notify_wq);
	return 0;
}
EXPORT_SYMBOL_GPL(dump_trace_and_send_event);

static void send_misight_fault_cb(void *arg, int error_code)
{
	struct mem_fault_data *fault_data = arg;
	struct misight_mievent *event;
	int i;
	int cnt;

	if (!fault_data) {
		pr_err("Invalid fault_data in callback\n");
		return;
	}

	cnt = fault_data->param_count;
	if (cnt < 0)
		cnt = 0;
	if (cnt > (int)MEM_FAULT_MAX_PARAMS)
		cnt = (int)MEM_FAULT_MAX_PARAMS;

	event = cdev_tevent_alloc(MEM_FAULT_MISIGHT_EVENT_ID);
	if (event) {
		for (i = 0; i < cnt; i++)
			cdev_tevent_add_int(event, mem_fault_param_names[i],
					    fault_data->params[i]);
		cdev_tevent_write(event);
		cdev_tevent_destroy(event);
	}
	pr_info("MiSight event sent: %d params\n", cnt);
	kfree(fault_data);
}

static ssize_t mem_event_notify_show(struct kobject *kobj,
				     struct kobj_attribute *attr, char *buf)
{
	int ev_code;
	int ret;

	if (mutex_lock_interruptible(&g_read_mutex))
		return -ERESTARTSYS;

	for (;;) {
		unsigned long flags;
		bool got = false;

		ret = wait_event_interruptible(g_notify_wq,
					       READ_ONCE(g_event_ready) ||
					       atomic_read(&g_exiting));
		if (ret) {
			pr_info("mem_event_notify_show process wake up by signal\n");
			mutex_unlock(&g_read_mutex);
			return ret;
		}
		if (atomic_read(&g_exiting)) {
			mutex_unlock(&g_read_mutex);
			return -ENODEV;
		}

		spin_lock_irqsave(&g_state_lock, flags);
		if (g_event_ready) {
			ev_code = g_pending_event_code;
			g_event_ready = false;
			got = true;
		}
		spin_unlock_irqrestore(&g_state_lock, flags);
		if (got)
			break;
	}
	mutex_unlock(&g_read_mutex);

	return scnprintf(buf, PAGE_SIZE, "%d\n", ev_code);
}

static ssize_t mem_event_notify_store(struct kobject *kobj,
				      struct kobj_attribute *attr,
				      const char *buf, size_t count)
{
	unsigned long flags;
	int event_code = 0;
	int error_code = 0;
	int cur_state, exp_code;
	mem_fault_cb_t cb = NULL;
	void *data = NULL;
	bool matched = false;

	pr_info("Userspace writing result: %.*s\n",
		(int)min_t(size_t, count, 64), buf);

	if (sscanf(buf, "%d %d", &event_code, &error_code) != 2) {
		pr_err("Invalid format, expected 'event_code error_code'\n");
		return -EINVAL;
	}

	pr_info("Received result for event_code %d: error_code=%d\n",
		event_code, error_code);

	spin_lock_irqsave(&g_state_lock, flags);
	cur_state = atomic_read(&g_state);
	exp_code = g_pending_event_code;
	if (cur_state == MEM_FAULT_DUMPING && exp_code == event_code) {
		atomic_set(&g_state, MEM_FAULT_IDLE);
		cb = g_pending_cb;
		data = g_pending_data;
		g_pending_cb = NULL;
		g_pending_data = NULL;
		g_event_ready = false;
		matched = true;
	}
	spin_unlock_irqrestore(&g_state_lock, flags);

	if (!matched) {
		pr_warn("Event mismatch or not in DUMPING state (state=%d): expected %d, got %d\n",
			cur_state, exp_code, event_code);
		return -EINVAL;
	}

	cancel_delayed_work(&g_timeout_work);
	pr_info("dumpTrace completed with error_code=%d, sending MiSight event\n",
		error_code);
	schedule_cb_work(cb, data, error_code);
	return count;
}

struct concurrent_test_ctx {
	int idx;
	bool launched;
	struct completion *start_gate;
	struct completion done;
	struct mem_fault_data template_data;
};

static int concurrent_test_thread_fn(void *arg)
{
	struct concurrent_test_ctx *ctx = arg;
	struct mem_fault_data *copy;
	int ret;

	wait_for_completion(ctx->start_gate);
	pr_info("Concurrent test: thread %d calling dump_trace_and_send_event\n",
		ctx->idx);
	copy = kzalloc(sizeof(*copy), GFP_KERNEL);
	if (copy) {
		*copy = ctx->template_data;
		ret = dump_trace_and_send_event(MEM_FAULT_MISIGHT_EVENT_ID,
						MEM_FAULT_DEFAULT_TIMEOUT_SEC,
						copy, send_misight_fault_cb);
		if (ret) {
			pr_err("Concurrent test: thread %d failed with %d\n",
			       ctx->idx, ret);
			kfree(copy);
		}
	}
	complete(&ctx->done);
	return 0;
}

static ssize_t trigger_fault_event_show(struct kobject *kobj,
					struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE,
		"Usage:\n  Single:     echo '0 p1 p2 ... pN' > trigger_fault_event\n"
		"  Concurrent: echo 'T p1 p2 ... pN' > trigger_fault_event (T = thread count, max %d)\n"
		"902006702 params (%u max): TargetSize RefillTime FromPool TotalReleased ...\n",
		MEM_FAULT_MAX_TEST_THREADS, MEM_FAULT_MAX_PARAMS);
}

static ssize_t trigger_fault_event_store(struct kobject *kobj,
					 struct kobj_attribute *attr,
					 const char *buf, size_t count)
{
	char *kbuf, *cursor, *tok;
	struct mem_fault_data parsed;
	int thread_cnt = 0;
	bool have_mode = false;
	long val;
	int ret;

	kbuf = kstrndup(buf, min_t(size_t, count, 512), GFP_KERNEL);
	if (!kbuf)
		return -ENOMEM;

	memset(&parsed, 0, sizeof(parsed));
	cursor = kbuf;
	while ((tok = strsep(&cursor, " \t\r\n")) != NULL) {
		if (!*tok)
			continue;
		if (kstrtol(tok, 10, &val)) {
			kfree(kbuf);
			return -EINVAL;
		}
		if (!have_mode) {
			if (val < 0 || val > MEM_FAULT_MAX_TEST_THREADS) {
				pr_err("Concurrent test: invalid thread count %ld (max %d)\n",
				       val, MEM_FAULT_MAX_TEST_THREADS);
				kfree(kbuf);
				return -EINVAL;
			}
			thread_cnt = (int)val;
			have_mode = true;
		} else if (parsed.param_count < (int)MEM_FAULT_MAX_PARAMS) {
			parsed.params[parsed.param_count++] = val;
		}
	}
	kfree(kbuf);

	if (!have_mode || parsed.param_count == 0) {
		pr_err("No fault event parameters provided\n");
		return -EINVAL;
	}

	if (thread_cnt == 0) {
		struct mem_fault_data *single = kzalloc(sizeof(*single), GFP_KERNEL);

		if (!single)
			return -ENOMEM;
		*single = parsed;
		ret = dump_trace_and_send_event(MEM_FAULT_MISIGHT_EVENT_ID,
						MEM_FAULT_DEFAULT_TIMEOUT_SEC,
						single, send_misight_fault_cb);
		if (ret) {
			kfree(single);
			return ret;
		}
		return count;
	}

	{
		struct concurrent_test_ctx *ctxs;
		DECLARE_COMPLETION_ONSTACK(start_gate);
		int i, started = 0;

		ctxs = kcalloc(thread_cnt, sizeof(*ctxs), GFP_KERNEL);
		if (!ctxs)
			return -ENOMEM;

		pr_info("Concurrent test: creating %d threads\n", thread_cnt);
		for (i = 0; i < thread_cnt; i++) {
			struct task_struct *t;

			ctxs[i].idx = i;
			ctxs[i].start_gate = &start_gate;
			ctxs[i].template_data = parsed;
			init_completion(&ctxs[i].done);
			t = kthread_run(concurrent_test_thread_fn, &ctxs[i],
					"fault_test_%d", i);
			if (!IS_ERR(t)) {
				ctxs[i].launched = true;
				started++;
			}
		}
		if (started == 0) {
			pr_err("Concurrent test: no threads created, aborting\n");
			kfree(ctxs);
			return -ENOMEM;
		}
		pr_info("Concurrent test: releasing %d threads simultaneously\n",
			started);
		complete_all(&start_gate);
		for (i = 0; i < thread_cnt; i++) {
			if (ctxs[i].launched)
				wait_for_completion(&ctxs[i].done);
		}
		pr_info("Concurrent test: all %d threads completed\n", started);
		kfree(ctxs);
	}
	return count;
}

static struct kobj_attribute g_notify_attr =
	__ATTR(mem_event_notify, 0660,
	       mem_event_notify_show, mem_event_notify_store);
static struct kobj_attribute g_trigger_attr =
	__ATTR(trigger_fault_event, 0660,
	       trigger_fault_event_show, trigger_fault_event_store);

static int __init mem_fault_events_init(void)
{
	unsigned int i;
	int ret;

	pr_info("Initializing mem_fault_events module\n");
	g_cb_wq = alloc_ordered_workqueue("mem_fault_wq", 0);
	if (!g_cb_wq)
		return -ENOMEM;

	INIT_DELAYED_WORK(&g_timeout_work, mem_fault_timeout_fn);
	for (i = 0; i < MEM_FAULT_CB_POOL_SIZE; i++) {
		INIT_WORK(&g_cb_pool[i].work, mem_fault_cb_work_fn);
		atomic_set(&g_cb_pool[i].in_use, 0);
	}

	g_fault_kobj = kobject_create_and_add("mem_fault_events", kernel_kobj);
	if (!g_fault_kobj) {
		pr_err("Failed to create kobject\n");
		destroy_workqueue(g_cb_wq);
		g_cb_wq = NULL;
		return -ENOMEM;
	}
	ret = sysfs_create_file(g_fault_kobj, &g_notify_attr.attr);
	if (ret) {
		pr_err("Failed to create mem_event_notify sysfs file\n");
		kobject_put(g_fault_kobj);
		g_fault_kobj = NULL;
		destroy_workqueue(g_cb_wq);
		g_cb_wq = NULL;
		return ret;
	}
	ret = sysfs_create_file(g_fault_kobj, &g_trigger_attr.attr);
	if (ret) {
		sysfs_remove_file(g_fault_kobj, &g_notify_attr.attr);
		kobject_put(g_fault_kobj);
		g_fault_kobj = NULL;
		destroy_workqueue(g_cb_wq);
		g_cb_wq = NULL;
		return ret;
	}
	return 0;
}

static void __exit mem_fault_events_exit(void)
{
	unsigned long flags;
	mem_fault_cb_t pending_cb = NULL;
	void *pending_data = NULL;

	pr_info("Exiting mem_fault_events module\n");
	/* Mark exiting under g_state_lock so no new timeout can be armed */
	spin_lock_irqsave(&g_state_lock, flags);
	atomic_set(&g_exiting, 1);
	spin_unlock_irqrestore(&g_state_lock, flags);
	wake_up_interruptible_all(&g_notify_wq);
	if (g_fault_kobj) {
		sysfs_remove_file(g_fault_kobj, &g_trigger_attr.attr);
		sysfs_remove_file(g_fault_kobj, &g_notify_attr.attr);
		kobject_put(g_fault_kobj);
		g_fault_kobj = NULL;
	}
	cancel_delayed_work_sync(&g_timeout_work);

	spin_lock_irqsave(&g_state_lock, flags);
	if (atomic_read(&g_state) == MEM_FAULT_DUMPING) {
		atomic_set(&g_state, MEM_FAULT_IDLE);
		pending_cb = g_pending_cb;
		pending_data = g_pending_data;
		g_pending_cb = NULL;
		g_pending_data = NULL;
		g_event_ready = false;
	}
	spin_unlock_irqrestore(&g_state_lock, flags);
	if (pending_cb)
		pending_cb(pending_data, -ECANCELED);

	if (g_cb_wq) {
		flush_workqueue(g_cb_wq);
		destroy_workqueue(g_cb_wq);
		g_cb_wq = NULL;
	}
	pr_info("mem_fault_events module exited\n");
}

module_init(mem_fault_events_init);
module_exit(mem_fault_events_exit);

MODULE_DESCRIPTION("Memory Fault Events Coordinator");
MODULE_LICENSE("GPL v2");
