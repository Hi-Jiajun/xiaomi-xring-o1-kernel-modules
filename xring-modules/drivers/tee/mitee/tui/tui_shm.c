// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2023 XiaoMi, Inc.
 * All Rights Reserved.
 */

#include <linux/anon_inodes.h>
#include <linux/file.h>
#include <linux/idr.h>
#include <linux/refcount.h>
#include <linux/string.h>
#include <linux/vmalloc.h>
#include <linux/mm.h>

#include "mitee_tui.h"
#include "tui_shm.h"

static struct idr g_tui_idr;
static struct mutex g_tui_mutex;

int tui_shm_init(void)
{
	idr_init(&g_tui_idr);
	mutex_init(&g_tui_mutex);
	return 0;
}

int tui_shm_deinit(void)
{
	struct tui_shm *shm;
	int id;

	mutex_lock(&g_tui_mutex);
	idr_for_each_entry(&g_tui_idr, shm, id) {
		idr_remove(&g_tui_idr, id);
		shm->id = 0;
		if (refcount_dec_and_test(&shm->refcount)) {
			vfree(shm->vaddr);
			kfree(shm);
		}
	}
	idr_destroy(&g_tui_idr);
	mutex_unlock(&g_tui_mutex);
	mutex_destroy(&g_tui_mutex);
	return 0;
}

struct tui_shm *tui_shm_alloc(size_t size, u32 flags)
{
	int ret = 0;
	struct tui_shm *shm = NULL;
	uint8_t *page_buf = NULL;
	size_t aligned_size;

	if (!(flags & TUI_SHM_MAPPED)) {
		tui_dev_err(-EINVAL, "shm flags is invalid");
		return ERR_PTR(-EINVAL);
	}

	aligned_size = PAGE_ALIGN(size);
	if (!size || !aligned_size) {
		tui_dev_err(-EINVAL, "size is invalid");
		return ERR_PTR(-EINVAL);
	}

	shm = kzalloc(sizeof(*shm), GFP_KERNEL);
	if (!shm) {
		tui_dev_err(-ENOMEM, "fail to kzalloc shm");
		return ERR_PTR(-ENOMEM);
	}

	shm->flags = flags | TUI_SHM_USER_MAPPED;

	page_buf = (uint8_t *)vmalloc_user(aligned_size);
	if (!page_buf) {
		tui_dev_err(-ENOMEM, "fail to vmalloc_user page, size:%zu", aligned_size);
		ret = -ENOMEM;
		goto err_alloc_mem;
	}

	shm->vaddr = page_buf;
	shm->size = aligned_size;
	refcount_set(&shm->refcount, 1);

	mutex_lock(&g_tui_mutex);
	shm->id = idr_alloc(&g_tui_idr, shm, 1, 0, GFP_KERNEL);
	mutex_unlock(&g_tui_mutex);
	if (shm->id < 0) {
		tui_dev_err(-EINVAL, "fail to idr_alloc shm id");
		ret = -EINVAL;
		goto err_alloc_id;
	}
	tui_dev_devel("shm alloc shm->id:%d, size:%lu\n", shm->id, shm->size);

	return shm;

err_alloc_id:
	vfree(page_buf);
err_alloc_mem:
	kfree(shm);

	return ERR_PTR(ret);
}


void tui_shm_put(struct tui_shm *shm)
{
	if (!shm || IS_ERR(shm))
		return;
	if (refcount_dec_and_test(&shm->refcount)) {
		vfree(shm->vaddr);
		kfree(shm);
	}
}

void tui_shm_free(struct tui_shm *shm)
{
	bool drop_idr_ref = false;

	if (!shm || IS_ERR(shm))
		return;

	mutex_lock(&g_tui_mutex);
	if ((shm->flags & TUI_SHM_USER_MAPPED) && shm->id > 0 &&
	    idr_find(&g_tui_idr, shm->id) == shm) {
		tui_dev_info("free shm, name=%s\n", shm->name);
		tui_dev_devel("shm remove, shm->id:%d, fd=%d\n", shm->id, shm->fd);
		idr_remove(&g_tui_idr, shm->id);
		shm->id = 0;
		drop_idr_ref = true;
	}
	mutex_unlock(&g_tui_mutex);

	if (drop_idr_ref)
		tui_shm_put(shm);
}

struct tui_shm *tui_shm_remove_byid(int id)
{
	struct tui_shm *shm;

	if (id <= 0)
		return ERR_PTR(-EINVAL);

	mutex_lock(&g_tui_mutex);
	shm = idr_remove(&g_tui_idr, id);
	if (shm)
		shm->id = 0;
	mutex_unlock(&g_tui_mutex);

	return shm ? shm : ERR_PTR(-EINVAL);
}

static int tui_shm_fop_release(struct inode *inode, struct file *filp)
{
	struct tui_shm *shm = (struct tui_shm *)filp->private_data;

	tui_dev_info("release fd, name=%s\n",
			shm ? (char *)shm->name : "NULL");
	filp->private_data = NULL;
	tui_shm_put(shm);
	return 0;
}

