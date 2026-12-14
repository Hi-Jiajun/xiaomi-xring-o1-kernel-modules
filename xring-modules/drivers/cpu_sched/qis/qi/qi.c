// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room core entry, sysfs control, exports, and perf-actuator ioctl
 * handlers for os_cpu_qi.ko (OS4.0.5.0 / Linux 6.18.32-4k).
 *
 * Permanent module (no module_exit) matching OS4.0.5.0 ABI because live
 * tasks retain qi_struct pointers in android_task_vendor_data(p) until
 * android_vh_free_task. Partial init failures unwind cleanly via g_qi_unregs.
 */
#ifndef OS_CPU_QI_HOST_TEST
#include <linux/kobject.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sysfs.h>
#include <linux/tracepoint.h>
#include <mm/slab.h>
#endif

#include "os_cpu_qi.h"

#ifndef OS_CPU_QI_HOST_TEST
#define CREATE_TRACE_POINTS
#include "trace_os_cpu_qi.h"
#endif

static u64 g_qi_enable;
static ATOMIC_NOTIFIER_HEAD(g_qievent_notifier_list);
static DEFINE_SPINLOCK(g_proc_qos_lock);


#ifndef OS_CPU_QI_HOST_TEST
static struct kobject *g_qi_kobj;
#endif

int register_qievent_notifier(struct notifier_block *nb)
{
	return atomic_notifier_chain_register(&g_qievent_notifier_list, nb);
}
EXPORT_SYMBOL_GPL(register_qievent_notifier);

int unregister_qievent_notifier(struct notifier_block *nb)
{
	return atomic_notifier_chain_unregister(&g_qievent_notifier_list, nb);
}
EXPORT_SYMBOL_GPL(unregister_qievent_notifier);

int call_qievent_notifiers(unsigned long val, void *v)
{
	return atomic_notifier_call_chain(&g_qievent_notifier_list, val, v);
}

void update_static_prio(struct task_struct *task, int prio, int vip_prio)
{
	struct qi_struct *qi;

	if (!task)
		return;
	qi = get_task_qi(task);
	if (!qi)
		return;
	if (prio >= 0)
		WRITE_ONCE(qi->static_prio, prio);
	if (vip_prio >= 0)
		WRITE_ONCE(qi->static_vip_prio, vip_prio);
}
EXPORT_SYMBOL_GPL(update_static_prio);

bool is_qi_feat_enabled(enum qi_feat_bit feat)
{
	u64 en = READ_ONCE(g_qi_enable);

#ifdef CONFIG_XRING_QI_DEBUG
	if (feat == QI_FEAT_ENABLE)
		return (en & 1ULL) != 0;
	return (en & 1ULL) && ((en & BIT_ULL(feat)) != 0);
#else
	(void)feat;
	return (en & 1ULL) != 0;
#endif
}

bool qi_cred_valid(struct task_struct *task)
{
	u32 caller_uid;
	u32 target_uid;

	if (!task)
		return false;
	caller_uid = current_uid().val;
	if (caller_uid == 0U || caller_uid == QI_SYSTEM_UID)
		return true;
	if (caller_uid == QI_INVALID_UID) {
		pr_err("qi: invalid uid\n");
		return false;
	}
	rcu_read_lock();
	target_uid = __task_cred(task)->uid.val;
	rcu_read_unlock();
	return caller_uid == target_uid;
}

u32 get_static_qos_lvl(struct task_struct *task)
{
	struct qi_struct *qi = get_task_qi(task);

	if (!qi)
		return 0;
	return (u32)atomic_read(&qi->static_qos) & QI_QOS_LVL_MASK;
}
EXPORT_SYMBOL_GPL(get_static_qos_lvl);

u32 get_dyn_qos_lvl(struct task_struct *task)
{
	struct qi_struct *qi = get_task_qi(task);

	if (!qi)
		return 0;
	if (atomic_read(&qi->flag) == 0)
		return 0;
	smp_rmb();
	return (u32)atomic_read(&qi->dyn_qos) & QI_QOS_LVL_MASK;
}

