// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source test suite for FIX-61867-R8-CLOSURE-ALL10-MODULES-20261216
 * Covers layered commits 0012..0019 (verbatim extracted functions) + 8-thread TSan stress:
 *   - 0012 wwan_gpio_pwrctl.ko: gpiod init/dir/fallback, pmic_en toggle, IRQ/work lifecycle
 *   - 0013 xring_smmu.ko: arm_smmu_domain_alloc_paging pgsize_bitmap = -1UL
 *   - 0014 xr_regulator.ko: idempotent enable, REGULATOR_EVENT_ABORT_ENABLE, ulldo5 guard
 *   - 0015 xr-pmic-spmi.ko: data0 slave-id encoding, fid!=0 rejection, bulk >=0x2000 FF-A
 *   - 0016 xring_audio_asoc.ko: zero dup xr-audif register, audif_clk_status_read==0, hw_soc bridge
 *   - 0017 shub_boot.ko: blank/unblank async IPC, FIRQ ch2 cb, probe retry + clean rollback/remove
 *   - 0018 wlan_drv_gen4m_eap_6639.ko: strong kalBoostCpuPolicy EMA/margin/clamp/PER/TSan
 *   - 0019 xring_mpam.ko: TRM-safe RO readback with PART_SEL restore, partids/QoS sysfs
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
#include <sys/types.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint8_t u_int8_t;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef unsigned long phys_addr_t;

#define BIT(nr) (1UL << (nr))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PAGE_SIZE 4096U
#define U16_MAX ((u16)0xffffU)
#define TRUE 1
#define FALSE 0
#define EOK 0
#define MAX_ERRNO 4095
#define GFP_KERNEL 0
#define __init
#define __read_mostly
#define __iomem
#define noinline

#define READ_ONCE(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define WRITE_ONCE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)

static inline void *ERR_PTR(long err) { return (void *)(intptr_t)err; }
static inline long PTR_ERR(const void *ptr) { return (long)(intptr_t)ptr; }
static inline bool IS_ERR(const void *ptr)
{
	return (uintptr_t)ptr >= (uintptr_t)(-MAX_ERRNO);
}
static inline bool IS_ERR_OR_NULL(const void *ptr)
{
	return !ptr || IS_ERR(ptr);
}

static int g_failures = 0;

static void record_fail(const char *tag, const char *fmt, ...)
{
	va_list ap;

	__atomic_fetch_add(&g_failures, 1, __ATOMIC_SEQ_CST);
	fprintf(stderr, "[FAIL] %s: ", tag);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

#define CHECK(tag, cond, fmt, ...) \
	do { \
		if (!(cond)) \
			record_fail((tag), (fmt), ##__VA_ARGS__); \
	} while (0)

static int count_open_fds(void)
{
	DIR *d = opendir("/proc/self/fd");
	struct dirent *de;
	int cnt = 0;

	if (!d)
		return -1;
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] != '.')
			cnt++;
	}
	closedir(d);
	return cnt;
}

/* Common kernel primitives */
struct device_node { int dummy; };
struct device {
	const char *name;
	struct device_node *of_node;
	void *drvdata;
};
struct platform_device { struct device dev; };
struct list_head { struct list_head *next, *prev; };
static inline void INIT_LIST_HEAD(struct list_head *l) { l->next = l; l->prev = l; }
typedef struct { int v; } atomic_t;
#define ATOMIC_INIT(x) { (x) }
static inline int atomic_read(const atomic_t *a) { return __atomic_load_n(&a->v, __ATOMIC_SEQ_CST); }
static inline void atomic_set(atomic_t *a, int v) { __atomic_store_n(&a->v, v, __ATOMIC_SEQ_CST); }

struct mutex { pthread_mutex_t m; };
#define DEFINE_MUTEX(name) static struct mutex name = { .m = PTHREAD_MUTEX_INITIALIZER }
static inline void mutex_init(struct mutex *mu) { pthread_mutex_init(&mu->m, NULL); }
static inline void mutex_lock(struct mutex *mu) { pthread_mutex_lock(&mu->m); }
static inline void mutex_unlock(struct mutex *mu) { pthread_mutex_unlock(&mu->m); }
static inline int mutex_trylock(struct mutex *mu) { return pthread_mutex_trylock(&mu->m) == 0; }

typedef struct { pthread_mutex_t m; } spinlock_t;
static inline void spin_lock_init(spinlock_t *s) { pthread_mutex_init(&s->m, NULL); }
#define spin_lock_irqsave(s, flags) do { (flags) = 0; pthread_mutex_lock(&(s)->m); } while (0)
#define spin_unlock_irqrestore(s, flags) do { (void)(flags); pthread_mutex_unlock(&(s)->m); } while (0)

struct work_struct {
	void (*func)(struct work_struct *);
	int initialized;
	int cancelled;
	int flushed;
};
#define INIT_WORK(w, fn) do { (w)->func = (fn); (w)->initialized = 1; (w)->cancelled = 0; (w)->flushed = 0; } while (0)

static inline void clear_bit(int nr, unsigned long *addr) { *addr &= ~(1UL << nr); }
static inline void set_bit(int nr, unsigned long *addr) { *addr |= (1UL << nr); }
static inline int test_bit(int nr, const unsigned long *addr) { return ((*addr) >> nr) & 1; }
static inline void *dev_get_drvdata(const struct device *d) { return d ? d->drvdata : NULL; }

#define pr_info(fmt, ...) do { (void)sizeof(printf(fmt, ##__VA_ARGS__)); } while (0)
#define pr_warn(fmt, ...) do { (void)sizeof(printf(fmt, ##__VA_ARGS__)); } while (0)
#define pr_err(fmt, ...)  do { (void)sizeof(printf(fmt, ##__VA_ARGS__)); } while (0)
#define dev_info(d, fmt, ...) do { (void)(d); (void)sizeof(printf(fmt, ##__VA_ARGS__)); } while (0)
#define dev_warn(d, fmt, ...) do { (void)(d); (void)sizeof(printf(fmt, ##__VA_ARGS__)); } while (0)
#define dev_err(d, fmt, ...)  do { (void)(d); (void)sizeof(printf(fmt, ##__VA_ARGS__)); } while (0)
#define dev_dbg(d, fmt, ...)  do { (void)(d); (void)sizeof(printf(fmt, ##__VA_ARGS__)); } while (0)
#define udelay(us) do { (void)(us); } while (0)
#define mdelay(ms) do { (void)(ms); } while (0)
#define msleep(ms) do { (void)(ms); } while (0)
static int g_usleep_calls = 0;
static inline void usleep_range(unsigned long lo, unsigned long hi)
{
	(void)lo;
	(void)hi;
	__atomic_fetch_add(&g_usleep_calls, 1, __ATOMIC_SEQ_CST);
}

static inline int sprintf_s(char *buf, size_t max_sz, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, max_sz, fmt, ap);
	va_end(ap);
	return n;
}

static inline int scnprintf(char *buf, size_t size, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (size == 0)
		return 0;
	va_start(ap, fmt);
	n = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	if (n < 0)
		return 0;
	if ((size_t)n >= size)
		return (int)(size - 1);
	return n;
}

static inline int kstrtobool(const char *s, bool *res)
{
	if (!s || !res)
		return -EINVAL;
	if (s[0] == '1' || s[0] == 'y' || s[0] == 'Y') {
		*res = true;
		return 0;
	}
	if (s[0] == '0' || s[0] == 'n' || s[0] == 'N') {
		*res = false;
		return 0;
	}
	return -EINVAL;
}

static inline int kstrtou16(const char *s, unsigned int base, u16 *res)
{
	char *end = NULL;
	unsigned long v;

	if (!s || !res)
		return -EINVAL;
	errno = 0;
	v = strtoul(s, &end, (int)base);
	if (errno || end == s || v > U16_MAX)
		return -EINVAL;
	*res = (u16)v;
	return 0;
}

/* =========================================================================
 * MODULE 1 (0012): wwan_gpio_pwrctl.ko
 * ========================================================================= */
#define IRQ_NOTCONNECTED INT_MIN
#define IRQF_TRIGGER_RISING  0x00000001UL
#define IRQF_TRIGGER_FALLING 0x00000002UL
#define IRQF_NO_SUSPEND      0x00004000UL
#define PWRCTL_REBOOT_TRIGGER_MODE    (IRQF_TRIGGER_FALLING | IRQF_TRIGGER_RISING)
#define PWRCTL_PCIE_WAKE_TRIGGER_MODE (IRQF_TRIGGER_FALLING | IRQF_TRIGGER_RISING)
#define PWRCTL_GPIO_PMIC_EN     "pmic-en"
#define PWRCTL_GPIO_MODEM_CTRL  "pmic-rst"
#define PWRCTL_GPIO_REBOOT_INT  "reset-eint"
#define PWRCTL_GPIO_MODOME_DUMP "md-dump"
#define PWRCTL_GPIO_FAULT_BAR   "pmic-faultb"
#define PWRCTL_GPIO_PCIE_WAKE   "pcie-wake"
#define PWRCTL_SKIP_SUSPEND_OFF 0

typedef int irqreturn_t;
#define IRQ_HANDLED 1
typedef irqreturn_t (*irq_handler_t)(int, void *);

enum gpiod_flags {
	GPIOD_ASIS = 0,
	GPIOD_IN = 1,
	GPIOD_OUT_LOW = 3,
	GPIOD_OUT_HIGH = 7,
};
#define GPIOF_IN            0x01UL
#define GPIOF_OUT_INIT_LOW  0x00UL
#define GPIOF_OUT_INIT_HIGH 0x02UL

struct gpio_desc {
	int pin;
	int dir; /* 0=unset, 1=in, 2=out */
	int val;
	int req_one_called;
};

#define MAX_MOCK_PINS 16
static struct gpio_desc g_mock_pins[MAX_MOCK_PINS];
static int g_mock_gpiod_get_enoent = 1;
static int g_mock_pin_ebusy = -1;
static int g_mock_irq_active[64];
static unsigned long g_mock_irq_flags[64];
static int g_mock_irq_req_count = 0;
static int g_mock_irq_free_count = 0;
static int g_mock_cancel_before_free_bug = 0;
static int g_mock_irq_req_before_init_work_bug = 0;
static int g_mock_debounce_glitch_step = -1;
static int g_mock_debounce_reads = 0;

