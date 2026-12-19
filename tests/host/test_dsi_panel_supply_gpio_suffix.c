// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host regression tests for real dsi_panel_supply_seq_parse() and
 * dsi_panel_power_supply_parse() extracted verbatim from
 * xring-modules/drivers/display/dpu/dsi/dsi_panel.c.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

typedef uint32_t u32;
#define GFP_KERNEL 0U
#define noinline __attribute__((noinline))
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define EPROBE_DEFER 517

static inline bool gpio_is_valid(int number)
{
	return number >= 0;
}

static inline bool IS_ERR_OR_NULL(const void *ptr)
{
	return !ptr || ((uintptr_t)ptr >= (uintptr_t)-4095L);
}

static inline void *kcalloc(size_t n, size_t size, unsigned int flags)
{
	(void)flags;
	return calloc(n, size);
}

static inline void kfree(const void *ptr)
{
	free((void *)ptr);
}

#define PANEL_POWER_STATE_SIZE 2

struct dsi_panel_power_state {
	u32 level;
	u32 delay_ms;
};

enum dsi_panel_power_type {
	DSI_PANEL_POWER_TYPE_INVALID = 0,
	DSI_PANEL_POWER_TYPE_GPIO,
	DSI_PANEL_POWER_TYPE_LDO,
};

struct regulator {
	const char *supply_name;
	const char *rail_name;
	int get_count;
	int enable_count;
	int enable_ret;
};

struct dsi_panel_power_supply {
	const char *name;
	enum dsi_panel_power_type power_type;
	u32 gpio_id;
	struct regulator *regulator;
	struct dsi_panel_power_state on_state;
	struct dsi_panel_power_state off_state;
};

struct dsi_panel_power_seq {
	u32 supply_info_num;
	struct dsi_panel_power_supply *power_supply_infos;
};

struct mock_gpio_entry {
	const char *prop_name;
	int result; /* >= 0 valid gpio, < 0 errno (e.g. -EPROBE_DEFER, -EINVAL) */
};

struct mock_reg_entry {
	const char *supply_name;
	struct regulator reg;
};

struct device_node {
	const char *const *seq_names;
	int seq_count;
	const char *const *type_names;
	int type_count;
	const u32 *on_states;
	int on_state_elems;
	const u32 *off_states;
	int off_state_elems;
	const struct mock_gpio_entry *gpios;
	size_t gpio_count;
};

struct device {
	struct mock_reg_entry *regs;
	size_t reg_count;
};

#define MAX_LOOKUPS 64
#define MAX_LOG_BUF 256

static char g_lookup_log[MAX_LOOKUPS][600];
static size_t g_lookup_count;
static size_t g_of_gpio_calls_total;
static bool g_cont_display_enabled;

static int g_err_logs;
static int g_warn_logs;
static int g_info_logs;
static char g_last_err_log[MAX_LOG_BUF];
static char g_last_info_log[MAX_LOG_BUF];

static void record_log(int *counter, char *dst, size_t dst_sz, const char *fmt, ...)
{
	va_list ap;

	(*counter)++;
	if (!dst || dst_sz == 0)
		return;
	va_start(ap, fmt);
	vsnprintf(dst, dst_sz, fmt, ap);
	va_end(ap);
}

#define DSI_ERROR(fmt, ...) record_log(&g_err_logs, g_last_err_log, sizeof(g_last_err_log), fmt, ##__VA_ARGS__)
#define DSI_WARN(fmt, ...)  record_log(&g_warn_logs, NULL, 0, fmt, ##__VA_ARGS__)
#define DSI_INFO(fmt, ...)  record_log(&g_info_logs, g_last_info_log, sizeof(g_last_info_log), fmt, ##__VA_ARGS__)
#define DSI_DEBUG(fmt, ...) do { (void)sizeof(fmt); } while (0)

static bool is_cont_display_enabled(void)
{
	return g_cont_display_enabled;
}

static int of_property_read_string_index(const struct device_node *np,
		const char *propname, int index, const char **output)
{
	if (!np || !propname || index < 0 || !output)
		return -EINVAL;
	if (!strcmp(propname, "dsi-panel-power-seq")) {
		if (index >= np->seq_count)
			return -ENODATA;
		*output = np->seq_names[index];
		return 0;
	}
	if (!strcmp(propname, "dsi-panel-power-type")) {
		if (index >= np->type_count)
			return -ENODATA;
		*output = np->type_names[index];
		return 0;
	}
	return -ENOENT;
}

