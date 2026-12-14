/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room OS-CPU QoS Inherit ABI header for XRING O1
 * (OS4.0.5.0 / Linux 6.18.32-4k).
 *
 * Self-contained inside xring-modules/drivers/cpu_sched/qis/qi/ so shared
 * repository headers remain untouched.
 */
#ifndef _OS_CPU_QI_H_
#define _OS_CPU_QI_H_

#ifndef OS_CPU_QI_HOST_TEST
#include <linux/atomic.h>
#include <linux/compiler.h>
#include <linux/cred.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/futex.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/osq_lock.h>
#include <linux/percpu-rwsem.h>
#include <linux/pid.h>
#include <linux/rcupdate.h>
#include <linux/rcuwait.h>
#include <linux/refcount.h>
#include <linux/rtmutex.h>
#include <linux/rwsem.h>
#include <linux/sched.h>
#include <linux/sched/clock.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/stddef.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/uidgid.h>
#include <linux/version.h>
#include <linux/wait.h>
#include <uapi/linux/android/binder.h>
#include <uapi/linux/futex.h>
#include <uapi/linux/sched.h>
#endif /* !OS_CPU_QI_HOST_TEST */

/* Byte offsets inside android_task_vendor_data(p), shared with walt/qs. */
#define XR_TASK_VD_BINDER_FROM_PID	0x1c8U
#define XR_TASK_VD_FUTEX_VAL		0x1ccU
#define XR_TASK_VD_DEP_LOCK		0x1d0U
#define XR_TASK_VD_DEP_PID		0x1d8U
#define XR_TASK_VD_BLOCKED		0x1dcU
#define XR_TASK_VD_DEP_TYPE		0x1ddU
#define XR_TASK_VD_DEP_INITED		0x1deU
#define XR_TASK_VD_ITER_DEPTH		0x1dfU
#define XR_TASK_VD_ITER_PTRS		0x1e0U
#define XR_TASK_VD_DEP_SPIN		0x1f8U
#define XR_TASK_VD_QI_PTR		0x200U
#define XR_TASK_VENDOR_QI_END		0x208U

#define QI_ITER_MAX_DEPTH		3U
#define QI_ITER_REC_LIMIT		2U

#define QI_BLOCKED_MUTEX_BIT		BIT(0)
#define QI_BLOCKED_RWSEM_HANDOFF_BIT	BIT(1)

#define QI_QOS_NUM			11U
#define QI_QOS_LVL_MASK			0x0fU
#define QI_QOS_SCHED_OPT		0x10U
#define QI_QOS_VIP_OPT			0x20U
#define QI_QOS_OPT_MASK			0x30U
#define QI_QOS_CRIT_THRESH		5U
#define QI_DEFAULT_PRIO			120
#define QI_INHERIT_TIMEOUT_JIFFIES	500UL

#define QI_ENABLE_MAX_VAL		0x4000ULL
#define QI_SYSTEM_UID			1000U
#define QI_INVALID_UID			((u32)-1)

#define QI_MUTEX_QOS_SPIN_DEFAULT_NS	100000U
#define QI_MUTEX_NORM_SPIN_DEFAULT_NS	60000U
#define QI_MUTEX_WAIT_SPIN_MAX_CNT	999L

#define QI_RWSEM_WRITER_LOCKED		(1UL << 0)
#define QI_RWSEM_FLAG_WAITERS		(1UL << 1)
#define QI_RWSEM_FLAG_HANDOFF		(1UL << 2)
#define QI_RWSEM_READER_BIAS		(1UL << 8)
#define QI_RWSEM_READER_OWNED		(1UL << 0)
#define QI_RWSEM_NONSPINNABLE		(1UL << 1)
#define QI_RWSEM_OWNER_FLAGS_MASK	(QI_RWSEM_READER_OWNED | QI_RWSEM_NONSPINNABLE)
#define QI_RWSEM_READER_MAX		10U

#define QI_RCU_WAIT_MAX			10U

#define QI_WQ_FLAG_READER		0x04U

#define QI_RSPIN_OWNER_NULL		1
#define QI_RSPIN_OWNER_WRITER		2
#define QI_RSPIN_OWNER_READER		4
#define QI_RSPIN_OWNER_STOP		8

