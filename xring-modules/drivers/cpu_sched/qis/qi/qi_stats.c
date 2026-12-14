// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room GPU blocked task statistics & ioctl handler for os_cpu_qi.ko.
 *
 * Fixes stock bugs:
 *  - qi_gpu_blocked_longest() reads tail->pid under g_stats_lock (eliminates UAF).
 *  - qos_event_handler() allocates gpu_blocked_node before setting gpu_blocked
 *    and returns -ENOMEM without emitting QIEVENT_GPU_BLOCKED on OOM.
 *  - Uses spin_lock_irqsave() consistently and cleans stale nodes on free_task.
 */
#include "os_cpu_qi.h"
#ifndef OS_CPU_QI_HOST_TEST
#include "trace_os_cpu_qi.h"
#endif

static DEFINE_SPINLOCK(g_stats_lock);
static LIST_HEAD(g_gpu_blocked_list);


static struct gpu_blocked_node *alloc_gpu_blocked_node(pid_t pid, u32 extra)
{
	struct gpu_blocked_node *node;

	node = kzalloc(sizeof(*node), GFP_ATOMIC);
	if (!node)
		return NULL;
	INIT_LIST_HEAD(&node->list);
	node->pid = pid;
	node->start_time = ktime_get();
	node->extra = extra;
	return node;
}

void qi_stats_remove_pid(pid_t pid)
{
	struct gpu_blocked_node *pos, *tmp;
	unsigned long flags;

	spin_lock_irqsave(&g_stats_lock, flags);
	list_for_each_entry_safe(pos, tmp, &g_gpu_blocked_list, list) {
		if (pos->pid == pid) {
			list_del(&pos->list);
			kfree(pos);
		}
	}
	spin_unlock_irqrestore(&g_stats_lock, flags);
}

#ifdef OS_CPU_QI_HOST_TEST
void qi_stats_drain_all(void)
{
	struct gpu_blocked_node *pos, *tmp;
	unsigned long flags;

	spin_lock_irqsave(&g_stats_lock, flags);
	list_for_each_entry_safe(pos, tmp, &g_gpu_blocked_list, list) {
		list_del(&pos->list);
		kfree(pos);
	}
	spin_unlock_irqrestore(&g_stats_lock, flags);
}
#endif

bool qi_is_gpu_blocked_task(struct task_struct *task)
{
	struct qi_struct *qi = get_task_qi(task);

	if (!qi)
		return false;
	return READ_ONCE(qi->gpu_blocked);
}
EXPORT_SYMBOL_GPL(qi_is_gpu_blocked_task);

pid_t qi_gpu_blocked_longest(void)
{
	struct gpu_blocked_node *tail;
	unsigned long flags;
	pid_t pid = -1;

	spin_lock_irqsave(&g_stats_lock, flags);
	if (!list_empty(&g_gpu_blocked_list)) {
		tail = list_last_entry(&g_gpu_blocked_list,
				       struct gpu_blocked_node, list);
		pid = tail->pid;
	}
	spin_unlock_irqrestore(&g_stats_lock, flags);
	return pid;
}
EXPORT_SYMBOL_GPL(qi_gpu_blocked_longest);

int qi_acquire_gpu_blockeds(struct gpu_blocked_info *array, u32 len)
{
	struct gpu_blocked_node *pos;
	unsigned long flags;
	u32 n = 0;

	if (!array || len == 0)
		return -EINVAL;

	spin_lock_irqsave(&g_stats_lock, flags);
	list_for_each_entry(pos, &g_gpu_blocked_list, list) {
		s64 delta;

		if (n >= len)
			break;
		array[n].pid = pos->pid;
		delta = ktime_sub(ktime_get(), pos->start_time);
		array[n].blocked_ns = delta > 0 ? (u64)delta : 0ULL;
		n++;
	}
	spin_unlock_irqrestore(&g_stats_lock, flags);
	return (int)n;
}
EXPORT_SYMBOL_GPL(qi_acquire_gpu_blockeds);

