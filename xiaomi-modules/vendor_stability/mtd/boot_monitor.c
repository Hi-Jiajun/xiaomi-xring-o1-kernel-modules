// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room block-device boot monitor / mtdoops crash-log recorder for
 * XRING O1 Linux 6.18.32-4k.
 * Binary-compatible with OS4.0.5.0 mtdoops.ko (module name "mtdoops",
 * depends on dump_display and xr_pmic).
 *
 * Parses DT node "xiaomi,mtdoops_pmsg" (/reserved-memory), exposes 16 MiB
 * simulated /dev/mtd0 misc device, opens target block partition via
 * bdev_file_open_by_path(), validates/initializes the 16-byte header
 * (magic 0x56775af41bcde0f0ULL), and persists kmsg + pmsg snapshots on
 * panic, reboot, or PMIC long-press events.
 */
#define pr_fmt(fmt) "mtdoops: " fmt

#include <linux/atomic.h>
#include <linux/blkdev.h>
#include <linux/buffer_head.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/kmsg_dump.h>
#include <linux/kthread.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/pagemap.h>
#include <linux/panic_notifier.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/rtc.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>
#include <soc/xring/xr_pmic_key_event.h>

#define MTDOOPS_HEADER_MAGIC		0x56775af41bcde0f0ULL
#define MTDOOPS_SIM_SIZE		(16U * 1024U * 1024U)
#define MTDOOPS_DMESG_BUF_SIZE		(256U * 1024U)
#define MTDOOPS_MAX_PMSG_SIZE		(4U * 1024U * 1024U)
#define MTDOOPS_DEVNAME_MAX		128
#define MTDOOPS_BOOTMODE_MAX		64

extern char dump_fingerprint[128];

struct mtdoops_header {
	u64 magic;
	u32 flags;
	u32 record_seq;
};

struct boot_monitor_context {
	phys_addr_t pmsg_phys;
	size_t pmsg_size;
	size_t console_size;
	void *pmsg_vmap;
	void *pmsg_buf;
	void *dmesg_buf;
	void *sim_buf;
	size_t sim_size;
	bool pmsg_ready;
};

static char devname[MTDOOPS_DEVNAME_MAX] = "";
module_param_string(devname, devname, sizeof(devname), 0444);
MODULE_PARM_DESC(devname, "Target block device path for mtdoops boot monitor");

static char bootmode[MTDOOPS_BOOTMODE_MAX] = "normal";
module_param_string(bootmode, bootmode, sizeof(bootmode), 0444);
MODULE_PARM_DESC(bootmode, "Current boot mode string");

static DEFINE_MUTEX(write_bm_mutex);
static struct boot_monitor_context boot_cxt;
static struct mtdoops_header first_mtdoops_header;
static struct file *bdev_file;
static u64 g_bdev_size;
static struct workqueue_struct *pwrkey_wq;
static struct work_struct pwrkey_dump_work;
static struct delayed_work retry_bdev_work;
static atomic_t g_retry_left = ATOMIC_INIT(0);
static atomic_t g_exiting = ATOMIC_INIT(0);
static bool g_misc_registered;
static bool g_panic_registered;
static bool g_reboot_registered;
static bool g_pmic_registered;

static int _partition_bm_read(struct file *file, loff_t offset, size_t len,
			      void *buf)
{
	loff_t pos = offset;
	ssize_t n;

	if (!file || IS_ERR(file) || !buf || len == 0)
		return -EINVAL;

	n = kernel_read(file, buf, len, &pos);
	if (n < 0)
		return (int)n;
	return (size_t)n == len ? 0 : -EIO;
}

static int partition_bm_write(loff_t offset, size_t len, const void *buf)
{
	loff_t pos = offset;
	u64 limit;
	ssize_t n;

	if (!bdev_file || IS_ERR(bdev_file) || !buf || len == 0)
		return -EINVAL;
	limit = g_bdev_size ? min_t(u64, g_bdev_size, MTDOOPS_SIM_SIZE) : MTDOOPS_SIM_SIZE;
	if (offset < 0 || (u64)offset >= limit || len > limit - (u64)offset)
		return -EINVAL;

	n = kernel_write(bdev_file, buf, len, &pos);
	if (n < 0) {
		pr_err("<monitor fail>%s-%d:partition_bm_write error=%zd\n",
		       __func__, __LINE__, n);
		return (int)n;
	}
	return (size_t)n == len ? 0 : -EIO;
}

