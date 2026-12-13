// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room f2fs_fault_report -> MiSight (miev) fault reporter.
 * Binary-compatible with OS4.0.5.0 fault_report.ko.
 *
 * Dynamically binds to kernel tracepoint "f2fs_fault_report" (if present),
 * exposes /proc/fault_report (0660) toggle, enforces 16-slot 12-hour per-site
 * deduplication, captures stack traces (depth 10, skip 3), and emits
 * MiSight events 910021002 / 910021003 / 910021004 via dedicated workqueue.
 */
#define pr_fmt(fmt) "fault_report: " fmt

#include <linux/fs.h>
#include <linux/atomic.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/stacktrace.h>
#include <linux/string.h>
#include <linux/tracepoint.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <miev/mievent.h>

#define FAULT_REPORT_MAX_SLOTS		16U
#define FAULT_REPORT_STACK_DEPTH	10U
#define FAULT_REPORT_STACK_SKIP		3U
#define FAULT_REPORT_STACK_BUF_LEN	512U
#define FAULT_REPORT_FUNC_MAX_LEN	64U
#define FAULT_REPORT_COOLDOWN_JIFFIES	(12UL * 3600UL * HZ)

static const unsigned int err_code_to_miev[3] = {
	910021002U,
	910021003U,
	910021004U,
};

struct fault_dedup_slot {
	bool used;
	char func[FAULT_REPORT_FUNC_MAX_LEN];
	int line;
	unsigned int err_code;
	unsigned long last_jiffies;
};

struct fault_report_work_item {
	struct work_struct work;
	unsigned int event_id;
	int line;
	char func[FAULT_REPORT_FUNC_MAX_LEN];
	unsigned long entries[FAULT_REPORT_STACK_DEPTH];
	unsigned int nr_entries;
};

static DEFINE_SPINLOCK(g_dedup_lock);
static struct fault_dedup_slot g_dedup_slots[FAULT_REPORT_MAX_SLOTS];
static unsigned int g_dedup_cursor;
static atomic_t g_fault_report_enabled = ATOMIC_INIT(1);
static struct workqueue_struct *g_fault_report_wq;
static struct proc_dir_entry *g_proc_entry;
static struct tracepoint *g_f2fs_tp;

static bool fault_dedup_allow(const char *func, int line, unsigned int err_code)
{
	unsigned long now = jiffies;
	unsigned long flags;
	unsigned int i;
	struct fault_dedup_slot *slot;

	spin_lock_irqsave(&g_dedup_lock, flags);
	for (i = 0; i < FAULT_REPORT_MAX_SLOTS; i++) {
		slot = &g_dedup_slots[i];
		if (slot->used &&
		    slot->line == line &&
		    slot->err_code == err_code &&
		    !strncmp(slot->func, func, sizeof(slot->func) - 1)) {
			if (time_before(now, slot->last_jiffies +
					     FAULT_REPORT_COOLDOWN_JIFFIES)) {
				spin_unlock_irqrestore(&g_dedup_lock, flags);
				return false;
			}
			slot->last_jiffies = now;
			spin_unlock_irqrestore(&g_dedup_lock, flags);
			return true;
		}
	}

	slot = &g_dedup_slots[g_dedup_cursor % FAULT_REPORT_MAX_SLOTS];
	g_dedup_cursor++;
	slot->used = true;
	strscpy(slot->func, func, sizeof(slot->func));
	slot->line = line;
	slot->err_code = err_code;
	slot->last_jiffies = now;
	spin_unlock_irqrestore(&g_dedup_lock, flags);
	return true;
}

static void fault_report_work_fn(struct work_struct *work)
{
	struct fault_report_work_item *item =
		container_of(work, struct fault_report_work_item, work);
	struct misight_mievent *event;
	char *stack_buf;
	size_t pos = 0;
	unsigned int i;

	stack_buf = kzalloc(FAULT_REPORT_STACK_BUF_LEN, GFP_KERNEL);
	if (!stack_buf) {
		kfree(item);
		return;
	}

	for (i = 0; i < item->nr_entries && pos < FAULT_REPORT_STACK_BUF_LEN - 1; i++) {
		pos += scnprintf(stack_buf + pos,
				 FAULT_REPORT_STACK_BUF_LEN - pos,
				 "%pB\n", (void *)item->entries[i]);
	}

	event = cdev_tevent_alloc(item->event_id);
	if (event) {
		cdev_tevent_add_str(event, "func", item->func);
		cdev_tevent_add_int(event, "line", item->line);
		cdev_tevent_add_str(event, "stack", stack_buf);
		cdev_tevent_write(event);
		cdev_tevent_destroy(event);
	}

	kfree(stack_buf);
	kfree(item);
}

