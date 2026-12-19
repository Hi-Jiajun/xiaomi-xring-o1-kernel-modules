// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for R8-r5 SensorHub RC-S1 & RC-S3:
 *   - shub_boot_core.c::is_shub_boot_done() (accepts OS4 FIRQ state 1 & 0xCB12)
 *   - 0024 DDR upper bound 0x45478000 (SDC 0xf8000, DFX 0x478000)
 *   - direct_channel_mmap() size/alignment guards & remap rollback
 *   - sh_dfx_ddr_mmap() 0x478000 cap & sh_dfx_drv_msg_recv() bounded %.*s log
 *   - shub_conn_notify_state() NULL/range bounds
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned int gfp_t;

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096UL
#endif
#ifndef PAGE_SHIFT
#define PAGE_SHIFT 12
#endif
#define PAGE_ALIGNED(x) (((unsigned long)(x) & (PAGE_SIZE - 1UL)) == 0UL)
#define GFP_KERNEL 0x0cc0U
#define ACPU_LPIS_ACTRL 0xe1500000UL
#define LPIS_ACTRL_SH_DFX_SYS_STATUS 0x8080UL
#define SH_SYS_STATUS_BIT 29
#define BOARD_APP_INIT_END 0xCB12
#define AP_SHUB_CONN_IPC_VCID 1
#define AP_SHUB_CONN_IPC_TAG 2
#define CONN_MSG_TO_CMD(module, state) ((u8)((((u8)(module)) << 4) | (((u8)(state)) & 0xF)))

static int g_failures = 0;
static pthread_mutex_t g_fail_mtx = PTHREAD_MUTEX_INITIALIZER;

static void record_failure(const char *tag, const char *fmt, ...)
{
	va_list ap;

	pthread_mutex_lock(&g_fail_mtx);
	fprintf(stderr, "[FAIL] %s: ", tag);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	g_failures++;
	pthread_mutex_unlock(&g_fail_mtx);
}

#define EXPECT_TRUE(tag, cond, fmt, ...) \
	do { \
		if (!(cond)) \
			record_failure((tag), fmt, ##__VA_ARGS__); \
	} while (0)

static int count_open_fds(void)
{
	DIR *d = opendir("/proc/self/fd");
	struct dirent *ent;
	int cnt = 0;

	if (!d)
		return -1;
	while ((ent = readdir(d)) != NULL) {
		if (ent->d_name[0] != '.')
			cnt++;
	}
	closedir(d);
	return cnt;
}

typedef struct { int counter; } atomic_t;
#define ATOMIC_INIT(i) { (i) }
static atomic_t g_shub_boot_state = ATOMIC_INIT(0);
static inline int atomic_read(const atomic_t *v) { return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST); }
static inline void atomic_set(atomic_t *v, int i) { __atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST); }

static _Atomic bool g_dts_enable = true;
static _Atomic bool g_ioremap_fail = false;
static _Atomic int g_ioremap_live = 0;
static _Atomic int g_ioremap_calls = 0;
static _Atomic uint32_t g_readl_v1 = (1U << SH_SYS_STATUS_BIT);
static _Atomic uint32_t g_readl_v2 = (1U << SH_SYS_STATUS_BIT);
static _Atomic int g_readl_idx = 0;
static uint32_t g_fake_reg = 0;

static bool is_shub_dts_enable(void) { return g_dts_enable; }

static void *ioremap(unsigned long addr, size_t size)
{
	(void)addr;
	(void)size;
	g_ioremap_calls++;
	if (g_ioremap_fail)
		return NULL;
	g_ioremap_live++;
	return &g_fake_reg;
}

static void iounmap(void *addr)
{
	if (addr == &g_fake_reg)
		g_ioremap_live--;
}

static uint32_t readl(const volatile void *addr)
{
	int idx = g_readl_idx++;

	(void)addr;
	return (idx % 2 == 0) ? g_readl_v1 : g_readl_v2;
}

static void udelay(unsigned long us) { (void)us; }

/* ---- Capture pr_info for sh_dfx_drv_msg_recv ---- */
static char g_last_msg_log[256];
static int g_last_msg_log_len = -1;

