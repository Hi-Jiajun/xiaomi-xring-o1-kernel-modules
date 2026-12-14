/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Real-source host C regression tests for perf_actuator.c XR FBT registry:
 *  - Duplicate register on occupied slot returns -EEXIST and preserves original cmd/callback
 *  - Unregister on empty slot returns -ENOENT
 *  - Unregister with mismatched cmd on occupied slot returns -EINVAL and preserves original cmd/callback
 *  - qi.c-style partial registration failure rollback cleanly tears down prior slots without disturbing foreign slot
 *  - rwsem lock/unlock balance holds across all success and error paths
 */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Linux ioctl encoding (uapi/asm-generic/ioctl.h) */
#define _IOC_NRBITS	8
#define _IOC_TYPEBITS	8
#define _IOC_SIZEBITS	14
#define _IOC_DIRBITS	2

#define _IOC_NRSHIFT	0
#define _IOC_TYPESHIFT	(_IOC_NRSHIFT + _IOC_NRBITS)
#define _IOC_SIZESHIFT	(_IOC_TYPESHIFT + _IOC_TYPEBITS)
#define _IOC_DIRSHIFT	(_IOC_SIZESHIFT + _IOC_SIZEBITS)

#define _IOC_NRMASK	((1U << _IOC_NRBITS) - 1U)
#define _IOC_TYPEMASK	((1U << _IOC_TYPEBITS) - 1U)

#define _IOC_NONE	0U
#define _IOC_WRITE	1U
#define _IOC_READ	2U

#define _IOC(dir, type, nr, size) \
	(((unsigned int)(dir)  << _IOC_DIRSHIFT) | \
	 ((unsigned int)(type) << _IOC_TYPESHIFT) | \
	 ((unsigned int)(nr)   << _IOC_NRSHIFT) | \
	 ((unsigned int)(size) << _IOC_SIZESHIFT))

#define _IOR(type, nr, size)	_IOC(_IOC_READ, (type), (nr), sizeof(size))
#define _IOW(type, nr, size)	_IOC(_IOC_WRITE, (type), (nr), sizeof(size))
#define _IOWR(type, nr, size)	_IOC(_IOC_READ | _IOC_WRITE, (type), (nr), sizeof(size))

#define _IOC_NR(nr)	(((nr) >> _IOC_NRSHIFT) & _IOC_NRMASK)
#define _IOC_TYPE(nr)	(((nr) >> _IOC_TYPESHIFT) & _IOC_TYPEMASK)

/* Minimal kernel shims for real-source inclusion of perf_actuator.c */
#define __user
#define __init
#define __exit
#define THIS_MODULE ((void *)0)
#define MISC_DYNAMIC_MINOR 255
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))

#define __ARG_PLACEHOLDER_1 0,
#define __take_second_arg(__ignored, val, ...) val
#define __is_defined(x) ___is_defined(x)
#define ___is_defined(val) ____is_defined(__ARG_PLACEHOLDER_##val)
#define ____is_defined(arg1_or_junk) __take_second_arg(arg1_or_junk 1, 0)
#define IS_ENABLED(option) (__is_defined(option) || __is_defined(option##_MODULE))
#define CONFIG_XRING_PERF_ACTUATOR_MODULE 1

#define EXPORT_SYMBOL_GPL(sym)
#define MODULE_DESCRIPTION(desc)
#define MODULE_LICENSE(lic)
#define module_init(fn) static int (*const g_test_mod_init)(void) __attribute__((unused)) = (fn)
#define module_exit(fn) static void (*const g_test_mod_exit)(void) __attribute__((unused)) = (fn)

struct rw_semaphore {
	int write_depth;
	int read_depth;
	int write_ops;
	int read_ops;
};

#define DECLARE_RWSEM(name) struct rw_semaphore name = { 0, 0, 0, 0 }

static inline void down_write(struct rw_semaphore *sem)
{
	assert(sem->write_depth == 0 && sem->read_depth == 0);
	sem->write_depth++;
	sem->write_ops++;
}