static int of_property_count_strings(const struct device_node *np, const char *propname)
{
	if (!np || !propname)
		return -EINVAL;
	if (!strcmp(propname, "dsi-panel-power-seq"))
		return np->seq_count;
	if (!strcmp(propname, "dsi-panel-power-type"))
		return np->type_count;
	return -ENOENT;
}

static int of_property_count_u32_elems(const struct device_node *np, const char *propname)
{
	if (!np || !propname)
		return -EINVAL;
	if (!strcmp(propname, "dsi-panel-power-on-state"))
		return np->on_state_elems;
	if (!strcmp(propname, "dsi-panel-power-off-state"))
		return np->off_state_elems;
	return -ENOENT;
}

static int of_property_read_u32_index(const struct device_node *np,
		const char *propname, u32 index, u32 *out_value)
{
	if (!np || !propname || !out_value)
		return -EINVAL;
	if (!strcmp(propname, "dsi-panel-power-on-state")) {
		if ((int)index >= np->on_state_elems)
			return -EOVERFLOW;
		*out_value = np->on_states[index];
		return 0;
	}
	if (!strcmp(propname, "dsi-panel-power-off-state")) {
		if ((int)index >= np->off_state_elems)
			return -EOVERFLOW;
		*out_value = np->off_states[index];
		return 0;
	}
	return -ENOENT;
}

static int of_get_named_gpio(const struct device_node *np, const char *propname, int index)
{
	size_t i;

	g_of_gpio_calls_total++;
	if (g_lookup_count < MAX_LOOKUPS && propname) {
		snprintf(g_lookup_log[g_lookup_count], sizeof(g_lookup_log[0]), "%s", propname);
		g_lookup_count++;
	}
	if (!np || !propname || index != 0)
		return -EINVAL;
	for (i = 0; i < np->gpio_count; ++i) {
		if (!strcmp(np->gpios[i].prop_name, propname))
			return np->gpios[i].result;
	}
	return -ENOENT;
}

static struct regulator *regulator_get(struct device *dev, const char *id)
{
	size_t i;

	if (!dev || !id)
		return NULL;
	for (i = 0; i < dev->reg_count; ++i) {
		if (!strcmp(dev->regs[i].supply_name, id)) {
			dev->regs[i].reg.get_count++;
			return &dev->regs[i].reg;
		}
	}
	return NULL;
}

static int regulator_enable(struct regulator *reg)
{
	if (!reg)
		return -EINVAL;
	reg->enable_count++;
	return reg->enable_ret;
}

/* Pull in verbatim functions extracted from xring-modules/drivers/display/dpu/dsi/dsi_panel.c */
#include "dsi_panel_supply_extracted.inc"

static int g_assertions_executed;
static int g_tests_passed;

#define ASSERT_TRUE(cond) do { \
	g_assertions_executed++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

#define ASSERT_EQ_INT(actual, expected) do { \
	int _a = (int)(actual); \
	int _e = (int)(expected); \
	g_assertions_executed++; \
	if (_a != _e) { \
		fprintf(stderr, "FAIL %s:%d: %s == %d (expected %d)\n", \
			__FILE__, __LINE__, #actual, _a, _e); \
		exit(1); \
	} \
} while (0)

#define ASSERT_EQ_STR(actual, expected) do { \
	const char *_a = (actual); \
	const char *_e = (expected); \
	g_assertions_executed++; \
	if (!_a || !_e || strcmp(_a, _e) != 0) { \
		fprintf(stderr, "FAIL %s:%d: %s == '%s' (expected '%s')\n", \
			__FILE__, __LINE__, #actual, _a ? _a : "(null)", _e ? _e : "(null)"); \
		exit(1); \
	} \
} while (0)

static void reset_trace(void)
{
	g_lookup_count = 0;
	g_err_logs = 0;
	g_warn_logs = 0;
	g_info_logs = 0;
	g_last_err_log[0] = '\0';
	g_last_info_log[0] = '\0';
}