static int qos_event_handler(void __user *uarg)
{
	struct qos_event_t req;
	struct qievent_struct ev;
	struct task_struct *task = NULL;
	struct qi_struct *qi;
	struct gpu_blocked_node *node = NULL;
	struct gpu_blocked_node *pos, *tmp;
	unsigned long qi_flags, st_flags;
	int ret = 0;

	if (!is_qi_feat_enabled(QI_FEAT_STATS))
		return 0;
	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&req, uarg, sizeof(req)))
		return -EFAULT;
	if (req.pid <= 0)
		return -EINVAL;

	rcu_read_lock();
	task = find_task_by_vpid(req.pid);
	if (task && !qi_try_get_task(task))
		task = NULL;
	rcu_read_unlock();
	if (!task)
		return -EINVAL;

	if (READ_ONCE(task->__state) == TASK_DEAD) {
		ret = -EINVAL;
		goto out_put;
	}

	/*
	 * Match OS4.0.5.0:
	 *  - No qi_cred_valid() check (render_service reports app GPU blocks).
	 *  - Key nodes by init-ns task->pid (matching android_vh_free_task).
	 *  - Allow UNBLOCKED even after QoS was lowered so nodes cannot leak.
	 *  - Invoke call_qievent_notifiers() outside qi->lock.
	 */
	qi = get_task_qi(task);
	if (!qi)
		goto out_put;

	if (req.event == QI_GPU_EVENT_BLOCKED) {
		if (!is_qos_task(task))
			goto out_put;
		node = alloc_gpu_blocked_node(task->pid, req.extra);
		if (!node) {
			ret = -ENOMEM;
			goto out_put;
		}
		spin_lock_irqsave(&qi->lock, qi_flags);
		if (qi->gpu_blocked) {
			spin_unlock_irqrestore(&qi->lock, qi_flags);
			kfree(node);
			ret = -EEXIST;
			goto out_put;
		}
		WRITE_ONCE(qi->gpu_blocked, true);
		spin_lock_irqsave(&g_stats_lock, st_flags);
		list_add(&node->list, &g_gpu_blocked_list);
		spin_unlock_irqrestore(&g_stats_lock, st_flags);
		spin_unlock_irqrestore(&qi->lock, qi_flags);

		memset(&ev, 0, sizeof(ev));
		ev.to = task;
		ev.gpu_event = req.event;
		call_qievent_notifiers(QIEVENT_GPU_BLOCKED, &ev);
		trace_qi_gpu_blocked(task);
	} else if (req.event == QI_GPU_EVENT_UNBLOCKED) {
		spin_lock_irqsave(&qi->lock, qi_flags);
		if (!qi->gpu_blocked) {
			spin_unlock_irqrestore(&qi->lock, qi_flags);
			ret = -EINVAL;
			goto out_put;
		}
		WRITE_ONCE(qi->gpu_blocked, false);
		spin_lock_irqsave(&g_stats_lock, st_flags);
		list_for_each_entry_safe(pos, tmp, &g_gpu_blocked_list, list) {
			if (pos->pid == task->pid) {
				list_del(&pos->list);
				kfree(pos);
				break;
			}
		}
		spin_unlock_irqrestore(&g_stats_lock, st_flags);
		spin_unlock_irqrestore(&qi->lock, qi_flags);

		memset(&ev, 0, sizeof(ev));
		ev.to = task;
		ev.gpu_event = req.event;
		call_qievent_notifiers(QIEVENT_GPU_BLOCKED, &ev);
		trace_qi_gpu_unblocked(task);
	} else {
		ret = -EINVAL;
	}

out_put:
	qi_put_task(task);
	return ret;
}

int qi_stats_register(void)
{
	return register_xr_fbt(QI_CMD_QOS_EVENT, qos_event_handler);
}

void qi_stats_unregister(void)
{
	unregister_xr_fbt(QI_CMD_QOS_EVENT);
}