static inline void up_write(struct rw_semaphore *sem)
{
	assert(sem->write_depth == 1);
	sem->write_depth--;
}

static inline void down_read(struct rw_semaphore *sem)
{
	assert(sem->write_depth == 0);
	sem->read_depth++;
	sem->read_ops++;
}

static inline void up_read(struct rw_semaphore *sem)
{
	assert(sem->read_depth >= 1);
	sem->read_depth--;
}

typedef struct {
	int locked;
} spinlock_t;

#define DEFINE_SPINLOCK(name) spinlock_t name = { 0 }

#define spin_lock_irqsave(lock, flags) do { \
	(flags) = 0; \
	assert((lock)->locked == 0); \
	(lock)->locked = 1; \
} while (0)

#define spin_unlock_irqrestore(lock, flags) do { \
	(void)(flags); \
	assert((lock)->locked == 1); \
	(lock)->locked = 0; \
} while (0)

struct inode {
	int dummy;
};

struct file {
	int dummy;
};

struct file_operations {
	void *owner;
	long (*unlocked_ioctl)(struct file *file, unsigned int cmd, unsigned long arg);
	int (*open)(struct inode *inode, struct file *file);
	int (*release)(struct inode *inode, struct file *file);
};

struct miscdevice {
	int minor;
	const char *name;
	const struct file_operations *fops;
};

static int g_pr_err_count;
#define pr_err(fmt, ...) do { (void)(fmt); g_pr_err_count++; } while (0)

static int g_misc_reg_count;
static int misc_register(struct miscdevice *m)
{
	(void)m;
	g_misc_reg_count++;
	return 0;
}

static void misc_deregister(struct miscdevice *m)
{
	(void)m;
	g_misc_reg_count--;
}

static void perf_actuator_common_init(void)
{
}

/* Pull in actual production perf_actuator.c directly */
#include "perf_actuator.c"

/* Test harness */
static int g_checks_run;

#define CHECK(cond) do { \
	g_checks_run++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

/* Match OS4.0.5.0 / os_cpu_qi.h command codes */
#define TEST_QI_CMD_SET_QOS		0x40087807U
#define TEST_QI_CMD_GET_QOS_BY_PID	0xc0087808U
#define TEST_QI_CMD_GET_QOS_BY_TID	0xc0087809U
#define TEST_QI_CMD_QOS_EVENT		0x400c780aU
#define TEST_QI_CMD_SET_ASYNC_BINDER	0x4008780bU

/* Same _IOC_NR(7) as TEST_QI_CMD_SET_QOS, but different size/dir */
#define TEST_QI_CMD_SET_QOS_WRONG_SIZE	0x40107807U
/* Same _IOC_NR(9) as TEST_QI_CMD_GET_QOS_BY_TID, different dir */
#define TEST_QI_CMD_TID_CONFLICT_CMD	0x40087809U
/* Out-of-range nr (>= XR_FBT_MAX_NR == 12) */
#define TEST_CMD_OOB			0x4008780cU
/* Invalid magic ('z' != 'x') */
#define TEST_CMD_BAD_MAGIC		_IOW('z', 1, uint64_t)

static int g_cb_a_calls;
static int g_cb_b_calls;
static int g_cb_foreign_calls;
static void *g_last_uarg;

static int cb_a(void __user *uarg)
{
	g_cb_a_calls++;
	g_last_uarg = uarg;
	return 101;
}

static int cb_b(void __user *uarg)
{
	g_cb_b_calls++;
	g_last_uarg = uarg;
	return 202;
}

static int cb_foreign(void __user *uarg)
{
	g_cb_foreign_calls++;
	g_last_uarg = uarg;
	return 303;
}