/* Test 1: Bare property name match (including boundary gpio 0) */
static void test_bare_property_hit(void)
{
	const char *seq[] = { "vdd-bare-en", "vdd-zero-en" };
	const char *types[] = { "GPIO", "GPIO" };
	const struct mock_gpio_entry gpios[] = {
		{ "vdd-bare-en", 17 },
		{ "vdd-zero-en", 0 },
	};
	struct device_node np = {
		.seq_names = seq, .seq_count = 2,
		.type_names = types, .type_count = 2,
		.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
	};
	struct device dev = { 0 };
	struct dsi_panel_power_supply info;

	reset_trace();
	memset(&info, 0, sizeof(info));
	ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
			"dsi-panel-power-type", 0, &info, &dev), 0);
	ASSERT_EQ_INT(info.power_type, DSI_PANEL_POWER_TYPE_GPIO);
	ASSERT_EQ_INT((int)info.gpio_id, 17);
	ASSERT_TRUE(info.name == seq[0]);
	ASSERT_EQ_INT((int)g_lookup_count, 1);
	ASSERT_EQ_STR(g_lookup_log[0], "vdd-bare-en");
	ASSERT_EQ_INT(g_err_logs, 0);
	ASSERT_EQ_INT(g_warn_logs, 0);
	ASSERT_EQ_INT(g_info_logs, 1);

	reset_trace();
	memset(&info, 0, sizeof(info));
	ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
			"dsi-panel-power-type", 1, &info, &dev), 0);
	ASSERT_EQ_INT((int)info.gpio_id, 0);
	ASSERT_TRUE(info.name == seq[1]);
	ASSERT_EQ_INT((int)g_lookup_count, 1);
	ASSERT_EQ_STR(g_lookup_log[0], "vdd-zero-en");

	g_tests_passed++;
	printf("PASS test_bare_property_hit\n");
}

/* Test 2: Exact entry05_id090f0000_rev0.dts supply sequence (mldo7 / dsi-panel-dvdd-en-gpio / hldo9) */
static void test_entry05_dtbo_gpio_suffix_sequence(void)
{
	const char *seq[] = {
		"dsi-panel-vddio",
		"dsi-panel-dvdd-en",
		"dsi-panel-vci-en",
	};
	const char *types[] = { "LDO", "GPIO", "LDO" };
	const u32 on_state[] = { 1, 1, 1, 1, 1, 10 };
	const u32 off_state[] = { 0, 1, 0, 5, 0, 1 };
	const struct mock_gpio_entry gpios[] = {
		/* Matches entry05_id090f0000_rev0.dts:532 dsi-panel-dvdd-en-gpio = <&dw_gpio3>, <0x05 0x00> */
		{ "dsi-panel-dvdd-en-gpio", 101 },
	};
	struct mock_reg_entry regs[] = {
		{ "dsi-panel-vddio", { .supply_name = "dsi-panel-vddio", .rail_name = "mldo7" } },
		{ "dsi-panel-vci-en", { .supply_name = "dsi-panel-vci-en", .rail_name = "hldo9" } },
	};
	struct device_node np = {
		.seq_names = seq, .seq_count = 3,
		.type_names = types, .type_count = 3,
		.on_states = on_state, .on_state_elems = 6,
		.off_states = off_state, .off_state_elems = 6,
		.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
	};
	struct device dev = {
		.regs = regs, .reg_count = ARRAY_SIZE(regs),
	};
	struct dsi_panel_power_seq io_seq;

	reset_trace();
	g_cont_display_enabled = true;
	memset(&io_seq, 0, sizeof(io_seq));

	ASSERT_EQ_INT(dsi_panel_power_supply_parse(&io_seq, &np, &dev), 0);
	ASSERT_EQ_INT((int)io_seq.supply_info_num, 3);
	ASSERT_TRUE(io_seq.power_supply_infos != NULL);
	ASSERT_EQ_INT(g_err_logs, 0);
	ASSERT_EQ_INT(g_warn_logs, 0);
	ASSERT_EQ_INT(g_info_logs, 1);

	/* Index 0: mldo7 LDO acquired and enabled */
	ASSERT_EQ_INT(io_seq.power_supply_infos[0].power_type, DSI_PANEL_POWER_TYPE_LDO);
	ASSERT_TRUE(io_seq.power_supply_infos[0].regulator == &regs[0].reg);
	ASSERT_EQ_INT(regs[0].reg.get_count, 1);
	ASSERT_EQ_INT(regs[0].reg.enable_count, 1);

	/* Index 1: dsi-panel-dvdd-en resolved via -gpio suffix, preserving DT string lifetime */
	ASSERT_EQ_INT(io_seq.power_supply_infos[1].power_type, DSI_PANEL_POWER_TYPE_GPIO);
	ASSERT_EQ_INT((int)io_seq.power_supply_infos[1].gpio_id, 101);
	ASSERT_TRUE(io_seq.power_supply_infos[1].name == seq[1]);
	ASSERT_EQ_INT((int)g_lookup_count, 3);
	ASSERT_EQ_STR(g_lookup_log[0], "dsi-panel-dvdd-en");
	ASSERT_EQ_STR(g_lookup_log[1], "dsi-panel-dvdd-en-gpios");
	ASSERT_EQ_STR(g_lookup_log[2], "dsi-panel-dvdd-en-gpio");
	ASSERT_TRUE(strstr(g_last_info_log, "dsi-panel-dvdd-en-gpio") != NULL);

	/* Index 2: hldo9 LDO acquired and enabled */
	ASSERT_EQ_INT(io_seq.power_supply_infos[2].power_type, DSI_PANEL_POWER_TYPE_LDO);
	ASSERT_TRUE(io_seq.power_supply_infos[2].regulator == &regs[1].reg);
	ASSERT_EQ_INT(regs[1].reg.get_count, 1);
	ASSERT_EQ_INT(regs[1].reg.enable_count, 1);
	ASSERT_EQ_INT((int)io_seq.power_supply_infos[2].on_state.delay_ms, 10);
	ASSERT_EQ_INT((int)io_seq.power_supply_infos[1].off_state.delay_ms, 5);

	kfree(io_seq.power_supply_infos);
	g_tests_passed++;
	printf("PASS test_entry05_dtbo_gpio_suffix_sequence\n");
}