static void wwan_mock_reset(void)
{
	int i;

	memset(g_mock_pins, 0, sizeof(g_mock_pins));
	for (i = 0; i < MAX_MOCK_PINS; i++)
		g_mock_pins[i].pin = i + 100;
	g_mock_gpiod_get_enoent = 1;
	g_mock_pin_ebusy = -1;
	memset(g_mock_irq_active, 0, sizeof(g_mock_irq_active));
	memset(g_mock_irq_flags, 0, sizeof(g_mock_irq_flags));
	g_mock_irq_req_count = 0;
	g_mock_irq_free_count = 0;
	g_mock_cancel_before_free_bug = 0;
	g_mock_irq_req_before_init_work_bug = 0;
	g_mock_debounce_glitch_step = -1;
	g_mock_debounce_reads = 0;
}

static int mock_label_to_idx(const char *label)
{
	if (!label) return -1;
	if (strcmp(label, PWRCTL_GPIO_MODEM_CTRL) == 0) return 0;
	if (strcmp(label, PWRCTL_GPIO_PMIC_EN) == 0) return 1;
	if (strcmp(label, PWRCTL_GPIO_REBOOT_INT) == 0) return 2;
	if (strcmp(label, PWRCTL_GPIO_MODOME_DUMP) == 0) return 3;
	if (strcmp(label, PWRCTL_GPIO_FAULT_BAR) == 0) return 4;
	if (strcmp(label, PWRCTL_GPIO_PCIE_WAKE) == 0) return 5;
	return -1;
}

static struct gpio_desc *devm_gpiod_get(struct device *dev, const char *label, enum gpiod_flags flags)
{
	int idx = mock_label_to_idx(label);

	(void)dev;
	if (g_mock_gpiod_get_enoent)
		return ERR_PTR(-ENOENT);
	if (idx < 0)
		return ERR_PTR(-ENOENT);
	if (flags == GPIOD_OUT_HIGH) { g_mock_pins[idx].dir = 2; g_mock_pins[idx].val = 1; }
	else if (flags == GPIOD_OUT_LOW) { g_mock_pins[idx].dir = 2; g_mock_pins[idx].val = 0; }
	else if (flags == GPIOD_IN) { g_mock_pins[idx].dir = 1; }
	return &g_mock_pins[idx];
}

static int of_get_named_gpio(struct device_node *np, const char *label, int idx_arg)
{
	int idx = mock_label_to_idx(label);

	(void)np;
	(void)idx_arg;
	return idx >= 0 ? (100 + idx) : -ENOENT;
}

static int devm_gpio_request_one(struct device *dev, unsigned int pin, unsigned long gflags, const char *label)
{
	int idx = (int)pin - 100;

	(void)dev;
	(void)label;
	if (idx < 0 || idx >= MAX_MOCK_PINS)
		return -EINVAL;
	if ((int)pin == g_mock_pin_ebusy)
		return -EBUSY;
	g_mock_pins[idx].req_one_called = 1;
	if (gflags == GPIOF_IN) { g_mock_pins[idx].dir = 1; }
	else { g_mock_pins[idx].dir = 2; g_mock_pins[idx].val = (gflags == GPIOF_OUT_INIT_HIGH) ? 1 : 0; }
	return 0;
}

static struct gpio_desc *gpio_to_desc(unsigned int pin)
{
	int idx = (int)pin - 100;

	if (idx < 0 || idx >= MAX_MOCK_PINS)
		return NULL;
	return &g_mock_pins[idx];
}

static int desc_to_gpio(const struct gpio_desc *d) { return d ? d->pin : -EINVAL; }

static int gpiod_direction_output(struct gpio_desc *d, int v)
{
	if (!d) return -EINVAL;
	d->dir = 2;
	d->val = v ? 1 : 0;
	return 0;
}

static int gpiod_direction_input(struct gpio_desc *d)
{
	if (!d) return -EINVAL;
	d->dir = 1;
	return 0;
}

static void gpiod_set_value(struct gpio_desc *d, int v)
{
	if (d && d->dir == 2)
		d->val = v ? 1 : 0;
}

static int gpiod_get_value(const struct gpio_desc *d)
{
	if (!d)
		return -EINVAL;
	g_mock_debounce_reads++;
	if (g_mock_debounce_glitch_step >= 0 && g_mock_debounce_reads == g_mock_debounce_glitch_step)
		return !d->val;
	return d->val;
}

static void gpio_set_value(int pin, int v)
{
	struct gpio_desc *d = gpio_to_desc((unsigned int)pin);

	if (d && d->dir == 2)
		d->val = v ? 1 : 0;
}

static int gpio_get_value(int pin)
{
	struct gpio_desc *d = gpio_to_desc((unsigned int)pin);

	return d ? gpiod_get_value(d) : 0;
}

static int gpiod_to_irq(const struct gpio_desc *d) { return d ? (d->pin - 100 + 20) : -EINVAL; }
static int gpio_to_irq(int pin) { return (pin >= 100 && pin < 116) ? (pin - 100 + 20) : -EINVAL; }

struct pwrctl_gpio {
#ifdef R8C_WWAN_LEGACY_INT_GPIO
	int pmic_en;
	int mode_ctrl;
	int reboot;
	int modem_dump;
	int faultb;
	int pcie_wake;
#else
	struct gpio_desc *pmic_en;
	struct gpio_desc *mode_ctrl;
	struct gpio_desc *reboot;
	struct gpio_desc *modem_dump;
	struct gpio_desc *faultb;
	struct gpio_desc *pcie_wake;
#endif
};

struct pwrctl_irq {
	int reboot;
	int faultb;
	int pcie_wake;
};

struct pwrctl_pm { int state; unsigned long flags; };
struct pwrctl_mdev;
struct pwrctl_dev_mngr {
	struct pwrctl_mdev *mdev;
	struct device *dev;
	struct pwrctl_gpio gpio;
	struct pwrctl_irq irq;
	struct mutex op_lock;
	struct work_struct eint_work;
	struct work_struct faultb_work;
	struct work_struct pcie_wake_work;
	struct mutex notify_lock;
};
struct pwrctl_mdev {
	struct platform_device *pdev;
	struct pwrctl_pm pm;
	struct pwrctl_dev_mngr dev_mngr;
};

static struct pwrctl_mdev *mdev __attribute__((unused)) = NULL;
static struct pwrctl_dev_mngr *dev_mngr = NULL;

static int devm_request_irq(struct device *dev, unsigned int irq, irq_handler_t handler,
			    unsigned long flags, const char *name, void *dev_id)
{
	(void)dev;
	(void)handler;
	(void)name;
	(void)dev_id;
	if (irq >= 64)
		return -EINVAL;
	if (dev_mngr && (!dev_mngr->eint_work.initialized || !dev_mngr->faultb_work.initialized))
		g_mock_irq_req_before_init_work_bug = 1;
	if (g_mock_irq_active[irq])
		return -EBUSY;
	g_mock_irq_active[irq] = 1;
	g_mock_irq_flags[irq] = flags;
	g_mock_irq_req_count++;
	return 0;
}

static int enable_irq_wake(unsigned int irq) { (void)irq; return 0; }
static int disable_irq_wake(unsigned int irq) { (void)irq; return 0; }
static void enable_irq(unsigned int irq) { (void)irq; }
static void disable_irq(unsigned int irq) { (void)irq; }
static void devm_free_irq(struct device *dev, unsigned int irq, void *dev_id)
{
	(void)dev;
	(void)dev_id;
	if (irq < 64 && g_mock_irq_active[irq]) {
		g_mock_irq_active[irq] = 0;
		g_mock_irq_free_count++;
	}
}
static void mtk_pwrctl_clear_irq(int irq) { (void)irq; }
static void cancel_work_sync(struct work_struct *w)
{
	if (dev_mngr) {
		if ((dev_mngr->irq.reboot != (int)IRQ_NOTCONNECTED && dev_mngr->irq.reboot >= 0 && dev_mngr->irq.reboot < 64 && g_mock_irq_active[dev_mngr->irq.reboot]) ||
		    (dev_mngr->irq.faultb != (int)IRQ_NOTCONNECTED && dev_mngr->irq.faultb >= 0 && dev_mngr->irq.faultb < 64 && g_mock_irq_active[dev_mngr->irq.faultb]) ||
		    (dev_mngr->irq.pcie_wake != (int)IRQ_NOTCONNECTED && dev_mngr->irq.pcie_wake >= 0 && dev_mngr->irq.pcie_wake < 64 && g_mock_irq_active[dev_mngr->irq.pcie_wake]))
			g_mock_cancel_before_free_bug = 1;
	}
	w->cancelled = 1;
}
static void flush_work(struct work_struct *w)
{
	cancel_work_sync(w);
	w->flushed = 1;
}
static irqreturn_t mtk_pwrctl_eint_handler(int irq, void *arg) { (void)irq; (void)arg; return IRQ_HANDLED; }
static irqreturn_t mtk_pwrctl_faultb_handler(int irq, void *arg) { (void)irq; (void)arg; return IRQ_HANDLED; }
static irqreturn_t mtk_pwrctl_pcie_wake_handler(int irq, void *arg) { (void)irq; (void)arg; return IRQ_HANDLED; }
static void mtk_pwrctl_eint_work(struct work_struct *w) { (void)w; }
static void mtk_pwrctl_faultb_int_work(struct work_struct *w) { (void)w; }
static void mtk_pwrctl_pcie_wake_work(struct work_struct *w) { (void)w; }
static void mtk_power_irq_unregister(struct pwrctl_dev_mngr *dm);
static void xiaomi_modem_power_irq_unregister(void) { }

#include "r8c_wwan_extracted.inc"

