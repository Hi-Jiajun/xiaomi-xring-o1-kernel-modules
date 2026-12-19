// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2015-2021, Linaro Limited
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": [%s %d] " fmt, __func__, __LINE__

#include <linux/device.h>
#include <linux/dcache.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/thread_info.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/kernel.h>
#include <crypto/hash.h>
#include <crypto/sha2.h>

#include <tee_drv.h>
#include <xring_k4_logic.h>
#include "optee_bench.h"
#include "optee_private.h"
#include "tee_bench.h"
#include "tee/tee_private.h"

#define UUID_MAX_STR_LEN			255U
#define CLIENT_VAL_LEN				4U

void optee_cq_wait_init(struct optee_call_queue *cq,
			struct optee_call_waiter *w)
{
	/*
	 * We're preparing to make a call to secure world. In case we can't
	 * allocate a thread in secure world we'll end up waiting in
	 * optee_cq_wait_for_completion().
	 *
	 * Normally if there's no contention in secure world the call will
	 * complete and we can cleanup directly with optee_cq_wait_final().
	 */
	mutex_lock(&cq->mutex);

	/*
	 * We add ourselves to the queue, but we don't wait. This
	 * guarantees that we don't lose a completion if secure world
	 * returns busy and another thread just exited and try to complete
	 * someone.
	 */
	init_completion(&w->c);
	list_add_tail(&w->list_node, &cq->waiters);

	mutex_unlock(&cq->mutex);
}

void optee_cq_wait_for_completion(struct optee_call_queue *cq,
				  struct optee_call_waiter *w)
{
	wait_for_completion(&w->c);

	mutex_lock(&cq->mutex);

	/* Move to end of list to get out of the way for other waiters */
	list_del(&w->list_node);
	reinit_completion(&w->c);
	list_add_tail(&w->list_node, &cq->waiters);

	mutex_unlock(&cq->mutex);
}

static void optee_cq_complete_one(struct optee_call_queue *cq)
{
	struct optee_call_waiter *w = NULL;

	list_for_each_entry(w, &cq->waiters, list_node) {
		if ((w != NULL) && (!completion_done(&w->c))) {
			complete(&w->c);
			break;
		}
	}
}

void optee_cq_wait_final(struct optee_call_queue *cq,
			 struct optee_call_waiter *w)
{
	/*
	 * We're done with the call to secure world. The thread in secure
	 * world that was used for this call is now available for some
	 * other task to use.
	 */
	mutex_lock(&cq->mutex);

	/* Get out of the list */
	list_del(&w->list_node);

	/* Wake up one eventual waiting task */
	optee_cq_complete_one(cq);

	/*
	 * If we're completed we've got a completion from another task that
	 * was just done with its call to secure world. Since yet another
	 * thread now is available in secure world wake up another eventual
	 * waiting task.
	 */
	if (completion_done(&w->c))
		optee_cq_complete_one(cq);

	mutex_unlock(&cq->mutex);
}

/* Requires the filpstate mutex to be held */
static struct optee_session *find_session(struct optee_context_data *ctxdata,
					  u32 session_id)
{
	struct optee_session *sess;

	list_for_each_entry(sess, &ctxdata->sess_list, list_node)
		if (sess->session_id == session_id)
			return sess;
	pr_err("session is null\n");
	return NULL;
}

#if 0
struct tee_shm *optee_get_msg_arg(struct tee_context *ctx, size_t num_params,
								  struct optee_msg_arg **msg_arg)
{
	struct optee *optee = tee_get_drvdata(ctx->teedev);
	size_t sz = OPTEE_MSG_GET_ARG_SIZE(num_params);
	struct tee_shm *shm;
	struct optee_msg_arg *ma;

	/*
	 * rpc_arg_count is set to the number of allocated parameters in
	 * the RPC argument struct if a second MSG arg struct is expected.
	 * The second arg struct will then be used for RPC.
	 */
	if (optee->rpc_arg_count)
		sz += OPTEE_MSG_GET_ARG_SIZE(optee->rpc_arg_count);

	shm = tee_shm_alloc(ctx, sz, TEE_SHM_MAPPED | TEE_SHM_PRIV);
	if (IS_ERR(shm))
		return shm;