/* Test 3: -gpios suffix hit and deterministic precedence (bare > -gpios > -gpio) */
static void test_gpios_suffix_and_precedence(void)
{
	const char *seq[] = { "panel-en" };
	const char *types[] = { "GPIO" };
	struct device dev = { 0 };
	struct dsi_panel_power_supply info;

	/* 3a: Only -gpios present */
	{
		const struct mock_gpio_entry gpios[] = {
			{ "panel-en-gpios", 88 },
		};
		struct device_node np = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), 0);
		ASSERT_EQ_INT((int)info.gpio_id, 88);
		ASSERT_EQ_INT((int)g_lookup_count, 2);
		ASSERT_EQ_STR(g_lookup_log[0], "panel-en");
		ASSERT_EQ_STR(g_lookup_log[1], "panel-en-gpios");
	}

	/* 3b: Both -gpios and -gpio present -> -gpios wins */
	{
		const struct mock_gpio_entry gpios[] = {
			{ "panel-en-gpio", 99 },
			{ "panel-en-gpios", 88 },
		};
		struct device_node np = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), 0);
		ASSERT_EQ_INT((int)info.gpio_id, 88);
		ASSERT_EQ_INT((int)g_lookup_count, 2);
	}

	/* 3c: All three present -> bare wins */
	{
		const struct mock_gpio_entry gpios[] = {
			{ "panel-en", 77 },
			{ "panel-en-gpios", 88 },
			{ "panel-en-gpio", 99 },
		};
		struct device_node np = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), 0);
		ASSERT_EQ_INT((int)info.gpio_id, 77);
		ASSERT_EQ_INT((int)g_lookup_count, 1);
	}

	g_tests_passed++;
	printf("PASS test_gpios_suffix_and_precedence\n");
}

/* Test 4: All three missing -> deterministic -EINVAL and invalid gpio_id */
static void test_all_three_missing(void)
{
	const char *seq[] = { "dsi-panel-missing" };
	const char *types[] = { "GPIO" };
	struct device_node np = {
		.seq_names = seq, .seq_count = 1,
		.type_names = types, .type_count = 1,
		.gpios = NULL, .gpio_count = 0,
	};
	struct device dev = { 0 };
	struct dsi_panel_power_supply info;

	reset_trace();
	memset(&info, 0, sizeof(info));
	ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
			"dsi-panel-power-type", 0, &info, &dev), -EINVAL);
	ASSERT_TRUE(!gpio_is_valid((int)info.gpio_id));
	ASSERT_EQ_INT((int)g_lookup_count, 3);
	ASSERT_EQ_STR(g_lookup_log[0], "dsi-panel-missing");
	ASSERT_EQ_STR(g_lookup_log[1], "dsi-panel-missing-gpios");
	ASSERT_EQ_STR(g_lookup_log[2], "dsi-panel-missing-gpio");
	ASSERT_EQ_INT(g_err_logs, 1);
	ASSERT_TRUE(strstr(g_last_err_log, "invalid gpio") != NULL);

	g_tests_passed++;
	printf("PASS test_all_three_missing\n");
}