u32 get_task_qos(struct task_struct *task)
{
	struct qi_struct *qi = get_task_qi(task);
	u32 static_qos;
	u32 dyn_qos;

	if (!qi)
		return 0;
	static_qos = (u32)atomic_read(&qi->static_qos);
	if (atomic_read(&qi->flag) == 0)
		return static_qos;
	smp_rmb();
	dyn_qos = (u32)atomic_read(&qi->dyn_qos);
	return qi_merge_qos(static_qos, dyn_qos);
}

int get_task_prio(struct task_struct *task)
{
	struct qi_struct *qi = get_task_qi(task);
	int sp, dp;

	if (!qi)
		return QI_DEFAULT_PRIO;
	sp = READ_ONCE(qi->static_prio);
	dp = READ_ONCE(qi->dyn_prio);
	return sp < dp ? sp : dp;
}
EXPORT_SYMBOL_GPL(get_task_prio);

u32 get_qos_lvl(struct task_struct *task)
{
	u32 dlvl = get_dyn_qos_lvl(task);
	u32 slvl = get_static_qos_lvl(task);

	return dlvl > slvl ? dlvl : slvl;
}
EXPORT_SYMBOL_GPL(get_qos_lvl);

bool is_qos_task(struct task_struct *task)
{
	if (!task)
		return false;
	return get_qos_lvl(task) > QI_QOS_CRIT_THRESH;
}
EXPORT_SYMBOL_GPL(is_qos_task);

/*
 * Matches OS4.0.5.0 mask 0x89 (SCHED_NORMAL=0, SCHED_BATCH=3, SCHED_EXT=7):
 * fair-class policies delegate to is_qos_task(task); RT/DL/IDLE return true.
 * Fixes stock NULL dereference before reading task->policy.
 */
bool is_qos_rt_task(struct task_struct *task)
{
	unsigned int policy;

	if (!task)
		return false;
	policy = READ_ONCE(task->policy);
	if (policy <= 7U && ((1U << policy) & 0x89U))
		return is_qos_task(task);
	return true;
}

u32 get_task_qos_lvl(struct task_struct *task)
{
	u32 lvl;

	if (!task)
		return 0;
	lvl = get_qos_lvl(task);
	if (lvl < 6U)
		return 0;
	if (lvl == 6U)
		return 2;
	return 1;
}
EXPORT_SYMBOL_GPL(get_task_qos_lvl);

int get_proc_static_qos_lvl(struct task_struct *task)
{
	struct task_struct *leader;
	struct qi_struct *qi;
	int lvl = 0;

	if (!task) {
		pr_err("qi: invalid task pointer\n");
		return -EINVAL;
	}
	rcu_read_lock();
	leader = READ_ONCE(task->group_leader);
	if (leader) {
		qi = get_task_qi(leader);
		if (qi)
			lvl = (int)((u32)atomic_read(&qi->proc_static_qos) &
				    QI_QOS_LVL_MASK);
	}
	rcu_read_unlock();
	return lvl;
}
EXPORT_SYMBOL_GPL(get_proc_static_qos_lvl);

/*
 * Caller holds task's qi->lock. g_proc_qos_lock is strictly a leaf lock
 * preventing concurrent sibling threads from losing a higher static QoS max.
 */