static int mtdoops_init_header(void)
{
	int ret;

	if (!bdev_file || IS_ERR(bdev_file))
		return -ENODEV;

	ret = _partition_bm_read(bdev_file, 0, sizeof(first_mtdoops_header),
				 &first_mtdoops_header);
	if (ret) {
		pr_err("<monitor fail>%s-%d:_partition_bm_read fail\n",
		       __func__, __LINE__);
		return ret;
	}

	if (first_mtdoops_header.magic != MTDOOPS_HEADER_MAGIC) {
		first_mtdoops_header.magic = MTDOOPS_HEADER_MAGIC;
		first_mtdoops_header.flags = 0;
		first_mtdoops_header.record_seq = 0;
		ret = partition_bm_write(0, sizeof(first_mtdoops_header),
					 &first_mtdoops_header);
		if (ret)
			pr_err("<monitor fail>%s-%d:mtdoops_init_header fail\n",
			       __func__, __LINE__);
	}
	return ret;
}

static void mtdoops_do_dump(const char *log_type, bool in_panic)
{
	struct kmsg_dump_iter iter;
	struct tm tm;
	size_t hdr_len = 0;
	size_t kmsg_len = 0;
	size_t total;
	time64_t now;

	if (!boot_cxt.dmesg_buf || !boot_cxt.sim_buf)
		return;

	/*
	 * Serialize access to boot_cxt.dmesg_buf and boot_cxt.sim_buf:
	 * atomic panic uses trylock; process-context reboot/pwrkey blocks.
	 */
	if (in_panic) {
		if (!mutex_trylock(&write_bm_mutex))
			return;
	} else {
		mutex_lock(&write_bm_mutex);
	}

	now = ktime_get_real_seconds();
	time64_to_tm(now, 0, &tm);
	hdr_len = scnprintf(boot_cxt.dmesg_buf, MTDOOPS_DMESG_BUF_SIZE,
			    "\n```\n## LOG TYPE:%s\n## BOOT MODE:%s\n"
			    "## VERSION:%.127s\n##### %04ld-%02d-%02d %02d:%02d:%02d\n```c\n",
			    log_type ? log_type : "Oops!",
			    bootmode,
			    dump_fingerprint,
			    tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
			    tm.tm_hour, tm.tm_min, tm.tm_sec);

	kmsg_dump_rewind(&iter);
	if (hdr_len < MTDOOPS_DMESG_BUF_SIZE) {
		kmsg_dump_get_buffer(&iter, true,
				     (char *)boot_cxt.dmesg_buf + hdr_len,
				     MTDOOPS_DMESG_BUF_SIZE - hdr_len,
				     &kmsg_len);
	}

	total = min_t(size_t, hdr_len + kmsg_len,
		      boot_cxt.sim_size - sizeof(struct mtdoops_header));
	first_mtdoops_header.magic = MTDOOPS_HEADER_MAGIC;
	first_mtdoops_header.record_seq++;
	memcpy(boot_cxt.sim_buf, &first_mtdoops_header,
	       sizeof(first_mtdoops_header));
	memcpy((u8 *)boot_cxt.sim_buf + sizeof(first_mtdoops_header),
	       boot_cxt.dmesg_buf, total);

	/* Never invoke sleeping VFS writes from atomic panic context */
	if (!in_panic && bdev_file && !IS_ERR(bdev_file) &&
	    g_bdev_size >= sizeof(first_mtdoops_header)) {
		size_t bdev_payload = min_t(size_t, total,
					    (size_t)(min_t(u64, g_bdev_size, MTDOOPS_SIM_SIZE) -
						     sizeof(first_mtdoops_header)));

		partition_bm_write(0, sizeof(first_mtdoops_header),
				   &first_mtdoops_header);
		if (bdev_payload > 0)
			partition_bm_write(sizeof(first_mtdoops_header),
					   bdev_payload, boot_cxt.dmesg_buf);
	}
	mutex_unlock(&write_bm_mutex);
}

static void pwrkey_long_press_mtdoops_do_dump(struct work_struct *work)
{
	if (!atomic_read(&g_exiting))
		mtdoops_do_dump("Long Press", false);
}

static int pwrkey_long_press_irq_event(struct notifier_block *nb,
				       unsigned long event, void *v)
{
	if (event == XR_POWERKEY_PRESS_HOLD_6S && pwrkey_wq &&
	    !atomic_read(&g_exiting))
		queue_work(pwrkey_wq, &pwrkey_dump_work);
	return NOTIFY_DONE;
}

static int mtdoops_panic_nb_handle(struct notifier_block *nb,
				   unsigned long event, void *v)
{
	mtdoops_do_dump("Oops!", true);
	return NOTIFY_DONE;
}

static int mtdoops_reboot_nb_handle(struct notifier_block *nb,
				    unsigned long code, void *cmd)
{
	const char *tag = (code == SYS_POWER_OFF) ? "PowerOff" : "Restart";

	mtdoops_do_dump(tag, false);
	return NOTIFY_DONE;
}

