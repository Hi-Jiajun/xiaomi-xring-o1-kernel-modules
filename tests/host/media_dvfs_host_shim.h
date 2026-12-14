/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal host kernel shim for real-source unit testing of
 * xring-modules/drivers/clk/dvfs/xr-media-hw-dvs.c under 4 compiler modes
 * (Clang Normal, Clang ASan+UBSan+LSan, Clang FORTIFY=3, GCC FORTIFY=3).
 */
#ifndef MEDIA_DVFS_HOST_SHIM_H
#define MEDIA_DVFS_HOST_SHIM_H

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;

#ifndef __iomem
#define __iomem
#endif
#ifndef __maybe_unused
#define __maybe_unused __attribute__((unused))
#endif
#ifndef unlikely
#define unlikely(x) __builtin_expect(!!(x), 0)
#endif
#ifndef likely
#define likely(x) __builtin_expect(!!(x), 1)
#endif

#ifndef EPROBE_DEFER
#define EPROBE_DEFER 517
#endif
#ifndef ULONG_MAX
#define ULONG_MAX (~0UL)
#endif

#define GFP_KERNEL 0
#define IRQF_SHARED 0x00000080U
#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define BIT(nr) (1UL << (nr))
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define __ARG_PLACEHOLDER_1 0,
#define __take_second_arg(__ignored, val, ...) val
#define __is_defined(x) ___is_defined(x)
#define ___is_defined(val) ____is_defined(__ARG_PLACEHOLDER_##val)
#define ____is_defined(arg1_or_junk) __take_second_arg(arg1_or_junk 1, 0)
#define IS_ENABLED(option) (__is_defined(option) || __is_defined(option##_MODULE))
#define CONFIG_XRING_CLK_MEDIADVFS_MODULE 1
typedef int spinlock_t;

#define IRQ_NONE 0
#define IRQ_HANDLED 1
typedef int irqreturn_t;

#define ERR_PTR(err) ((void *)(intptr_t)(err))
#define PTR_ERR(ptr) ((long)(intptr_t)(ptr))
#define IS_ERR(ptr) ((uintptr_t)(ptr) >= (uintptr_t)(-4095L))
#define IS_ERR_OR_NULL(ptr) (!(ptr) || IS_ERR(ptr))

#define EXPORT_SYMBOL(sym)
#define EXPORT_SYMBOL_GPL(sym)
#define MODULE_DEVICE_TABLE(type, name)
#define MODULE_SOFTDEP(x)
#define MODULE_AUTHOR(x)
#define MODULE_DESCRIPTION(x)
#define MODULE_LICENSE(x)
#define of_match_ptr(x) (x)
#define module_platform_driver(drv) \
	static struct platform_driver *const __maybe_unused g_host_media_dvs_drv = &(drv)

#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))

struct list_head {
	struct list_head *next;
	struct list_head *prev;
};

static inline void INIT_LIST_HEAD(struct list_head *list)
{
	list->next = list;
	list->prev = list;
}

static inline void list_add(struct list_head *new_node, struct list_head *head)
{
	struct list_head *next = head->next;
	next->prev = new_node;
	new_node->next = next;
	new_node->prev = head;
	head->next = new_node;
}

#define list_for_each_entry(pos, head, member) \
	for (pos = container_of((head)->next, __typeof__(*pos), member); \
	     &pos->member != (head); \
	     pos = container_of(pos->member.next, __typeof__(*pos), member))

struct clk {
	char name[32];
	unsigned long rate;
};

struct dentry {
	int dummy;
};

struct inode {
	void *i_private;
};

struct file {
	void *private_data;
};

struct seq_file {
	char buf[256];
};

struct file_operations {
	int (*open)(struct inode *, struct file *);
	ssize_t (*read)(struct file *, char *, size_t, long *);
	long (*llseek)(struct file *, long, int);
	int (*release)(struct inode *, struct file *);
};

struct of_device_id {
	const char *compatible;
	const void *data;
};