static void qi_update_proc_static_qos(struct task_struct *task, u32 new_lvl)
{
	struct task_struct *leader;
	struct task_struct *t;
	struct qi_struct *leader_qi;
	unsigned long pflags;
	u32 max_lvl = new_lvl;
	u32 cur_proc_lvl;

	if (!task) {
		pr_err("qi: invalid task pointer\n");
		return;
	}
	rcu_read_lock();
	leader = READ_ONCE(task->group_leader);
	if (!leader || !qi_try_get_task(leader)) {
		rcu_read_unlock();
		return;
	}
	rcu_read_unlock();

	leader_qi = get_alloc_task_qi(leader);
	if (!leader_qi) {
		pr_err("qi: alloc task qi failed\n");
		qi_put_task(leader);
		return;
	}

	spin_lock_irqsave(&g_proc_qos_lock, pflags);
	cur_proc_lvl = (u32)atomic_read(&leader_qi->proc_static_qos) &
		       QI_QOS_LVL_MASK;
	if (cur_proc_lvl > new_lvl) {
		u32 sib_max = 0;

		rcu_read_lock();
		for_each_thread(task, t) {
			struct qi_struct *tqi = get_task_qi(t);
			u32 tlvl;

			if (!tqi)
				continue;
			tlvl = (u32)atomic_read(&tqi->static_qos) &
			       QI_QOS_LVL_MASK;
			if (tlvl > sib_max)
				sib_max = tlvl;
		}
		rcu_read_unlock();
		if (sib_max > max_lvl)
			max_lvl = sib_max;
	}
	atomic_set(&leader_qi->proc_static_qos, (int)max_lvl);
	spin_unlock_irqrestore(&g_proc_qos_lock, pflags);
	qi_put_task(leader);
}

static int __qi_set_task_qos(struct task_struct *task, u32 qos, u32 qos_lvl)
{
	struct qievent_struct ev;
	struct qi_struct *qi;
	unsigned long flags;
	unsigned long ev_type;
	u32 old_qos, old_lvl;

	if (!qi_cred_valid(task)) {
		pr_err("qi: qi_set_task_qos: FAILED - task=%s[%d] cred_valid failed\n",
		       task->comm, task->pid);
		return -EINVAL;
	}
	if (READ_ONCE(task->__state) == TASK_DEAD) {
		pr_err("qi: qi_set_task_qos: FAILED - task=%s[%d] is DEAD\n",
		       task->comm, task->pid);
		return -EINVAL;
	}

	qi = get_alloc_task_qi(task);
	if (!qi) {
		pr_err("qi: qi_set_task_qos: FAILED - task=%s[%d] get_alloc_task_qi\n",
		       task->comm, task->pid);
		return -ENOMEM;
	}

	spin_lock_irqsave(&qi->lock, flags);
	old_qos = (u32)atomic_read(&qi->static_qos);
	if (old_qos == qos) {
		spin_unlock_irqrestore(&qi->lock, flags);
		return 0;
	}

	old_lvl = old_qos & QI_QOS_LVL_MASK;
	if (qos_lvl != 0U && old_lvl != 0U)
		ev_type = QIEVENT_QOS_RESET;
	else if (qos_lvl != 0U && old_lvl == 0U)
		ev_type = QIEVENT_QOS_SET;
	else
		ev_type = QIEVENT_QOS_UNSET;

	atomic_set(&qi->static_qos, (int)qos);
	qi_update_proc_static_qos(task, qos_lvl);

	memset(&ev, 0, sizeof(ev));
	ev.to = task;
	ev.from_qos.qos = qos;
	ev.to_qos.qos = get_task_qos(task);
	ev.prio = get_task_prio(task);
	ev.vip_prio = READ_ONCE(qi->dyn_vip_prio);

	call_qievent_notifiers(ev_type, &ev);
	trace_qi_set_qos(task, (u32)atomic_read(&qi->static_qos),
			 (u32)atomic_read(&qi->dyn_qos));
	spin_unlock_irqrestore(&qi->lock, flags);
	return 0;
}

/* Matches OS4.0.5.0: kern_qi_set_qos() is NOT gated by inherit_enable. */
int kern_qi_set_qos(struct task_struct *task, u32 qos_value)
{
	u32 lvl = qos_value & QI_QOS_LVL_MASK;
	int ret;

	if (!task || lvl >= QI_QOS_NUM)
		return -EINVAL;
	if (!qi_try_get_task(task))
		return -EINVAL;
	ret = __qi_set_task_qos(task, qos_value, lvl);
	qi_put_task(task);
	return ret;
}
EXPORT_SYMBOL_GPL(kern_qi_set_qos);