/* perf-actuator ioctl command codes (OS4.0.5.0 ABI). */
#define QI_CMD_SET_QOS			0x40087807U
#define QI_CMD_GET_QOS_BY_PID		0xc0087808U
#define QI_CMD_GET_QOS_BY_TID		0xc0087809U
#define QI_CMD_QOS_EVENT		0x400c780aU
#define QI_CMD_SET_ASYNC_BINDER		0x4008780bU

#define QI_GPU_EVENT_BLOCKED		0U
#define QI_GPU_EVENT_UNBLOCKED		1U

#define QI_BINDER_BUF_ASYNC_BIT		(1U << 3)
#define QI_BINDER_TX_IS_ASYNC_BIT	(1U << 0)
#define QI_BINDER_TX_IS_REPLY_BIT	(1U << 1)

/* Feature bit indices passed to is_qi_feat_enabled() (exact OS4.0.5.0 map). */
enum qi_feat_bit {
	QI_FEAT_ENABLE = 0,
	QI_FEAT_BINDER = 1,
	QI_FEAT_MUTEX_JUMP = 2,
	QI_FEAT_MUTEX_INHERIT = 3,
	QI_FEAT_RWSEM_JUMP = 4,
	QI_FEAT_RWSEM_INHERIT = 5,
	QI_FEAT_PERCPU_RWSEM_JUMP = 6,
	QI_FEAT_PERCPU_RWSEM = 7,
	QI_FEAT_FUTEX = 8,
	QI_FEAT_FUSE = 9,
	QI_FEAT_RCU = 10,
	QI_FEAT_ITER = 11,
	QI_FEAT_STATS = 12,
	QI_FEAT_LOCK_OPT = 13,
};

enum qi_type {
	QOS_BINDER = 0,
	QOS_MUTEX = 1,
	QOS_RWSEM = 2,
	QOS_PERCPU_RWSEM = 3,
	QOS_FUTEX = 4,
	QOS_FUSE = 5,
	QOS_RCU = 6,
	QOS_TYPE_NUM = 7,
};

enum qievent_notif_type {
	QIEVENT_QOS_SET = 1,
	QIEVENT_QOS_RESET = 2,
	QIEVENT_QOS_UNSET = 3,
	QIEVENT_QOS_INHERIT = 4,
	QIEVENT_QOS_UNINHERIT = 5,
	QIEVENT_QOS_CORRECT = 6,
	QIEVENT_TASK_EXIT = 7,
	QIEVENT_GPU_BLOCKED = 8,
};

union qos_union {
	u32 qos;
	struct {
		u32 qos_lvl : 4;
		u32 sched_opt : 1;
		u32 vip_opt : 1;
		u32 reserved : 26;
	} bits;
};

struct qi_struct {
	spinlock_t lock;			/* +0x00 */
	atomic_t flag;				/* +0x04 */
	atomic_t static_qos;			/* +0x08 */
	atomic_t dyn_qos;			/* +0x0c */
	atomic_t proc_static_qos;		/* +0x10 */
	u32 futex_val;				/* +0x14 */
	unsigned long timeout;			/* +0x18 */
	struct list_head inherit[QOS_TYPE_NUM];	/* +0x20 */
	u64 opt_spin_start_time;		/* +0x90 */
	int static_prio;			/* +0x98 */
	int static_vip_prio;			/* +0x9c */
	int dyn_prio;				/* +0xa0 */
	int dyn_vip_prio;			/* +0xa4 */
	bool gpu_blocked;			/* +0xa8 */
	bool async_binder;			/* +0xa9 */
};

struct inherit_node {
	struct list_head list;			/* +0x00 */
	void *lock_or_binder;			/* +0x10 */
	int prio;				/* +0x18 */
	union qos_union qos;			/* +0x1c */
};

struct qievent_struct {
	struct task_struct *from;		/* +0x00 */
	struct task_struct *to;			/* +0x08 */
	int prio;				/* +0x10 */
	int vip_prio;				/* +0x14 */
	union qos_union from_qos;		/* +0x18 */
	union qos_union to_qos;			/* +0x1c */
	u32 gpu_event;				/* +0x20 */
	u32 pad;				/* +0x24 */
};