static int tui_shm_fop_mmap(struct file *filp, struct vm_area_struct *vma)
{
	int res = 0;
	struct tui_shm *shm = filp->private_data;
	unsigned long size = vma->vm_end - vma->vm_start;
	unsigned long max_pages;

	if (!shm || !shm->vaddr || size == 0)
		return -EINVAL;

	tui_dev_devel("size:%zu, shm->size:%zu, shm->flags:%d, shm->id:%d\n",
				  size, shm->size, shm->flags, shm->id);

	if (!(shm->flags & TUI_SHM_USER_MAPPED)) {
		tui_dev_err(-EINVAL, "shm flags is invalid");
		return -EINVAL;
	}

	/* Overflow-safe bounds check against allocated vmalloc pages */
	max_pages = shm->size >> PAGE_SHIFT;
	if (vma->vm_pgoff > max_pages || vma_pages(vma) > max_pages - vma->vm_pgoff) {
		tui_dev_err(-EINVAL, "vma size is over shm_size, error");
		return -EINVAL;
	}

	res = remap_vmalloc_range(vma, (void *)shm->vaddr, vma->vm_pgoff);
	if (res < 0) {
		tui_dev_err(-EINVAL, "mmap: remap failed with error");
		return -ENOMEM;
	}

	return res;
}

static const struct file_operations tui_shm_fops = {
	.owner = THIS_MODULE,
	.release = tui_shm_fop_release,
	.mmap = tui_shm_fop_mmap,
};

int tui_shm_create_fd(uint8_t *name, struct tui_shm *shm)
{
	int fd = -1;

	mutex_lock(&g_tui_mutex);

	if (!shm || !(shm->flags & TUI_SHM_USER_MAPPED) || (name == NULL) ||
	    strnlen((const char *)name, TUI_SHM_NAME_LENTH) == 0) {
		tui_dev_err(-EINVAL, "shm flags or name is invalid");
		mutex_unlock(&g_tui_mutex);
		return -EINVAL;
	}
	strscpy((char *)shm->name, (const char *)name, sizeof(shm->name));
	refcount_inc(&shm->refcount);
	fd = anon_inode_getfd((const char *)shm->name, &tui_shm_fops, shm, O_RDWR);
	if (fd < 0) {
		tui_dev_err(-EINVAL, "failed to create anon fd, err=%d", fd);
		mutex_unlock(&g_tui_mutex);
		tui_shm_put(shm);
		return -ENOMEM;
	}
	shm->fd = fd;

	mutex_unlock(&g_tui_mutex);
	return fd;
}

int tui_shm_alloc_file(const uint8_t *name, size_t size, u32 flags,
		       struct tui_shm **out_shm, struct file **out_file,
		       int32_t *out_id, int32_t *out_fd)
{
	struct tui_shm *shm;
	struct file *file;
	uint8_t *page_buf;
	size_t aligned_size;
	int fd, id;

	if (!out_shm || !out_file || !out_id || !out_fd ||
	    !(flags & TUI_SHM_MAPPED) || !name ||
	    strnlen((const char *)name, TUI_SHM_NAME_LENTH) == 0) {
		tui_dev_err(-EINVAL, "shm flags or name is invalid");
		return -EINVAL;
	}

	aligned_size = PAGE_ALIGN(size);
	if (!size || !aligned_size) {
		tui_dev_err(-EINVAL, "size is invalid");
		return -EINVAL;
	}

	shm = kzalloc(sizeof(*shm), GFP_KERNEL);
	if (!shm)
		return -ENOMEM;

	page_buf = (uint8_t *)vmalloc_user(aligned_size);
	if (!page_buf) {
		kfree(shm);
		return -ENOMEM;
	}

	shm->flags = flags | TUI_SHM_USER_MAPPED;
	shm->vaddr = page_buf;
	shm->size = aligned_size;
	strscpy((char *)shm->name, (const char *)name, sizeof(shm->name));

	fd = get_unused_fd_flags(O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		vfree(page_buf);
		kfree(shm);
		return fd;
	}

	/* Hold two references before publishing: one for IDR, one for anon file */
	refcount_set(&shm->refcount, 2);
	file = anon_inode_getfile((const char *)shm->name, &tui_shm_fops, shm, O_RDWR);
	if (IS_ERR(file)) {
		int err = PTR_ERR(file);

		put_unused_fd(fd);
		vfree(page_buf);
		kfree(shm);
		return err;
	}
	shm->fd = fd;

	mutex_lock(&g_tui_mutex);
	id = idr_alloc(&g_tui_idr, shm, 1, 0, GFP_KERNEL);
	if (id >= 0)
		shm->id = id;
	mutex_unlock(&g_tui_mutex);

	if (id < 0) {
		tui_dev_err(-EINVAL, "fail to idr_alloc shm id");
		fput(file);
		tui_shm_put(shm);
		put_unused_fd(fd);
		return -EINVAL;
	}

	*out_shm = shm;
	*out_file = file;
	*out_id = id;
	*out_fd = fd;
	return 0;
}

void tui_shm_delete_fd(uint8_t *name, int fd)
{
	mutex_lock(&g_tui_mutex);
	tui_dev_info("not release fd, and close fd in userspace, name=%s\n",
			name ? (char *)name : "NULL");
	mutex_unlock(&g_tui_mutex);
}

struct tui_shm *tui_shm_get_data_byid(int id)
{
	struct tui_shm *shm = NULL;

	mutex_lock(&g_tui_mutex);

	shm = idr_find(&g_tui_idr, id);
	if (!shm || !refcount_inc_not_zero(&shm->refcount)) {
		tui_dev_err(-EINVAL, "failed to get data by anonid, err=%d", id);
		shm = ERR_PTR(-EINVAL);
	}

	mutex_unlock(&g_tui_mutex);
	return shm;
}