static int qi_set_qos(void __user *uarg)
{
	struct task_conf_t conf;
	struct task_struct *task = NULL;
	u32 lvl;
	int ret;

	if (!is_qi_feat_enabled(QI_FEAT_ENABLE))
		return 0;
	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&conf, uarg, sizeof(conf)))
		return -EFAULT;
	lvl = conf.qos & QI_QOS_LVL_MASK;
	if (conf.pid < 1 || lvl >= QI_QOS_NUM)
		return -EINVAL;

	rcu_read_lock();
	task = find_task_by_vpid(conf.pid);
	if (task && !qi_try_get_task(task))
		task = NULL;
	rcu_read_unlock();
	if (!task)
		return -EINVAL;

	ret = __qi_set_task_qos(task, conf.qos, lvl);
	qi_put_task(task);
	return ret;
}

static int qi_get_qos_by_pid(void __user *uarg)
{
	struct task_conf_t conf;
	struct task_struct *leader = NULL;
	struct task_struct *t;
	u32 max_lvl = 0;
	int ret = 0;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&conf, uarg, sizeof(conf)))
		return -EFAULT;
	if (conf.pid < 1)
		return -EINVAL;

	rcu_read_lock();
	leader = find_task_by_vpid(conf.pid);
	if (leader && !qi_try_get_task(leader))
		leader = NULL;
	rcu_read_unlock();
	if (!leader)
		return -EINVAL;

	if (!qi_cred_valid(leader)) {
		ret = -EINVAL;
		goto out_put;
	}
	if (!thread_group_leader(leader) ||
	    READ_ONCE(leader->__state) == TASK_DEAD) {
		ret = -EINVAL;
		goto out_put;
	}

	rcu_read_lock();
	for_each_thread(leader, t) {
		u32 lvl = get_qos_lvl(t);

		if (lvl > max_lvl)
			max_lvl = lvl;
	}
	rcu_read_unlock();

	conf.qos = max_lvl;
	if (copy_to_user(uarg, &conf, sizeof(conf)))
		ret = -EFAULT;
	trace_qi_get_qos_by_pid(conf.pid, max_lvl, ret);

out_put:
	qi_put_task(leader);
	return ret;
}

static int qi_get_qos_by_tid(void __user *uarg)
{
	struct task_conf_t conf;
	struct task_struct *task = NULL;
	u32 lvl = 0;
	int ret = 0;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&conf, uarg, sizeof(conf)))
		return -EFAULT;
	if (conf.pid < 1)
		return -EINVAL;

	rcu_read_lock();
	task = find_task_by_vpid(conf.pid);
	if (task && !qi_try_get_task(task))
		task = NULL;
	rcu_read_unlock();
	if (!task)
		return -EINVAL;

	if (!qi_cred_valid(task)) {
		ret = -EINVAL;
		goto out_put;
	}
	if (READ_ONCE(task->__state) == TASK_DEAD) {
		ret = -EINVAL;
		goto out_put;
	}

	lvl = get_qos_lvl(task);
	conf.qos = lvl;
	if (copy_to_user(uarg, &conf, sizeof(conf)))
		ret = -EFAULT;
	trace_qi_get_qos_by_tid(conf.pid, lvl, ret);

out_put:
	qi_put_task(task);
	return ret;
}

static int qi_set_async_binder(void __user *uarg)
{
	struct task_conf_t conf;
	struct task_struct *task = NULL;
	struct qi_struct *qi;
	unsigned long flags;
	bool async_en;
	int ret = 0;

	if (!is_qi_feat_enabled(QI_FEAT_ENABLE))
		return 0;
	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&conf, uarg, sizeof(conf)))
		return -EFAULT;
	if (conf.pid <= 0)
		return -EINVAL;

	rcu_read_lock();
	task = find_task_by_vpid(conf.pid);
	if (task && !qi_try_get_task(task))
		task = NULL;
	rcu_read_unlock();
	if (!task)
		return -EINVAL;

	if (!qi_cred_valid(task)) {
		ret = -EINVAL;
		goto out_put;
	}
	if (READ_ONCE(task->__state) == TASK_DEAD) {
		pr_err("qi: qi_set_async_binder: task=%s[%d] is DEAD\n",
		       task->comm, task->pid);
		goto out_put;
	}

	qi = get_alloc_task_qi(task);
	if (!qi) {
		ret = -ENOMEM;
		goto out_put;
	}

	async_en = (conf.qos != 0U);
	spin_lock_irqsave(&qi->lock, flags);
	WRITE_ONCE(qi->async_binder, async_en);
	trace_qi_set_async_binder(task, (u32)atomic_read(&qi->static_qos),
				  (u32)atomic_read(&qi->dyn_qos),
				  async_en ? 1 : 0);
	spin_unlock_irqrestore(&qi->lock, flags);