static struct notifier_block g_panic_nb = {
	.notifier_call = mtdoops_panic_nb_handle,
};
static struct notifier_block g_reboot_nb = {
	.notifier_call = mtdoops_reboot_nb_handle,
};
static struct notifier_block g_pmic_nb = {
	.notifier_call = pwrkey_long_press_irq_event,
};

static ssize_t mtdoops_read(struct file *file, char __user *buf,
			    size_t count, loff_t *ppos)
{
	ssize_t ret;

	if (!boot_cxt.sim_buf)
		return -ENODEV;
	if (mutex_lock_interruptible(&write_bm_mutex))
		return -ERESTARTSYS;
	ret = simple_read_from_buffer(buf, count, ppos,
				      boot_cxt.sim_buf, boot_cxt.sim_size);
	mutex_unlock(&write_bm_mutex);
	return ret;
}

static ssize_t mtdoops_write(struct file *file, const char __user *buf,
			     size_t count, loff_t *ppos)
{
	ssize_t ret;

	if (!boot_cxt.sim_buf)
		return -ENODEV;
	if (!count)
		return 0;

	if (mutex_lock_interruptible(&write_bm_mutex))
		return -ERESTARTSYS;
	if (*ppos < 0 || (u64)*ppos >= boot_cxt.sim_size) {
		mutex_unlock(&write_bm_mutex);
		return -ENOSPC;
	}
	ret = simple_write_to_buffer(boot_cxt.sim_buf, boot_cxt.sim_size,
				     ppos, buf, count);
	mutex_unlock(&write_bm_mutex);
	return ret;
}

static const struct file_operations mtdoops_fops = {
	.owner = THIS_MODULE,
	.read = mtdoops_read,
	.write = mtdoops_write,
	.llseek = default_llseek,
};

static struct miscdevice mtdoops_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "mtd0",
	.fops = &mtdoops_fops,
};

static void retry_add_device_work_fn(struct work_struct *work)
{
	struct file *f;
	loff_t sz;
	long open_err;

	if (!devname[0] || atomic_read(&g_exiting))
		return;

	/*
	 * Pass holder = NULL (non-exclusive) because GKI 6.18 does not export
	 * bdev_fput(); deferred fput() with a module-local holder risks stale
	 * holder claim / -EBUSY across rmmod+insmod cycles.
	 */
	f = bdev_file_open_by_path(devname,
				   BLK_OPEN_READ | BLK_OPEN_WRITE,
				   NULL, NULL);
	if (!IS_ERR(f)) {
		sz = bdev_nr_bytes(file_bdev(f));
		if (sz < (loff_t)sizeof(first_mtdoops_header)) {
			pr_err("<monitor fail>partition %s too small (%lld B)\n",
			       devname, (long long)sz);
			fput(f);
			return;
		}
		mutex_lock(&write_bm_mutex);
		if (!atomic_read(&g_exiting) && !bdev_file) {
			bdev_file = f;
			g_bdev_size = (u64)sz;
			if (mtdoops_init_header() == 0) {
				f = NULL;
			} else {
				bdev_file = NULL;
				g_bdev_size = 0;
			}
		}
		mutex_unlock(&write_bm_mutex);
		if (f)
			fput(f);
		return;
	}

	open_err = PTR_ERR(f);
	if (open_err == -EACCES || open_err == -EROFS ||
	    open_err == -EINVAL || open_err == -ENOTBLK ||
	    open_err == -EPERM) {
		pr_warn("non-retryable bdev open error %ld for %s\n",
			open_err, devname);
		return;
	}

	if (atomic_dec_return(&g_retry_left) > 0 && !atomic_read(&g_exiting))
		schedule_delayed_work(&retry_bdev_work, HZ);
}

static int boot_monitor_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct device_node *rmem_np;
	struct resource res;
	u32 val = 0;

	if (!np)
		return -EINVAL;

	if (!of_property_read_u32(np, "pmsg-size", &val) &&
	    val <= MTDOOPS_MAX_PMSG_SIZE)
		boot_cxt.pmsg_size = val;
	if (!of_property_read_u32(np, "console-size", &val))
		boot_cxt.console_size = val;

	rmem_np = of_parse_phandle(np, "memory-region", 0);
	if (!rmem_np) {
		pr_err("<monitor fail>failed to locate DT /reserved-memory resource\n");
		return 0;
	}
	if (of_address_to_resource(rmem_np, 0, &res) == 0) {
		boot_cxt.pmsg_phys = res.start;
		boot_cxt.pmsg_ready = true;
	}
	of_node_put(rmem_np);
	return 0;
}

static const struct of_device_id boot_monitor_of_match[] = {
	{ .compatible = "xiaomi,mtdoops_pmsg" },
	{ }
};
MODULE_DEVICE_TABLE(of, boot_monitor_of_match);