static void test_0012_wwan_pwrctl(void)
{
	struct device_node dn = { 1 };
	struct platform_device pdev = { .dev = { .name = "wwan", .of_node = &dn } };
	struct pwrctl_mdev local_mdev;

	wwan_mock_reset();
	memset(&local_mdev, 0, sizeof(local_mdev));
	local_mdev.pdev = &pdev;
	mdev = &local_mdev;
	g_mock_pin_ebusy = 101; /* simulate pmic-en shared with pcie0 ep-pmic-en-gpio */

	mtk_pwrctl_dev_param_init(&local_mdev);
	mtk_pwrctl_dev_gpio_init(&local_mdev.dev_mngr);

	CHECK("R8C_WWAN_GPIO_DIR_INIT",
	      g_mock_pins[0].dir == 2 && g_mock_pins[0].val == 1 &&
	      g_mock_pins[1].dir == 2 && g_mock_pins[1].val == 0 &&
	      g_mock_pins[2].dir == 1 &&
	      g_mock_pins[3].dir == 2 && g_mock_pins[3].val == 0 &&
	      g_mock_pins[4].dir == 1 && g_mock_pins[5].dir == 1,
	      "directions/init levels wrong: mode=%d/%d pmic=%d/%d rbt=%d dmp=%d/%d fb=%d wk=%d",
	      g_mock_pins[0].dir, g_mock_pins[0].val, g_mock_pins[1].dir, g_mock_pins[1].val,
	      g_mock_pins[2].dir, g_mock_pins[3].dir, g_mock_pins[3].val,
	      g_mock_pins[4].dir, g_mock_pins[5].dir);

	/* Drive pmic_en high and verify hardware pin reads back 1 */
#ifdef R8C_WWAN_LEGACY_INT_GPIO
	gpio_set_value(local_mdev.dev_mngr.gpio.pmic_en, 1);
#else
	mtk_pwrctl_gpio_set_value(local_mdev.dev_mngr.gpio.pmic_en, 1);
#endif
	CHECK("R8C_WWAN_PMIC_EN_TOGGLE", g_mock_pins[1].val == 1,
	      "pmic_en did not drive high (val=%d dir=%d)", g_mock_pins[1].val, g_mock_pins[1].dir);

	/* Verify reboot & faultb IRQs registered in dev_gpio_init with IRQF_NO_SUSPEND & work initialized first */
	CHECK("R8C_WWAN_IRQ_WORK_LIFECYCLE",
	      g_mock_irq_req_count == 2 &&
	      g_mock_irq_active[22] == 1 && (g_mock_irq_flags[22] & IRQF_NO_SUSPEND) &&
	      g_mock_irq_active[24] == 1 && (g_mock_irq_flags[24] & IRQF_NO_SUSPEND) &&
	      g_mock_irq_req_before_init_work_bug == 0,
	      "init IRQs bad: cnt=%d act22=%d act24=%d fl22=0x%lx pre_work_bug=%d",
	      g_mock_irq_req_count, g_mock_irq_active[22], g_mock_irq_active[24],
	      g_mock_irq_flags[22], g_mock_irq_req_before_init_work_bug);

	/* Idempotent second register adds only pcie_wake (irq 25), no double request */
	mtk_power_irq_register(&local_mdev.dev_mngr);
	CHECK("R8C_WWAN_IRQ_IDEMPOTENT",
	      g_mock_irq_req_count == 3 && g_mock_irq_active[25] == 1,
	      "idempotent register failed: cnt=%d act25=%d", g_mock_irq_req_count, g_mock_irq_active[25]);

	/* Debounce: stable true, transient glitch false */
	g_mock_pins[2].val = 1;
	g_mock_debounce_glitch_step = -1;
	g_mock_debounce_reads = 0;
	bool db_ok = mtk_pwrctl_gpio_debounce(local_mdev.dev_mngr.gpio.reboot, true);
	g_mock_debounce_glitch_step = 5;
	g_mock_debounce_reads = 0;
	bool db_glitch = mtk_pwrctl_gpio_debounce(local_mdev.dev_mngr.gpio.reboot, true);
	CHECK("R8C_WWAN_DEBOUNCE", db_ok && !db_glitch, "debounce ok=%d glitch=%d", db_ok, db_glitch);

	/* Teardown frees ALL 3 IRQs BEFORE cancel_work_sync, zero leaks */
	mtk_pwrctl_dev_gpio_uninit(&local_mdev.dev_mngr);
	CHECK("R8C_WWAN_IRQ_SYMMETRIC_FREE",
	      g_mock_irq_free_count == 3 &&
	      g_mock_irq_active[22] == 0 && g_mock_irq_active[24] == 0 && g_mock_irq_active[25] == 0 &&
	      g_mock_cancel_before_free_bug == 0 &&
	      local_mdev.dev_mngr.eint_work.cancelled == 1 &&
	      local_mdev.dev_mngr.faultb_work.cancelled == 1 &&
	      local_mdev.dev_mngr.pcie_wake_work.cancelled == 1,
	      "teardown bad: free=%d act=(%d,%d,%d) order_bug=%d cancel=(%d,%d,%d)",
	      g_mock_irq_free_count, g_mock_irq_active[22], g_mock_irq_active[24], g_mock_irq_active[25],
	      g_mock_cancel_before_free_bug, local_mdev.dev_mngr.eint_work.cancelled,
	      local_mdev.dev_mngr.faultb_work.cancelled, local_mdev.dev_mngr.pcie_wake_work.cancelled);

	dev_mngr = NULL;
	mdev = NULL;
}

/* =========================================================================
 * MODULE 2 (0013): xring_smmu.ko
 * ========================================================================= */
#define IOMMU_DOMAIN_UNMANAGED 1
struct iommu_domain {
	unsigned int type;
	unsigned long pgsize_bitmap;
};
static struct iommu_domain g_mock_smmu_dom;
static int g_mock_smmu_alloc_fail = 0;
static struct iommu_domain *arm_smmu_domain_alloc(unsigned int type)
{
	if (g_mock_smmu_alloc_fail)
		return NULL;
	memset(&g_mock_smmu_dom, 0, sizeof(g_mock_smmu_dom));
	g_mock_smmu_dom.type = type;
	return &g_mock_smmu_dom;
}

#include "r8c_smmu_extracted.inc"

static void test_0013_xring_smmu(void)
{
	struct device dev = { .name = "smmu_dev" };
	struct iommu_domain *dom;

	g_mock_smmu_alloc_fail = 0;
	dom = arm_smmu_domain_alloc_paging(&dev);
	CHECK("R8C_SMMU_PGSIZE_BITMAP_INIT",
	      dom != NULL && dom->pgsize_bitmap == (unsigned long)-1UL,
	      "pgsize_bitmap=0x%lx (expected -1UL)", dom ? dom->pgsize_bitmap : 0UL);

	g_mock_smmu_alloc_fail = 1;
	dom = arm_smmu_domain_alloc_paging(&dev);
	CHECK("R8C_SMMU_NULL_SAFE", dom == NULL, "expected NULL on alloc failure");
}

/* =========================================================================
 * MODULE 3 (0014): xr_regulator.ko
 * ========================================================================= */
#define REGULATOR_EVENT_ABORT_ENABLE 0x08000000
#define REGULATOR_EVENT_PRE_ENABLE   0x20000000
#define FID_BL31_PMIC_REGULATOR_IS_EN  0x101
#define FID_BL31_PMIC_REGULATOR_ENABLE 0x102

struct blocking_notifier_head { int dummy; };
struct regulator_desc { int id; const char *name; };
struct xr_regulator_manager {
	void (*on_sub_regulator_enabling)(struct xr_regulator_manager *, void *);
};
struct regulator_dev {
	struct device dev;
	const struct regulator_desc *desc;
	struct blocking_notifier_head notifier;
	void *supply;
	void *regmap;
	int use_count;
};

static int g_reg_sec_hw_enabled = 0;
static int g_reg_ffa_enable_calls = 0;
static int g_reg_ffa_is_en_calls = 0;
static int g_reg_ffa_enable_ret = 0;
static int g_reg_nonsec_enable_calls = 0;
static int g_reg_nonsec_enable_ret = 0;
static unsigned long g_reg_last_event = 0;
static int g_reg_abort_events = 0;

static bool xr_regulator_is_sec(int id) { return id >= 20; }
static void *regulator_get_drvdata(void *s) { return s; }
static int blocking_notifier_call_chain(struct blocking_notifier_head *nh, unsigned long val, void *v)
{
	(void)nh;
	(void)v;
	g_reg_last_event = val;
	if (val == REGULATOR_EVENT_ABORT_ENABLE)
		g_reg_abort_events++;
	return 0;
}
static int xr_regulator_ffa_direct_message(struct device *dev, unsigned long fid,
					   unsigned long id, unsigned long arg, unsigned long *out)
{
	(void)dev; (void)id; (void)arg;
	if (fid == FID_BL31_PMIC_REGULATOR_IS_EN) {
		g_reg_ffa_is_en_calls++;
		if (out) *out = (unsigned long)g_reg_sec_hw_enabled;
		return 0;
	}
	if (fid == FID_BL31_PMIC_REGULATOR_ENABLE) {
		g_reg_ffa_enable_calls++;
		return g_reg_ffa_enable_ret;
	}
	return -EINVAL;
}
static int xr_regulator_is_enabled(void *regmap, int id)
{
	(void)regmap; (void)id;
	return 0;
}
static int xr_regulator_enable(void *regmap, int id, int en)
{
	(void)regmap; (void)id; (void)en;
	g_reg_nonsec_enable_calls++;
	return g_reg_nonsec_enable_ret;
}

#include "r8c_regulator_extracted.inc"