struct gpu_blocked_info {
	pid_t pid;				/* +0x00 */
	u64 blocked_ns;				/* +0x08 */
};

struct gpu_blocked_node {
	struct list_head list;			/* +0x00 */
	pid_t pid;				/* +0x10 */
	ktime_t start_time;			/* +0x18 */
	u32 extra;				/* +0x20 */
};

struct task_conf_t {
	u32 qos;				/* +0x00 */
	pid_t pid;				/* +0x04 */
};

struct qos_event_t {
	pid_t pid;				/* +0x00 */
	u32 event;				/* +0x04 */
	u32 extra;				/* +0x08 */
};

struct rwsem_reader_info {
	spinlock_t lock;				/* +0x00 */
	u32 count;					/* +0x04 */
	struct task_struct *waiter_task;		/* +0x08 */
	struct task_struct *readers[QI_RWSEM_READER_MAX]; /* +0x10 */
};

/*
 * Window inside android_task_vendor_data(p) starting at +0x1c8 (64 bytes,
 * ending at +0x208 immediately before os_cpu_qs's qs_struct).
 */
struct qi_task_vd {
	pid_t binder_from_pid;			/* +0x1c8 (rel +0x00) */
	u32 futex_val;				/* +0x1cc (rel +0x04) */
	void *dep_lock;				/* +0x1d0 (rel +0x08) */
	pid_t dep_pid;				/* +0x1d8 (rel +0x10) */
	u8 blocked;				/* +0x1dc (rel +0x14) */
	u8 dep_type;				/* +0x1dd (rel +0x15) */
	u8 dep_inited;				/* +0x1de (rel +0x16) */
	u8 iter_depth;				/* +0x1df (rel +0x17) */
	void *iter_ptrs[QI_ITER_MAX_DEPTH];	/* +0x1e0 (rel +0x18) */
	spinlock_t dep_lock_spin;		/* +0x1f8 (rel +0x30) */
	struct qi_struct *qi;			/* +0x200 (rel +0x38) */
};

/* Private kernel struct mirrors aligned strictly to Linux 6.18.32 vmlinux DWARF. */
enum qi_rwsem_waiter_type {
	QI_RWSEM_WAITING_FOR_WRITE = 0,
	QI_RWSEM_WAITING_FOR_READ = 1,
};

struct qi_rwsem_waiter_view {
	struct list_head list;			/* +0x00 */
	struct task_struct *task;		/* +0x10 */
	enum qi_rwsem_waiter_type type;		/* +0x18 */
	unsigned long timeout;			/* +0x20 */
	bool handoff_set;			/* +0x28 */
	bool donor_wakeup;			/* +0x29 */
};

