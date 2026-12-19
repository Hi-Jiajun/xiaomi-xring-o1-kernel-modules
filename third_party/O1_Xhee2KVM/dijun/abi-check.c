// SPDX-License-Identifier: GPL-2.0
/*
 * xhee2kvm (dijun minimal safe port): compile-time ABI structure layout proof.
 *
 * Verified against per-KMI headers generated from target vmlinux BTF/DWARF so
 * struct task_struct / mm_struct / user_fpsimd_state layout drift fails at
 * build time instead of corrupting memory at runtime.
 */
#include <linux/arm-smccc.h>
#include <linux/cpumask.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/hrtimer.h>
#include <linux/ioport.h>
#include <linux/kref.h>
#include <linux/kvm.h>
#include <linux/list.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/mm_types.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/poll.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/smp.h>
#include <linux/spinlock.h>
#include <linux/stddef.h>
#include <linux/timer.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <asm/fpsimd.h>
#include <asm/processor.h>
#include <asm/ptrace.h>
#include <asm/thread_info.h>

#define XK_ABI_CHECK
#define XK_ABI_SIZE(type, size)						\
	static_assert(sizeof(type) == (size),				\
		      #type " has a different size on the target kernel")
#define XK_ABI_OFF(type, member, off)					\
	static_assert(offsetof(type, member) == (off),			\
		      #type "." #member " is at a different offset on the target kernel")

#include XK_ABI_HEADER