static void test_0014_xr_regulator(void)
{
	struct regulator_desc d_mbuck5 = { .id = 25, .name = "mbuck5" };
	struct regulator_desc d_ulldo5 = { .id = 28, .name = "ulldo5" };
	struct regulator_desc d_nonsec = { .id = 5, .name = "ldo5" };
	struct regulator_dev rdev;
	int ret;

	/* 1. mbuck5 already ON in hardware -> enable must short-circuit return 0 with 0 FF-A enable calls */
	memset(&rdev, 0, sizeof(rdev));
	rdev.desc = &d_mbuck5;
	g_reg_sec_hw_enabled = 1;
	g_reg_ffa_enable_calls = 0;
	g_reg_ffa_enable_ret = -EPERM; /* BL31 would error if called */
	g_reg_last_event = 0;
	ret = pmic_regulator_enable(&rdev);
	CHECK("R8C_REGULATOR_IDEMPOTENT_ENABLE",
	      ret == 0 && g_reg_ffa_enable_calls == 0 && g_reg_last_event == 0,
	      "ret=%d ffa_en_calls=%d last_evt=0x%lx", ret, g_reg_ffa_enable_calls, g_reg_last_event);

	/* 2. Enable failure emits REGULATOR_EVENT_ABORT_ENABLE on BOTH sec and non-sec */
	g_reg_sec_hw_enabled = 0;
	g_reg_ffa_enable_calls = 0;
	g_reg_ffa_enable_ret = -EIO;
	g_reg_abort_events = 0;
	ret = pmic_regulator_enable(&rdev);
	CHECK("R8C_REGULATOR_ABORT_ENABLE_SEC",
	      ret == -EIO && g_reg_ffa_enable_calls == 1 && g_reg_abort_events == 1,
	      "sec fail ret=%d calls=%d abort=%d", ret, g_reg_ffa_enable_calls, g_reg_abort_events);

	rdev.desc = &d_nonsec;
	g_reg_nonsec_enable_calls = 0;
	g_reg_nonsec_enable_ret = -EBUSY;
	ret = pmic_regulator_enable(&rdev);
	CHECK("R8C_REGULATOR_ABORT_ENABLE_NONSEC",
	      ret == -EBUSY && g_reg_nonsec_enable_calls == 1 && g_reg_abort_events == 2,
	      "nonsec fail ret=%d calls=%d abort=%d", ret, g_reg_nonsec_enable_calls, g_reg_abort_events);

	/* 3. ulldo5 guard: use_count==0 returns 0 without querying HW; use_count>0 queries HW */
	rdev.desc = &d_ulldo5;
	rdev.use_count = 0;
	g_reg_sec_hw_enabled = 1;
	g_reg_ffa_is_en_calls = 0;
	ret = pmic_regulator_is_enabled(&rdev);
	CHECK("R8C_REGULATOR_ULLDO5_GUARD",
	      ret == 0 && g_reg_ffa_is_en_calls == 0,
	      "ulldo5 use_count=0 ret=%d ffa_calls=%d", ret, g_reg_ffa_is_en_calls);

	rdev.use_count = 1;
	ret = pmic_regulator_is_enabled(&rdev);
	CHECK("R8C_REGULATOR_ULLDO5_ACTIVE",
	      ret == 1 && g_reg_ffa_is_en_calls == 1,
	      "ulldo5 use_count=1 ret=%d ffa_calls=%d", ret, g_reg_ffa_is_en_calls);
}

/* =========================================================================
 * MODULE 4 (0015): xr-pmic-spmi.ko
 * ========================================================================= */
#define SPMI_SEC_REG_MIN        0x2000
#define SPMI_SEC_SLAVE_ID       0xfU
#define SPMI_SEC_SLAVE_ID_SHIFT 16
#define SPMI_BULK_MAX_LEN       8U
#define FID_SPMI_BURST_READ     0xc3001300UL
#define FID_SPMI_BURST_WRITE    0xc3001301UL

struct xsp_ffa_msg {
	unsigned long fid;
	unsigned long data0;
	unsigned long data1;
	unsigned long data2;
	unsigned long data3;
};
struct regmap { int dummy; };
static struct regmap g_spmi_regmap_inst;
static struct regmap *regmap = &g_spmi_regmap_inst;

static pthread_mutex_t g_spmi_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned long g_spmi_last_fid = 0;
static unsigned long g_spmi_last_data0 = 0;
static unsigned long g_spmi_last_data1 = 0;
static unsigned long g_spmi_inject_ret_fid = 0;
static u64 g_spmi_sec_mem = 0;
static int g_spmi_regmap_bulk_calls = 0;

static int xrsp_ffa_direct_message(struct xsp_ffa_msg *msg)
{
	pthread_mutex_lock(&g_spmi_lock);
	g_spmi_last_fid = msg->fid;
	g_spmi_last_data0 = msg->data0;
	g_spmi_last_data1 = msg->data1;
	if (g_spmi_inject_ret_fid != 0) {
		msg->fid = g_spmi_inject_ret_fid;
		pthread_mutex_unlock(&g_spmi_lock);
		return 0;
	}
	if (msg->fid == FID_SPMI_BURST_WRITE) {
		g_spmi_sec_mem = ((u64)(u32)msg->data2) | ((u64)(u32)msg->data3 << 32);
		msg->fid = 0;
	} else if (msg->fid == FID_SPMI_BURST_READ) {
		msg->data2 = (u32)g_spmi_sec_mem;
		msg->data3 = (u32)(g_spmi_sec_mem >> 32);
		msg->fid = 0;
	}
	pthread_mutex_unlock(&g_spmi_lock);
	return 0;
}
static int regmap_read(struct regmap *r, unsigned int reg, unsigned int *v) { (void)r; (void)reg; *v = 0x5a; return 0; }
static int regmap_write(struct regmap *r, unsigned int reg, unsigned int v) { (void)r; (void)reg; (void)v; return 0; }
static int regmap_bulk_read(struct regmap *r, unsigned int reg, void *v, size_t n)
{
	(void)r; (void)reg;
	__atomic_fetch_add(&g_spmi_regmap_bulk_calls, 1, __ATOMIC_SEQ_CST);
	if (!v)
		return -EFAULT;
	memset(v, 0x33, n);
	return 0;
}
static int regmap_bulk_write(struct regmap *r, unsigned int reg, const void *v, size_t n)
{
	(void)r; (void)reg; (void)v; (void)n;
	__atomic_fetch_add(&g_spmi_regmap_bulk_calls, 1, __ATOMIC_SEQ_CST);
	return 0;
}

#include "r8c_spmi_extracted.inc"