/* Compile-time ABI assertions for all self-contained structures. */
_Static_assert(sizeof(union qos_union) == 4, "qos_union size mismatch");
_Static_assert(sizeof(struct qi_struct) == 0xb0, "qi_struct size mismatch");
_Static_assert(offsetof(struct qi_struct, flag) == 0x04, "qi.flag mismatch");
_Static_assert(offsetof(struct qi_struct, static_qos) == 0x08, "qi.static_qos mismatch");
_Static_assert(offsetof(struct qi_struct, dyn_qos) == 0x0c, "qi.dyn_qos mismatch");
_Static_assert(offsetof(struct qi_struct, proc_static_qos) == 0x10, "qi.proc_static_qos mismatch");
_Static_assert(offsetof(struct qi_struct, futex_val) == 0x14, "qi.futex_val mismatch");
_Static_assert(offsetof(struct qi_struct, timeout) == 0x18, "qi.timeout mismatch");
_Static_assert(offsetof(struct qi_struct, inherit) == 0x20, "qi.inherit mismatch");
_Static_assert(offsetof(struct qi_struct, opt_spin_start_time) == 0x90, "qi.opt_spin mismatch");
_Static_assert(offsetof(struct qi_struct, static_prio) == 0x98, "qi.static_prio mismatch");
_Static_assert(offsetof(struct qi_struct, static_vip_prio) == 0x9c, "qi.static_vip_prio mismatch");
_Static_assert(offsetof(struct qi_struct, dyn_prio) == 0xa0, "qi.dyn_prio mismatch");
_Static_assert(offsetof(struct qi_struct, dyn_vip_prio) == 0xa4, "qi.dyn_vip_prio mismatch");
_Static_assert(offsetof(struct qi_struct, gpu_blocked) == 0xa8, "qi.gpu_blocked mismatch");
_Static_assert(offsetof(struct qi_struct, async_binder) == 0xa9, "qi.async_binder mismatch");
_Static_assert(sizeof(struct inherit_node) == 0x20, "inherit_node size mismatch");
_Static_assert(offsetof(struct inherit_node, lock_or_binder) == 0x10, "inherit_node.lock mismatch");
_Static_assert(offsetof(struct inherit_node, prio) == 0x18, "inherit_node.prio mismatch");
_Static_assert(offsetof(struct inherit_node, qos) == 0x1c, "inherit_node.qos mismatch");
_Static_assert(sizeof(struct qievent_struct) == 0x28, "qievent_struct size mismatch");
_Static_assert(offsetof(struct qievent_struct, to) == 0x08, "qievent.to mismatch");
_Static_assert(offsetof(struct qievent_struct, prio) == 0x10, "qievent.prio mismatch");
_Static_assert(offsetof(struct qievent_struct, vip_prio) == 0x14, "qievent.vip_prio mismatch");
_Static_assert(offsetof(struct qievent_struct, from_qos) == 0x18, "qievent.from_qos mismatch");
_Static_assert(offsetof(struct qievent_struct, to_qos) == 0x1c, "qievent.to_qos mismatch");
_Static_assert(offsetof(struct qievent_struct, gpu_event) == 0x20, "qievent.gpu_event mismatch");
_Static_assert(sizeof(struct gpu_blocked_info) == 0x10, "gpu_blocked_info size mismatch");
_Static_assert(offsetof(struct gpu_blocked_info, pid) == 0x00, "gpu_blocked_info.pid mismatch");
_Static_assert(offsetof(struct gpu_blocked_info, blocked_ns) == 0x08, "gpu_blocked_info.blocked_ns mismatch");
_Static_assert(sizeof(struct gpu_blocked_node) == 0x28, "gpu_blocked_node size mismatch");
_Static_assert(offsetof(struct gpu_blocked_node, pid) == 0x10, "gpu_blocked_node.pid mismatch");
_Static_assert(offsetof(struct gpu_blocked_node, start_time) == 0x18, "gpu_blocked_node.start_time mismatch");
_Static_assert(sizeof(struct task_conf_t) == 0x08, "task_conf_t size mismatch");
_Static_assert(sizeof(struct qos_event_t) == 0x0c, "qos_event_t size mismatch");
_Static_assert(sizeof(struct rwsem_reader_info) == 0x60, "rwsem_reader_info size mismatch");
_Static_assert(offsetof(struct rwsem_reader_info, readers) == 0x10, "rwsem_reader_info.readers mismatch");
_Static_assert(sizeof(struct qi_rwsem_waiter_view) == 0x30, "rwsem_waiter_view size mismatch");
_Static_assert(offsetof(struct qi_rwsem_waiter_view, task) == 0x10, "rwsem_waiter.task mismatch");
_Static_assert(offsetof(struct qi_rwsem_waiter_view, type) == 0x18, "rwsem_waiter.type mismatch");
_Static_assert(offsetof(struct qi_rwsem_waiter_view, handoff_set) == 0x28, "rwsem_waiter.handoff_set mismatch");

#ifndef OS_CPU_QI_HOST_TEST
_Static_assert(sizeof(struct qi_task_vd) == 0x40, "qi_task_vd size mismatch");
_Static_assert(XR_TASK_VD_BINDER_FROM_PID + offsetof(struct qi_task_vd, dep_lock) == XR_TASK_VD_DEP_LOCK,
	       "qi_task_vd.dep_lock offset mismatch");
_Static_assert(XR_TASK_VD_BINDER_FROM_PID + offsetof(struct qi_task_vd, dep_lock_spin) == XR_TASK_VD_DEP_SPIN,
	       "qi_task_vd.dep_lock_spin offset mismatch");
_Static_assert(XR_TASK_VD_BINDER_FROM_PID + offsetof(struct qi_task_vd, qi) == XR_TASK_VD_QI_PTR,
	       "qi_task_vd.qi offset mismatch");