/* Test 5: Exact buffer boundaries (121 / 122 / 123 / 128 / 512) without OOB or truncation */
static void test_overlong_and_boundary_names(void)
{
	struct device dev = { 0 };
	struct dsi_panel_power_supply info;
	const char *types[] = { "GPIO" };

	/* 5a: len=121 -> 121 + 6 ("-gpios") + 1 NUL = 128 -> exact fit! */
	{
		char name121[122];
		char prop127[128];
		memset(name121, 'a', 121);
		name121[121] = '\0';
		snprintf(prop127, sizeof(prop127), "%s-gpios", name121);
		const char *seq[] = { name121 };
		const struct mock_gpio_entry gpios[] = {
			{ prop127, 45 },
		};
		struct device_node np = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), 0);
		ASSERT_EQ_INT((int)info.gpio_id, 45);
		ASSERT_EQ_INT((int)g_lookup_count, 2);
		ASSERT_EQ_STR(g_lookup_log[1], prop127);
	}

	/* 5b: len=122 -> -gpios would truncate (122+6=128 >= 128) so MUST be skipped;
	 *     -gpio fits (122+5=127 < 128). Verify NO truncated lookup of -gpios happens. */
	{
		char name122[123];
		char prop127_gpio[128];
		memset(name122, 'b', 122);
		name122[122] = '\0';
		snprintf(prop127_gpio, sizeof(prop127_gpio), "%s-gpio", name122);
		const char *seq[] = { name122 };
		const struct mock_gpio_entry gpios[] = {
			{ prop127_gpio, 46 },
		};
		struct device_node np_hit = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np_hit, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), 0);
		ASSERT_EQ_INT((int)info.gpio_id, 46);
		ASSERT_EQ_INT((int)g_lookup_count, 2);
		ASSERT_EQ_STR(g_lookup_log[0], name122);
		ASSERT_EQ_STR(g_lookup_log[1], prop127_gpio);

		/* Missing case on len=122 must report -ENAMETOOLONG since -gpios could not be checked */
		struct device_node np_miss = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = NULL, .gpio_count = 0,
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np_miss, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), -ENAMETOOLONG);
		ASSERT_TRUE(!gpio_is_valid((int)info.gpio_id));
		ASSERT_EQ_INT((int)g_lookup_count, 2);
		ASSERT_EQ_STR(g_lookup_log[1], prop127_gpio);
	}

	/* 5c: len=123 & len=512 -> both suffixes overflow; neither suffix is queried,
	 *     poisoned 127-byte truncated prefix is NEVER queried, deterministic -ENAMETOOLONG. */
	{
		size_t lens[] = { 123, 127, 128, 512 };
		size_t k;

		for (k = 0; k < ARRAY_SIZE(lens); ++k) {
			size_t n = lens[k];
			char *over = calloc(n + 1, 1);
			char poison[128];
			ASSERT_TRUE(over != NULL);
			memset(over, 'c', n);
			over[n] = '\0';
			memcpy(poison, over, 123);
			memcpy(poison + 123, "-gpi", 4);
			poison[127] = '\0';

			const char *seq[] = { over };
			const struct mock_gpio_entry gpios[] = {
				{ poison, 999 }, /* Must NEVER be matched via truncation! */
			};
			struct device_node np = {
				.seq_names = seq, .seq_count = 1,
				.type_names = types, .type_count = 1,
				.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
			};
			reset_trace();
			memset(&info, 0, sizeof(info));
			ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
					"dsi-panel-power-type", 0, &info, &dev), -ENAMETOOLONG);
			ASSERT_TRUE(!gpio_is_valid((int)info.gpio_id));
			ASSERT_EQ_INT((int)g_lookup_count, 1);
			ASSERT_EQ_STR(g_lookup_log[0], over);

			/* Bare exact match still works even for overlong name without stack copy */
			const struct mock_gpio_entry gpios_bare[] = {
				{ over, 63 },
			};
			np.gpios = gpios_bare;
			np.gpio_count = ARRAY_SIZE(gpios_bare);
			reset_trace();
			memset(&info, 0, sizeof(info));
			ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
					"dsi-panel-power-type", 0, &info, &dev), 0);
			ASSERT_EQ_INT((int)info.gpio_id, 63);
			ASSERT_EQ_INT((int)g_lookup_count, 1);
			free(over);
		}
	}

	g_tests_passed++;
	printf("PASS test_overlong_and_boundary_names\n");
}

