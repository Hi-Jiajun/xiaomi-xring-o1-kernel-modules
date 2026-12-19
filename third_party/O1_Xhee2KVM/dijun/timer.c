// SPDX-License-Identifier: GPL-2.0
/*
 * xhee2kvm (dijun minimal safe port): software hrtimer guest preemption,
 * per-CPU generic timer & local PPI isolation, and exported async-IPI kicks.
 *
 * Compile-time cropped in minimal safe mode:
 *   - No hwtick / dw_timer0..3 probing or clock/reset/IRQ ownership
 *   - No GICR_CTLR.DPG1NS (stand_aside) mutation (zero gic_routing.c cross)
 *   - No debug hardware callbacks (aside_test / gap_test / call_test)
 *   - No AMUSERENR_EL0 or AMU counter access (ERRATUM_3821522 clean)
 *   - Replaces unexported kick_process() with serialized per-CPU
 *     smp_call_function_single_async() and kick_all_cpus_sync() with
 *     smp_call_function().
 */
#include <linux/cpuhotplug.h>
#include <linux/cpumask.h>
#include <linux/hrtimer.h>
#include <linux/io.h>
#include <linux/irqchip/arm-gic-v3.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/percpu.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/smp.h>
#include <linux/workqueue.h>
#include <clocksource/arm_arch_timer.h>
#include <asm/barrier.h>
#include <asm/cputype.h>
#include <asm/sysreg.h>

#include "xk.h"

#define XK_PPI_MASK		0xffff0000U
#define XK_TIMER_RETRIES	64
#define XK_TIMER_CTL_SW		(XK_TIMER_CTL_ENABLE | XK_TIMER_CTL_IMASK)
#define XK_TIMER_CTL_ALL	(XK_TIMER_CTL_SW | XK_TIMER_CTL_ISTATUS)
#define XK_LOST_SECS		2
#define XK_KICK_SLACK_US	5
#define XK_TRIP_MIN_US		20
#define XK_TIMER_APART_US	40

static void __iomem *xk_gicr_base;
static resource_size_t xk_gicr_size;
static u64 xk_gicr_stride;
static int xk_cpuhp_state = -1;

static DEFINE_PER_CPU(void __iomem *, xk_gicr_rd);
static DEFINE_PER_CPU(struct task_struct *, xk_guest_task);
static DEFINE_PER_CPU(unsigned long, xk_guest_since);
static DEFINE_PER_CPU(u64, xk_trip_end);
static DEFINE_PER_CPU(u64, xk_trips_put_off);

static struct cpumask xk_lost_cpus, xk_lost_told;

struct xk_ipi_kick {
	raw_spinlock_t lock;
	call_single_data_t csd;
};
static DEFINE_PER_CPU(struct xk_ipi_kick, xk_cpu_kick);

static struct hrtimer xk_kick_timer;
static DEFINE_PER_CPU(call_single_data_t, xk_poke_csd);
static atomic_t xk_kick_poked;
static DEFINE_RAW_SPINLOCK(xk_kick_lock);
static unsigned int xk_kick_users;
static bool xk_kick_running;
static bool xk_kick_dying;
static u64 xk_kick_grid;
static u64 xk_kick_slack;
static u64 xk_kick_min;
static atomic64_t xk_kick_next;
static atomic64_t xk_kick_sent, xk_kick_late, xk_kick_late_max, xk_kick_pokes;

static void xk_kick_ipi_noop(void *unused)
{
}

/*
 * Send a lightweight CALL_FUNCTION_SINGLE SGI to @cpu to force an immediate
 * XHEE_EXIT_INTR out of EL2. Uses strictly serialized per-target-CPU CSD
 * with exported smp_call_function_single_async(). Safe from IRQ-off context.
 */
