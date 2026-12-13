// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2022-2023, X-Ring technologies Inc., All rights reserved.
 */

#include "mdr_print.h"
#include <linux/slab.h>
#include <linux/fs.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <soc/xring/logbuf.h>
#include "dt-bindings/xring/platform-specific/dfx_memory_layout.h"

#include "mdr.h"

static int proc_show(struct seq_file *m, void *v)
{
	return 0;
}

static int mdr_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_show, NULL);
}

static ssize_t mdr_read(struct file *file, char __user *buf, size_t size, loff_t *ppos)
{
	u64 log_addr = get_logbuf_addr();
	u64 dfx_reservedmem_addr = get_dfx_reservedmem_addr();
	const size_t part1_size = DFX_RESERVED_MEM_SIZE;
	const size_t part2_size = KERNELLOGSIZE;
	const size_t total_size = part1_size + part2_size;
	size_t pos, remain, copied = 0;

	if (ppos == NULL || *ppos < 0) {
		pr_err("ppos is invalid\n");
		return -EINVAL;
	}

	if (buf == NULL) {
		pr_err("buf is null\n");
		return -EINVAL;
	}

	if (log_addr == 0 || dfx_reservedmem_addr == 0) {
		pr_err("mdr buffer address is null\n");
		return -EINVAL;
	}

	if (size == 0 || (u64)*ppos >= total_size)
		return 0;

	pos = (size_t)*ppos;
	remain = min_t(size_t, size, total_size - pos);

	if (pos < part1_size) {
		size_t n1 = min_t(size_t, remain, part1_size - pos);

		if (copy_to_user(buf, (const char *)(uintptr_t)dfx_reservedmem_addr + pos, n1)) {
			pr_err("copy to user failed\n");
			return -EFAULT;
		}
		buf += n1;
		pos += n1;
		remain -= n1;
		copied += n1;
	}

	if (remain > 0) {
		size_t off2 = pos - part1_size;

		if (copy_to_user(buf, (const char *)(uintptr_t)log_addr + off2, remain)) {
			pr_err("copy to user failed\n");
			return -EFAULT;
		}
		copied += remain;
	}

	*ppos += copied;
	return (ssize_t)copied;
}

static const struct proc_ops mdr_proc_fops = {
	.proc_open      = mdr_open,
	.proc_read      = mdr_read,
	.proc_release   = single_release,
};

int mdr_dump_node_init(void)
{
	struct proc_dir_entry *de;

	de = proc_create(MDR_DUMP_NODE, 0440, NULL, &mdr_proc_fops);
	if (!de) {
		pr_err("mdr proc created failed\n");
		return -ENOENT;
	}

	return 0;
}