	ma = tee_shm_get_va(shm, 0);
	if (IS_ERR(ma)) {
		tee_shm_free(shm);
		return (void *)ma;
	}

	memset(ma, 0, OPTEE_MSG_GET_ARG_SIZE(num_params));
	ma->num_params = num_params;
	*msg_arg = ma;

	return shm;
}
#endif

static struct file *mitee_get_mm_exe_file(struct mm_struct *mm)
{
	struct file *exe_file;

	if (!mm)
		return NULL;
	rcu_read_lock();
	exe_file = get_file_rcu(&mm->exe_file);
	rcu_read_unlock();
	return exe_file;
}

static struct inode *mitee_real_file_inode(struct file *filp)
{
	struct inode *ino;

	if (!filp || !filp->f_path.dentry)
		return NULL;
	ino = file_inode(filp);
	if (ino && ino->i_sb && ino->i_sb->s_magic == OVERLAYFS_SUPER_MAGIC)
		ino = d_real_inode(filp->f_path.dentry);
	return ino;
}

static int ca_current_hash(char hash_hex[XRING_K4_MITEE_CA_HASH_HEX_LEN],
			   u32 clnt_login)
{
	struct mm_struct *mm;
	struct file *exe_file;
	struct inode *exe_inode;
	struct vm_area_struct *vma;
	unsigned long code_start = 0;
	u64 code_size = 0;
	u64 aligned_size = 0;
	u8 *code_buf = NULL;
	u8 digest[SHA256_DIGEST_SIZE];
	struct crypto_shash *tfm = NULL;
	struct shash_desc *desc = NULL;
	int rc = -ENOENT;

	memset(hash_hex, 0, XRING_K4_MITEE_CA_HASH_HEX_LEN);
	if (clnt_login == TEE_IOCTL_LOGIN_REE_KERNEL)
		return 0;

	mm = current->mm;
	if (!mm)
		return -EFAULT;

	exe_file = mitee_get_mm_exe_file(mm);
	if (!exe_file)
		return -EFAULT;
	exe_inode = mitee_real_file_inode(exe_file);
	if (!exe_inode) {
		fput(exe_file);
		return -EFAULT;
	}

	mmap_read_lock(mm);
	{
		VMA_ITERATOR(vmi, mm, 0);

		for_each_vma(vmi, vma) {
			struct inode *vma_ino;

			if (!(vma->vm_flags & VM_EXEC) || !vma->vm_file)
				continue;
			vma_ino = mitee_real_file_inode(vma->vm_file);
			if (!vma_ino || vma_ino != exe_inode)
				continue;
			code_start = vma->vm_start;
			code_size = (u64)(vma->vm_end - vma->vm_start);
			rc = 0;
			break;
		}
	}
	mmap_read_unlock(mm);
	fput(exe_file);

	if (rc)
		return rc;

	rc = xring_k4_mitee_align_code_size(code_size, &aligned_size);
	if (rc)
		return rc;

	code_buf = kmalloc(65536U, GFP_KERNEL);
	if (!code_buf)
		return -ENOMEM;

	tfm = crypto_alloc_shash("sha256", 0, 0);
	if (IS_ERR(tfm)) {
		rc = PTR_ERR(tfm);
		tfm = NULL;
		goto out_free_buf;
	}
	desc = kzalloc(sizeof(*desc) + crypto_shash_descsize(tfm), GFP_KERNEL);
	if (!desc) {
		rc = -ENOMEM;
		goto out_tfm;
	}
	desc->tfm = tfm;
	rc = crypto_shash_init(desc);
	if (rc)
		goto out_desc;

	{
		u64 off = 0;

		while (off < code_size) {
			u64 rem = code_size - off;
			size_t chunk = (rem > 65536ULL) ? 65536U : (size_t)rem;

			if (copy_from_user(code_buf,
					   (const void __user *)(code_start + off),
					   chunk) != 0) {
				rc = -EFAULT;
				goto out_desc;
			}
			rc = crypto_shash_update(desc, code_buf, (unsigned int)chunk);
			if (rc)
				goto out_desc;
			off += chunk;
		}
		if (aligned_size > code_size) {
			u64 pad_rem = aligned_size - code_size;

			while (pad_rem > 0) {
				size_t pad = (pad_rem > 65536ULL) ? 65536U : (size_t)pad_rem;

				memset(code_buf, 0, pad);
				rc = crypto_shash_update(desc, code_buf, (unsigned int)pad);
				if (rc)
					goto out_desc;
				pad_rem -= pad;
			}
		}
	}

	rc = crypto_shash_final(desc, digest);
	if (!rc) {
		bin2hex(hash_hex, digest, SHA256_DIGEST_SIZE);
		hash_hex[XRING_K4_MITEE_CA_HASH_HEX_LEN - 1] = '\0';
	}
out_desc:
	memzero_explicit(digest, sizeof(digest));
	kfree(desc);
out_tfm:
	crypto_free_shash(tfm);
out_free_buf:
	kfree(code_buf);
	return rc;
}