#define MOCK_MAX_PROPS 16
#define MOCK_MAX_CHILDREN 12
#define MOCK_MAX_U32_ARR 32

struct mock_dt_prop {
	const char *name;
	int kind; /* 1=u32_arr, 2=string */
	u32 arr[MOCK_MAX_U32_ARR];
	size_t arr_len;
	const char *str;
};

struct device_node {
	const char *name;
	struct mock_dt_prop props[MOCK_MAX_PROPS];
	size_t prop_cnt;
	struct device_node *children[MOCK_MAX_CHILDREN];
	size_t child_cnt;
	int refcount;
};

struct mock_devres_rec {
	void *ptr;
	struct mock_devres_rec *next;
};

struct device {
	const char *init_name;
	struct device_node *of_node;
	const void *match_data;
	struct mock_devres_rec *devres_head;
};

struct platform_device {
	const char *name;
	struct device dev;
};

struct platform_driver {
	int (*probe)(struct platform_device *);
	void (*remove)(struct platform_device *);
	struct {
		const char *name;
		const struct of_device_id *of_match_table;
		bool suppress_bind_attrs;
	} driver;
};

struct dvfs_volt_vote;

struct mock_host_env {
	struct clk *(*clk_get_cb)(struct device *dev, const char *id);
	int devm_clk_get_calls;
	int dvfs_vote_register_calls;
	int dvfs_vote_register_rc;
	struct dvfs_volt_vote *registered_votes[16];
	int clkerr_calls;
	int dev_dbg_calls;
	int irq_req_rc;
	int dvs_base_rc;
	u32 fake_reg[64];
};

extern struct mock_host_env g_mock_env;

#define pr_err(fmt, ...) do { g_mock_env.clkerr_calls++; } while (0)
#define pr_warn(fmt, ...) do { } while (0)
#define pr_info(fmt, ...) do { } while (0)
#define dev_dbg(dev, fmt, ...) do { (void)(dev); g_mock_env.dev_dbg_calls++; } while (0)
#define dev_err(dev, fmt, ...) do { (void)(dev); } while (0)

static inline const char *dev_name(const struct device *dev)
{
	return (dev && dev->init_name) ? dev->init_name : "mock-dev";
}

static inline void *devm_kzalloc(struct device *dev, size_t size, int gfp)
{
	void *p;
	struct mock_devres_rec *rec;
	(void)gfp;
	p = calloc(1, size ? size : 1);
	if (!p)
		return NULL;
	rec = malloc(sizeof(*rec));
	if (!rec) {
		free(p);
		return NULL;
	}
	rec->ptr = p;
	rec->next = dev->devres_head;
	dev->devres_head = rec;
	return p;
}

static inline void mock_devres_release_all(struct device *dev)
{
	struct mock_devres_rec *cur = dev->devres_head;
	while (cur) {
		struct mock_devres_rec *nxt = cur->next;
		free(cur->ptr);
		free(cur);
		cur = nxt;
	}
	dev->devres_head = NULL;
}

static inline struct clk *devm_clk_get(struct device *dev, const char *id)
{
	g_mock_env.devm_clk_get_calls++;
	if (g_mock_env.clk_get_cb)
		return g_mock_env.clk_get_cb(dev, id);
	return (struct clk *)ERR_PTR(-ENOENT);
}

static inline unsigned long clk_get_rate(struct clk *clk)
{
	return clk ? clk->rate : 0UL;
}

static inline int clk_set_rate(struct clk *clk, unsigned long rate)
{
	if (clk)
		clk->rate = rate;
	return 0;
}

static inline const void *of_device_get_match_data(const struct device *dev)
{
	return dev ? dev->match_data : NULL;
}

static inline struct device_node *of_node_get(struct device_node *np)
{
	if (np)
		np->refcount++;
	return np;
}

static inline void of_node_put(struct device_node *np)
{
	if (np)
		np->refcount--;
}