static void capture_pr_info(const char *fmt, ...)
{
	char buf[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (strncmp(buf, "msg_recv msg:", 13) == 0) {
		size_t n = strlen(buf + 13);
		if (n > 0 && buf[13 + n - 1] == '\n')
			n--;
		if (n >= sizeof(g_last_msg_log))
			n = sizeof(g_last_msg_log) - 1;
		memcpy(g_last_msg_log, buf + 13, n);
		g_last_msg_log[n] = '\0';
		g_last_msg_log_len = (int)n;
	}
}

#define pr_info(...) capture_pr_info(__VA_ARGS__)
#define pr_err(...) ((void)0)
#define pr_warn(...) ((void)0)

/* ---- SDC / DFX / Conn stubs ---- */
struct mutex { pthread_mutex_t m; };
static struct mutex g_pool_lock = { PTHREAD_MUTEX_INITIALIZER };
static inline void mutex_lock(struct mutex *l) { pthread_mutex_lock(&l->m); }
static inline void mutex_unlock(struct mutex *l) { pthread_mutex_unlock(&l->m); }

struct shm_node { unsigned long shm; unsigned long size; };
struct file { void *private_data; };
struct vm_area_struct {
	unsigned long vm_start;
	unsigned long vm_end;
	unsigned long vm_page_prot;
};
static unsigned long pgprot_noncached(unsigned long p) { return p; }

static void *g_shm_pool = (void *)0x1;
static unsigned char g_pool_buf[0x100000];
static unsigned char *g_shmem_addr_base = g_pool_buf;
static int g_pool_alloc_live = 0;
static int g_remap_ret = 0;
static int g_kalloc_live = 0;

static void *kzalloc(size_t sz, gfp_t f)
{
	void *p;

	(void)f;
	p = calloc(1, sz ? sz : 1);
	if (p)
		g_kalloc_live++;
	return p;
}

static void kfree(const void *p)
{
	if (p) {
		g_kalloc_live--;
		free((void *)p);
	}
}

static unsigned long gen_pool_alloc(void *pool, size_t size)
{
	(void)pool;
	if (size == 0 || size > sizeof(g_pool_buf))
		return 0;
	g_pool_alloc_live++;
	return (unsigned long)(uintptr_t)g_pool_buf;
}

static void gen_pool_free(void *pool, unsigned long addr, size_t size)
{
	(void)pool;
	(void)addr;
	(void)size;
	g_pool_alloc_live--;
}

static int remap_pfn_range(struct vm_area_struct *vma, unsigned long addr,
			   unsigned long pfn, unsigned long size, unsigned long prot)
{
	(void)vma; (void)addr; (void)pfn; (void)size; (void)prot;
	return g_remap_ret;
}

struct nlmsghdr {
	uint32_t nlmsg_len;
	uint16_t nlmsg_type;
	uint16_t nlmsg_flags;
	uint32_t nlmsg_seq;
	uint32_t nlmsg_pid;
};
_Static_assert(sizeof(struct nlmsghdr) == 16, "nlmsghdr ABI size must be 16");
#define NLMSG_ALIGNTO 4U
#define NLMSG_ALIGN(len) (((len) + NLMSG_ALIGNTO - 1U) & ~(NLMSG_ALIGNTO - 1U))
#define NLMSG_HDRLEN ((int)NLMSG_ALIGN(sizeof(struct nlmsghdr)))
#define NLMSG_LENGTH(len) ((len) + NLMSG_HDRLEN)
#define NLMSG_DATA(nlh) ((void *)((char *)(nlh) + NLMSG_LENGTH(0)))
#define min_t(type, x, y) ({ \
	type __min1 = (x); \
	type __min2 = (y); \
	__min1 < __min2 ? __min1 : __min2; \
})