static void reset_fbt_state(void)
{
	memset(g_xr_fbt_table, 0, sizeof(g_xr_fbt_table));
	memset(g_hwc_fence_queue, 0, sizeof(g_hwc_fence_queue));
	g_hwc_fence_head = 0;
	g_cb_a_calls = 0;
	g_cb_b_calls = 0;
	g_cb_foreign_calls = 0;
	g_last_uarg = NULL;
	g_pr_err_count = 0;
	g_fbt_table_rwsem.write_depth = 0;
	g_fbt_table_rwsem.read_depth = 0;
	g_fbt_table_rwsem.write_ops = 0;
	g_fbt_table_rwsem.read_ops = 0;
}

static void assert_rwsem_balanced(void)
{
	CHECK(g_fbt_table_rwsem.write_depth == 0);
	CHECK(g_fbt_table_rwsem.read_depth == 0);
}

static void test_basic_lifecycle_and_validation(void)
{
	uint64_t payload = 0x12345678ULL;
	struct file dummy_file = { 0 };

	reset_fbt_state();

	/* Invalid arguments */
	CHECK(register_xr_fbt(TEST_CMD_OOB, cb_a) == -EINVAL);
	CHECK(register_xr_fbt(TEST_QI_CMD_SET_QOS, NULL) == -EINVAL);
	CHECK(unregister_xr_fbt(TEST_CMD_OOB) == -EINVAL);

	/* ioctl input guards */
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_SET_QOS, 0UL) == -EINVAL);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_CMD_BAD_MAGIC, (unsigned long)(uintptr_t)&payload) == -EINVAL);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_CMD_OOB, (unsigned long)(uintptr_t)&payload) == -ERANGE);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_SET_QOS, (unsigned long)(uintptr_t)&payload) == -ENOENT);

	/* Register, invoke, unregister, re-check */
	CHECK(register_xr_fbt(TEST_QI_CMD_SET_QOS, cb_a) == 0);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_SET_QOS, (unsigned long)(uintptr_t)&payload) == 101);
	CHECK(g_cb_a_calls == 1);
	CHECK(g_last_uarg == &payload);
	CHECK(unregister_xr_fbt(TEST_QI_CMD_SET_QOS) == 0);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_SET_QOS, (unsigned long)(uintptr_t)&payload) == -ENOENT);

	assert_rwsem_balanced();
	printf("PASS test_basic_lifecycle_and_validation\n");
}

static void test_duplicate_register_preserves_original(void)
{
	uint64_t payload = 0xCAFEBABEULL;
	struct file dummy_file = { 0 };
	unsigned int idx = _IOC_NR(TEST_QI_CMD_SET_QOS);

	reset_fbt_state();

	CHECK(register_xr_fbt(TEST_QI_CMD_SET_QOS, cb_a) == 0);

	/* Duplicate registration with identical cmd must fail with -EEXIST and preserve cb_a */
	CHECK(register_xr_fbt(TEST_QI_CMD_SET_QOS, cb_b) == -EEXIST);
	CHECK(g_xr_fbt_table[idx].cmd == TEST_QI_CMD_SET_QOS);
	CHECK(g_xr_fbt_table[idx].func == cb_a);

	/* Duplicate registration with different cmd sharing same _IOC_NR slot must also fail and preserve cb_a */
	CHECK(register_xr_fbt(TEST_QI_CMD_SET_QOS_WRONG_SIZE, cb_b) == -EEXIST);
	CHECK(g_xr_fbt_table[idx].cmd == TEST_QI_CMD_SET_QOS);
	CHECK(g_xr_fbt_table[idx].func == cb_a);

	/* Dispatch must still hit original cb_a and never cb_b */
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_SET_QOS, (unsigned long)(uintptr_t)&payload) == 101);
	CHECK(g_cb_a_calls == 1);
	CHECK(g_cb_b_calls == 0);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_SET_QOS_WRONG_SIZE, (unsigned long)(uintptr_t)&payload) == -ENOENT);
	CHECK(g_pr_err_count == 2);

	CHECK(unregister_xr_fbt(TEST_QI_CMD_SET_QOS) == 0);
	assert_rwsem_balanced();
	printf("PASS test_duplicate_register_preserves_original\n");
}