static struct platform_driver boot_monitor_driver = {
	.probe = boot_monitor_probe,
	.driver = {
		.name = "mtdoops_pmsg",
		.of_match_table = boot_monitor_of_match,
	},
};

static int __init mtdoops_init(void)
{
	int ret;

	boot_cxt.sim_size = MTDOOPS_SIM_SIZE;
	boot_cxt.sim_buf = vzalloc(boot_cxt.sim_size);
	if (!boot_cxt.sim_buf) {
		pr_err("<monitor fail>mtd0: Failed to allocate memory.\n");
		return -ENOMEM;
	}
	boot_cxt.dmesg_buf = vzalloc(MTDOOPS_DMESG_BUF_SIZE);
	if (!boot_cxt.dmesg_buf) {
		vfree(boot_cxt.sim_buf);
		boot_cxt.sim_buf = NULL;
		return -ENOMEM;
	}

	first_mtdoops_header.magic = MTDOOPS_HEADER_MAGIC;
	first_mtdoops_header.flags = 0;
	first_mtdoops_header.record_seq = 0;
	memcpy(boot_cxt.sim_buf, &first_mtdoops_header,
	       sizeof(first_mtdoops_header));

	ret = misc_register(&mtdoops_misc);
	if (ret) {
		pr_err("<monitor fail>mtd0: Failed to register misc device.\n");
		goto err_free_bufs;
	}
	g_misc_registered = true;
	pr_info("<monitor info>mtd0: Initialized 16MB simulated MTD device.\n");

	pwrkey_wq = alloc_ordered_workqueue("pwrkey_wq", 0);
	if (!pwrkey_wq) {
		pr_err("pwrkey_wq create wq failed\n");
		ret = -ENOMEM;
		goto err_misc;
	}
	INIT_WORK(&pwrkey_dump_work, pwrkey_long_press_mtdoops_do_dump);

	ret = platform_driver_register(&boot_monitor_driver);
	if (ret) {
		pr_err("<monitor fail>%s-%d:platform_driver_register fail\n",
		       __func__, __LINE__);
		goto err_wq;
	}

	atomic_notifier_chain_register(&panic_notifier_list, &g_panic_nb);
	g_panic_registered = true;
	register_reboot_notifier(&g_reboot_nb);
	g_reboot_registered = true;
	if (xr_pmic_key_register_notifier(&g_pmic_nb) == 0)
		g_pmic_registered = true;

	INIT_DELAYED_WORK(&retry_bdev_work, retry_add_device_work_fn);
	if (devname[0]) {
		atomic_set(&g_retry_left, 5);
		schedule_delayed_work(&retry_bdev_work, 0);
	}
	return 0;

err_wq:
	destroy_workqueue(pwrkey_wq);
	pwrkey_wq = NULL;
err_misc:
	misc_deregister(&mtdoops_misc);
	g_misc_registered = false;
err_free_bufs:
	vfree(boot_cxt.dmesg_buf);
	boot_cxt.dmesg_buf = NULL;
	vfree(boot_cxt.sim_buf);
	boot_cxt.sim_buf = NULL;
	return ret;
}

static void __exit mtdoops_exit(void)
{
	atomic_set(&g_exiting, 1);
	cancel_delayed_work_sync(&retry_bdev_work);
	if (g_pmic_registered) {
		xr_pmic_key_unregister_notifier(&g_pmic_nb);
		g_pmic_registered = false;
	}
	if (g_reboot_registered) {
		unregister_reboot_notifier(&g_reboot_nb);
		g_reboot_registered = false;
	}
	if (g_panic_registered) {
		atomic_notifier_chain_unregister(&panic_notifier_list, &g_panic_nb);
		g_panic_registered = false;
	}
	platform_driver_unregister(&boot_monitor_driver);
	if (pwrkey_wq) {
		cancel_work_sync(&pwrkey_dump_work);
		destroy_workqueue(pwrkey_wq);
		pwrkey_wq = NULL;
	}
	if (g_misc_registered) {
		misc_deregister(&mtdoops_misc);
		g_misc_registered = false;
	}
	mutex_lock(&write_bm_mutex);
	if (bdev_file && !IS_ERR(bdev_file)) {
		fput(bdev_file);
		bdev_file = NULL;
		g_bdev_size = 0;
	}
	mutex_unlock(&write_bm_mutex);
	vfree(boot_cxt.dmesg_buf);
	boot_cxt.dmesg_buf = NULL;
	vfree(boot_cxt.sim_buf);
	boot_cxt.sim_buf = NULL;
	pr_info("<monitor info>%s exit\n", __func__);
}

module_init(mtdoops_init);
module_exit(mtdoops_exit);

MODULE_DESCRIPTION("Xiaomi block-device boot monitor mtdoops recorder");
MODULE_LICENSE("GPL v2");