void xk_kick_cpu_async(int cpu)
{
	struct xk_ipi_kick *k;
	unsigned long flags;

	if (cpu < 0 || cpu >= nr_cpu_ids || READ_ONCE(xk_kick_dying))
		return;

	k = per_cpu_ptr(&xk_cpu_kick, cpu);
	raw_spin_lock_irqsave(&k->lock, flags);
	if (cpu != smp_processor_id() && cpu_online(cpu) && !READ_ONCE(xk_kick_dying))
		(void)smp_call_function_single_async(cpu, &k->csd);
	raw_spin_unlock_irqrestore(&k->lock, flags);
}

static int xk_gicr_cpu_online(unsigned int cpu)
{
	u64 mpidr = read_cpuid_mpidr();
	u32 aff = MPIDR_AFFINITY_LEVEL(mpidr, 3) << 24 |
		  MPIDR_AFFINITY_LEVEL(mpidr, 2) << 16 |
		  MPIDR_AFFINITY_LEVEL(mpidr, 1) << 8 |
		  MPIDR_AFFINITY_LEVEL(mpidr, 0);
	resource_size_t off = 0;

	this_cpu_write(xk_gicr_rd, NULL);
	while (off + 2 * SZ_64K <= xk_gicr_size) {
		u64 typer = readq_relaxed(xk_gicr_base + off + GICR_TYPER);
		u64 stride = xk_gicr_stride;

		if ((u32)(typer >> 32) == aff) {
			this_cpu_write(xk_gicr_rd, xk_gicr_base + off);
			return 0;
		}
		if (typer & GICR_TYPER_LAST)
			break;
		if (!stride)
			stride = (typer & GICR_TYPER_VLPIS) ? 4 * SZ_64K : 2 * SZ_64K;
		off += stride;
	}
	xk_warn("cpu %u: redistributor not found; no guest will run on it\n", cpu);
	return 0;
}

static int xk_gicr_cpu_offline(unsigned int cpu)
{
	this_cpu_write(xk_gicr_rd, NULL);
	return 0;
}

static void xk_lost_report(struct work_struct *unused)
{
	int cpu;

	for_each_cpu(cpu, &xk_lost_cpus) {
		if (cpumask_test_and_set_cpu(cpu, &xk_lost_told))
			continue;
		xk_err("cpu %d stayed inside XHEE for more than %d s\n",
		       cpu, XK_LOST_SECS);
	}
	xk_poison("a core was lost to XHEE");
}
static DECLARE_WORK(xk_lost_work, xk_lost_report);

static u64 xk_grid_after(u64 now)
{
	return DIV64_U64_ROUND_UP(now + xk_kick_grid / 2, xk_kick_grid) * xk_kick_grid;
}

static u64 xk_kick_scan(void)
{
	u64 now = read_sysreg(cntvct_el0), next = 0;
	int cpu;

	for_each_online_cpu(cpu) {
		u64 *slot = per_cpu_ptr(&xk_trip_end, cpu);
		u64 at = READ_ONCE(*slot);

		if (unlikely(READ_ONCE(per_cpu(xk_guest_task, cpu)) &&
			     time_after(jiffies, READ_ONCE(per_cpu(xk_guest_since, cpu)) +
						 XK_LOST_SECS * HZ)) &&
		    !cpumask_test_and_set_cpu(cpu, &xk_lost_cpus))
			schedule_work(&xk_lost_work);
		if (!at)
			continue;
		if (at > now + xk_kick_slack || cpu == smp_processor_id()) {
			if (!next || at < next)
				next = at;
			continue;
		}
		if (cmpxchg64(slot, at, 0) != at)
			continue;
		if (READ_ONCE(per_cpu(xk_guest_task, cpu))) {
			xk_kick_cpu_async(cpu);
			if (now > at) {
				atomic64_add(now - at, &xk_kick_late);
				if (now - at > (u64)atomic64_read(&xk_kick_late_max))
					atomic64_set(&xk_kick_late_max, now - at);
			}
			atomic64_inc(&xk_kick_sent);
		}
	}
	return next;
}