_Static_assert(XR_TASK_VD_BINDER_FROM_PID + sizeof(struct qi_task_vd) == XR_TASK_VENDOR_QI_END,
	       "qi_task_vd end mismatch");
#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
_Static_assert(sizeof(vendor_data_pad) >= XR_TASK_VENDOR_QI_END,
	       "vendor_data_pad smaller than XR_TASK_VENDOR_QI_END");
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 67) && \
    LINUX_VERSION_CODE < KERNEL_VERSION(6, 19, 0)
_Static_assert(sizeof(struct task_struct) == 0x12c0,
	       "struct task_struct size must match Linux 6.18.67 KMI-6 ABI (0x12c0)");
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0) && \
    LINUX_VERSION_CODE < KERNEL_VERSION(6, 18, 67)
_Static_assert(sizeof(struct task_struct) == 0x1280,
	       "struct task_struct size must match Linux 6.18 OS4 ABI (0x1280)");
#endif
#endif
_Static_assert(offsetof(struct mutex, android_oem_data1) == 0x20,
	       "mutex.android_oem_data1 offset mismatch");
_Static_assert(offsetof(struct rw_semaphore, count) == 0x00,
	       "rw_semaphore.count offset mismatch");
_Static_assert(offsetof(struct rw_semaphore, owner) == 0x08,
	       "rw_semaphore.owner offset mismatch");
_Static_assert(offsetof(struct rw_semaphore, osq) == 0x10,
	       "rw_semaphore.osq offset mismatch");
_Static_assert(offsetof(struct rw_semaphore, wait_lock) == 0x14,
	       "rw_semaphore.wait_lock offset mismatch");
_Static_assert(offsetof(struct rw_semaphore, wait_list) == 0x18,
	       "rw_semaphore.wait_list offset mismatch");
_Static_assert(offsetof(struct rw_semaphore, android_vendor_data1) == 0x28,
	       "rw_semaphore.android_vendor_data1 offset mismatch");
_Static_assert(offsetof(struct rw_semaphore, android_oem_data1) == 0x30,
	       "rw_semaphore.android_oem_data1 offset mismatch");
_Static_assert(offsetof(struct percpu_rw_semaphore, writer) == 0x38,
	       "percpu_rw_semaphore.writer offset mismatch");
_Static_assert(offsetof(struct percpu_rw_semaphore, waiters) == 0x40,
	       "percpu_rw_semaphore.waiters offset mismatch");
_Static_assert(offsetof(struct percpu_rw_semaphore, block) == 0x58,
	       "percpu_rw_semaphore.block offset mismatch");
_Static_assert(offsetof(struct percpu_rw_semaphore, android_oem_data1) == 0x60,
	       "percpu_rw_semaphore.android_oem_data1 offset mismatch");
_Static_assert(offsetof(struct wait_queue_entry, private) == 0x08,
	       "wait_queue_entry.private offset mismatch");
_Static_assert(offsetof(struct wait_queue_entry, entry) == 0x18,
	       "wait_queue_entry.entry offset mismatch");
#endif /* !OS_CPU_QI_HOST_TEST */

/* Byte-level runtime bounds guard for task_struct slab allocation. */
static inline bool qi_vendor_data_size_ok(size_t task_slab_obj_size)
{
	return task_slab_obj_size >=
	       sizeof(struct task_struct) + XR_TASK_VENDOR_QI_END;
}

#ifndef OS_CPU_QI_HOST_TEST
static inline void *xr_task_vendor_data(struct task_struct *p)
{
	if (!p)
		return NULL;
#ifdef CONFIG_GKI_DYNAMIC_TASK_STRUCT_SIZE
	return android_task_vendor_data(p);
#else
	return NULL;
#endif
}

static inline struct qi_task_vd *task_to_qi_vd(struct task_struct *p)
{
	void *vd = xr_task_vendor_data(p);

	if (!vd)
		return NULL;
	return (struct qi_task_vd *)((char *)vd + XR_TASK_VD_BINDER_FROM_PID);
}

static inline bool qi_try_get_task(struct task_struct *t)
{
	if (!t || IS_ERR(t))
		return false;
	return refcount_inc_not_zero(&t->usage);
}

