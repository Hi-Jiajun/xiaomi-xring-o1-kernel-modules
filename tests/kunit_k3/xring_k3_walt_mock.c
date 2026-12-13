// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only mock provider of walt_get_next_arrival_cpu() for offline L3
 * loading of unmodified production xr_cpuidle.ko inside 4-core SMP QEMU.
 *
 * NEVER installed on device (on device sched-walt.ko provides this symbol).
 * Compiling under CONFIG_MODVERSIONS=y also proves exact DWARF CRC parity
 * with OS4.0.5.0 vendor-modules.symvers (0x1a498f81).
 */
#include <linux/atomic.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/moduleparam.h>

static unsigned int mock_arrival_delta_us;
module_param(mock_arrival_delta_us, uint, 0644);
MODULE_PARM_DESC(mock_arrival_delta_us,
		 "Simulated next arrival delta in us (0 = no pending arrival)");

static atomic64_t mock_calls = ATOMIC64_INIT(0);

ktime_t walt_get_next_arrival_cpu(int cpu, ktime_t now);
ktime_t walt_get_next_arrival_cpu(int cpu, ktime_t now)
{
	unsigned int d = READ_ONCE(mock_arrival_delta_us);

	atomic64_inc(&mock_calls);
	if (d == 0U || cpu < 0)
		return now;
	return ktime_add_us(now, d);
}
EXPORT_SYMBOL_GPL(walt_get_next_arrival_cpu);

static int __init xring_k3_walt_mock_init(void)
{
	return 0;
}

static void __exit xring_k3_walt_mock_exit(void)
{
}

module_init(xring_k3_walt_mock_init);
module_exit(xring_k3_walt_mock_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only test mock for sched-walt walt_get_next_arrival_cpu");