static u64 xk_kick_service(void)
{
	u64 next, now;
	bool idle;

	atomic64_set(&xk_kick_next, 0);
	smp_mb();
	next = xk_kick_scan();

	raw_spin_lock(&xk_kick_lock);
	idle = !xk_kick_users && !next;
	xk_kick_running = !idle && !xk_kick_dying;
	raw_spin_unlock(&xk_kick_lock);
	if (idle || READ_ONCE(xk_kick_dying))
		return 0;

	now = read_sysreg(cntvct_el0);
	if (!next || next > xk_grid_after(now))
		next = xk_grid_after(now);
	atomic64_set(&xk_kick_next, next);
	return max_t(u64, xk_ticks_to_ns(next > now ? next - now : 0), NSEC_PER_USEC);
}

static enum hrtimer_restart xk_kick_fn(struct hrtimer *t)
{
	u64 ns = xk_kick_service();

	if (!ns)
		return HRTIMER_NORESTART;
	hrtimer_forward_now(t, ns_to_ktime(ns));
	return HRTIMER_RESTART;
}

static void xk_kick_arm(void *unused)
{
	u64 ns;

	atomic_set(&xk_kick_poked, 0);
	if (READ_ONCE(xk_kick_dying))
		return;
	ns = xk_kick_service();
	if (ns)
		hrtimer_start(&xk_kick_timer, ns_to_ktime(ns), HRTIMER_MODE_REL_PINNED_HARD);
}

static int xk_kick_poke(void)
{
	int ret;

	if (READ_ONCE(xk_kick_dying) || atomic_xchg(&xk_kick_poked, 1))
		return 0;
	atomic64_inc(&xk_kick_pokes);
	ret = smp_call_function_single_async(xk_kick_cpu, this_cpu_ptr(&xk_poke_csd));
	if (ret)
		atomic_set(&xk_kick_poked, 0);
	return ret;
}

int xk_tick_get(void)
{
	unsigned long flags;
	bool start;
	int ret;

	raw_spin_lock_irqsave(&xk_kick_lock, flags);
	xk_kick_users++;
	start = !xk_kick_running;
	if (start)
		xk_kick_running = true;
	raw_spin_unlock_irqrestore(&xk_kick_lock, flags);
	if (!start)
		return 0;

	preempt_disable();
	ret = xk_kick_poke();
	preempt_enable();
	if (ret) {
		raw_spin_lock_irqsave(&xk_kick_lock, flags);
		xk_kick_users--;
		xk_kick_running = false;
		raw_spin_unlock_irqrestore(&xk_kick_lock, flags);
		xk_err("cpu %d is not available to end guest runs (%d)\n",
		       xk_kick_cpu, ret);
	}
	return ret;
}

void xk_tick_put(void)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&xk_kick_lock, flags);
	xk_kick_users--;
	raw_spin_unlock_irqrestore(&xk_kick_lock, flags);
}

static u64 xk_trip_deadline(struct xk_vcpu *vcpu)
{
	u64 now = read_sysreg(cntvct_el0);
	u64 end, due;

	if (vcpu->soon) {
		vcpu->leash = max(vcpu->soon, xk_kick_min);
		end = now + vcpu->leash;
		vcpu->soon = 0;
	} else {
		vcpu->leash = 0;
		end = xk_grid_after(now);
	}
	due = xk_timer_idle_ticks(vcpu, now);
	vcpu->trip_timed = due != U64_MAX && now + due < end;
	if (vcpu->trip_timed)
		end = now + max(due, xk_kick_min);
	vcpu->trip_end = end;
	return end;
}

void xk_timer_show(struct seq_file *m)
{
	const u64 hz = arch_timer_get_cntfrq();
	u64 sent = atomic64_read(&xk_kick_sent);
	u64 off = 0;
	int cpu;

	seq_printf(m, "kicks (sw-hrtimer): %llu sent from cpu %d, %llu us avg late, %llu us max late, %llu pokes\n",
		   sent, xk_kick_cpu,
		   sent ? div64_u64((u64)atomic64_read(&xk_kick_late) * 1000000, hz * sent) : 0ULL,
		   div64_u64((u64)atomic64_read(&xk_kick_late_max) * 1000000, hz),
		   (u64)atomic64_read(&xk_kick_pokes));
	for_each_possible_cpu(cpu)
		off += per_cpu(xk_trips_put_off, cpu);
	seq_printf(m, "trips deferred for pending host IRQ: %llu (GICR_CTLR.DPG1NS untouched)\n", off);
}