/* Test 6: Empty power_name and -EPROBE_DEFER / -EINVAL fallthrough semantics */
static void test_empty_and_defer_semantics(void)
{
	struct device dev = { 0 };
	struct dsi_panel_power_supply info;
	const char *types[] = { "GPIO" };

	/* 6a: Empty string rejected without querying "-gpios" or "-gpio" */
	{
		const char *seq[] = { "" };
		const struct mock_gpio_entry gpios[] = {
			{ "-gpio", 12 },
			{ "-gpios", 13 },
		};
		struct device_node np = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), -EINVAL);
		ASSERT_EQ_INT((int)g_lookup_count, 0);
		ASSERT_TRUE(!gpio_is_valid((int)info.gpio_id));
	}

	/* 6b: -EPROBE_DEFER on bare stops immediately without querying suffixes */
	{
		const char *seq[] = { "dsi-panel-dvdd-en" };
		const struct mock_gpio_entry gpios[] = {
			{ "dsi-panel-dvdd-en", -EPROBE_DEFER },
			{ "dsi-panel-dvdd-en-gpio", 101 },
		};
		struct device_node np = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), -EPROBE_DEFER);
		ASSERT_EQ_INT((int)g_lookup_count, 1);
	}

	/* 6c: -EPROBE_DEFER on -gpios stops immediately without querying -gpio */
	{
		const char *seq[] = { "dsi-panel-dvdd-en" };
		const struct mock_gpio_entry gpios[] = {
			{ "dsi-panel-dvdd-en-gpios", -EPROBE_DEFER },
			{ "dsi-panel-dvdd-en-gpio", 101 },
		};
		struct device_node np = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), -EPROBE_DEFER);
		ASSERT_EQ_INT((int)g_lookup_count, 2);
		ASSERT_EQ_STR(g_lookup_log[1], "dsi-panel-dvdd-en-gpios");
	}

	/* 6d: -EPROBE_DEFER on -gpio propagates -EPROBE_DEFER */
	{
		const char *seq[] = { "dsi-panel-dvdd-en" };
		const struct mock_gpio_entry gpios[] = {
			{ "dsi-panel-dvdd-en-gpio", -EPROBE_DEFER },
		};
		struct device_node np = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), -EPROBE_DEFER);
		ASSERT_EQ_INT((int)g_lookup_count, 3);
		ASSERT_EQ_INT(g_warn_logs, 1);
	}

	/* 6e: Non-defer error (-EINVAL) on bare falls through to valid -gpio */
	{
		const char *seq[] = { "dsi-panel-dvdd-en" };
		const struct mock_gpio_entry gpios[] = {
			{ "dsi-panel-dvdd-en", -EINVAL },
			{ "dsi-panel-dvdd-en-gpio", 101 },
		};
		struct device_node np = {
			.seq_names = seq, .seq_count = 1,
			.type_names = types, .type_count = 1,
			.gpios = gpios, .gpio_count = ARRAY_SIZE(gpios),
		};
		reset_trace();
		memset(&info, 0, sizeof(info));
		ASSERT_EQ_INT(dsi_panel_supply_seq_parse(&np, "dsi-panel-power-seq",
				"dsi-panel-power-type", 0, &info, &dev), 0);
		ASSERT_EQ_INT((int)info.gpio_id, 101);
		ASSERT_EQ_INT((int)g_lookup_count, 3);
	}

	g_tests_passed++;
	printf("PASS test_empty_and_defer_semantics\n");
}

int main(void)
{
	test_entry05_dtbo_gpio_suffix_sequence();
	test_bare_property_hit();
	test_gpios_suffix_and_precedence();
	test_all_three_missing();
	test_overlong_and_boundary_names();
	test_empty_and_defer_semantics();

	/* Anti-false-green guard: prove all 6 suites and real lookups executed */
	ASSERT_EQ_INT(g_tests_passed, 6);
	ASSERT_TRUE(g_assertions_executed >= 90);
	ASSERT_TRUE(g_of_gpio_calls_total >= 25);

	printf("ALL_TESTS_PASS suites=%d assertions=%d of_gpio_calls=%zu\n",
		g_tests_passed, g_assertions_executed, g_of_gpio_calls_total);
	return 0;
}