static inline void qi_put_task(struct task_struct *t)
{
	if (t && !IS_ERR(t))
		put_task_struct(t);
}
#endif /* !OS_CPU_QI_HOST_TEST */

/* Helper macros for iteration cycle detection stored on current's vd. */
static inline void qi_iter_ptrs_start(void *ptr)
{
	struct qi_task_vd *vd = task_to_qi_vd(current);

	if (!vd)
		return;
	vd->iter_ptrs[0] = ptr;
	vd->iter_ptrs[1] = NULL;
	vd->iter_ptrs[2] = NULL;
	vd->iter_depth = 1;
}

static inline void qi_iter_ptrs_push(void *ptr)
{
	struct qi_task_vd *vd = task_to_qi_vd(current);

	if (!vd)
		return;
	if (vd->iter_depth < QI_ITER_MAX_DEPTH) {
		vd->iter_ptrs[vd->iter_depth] = ptr;
		vd->iter_depth++;
	}
}

static inline void qi_iter_ptrs_end(void)
{
	struct qi_task_vd *vd = task_to_qi_vd(current);

	if (!vd)
		return;
	vd->iter_depth = 0;
	vd->iter_ptrs[0] = NULL;
	vd->iter_ptrs[1] = NULL;
	vd->iter_ptrs[2] = NULL;
}

static inline bool qi_iter_ptrs_seen_or_full(void *ptr)
{
	struct qi_task_vd *vd = task_to_qi_vd(current);
	u8 depth;

	if (!vd)
		return false;
	depth = vd->iter_depth;
	if (depth > QI_ITER_REC_LIMIT)
		return true;
	if (depth >= 1 && vd->iter_ptrs[0] == ptr)
		return true;
	if (depth >= 2 && vd->iter_ptrs[1] == ptr)
		return true;
	return false;
}

static inline void qi_set_task_dep(struct task_struct *task, void *dep_lock,
				   u8 dep_type, pid_t dep_pid)
{
	struct qi_task_vd *vd = task_to_qi_vd(task);
	unsigned long flags;

	if (!vd || READ_ONCE(vd->dep_inited) != 1)
		return;
	spin_lock_irqsave(&vd->dep_lock_spin, flags);
	WRITE_ONCE(vd->dep_lock, dep_lock);
	WRITE_ONCE(vd->dep_type, dep_type);
	WRITE_ONCE(vd->dep_pid, dep_pid);
	spin_unlock_irqrestore(&vd->dep_lock_spin, flags);
}

static inline void qi_clear_task_dep(struct task_struct *task)
{
	struct qi_task_vd *vd = task_to_qi_vd(task);
	unsigned long flags;

	if (!vd || READ_ONCE(vd->dep_inited) != 1)
		return;
	spin_lock_irqsave(&vd->dep_lock_spin, flags);
	WRITE_ONCE(vd->dep_type, QOS_TYPE_NUM);
	WRITE_ONCE(vd->dep_lock, NULL);
	WRITE_ONCE(vd->dep_pid, -1);
	spin_unlock_irqrestore(&vd->dep_lock_spin, flags);
}

static inline void qi_clear_task_dep_match(struct task_struct *task,
					   void *expected_lock,
					   u8 expected_type)
{
	struct qi_task_vd *vd = task_to_qi_vd(task);
	unsigned long flags;

	if (!vd || READ_ONCE(vd->dep_inited) != 1)
		return;
	spin_lock_irqsave(&vd->dep_lock_spin, flags);
	if (vd->dep_lock == expected_lock && vd->dep_type == expected_type) {
		WRITE_ONCE(vd->dep_type, QOS_TYPE_NUM);
		WRITE_ONCE(vd->dep_lock, NULL);
		WRITE_ONCE(vd->dep_pid, -1);
	}
	spin_unlock_irqrestore(&vd->dep_lock_spin, flags);
}

static inline u32 qi_merge_qos(u32 a, u32 b)
{
	u32 la = a & QI_QOS_LVL_MASK;
	u32 lb = b & QI_QOS_LVL_MASK;
	u32 oa = a & QI_QOS_OPT_MASK;
	u32 ob = b & QI_QOS_OPT_MASK;

	if (la < lb)
		return b | oa;
	return a | ob;
}