out_put:
	qi_put_task(task);
	return ret;
}

static ssize_t inherit_enable_show_impl(char *buf, size_t buf_sz)
{
	return snprintf(buf, buf_sz, "%s:\t%d\n", "QI_ENABLE",
			(int)(READ_ONCE(g_qi_enable) & 1ULL));
}

static ssize_t inherit_enable_store_impl(const char *buf, size_t count)
{
	u64 val = 0;
	int ret;

	if (!buf || count == 0)
		return -EINVAL;
	ret = kstrtoull(buf, 0, &val);
	if (ret || val >= QI_ENABLE_MAX_VAL)
		return -EINVAL;
	WRITE_ONCE(g_qi_enable, val);
	return (ssize_t)count;
}

#ifndef OS_CPU_QI_HOST_TEST
static ssize_t inherit_enable_show(struct kobject *kobj,
				   struct kobj_attribute *attr, char *buf)
{
	(void)kobj;
	(void)attr;
	return inherit_enable_show_impl(buf, PAGE_SIZE);
}

static ssize_t inherit_enable_store(struct kobject *kobj,
				    struct kobj_attribute *attr,
				    const char *buf, size_t count)
{
	(void)kobj;
	(void)attr;
	return inherit_enable_store_impl(buf, count);
}

static struct kobj_attribute inherit_enable_attr =
	__ATTR(inherit_enable, 0640, inherit_enable_show, inherit_enable_store);

static struct attribute *g_qi_attrs[] = {
	&inherit_enable_attr.attr,
	NULL,
};

static const struct attribute_group g_qi_attr_group = {
	.attrs = g_qi_attrs,
};
#endif /* !OS_CPU_QI_HOST_TEST */

typedef int (*qi_reg_fn_t)(void);
typedef void (*qi_unreg_fn_t)(void);

static const qi_reg_fn_t g_qi_regs[] = {
	qi_vh_comm_register,
	qi_vh_binder_register,
	qi_vh_mutex_register,
	qi_vh_rwsem_register,
	qi_vh_percpu_rwsem_register,
	qi_vh_futex_register,
	qi_vh_fuse_register,
	qi_vh_rcu_register,
	qi_stats_register,
	qi_sysctl_register,
};

static const qi_unreg_fn_t g_qi_unregs[] = {
	qi_vh_comm_unregister,
	qi_vh_binder_unregister,
	qi_vh_mutex_unregister,
	qi_vh_rwsem_unregister,
	qi_vh_percpu_rwsem_unregister,
	qi_vh_futex_unregister,
	qi_vh_fuse_unregister,
	qi_vh_rcu_unregister,
	qi_stats_unregister,
	qi_sysctl_unregister,
};

struct qi_fbt_entry {
	unsigned int cmd;
	int (*func)(void __user *uarg);
};

static const struct qi_fbt_entry g_qi_fbts[] = {
	{ QI_CMD_SET_QOS, qi_set_qos },
	{ QI_CMD_GET_QOS_BY_PID, qi_get_qos_by_pid },
	{ QI_CMD_GET_QOS_BY_TID, qi_get_qos_by_tid },
	{ QI_CMD_SET_ASYNC_BINDER, qi_set_async_binder },
};