/*
 * Exact Linux 6.18.32 TP_PROTO from include/trace/events/f2fs.h:
 *   TP_PROTO(struct super_block *sb, unsigned int err_code,
 *            const char *func, unsigned int data)
 * Matches OS4 fault_report.ko KCFI typeid 0x0b2de834.
 */
static void f2fs_fault_report_probe(void *priv, struct super_block *sb,
				    unsigned int err_code, const char *func,
				    unsigned int data)
{
	struct fault_report_work_item *item;
	const char *safe_func = func ? func : "unknown";
	int line = (int)data;

	if (!atomic_read(&g_fault_report_enabled) || !g_fault_report_wq)
		return;
	if (err_code >= ARRAY_SIZE(err_code_to_miev))
		return;
	if (!fault_dedup_allow(safe_func, line, err_code))
		return;

	item = kzalloc(sizeof(*item), GFP_ATOMIC);
	if (!item)
		return;

	INIT_WORK(&item->work, fault_report_work_fn);
	item->event_id = err_code_to_miev[err_code];
	item->line = line;
	strscpy(item->func, safe_func, sizeof(item->func));
	item->nr_entries = stack_trace_save(item->entries,
					    FAULT_REPORT_STACK_DEPTH,
					    FAULT_REPORT_STACK_SKIP);
	if (!queue_work(g_fault_report_wq, &item->work))
		kfree(item);
}

static void find_f2fs_tp(struct tracepoint *tp, void *priv)
{
	if (!strcmp(tp->name, "f2fs_fault_report"))
		*(struct tracepoint **)priv = tp;
}

static ssize_t fault_report_proc_read(struct file *file, char __user *buf,
				      size_t count, loff_t *ppos)
{
	char kbuf[4];
	int len = scnprintf(kbuf, sizeof(kbuf), "%d\n",
			    atomic_read(&g_fault_report_enabled));

	return simple_read_from_buffer(buf, count, ppos, kbuf, len);
}

static ssize_t fault_report_proc_write(struct file *file,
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

	atomic_set(&g_fault_report_enabled, (int)val);
	return count;
}

static const struct proc_ops fault_report_proc_ops = {
	.proc_read = fault_report_proc_read,
	.proc_write = fault_report_proc_write,
	.proc_lseek = default_llseek,
};

static int __init fault_report_init(void)
{
	int ret;

	g_fault_report_wq = alloc_ordered_workqueue("fault_report_wq", 0);
	if (!g_fault_report_wq)
		return -ENOMEM;

	g_proc_entry = proc_create("fault_report", 0660, NULL,
				   &fault_report_proc_ops);
	if (!g_proc_entry) {
		destroy_workqueue(g_fault_report_wq);
		g_fault_report_wq = NULL;
		return -ENOMEM;
	}

	g_f2fs_tp = NULL;
	for_each_kernel_tracepoint(find_f2fs_tp, &g_f2fs_tp);
	if (g_f2fs_tp) {
		ret = tracepoint_probe_register(g_f2fs_tp,
						f2fs_fault_report_probe, NULL);
		if (ret) {
			pr_err("failed to register f2fs_fault_report tp: %d\n", ret);
			g_f2fs_tp = NULL;
			proc_remove(g_proc_entry);
			g_proc_entry = NULL;
			destroy_workqueue(g_fault_report_wq);
			g_fault_report_wq = NULL;
			return ret;
		}
	}
	return 0;
}

static void __exit fault_report_exit(void)
{
	if (g_f2fs_tp) {
		tracepoint_probe_unregister(g_f2fs_tp,
					    f2fs_fault_report_probe, NULL);
		tracepoint_synchronize_unregister();
		g_f2fs_tp = NULL;
	}
	if (g_proc_entry) {
		proc_remove(g_proc_entry);
		g_proc_entry = NULL;
	}
	if (g_fault_report_wq) {
		flush_workqueue(g_fault_report_wq);
		destroy_workqueue(g_fault_report_wq);
		g_fault_report_wq = NULL;
	}
}

module_init(fault_report_init);
module_exit(fault_report_exit);

MODULE_DESCRIPTION("Xiaomi f2fs fault MiSight reporter");
MODULE_LICENSE("GPL v2");