static int get_ca_path(char *ca_path, size_t *size)
{
	static const char kernel_path[] = "kernel";
	struct mm_struct *mm = current->mm;
	struct file *exe_file;
	char *tpath = NULL;
	char *path = NULL;
	size_t plen;

	if (!mm) {
		memcpy(ca_path, kernel_path, sizeof(kernel_path));
		*size = sizeof(kernel_path) - 1;
		return 0;
	}

	exe_file = mitee_get_mm_exe_file(mm);
	if (!exe_file) {
		memcpy(ca_path, kernel_path, sizeof(kernel_path));
		*size = sizeof(kernel_path) - 1;
		return 0;
	}

	tpath = kmalloc(MAX_TPATH_LEN, GFP_KERNEL);
	if (!tpath) {
		fput(exe_file);
		return -ENOMEM;
	}

	path = d_path(&exe_file->f_path, tpath, MAX_TPATH_LEN);
	if (IS_ERR(path)) {
		kfree(tpath);
		fput(exe_file);
		pr_err("get ca path error\n");
		return -EINVAL;
	}
	plen = strlen(path);
	if (plen == 0 || plen >= MAX_CA_PATH) {
		kfree(tpath);
		fput(exe_file);
		pr_err("ca path length invalid: %zu\n", plen);
		return -EINVAL;
	}

	memcpy(ca_path, path, plen + 1);
	*size = plen;
	kfree(tpath);
	fput(exe_file);
	return 0;
}

static int ca_path_to_msg_param(struct tee_context *ctx,
				u32 clnt_login,
				struct tee_shm **ca_shm,
				struct optee_msg_arg *msg_arg)
{
	u8 *temp_buf = NULL;
	phys_addr_t pa_addr = 0;
	int rc = 0;
	char ca_path[MAX_CA_PATH];
	char ca_hash[XRING_K4_MITEE_CA_HASH_HEX_LEN];
	size_t ca_path_size = 0;
	size_t total_len = 0;
	const char *hash_ptr = NULL;

	if (get_ca_path(ca_path, &ca_path_size) != 0) {
		pr_err("get ca name error\n");
		return -EINVAL;
	}

	if (clnt_login != TEE_IOCTL_LOGIN_REE_KERNEL) {
		rc = ca_current_hash(ca_hash, clnt_login);
		if (rc) {
			pr_err("ca_current_hash failed (%d)\n", rc);
			return rc;
		}
		hash_ptr = ca_hash;
		total_len = 8 + XRING_K4_MITEE_CA_HASH_HEX_LEN + ca_path_size;
	} else {
		total_len = 8 + ca_path_size;
	}

	*ca_shm = tee_shm_alloc(ctx, total_len, TEE_SHM_MAPPED);
	if (IS_ERR(*ca_shm)) {
		*ca_shm = NULL;
		pr_err("tee shm alloc error\n");
		return -EINVAL;
	}

	temp_buf = tee_shm_get_va(*ca_shm, 0);
	rc       = tee_shm_get_pa(*ca_shm, 0, &pa_addr);
	if (IS_ERR(temp_buf) || (rc != 0)) {
		pr_err("tee shm get va or pa fail");
		rc = -EINVAL;
		goto out;
	}

