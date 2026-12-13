// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room XRING O1 IP frequency & BCL thermal trace sampler.
 * Binary-compatible with OS4.0.5.0 xr_ip_freq_trace.ko.
 *
 * Exposes /dev/xr_freq_trace (misc device) for sampling period control (ms),
 * monitors trace_clock_set_rate_enabled() from android_vh_scheduler_tick,
 * and polls BL31 ATF shared memory via smc_shm_mode(0xc3002303, TYPE_INOUT)
 * to emit structured clock_set_rate tracepoints for DDR, GPU, NPU, CPU
 * clusters 0..3, DSU, BCL throttle flags, and power supply.
 */
#define pr_fmt(fmt) "xr_ip_freq_trace: " fmt

#include <linux/atomic.h>
#include <linux/fs.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <soc/xring/atf_shmem.h>
#include <soc/xring/securelib/securec.h>
#include <soc/xring/xr_clk_trace.h>
#include "xring_k7_vh_compat.h"
#if XRING_K7_USE_VENDOR_HOOKS
#include <trace/hooks/sched.h>
#else
#include <linux/tracepoint.h>
#endif

#define XR_FREQ_TRACE_SMC_FID		0xc3002303ULL
#define XR_FREQ_TRACE_DEFAULT_MS	20ULL
#define XR_FREQ_TRACE_MIN_MS		1ULL
#define XR_FREQ_TRACE_MAX_MS		60000ULL
#define XR_FREQ_TRACE_SHM_REQ_BYTES	100U
#define XR_FREQ_TRACE_PAYLOAD_BYTES	84U
#define XR_FREQ_TRACE_WORDS		21U

/*
 * Exact OS4.0.5.0 84-byte payload returned by BL31 SMC 0xc3002303 (21 x u32):
 *   [0]      +0x00: bcl_limited_mask (bits 0..3: npu, gpu, cpum, cpub)
 *   [1]      +0x04: ddr_cur
 *   [2]      +0x08: gpu0_tlimit
 *   [3..4]   +0x0c..+0x10: reserved
 *   [5]      +0x14: gpu0_cur
 *   [6..7]   +0x18..+0x1c: reserved
 *   [8]      +0x20: npu_tlimit
 *   [9]      +0x24: npu_vdsp_cur
 *   [10]     +0x28: npu_core_cur
 *   [11..14] +0x2c..+0x38: cluster0..3 t-limit
 *   [15]     +0x3c: dsu_tlimit
 *   [16..19] +0x40..+0x4c: cluster0..3 cur
 *   [20]     +0x50: dsu_cur
 */
struct xr_ip_freq_shm_payload {
	u32 vals[XR_FREQ_TRACE_WORDS];
};

static_assert(sizeof(struct xr_ip_freq_shm_payload) == XR_FREQ_TRACE_PAYLOAD_BYTES,
	      "xr_ip_freq_shm_payload must be exactly 84 bytes");

static const char *const xr_bcl_domains[4] = {
	"npu", "gpu", "cpum", "cpub"
};

static atomic64_t g_period_ms = ATOMIC64_INIT(XR_FREQ_TRACE_DEFAULT_MS);
static atomic_t g_trace_active = ATOMIC_INIT(0);
static atomic_t g_exiting = ATOMIC_INIT(0);
static struct delayed_work g_freq_dwork;

static void xr_ip_freq_trace_dump(void)
{
	struct xr_ip_freq_shm_payload payload;
	u8 shm_buf[XR_FREQ_TRACE_SHM_REQ_BYTES];
	u64 shm_sz = 0;
	size_t xfer_sz;
	char label[32];
	u32 bcl_mask;
	int ret;
	int i;

	if (get_atf_shm_size(&shm_sz) || shm_sz < XR_FREQ_TRACE_PAYLOAD_BYTES)
		return;

	xfer_sz = shm_sz < XR_FREQ_TRACE_SHM_REQ_BYTES ?
		  (size_t)shm_sz : XR_FREQ_TRACE_SHM_REQ_BYTES;
	memset(shm_buf, 0, sizeof(shm_buf));
	ret = smc_shm_mode(XR_FREQ_TRACE_SMC_FID, (char *)shm_buf, xfer_sz,
			   TYPE_INOUT, 0);
	if (ret)
		return;

	memset(&payload, 0, sizeof(payload));
	if (memcpy_s(&payload, sizeof(payload), shm_buf,
		     XR_FREQ_TRACE_PAYLOAD_BYTES) != EOK)
		return;

	trace_clock_set_rate("ddr cur", payload.vals[1], 0);
	trace_clock_set_rate("gpu0 cur", payload.vals[5], 0);
	trace_clock_set_rate("gpu0 t-limit", payload.vals[2], 0);
	trace_clock_set_rate("npu_vdsp cur", payload.vals[9], 0);
	trace_clock_set_rate("npu_core cur", payload.vals[10], 0);
	trace_clock_set_rate("npu t-limit", payload.vals[8], 0);

	for (i = 0; i < 4; i++) {
		scnprintf(label, sizeof(label), "cluster%d cur", i);
		trace_clock_set_rate(label, payload.vals[16 + i], 0);
		scnprintf(label, sizeof(label), "cluster%d t-limit", i);
		trace_clock_set_rate(label, payload.vals[11 + i], 0);
	}

	trace_clock_set_rate("dsu cur", payload.vals[20], 0);
	trace_clock_set_rate("dsu t-limit", payload.vals[15], 0);

	bcl_mask = payload.vals[0];
	for (i = 0; i < 4; i++) {
		scnprintf(label, sizeof(label), "%s bcl limited",
			  xr_bcl_domains[i]);
		trace_clock_set_rate(label, (bcl_mask >> i) & 1U, 0);
	}
	trace_clock_set_rate("power supply", 0U, 0);
}