static inline struct device_node *of_get_next_child(const struct device_node *parent,
						    struct device_node *prev)
{
	size_t idx = 0;
	if (!parent)
		return NULL;
	if (prev) {
		for (size_t i = 0; i < parent->child_cnt; i++) {
			if (parent->children[i] == prev) {
				idx = i + 1;
				break;
			}
		}
		of_node_put(prev);
	}
	if (idx < parent->child_cnt) {
		of_node_get(parent->children[idx]);
		return parent->children[idx];
	}
	return NULL;
}

#define for_each_child_of_node(parent, child) \
	for (child = of_get_next_child(parent, NULL); child != NULL; \
	     child = of_get_next_child(parent, child))

static inline const struct mock_dt_prop *mock_find_prop(const struct device_node *np,
							const char *name)
{
	if (!np || !name)
		return NULL;
	for (size_t i = 0; i < np->prop_cnt; i++) {
		if (strcmp(np->props[i].name, name) == 0)
			return &np->props[i];
	}
	return NULL;
}

static inline int of_property_read_string(const struct device_node *np,
					  const char *propname,
					  const char **out_string)
{
	const struct mock_dt_prop *p = mock_find_prop(np, propname);
	if (!p || p->kind != 2 || !p->str)
		return -EINVAL;
	*out_string = p->str;
	return 0;
}

static inline int of_property_read_u32(const struct device_node *np,
				       const char *propname, u32 *out_value)
{
	const struct mock_dt_prop *p = mock_find_prop(np, propname);
	if (!p || p->kind != 1 || p->arr_len < 1)
		return -EINVAL;
	*out_value = p->arr[0];
	return 0;
}

static inline int of_property_read_u32_array(const struct device_node *np,
					     const char *propname,
					     u32 *out_values, size_t sz)
{
	const struct mock_dt_prop *p = mock_find_prop(np, propname);
	if (!p || p->kind != 1 || p->arr_len < sz)
		return -EINVAL;
	for (size_t i = 0; i < sz; i++)
		out_values[i] = p->arr[i];
	return 0;
}

static inline unsigned int irq_of_parse_and_map(struct device_node *np, int index)
{
	(void)np;
	(void)index;
	return 400U;
}

static inline int devm_request_irq(struct device *dev, unsigned int irq,
				   irqreturn_t (*handler)(int, void *),
				   unsigned long flags, const char *name, void *dev_id)
{
	(void)dev;
	(void)irq;
	(void)handler;
	(void)flags;
	(void)name;
	(void)dev_id;
	return g_mock_env.irq_req_rc;
}

static inline u32 readl(const void __iomem *addr)
{
	return addr ? *(const volatile u32 *)addr : 0U;
}

static inline void writel(u32 val, void __iomem *addr)
{
	if (addr)
		*(volatile u32 *)addr = val;
}

static inline struct dentry *debugfs_create_dir(const char *name, struct dentry *parent)
{
	(void)name;
	(void)parent;
	return NULL;
}

static inline struct dentry *debugfs_create_file(const char *name, int mode,
						 struct dentry *parent, void *data,
						 const struct file_operations *fops)
{
	(void)name;
	(void)mode;
	(void)parent;
	(void)data;
	(void)fops;
	return NULL;
}

static inline void debugfs_remove(struct dentry *dentry)
{
	(void)dentry;
}

static inline int single_open(struct file *f, int (*show)(struct seq_file *, void *), void *d)
{
	(void)f;
	(void)show;
	(void)d;
	return 0;
}

static inline ssize_t seq_read(struct file *f, char *b, size_t s, long *p)
{
	(void)f;
	(void)b;
	(void)s;
	(void)p;
	return 0;
}

static inline long seq_lseek(struct file *f, long o, int w)
{
	(void)f;
	(void)o;
	(void)w;
	return 0;
}

static inline int single_release(struct inode *i, struct file *f)
{
	(void)i;
	(void)f;
	return 0;
}

static inline void seq_puts(struct seq_file *m, const char *s)
{
	(void)m;
	(void)s;
}

#define seq_printf(m, fmt, ...) do { (void)(m); } while (0)

#endif /* MEDIA_DVFS_HOST_SHIM_H */