static void test_unregister_empty_and_mismatch_preserves_original(void)
{
	uint64_t payload = 0x55AA55AAULL;
	struct file dummy_file = { 0 };
	unsigned int idx = _IOC_NR(TEST_QI_CMD_SET_QOS);

	reset_fbt_state();

	/* Unregister on empty slot must return -ENOENT */
	CHECK(unregister_xr_fbt(TEST_QI_CMD_SET_QOS) == -ENOENT);
	CHECK(g_xr_fbt_table[idx].cmd == 0);
	CHECK(g_xr_fbt_table[idx].func == NULL);

	/* Register cb_a, then attempt unregister with wrong cmd sharing same slot */
	CHECK(register_xr_fbt(TEST_QI_CMD_SET_QOS, cb_a) == 0);
	CHECK(unregister_xr_fbt(TEST_QI_CMD_SET_QOS_WRONG_SIZE) == -EINVAL);

	/* Slot must remain completely intact */
	CHECK(g_xr_fbt_table[idx].cmd == TEST_QI_CMD_SET_QOS);
	CHECK(g_xr_fbt_table[idx].func == cb_a);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_SET_QOS, (unsigned long)(uintptr_t)&payload) == 101);
	CHECK(g_cb_a_calls == 1);

	/* Matching unregister succeeds; second unregister returns -ENOENT */
	CHECK(unregister_xr_fbt(TEST_QI_CMD_SET_QOS) == 0);
	CHECK(g_xr_fbt_table[idx].cmd == 0);
	CHECK(g_xr_fbt_table[idx].func == NULL);
	CHECK(unregister_xr_fbt(TEST_QI_CMD_SET_QOS) == -ENOENT);

	assert_rwsem_balanced();
	printf("PASS test_unregister_empty_and_mismatch_preserves_original\n");
}

struct test_qi_entry {
	unsigned int cmd;
	XR_FBT_FUNC func;
};

static int qi_style_register_with_rollback(const struct test_qi_entry *entries, size_t n,
					   size_t *out_failed_idx, size_t *out_rolled_back)
{
	size_t j;
	int ret;

	*out_failed_idx = n;
	*out_rolled_back = 0;

	for (j = 0; j < n; j++) {
		ret = register_xr_fbt(entries[j].cmd, entries[j].func);
		if (ret < 0) {
			size_t k;

			*out_failed_idx = j;
			for (k = n; k > 0; k--) {
				if (k - 1 < j) {
					int uret = unregister_xr_fbt(entries[k - 1].cmd);
					CHECK(uret == 0);
					(*out_rolled_back)++;
				}
			}
			return ret;
		}
	}
	return 0;
}

