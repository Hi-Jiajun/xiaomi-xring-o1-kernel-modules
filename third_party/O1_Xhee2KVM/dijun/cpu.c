// SPDX-License-Identifier: GPL-2.0
/*
 * xhee2kvm (dijun minimal safe port): vCPU core placement within existing
 * thread affinity constraints.
 *
 * Compile-time cropped in minimal safe mode:
 *   - beyond_cpuset removed: never places a vCPU outside current->cpus_ptr
 *   - kick_cpu_guests removed: kick_cpu runs software hrtimer only (no guests)
 *   - Saves original VMM thread cpumask and restores it on vCPU release
 */
#include <linux/arch_topology.h>
#include <linux/cpu.h>
#include <linux/cpumask.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/percpu.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <asm/cputype.h>
#include <asm/sysreg.h>

#include "xk.h"

int xk_kick_cpu;
module_param_named(kick_cpu, xk_kick_cpu, int, 0444);
MODULE_PARM_DESC(kick_cpu, "CPU that carries the software hrtimer guest tick and runs no guest");

static char *xk_guest_cpus_str;
module_param_named(guest_cpus, xk_guest_cpus_str, charp, 0444);
MODULE_PARM_DESC(guest_cpus, "CPUs a guest may run on (default: all online except kick_cpu)");

static char *xk_pool_cpus_str;
module_param_named(pool_cpus, xk_pool_cpus_str, charp, 0444);
MODULE_PARM_DESC(pool_cpus, "CPUs for unpinned vCPUs (default: most numerous core kind)");

static bool xk_spread = true;
module_param_named(spread, xk_spread, bool, 0644);
MODULE_PARM_DESC(spread, "Prefer one core per vCPU thread within its allowed cpumask");

struct cpumask xk_guest_cpus;
struct cpumask xk_pool_cpus;
DEFINE_PER_CPU(u32, xk_cpu_kind);
static DEFINE_PER_CPU(bool, xk_cpu_alike);

static DEFINE_MUTEX(xk_home_lock);
static DEFINE_PER_CPU(unsigned int, xk_home_users);

struct xk_cpu_id {
	u64 midr;
	u64 ctr;
	u64 pfr0, pfr1, isar0, isar1, isar2, mmfr0, mmfr1, mmfr2, zfr0, dfr0;
};

static void xk_read_cpu_id(void *arg)
{
	struct xk_cpu_id *id = arg;

	id->midr = read_cpuid_id();
	id->ctr = read_sysreg(ctr_el0);
	id->pfr0 = read_sysreg(id_aa64pfr0_el1);
	id->pfr1 = read_sysreg(id_aa64pfr1_el1);
	id->isar0 = read_sysreg(id_aa64isar0_el1);
	id->isar1 = read_sysreg(id_aa64isar1_el1);
	id->isar2 = read_sysreg_s(SYS_ID_AA64ISAR2_EL1);
	id->mmfr0 = read_sysreg(id_aa64mmfr0_el1);
	id->mmfr1 = read_sysreg(id_aa64mmfr1_el1);
	id->mmfr2 = read_sysreg(id_aa64mmfr2_el1);
	id->zfr0 = read_sysreg_s(SYS_ID_AA64ZFR0_EL1);
	id->dfr0 = read_sysreg(id_aa64dfr0_el1);
}

static bool xk_same_features(const struct xk_cpu_id *a, const struct xk_cpu_id *b)
{
	return a->pfr0 == b->pfr0 && a->pfr1 == b->pfr1 && a->isar0 == b->isar0 &&
	       a->isar1 == b->isar1 && a->isar2 == b->isar2 && a->mmfr0 == b->mmfr0 &&
	       a->mmfr1 == b->mmfr1 && a->mmfr2 == b->mmfr2 && a->zfr0 == b->zfr0 &&
	       a->dfr0 == b->dfr0 && a->ctr == b->ctr;
}