	rc = xring_k4_mitee_pack_ca_metadata(clnt_login, hash_ptr,
					     ca_path, ca_path_size,
					     temp_buf, total_len, &total_len);
	if (rc)
		goto out;

	msg_arg->params[1].u.tmem.shm_ref = (unsigned long)(*ca_shm);
	msg_arg->params[1].u.tmem.size = total_len;
	msg_arg->params[1].u.tmem.buf_ptr = pa_addr;
	return 0;

out:
	tee_shm_free(*ca_shm);
	*ca_shm = NULL;
	return rc;
}

static int get_uuid_str(const uint8_t *uuid, const uuid_t client_uuid,
						uint32_t clnt_login, char *name, uint32_t *name_len)
{
	char clnt_buf[CLIENT_VAL_LEN];

	/* name fill with two uuid */
	if (*name_len < (2 * sizeof(uuid_t) + CLIENT_VAL_LEN)) {
		pr_err("name len is to short");
		return -EINVAL;
	}

	memcpy(name, uuid, sizeof(uuid_t));
	memcpy(name + sizeof(uuid_t), (const void *)&client_uuid, sizeof(client_uuid));

	clnt_buf[0] = (clnt_login & 0xff000000) >> 24;
	clnt_buf[1] = (clnt_login & 0x00ff0000) >> 16;
	clnt_buf[2] = (clnt_login & 0x0000ff00) >> 8;
	clnt_buf[3] = (clnt_login & 0x000000ff);

	memcpy(name + 2 * sizeof(uuid_t), clnt_buf, sizeof(clnt_buf));
	*name_len = 2 * sizeof(uuid_t) + CLIENT_VAL_LEN;

	return 0;
}

static int uuid_to_msg_param(struct tee_context *ctx,
							 struct tee_shm **shm,
							 const uint8_t *uuid,
							 const uuid_t client_uuid,
							 uint32_t clnt_login,
							 struct optee_msg_arg *msg_arg)
{
	u8 *temp_buf = NULL;
	phys_addr_t pa_addr = 0;
	int rc = 0;
	/* add uuid + client uuid */
	char uuid_buf[UUID_MAX_STR_LEN] = { 0 };
	uint32_t uuid_buf_size = sizeof(uuid_buf);

	*shm = tee_shm_alloc(ctx, uuid_buf_size, TEE_SHM_MAPPED);
	if (IS_ERR(*shm)) {
		pr_err("tee shm alloc error\n");
		*shm = NULL;
		return -EINVAL;
	}

	temp_buf = tee_shm_get_va(*shm, 0);
	rc	   = tee_shm_get_pa(*shm, 0, &pa_addr);
	if (IS_ERR(temp_buf) || (rc != 0)) {
		pr_err("tee shm get va or pa fail");
		rc = -EINVAL;
		goto out;
	}

	rc = get_uuid_str(uuid, client_uuid, clnt_login, uuid_buf, &uuid_buf_size);
	if (rc < 0) {
		pr_err("get uuid fail");
		rc = -EINVAL;
		goto out;
	}

	memcpy(temp_buf, uuid_buf, uuid_buf_size);
	msg_arg->params[0].u.tmem.shm_ref = (unsigned long)(*shm);
	msg_arg->params[0].u.tmem.size = uuid_buf_size;
	msg_arg->params[0].u.tmem.buf_ptr = pa_addr;
	return 0;

out:
	tee_shm_free(*shm);
	*shm = NULL;
	return rc;
}

static int metadata_to_msg_param(struct tee_context *ctx,
	const struct tee_ioctl_open_session_arg *arg,
	struct optee_msg_arg *msg_arg, struct tee_shm **ca_shm,
	struct tee_shm **uuid_shm)
{
	int rc;
	uuid_t client_uuid;

	msg_arg->cmd = OPTEE_MSG_CMD_OPEN_SESSION;
	msg_arg->cancel_id = arg->cancel_id;
	msg_arg->num_params = arg->num_params + 2;

