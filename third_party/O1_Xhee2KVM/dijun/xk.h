/* SPDX-License-Identifier: GPL-2.0 */
/*
 * xhee2kvm (dijun minimal safe port): internal definitions.
 *
 * Based on O1_Xhee2KVM v0.16 (c3e68fb, author ennea, GPL-2.0) with compile-time
 * cropping of SoC timer takeover, host GICD mending, DFX hyplog overlap,
 * udmabuf global mutation, VMA THP/mlock mutation, host Perf/AMU/PMU access,
 * and P0 lifecycle / concurrency hardening.
 */
#ifndef _XK_H
#define _XK_H

#include <linux/atomic.h>
#include <linux/eventfd.h>
#include <linux/kref.h>
#include <linux/kvm.h>
#include <linux/list.h>
#include <linux/math64.h>
#include <linux/mm_types.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <clocksource/arm_arch_timer.h>
#include <asm/ptrace.h>
#include <asm/sysreg.h>

#include "dijun_compat.h"
#include "xk_lifecycle_core.h"
#include "xhee_abi.h"
#include "fdt.h"

#define XK_TAG			"[Ennea-xkvm] "
#define xk_info(fmt, ...)	pr_info(XK_TAG fmt, ##__VA_ARGS__)
#define xk_warn(fmt, ...)	pr_warn(XK_TAG fmt, ##__VA_ARGS__)
#define xk_err(fmt, ...)	pr_err(XK_TAG fmt, ##__VA_ARGS__)
#define xk_dbg(lvl, fmt, ...)						\
	do {								\
		if (xk_debug >= (lvl))					\
			pr_info(XK_TAG fmt, ##__VA_ARGS__);		\
	} while (0)

#define XK_MAX_VCPUS		XHEE_MAX_VCPUS
#define XK_MAX_SLOTS		32
#define XK_MAX_GSI		224
#define XK_MAX_RANGES		256
#define XK_NR_CORE_REGS		41

#define XK_STUB_ORDER		2
#define XK_STUB_PAGES		(1UL << XK_STUB_ORDER)
#define XK_STUB_SIZE		(XK_STUB_PAGES << PAGE_SHIFT)
#define XK_STUB_REGS_OFF	0x800
#define XK_STUB_FDT_OFF		0x1000
#define XK_STUB_TABLE_OFF	0x2000
#define XK_STUB_TABLE_MAX	((XK_STUB_SIZE - XK_STUB_TABLE_OFF) / 16 - 1)

#define XK_VTIMER_INTID		27
#define XK_PTIMER_INTID		30
#define XK_TIMER_CTL_ENABLE	BIT(0)
#define XK_TIMER_CTL_IMASK	BIT(1)
#define XK_TIMER_CTL_ISTATUS	BIT(2)

#define XK_GIC_IDLE_PRIORITY	0xffU

struct xk_vm;
struct seq_file;

struct xk_gtimer {
	u64 ctl;
	u64 cval;
	bool injected;
	u64 injected_cval;
	u64 queued_at;
	u64 retry_at;
	u64 backoff;
	unsigned int retries;
	u64 held;
};

struct xk_memslot {
	bool used;
	u32 id;
	u32 flags;
	u64 gpa;
	u64 size;
	u64 hva;
	struct page **pages;
	unsigned long npages;
};

struct xk_irqfd {
	struct list_head node;
	struct xk_vm *vm;
	u32 gsi;
	struct eventfd_ctx *trigger;
	struct eventfd_ctx *resample;
	wait_queue_entry_t wait;
	poll_table pt;
	struct work_struct shutdown;
	struct delayed_work resample_work;
	unsigned int backoff_ms;
	u64 seen_activity;
	enum xk_irqfd_state state;
};

struct xk_ioeventfd {
	struct list_head node;
	u64 addr;
	u32 len;
	bool datamatch;
	u64 data;
	struct eventfd_ctx *evt;
};

struct xk_vcpu {
	struct xk_vm *vm;
	int id;
	struct mutex mutex;

	struct kvm_run *run;
	struct page *run_page;
	struct xhee_run *xrun;
	struct page *xrun_page;
	bool xrun_handed_to_xhee;
	bool xrun_quarantined;

	union {
		u64 core[XK_NR_CORE_REGS];
		struct {
			u64 gpr[31];
			u64 sp;
			u64 pc;
			u64 pstate;
			u64 sp_el1;
			u64 elr_el1;
			u64 spsr[5];
		};
	};

	bool inited;
	bool power_off;
	bool psci_on;
	bool started;
	bool mmio_read_pending;
	u32 mmio_len;
	wait_queue_head_t wq;

	struct xk_gtimer vtimer;
	struct xk_gtimer ptimer;
	u64 mdscr;
	u8 *sve_preds;

	atomic_t active_cpu;		/* physical CPU currently running inside XHEE, or -1 */
	int home_cpu;
	struct task_struct *home_task;
	u32 kind;
	struct cpumask placed;
	struct cpumask orig_cpus;
	bool orig_cpus_saved;
	bool placed_free;

	atomic_t irq_gen;
	u64 soon;
	u64 leash;
	u64 trip_end;
	u64 trip_left;
	bool trip_kicked;
	bool trip_timed;

	struct user_fpsimd_state kfp;

	u64 stat_runs;
	u64 stat_mmio;
	u64 stat_ioevent;
	u64 stat_intr;
	u64 stat_vtimer;
	u64 stat_ptimer;
	u64 stat_timer_retry;
	u64 stat_rpr_anomalies;
};

struct xk_vm {
	struct kref kref;
	struct list_head node;
	struct mutex lock;
	struct mutex irqfd_lock;	/* serializes irqfd assign/deassign */
	struct mm_struct *mm;
	pid_t owner;

	int xhee_id;
	int quarantined_xhee_id;
	bool realized;
	bool failed;
	bool dead;
	bool destroy_failed;
	long destroy_err;
	bool mem_handed_to_xhee;
	bool stub_handed_to_xhee;
	bool xrun_handed_to_xhee;
	u32 dead_event;

	struct xk_memslot slots[XK_MAX_SLOTS];
	struct xk_vcpu *vcpus[XK_MAX_VCPUS];
	unsigned int nr_vcpus;

	unsigned long ppi_unsettled_until;

	bool vgic_created;
	bool vgic_ready;
	u64 gicd_base;
	u64 gicr_base;
	u32 nr_irqs;

	spinlock_t irq_lock;		/* irqfds, irq_closing, pending_gsi, sgic */
	bool irq_closing;
	struct list_head irqfds;
	DECLARE_BITMAP(pending_gsi, XK_MAX_GSI);
	DECLARE_BITMAP(line_level, XK_MAX_GSI);
	int irq_target;
	u64 stat_irq_moved;

	spinlock_t ioevent_lock;	/* separate from irq_lock to prevent wqh.lock AB-BA */
	struct list_head ioeventfds;
	atomic64_t activity;

	struct page *stub;
	u64 stub_ipa;
	unsigned int guard_pages;
	u64 power_ipa;
	u64 xgicd_base;
	u64 xgicr_base;
	struct xk_sgic *sgic;
	bool payload_scanned;
	bool payload_linux;
	bool payload_power;
	u64 mem_pages;
	u64 mem_extents;
	u64 mem_block_pages;
	bool psci01;
};

/* main.c */
extern int xk_debug;
extern unsigned int xk_tick_us;
extern unsigned int xk_max_vcpus;
extern int xk_kick_cpu;
extern struct cpumask xk_guest_cpus;
extern struct cpumask xk_pool_cpus;
extern bool xk_guard;
extern bool xk_group1;
extern unsigned long long xk_stub_ipa;
extern unsigned int xk_guard_max_pages;
extern unsigned int xk_max_extents;
extern bool xk_psci_smc;
extern bool xk_dma_pool;
extern bool xk_pci_carve;
extern bool xk_wdt_off;
extern int xk_irq_vcpu;
extern int xk_psci01;
extern unsigned long long xk_power_ipa;
extern bool xk_poisoned;

long xk_hvc(unsigned long fid, unsigned long a1, unsigned long a2,
	    unsigned long a3, unsigned long a4, unsigned long *ret1);
void xk_poison(const char *why);
void xk_record_quarantine(int xhee_id, long err, u64 pages, bool pin_module);
void xk_vm_get(struct xk_vm *vm);
void xk_vm_put(struct xk_vm *vm);

/*
 * hyplog is compiled out in minimal-safe mode to prevent MEMREMAP_WB overlap
 * with the DFX reserved memory region (0x43502000). Without a log cursor,
 * conservatively report zero-register refusal so software sgic handles GICD.
 */
static inline void xk_hyplog_tail(const char *why) { (void)why; }
static inline bool xk_xhee_refuses_zero(void) { return true; }

/* mem.c */
extern unsigned long xk_dcache_line;
int xk_set_memory_region(struct xk_vm *vm,
			 const struct kvm_userspace_memory_region *mr);
int xk_mem_pin_all(struct xk_vm *vm);
void xk_mem_unpin_all(struct xk_vm *vm, bool make_dirty);
u64 xk_mem_quarantine_all(struct xk_vm *vm);
int xk_mem_program(struct xk_vm *vm);
void xk_mem_flush_all(struct xk_vm *vm);
void xk_flush_dcache(void *va, size_t len);
bool xk_gpa_in_ram(struct xk_vm *vm, u64 gpa, u64 len);
int xk_guest_read(struct xk_vm *vm, u64 gpa, void *buf, size_t len);
int xk_guest_write(struct xk_vm *vm, u64 gpa, const void *buf, size_t len);

/* boot.c */
int xk_vm_realize(struct xk_vm *vm);
void xk_vm_unrealize(struct xk_vm *vm);

/* vcpu.c */
int xk_create_vcpu(struct xk_vm *vm, unsigned long id);
void xk_vcpu_free(struct xk_vcpu *vcpu);
void xk_vcpu_kick(struct xk_vcpu *vcpu);
void xk_vm_kick_all(struct xk_vm *vm);

/* irq.c */
int xk_irqfd_init(void);
void xk_irqfd_exit(void);
int xk_create_device(struct xk_vm *vm, struct kvm_create_device *cd);
int xk_irq_line(struct xk_vm *vm, const struct kvm_irq_level *lvl);
int xk_irqfd(struct xk_vm *vm, const struct kvm_irqfd *args);
int xk_ioeventfd(struct xk_vm *vm, const struct kvm_ioeventfd *args);
bool xk_ioeventfd_signal(struct xk_vm *vm, u64 addr, u32 len, u64 data);
void xk_inject_gsi(struct xk_vm *vm, u32 gsi);
int xk_irq_target(struct xk_vm *vm);
void xk_irq_flush_pending(struct xk_vm *vm);
void xk_irq_release(struct xk_vm *vm);

/* sgic.c */
void xk_sgic_setup(struct xk_vm *vm, bool firmware);
bool xk_sgic_dist_only(const struct xk_vm *vm);
void xk_sgic_free(struct xk_vm *vm);
u64 xk_sgic_seed(const struct xk_vm *vm, u64 *own);
bool xk_sgic_access(struct xk_vcpu *vcpu);
bool xk_sgic_hold(struct xk_vm *vm, u32 gsi);
void xk_sgic_lowered(struct xk_vm *vm, u32 gsi);
bool xk_sgic_ppi_off(const struct xk_vcpu *vcpu, u32 intid);
void xk_sgic_show(struct seq_file *m, const struct xk_vm *vm);

/* timer.c */
struct xk_host_timer {
	u64 cntv_ctl;
	u64 cntv_cval;
	u64 cntp_ctl;
	u64 cntp_cval;
	u64 mdscr;
	u32 ppi;
};

static inline u64 xk_us_to_ticks(u64 us)
{
	return xk_mul_u64_u64_div_u64(us, arch_timer_get_cntfrq(), USEC_PER_SEC);
}

static inline u64 xk_ticks_to_ns(u64 ticks)
{
	return xk_mul_u64_u64_div_u64(ticks, NSEC_PER_SEC, arch_timer_get_cntfrq());
}

void xk_kick_cpu_async(int cpu);
int xk_timer_init(void);
void xk_timer_exit(void);
int xk_tick_get(void);
u64 xk_timer_idle_ticks(const struct xk_vcpu *vcpu, u64 now);
void xk_tick_put(void);
int xk_timer_enter(struct xk_vcpu *vcpu, struct xk_host_timer *ht);
void xk_timer_leave(struct xk_vcpu *vcpu, struct xk_host_timer *ht);
void xk_timer_check(struct xk_vcpu *vcpu);
void xk_timer_show(struct seq_file *m);

/* cpu.c */
DECLARE_PER_CPU(u32, xk_cpu_kind);
int xk_cpu_init(void);
int xk_cpu_recommended(void);
void xk_cpu_show(struct seq_file *m);
int xk_vcpu_place(struct xk_vcpu *vcpu, bool force);
void xk_vcpu_restore_affinity(struct xk_vcpu *vcpu);
void xk_vcpu_unhome(struct xk_vcpu *vcpu);

static inline void xk_vcpu_irq_queued(struct xk_vcpu *vcpu)
{
	atomic_inc(&vcpu->irq_gen);
}

/* stub.S */
extern const char xk_stub_begin[];
extern const char xk_stub_end[];

/* sve.S */
#define XK_SVE_PREDS_BYTES	(17 * 32)
void xk_sve_save_preds(void *buf);
void xk_sve_load_preds(const void *buf);

#endif /* _XK_H */