struct sk_buff {
	unsigned int len;
	unsigned int data_len;
	unsigned int truesize;
	unsigned char *data;
};
static uint32_t g_sh_recv_nl_pid = 0;
static inline unsigned int skb_headlen(const struct sk_buff *skb)
{
	return skb->len - skb->data_len;
}
static inline struct nlmsghdr *nlmsg_hdr(const struct sk_buff *skb)
{
	return (struct nlmsghdr *)skb->data;
}
static inline int nlmsg_len(const struct nlmsghdr *nlh)
{
	return (int)nlh->nlmsg_len - NLMSG_HDRLEN;
}
static inline int nlmsg_ok(const struct nlmsghdr *nlh, int len)
{
	return len >= (int)sizeof(struct nlmsghdr) &&
	       nlh->nlmsg_len >= (uint32_t)sizeof(struct nlmsghdr) &&
	       nlh->nlmsg_len <= (uint32_t)len;
}

enum shub_conn_module_e {
	MODULE_GNSS = 0,
	MODULE_BT = 1,
	MODULE_WIFI = 2,
	MODULE_MODEM = 3,
	MODULE_CONNSYS = 4,
	MODULE_NUM_MAX = 5,
};
enum shub_conn_driver_state_e { DRIVER_STATE_OFF = 0, DRIVER_STATE_ON = 1 };
struct conn_to_shub_msg {
	enum shub_conn_module_e module;
	enum shub_conn_driver_state_e state;
};
static struct conn_to_shub_msg g_conn_state_backup[MODULE_NUM_MAX];
static int g_ipc_send_cnt = 0;
static u8 g_ipc_last_cmd = 0;
static int sh_ipc_send_msg_sync(int vc, int tag, u8 cmd, void *buf, size_t len)
{
	(void)vc; (void)tag; (void)buf; (void)len;
	g_ipc_send_cnt++;
	g_ipc_last_cmd = cmd;
	return 0;
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wtautological-compare"
#pragma GCC diagnostic ignored "-Wtype-limits"
#include "r8_r5_shub_extracted.inc"
#pragma GCC diagnostic pop

static void *tsan_boot_writer(void *arg)
{
	int states[4] = { 0, 1, 0xCB12, 2 };

	(void)arg;
	for (int i = 0; i < 200; i++)
		atomic_set(&g_shub_boot_state, states[i & 3]);
	return NULL;
}

static void *tsan_boot_reader(void *arg)
{
	(void)arg;
	for (int i = 0; i < 200; i++)
		(void)is_shub_boot_done();
	return NULL;
}

static void test_rc_s1_boot_done(void)
{
	g_dts_enable = true;
	g_ioremap_fail = false;
	g_readl_v1 = (1U << SH_SYS_STATUS_BIT);
	g_readl_v2 = (1U << SH_SYS_STATUS_BIT);
	g_readl_idx = 0;
	g_ioremap_live = 0;

	atomic_set(&g_shub_boot_state, 1);
	EXPECT_TRUE("R8R5_SHUB_BOOT_DONE_STATE_1",
		    is_shub_boot_done() == true && g_ioremap_live == 0,
		    "state=1 rejected or ioremap leak=%d", g_ioremap_live);

	atomic_set(&g_shub_boot_state, 0xCB12);
	EXPECT_TRUE("R8R5_SHUB_BOOT_DONE_LEGACY_CB12",
		    is_shub_boot_done() == true && g_ioremap_live == 0,
		    "state=0xCB12 rejected or ioremap leak=%d", g_ioremap_live);

	int bad_states[] = { 0, 2, 0xCB11, -1 };
	for (size_t i = 0; i < sizeof(bad_states) / sizeof(bad_states[0]); i++) {
		atomic_set(&g_shub_boot_state, bad_states[i]);
		EXPECT_TRUE("R8R5_SHUB_BOOT_DONE_REJECT_OTHER",
			    is_shub_boot_done() == false && g_ioremap_live == 0,
			    "state=%d accepted", bad_states[i]);
	}

	atomic_set(&g_shub_boot_state, 1);
	g_readl_idx = 0;
	g_readl_v1 = (1U << SH_SYS_STATUS_BIT);
	g_readl_v2 = 0;
	EXPECT_TRUE("R8R5_SHUB_BOOT_DONE_SYS_STATUS_GLITCH",
		    is_shub_boot_done() == false && g_ioremap_live == 0,
		    "glitch accepted or leak=%d", g_ioremap_live);

	g_readl_v2 = (1U << SH_SYS_STATUS_BIT);
	g_ioremap_fail = true;
	EXPECT_TRUE("R8R5_SHUB_BOOT_DONE_IOREMAP_FAIL",
		    is_shub_boot_done() == false && g_ioremap_live == 0,
		    "ioremap fail accepted");
	g_ioremap_fail = false;

	g_dts_enable = false;
	g_ioremap_calls = 0;
	EXPECT_TRUE("R8R5_SHUB_BOOT_DONE_DTS_DISABLED",
		    is_shub_boot_done() == false && g_ioremap_calls == 0,
		    "dts disabled called ioremap=%d", g_ioremap_calls);
	g_dts_enable = true;

	pthread_t tw, tr;
	pthread_create(&tw, NULL, tsan_boot_writer, NULL);
	pthread_create(&tr, NULL, tsan_boot_reader, NULL);
	pthread_join(tw, NULL);
	pthread_join(tr, NULL);
	EXPECT_TRUE("R8R5_SHUB_BOOT_DONE_TSAN_NO_LEAK", g_ioremap_live == 0, "leak=%d", g_ioremap_live);
}

static void test_rc_s3_ddr_bounds(void)
{
	unsigned long sdc_end = (unsigned long)SHUB_NS_DDR_SDC_MEM_ADDR + (unsigned long)SHUB_NS_DDR_SDC_MEM_SIZE;
	unsigned long dfx_end = (unsigned long)SHUB_NS_DDR_LOG_BUFFER_ADDR + (unsigned long)SH_DFX_MAP_MAX_SIZE;

	EXPECT_TRUE("R8R5_SDC_UPPER_0X45478000",
		    SHUB_NS_DDR_SDC_MEM_SIZE == 0xf8000UL && sdc_end == 0x45478000UL,
		    "sdc_size=0x%lx sdc_end=0x%lx", (unsigned long)SHUB_NS_DDR_SDC_MEM_SIZE, sdc_end);
	EXPECT_TRUE("R8R5_DFX_UPPER_0X45478000",
		    SH_DFX_MAP_MAX_SIZE == 0x478000UL && dfx_end == 0x45478000UL,
		    "dfx_max=0x%lx dfx_end=0x%lx", (unsigned long)SH_DFX_MAP_MAX_SIZE, dfx_end);

	struct file f = { .private_data = NULL };
	struct vm_area_struct vma = { .vm_start = 0x10000, .vm_end = 0x10000 };
	EXPECT_TRUE("R8R5_SDC_MMAP_ZERO_REJECT", direct_channel_mmap(&f, &vma) == -EINVAL, "zero");

	vma.vm_end = vma.vm_start + 0x1001;
	int rc_unalign = direct_channel_mmap(&f, &vma);
	EXPECT_TRUE("R8R5_SDC_MMAP_UNALIGNED_REJECT", rc_unalign == -EINVAL, "rc=%d", rc_unalign);
	if (f.private_data) {
		kfree(f.private_data);
		f.private_data = NULL;
		g_pool_alloc_live = 0;
	}

	vma.vm_end = vma.vm_start + 0xf9000;
	int rc_over = direct_channel_mmap(&f, &vma);
	EXPECT_TRUE("R8R5_SDC_MMAP_OVERSIZE_REJECT", rc_over == -EINVAL, "rc=%d", rc_over);
	if (f.private_data) {
		kfree(f.private_data);
		f.private_data = NULL;
		g_pool_alloc_live = 0;
	}

	vma.vm_end = vma.vm_start + 0xf8000;
	g_remap_ret = -EAGAIN;
	EXPECT_TRUE("R8R5_SDC_MMAP_REMAP_ROLLBACK",
		    direct_channel_mmap(&f, &vma) == -EAGAIN && f.private_data == NULL &&
		    g_pool_alloc_live == 0 && g_kalloc_live == 0,
		    "live pool=%d k=%d", g_pool_alloc_live, g_kalloc_live);

	g_remap_ret = 0;
	EXPECT_TRUE("R8R5_SDC_MMAP_EXACT_MAX_OK",
		    direct_channel_mmap(&f, &vma) == 0 && f.private_data != NULL,
		    "exact max failed");
	EXPECT_TRUE("R8R5_SDC_MMAP_DUP_EEXIST", direct_channel_mmap(&f, &vma) == -EEXIST, "dup");
	kfree(f.private_data);
	f.private_data = NULL;
	g_pool_alloc_live = 0;

	vma.vm_end = vma.vm_start + 0x478000;
	EXPECT_TRUE("R8R5_DFX_MMAP_EXACT_MAX_OK", sh_dfx_ddr_mmap(&f, &vma) == 0, "dfx max");
	vma.vm_end = vma.vm_start + 0x479000;
	EXPECT_TRUE("R8R5_DFX_MMAP_OVERSIZE_REJECT", sh_dfx_ddr_mmap(&f, &vma) == -EINVAL, "dfx over");

	/*
	 * Real struct nlmsghdr layout (16 B header + contiguous payload):
	 * In positive 3-mode runs allocate exact headlen bytes so ASan catches
	 * any 1-byte over-read; in unpatched mutation runs pad with sentinel 'S'
	 * plus trailing NUL so the old buggy code reports deterministic rc=42.
	 */
	size_t valid_total = (size_t)NLMSG_HDRLEN + 80U;
	unsigned char *valid_buf = malloc(valid_total + 1U);
	EXPECT_TRUE("R8R5_DFX_ALLOC_OK", valid_buf != NULL, "malloc failed");
	memset(valid_buf, 0, valid_total + 1U);
	{
		struct nlmsghdr hdr = {
			.nlmsg_len = (uint32_t)valid_total,
			.nlmsg_type = 0,
			.nlmsg_flags = 0,
			.nlmsg_seq = 1,
			.nlmsg_pid = 123,
		};
		memcpy(valid_buf, &hdr, sizeof(hdr));
		memset(valid_buf + NLMSG_HDRLEN, 'A', 60);
		memset(valid_buf + NLMSG_HDRLEN + 60, 'X', 20);
	}
	struct sk_buff skb = {
		.len = (unsigned int)valid_total,
		.data_len = 0,
		.truesize = 128,
		.data = valid_buf,
	};
	g_sh_recv_nl_pid = 0;
	g_last_msg_log_len = -1;
	sh_dfx_drv_msg_recv(&skb);
	EXPECT_TRUE("R8R5_DFX_MSG_RECV_BOUNDED",
		    g_last_msg_log_len == SH_DFX_MSG_MAX_LEN &&
		    strchr(g_last_msg_log, 'X') == NULL &&
		    g_sh_recv_nl_pid == 123,
		    "len=%d max=%d pid=%u", g_last_msg_log_len, SH_DFX_MSG_MAX_LEN, g_sh_recv_nl_pid);
	free(valid_buf);

	/* P1-02 negative: short skb (skb->len=20, nlmsg_len=100) must be rejected without OOB or pid overwrite */
#ifdef R8R5_MUTATION_UNPATCHED
	unsigned char *short_buf = malloc(128);
	memset(short_buf, 'S', 127);
	short_buf[127] = '\0';
#else
	unsigned char *short_buf = malloc(20);
	memset(short_buf, 'S', 20);
#endif
	{
		struct nlmsghdr hdr = {
			.nlmsg_len = 100,
			.nlmsg_pid = 999,
		};
		memcpy(short_buf, &hdr, sizeof(hdr));
		memcpy(short_buf + NLMSG_HDRLEN, "ABCD", 4);
	}
	struct sk_buff skb_short = { .len = 20, .data_len = 0, .truesize = 64, .data = short_buf };
	g_sh_recv_nl_pid = 123;
	g_last_msg_log_len = -1;
	sh_dfx_drv_msg_recv(&skb_short);
	EXPECT_TRUE("R8R6_DFX_MSG_RECV_SHORT_SKB_REJECT",
		    g_last_msg_log_len == -1 && g_sh_recv_nl_pid == 123,
		    "short skb accepted: log_len=%d pid=%u", g_last_msg_log_len, g_sh_recv_nl_pid);
	free(short_buf);

	/* P1-02 negative: non-linear skb (len=100, data_len=80 => headlen=20, nlmsg_len=100) */
#ifdef R8R5_MUTATION_UNPATCHED
	unsigned char *nl_buf = malloc(128);
	memset(nl_buf, 'N', 127);
	nl_buf[127] = '\0';
#else
	unsigned char *nl_buf = malloc(20);
	memset(nl_buf, 'N', 20);
#endif
	{
		struct nlmsghdr hdr = {
			.nlmsg_len = 100,
			.nlmsg_pid = 888,
		};
		memcpy(nl_buf, &hdr, sizeof(hdr));
		memcpy(nl_buf + NLMSG_HDRLEN, "EFGH", 4);
	}
	struct sk_buff skb_nonlin = { .len = 100, .data_len = 80, .truesize = 128, .data = nl_buf };
	g_sh_recv_nl_pid = 123;
	g_last_msg_log_len = -1;
	sh_dfx_drv_msg_recv(&skb_nonlin);
	EXPECT_TRUE("R8R6_DFX_MSG_RECV_NONLINEAR_REJECT",
		    g_last_msg_log_len == -1 && g_sh_recv_nl_pid == 123,
		    "nonlinear skb accepted: log_len=%d pid=%u", g_last_msg_log_len, g_sh_recv_nl_pid);
	free(nl_buf);

#ifndef R8R5_MUTATION_UNPATCHED
	/* Truncated header (skb->len=12 < NLMSG_HDRLEN=16) */
	unsigned char *tiny_buf = calloc(1, 12);
	struct sk_buff skb_tiny = { .len = 12, .data_len = 0, .truesize = 64, .data = tiny_buf };
	g_last_msg_log_len = -1;
	sh_dfx_drv_msg_recv(&skb_tiny);
	EXPECT_TRUE("R8R6_DFX_MSG_RECV_TINY_HDR_REJECT",
		    g_last_msg_log_len == -1 && g_sh_recv_nl_pid == 123,
		    "tiny hdr accepted: log_len=%d pid=%u", g_last_msg_log_len, g_sh_recv_nl_pid);
	free(tiny_buf);

	/* Non-linear tiny head (len=100, data_len=90 => headlen=10 < 16) */
	unsigned char *nltiny = calloc(1, 10);
	struct sk_buff skb_nltiny = { .len = 100, .data_len = 90, .truesize = 128, .data = nltiny };
	g_last_msg_log_len = -1;
	sh_dfx_drv_msg_recv(&skb_nltiny);
	EXPECT_TRUE("R8R6_DFX_MSG_RECV_NL_TINY_REJECT",
		    g_last_msg_log_len == -1 && g_sh_recv_nl_pid == 123,
		    "nl tiny accepted");
	free(nltiny);

	/* Corrupted data_len > len */
	struct sk_buff skb_bad_dl = { .len = 20, .data_len = 30, .truesize = 64, .data = NULL };
	g_last_msg_log_len = -1;
	sh_dfx_drv_msg_recv(&skb_bad_dl);
	EXPECT_TRUE("R8R6_DFX_MSG_RECV_BAD_DATALEN_REJECT",
		    g_last_msg_log_len == -1 && g_sh_recv_nl_pid == 123,
		    "bad data_len accepted");

	/* nlmsg_len < NLMSG_HDRLEN (12 < 16) with skb->len=20 */
	unsigned char *under_buf = calloc(1, 20);
	{
		struct nlmsghdr hdr = { .nlmsg_len = 12, .nlmsg_pid = 777 };
		memcpy(under_buf, &hdr, sizeof(hdr));
	}
	struct sk_buff skb_under = { .len = 20, .data_len = 0, .truesize = 64, .data = under_buf };
	g_last_msg_log_len = -1;
	sh_dfx_drv_msg_recv(&skb_under);
	EXPECT_TRUE("R8R6_DFX_MSG_RECV_UNDERFLOW_NLLEN_REJECT",
		    g_last_msg_log_len == -1 && g_sh_recv_nl_pid == 123,
		    "underflow nlmsg_len accepted: log_len=%d pid=%u", g_last_msg_log_len, g_sh_recv_nl_pid);
	free(under_buf);

	/* Exact header-only packet (len=16, nlmsg_len=16, 0-byte payload, non-NUL) */
	unsigned char *hdr_only = malloc(16);
	{
		struct nlmsghdr hdr = { .nlmsg_len = 16, .nlmsg_pid = 456 };
		memcpy(hdr_only, &hdr, sizeof(hdr));
	}
	struct sk_buff skb_hdr_only = { .len = 16, .data_len = 0, .truesize = 64, .data = hdr_only };
	g_last_msg_log_len = -1;
	sh_dfx_drv_msg_recv(&skb_hdr_only);
	EXPECT_TRUE("R8R6_DFX_MSG_RECV_EMPTY_PAYLOAD_OK",
		    g_last_msg_log_len == -1 && g_sh_recv_nl_pid == 456,
		    "empty payload: log_len=%d pid=%u", g_last_msg_log_len, g_sh_recv_nl_pid);
	free(hdr_only);

	/* Exact 4-byte non-NUL payload (len=20, nlmsg_len=20) with exact malloc(20) */
	unsigned char *exact4 = malloc(20);
	{
		struct nlmsghdr hdr = { .nlmsg_len = 20, .nlmsg_pid = 321 };
		memcpy(exact4, &hdr, sizeof(hdr));
		memcpy(exact4 + 16, "TEST", 4);
	}
	struct sk_buff skb_e4 = { .len = 20, .data_len = 0, .truesize = 64, .data = exact4 };
	g_last_msg_log_len = -1;
	sh_dfx_drv_msg_recv(&skb_e4);
	EXPECT_TRUE("R8R6_DFX_MSG_RECV_EXACT4_NON_NUL_OK",
		    g_last_msg_log_len == 4 && strcmp(g_last_msg_log, "TEST") == 0 && g_sh_recv_nl_pid == 321,
		    "exact4: len=%d msg=%s pid=%u", g_last_msg_log_len, g_last_msg_log, g_sh_recv_nl_pid);
	free(exact4);

	/* NULL skb and NULL skb->data */
	sh_dfx_drv_msg_recv(NULL);
	struct sk_buff skb_nulldata = { .len = 20, .data_len = 0, .truesize = 64, .data = NULL };
	sh_dfx_drv_msg_recv(&skb_nulldata);
	EXPECT_TRUE("R8R6_DFX_MSG_RECV_NULL_SAFE", g_sh_recv_nl_pid == 321, "null altered pid");
#endif

	/* shub_conn_notify_state bounds */
	g_ipc_send_cnt = 0;
	shub_conn_notify_state(NULL);
	struct conn_to_shub_msg bad_hi = { .module = MODULE_NUM_MAX, .state = DRIVER_STATE_ON };
	shub_conn_notify_state(&bad_hi);
	EXPECT_TRUE("R8R5_CONN_NOTIFY_REJECT_INVALID", g_ipc_send_cnt == 0, "cnt=%d", g_ipc_send_cnt);

	struct conn_to_shub_msg ok_m = { .module = MODULE_WIFI, .state = DRIVER_STATE_ON };
	shub_conn_notify_state(&ok_m);
	EXPECT_TRUE("R8R5_CONN_NOTIFY_VALID",
		    g_ipc_send_cnt == 1 && g_ipc_last_cmd == CONN_MSG_TO_CMD(MODULE_WIFI, DRIVER_STATE_ON),
		    "cnt=%d cmd=0x%x", g_ipc_send_cnt, g_ipc_last_cmd);
}

int main(void)
{
	int fd_before = count_open_fds();

	test_rc_s1_boot_done();
	test_rc_s3_ddr_bounds();

	int fd_after = count_open_fds();
	EXPECT_TRUE("FD_DELTA_ZERO", fd_before >= 0 && fd_before == fd_after,
		    "fd_before=%d fd_after=%d", fd_before, fd_after);

	if (g_failures > 0) {
		fprintf(stderr, "R8_R5_SHUB_SUITE_FAILED failures=%d\n", g_failures);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("R8_R5_SHUB_SUITE_PASS fd_delta=0\n");
	return 0;
}