static void test_qi_partial_registration_rollback(void)
{
	uint64_t payload = 0xDEADBEEFULL;
	struct file dummy_file = { 0 };
	static const struct test_qi_entry qi_fbts[] = {
		{ TEST_QI_CMD_SET_QOS, cb_a },
		{ TEST_QI_CMD_GET_QOS_BY_PID, cb_a },
		{ TEST_QI_CMD_GET_QOS_BY_TID, cb_a },
		{ TEST_QI_CMD_SET_ASYNC_BINDER, cb_a },
	};
	size_t failed_idx = 0;
	size_t rolled_back = 0;
	int ret;

	reset_fbt_state();

	/* Pre-occupy slot idx=9 with a foreign owner using a different cmd encoding */
	CHECK(register_xr_fbt(TEST_QI_CMD_TID_CONFLICT_CMD, cb_foreign) == 0);

	/* qi-style registration must fail on entry 2 (-EEXIST) and roll back entries 1 and 0 */
	ret = qi_style_register_with_rollback(qi_fbts, ARRAY_SIZE(qi_fbts),
					      &failed_idx, &rolled_back);
	CHECK(ret == -EEXIST);
	CHECK(failed_idx == 2);
	CHECK(rolled_back == 2);

	/* Entries 0, 1, 3 must all be empty */
	CHECK(g_xr_fbt_table[_IOC_NR(TEST_QI_CMD_SET_QOS)].func == NULL);
	CHECK(g_xr_fbt_table[_IOC_NR(TEST_QI_CMD_GET_QOS_BY_PID)].func == NULL);
	CHECK(g_xr_fbt_table[_IOC_NR(TEST_QI_CMD_SET_ASYNC_BINDER)].func == NULL);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_SET_QOS, (unsigned long)(uintptr_t)&payload) == -ENOENT);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_GET_QOS_BY_PID, (unsigned long)(uintptr_t)&payload) == -ENOENT);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_SET_ASYNC_BINDER, (unsigned long)(uintptr_t)&payload) == -ENOENT);

	/* Foreign callback in slot 9 must remain untouched and callable */
	CHECK(g_xr_fbt_table[_IOC_NR(TEST_QI_CMD_GET_QOS_BY_TID)].cmd == TEST_QI_CMD_TID_CONFLICT_CMD);
	CHECK(g_xr_fbt_table[_IOC_NR(TEST_QI_CMD_GET_QOS_BY_TID)].func == cb_foreign);
	CHECK(xr_fbt_ioctl(&dummy_file, TEST_QI_CMD_TID_CONFLICT_CMD, (unsigned long)(uintptr_t)&payload) == 303);
	CHECK(g_cb_foreign_calls == 1);

	/* Erroneous unregister with qi's cmd must fail with -EINVAL and keep foreign callback intact */
	CHECK(unregister_xr_fbt(TEST_QI_CMD_GET_QOS_BY_TID) == -EINVAL);
	CHECK(g_xr_fbt_table[_IOC_NR(TEST_QI_CMD_GET_QOS_BY_TID)].func == cb_foreign);

	/* After foreign owner unregisters cleanly, full qi registration succeeds */
	CHECK(unregister_xr_fbt(TEST_QI_CMD_TID_CONFLICT_CMD) == 0);
	ret = qi_style_register_with_rollback(qi_fbts, ARRAY_SIZE(qi_fbts),
					      &failed_idx, &rolled_back);
	CHECK(ret == 0);
	CHECK(failed_idx == ARRAY_SIZE(qi_fbts));
	CHECK(rolled_back == 0);

	/* Clean up all 4 registered slots */
	for (size_t i = 0; i < ARRAY_SIZE(qi_fbts); i++)
		CHECK(unregister_xr_fbt(qi_fbts[i].cmd) == 0);

	assert_rwsem_balanced();
	printf("PASS test_qi_partial_registration_rollback\n");
}

static void test_hwc_fence_and_init_exit(void)
{
	reset_fbt_state();
	for (int i = 0; i < HWC_FENCE_QUEUE_LEN + 5; i++)
		on_hwc_fence_signal(1000LL + i, i);
	CHECK(g_hwc_fence_head == 5);
	CHECK(g_hwc_fence_queue[4].timestamp == 1000LL + HWC_FENCE_QUEUE_LEN + 4);
	CHECK(g_hwc_fence_queue[4].index == HWC_FENCE_QUEUE_LEN + 4);

	CHECK(perf_actuator_dev_init() == 0);
	CHECK(g_misc_reg_count == 2);
	perf_actuator_dev_exit();
	CHECK(g_misc_reg_count == 0);
	assert_rwsem_balanced();
	printf("PASS test_hwc_fence_and_init_exit\n");
}

int main(void)
{
	test_basic_lifecycle_and_validation();
	test_duplicate_register_preserves_original();
	test_unregister_empty_and_mismatch_preserves_original();
	test_qi_partial_registration_rollback();
	test_hwc_fence_and_init_exit();
	printf("PERF_ACTUATOR_FBT_UNIT_PASS checks=%d\n", g_checks_run);
	return 0;
}