static void qi_unregister_partial(size_t n_subs, size_t n_fbts)
{
	size_t k;

	WRITE_ONCE(g_qi_enable, 0ULL);
	for (k = ARRAY_SIZE(g_qi_fbts); k > 0; k--) {
		if (k - 1 < n_fbts)
			unregister_xr_fbt(g_qi_fbts[k - 1].cmd);
	}
	_Static_assert(ARRAY_SIZE(g_qi_regs) == ARRAY_SIZE(g_qi_unregs),
		       "g_qi_regs/g_qi_unregs length mismatch");
	for (k = ARRAY_SIZE(g_qi_unregs); k > 0; k--) {
		if (k - 1 < n_subs)
			g_qi_unregs[k - 1]();
	}
	/*
	 * Wait for all RCU and RCU-Tasks-Trace tracepoint readers before the
	 * module loader frees .text on a failed qi_init().
	 */
	if (n_subs > 0 || n_fbts > 0)
		tracepoint_synchronize_unregister();
}

static int qi_register_all_impl(void)
{
	int ret;
	size_t i = 0;
	size_t j = 0;

	for (i = 0; i < ARRAY_SIZE(g_qi_regs); i++) {
		ret = g_qi_regs[i]();
		if (ret < 0) {
			qi_unregister_partial(i, 0);
			return ret;
		}
	}

	for (j = 0; j < ARRAY_SIZE(g_qi_fbts); j++) {
		ret = register_xr_fbt(g_qi_fbts[j].cmd, g_qi_fbts[j].func);
		if (ret < 0) {
			qi_unregister_partial(ARRAY_SIZE(g_qi_regs), j);
			return ret;
		}
	}
	return 0;
}

#ifndef OS_CPU_QI_HOST_TEST
static bool qi_check_task_vendor_slab_size(void)
{
#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
	struct task_struct *self = current;
	struct folio *folio;
	struct slab *slab;
	unsigned int obj_sz;
	size_t required = sizeof(struct task_struct) + XR_TASK_VENDOR_QI_END;

	if (!self || self == &init_task)
		return true;
	if (is_vmalloc_addr(self)) {
		pr_err("qi: current task_struct is vmalloc-backed (Fail-Closed)\n");
		return false;
	}
	folio = virt_to_folio(self);
	if (!folio || !folio_test_slab(folio)) {
		pr_err("qi: current task_struct is not slab-backed (Fail-Closed)\n");
		return false;
	}
	slab = folio_slab(folio);
	if (!slab || !slab->slab_cache) {
		pr_err("qi: null slab_cache on current task_struct\n");
		return false;
	}
	obj_sz = kmem_cache_size(slab->slab_cache);
	if (!qi_vendor_data_size_ok(obj_sz)) {
		pr_err("qi: task_struct slab too small: %u < %zu (Fail-Closed)\n",
		       obj_sz, required);
		return false;
	}
#endif
	return true;
}

static int __init qi_init(void)
{
	int ret;

	if (!qi_check_task_vendor_slab_size())
		return -EINVAL;

	/* Register hooks & ioctls BEFORE publishing sysfs inherit_enable. */
	ret = qi_register_all_impl();
	if (ret < 0)
		return ret;

	g_qi_kobj = kobject_create_and_add("qos_inherit", kernel_kobj);
	if (!g_qi_kobj) {
		ret = -ENOMEM;
		goto err_unreg_all;
	}

	ret = sysfs_create_group(g_qi_kobj, &g_qi_attr_group);
	if (ret) {
		kobject_put(g_qi_kobj);
		g_qi_kobj = NULL;
		goto err_unreg_all;
	}

	return 0;

err_unreg_all:
	qi_unregister_partial(ARRAY_SIZE(g_qi_regs), ARRAY_SIZE(g_qi_fbts));
	return ret;
}
module_init(qi_init);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("MI QOS inherit Driver");
MODULE_AUTHOR("Hi-Jiajun <Hi-Jiajun@users.noreply.github.com>");
#endif /* !OS_CPU_QI_HOST_TEST */