	/*
	 * Initialize and add the meta parameters needed when opening a
	 * session.
	 */
	if (DEBUG_CALL)
		pr_info("UUID: 0x%x%x%x%x-0x%x%x-0x%x%x-0x%x%x%x%x%x%x%x%x\n",
			arg->uuid[0], arg->uuid[1], arg->uuid[2],
			arg->uuid[3], arg->uuid[4], arg->uuid[5], arg->uuid[6],
			arg->uuid[7], arg->uuid[8], arg->uuid[9], arg->uuid[10],
			arg->uuid[11], arg->uuid[12], arg->uuid[13],
			arg->uuid[14], arg->uuid[15]);

	msg_arg->params[0].attr = OPTEE_MSG_ATTR_TYPE_TMEM_INPUT |
							  OPTEE_MSG_ATTR_META;
	msg_arg->params[1].attr = OPTEE_MSG_ATTR_TYPE_TMEM_INPUT |
							  OPTEE_MSG_ATTR_META;

	rc = tee_session_calc_client_uuid(&client_uuid, arg->clnt_login,
					  arg->clnt_uuid);
	if (rc) {
		pr_err("calc client uuid is failed\n");
		return rc;
	}

	rc = uuid_to_msg_param(ctx, uuid_shm, arg->uuid, client_uuid,
						   arg->clnt_login, msg_arg);
	if (rc) {
		pr_err("uuid to msg param is failed\n");
		return rc;
	}

	rc = ca_path_to_msg_param(ctx, arg->clnt_login, ca_shm, msg_arg);
	if (rc && *uuid_shm) {
		tee_shm_free(*uuid_shm);
		*uuid_shm = NULL;
	}
	return rc;
}

int optee_open_session(struct tee_context *ctx,
			   struct tee_ioctl_open_session_arg *arg,
			   struct tee_param *param)
{
	struct optee *optee = NULL;
	struct optee_context_data *ctxdata = NULL;
	int rc;
	struct tee_shm *ca_shm = NULL;
	struct tee_shm *uuid_shm = NULL;
	struct optee_msg_arg *msg_arg = NULL;
	struct optee_session *sess = NULL;
	size_t sz;

	if (IS_ERR_OR_NULL(ctx) || IS_ERR_OR_NULL(ctx->teedev) ||
	    IS_ERR_OR_NULL(arg) || (arg->num_params > 0 && IS_ERR_OR_NULL(param)))
		return -EINVAL;
	if (arg->num_params > 128U)
		return -EINVAL;

	optee = tee_get_drvdata(ctx->teedev);
	ctxdata = ctx->data;
	/* +2 for the meta parameters added below */
	sz = OPTEE_MSG_GET_ARG_SIZE((size_t)arg->num_params + 2U);
	msg_arg = kzalloc(sz, GFP_KERNEL);
	if (!msg_arg) {
		pr_err("msg_arg alloc is failed\n");
		return -ENOMEM;
	}

	rc = metadata_to_msg_param(ctx, arg, msg_arg, &ca_shm, &uuid_shm);
	if (rc) {
		pr_err("metadata to msg param is failed\n");
		goto release;
	}

	rc = optee->ops->to_msg_param(optee, msg_arg->params + 2,
				      arg->num_params, param);
	if (rc) {
		pr_err("to_msg_param is failed\n");
		goto out;
	}

	sess = kzalloc(sizeof(*sess), GFP_KERNEL);
	if (!sess) {
		rc = -ENOMEM;
		goto out;
	}

	if (optee->ops->do_call_with_arg(ctx, msg_arg)) {
		msg_arg->ret = TEEC_ERROR_COMMUNICATION;
		msg_arg->ret_origin = TEEC_ORIGIN_COMMS;
	}

	if (msg_arg->ret == TEEC_SUCCESS) {
		/* A new session has been created, add it to the list. */
		sess->session_id = msg_arg->session;
		mutex_lock(&ctxdata->mutex);
		list_add(&sess->list_node, &ctxdata->sess_list);
		mutex_unlock(&ctxdata->mutex);
	} else {
		pr_err("failed, msg_arg->ret: %#x\n",
			msg_arg->ret);
		kfree(sess);
	}