static void xk_trip_ask(u64 at)
{
	u64 next;

	__this_cpu_write(xk_trip_end, at);
	smp_mb();
	next = atomic64_read(&xk_kick_next);
	if (next && next <= at + xk_kick_slack)
		return;
	xk_kick_poke();
}

int xk_timer_init(void)
{
	struct device_node *np;
	struct resource res;
	int ret, cpu;

	np = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	if (!np) {
		xk_err("no arm,gic-v3 node\n");
		return -ENODEV;
	}
	ret = of_address_to_resource(np, 1, &res);
	if (!ret) {
		of_property_read_u64(np, "redistributor-stride", &xk_gicr_stride);
		xk_gicr_size = resource_size(&res);
		xk_gicr_base = of_iomap(np, 1);
	}
	of_node_put(np);
	if (ret || !xk_gicr_base) {
		xk_err("cannot map the GIC redistributors\n");
		return -ENODEV;
	}

	xk_kick_dying = false;
	xk_kick_running = false;
	xk_kick_users = 0;
	atomic_set(&xk_kick_poked, 0);
	atomic64_set(&xk_kick_next, 0);

	xk_kick_grid = xk_us_to_ticks(clamp(xk_tick_us, 100U, 20000U));
	xk_kick_slack = xk_us_to_ticks(XK_KICK_SLACK_US);
	xk_kick_min = xk_us_to_ticks(XK_TRIP_MIN_US);
	hrtimer_setup(&xk_kick_timer, xk_kick_fn, CLOCK_MONOTONIC,
		      HRTIMER_MODE_REL_PINNED_HARD);
	for_each_possible_cpu(cpu) {
		struct xk_ipi_kick *k = per_cpu_ptr(&xk_cpu_kick, cpu);

		raw_spin_lock_init(&k->lock);
		INIT_CSD(&k->csd, xk_kick_ipi_noop, NULL);
		INIT_CSD(per_cpu_ptr(&xk_poke_csd, cpu), xk_kick_arm, NULL);
	}

	ret = cpuhp_setup_state(CPUHP_AP_ONLINE_DYN, "xhee-kvm:gicr",
				xk_gicr_cpu_online, xk_gicr_cpu_offline);
	if (ret < 0)
		goto unmap;
	xk_cpuhp_state = ret;
	return 0;
unmap:
	iounmap(xk_gicr_base);
	xk_gicr_base = NULL;
	return ret;
}

void xk_timer_exit(void)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&xk_kick_lock, flags);
	WRITE_ONCE(xk_kick_dying, true);
	raw_spin_unlock_irqrestore(&xk_kick_lock, flags);

	/*
	 * Two-step drain: first flush any in-flight xk_poke_csd -> xk_kick_arm
	 * that might arm xk_kick_timer; cancel hrtimer synchronously; then
	 * flush any xk_kick_ipi_noop CSDs queued before hrtimer_cancel.
	 */
	xk_kick_all_cpus_sync();
	hrtimer_cancel(&xk_kick_timer);
	xk_kick_all_cpus_sync();
	cancel_work_sync(&xk_lost_work);

	if (xk_cpuhp_state >= 0) {
		cpuhp_remove_state(xk_cpuhp_state);
		xk_cpuhp_state = -1;
	}
	if (xk_gicr_base) {
		iounmap(xk_gicr_base);
		xk_gicr_base = NULL;
	}
}

static bool xk_timer_fired(u64 ctl)
{
	return (ctl & XK_TIMER_CTL_ALL) ==
	       (XK_TIMER_CTL_ENABLE | XK_TIMER_CTL_ISTATUS);
}