/* Cross-module imports (perf-actuator, os_cpu_vip_sched). */
int register_xr_fbt(unsigned int cmd, int (*func)(void __user *uarg));
int unregister_xr_fbt(unsigned int cmd);
int get_vip_prio(struct task_struct *task);

/* 13 EXPORT_SYMBOL_GPL exports (exact OS4.0.5.0 signatures & KCFI). */
int register_qievent_notifier(struct notifier_block *nb);
int unregister_qievent_notifier(struct notifier_block *nb);
void update_static_prio(struct task_struct *task, int prio, int vip_prio);
u32 get_static_qos_lvl(struct task_struct *task);
int get_task_prio(struct task_struct *task);
u32 get_qos_lvl(struct task_struct *task);
bool is_qos_task(struct task_struct *task);
u32 get_task_qos_lvl(struct task_struct *task);
int get_proc_static_qos_lvl(struct task_struct *task);
int kern_qi_set_qos(struct task_struct *task, u32 qos_value);
bool qi_is_gpu_blocked_task(struct task_struct *task);
pid_t qi_gpu_blocked_longest(void);
int qi_acquire_gpu_blockeds(struct gpu_blocked_info *array, u32 len);


/* Internal shared functions across os_cpu_qi translation units. */
extern unsigned int sysctl_mutex_qos_opt_spin_time_ns;
extern unsigned int sysctl_mutex_normal_opt_spin_time_ns;

int call_qievent_notifiers(unsigned long val, void *v);
bool is_qi_feat_enabled(enum qi_feat_bit feat);
bool qi_cred_valid(struct task_struct *task);
u32 get_dyn_qos_lvl(struct task_struct *task);
u32 get_task_qos(struct task_struct *task);
bool is_qos_rt_task(struct task_struct *task);

struct qi_struct *get_task_qi(struct task_struct *task);
struct qi_struct *get_alloc_task_qi(struct task_struct *task);
int do_qos_inherit(struct task_struct *from, struct task_struct *to,
		   void *lock_or_binder, u8 type);
int undo_qos_inherit(struct task_struct *task, struct qi_struct *qi,
		     void *lock_or_binder, u8 type);
void iter_qos_inherit(struct task_struct *task, void *lock_or_binder);

void iter_binder_qos_inherit(struct task_struct *task, void *lock_or_binder);
void iter_mutex_qos_inherit(struct task_struct *task, void *lock_or_binder);
void iter_rwsem_qos_inherit(struct task_struct *task, void *lock_or_binder);
void iter_percpu_rwsem_qos_inherit(struct task_struct *task, void *lock_or_binder);
void iter_futex_qos_inherit(struct task_struct *task, void *lock_or_binder);
void iter_fuse_qos_inherit(struct task_struct *task, void *lock_or_binder);

void qi_stats_remove_pid(pid_t pid);

int qi_vh_comm_register(void);
void qi_vh_comm_unregister(void);
int qi_vh_binder_register(void);
void qi_vh_binder_unregister(void);
int qi_vh_mutex_register(void);
void qi_vh_mutex_unregister(void);
int qi_vh_rwsem_register(void);
void qi_vh_rwsem_unregister(void);
int qi_vh_percpu_rwsem_register(void);
void qi_vh_percpu_rwsem_unregister(void);
int qi_vh_futex_register(void);
void qi_vh_futex_unregister(void);
int qi_vh_fuse_register(void);
void qi_vh_fuse_unregister(void);
int qi_vh_rcu_register(void);
void qi_vh_rcu_unregister(void);
int qi_stats_register(void);
void qi_stats_unregister(void);
int qi_sysctl_register(void);
void qi_sysctl_unregister(void);

#ifdef OS_CPU_QI_HOST_TEST
#ifndef XRING_VH_REGISTER
#define XRING_VH_REGISTER(hook, probe, data) \
	register_trace_##hook((probe), (data))
#endif
#ifndef XRING_VH_UNREGISTER
#define XRING_VH_UNREGISTER(hook, probe, data) \
	unregister_trace_##hook((probe), (data))
#endif
void qi_stats_drain_all(void);
void qi_rcu_drain_all(void);
#endif

#endif /* _OS_CPU_QI_H_ */