static void xk_kind_mask(struct cpumask *out, const struct cpumask *set, u32 kind)
{
	int cpu;

	cpumask_and(out, set, cpu_online_mask);
	for_each_cpu(cpu, out)
		if (per_cpu(xk_cpu_kind, cpu) != kind)
			cpumask_clear_cpu(cpu, out);
}

static u32 xk_pick_kind(const struct cpumask *set)
{
	unsigned long best_cap = 0;
	unsigned int best_n = 0;
	u32 best = 0;
	int cpu, other;

	for_each_cpu(cpu, set) {
		u32 kind = per_cpu(xk_cpu_kind, cpu);
		unsigned long cap = ULONG_MAX;
		unsigned int n = 0;

		for_each_cpu(other, set) {
			if (per_cpu(xk_cpu_kind, other) != kind)
				continue;
			n++;
			cap = min(cap, topology_get_cpu_scale(other));
		}
		if (n > best_n || (n == best_n && cap < best_cap)) {
			best = kind;
			best_n = n;
			best_cap = cap;
		}
	}
	return best;
}

static int xk_least_used(const struct cpumask *set, unsigned int *users_out, bool slow)
{
	unsigned long best_cap = 0;
	unsigned int best_users = UINT_MAX;
	int cpu, best = -1;

	for_each_cpu_and(cpu, set, cpu_online_mask) {
		unsigned int users = per_cpu(xk_home_users, cpu);
		unsigned long cap = topology_get_cpu_scale(cpu);

		if (users < best_users ||
		    (users == best_users && (slow ? cap < best_cap : cap > best_cap))) {
			best = cpu;
			best_users = users;
			best_cap = cap;
		}
	}
	if (users_out)
		*users_out = best_users;
	return best;
}

static int xk_spill_core(const struct cpumask *allowed)
{
	unsigned long best_cap = 0;
	int cpu, best = -1;

	for_each_cpu_and(cpu, allowed, cpu_online_mask) {
		unsigned long cap = topology_get_cpu_scale(cpu);

		if (cpumask_test_cpu(cpu, &xk_pool_cpus) || per_cpu(xk_home_users, cpu) ||
		    !per_cpu(xk_cpu_alike, cpu))
			continue;
		if (best < 0 || cap > best_cap) {
			best = cpu;
			best_cap = cap;
		}
	}
	return best;
}

static void xk_unhome_locked(struct xk_vcpu *vcpu)
{
	if (vcpu->home_cpu >= 0)
		per_cpu(xk_home_users, vcpu->home_cpu)--;
	vcpu->home_cpu = -1;
	vcpu->home_task = NULL;
}

void xk_vcpu_unhome(struct xk_vcpu *vcpu)
{
	mutex_lock(&xk_home_lock);
	xk_unhome_locked(vcpu);
	mutex_unlock(&xk_home_lock);
}

void xk_vcpu_restore_affinity(struct xk_vcpu *vcpu)
{
	cpumask_var_t orig;
	bool restore = false;

	if (!alloc_cpumask_var(&orig, GFP_KERNEL))
		return;

	mutex_lock(&xk_home_lock);
	if (vcpu->orig_cpus_saved && vcpu->home_task == current) {
		cpumask_copy(orig, &vcpu->orig_cpus);
		vcpu->orig_cpus_saved = false;
		restore = true;
	}
	xk_unhome_locked(vcpu);
	mutex_unlock(&xk_home_lock);

	if (restore && !cpumask_empty(orig))
		(void)set_cpus_allowed_ptr(current, orig);
	free_cpumask_var(orig);
}