	if (optee->ops->from_msg_param(optee, param, arg->num_params,
				       msg_arg->params + 2)) {
		arg->ret = TEEC_ERROR_COMMUNICATION;
		arg->ret_origin = TEEC_ORIGIN_COMMS;
		/* Close session again to avoid leakage */
		optee_close_session(ctx, msg_arg->session);
		pr_err("from_msg_param is failed\n");
	} else {
		arg->session = msg_arg->session;
		arg->ret = msg_arg->ret;
		arg->ret_origin = msg_arg->ret_origin;
	}
	if (DEBUG_CALL)
		pr_info("session id = %d\n", arg->session);

	mitee_bench_add_node(arg->session, arg->uuid);
out:
	tee_shm_free(ca_shm);
	tee_shm_free(uuid_shm);
release:
	kfree(msg_arg);
	return rc;
}

int optee_close_session_helper(struct tee_context *ctx, u32 session)
{
	struct optee *optee = tee_get_drvdata(ctx->teedev);
	struct optee_msg_arg *msg_arg = NULL;
	size_t sz = OPTEE_MSG_GET_ARG_SIZE(0);

	msg_arg = kzalloc(sz, GFP_KERNEL);
	if (!msg_arg) {
		pr_err("msg_arg calloc is failed\n");
		return -ENOMEM;
	}

	msg_arg->num_params = 0;
	msg_arg->cmd = OPTEE_MSG_CMD_CLOSE_SESSION;
	msg_arg->session = session;
	optee->ops->do_call_with_arg(ctx, msg_arg);

	kfree(msg_arg);

	return 0;
}

int optee_close_session(struct tee_context *ctx, u32 session)
{
	struct optee_context_data *ctxdata = ctx->data;
	struct optee_session *sess;

	mitee_bench_del_node(session);
	/* Check that the session is valid and remove it from the list */
	mutex_lock(&ctxdata->mutex);
	sess = find_session(ctxdata, session);
	if (sess)
		list_del(&sess->list_node);
	mutex_unlock(&ctxdata->mutex);
	if (!sess) {
		pr_err("sess is not null\n");
		return -EINVAL;
	}
	kfree(sess);

	return optee_close_session_helper(ctx, session);
}

int optee_invoke_func(struct tee_context *ctx, struct tee_ioctl_invoke_arg *arg,
		      struct tee_param *param)
{
	struct optee *optee = tee_get_drvdata(ctx->teedev);
	struct optee_context_data *ctxdata = ctx->data;
	struct optee_msg_arg *msg_arg = NULL;
	struct optee_session *sess = NULL;
	size_t sz = OPTEE_MSG_GET_ARG_SIZE(arg->num_params);
	int rc;

	mitee_bench_timestamp(arg->session, "optee_invoke_func enter");

	/* Check that the session is valid */
	mutex_lock(&ctxdata->mutex);
	sess = find_session(ctxdata, arg->session);
	mutex_unlock(&ctxdata->mutex);
	if (!sess) {
		pr_err("sess is null\n");
		return -EINVAL;
	}

	msg_arg = kzalloc(sz, GFP_KERNEL);
	if (!msg_arg) {
		pr_err("msg_arg alloc is failed\n");
		return -ENOMEM;
	}
	msg_arg->num_params = arg->num_params;
	msg_arg->cmd = OPTEE_MSG_CMD_INVOKE_COMMAND;
	msg_arg->func = arg->func;
	msg_arg->session = arg->session;
	msg_arg->cancel_id = arg->cancel_id;
	rc = optee->ops->to_msg_param(optee, msg_arg->params, arg->num_params,
				      param);
	if (rc) {
		pr_err("to_msg_param is failed\n");
		goto out;
	}

	mitee_bench_timestamp(arg->session, "do_call_with_arg pre in");
	if (optee->ops->do_call_with_arg(ctx, msg_arg)) {
		msg_arg->ret = TEEC_ERROR_COMMUNICATION;
		msg_arg->ret_origin = TEEC_ORIGIN_COMMS;
		pr_err("do_call_with_arg is failed\n");
	}
	mitee_bench_timestamp(arg->session, "do_call_with_arg out");
	if (optee->ops->from_msg_param(optee, param, arg->num_params,
				       msg_arg->params)) {
		msg_arg->ret = TEEC_ERROR_COMMUNICATION;
		msg_arg->ret_origin = TEEC_ORIGIN_COMMS;
		pr_err("from_msg_param is failed\n");
	}