static void xr_ip_freq_work_fn(struct work_struct *work)
{
	u64 period;

	if (atomic_read(&g_exiting) || !trace_clock_set_rate_enabled()) {
		atomic_set(&g_trace_active, 0);
		return;
	}

	xr_ip_freq_trace_dump();

	period = (u64)atomic64_read(&g_period_ms);
	if (period < XR_FREQ_TRACE_MIN_MS)
		period = XR_FREQ_TRACE_MIN_MS;
	if (!atomic_read(&g_exiting) && trace_clock_set_rate_enabled())
		mod_delayed_work_on(WORK_CPU_UNBOUND,
				    system_freezable_power_efficient_wq,
				    &g_freq_dwork, msecs_to_jiffies(period));
	else
		atomic_set(&g_trace_active, 0);
}

static void xr_ip_freq_sched_tick_vh(void *data, struct rq *rq)
{
	u64 period;

	if (atomic_read(&g_exiting))
		return;

	if (trace_clock_set_rate_enabled()) {
		if (atomic_cmpxchg(&g_trace_active, 0, 1) == 0) {
			period = (u64)atomic64_read(&g_period_ms);
			mod_delayed_work_on(WORK_CPU_UNBOUND,
					    system_freezable_power_efficient_wq,
					    &g_freq_dwork,
					    msecs_to_jiffies(period));
		}
	} else {
		atomic_set(&g_trace_active, 0);
	}
}

static ssize_t xr_freq_trace_read(struct file *file, char __user *buf,
				  size_t count, loff_t *ppos)
{
	char kbuf[32];
	int len;

	len = scnprintf(kbuf, sizeof(kbuf), "%llu ms\n",
			(unsigned long long)atomic64_read(&g_period_ms));
	return simple_read_from_buffer(buf, count, ppos, kbuf, len);
}

static ssize_t xr_freq_trace_write(struct file *file, const char __user *buf,
				   size_t count, loff_t *ppos)
{
	unsigned long long val = 0;
	int ret;

	ret = kstrtoull_from_user(buf, count, 10, &val);
	if (ret)
		return ret;
	if (val < XR_FREQ_TRACE_MIN_MS || val > XR_FREQ_TRACE_MAX_MS)
		return -EINVAL;

	atomic64_set(&g_period_ms, (s64)val);
	if (!atomic_read(&g_exiting) && atomic_read(&g_trace_active) &&
	    trace_clock_set_rate_enabled()) {
		mod_delayed_work_on(WORK_CPU_UNBOUND,
				    system_freezable_power_efficient_wq,
				    &g_freq_dwork, msecs_to_jiffies(val));
	}
	return count;
}

static const struct file_operations xr_freq_trace_fops = {
	.owner = THIS_MODULE,
	.read = xr_freq_trace_read,
	.write = xr_freq_trace_write,
	.llseek = default_llseek,
};

static struct miscdevice xr_freq_trace_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "xr_freq_trace",
	.fops = &xr_freq_trace_fops,
};

static int __init xr_ip_freq_trace_init(void)
{
	int ret;

	INIT_DELAYED_WORK(&g_freq_dwork, xr_ip_freq_work_fn);
	ret = misc_register(&xr_freq_trace_misc);
	if (ret) {
		pr_err("misc_register failed: %d\n", ret);
		return ret;
	}
	ret = XRING_VH_REGISTER_DBG(android_vh_scheduler_tick, xr_ip_freq_sched_tick_vh,
				    NULL);
	if (ret) {
		pr_err("register scheduler_tick vh failed: %d\n", ret);
		misc_deregister(&xr_freq_trace_misc);
		return ret;
	}
	return 0;
}

static void __exit xr_ip_freq_trace_exit(void)
{
	atomic_set(&g_exiting, 1);
	misc_deregister(&xr_freq_trace_misc);
	XRING_VH_UNREGISTER_DBG(android_vh_scheduler_tick, xr_ip_freq_sched_tick_vh,
				NULL);
	tracepoint_synchronize_unregister();
	cancel_delayed_work_sync(&g_freq_dwork);
}

module_init(xr_ip_freq_trace_init);
module_exit(xr_ip_freq_trace_exit);

MODULE_DESCRIPTION("XRING O1 IP frequency and BCL tracepoint sampler");
MODULE_LICENSE("GPL v2");