int xk_vcpu_place(struct xk_vcpu *vcpu, bool force)
{
	cpumask_var_t set, pool_allowed;
	unsigned int users = 0;
	bool ours, free;
	int cpu = -1, ret = 0;

	ours = vcpu->home_task == current &&
	       cpumask_equal(current->cpus_ptr, &vcpu->placed);
	if (ours && !force)
		return 0;
	if (!alloc_cpumask_var(&set, GFP_KERNEL))
		return -ENOMEM;
	if (!alloc_cpumask_var(&pool_allowed, GFP_KERNEL)) {
		free_cpumask_var(set);
		return -ENOMEM;
	}

	mutex_lock(&xk_home_lock);
	if (!ours && !vcpu->orig_cpus_saved) {
		cpumask_copy(&vcpu->orig_cpus, current->cpus_ptr);
		vcpu->orig_cpus_saved = true;
	}
	xk_unhome_locked(vcpu);
	vcpu->home_task = current;

	/*
	 * Minimal safe policy: strictly stay within the intersection of the
	 * calling thread's existing allowed cpumask (or saved orig_cpus) and
	 * xk_guest_cpus. Never escalate outside the task's cpuset.
	 */
	if (ours && vcpu->orig_cpus_saved) {
		free = vcpu->placed_free;
		cpumask_and(set, &vcpu->orig_cpus, &xk_guest_cpus);
	} else {
		free = cpumask_subset(&xk_pool_cpus, current->cpus_ptr);
		cpumask_and(set, current->cpus_ptr, &xk_guest_cpus);
	}
	cpumask_and(set, set, cpu_online_mask);

	if (cpumask_empty(set)) {
		mutex_unlock(&xk_home_lock);
		xk_err("vCPU thread %d has no online guest CPU within its allowed affinity\n",
		       task_pid_nr(current));
		free_cpumask_var(pool_allowed);
		free_cpumask_var(set);
		return -EINVAL;
	}

	if (vcpu->kind) {
		xk_kind_mask(set, set, vcpu->kind);
		if (cpumask_empty(set)) {
			/* Re-pick within allowed set if original core kind went offline. */
			if (vcpu->orig_cpus_saved)
				cpumask_and(set, &vcpu->orig_cpus, &xk_guest_cpus);
			else
				cpumask_and(set, current->cpus_ptr, &xk_guest_cpus);
			cpumask_and(set, set, cpu_online_mask);
			vcpu->kind = 0;
		}
	}

	cpumask_and(pool_allowed, &xk_pool_cpus, set);
	if (vcpu->kind) {
		cpu = xk_least_used(set, NULL, false);
	} else if (free && !cpumask_empty(pool_allowed)) {
		cpu = xk_least_used(pool_allowed, &users, false);
		if (cpu < 0 || users) {
			int spill = xk_spill_core(set);

			if (spill >= 0)
				cpu = spill;
			else if (cpu >= 0)
				cpu = xk_least_used(pool_allowed, NULL, true);
		}
		if (cpu < 0)
			cpu = xk_least_used(set, NULL, false);
	} else {
		xk_kind_mask(set, set, xk_pick_kind(set));
		cpu = xk_least_used(set, NULL, false);
	}

	if (cpu < 0) {
		ret = -ENODEV;
	} else {
		vcpu->kind = per_cpu(xk_cpu_kind, cpu);
		if (READ_ONCE(xk_spread)) {
			per_cpu(xk_home_users, cpu)++;
			vcpu->home_cpu = cpu;
			cpumask_copy(set, cpumask_of(cpu));
		} else {
			xk_kind_mask(set, set, vcpu->kind);
		}
		cpumask_copy(&vcpu->placed, set);
		vcpu->placed_free = free;
	}
	mutex_unlock(&xk_home_lock);

	if (!ret) {
		ret = set_cpus_allowed_ptr(current, set);
		if (ret)
			xk_vcpu_unhome(vcpu);
	}
	free_cpumask_var(pool_allowed);
	free_cpumask_var(set);
	return ret;
}

int xk_cpu_recommended(void)
{
	int cpu, n = 0;

	for_each_cpu_and(cpu, &xk_guest_cpus, cpu_online_mask)
		if (cpumask_test_cpu(cpu, &xk_pool_cpus) || per_cpu(xk_cpu_alike, cpu))
			n++;
	return min_t(int, max(n, 1), (int)xk_max_vcpus);
}