int xk_timer_enter(struct xk_vcpu *vcpu, struct xk_host_timer *ht)
{
	void __iomem *rd = __this_cpu_read(xk_gicr_rd);
	void __iomem *sgi = rd + SZ_64K;
	unsigned int spin = 100000;
	int cpu = smp_processor_id();

	if (unlikely(!rd || cpu == xk_kick_cpu ||
		     !cpumask_test_cpu(cpu, &xk_guest_cpus) ||
		     vcpu->kind != __this_cpu_read(xk_cpu_kind)))
		return -EXDEV;

	ht->cntv_ctl = read_sysreg(cntv_ctl_el0);
	if (xk_timer_fired(ht->cntv_ctl))
		return -EAGAIN;
	ht->cntv_cval = read_sysreg(cntv_cval_el0);
	ht->cntp_ctl = read_sysreg(cntp_ctl_el0);
	ht->cntp_cval = read_sysreg(cntp_cval_el0);
	ht->mdscr = read_sysreg(mdscr_el1);

	/* Mask only this CPU's local PPIs across EL2 entry; never write GICR_CTLR. */
	ht->ppi = readl_relaxed(sgi + GICR_ISENABLER0) & XK_PPI_MASK;
	writel_relaxed(XK_PPI_MASK, sgi + GICR_ICENABLER0);
	while ((readl_relaxed(rd + GICR_CTLR) & GICR_CTLR_RWP) && --spin)
		cpu_relax();

	if ((read_sysreg_s(SYS_ICC_HPPIR1_EL1) & 0xffffff) < 1020) {
		writel_relaxed(ht->ppi, sgi + GICR_ISENABLER0);
		__this_cpu_inc(xk_trips_put_off);
		return -EAGAIN;
	}

	write_sysreg(0, cntv_ctl_el0);
	write_sysreg(0, cntp_ctl_el0);
	write_sysreg(vcpu->vtimer.cval, cntv_cval_el0);
	write_sysreg(vcpu->ptimer.cval, cntp_cval_el0);
	write_sysreg(vcpu->vtimer.ctl & XK_TIMER_CTL_SW, cntv_ctl_el0);
	write_sysreg(vcpu->ptimer.ctl & XK_TIMER_CTL_SW, cntp_ctl_el0);
	write_sysreg(vcpu->mdscr, mdscr_el1);
	isb();

	atomic_set(&vcpu->active_cpu, cpu);
	__this_cpu_write(xk_guest_since, jiffies);
	__this_cpu_write(xk_guest_task, current);
	xk_trip_ask(xk_trip_deadline(vcpu));
	return 0;
}

void xk_timer_leave(struct xk_vcpu *vcpu, struct xk_host_timer *ht)
{
	void __iomem *sgi = __this_cpu_read(xk_gicr_rd) + SZ_64K;

	vcpu->trip_kicked = !__this_cpu_read(xk_trip_end);
	__this_cpu_write(xk_trip_end, 0);
	__this_cpu_write(xk_guest_task, NULL);
	atomic_set(&vcpu->active_cpu, -1);
	vcpu->trip_left = read_sysreg(cntvct_el0);

	vcpu->vtimer.ctl = read_sysreg(cntv_ctl_el0) & XK_TIMER_CTL_SW;
	vcpu->ptimer.ctl = read_sysreg(cntp_ctl_el0) & XK_TIMER_CTL_SW;
	vcpu->vtimer.cval = read_sysreg(cntv_cval_el0);
	vcpu->ptimer.cval = read_sysreg(cntp_cval_el0);
	vcpu->mdscr = read_sysreg(mdscr_el1);

	write_sysreg(0, cntv_ctl_el0);
	write_sysreg(0, cntp_ctl_el0);
	write_sysreg(ht->cntv_cval, cntv_cval_el0);
	write_sysreg(ht->cntp_cval, cntp_cval_el0);
	write_sysreg(ht->cntv_ctl & XK_TIMER_CTL_SW, cntv_ctl_el0);
	write_sysreg(ht->cntp_ctl & XK_TIMER_CTL_SW, cntp_ctl_el0);
	write_sysreg(ht->mdscr, mdscr_el1);
	isb();

	writel_relaxed(XK_PPI_MASK & ~ht->ppi, sgi + GICR_ICENABLER0);
	writel_relaxed(ht->ppi, sgi + GICR_ISENABLER0);
}