	arg->ret = msg_arg->ret;
	arg->ret_origin = msg_arg->ret_origin;
out:
	kfree(msg_arg);
	mitee_bench_timestamp(arg->session, "optee_invoke_func exit");
	return rc;
}

int optee_cancel_req(struct tee_context *ctx, u32 cancel_id, u32 session)
{
	pr_err("%s cancel is not support!\n", __func__);
	return -EACCES;

#if 0
	struct optee *optee = tee_get_drvdata(ctx->teedev);
	struct optee_context_data *ctxdata = ctx->data;
	struct tee_shm *shm;
	struct optee_msg_arg *msg_arg;
	struct optee_session *sess;

	/* Check that the session is valid */
	mutex_lock(&ctxdata->mutex);
	sess = find_session(ctxdata, session);
	mutex_unlock(&ctxdata->mutex);
	if (!sess)
		return -EINVAL;

	shm = optee_get_msg_arg(ctx, 0, &msg_arg);
	if (IS_ERR(shm))
		return PTR_ERR(shm);

	msg_arg->cmd = OPTEE_MSG_CMD_CANCEL;
	msg_arg->session = session;
	msg_arg->cancel_id = cancel_id;
	optee->ops->do_call_with_arg(ctx, shm);

	tee_shm_free(shm);
	return 0;
#endif
}

static bool is_normal_memory(pgprot_t p)
{
#if defined(CONFIG_ARM)
	return (((pgprot_val(p) & L_PTE_MT_MASK) == L_PTE_MT_WRITEALLOC) ||
		((pgprot_val(p) & L_PTE_MT_MASK) == L_PTE_MT_WRITEBACK));
#elif defined(CONFIG_ARM64)
	return (pgprot_val(p) & PTE_ATTRINDX_MASK) == PTE_ATTRINDX(MT_NORMAL);
#else
#error "Unuspported architecture"
#endif
}

static int __check_mem_type(struct mm_struct *mm, unsigned long start,
			    unsigned long end)
{
	struct vm_area_struct *vma;

	VMA_ITERATOR(vmi, mm, start);

	for_each_vma_range(vmi, vma, end) {
		if (!is_normal_memory(vma->vm_page_prot)) {
			pr_err("memory is error\n");
			return -EINVAL;
		}
	}

	return 0;
}

int optee_check_mem_type(unsigned long start, size_t num_pages)
{
	struct mm_struct *mm = current->mm;
	int rc;

	/*
	 * Allow kernel address to register with OP-TEE as kernel
	 * pages are configured as normal memory only.
	 */
	if (virt_addr_valid((const void *)(uintptr_t)start) ||
	    is_vmalloc_addr((const void *)(uintptr_t)start))
		return 0;

	if (!mm)
		return -EINVAL;

	mmap_read_lock(mm);
	rc = __check_mem_type(mm, start, start + num_pages * PAGE_SIZE);
	mmap_read_unlock(mm);

	return rc;
}

void *mitee_shm_vzalloc(unsigned long size)
{
	return vzalloc(size);
}

void mitee_shm_vfree(const void *addr)
{
	vfree(addr);
}

char *mitee_get_current_ca_path(char *tpath, int len)
{
	struct mm_struct *mm = current->mm;
	struct file *exe_file;
	char *ca_path;
	char *res = NULL;

	if (!mm) {
		pr_err("current->mm is NULL\n");
		return NULL;
	}

	rcu_read_lock();
	exe_file = get_file_rcu(&mm->exe_file);
	rcu_read_unlock();
	if (!exe_file) {
		pr_err("current->mm->exe_file is NULL\n");
		return NULL;
	}

	memset(tpath, 0, len);
	ca_path = d_path(&exe_file->f_path, tpath, len);
	if (IS_ERR(ca_path)) {
		pr_err("get ca path error\n");
		goto out;
	}
	res = ca_path;
out:
	fput(exe_file);
	return res;
}