static void test_0015_xr_pmic_spmi(void)
{
	u8 tx[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
	u8 rx[8] = { 0 };
	unsigned int sval = 0;
	int ret;

	g_spmi_inject_ret_fid = 0;
	g_spmi_sec_mem = 0;
	g_spmi_regmap_bulk_calls = 0;

	/* 1. Single secure write/read encodes slave_id 0xf in bits [19:16] */
	ret = xr_pmic_reg_write(0x2010, 0xab);
	CHECK("R8C_SPMI_DATA0_SLAVE_ID",
	      ret == 0 && g_spmi_last_data0 == 0x000f2010UL,
	      "single write ret=%d data0=0x%lx", ret, g_spmi_last_data0);

	/* 2. Non-zero ffa_msg.fid rejected with -EINVAL */
	g_spmi_inject_ret_fid = 1;
	ret = xr_pmic_reg_read(0x2010, &sval);
	CHECK("R8C_SPMI_FID_NONZERO_REJECT", ret == -EINVAL, "fid!=0 ret=%d", ret);
	g_spmi_inject_ret_fid = 0;

	/* 3. Bulk write & read across 8 bytes on reg >= 0x2000 routes via FF-A (NOT regmap) */
	ret = xr_pmic_reg_bulk_write(0x2123, tx, 8);
	CHECK("R8C_SPMI_BULK_FFA_WRITE",
	      ret == 0 && g_spmi_regmap_bulk_calls == 0 &&
	      g_spmi_last_fid == FID_SPMI_BURST_WRITE &&
	      g_spmi_last_data0 == 0x000f2123UL && g_spmi_last_data1 == 8,
	      "bulk write ret=%d rm=%d fid=0x%lx d0=0x%lx d1=%lu",
	      ret, g_spmi_regmap_bulk_calls, g_spmi_last_fid, g_spmi_last_data0, g_spmi_last_data1);

	ret = xr_pmic_reg_bulk_read(0x2123, rx, 8);
	CHECK("R8C_SPMI_BULK_FFA_READ",
	      ret == 0 && g_spmi_regmap_bulk_calls == 0 &&
	      g_spmi_last_fid == FID_SPMI_BURST_READ && memcmp(tx, rx, 8) == 0,
	      "bulk read ret=%d rm=%d match=%d", ret, g_spmi_regmap_bulk_calls, memcmp(tx, rx, 8) == 0);

	/* 4. Bounds: NULL val, len==0, len==9 -> -EINVAL */
	CHECK("R8C_SPMI_BULK_BOUNDS",
	      xr_pmic_reg_bulk_read(0x2123, NULL, 4) == -EINVAL &&
	      xr_pmic_reg_bulk_read(0x2123, rx, 0) == -EINVAL &&
	      xr_pmic_reg_bulk_read(0x2123, rx, 9) == -EINVAL &&
	      xr_pmic_reg_bulk_write(0x2123, NULL, 4) == -EINVAL &&
	      xr_pmic_reg_bulk_write(0x2123, tx, 0) == -EINVAL &&
	      xr_pmic_reg_bulk_write(0x2123, tx, 9) == -EINVAL,
	      "bulk bounds failed");

	/* 5. Non-secure reg < 0x2000 still routes via regmap */
	ret = xr_pmic_reg_bulk_read(0x0100, rx, 4);
	CHECK("R8C_SPMI_NONSEC_REGMAP",
	      ret == 0 && g_spmi_regmap_bulk_calls == 1 && rx[0] == 0x33,
	      "nonsec bulk ret=%d rm=%d", ret, g_spmi_regmap_bulk_calls);
}

/* =========================================================================
 * MODULE 5 (0016): xring_audio_asoc.ko
 * ========================================================================= */
#define AUD_CORE 0
#define AUD_LOG_INFO(id, fmt, ...) do { (void)(id); } while (0)
#define AUD_LOG_ERR(id, fmt, ...)  do { (void)(id); } while (0)
#define AUD_LOG_DBG(id, fmt, ...)  do { (void)(id); } while (0)
#define AUD_LOG_DBG_LIM(id, fmt, ...) do { (void)(id); } while (0)

enum stream_dir { STRM_DIR_PLAYBACK = 0, STRM_DIR_CAPTURE = 1 };
enum acore_stream_state { ACORE_STATE_IDLE = 0, ACORE_STATE_PREPARE = 1, ACORE_STATE_RUN = 3 };
struct buf_blk { void *vir_addr; phys_addr_t phy_addr; uint32_t size; uint32_t result; };
struct share_mem { void *vir_addr; phys_addr_t p_addr; uint32_t periods_size; uint32_t periods_num; };
struct data_type { int data_sample; int data_format; int data_channel; };
struct data_list_node { struct list_head data_list; struct buf_blk p_buf; };
struct acore_stream {
	enum stream_dir strm_dir;
	enum acore_stream_state state;
	struct share_mem smem;
	atomic_t put_block_no;
	struct list_head strm_data_list;
	struct buf_blk cur_buf;
	int audif_clk_status;
	bool work_on;
};
struct xr_audif_dev {
	void *audsys_poweroff_state;
	void *audif_clk_state;
	struct mutex ap_lock;
	struct mutex ar_lock;
};
static struct xr_audif_dev g_xr_audif;

#define AUDSYS_POWERON_STATE 1
#define AUDSYS_PREPARE_POWERDOWN 2
#define AUDIO_CRG_CLKGT0_RO_GT_CLK_AUDIF_MASK 1
#define AUDIF_FIFO_EMPTY_VALUE 0
#define AUDIF_FIFO_FULL_WATERMARK 384
#define AUDIF_FIFO_FULL_VALUE 512

static int g_aud_plat_drv_reg_calls = 0;
static int g_aud_open_calls = 0, g_aud_close_calls = 0;
static int g_aud_start_calls = 0, g_aud_stop_calls = 0;
static int g_aud_ap_dma_calls = 0, g_aud_ar_dma_calls = 0;
static int g_aud_ap_put_calls = 0, g_aud_ar_put_calls = 0;

struct platform_driver { const char *name; };
static struct platform_driver xr_audif_driver = { .name = "xr-audif" };
static bool g_xr_audif_drv_registered = false;
static int platform_driver_register(struct platform_driver *d)
{
	(void)d;
	g_aud_plat_drv_reg_calls++;
	return -EBUSY; /* simulates xring_audio_hw_soc.ko already owning xr-audif */
}
static void platform_driver_unregister(struct platform_driver *d) { (void)d; }
static unsigned int audif_reg_read32(const void *p) { return p ? *(const unsigned int *)p : 0; }
static void fk_acore_data_type_fill(struct acore_stream *s, struct data_type *t) { (void)s; (void)t; }
static void fk_acore_playback_data_trigger(void *p) { (void)p; }
static void fk_acore_capture_data_trigger(void *p) { (void)p; }
static int fk_acore_playback_data_flush(struct acore_stream *s) { (void)s; return 0; }
static int fk_acore_capture_data_flush(struct acore_stream *s) { (void)s; return 0; }
static int fk_acore_get_bytes_per_sample(struct acore_stream *s) { (void)s; return 4; }
static int audif_ap_fifo_write_register(void (*cb)(void *), void *p, struct data_type *t) { (void)cb; (void)p; (void)t; return 0; }
static int audif_ar_fifo_read_register(void (*cb)(void *), void *p, struct data_type *t) { (void)cb; (void)p; (void)t; return 0; }
static int audif_fifo_empty_watermark_ap_set(u16 v) { (void)v; return 0; }
static int audif_fifo_clr_ap_enable(void) { return 0; }
static int audif_ad_fifo_enable_ar(bool e) { (void)e; return 0; }
static int audif_aempty_ap_mask_enable(bool e) { (void)e; return 0; }
static int audif_afull_ar_mask_enable(bool e) { (void)e; return 0; }
static int audif_ap_fifo_write_unregister(void) { return 0; }
static int audif_ar_fifo_read_unregister(void) { return 0; }
static void audif_ap_schedule_work(void) { }
static void audif_ar_schedule_work(void) { }
static void *kzalloc(size_t sz, int gfp) { (void)gfp; return calloc(1, sz); }
static void list_add_tail(struct list_head *n, struct list_head *h) { n->next = h; n->prev = h->prev; h->prev->next = n; h->prev = n; }
static void atomic_inc(atomic_t *a) { __atomic_fetch_add(&a->v, 1, __ATOMIC_SEQ_CST); }

static int xr_audif_open(struct acore_stream *s) { (void)s; g_aud_open_calls++; return 0; }
static int xr_audif_close(struct acore_stream *s) { (void)s; g_aud_close_calls++; return 0; }
static void xr_audif_start(struct acore_stream *s) { (void)s; g_aud_start_calls++; }
static void xr_audif_stop(struct acore_stream *s) { (void)s; g_aud_stop_calls++; }
static int xr_audif_ap_dma_alloc(struct acore_stream *s) { (void)s; g_aud_ap_dma_calls++; return 0; }
static int xr_audif_ar_dma_alloc(struct acore_stream *s) { (void)s; g_aud_ar_dma_calls++; return 0; }
static int xr_audif_ap_buf_put(struct acore_stream *s, struct buf_blk b) { (void)s; (void)b; g_aud_ap_put_calls++; return 0; }
static int xr_audif_ar_buf_put(struct acore_stream *s, struct buf_blk b) { (void)s; (void)b; g_aud_ar_put_calls++; return 0; }

#define XRING_AUDIO_ASOC_HOST_TEST 1
#include "r8c_audio_extracted.inc"

static void test_0016_xring_audio_asoc(void)
{
	struct acore_stream strm;
	struct buf_blk blk = { .vir_addr = (void *)0x1000, .phy_addr = 0x2000, .size = 256, .result = 0 };
	int ret;

	memset(&g_xr_audif, 0, sizeof(g_xr_audif));
	g_aud_plat_drv_reg_calls = 0;
	g_aud_open_calls = g_aud_close_calls = 0;
	g_aud_start_calls = g_aud_stop_calls = 0;
	g_aud_ap_dma_calls = g_aud_ar_dma_calls = 0;
	g_aud_ap_put_calls = g_aud_ar_put_calls = 0;

	ret = xr_audif_init();
	CHECK("R8C_AUDIO_NO_DUP_DRIVER",
	      ret == 0 && g_aud_plat_drv_reg_calls == 0 && audif_clk_status_read() == 0,
	      "init ret=%d plat_reg=%d clk=%d", ret, g_aud_plat_drv_reg_calls, audif_clk_status_read());

	/* Playback path */
	memset(&strm, 0, sizeof(strm));
	strm.strm_dir = STRM_DIR_PLAYBACK;
	strm.smem.periods_size = 64;
	ret = fk_acore_create_data_proc(&strm);
	fk_acore_process_startup(&strm);
	fk_acore_process_start(&strm);
	int put_pb = fk_acore_playback_buf_put(&strm, blk);
	int put_bad = fk_acore_capture_buf_put(&strm, blk);
	fk_acore_process_stop(&strm);
	int cls_pb = fk_acore_destroy_data_proc(&strm);

	/* Capture path */
	memset(&strm, 0, sizeof(strm));
	strm.strm_dir = STRM_DIR_CAPTURE;
	strm.smem.periods_size = 64;
	(void)fk_acore_create_data_proc(&strm);
	fk_acore_process_startup(&strm);
	fk_acore_process_start(&strm);
	int put_cap = fk_acore_capture_buf_put(&strm, blk);
	fk_acore_process_stop(&strm);
	(void)fk_acore_destroy_data_proc(&strm);

	CHECK("R8C_AUDIO_HW_SOC_BRIDGE",
	      ret == 0 && put_pb == 0 && put_bad == -EINVAL && cls_pb == 0 && put_cap == 0 &&
	      g_aud_open_calls == 2 && g_aud_close_calls == 2 &&
	      g_aud_ap_dma_calls == 1 && g_aud_ar_dma_calls == 1 &&
	      g_aud_start_calls == 2 && g_aud_stop_calls == 2 &&
	      g_aud_ap_put_calls == 1 && g_aud_ar_put_calls == 1,
	      "bridge counts open=%d close=%d ap_dma=%d ar_dma=%d st=%d sp=%d ap_put=%d ar_put=%d",
	      g_aud_open_calls, g_aud_close_calls, g_aud_ap_dma_calls, g_aud_ar_dma_calls,
	      g_aud_start_calls, g_aud_stop_calls, g_aud_ap_put_calls, g_aud_ar_put_calls);
	xr_audif_exit();
}

/* =========================================================================
 * MODULE 6 (0017): shub_boot.ko
 * ========================================================================= */
#define IPC_VC_AO_NS_SH_AP_DEFAULT 66
#define AP_SR_IPC_CHN_SH IPC_VC_AO_NS_SH_AP_DEFAULT
#define TAG_SH_PM_AP_SR  1
#define CMD_SH_PM_AP_SR_ON 1
#define SH_BOOT_FIRQ_CHANNEL    2
#define SH_BOOT_IPC_RETRY_MAX   10
#define SH_BOOT_LPCTRL_IPC_TAG  0x17
#define SH_BOOT_LPCTRL_IPC_CMD  5
#define SH_SCREEN_IPC_TAG       0x12
#define SH_SCREEN_CMD_ON        3
#define SH_SCREEN_CMD_OFF       4
#define SH_FIRQ_BOOT_READY_BIT  BIT(0)
#define SH_FIRQ_OS_READY_BIT    BIT(1)
#define SH_FIRQ_ALL_READY_BIT   BIT(2)
#define ACTION_SH_RECOVERY_OS_READY  2
#define ACTION_SH_RECOVERY_ALL_READY 3

enum xring_panel_event_tag { XRING_PANEL_EVENT_TAG_PRIMARY = 1 };
enum xring_panel_event_client { XRING_PANEL_EVENT_CLIENT_SENSORHUB_NOTIFIER = 11 };
enum xring_dsi_panel_id { DSI_PANEL_ID_PRIMARY = 0 };
enum xring_panel_event_type { DRM_PANEL_EVENT_ALL = 0, DRM_PANEL_EVENT_BLANK = 1, DRM_PANEL_EVENT_UNBLANK = 2 };
struct xring_panel_event_notification { enum xring_panel_event_type type; };
typedef void (*xring_panel_event_handler)(enum xring_panel_event_tag, struct xring_panel_event_notification *, void *);
typedef int (*firq_recv_callback_t)(uint32_t, uint32_t);
struct ipc_pkt { int dummy; };
struct ipc_notifier_info {
	int (*callback)(struct ipc_pkt *, uint16_t, uint8_t, void *);
	void *arg;
};

enum {
	SHUB_BOOT_STATE_IDLE = 0,
	SHUB_BOOT_STATE_BUSY = 1,
	SHUB_BOOT_STATE_PROBED = 2,
};

static inline int atomic_read_acquire(const atomic_t *a)
{
	return __atomic_load_n(&a->v, __ATOMIC_ACQUIRE);
}
static inline void atomic_set_release(atomic_t *a, int v)
{
	__atomic_store_n(&a->v, v, __ATOMIC_RELEASE);
}
static inline int atomic_cmpxchg_acquire(atomic_t *a, int oldv, int newv)
{
	__atomic_compare_exchange_n(&a->v, &oldv, newv, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
	return oldv;
}
#ifndef smp_mb
#define smp_mb() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif
#ifndef smp_store_release
#define smp_store_release(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#endif
#ifndef xchg
#define xchg(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#endif

static struct ipc_notifier_info g_sh_boot_msg;
static uint32_t g_sh_boot_state = 0;
static void *g_panel_cookie = NULL;
static atomic_t g_shub_drv_state = ATOMIC_INIT(SHUB_BOOT_STATE_IDLE);

static int g_sh_sync_calls = 0;
static int g_sh_sync_fail_first_n = 0;
static int g_sh_sync_fail_errno = -EAGAIN;
static u16 g_sh_last_sync_tag = 0;
static u8 g_sh_last_sync_cmd = 0;
static int g_sh_async_calls = 0;
static u16 g_sh_last_async_tag = 0;
static u8 g_sh_last_async_cmd = 0;
static int g_sh_firq_reg_ch = -1;
static int g_sh_firq_active = 0;
static firq_recv_callback_t g_sh_firq_cb = NULL;
static int g_sh_ipc_reg_active = 0;
static int g_sh_panel_reg_active = 0;
static xring_panel_event_handler g_sh_panel_cb = NULL;
static int g_sh_timesync_active = 0;
static int g_sh_atomic_ntf_calls = 0;
static unsigned long g_sh_last_recovery_action = 0;

static void shub_mock_reset(void)
{
	g_sh_boot_state = 0;
	g_panel_cookie = NULL;
	atomic_set(&g_shub_drv_state, SHUB_BOOT_STATE_IDLE);
	g_sh_sync_calls = 0;
	g_sh_sync_fail_first_n = 0;
	g_sh_sync_fail_errno = -EAGAIN;
	g_sh_last_sync_tag = 0;
	g_sh_last_sync_cmd = 0;
	g_sh_async_calls = 0;
	g_sh_last_async_tag = 0;
	g_sh_last_async_cmd = 0;
	g_sh_firq_reg_ch = -1;
	g_sh_firq_active = 0;
	g_sh_firq_cb = NULL;
	g_sh_ipc_reg_active = 0;
	g_sh_panel_reg_active = 0;
	g_sh_panel_cb = NULL;
	g_sh_timesync_active = 0;
	g_sh_atomic_ntf_calls = 0;
	g_sh_last_recovery_action = 0;
	g_usleep_calls = 0;
}

static void shub_wdt_sw_init(void) { }
static int shub_boot_atomic_ipc_cb(struct ipc_pkt *p, uint16_t t, uint8_t c, void *a) { (void)p; (void)t; (void)c; (void)a; return 0; }
static int sh_register_recv_notifier(u8 vc, u16 tag, struct ipc_notifier_info *i) { (void)vc; (void)tag; (void)i; g_sh_ipc_reg_active = 1; return 0; }
static int sh_unregister_recv_notifier(u8 vc, u16 tag, struct ipc_notifier_info *i) { (void)vc; (void)tag; (void)i; g_sh_ipc_reg_active = 0; return 0; }
static int firq_sh_recv_cb_register(int ch, firq_recv_callback_t cb) { g_sh_firq_reg_ch = ch; g_sh_firq_cb = cb; g_sh_firq_active = 1; return 0; }
static int firq_sh_recv_cb_unregister(int ch) { if (ch == g_sh_firq_reg_ch) g_sh_firq_active = 0; return 0; }
static void sh_log_ddr_rd_ptr_init(void) { }
static void shub_timesync_init(void) { }
static void shub_timesync_start(void) { g_sh_timesync_active = 1; }
static void sh_timesync_cancel(void) { g_sh_timesync_active = 0; }
static int aoc_power_sync_reg_reset(void) { return 0; }
static int shub_boot_atomic_notifier_call_chain(unsigned long v) { (void)v; g_sh_atomic_ntf_calls++; return 0; }
static int recovery_msg_handler(unsigned long a) { g_sh_last_recovery_action = a; return 0; }
static int sh_ipc_send_msg_sync(u8 vc, u16 tag, u8 cmd, void *msg, u16 sz)
{
	(void)vc; (void)msg; (void)sz;
	g_sh_sync_calls++;
	g_sh_last_sync_tag = tag;
	g_sh_last_sync_cmd = cmd;
	if (g_sh_sync_calls <= g_sh_sync_fail_first_n)
		return g_sh_sync_fail_errno;
	return 0;
}
static int sh_ipc_send_msg_async(u8 vc, u16 tag, u8 cmd, void *msg, u16 sz, void (*cb)(int, void *), void *arg)
{
	(void)vc; (void)msg; (void)sz; (void)cb; (void)arg;
	g_sh_async_calls++;
	g_sh_last_async_tag = tag;
	g_sh_last_async_cmd = cmd;
	return 0;
}
static void *xring_dsi_panel_event_notifier_register_with_id(
	enum xring_panel_event_tag tag, enum xring_panel_event_client cli,
	enum xring_dsi_panel_id pid, xring_panel_event_handler h, void *priv)
{
	(void)tag; (void)cli; (void)pid; (void)priv;
	g_sh_panel_cb = h;
	g_sh_panel_reg_active = 1;
	return (void *)0xdeadbeefUL;
}
static void xring_panel_event_notifier_unregister(void *cookie)
{
	if (cookie == (void *)0xdeadbeefUL)
		g_sh_panel_reg_active = 0;
}

#include "r8c_shub_extracted.inc"

static void test_0017_shub_boot(void)
{
	struct platform_device pdev = { .dev = { .name = "shub_boot" } };
	struct xring_panel_event_notification ntf;
	int ret;

	/* 1. Probe retries 2 transient -EAGAIN then succeeds on 3rd attempt */
	shub_mock_reset();
	g_sh_sync_fail_first_n = 2;
	g_sh_sync_fail_errno = -EAGAIN;
	ret = shub_boot_probe(&pdev);
	CHECK("R8C_SHUB_PROBE_RETRY_AND_CLEANUP",
	      ret == 0 && g_sh_sync_calls == 3 && g_usleep_calls == 2 &&
	      g_sh_last_sync_tag == 0x17 && g_sh_last_sync_cmd == 5 &&
	      g_sh_firq_active == 1 && g_sh_firq_reg_ch == 2 &&
	      g_sh_panel_reg_active == 1 && g_sh_panel_cb != NULL,
	      "probe ret=%d sync=%d sleep=%d tag=0x%x cmd=%u firq=%d panel=%d",
	      ret, g_sh_sync_calls, g_usleep_calls, g_sh_last_sync_tag,
	      g_sh_last_sync_cmd, g_sh_firq_active, g_sh_panel_reg_active);

	/* 2. Blank & Unblank async IPC via registered callback */
	if (g_sh_panel_cb) {
		ntf.type = DRM_PANEL_EVENT_BLANK;
		g_sh_panel_cb(XRING_PANEL_EVENT_TAG_PRIMARY, &ntf, NULL);
		bool blk_ok = (g_sh_async_calls == 1 && g_sh_last_async_tag == 0x12 && g_sh_last_async_cmd == 4);
		ntf.type = DRM_PANEL_EVENT_UNBLANK;
		g_sh_panel_cb(XRING_PANEL_EVENT_TAG_PRIMARY, &ntf, NULL);
		bool unblk_ok = (g_sh_async_calls == 2 && g_sh_last_async_tag == 0x12 && g_sh_last_async_cmd == 3);
		g_sh_panel_cb(XRING_PANEL_EVENT_TAG_PRIMARY, NULL, NULL);
		CHECK("R8C_SHUB_BLANK_UNBLANK_ASYNC", blk_ok && unblk_ok && g_sh_async_calls == 2,
		      "blk=%d unblk=%d calls=%d", blk_ok, unblk_ok, g_sh_async_calls);
	} else {
		record_fail("R8C_SHUB_BLANK_UNBLANK_ASYNC", "panel notifier callback was not registered");
	}

	/* 3. FIRQ ch2 callback events */
	if (g_sh_firq_cb) {
		(void)g_sh_firq_cb(BIT(0) | BIT(2), 4);
		bool boot_all = (g_sh_boot_state == (BIT(0) | BIT(2)) &&
				 g_sh_atomic_ntf_calls == 1 &&
				 g_sh_last_recovery_action == ACTION_SH_RECOVERY_ALL_READY);
		(void)g_sh_firq_cb(BIT(1), 4);
		bool os_rdy = (g_sh_last_recovery_action == ACTION_SH_RECOVERY_OS_READY);
		CHECK("R8C_SHUB_FIRQ_CALLBACK", boot_all && os_rdy, "boot_all=%d os_rdy=%d", boot_all, os_rdy);
	} else {
		record_fail("R8C_SHUB_FIRQ_CALLBACK", "FIRQ callback not registered");
	}

	/* 4. Symmetric remove cleans up panel notifier, FIRQ, IPC, timesync */
	shub_boot_remove(&pdev);
	CHECK("R8C_SHUB_REMOVE_CLEANUP",
	      g_sh_panel_reg_active == 0 && g_sh_firq_active == 0 &&
	      g_sh_ipc_reg_active == 0 && g_sh_timesync_active == 0,
	      "remove leaked: panel=%d firq=%d ipc=%d ts=%d",
	      g_sh_panel_reg_active, g_sh_firq_active, g_sh_ipc_reg_active, g_sh_timesync_active);

	/* 5. Hard failure after 10 retries rolls back FIRQ + IPC + timesync with 0 leaks */
	shub_mock_reset();
	g_sh_sync_fail_first_n = 20;
	g_sh_sync_fail_errno = -EBUSY;
	ret = shub_boot_probe(&pdev);
	CHECK("R8C_SHUB_PROBE_HARD_FAIL_ROLLBACK",
	      ret == -EBUSY && g_sh_sync_calls == 10 &&
	      g_sh_firq_active == 0 && g_sh_ipc_reg_active == 0 &&
	      g_sh_panel_reg_active == 0 && g_sh_timesync_active == 0,
	      "rollback ret=%d calls=%d firq=%d ipc=%d panel=%d ts=%d",
	      ret, g_sh_sync_calls, g_sh_firq_active, g_sh_ipc_reg_active,
	      g_sh_panel_reg_active, g_sh_timesync_active);
}

/* =========================================================================
 * MODULE 7 (0018): wlan_drv_gen4m_eap_6639.ko
 * ========================================================================= */
#define DBGLOG(...) do {} while (0)
enum ENUM_F1_CPU_BOOST_STATUS {
	ENUM_F1_CPU_BOOST_LV0 = 0,
	ENUM_F1_CPU_BOOST_LV1 = 1,
	ENUM_F1_CPU_BOOST_NUM = 2,
	ENUM_F1_CPU_BOOST_INIT = 3,
};
struct CPU_INFO { int32_t i4LittleCpuFreq; int32_t i4BigCpuFreq; };
struct BOOST_INFO { struct CPU_INFO rCpuInfo; };
struct WIFI_VAR {
	u_int8_t fgBoostCpuPolicyEn;
	uint8_t ucBCPPerTh;
	uint32_t u4BCPBigCPUIncrementHz;
	uint32_t u4BCPBigCPUDecrementHz;
	uint32_t u4BCPLitCPUIncrementHz;
	uint32_t u4BCPLitCPUDecrementHz;
};
struct PERF_MONITOR {
	u_int8_t fgPolicyReady;
	uint32_t u4CurrPerfLevel;
	unsigned long ulThroughput;
	unsigned long ulTotalTxSuccessCount;
	unsigned long ulTotalTxFailCount;
	unsigned long ulStableTput;
};
struct ADAPTER {
	struct WIFI_VAR rWifiVar;
	struct PERF_MONITOR rPerMonitor;
};

static const enum ENUM_F1_CPU_BOOST_STATUS f1_eBoostCpuTable[8] = {
	ENUM_F1_CPU_BOOST_LV0, ENUM_F1_CPU_BOOST_LV0, ENUM_F1_CPU_BOOST_LV1,
	ENUM_F1_CPU_BOOST_LV1, ENUM_F1_CPU_BOOST_LV1, ENUM_F1_CPU_BOOST_LV1,
	ENUM_F1_CPU_BOOST_LV1, ENUM_F1_CPU_BOOST_LV1,
};
static struct BOOST_INFO f1_rBoostInfo[ENUM_F1_CPU_BOOST_NUM] = {
	[ENUM_F1_CPU_BOOST_LV0] = { .rCpuInfo = { .i4LittleCpuFreq = 0, .i4BigCpuFreq = 0 } },
	[ENUM_F1_CPU_BOOST_LV1] = { .rCpuInfo = { .i4LittleCpuFreq = 1200000, .i4BigCpuFreq = 2400000 } },
};

#define F1_BCP_BIG_CPU_MIN_KHZ     1900000
#define F1_BCP_BIG_CPU_MAX_KHZ     3000000
#define F1_BCP_LIT_CPU_MIN_KHZ     600000
#define F1_BCP_LIT_CPU_MAX_KHZ     1700000
#define F1_BCP_INIT_SAMPLE_CNT     10U
#define F1_BCP_TUNE_SAMPLE_CNT     5U
#define F1_BCP_OUT_OF_MARGIN_LIMIT 6U

DEFINE_MUTEX(f1_boost_state_mutex);
static enum ENUM_F1_CPU_BOOST_STATUS f1_eCurrBoost = ENUM_F1_CPU_BOOST_INIT;
static enum ENUM_F1_CPU_BOOST_STATUS f1_eLastPolicyBoost = ENUM_F1_CPU_BOOST_INIT;
static struct BOOST_INFO f1_rPolicyBoostInfo;
static uint64_t f1_u8AvgTputMbps = 0;
static uint64_t f1_u8LastTxTotal = 0;
static uint64_t f1_u8LastTxFail = 0;
static uint8_t f1_ucPolicySampleCnt = 0;
static uint8_t f1_ucOutOfMarginCnt = 0;
static atomic_t f1_boost_deinited = ATOMIC_INIT(0);

static int g_wlan_set_boost_calls = 0;
static int32_t g_wlan_last_big_khz = 0;
static int32_t g_wlan_last_lit_khz = 0;
static void f1_kalSetCpuBoost(struct ADAPTER *a, struct BOOST_INFO *info)
{
	(void)a;
	__atomic_fetch_add(&g_wlan_set_boost_calls, 1, __ATOMIC_SEQ_CST);
	__atomic_store_n(&g_wlan_last_big_khz, info->rCpuInfo.i4BigCpuFreq, __ATOMIC_SEQ_CST);
	__atomic_store_n(&g_wlan_last_lit_khz, info->rCpuInfo.i4LittleCpuFreq, __ATOMIC_SEQ_CST);
}

#include "r8c_wlan_extracted.inc"

static void test_0018_wlan_bcp(void)
{
	struct ADAPTER ad;
	int i;

	memset(&ad, 0, sizeof(ad));
	ad.rWifiVar.fgBoostCpuPolicyEn = 1;
	ad.rWifiVar.ucBCPPerTh = 30;
	ad.rWifiVar.u4BCPBigCPUIncrementHz = 300000;
	ad.rWifiVar.u4BCPBigCPUDecrementHz = 300000;
	ad.rWifiVar.u4BCPLitCPUIncrementHz = 300000;
	ad.rWifiVar.u4BCPLitCPUDecrementHz = 300000;
	ad.rPerMonitor.u4CurrPerfLevel = 3;
	ad.rPerMonitor.ulThroughput = 1000UL << 20; /* 1000 Mbps */
	ad.rPerMonitor.ulTotalTxSuccessCount = 1000;
	ad.rPerMonitor.ulTotalTxFailCount = 0;

	atomic_set(&f1_boost_deinited, 0);
	f1_eCurrBoost = ENUM_F1_CPU_BOOST_LV1;
	f1_eLastPolicyBoost = ENUM_F1_CPU_BOOST_INIT;
	f1_u8AvgTputMbps = 0; f1_u8LastTxTotal = 0; f1_u8LastTxFail = 0;
	f1_ucPolicySampleCnt = 0; f1_ucOutOfMarginCnt = 0;
	g_wlan_set_boost_calls = 0; g_wlan_last_big_khz = 0; g_wlan_last_lit_khz = 0;

	/* First call latches level change to LV1 */
	(void)kalBoostCpuPolicy(&ad);
	/* Next 10 calls collect EMA and lock ulStableTput = 950 Mbps */
	for (i = 0; i < 10; i++) {
		ad.rPerMonitor.ulTotalTxSuccessCount += 100;
		(void)kalBoostCpuPolicy(&ad);
	}
	CHECK("R8C_WLAN_BCP_LOCK_STABLE",
	      ad.rPerMonitor.fgPolicyReady == TRUE && ad.rPerMonitor.ulStableTput == 950UL,
	      "ready=%u stable=%lu", ad.rPerMonitor.fgPolicyReady, ad.rPerMonitor.ulStableTput);

	/* 5 samples above stable (1000 > 950) step freqs DOWN from 2400/1200 -> 2100/900 */
	for (i = 0; i < 5; i++) {
		ad.rPerMonitor.ulTotalTxSuccessCount += 100;
		(void)kalBoostCpuPolicy(&ad);
	}
	CHECK("R8C_WLAN_BCP_STEP_DOWN",
	      g_wlan_set_boost_calls == 1 && g_wlan_last_big_khz == 2100000 && g_wlan_last_lit_khz == 900000,
	      "down calls=%d big=%d lit=%d", g_wlan_set_boost_calls, g_wlan_last_big_khz, g_wlan_last_lit_khz);

	/* Another 10 samples above stable clamp at floor 1900000 / 600000 */
	for (i = 0; i < 10; i++) {
		ad.rPerMonitor.ulTotalTxSuccessCount += 100;
		(void)kalBoostCpuPolicy(&ad);
	}
	CHECK("R8C_WLAN_BCP_FLOOR_CLAMP",
	      g_wlan_last_big_khz == 1900000 && g_wlan_last_lit_khz == 600000,
	      "floor big=%d lit=%d", g_wlan_last_big_khz, g_wlan_last_lit_khz);

	/* Throughput drops below stable (900 <= 950, still within 10% margin [855, 1045]) -> step UP to ceiling */
	ad.rPerMonitor.ulThroughput = 900UL << 20;
	for (i = 0; i < 25; i++) {
		ad.rPerMonitor.ulTotalTxSuccessCount += 100;
		(void)kalBoostCpuPolicy(&ad);
	}
	CHECK("R8C_WLAN_BCP_CEIL_CLAMP",
	      g_wlan_last_big_khz == 3000000 && g_wlan_last_lit_khz == 1700000,
	      "ceil big=%d lit=%d", g_wlan_last_big_khz, g_wlan_last_lit_khz);

	/* 6 consecutive out-of-margin samples clear fgPolicyReady */
	ad.rPerMonitor.ulThroughput = 100UL << 20;
	for (i = 0; i < 6; i++) {
		ad.rPerMonitor.ulTotalTxSuccessCount += 100;
		(void)kalBoostCpuPolicy(&ad);
	}
	CHECK("R8C_WLAN_BCP_OUT_OF_MARGIN_RESET",
	      ad.rPerMonitor.fgPolicyReady == FALSE,
	      "expected fgPolicyReady=FALSE after 6 out-of-margin ticks");
}

/* =========================================================================
 * MODULE 8 (0019): xring_mpam.ko
 * ========================================================================= */
#define MPAM_PARTID_RESET 0
#define MPAMCFG_PART_SEL 0x0100U
#define MPAMCFG_MBW_PROP 0x0500U
#define MPAMCFG_CPBM     0x1000U
#define MPAMCFG_PART_SEL_PARTID_SEL 0xffffU
#define FIELD_SET(reg, mask, val) ((reg) = ((reg) & ~(mask)) | ((val) & (mask)))
#define TAG "xring-mpam-test: "

enum mpam_device_features { mpam_feat_cpor_part = 1, mpam_feat_mbw_prop = 5 };
struct mpam_props { unsigned long features; u16 cpbm_wd; u8 bwa_wd; };
#define mpam_has_feature(f, p) (((p)->features >> (f)) & 1UL)

struct mpam_msc {
	struct platform_device *pdev;
	u16 partid_max;
	struct mpam_props prop;
	spinlock_t part_sel_lock;
	bool config_lock;
};
struct kobject { int dummy; };
struct kobj_attribute { int dummy; };
struct device_attribute { int dummy; };

DEFINE_MUTEX(s_mpam_mgr_config_lock);
static bool s_mpam_qos_enable = false;
static u16 s_mpam_high_qos_partid = 0;
static u16 g_mpam_max_partid = 7;
static int g_mpam_cpuidle_depth = 0;
static int g_mpam_cpuidle_pairs = 0;
static int g_mpam_mmio_writes = 0;
static u32 g_mpam_part_sel_reg = 0;
static u32 g_mpam_cpbm_bank[16];
static u32 g_mpam_mbw_bank[16];

static bool mpam_partid_check(u16 partid) { return partid <= g_mpam_max_partid; }
static void cpuidle_pause_and_lock(void) { __atomic_fetch_add(&g_mpam_cpuidle_depth, 1, __ATOMIC_SEQ_CST); }
static void cpuidle_resume_and_unlock(void)
{
	__atomic_fetch_sub(&g_mpam_cpuidle_depth, 1, __ATOMIC_SEQ_CST);
	__atomic_fetch_add(&g_mpam_cpuidle_pairs, 1, __ATOMIC_SEQ_CST);
}
static u32 __mpam_read_reg(struct mpam_msc *msc, u16 reg)
{
	(void)msc;
	if (reg == MPAMCFG_PART_SEL) return g_mpam_part_sel_reg;
	if (reg == MPAMCFG_CPBM) return g_mpam_cpbm_bank[g_mpam_part_sel_reg & 0xfU];
	if (reg == MPAMCFG_MBW_PROP) return g_mpam_mbw_bank[g_mpam_part_sel_reg & 0xfU];
	return 0U;
}
static void __mpam_write_reg(struct mpam_msc *msc, u16 reg, u32 val)
{
	(void)msc;
	__atomic_fetch_add(&g_mpam_mmio_writes, 1, __ATOMIC_SEQ_CST);
	if (reg == MPAMCFG_PART_SEL) g_mpam_part_sel_reg = val;
	else if (reg == MPAMCFG_CPBM) g_mpam_cpbm_bank[g_mpam_part_sel_reg & 0xfU] = val;
	else if (reg == MPAMCFG_MBW_PROP) g_mpam_mbw_bank[g_mpam_part_sel_reg & 0xfU] = val;
}

#include "r8c_mpam_extracted.inc"

static void test_0019_xring_mpam(void)
{
	struct platform_device pdev;
	struct mpam_msc msc;
	char buf[1024];
	u32 reg = 0;
	ssize_t n;

	memset(&pdev, 0, sizeof(pdev));
	memset(&msc, 0, sizeof(msc));
	msc.pdev = &pdev;
	pdev.dev.drvdata = &msc;
	msc.partid_max = 3;
	g_mpam_max_partid = 3;
	msc.prop.features = (1UL << mpam_feat_cpor_part) | (1UL << mpam_feat_mbw_prop);
	spin_lock_init(&msc.part_sel_lock);

	g_mpam_part_sel_reg = 2;
	g_mpam_cpbm_bank[0] = 0xff; g_mpam_cpbm_bank[1] = 0x0f; g_mpam_cpbm_bank[2] = 0x3f; g_mpam_cpbm_bank[3] = 0x03;
	g_mpam_mbw_bank[0] = 0x8000003f; g_mpam_mbw_bank[1] = 0x80000010; g_mpam_mbw_bank[2] = 0x80000020; g_mpam_mbw_bank[3] = 0x80000008;
	g_mpam_cpuidle_depth = 0;
	g_mpam_cpuidle_pairs = 0;
	g_mpam_mmio_writes = 0;

	/* 1. Per-partid RO readback saves/restores MPAMCFG_PART_SEL under cpuidle lock */
	int rc1 = mpam_get_partid_cpor_config(&msc, 1, &reg);
	CHECK("R8C_MPAM_RO_CPBM_READBACK",
	      rc1 == 0 && reg == 0x0fU && g_mpam_part_sel_reg == 2U &&
	      g_mpam_cpuidle_depth == 0 && g_mpam_cpuidle_pairs == 1,
	      "rc=%d reg=0x%x sel=%u depth=%d pairs=%d", rc1, reg, g_mpam_part_sel_reg,
	      g_mpam_cpuidle_depth, g_mpam_cpuidle_pairs);

	int rc2 = mpam_get_partid_mbw_config(&msc, 3, &reg);
	CHECK("R8C_MPAM_RO_MBW_READBACK",
	      rc2 == 0 && reg == 0x80000008U && g_mpam_part_sel_reg == 2U &&
	      g_mpam_cpuidle_depth == 0 && g_mpam_cpuidle_pairs == 2,
	      "rc=%d reg=0x%x sel=%u", rc2, reg, g_mpam_part_sel_reg);

	/* 2. config_lock suppresses MMIO writes and returns 0 */
	msc.config_lock = true;
	int wr_before = g_mpam_mmio_writes;
	int rc3 = mpam_get_partid_cpor_config(&msc, 1, &reg);
	CHECK("R8C_MPAM_CONFIG_LOCK_RESPECT",
	      rc3 == 0 && reg == 0U && g_mpam_mmio_writes == wr_before,
	      "locked rc=%d reg=0x%x wr=%d/%d", rc3, reg, g_mpam_mmio_writes, wr_before);
	msc.config_lock = false;

	/* 3. partids RO summary & mpam_partid_cpbm_show */
	memset(buf, 0, sizeof(buf));
	n = mpam_partids_show(&pdev.dev, NULL, buf);
	CHECK("R8C_MPAM_PARTIDS_SHOW",
	      n > 0 && strstr(buf, "1: cpbm=0xf mbw=0x80000010") != NULL &&
	      strstr(buf, "3: cpbm=0x3 mbw=0x80000008") != NULL,
	      "partids_show n=%zd buf='%s'", n, buf);

	/* 4. QoS sysfs attrs */
	s_mpam_qos_enable = false;
	s_mpam_high_qos_partid = 0;
	CHECK("R8C_MPAM_QOS_ENABLE_RW",
	      mpam_qos_enable_store(NULL, NULL, "1\n", 2) == 2 &&
	      mpam_qos_enable_show(NULL, NULL, buf) > 0 && buf[0] == '1' &&
	      mpam_qos_enable_store(NULL, NULL, "0\n", 2) == 2 &&
	      mpam_qos_enable_show(NULL, NULL, buf) > 0 && buf[0] == '0',
	      "qos_enable RW failed");

	CHECK("R8C_MPAM_HIGH_QOS_PARTID_RW",
	      mpam_high_qos_partid_store(NULL, NULL, "0\n", 2) == -EINVAL &&
	      mpam_high_qos_partid_store(NULL, NULL, "9\n", 2) == -EINVAL &&
	      mpam_high_qos_partid_store(NULL, NULL, "2\n", 2) == 2 &&
	      mpam_high_qos_partid_show(NULL, NULL, buf) > 0 && buf[0] == '2',
	      "high_qos_partid RW failed");
}

/* =========================================================================
 * 8-thread TSan concurrency stress
 * ========================================================================= */
struct tsan_ctx {
	struct ADAPTER *ad;
	struct mpam_msc *msc;
	int tid;
};

static void *tsan_worker(void *arg)
{
	struct tsan_ctx *c = (struct tsan_ctx *)arg;
	int i;

	for (i = 0; i < 64; i++) {
		u8 b[4] = { (u8)(c->tid + i), 0xaa, 0x55, (u8)i };
		u8 r[4] = { 0 };
		u32 v = 0;

		(void)xr_pmic_reg_bulk_write(0x2000 + (unsigned int)(c->tid * 4), b, 4);
		(void)xr_pmic_reg_bulk_read(0x2000 + (unsigned int)(c->tid * 4), r, 4);
		(void)kalBoostCpuPolicy(c->ad);
		(void)mpam_get_partid_cpor_config(c->msc, (u16)(i & 3), &v);
		(void)mpam_set_qos_enable((i & 1) != 0);
		(void)mpam_get_qos_enable();
	}
	return NULL;
}

static void test_tsan_stress(void)
{
	pthread_t th[8];
	struct tsan_ctx ctx[8];
	struct ADAPTER ad;
	struct platform_device pdev;
	struct mpam_msc msc;
	int i;

	memset(&ad, 0, sizeof(ad));
	ad.rWifiVar.fgBoostCpuPolicyEn = 1;
	ad.rWifiVar.ucBCPPerTh = 30;
	ad.rWifiVar.u4BCPBigCPUIncrementHz = 100000;
	ad.rWifiVar.u4BCPBigCPUDecrementHz = 100000;
	ad.rPerMonitor.u4CurrPerfLevel = 3;
	ad.rPerMonitor.ulThroughput = 1000UL << 20;
	f1_eCurrBoost = ENUM_F1_CPU_BOOST_LV1;

	memset(&pdev, 0, sizeof(pdev));
	memset(&msc, 0, sizeof(msc));
	msc.pdev = &pdev;
	msc.partid_max = 3;
	g_mpam_max_partid = 3;
	msc.prop.features = (1UL << mpam_feat_cpor_part) | (1UL << mpam_feat_mbw_prop);
	spin_lock_init(&msc.part_sel_lock);

	for (i = 0; i < 8; i++) {
		ctx[i].ad = &ad;
		ctx[i].msc = &msc;
		ctx[i].tid = i;
		pthread_create(&th[i], NULL, tsan_worker, &ctx[i]);
	}
	for (i = 0; i < 8; i++)
		pthread_join(th[i], NULL);

	CHECK("R8C_TSAN_CONCURRENT_STRESS", g_mpam_cpuidle_depth == 0,
	      "cpuidle_depth=%d after TSan stress", g_mpam_cpuidle_depth);
}

int main(void)
{
	int fd_before = count_open_fds();

	test_0012_wwan_pwrctl();
	test_0013_xring_smmu();
	test_0014_xr_regulator();
	test_0015_xr_pmic_spmi();
	test_0016_xring_audio_asoc();
	test_0017_shub_boot();
	test_0018_wlan_bcp();
	test_0019_xring_mpam();
	test_tsan_stress();

	int fd_after = count_open_fds();
	int fd_delta = fd_after - fd_before;
	CHECK("R8C_FD_LEAK_ZERO", fd_delta == 0, "fd_delta=%d", fd_delta);

	if (g_failures == 0) {
		printf("R8_CLOSURE_ALL10_SUITE_PASS fd_delta=%d\n", fd_delta);
		return 0;
	}
	printf("R8_CLOSURE_ALL10_SUITE_FAILED failures=%d fd_delta=%d\n", g_failures, fd_delta);
	return TEST_FAIL_EXIT_CODE;
}