static u64 xk_gtimer_due(const struct xk_vcpu *vcpu, const struct xk_gtimer *t)
{
	u64 soon = t->queued_at + arch_timer_get_cntfrq() / 64;

	if (time_before(jiffies, READ_ONCE(vcpu->vm->ppi_unsettled_until)) &&
	    (s64)(soon - t->retry_at) < 0)
		return soon;
	return t->retry_at;
}

static u64 xk_gtimer_apart(const struct xk_gtimer *t)
{
	return t->queued_at ? t->queued_at + xk_us_to_ticks(XK_TIMER_APART_US) : 0;
}

static void xk_gtimer_poll(struct xk_vcpu *vcpu, struct xk_gtimer *t, u32 intid,
			   u64 now, u64 *stat)
{
	const u64 hz = arch_timer_get_cntfrq();

	if ((t->ctl & XK_TIMER_CTL_SW) != XK_TIMER_CTL_ENABLE ||
	    (s64)(now - t->cval) < 0) {
		t->injected = false;
		return;
	}
	if (xk_sgic_ppi_off(vcpu, intid)) {
		t->injected = false;
		return;
	}
	if (t->injected && t->injected_cval == t->cval) {
		bool lazy = t->retry_at == xk_gtimer_due(vcpu, t);

		if ((s64)(now - xk_gtimer_due(vcpu, t)) < 0 ||
		    (lazy && t->retries >= XK_TIMER_RETRIES))
			return;
		if (lazy) {
			t->backoff = min(t->backoff * 4, 4 * hz);
			t->retries++;
		}
		vcpu->stat_timer_retry++;
	} else {
		if (t->queued_at && (s64)(now - xk_gtimer_apart(t)) < 0) {
			t->held++;
			return;
		}
		t->backoff = max_t(u64, hz / 4, 1);
		t->retries = 0;
	}
	t->injected = true;
	t->injected_cval = t->cval;
	t->queued_at = now;
	t->retry_at = now + t->backoff;
	(*stat)++;
	xk_vcpu_irq_queued(vcpu);
	xk_hvc(XHEE_VCPU_INJECT_IRQ, vcpu->vm->xhee_id, vcpu->id,
	       (u32)(intid - 32), 0, NULL);
}

u64 xk_timer_idle_ticks(const struct xk_vcpu *vcpu, u64 now)
{
	const struct xk_gtimer *timers[] = { &vcpu->vtimer, &vcpu->ptimer };
	u64 best = U64_MAX;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(timers); i++) {
		const struct xk_gtimer *t = timers[i];
		u64 at = t->cval;

		if ((t->ctl & XK_TIMER_CTL_SW) != XK_TIMER_CTL_ENABLE)
			continue;
		if (t->injected && t->injected_cval == t->cval)
			at = xk_gtimer_due(vcpu, t);
		else if (t->queued_at && (s64)(at - xk_gtimer_apart(t)) < 0)
			at = xk_gtimer_apart(t);
		best = min(best, (s64)(at - now) > 0 ? at - now : 0);
	}
	return best;
}

void xk_timer_check(struct xk_vcpu *vcpu)
{
	u64 now = read_sysreg(cntvct_el0);

	xk_gtimer_poll(vcpu, &vcpu->vtimer, XK_VTIMER_INTID, now, &vcpu->stat_vtimer);
	xk_gtimer_poll(vcpu, &vcpu->ptimer, XK_PTIMER_INTID, now, &vcpu->stat_ptimer);
}