void xk_cpu_show(struct seq_file *m)
{
	seq_printf(m, "guest cpus %*pbl", cpumask_pr_args(&xk_guest_cpus));
	if (!cpumask_equal(&xk_pool_cpus, &xk_guest_cpus))
		seq_printf(m, " (%*pbl first)", cpumask_pr_args(&xk_pool_cpus));
}

int xk_cpu_init(void)
{
	struct xk_cpu_id *id;
	unsigned long line = ~0UL;
	int cpu, other, best = -1, best_n = 0;
	int ret = 0;

	if (xk_kick_cpu < 0 || xk_kick_cpu >= nr_cpu_ids || !cpu_online(xk_kick_cpu)) {
		xk_err("kick_cpu=%d is not an online CPU\n", xk_kick_cpu);
		return -EINVAL;
	}

	id = kcalloc(nr_cpu_ids, sizeof(*id), GFP_KERNEL);
	if (!id)
		return -ENOMEM;

	cpumask_clear(&xk_guest_cpus);
	for_each_online_cpu(cpu) {
		if (smp_call_function_single(cpu, xk_read_cpu_id, &id[cpu], 1))
			continue;
		line = min(line, 4UL << ((id[cpu].ctr >> 16) & 0xf));
		per_cpu(xk_cpu_kind, cpu) = (u32)id[cpu].midr;
		cpumask_set_cpu(cpu, &xk_guest_cpus);
	}
	if (line != ~0UL)
		xk_dcache_line = line;

	if (xk_guest_cpus_str && *xk_guest_cpus_str) {
		struct cpumask asked;

		if (cpulist_parse(xk_guest_cpus_str, &asked)) {
			xk_err("guest_cpus=%s is not a CPU list\n", xk_guest_cpus_str);
			ret = -EINVAL;
			goto out;
		}
		cpumask_and(&xk_guest_cpus, &xk_guest_cpus, &asked);
	}

	/* Software hrtimer mode: kick_cpu never runs guest code. */
	cpumask_clear_cpu(xk_kick_cpu, &xk_guest_cpus);
	if (cpumask_empty(&xk_guest_cpus)) {
		xk_err("no CPU left to run guests on\n");
		ret = -EINVAL;
		goto out;
	}

	if (xk_pool_cpus_str && *xk_pool_cpus_str) {
		if (cpulist_parse(xk_pool_cpus_str, &xk_pool_cpus)) {
			xk_err("pool_cpus=%s is not a CPU list\n", xk_pool_cpus_str);
			ret = -EINVAL;
			goto out;
		}
		cpumask_and(&xk_pool_cpus, &xk_pool_cpus, &xk_guest_cpus);
		xk_kind_mask(&xk_pool_cpus, &xk_pool_cpus, xk_pick_kind(&xk_pool_cpus));
	} else {
		for_each_cpu(cpu, &xk_guest_cpus) {
			int n = 0;

			for_each_cpu(other, &xk_guest_cpus)
				if (per_cpu(xk_cpu_kind, other) == per_cpu(xk_cpu_kind, cpu))
					n++;
			if (n > best_n) {
				best_n = n;
				best = cpu;
			}
		}
		xk_kind_mask(&xk_pool_cpus, &xk_guest_cpus, per_cpu(xk_cpu_kind, best));
	}
	if (cpumask_empty(&xk_pool_cpus)) {
		xk_err("no CPU left for unpinned vCPUs\n");
		ret = -EINVAL;
		goto out;
	}
	best = cpumask_first(&xk_pool_cpus);
	for_each_cpu(cpu, &xk_guest_cpus)
		per_cpu(xk_cpu_alike, cpu) = xk_same_features(&id[cpu], &id[best]);

out:
	kfree(id);
	return ret;
}
