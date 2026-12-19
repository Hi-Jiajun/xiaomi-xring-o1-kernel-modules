// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2022-2025, X-Ring technologies Inc., All rights reserved.
 */

#define pr_fmt(fmt) "[shub_sensor]:" fmt

#include <linux/build_bug.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/limits.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <soc/xring/sensorhub/ipc/shub_ipc_drv.h>
#include <soc/xring/sensorhub/shub_boot_prepare.h>
#include <dt-bindings/xring/platform-specific/ipc_protocol.h>
#include <dt-bindings/xring/platform-specific/ipc_resource.h>
#include <dt-bindings/xring/platform-specific/sensorhub_dts.h>
#include <dt-bindings/xring/platform-specific/sensorhub_ddr_layout.h>

#define SH_BSP_DTS_OS4_SIZE  0x1058UL
#define SH_SENSOR_DL_IPC_VC  IPC_VC_AO_NS_SH_AP_DEFAULT
#define SH_SENSOR_DL_IPC_TAG 0x13U
#define SH_SENSOR_DL_IPC_CMD 0x01U

static_assert(SH_SENSOR_DL_IPC_VC == 0x42,
	      "DL IPC virtual channel must be 0x42 (66)");
static_assert(SH_SENSOR_MAX_INDEX == 14,
	      "SH_SENSOR_MAX_INDEX must be 14");
static_assert(sizeof(struct ipc_pkt_header) == 8,
	      "struct ipc_pkt_header must be 8 bytes");
static_assert(sizeof(struct sh_app_dts) == 0x70,
	      "struct sh_app_dts must remain 0x70 bytes");
static_assert(sizeof(struct sh_dts_sensor_group_hdr) == 8,
	      "struct sh_dts_sensor_group_hdr must be 8 bytes");
static_assert(offsetof(struct sh_dts_sensor_group_hdr, dl_status) == 2,
	      "group hdr dl_status offset must be 2");
static_assert(sizeof(struct sh_dts_sensor_common_info) == 32,
	      "struct sh_dts_sensor_common_info must be 32 bytes");
static_assert(offsetof(struct sh_dts_sensor_common_info, driver_id) == 0x08,
	      "common_info.driver_id offset must be 0x08");
static_assert(offsetof(struct sh_dts_sensor_common_info, preset) == 0x17,
	      "common_info.preset offset must be 0x17");
static_assert(offsetof(struct sh_dts_sensor_common_info, index) == 0x18,
	      "common_info.index offset must be 0x18");
static_assert(sizeof(struct sh_dts_amg_info) == 48,
	      "struct sh_dts_amg_info must be 48 bytes");
static_assert(offsetof(struct sh_dts_amg_info, i3c_device_id_pid) == 0x20,
	      "amg_info.i3c_device_id_pid offset must be 0x20");
static_assert(offsetof(struct sh_dts_amg_info, orientation) == 0x2a,
	      "amg_info.orientation offset must be 0x2a");
static_assert(offsetof(struct sh_dts_amg_info, irq_num) == 0x2d,
	      "amg_info.irq_num offset must be 0x2d");
static_assert(sizeof(struct sh_dts_mag_info) == 40,
	      "struct sh_dts_mag_info must be 40 bytes");
static_assert(offsetof(struct sh_dts_mag_info, orientation) == 0x20,
	      "mag_info.orientation offset must be 0x20");
static_assert(sizeof(struct sh_dts_als_info) == 40,
	      "struct sh_dts_als_info must be 40 bytes");
static_assert(offsetof(struct sh_dts_als_info, irq_num) == 0x20,
	      "als_info.irq_num offset must be 0x20");
static_assert(offsetof(struct sh_dts_als_info, vsync_irq_num) == 0x21,
	      "als_info.vsync_irq_num offset must be 0x21");
static_assert(sizeof(struct sh_dts_ois_info) == 48,
	      "struct sh_dts_ois_info must be 48 bytes");
static_assert(offsetof(struct sh_dts_ois_info, bus_speed_khz_x) == 0x20,
	      "ois_info.bus_speed_khz_x offset must be 0x20");
static_assert(offsetof(struct sh_dts_ois_info, orientation) == 0x2a,
	      "ois_info.orientation offset must be 0x2a");
static_assert(sizeof(struct sh_dts_hall_info) == 40,
	      "struct sh_dts_hall_info must be 40 bytes");
static_assert(offsetof(struct sh_dts_hall_info, gpio_n) == 0x20,
	      "hall_info.gpio_n offset must be 0x20");
static_assert(offsetof(struct sh_dts_hall_info, gpio_s) == 0x21,
	      "hall_info.gpio_s offset must be 0x21");
static_assert(sizeof(struct sh_dts_touch_info) == 40,
	      "struct sh_dts_touch_info must be 40 bytes");
static_assert(offsetof(struct sh_dts_touch_info, irq_gpio) == 0x20,
	      "touch_info.irq_gpio offset must be 0x20");
static_assert(offsetof(struct sh_dts_touch_info, spi_bits_per_word) == 0x23,
	      "touch_info.spi_bits_per_word offset must be 0x23");

uint64_t g_sensor_dts_addr_offset;
static bool g_dl_notifier_registered;
static DEFINE_SPINLOCK(g_dl_lock);

typedef int (*function_pointer)(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size);
static int parse_common_info(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size);
static int parse_amg_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size);
static int parse_mag_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size);
static int parse_als_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size);
static int parse_ois_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size);
static int parse_hall_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size);
static int parse_touch_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size);

struct parse_func_map {
	enum sensor_index index;
	const char *name;
	function_pointer parse_function;
	unsigned long size;
	uint64_t offset;
	uint8_t valid;
	uint32_t dl_val;
};

static_assert(sizeof(struct parse_func_map) == 0x30,
	      "struct parse_func_map must be 48 bytes");
static_assert(offsetof(struct parse_func_map, offset) == 0x20,
	      "parse_func_map.offset must be 0x20");
static_assert(offsetof(struct parse_func_map, valid) == 0x28,
	      "parse_func_map.valid must be 0x28");
static_assert(offsetof(struct parse_func_map, dl_val) == 0x2c,
	      "parse_func_map.dl_val must be 0x2c");

struct parse_func_map functionMap[] = {
	{SH_SENSOR_FLICKER_INDEX, "flicker", parse_common_info, sizeof(struct sh_dts_sensor_common_info), 0, 0, 0},
	{SH_SENSOR_AMG_INDEX, "amg", parse_amg_sensor, sizeof(struct sh_dts_amg_info), 0, 0, 0},
	{SH_SENSOR_MAG_INDEX, "mag", parse_mag_sensor, sizeof(struct sh_dts_mag_info), 0, 0, 0},
	{SH_SENSOR_ALS_INDEX, "als", parse_als_sensor, sizeof(struct sh_dts_als_info), 0, 0, 0},
	{SH_SENSOR_BAR_INDEX, "bar", parse_common_info, sizeof(struct sh_dts_sensor_common_info), 0, 0, 0},
	{SH_SENSOR_SAR_INDEX, "sar", parse_common_info, sizeof(struct sh_dts_sensor_common_info), 0, 0, 0},
	{SH_SENSOR_TOF_INDEX, "tof", parse_common_info, sizeof(struct sh_dts_sensor_common_info), 0, 0, 0},
	{SH_SENSOR_OIS_INDEX, "ois", parse_ois_sensor, sizeof(struct sh_dts_ois_info), 0, 0, 0},
	{SH_SENSOR_HALL_INDEX, "hall", parse_hall_sensor, sizeof(struct sh_dts_hall_info), 0, 0, 0},
	{SH_SENSOR_TOUCH_INDEX, "touch", parse_touch_sensor, sizeof(struct sh_dts_touch_info), 0, 0, 0},
	{SH_SENSOR_AMG_FLIP_INDEX, "amg_flip", parse_amg_sensor, sizeof(struct sh_dts_amg_info), 0, 0, 0},
	{SH_SENSOR_DIGHALL_INDEX, "dighall", parse_mag_sensor, sizeof(struct sh_dts_mag_info), 0, 0, 0},
	{SH_SENSOR_MAG_KEYBOARD_INDEX, "mag_keyboard", parse_mag_sensor, sizeof(struct sh_dts_mag_info), 0, 0, 0},
	{SH_SENSOR_ALS_FLIP_INDEX, "als_flip", parse_als_sensor, sizeof(struct sh_dts_als_info), 0, 0, 0},
};

static_assert(ARRAY_SIZE(functionMap) == SH_SENSOR_MAX_INDEX,
	      "functionMap must cover all 14 sensor indices");

static inline size_t sh_dts_app_region_limit(void)
{
	size_t bsp_sz = max_t(size_t, sizeof(struct sh_bsp_dts),
			      SH_BSP_DTS_OS4_SIZE);

	if (bsp_sz >= SHUB_NS_DDR_SHM_DTS_SIZE)
		return 0;
	return SHUB_NS_DDR_SHM_DTS_SIZE - bsp_sz;
}

static inline bool sh_dts_has_space(uint64_t offset, size_t need)
{
	size_t limit = sh_dts_app_region_limit();

	return offset <= limit && need <= limit - offset;
}

static int get_parse_func_num(const char *name)
{
	int numFunctions = sizeof(functionMap) / sizeof(struct parse_func_map);

	for (int i = 0; i < numFunctions; i++) {
		if (strcmp(name, functionMap[i].name) == 0)
			return i;
	}
	pr_err("Function not found: %s\n", name);
	return -1;
}

static int parse_common_info(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size)
{
	int ret = 0;
	uint32_t val = 0;
	const char *strings[8];
	uint64_t addr = (uint64_t)dts_head + g_sensor_dts_addr_offset;
	struct sh_dts_sensor_common_info *common_dts = (struct sh_dts_sensor_common_info *)addr;

	if (size < sizeof(struct sh_dts_sensor_common_info) ||
	    !sh_dts_has_space(g_sensor_dts_addr_offset, size)) {
		pr_err("sensorhub dts size too big!\n");
		return -ENOMEM;
	}
	memset_io(common_dts, 0, size);

	ret = of_property_read_u32(node, "bus_type", &val);
	if (ret < 0) {
		pr_err("get bus_type failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &common_dts->bus_type);
	pr_info("get bus_type %d!\n", val);

	ret = of_property_read_u32(node, "bus_num", &val);
	if (ret < 0) {
		pr_err("get bus_num failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &common_dts->bus_num);
	pr_info("get bus_num %d!\n", val);

	ret = of_property_read_u32(node, "slave_address", &val);
	if (ret < 0) {
		pr_err("get slave_address failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &common_dts->slave_address);
	pr_info("get slave_address %d!\n", val);

	ret = of_property_read_u32(node, "bus_speed_khz", &val);
	if (ret < 0) {
		pr_err("get bus_speed_khz failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writew((uint16_t)val, &common_dts->bus_speed_khz);
	pr_info("get bus_speed_khz %d!\n", val);

	ret = of_property_read_string(node, "driver_id", &strings[0]);
	if (ret < 0) {
		pr_err("get driver_id failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	memset_io(common_dts->driver_id, 0, sizeof(common_dts->driver_id));
	memcpy_toio(common_dts->driver_id, strings[0],
		    strnlen(strings[0], sizeof(common_dts->driver_id) - 1));
	pr_info("get driver_id %s!\n", strings[0]);

	ret = of_property_read_u32(node, "chip_id_addr", &val);
	if (ret < 0) {
		pr_err("get chip_id_addr failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writew((uint16_t)val, &common_dts->chip_id_addr);
	pr_info("get chip_id_addr %d!\n", val);

	ret = of_property_read_u32(node, "chip_id_value", &val);
	if (ret < 0) {
		pr_err("get chip_id_value failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &common_dts->chip_id_val);
	pr_info("get chip_id_value %d!\n", val);

	ret = of_property_read_u32(node, "preset", &val);
	if (ret < 0)
		val = 0;
	writeb((uint8_t)val, &common_dts->preset);

	val = index;
	writeb((uint8_t)val, &common_dts->index);
	pr_info("sensor index %d!\n", val);

	g_sensor_dts_addr_offset += size;
	pr_info("line %d get g_sensor_dts_addr_offset %llu!\n", __LINE__, g_sensor_dts_addr_offset);

	ret = 0;

_err_node:
	if (ret < 0)
		memset_io(common_dts, 0, size);
	return ret;
}

static int parse_amg_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size)
{
	int ret = 0;
	uint32_t val = 0;
	uint64_t val_u64 = 0;
	uint8_t val_u8 = 0;
	uint8_t orientation[3] = {0};
	uint64_t addr = (uint64_t)dts_head + g_sensor_dts_addr_offset;
	struct sh_dts_amg_info *amg_dts = (struct sh_dts_amg_info *)addr;

	pr_info("begin parse amg info %llu\n", (uint64_t)amg_dts);
	ret = parse_common_info(node, dts_head, index, size);
	if (ret < 0) {
		pr_err("get common info failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	if (readb(&amg_dts->common_info.bus_type) == SH_BUS_I3C) {
		ret = of_property_read_u32(node, "i3c_device_id_flags", &val);
		if (ret < 0) {
			pr_err("get i3c_device_id_flags failed, ret[%d]!\n", ret);
			goto _err_node;
		}
		writeb((uint8_t)val, &amg_dts->i3c_device_id_flags);
		pr_info("get i3c_device_id_flags %d!\n", val);

		ret = of_property_read_u32(node, "i3c_device_id_dcr", &val);
		if (ret < 0) {
			pr_err("get i3c_device_id_dcr failed, ret[%d]!\n", ret);
			goto _err_node;
		}
		writeb((uint8_t)val, &amg_dts->i3c_device_id_dcr);
		pr_info("get i3c_device_id_dcr %d!\n", val);

		ret = of_property_read_u64(node, "i3c_device_id_pid", &val_u64);
		if (ret < 0) {
			pr_err("get i3c_device_id_pid failed, ret[%d]!\n", ret);
			goto _err_node;
		}
		memcpy_toio(&amg_dts->i3c_device_id_pid, &val_u64, sizeof(amg_dts->i3c_device_id_pid));
		pr_info("get i3c_device_id_pid %llu!\n", val_u64);
	}

	ret = of_property_read_u8_array(node, "orientation", orientation, 3);
	if (ret < 0) {
		pr_err("get orientation failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	for (int i = 0; i < 3; i++) {
		writeb(orientation[i], &amg_dts->orientation[i]);
		pr_info("get orientation %d!\n", orientation[i]);
	}

	ret = of_property_read_u8(node, "irq_num", &val_u8);
	if (ret < 0) {
		pr_err("get irq_num failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb(val_u8, &amg_dts->irq_num);
	pr_info("get irq_num %d!\n", val_u8);

	if (ret >= 0)
		ret = 0;

_err_node:
	pr_info("end parse amg info\n");
	return ret;
}

static int parse_mag_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size)
{
	int ret = 0;
	uint8_t orientation[3] = {0};
	uint64_t addr = (uint64_t)dts_head + g_sensor_dts_addr_offset;
	struct sh_dts_mag_info *mag_dts = (struct sh_dts_mag_info *)addr;

	pr_info("begin parse mag info\n");
	ret = parse_common_info(node, dts_head, index, size);
	if (ret < 0) {
		pr_err("get common info failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	ret = of_property_read_u8_array(node, "orientation", orientation, 3);
	if (ret < 0) {
		pr_err("get orientation failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	for (int i = 0; i < 3; i++) {
		writeb(orientation[i], &mag_dts->orientation[i]);
		pr_info("get orientation %d!\n", orientation[i]);
	}
	if (ret >= 0)
		ret = 0;

_err_node:
	pr_info("end parse mag info\n");
	return ret;
}

static int parse_als_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size)
{
	int ret = 0;
	int opt_ret = 0;
	uint8_t val_u8 = 0;
	uint64_t addr = (uint64_t)dts_head + g_sensor_dts_addr_offset;
	struct sh_dts_als_info *als_dts = (struct sh_dts_als_info *)addr;

	ret = parse_common_info(node, dts_head, index, size);
	if (ret < 0) {
		pr_err("get common info failed, ret[%d]!\n", ret);
		return ret;
	}

	opt_ret = of_property_read_u8(node, "irq_num", &val_u8);
	if (opt_ret < 0) {
		pr_err("get irq_num failed, ret[%d]!\n", opt_ret);
		val_u8 = 0;
	}
	writeb(val_u8, &als_dts->irq_num);

	opt_ret = of_property_read_u8(node, "vsync_irq_num", &val_u8);
	if (opt_ret < 0) {
		pr_err("get vsync_irq_num failed, ret[%d]!\n", opt_ret);
		val_u8 = 0;
	}
	writeb(val_u8, &als_dts->vsync_irq_num);

	return ret;
}

static int parse_ois_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size)
{
	int ret = 0;
	uint32_t val = 0;
	uint8_t orientation[3] = {0};
	uint64_t addr = (uint64_t)dts_head + g_sensor_dts_addr_offset;
	struct sh_dts_ois_info *ois_dts = (struct sh_dts_ois_info *)addr;

	pr_info("begin parse ois info\n");
	ret = parse_common_info(node, dts_head, index, size);
	if (ret < 0) {
		pr_err("get common info failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	ret = of_property_read_u32(node, "bus_type_x", &val);
	if (ret < 0) {
		pr_err("get bus_type_x failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &ois_dts->bus_type_x);
	pr_info("get bus_type_x %d!\n", val);

	ret = of_property_read_u32(node, "bus_num_x", &val);
	if (ret < 0) {
		pr_err("get bus_num_x failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &ois_dts->bus_num_x);
	pr_info("get bus_num_x %d!\n", val);

	ret = of_property_read_u32(node, "slave_address_x", &val);
	if (ret < 0) {
		pr_err("get slave_address_x failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &ois_dts->slave_address_x);
	pr_info("get slave_address_x %d!\n", val);

	ret = of_property_read_u32(node, "bus_speed_khz_x", &val);
	if (ret < 0) {
		pr_err("get bus_speed_khz_x failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writew((uint16_t)val, &ois_dts->bus_speed_khz_x);
	pr_info("get bus_speed_khz_x %d!\n", val);

	ret = of_property_read_u32(node, "bus_type_y", &val);
	if (ret < 0) {
		pr_err("get bus_type_y failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &ois_dts->bus_type_y);
	pr_info("get bus_type_y %d!\n", val);

	ret = of_property_read_u32(node, "bus_num_y", &val);
	if (ret < 0) {
		pr_err("get bus_num_y failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &ois_dts->bus_num_y);
	pr_info("get bus_num_y %d!\n", val);

	ret = of_property_read_u32(node, "slave_address_y", &val);
	if (ret < 0) {
		pr_err("get slave_address_y failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &ois_dts->slave_address_y);
	pr_info("get slave_address_y %d!\n", val);

	ret = of_property_read_u32(node, "bus_speed_khz_y", &val);
	if (ret < 0) {
		pr_err("get bus_speed_khz_y failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writew((uint16_t)val, &ois_dts->bus_speed_khz_y);
	pr_info("get bus_speed_khz_y %d!\n", val);
	ret = of_property_read_u8_array(node, "orientation", orientation, 3);
	if (ret < 0) {
		pr_err("get orientation failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	for (int i = 0; i < 3; i++) {
		writeb(orientation[i], &ois_dts->orientation[i]);
		pr_info("get orientation %d!\n", orientation[i]);
	}

	if (ret >= 0)
		ret = 0;

_err_node:
	pr_info("end parse ois info\n");
	return ret;
}

static int parse_hall_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size)
{
	int ret = 0;
	uint32_t val = 0;
	const char *strings[8];
	uint64_t addr = (uint64_t)dts_head + g_sensor_dts_addr_offset;
	struct sh_dts_hall_info *hall_dts = (struct sh_dts_hall_info *)addr;

	if (size < sizeof(struct sh_dts_hall_info) ||
	    !sh_dts_has_space(g_sensor_dts_addr_offset, size)) {
		pr_err("sensorhub dts size too big!\n");
		return -ENOMEM;
	}
	memset_io(hall_dts, 0, size);

	pr_info("begin parse hall info\n");
	val = index;
	writeb((uint8_t)val, &hall_dts->common_info.index);
	pr_info("sensor index %d!\n", val);
	ret = of_property_read_string(node, "driver_id", &strings[0]);
	if (ret < 0) {
		pr_err("get driver_id failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	memset_io(hall_dts->common_info.driver_id, 0, sizeof(hall_dts->common_info.driver_id));
	memcpy_toio(hall_dts->common_info.driver_id, strings[0],
		    strnlen(strings[0], sizeof(hall_dts->common_info.driver_id) - 1));
	pr_info("get driver_id %s!\n", strings[0]);
	ret = of_property_read_u32(node, "gpio_n", &val);
	if (ret < 0) {
		pr_err("get gpio_n failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &hall_dts->gpio_n);
	pr_info("get gpio_n %d!\n", val);

	ret = of_property_read_u32(node, "gpio_s", &val);
	if (ret < 0) {
		pr_err("get gpio_s failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &hall_dts->gpio_s);
	pr_info("get gpio_s %d!\n", val);
	g_sensor_dts_addr_offset += size;
	pr_info("line %d get g_sensor_dts_addr_offset %llu!\n", __LINE__, g_sensor_dts_addr_offset);
	if (ret >= 0)
		ret = 0;

_err_node:
	if (ret < 0)
		memset_io(hall_dts, 0, size);
	pr_info("end parse hall info\n");
	return ret;
}

static int parse_touch_sensor(struct device_node *node, struct sh_app_dts *dts_head, enum sensor_index index, unsigned long size)
{
	int ret = 0;
	uint32_t val = 0;
	uint64_t addr = (uint64_t)dts_head + g_sensor_dts_addr_offset;
	struct sh_dts_touch_info *touch_dts = (struct sh_dts_touch_info *)addr;

	pr_info("begin parse touch info\n");

	ret = parse_common_info(node, dts_head, index, size);
	if (ret < 0) {
		pr_err("get common info failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	ret = of_property_read_u32(node, "irq_gpio", &val);
	if (ret < 0) {
		pr_err("get gpio_n failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &touch_dts->irq_gpio);
	pr_info("get gpio_n %d!\n", val);

	ret = of_property_read_u32(node, "cs_gpio", &val);
	if (ret < 0) {
		pr_err("get gpio_n failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &touch_dts->cs_gpio);
	pr_info("get gpio_n %d!\n", val);

	ret = of_property_read_u32(node, "spi,mode", &val);
	if (ret < 0) {
		pr_err("get gpio_n failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &touch_dts->spi_mode);
	pr_info("get gpio_n %d!\n", val);

	ret = of_property_read_u32(node, "spi,bits_per_word", &val);
	if (ret < 0) {
		pr_err("get gpio_n failed, ret[%d]!\n", ret);
		goto _err_node;
	}
	writeb((uint8_t)val, &touch_dts->spi_bits_per_word);
	pr_info("get gpio_n %d!\n", val);
	if (ret >= 0)
		ret = 0;

_err_node:
	pr_info("end parse touch info\n");
	return ret;
}

static int dl_ipc_recv_cb(struct ipc_pkt *pkt, u16 tag, u8 cmd, void *arg)
{
	unsigned long flags;
	uint8_t __iomem *dts_base = (uint8_t __iomem *)arg;
	const uint8_t *payload;
	size_t s;
	size_t j;

	if (!pkt || !dts_base)
		return 0;
	if (tag != SH_SENSOR_DL_IPC_TAG) {
		pr_err("tag err %d\n", tag);
		return 0;
	}
	if (cmd != SH_SENSOR_DL_IPC_CMD)
		return 0;
	if (pkt->header.control.type == IPC_SHORT_PKT) {
		if (pkt->header.data_len > IPC_SHORT_PKT_DATA_SIZE) {
			pr_err("dl short pkt len over cap: %u\n", pkt->header.data_len);
			return 0;
		}
	} else if (pkt->header.control.type == IPC_LONG_PKT) {
		if (pkt->header.data_len > IPC_LONG_PKT_DATA_SIZE) {
			pr_err("dl long pkt len over cap: %u\n", pkt->header.data_len);
			return 0;
		}
	} else {
		pr_err("dl pkt unsupported type: %u\n", pkt->header.control.type);
		return 0;
	}
	if (pkt->header.data_len < SH_SENSOR_MAX_INDEX) {
		pr_err("dl pkt too short: %u\n", pkt->header.data_len);
		return 0;
	}

	/*
	 * struct ipc_pkt declares uint8_t data[0] (strict-flex-arrays=3 treats
	 * [0] as zero-sized under CONFIG_UBSAN_BOUNDS + TRAP), so index the
	 * payload via a byte pointer past struct ipc_pkt_header.
	 */
	payload = (const uint8_t *)((const void *)pkt) + sizeof(struct ipc_pkt_header);

	spin_lock_irqsave(&g_dl_lock, flags);
	for (s = 0; s < SH_SENSOR_MAX_INDEX; s++) {
		size_t found = ARRAY_SIZE(functionMap);
		uint8_t val;

		for (j = 0; j < ARRAY_SIZE(functionMap); j++) {
			if ((size_t)functionMap[j].index == s) {
				found = j;
				break;
			}
		}
		if (found >= ARRAY_SIZE(functionMap)) {
			spin_unlock_irqrestore(&g_dl_lock, flags);
			pr_err("Function not found: %zu\n", s);
			return 0;
		}
		val = payload[s];
		functionMap[found].valid = (val != 0) ? 1U : 0U;
		functionMap[found].dl_val = val;
	}

	for (j = 0; j < ARRAY_SIZE(functionMap); j++) {
		uint64_t off = functionMap[j].offset;

		if (functionMap[j].valid != 1U)
			continue;
		if (off < sizeof(struct sh_app_dts) ||
		    !sh_dts_has_space(off, sizeof(struct sh_dts_sensor_group_hdr)))
			continue;
		writeb((uint8_t)functionMap[j].dl_val,
		       dts_base + off + offsetof(struct sh_dts_sensor_group_hdr, dl_status));
	}
	spin_unlock_irqrestore(&g_dl_lock, flags);

	return 0;
}

static void shub_sensor_unregister_dl_notifier(void)
{
	struct ipc_notifier_info info = {
		.callback = dl_ipc_recv_cb,
		.arg = NULL,
	};
	int ret;

	if (!g_dl_notifier_registered)
		return;
	g_dl_notifier_registered = false;
	ret = sh_unregister_recv_notifier(SH_SENSOR_DL_IPC_VC,
					  SH_SENSOR_DL_IPC_TAG, &info);
	if (ret)
		pr_err("dl unregister recv fail, ret=%d\n", ret);
}

static void add_parse_end_info(struct sh_app_dts *dts_head)
{
	const size_t need = sizeof(struct sh_dts_sensor_group_hdr) +
			    sizeof(struct sh_dts_sensor_common_info);
	struct sh_dts_sensor_group_hdr *end_hdr;
	struct sh_dts_sensor_common_info *common_dts;
	uint8_t __iomem *base = (uint8_t __iomem *)dts_head;

	if (!sh_dts_has_space(g_sensor_dts_addr_offset, need)) {
		pr_err("sensorhub dts size too big!\n");
		return;
	}

	end_hdr = (struct sh_dts_sensor_group_hdr *)(base + g_sensor_dts_addr_offset);
	memset_io(end_hdr, 0, sizeof(*end_hdr));
	writeb((uint8_t)SH_SENSOR_MAX_INDEX, &end_hdr->index);
	g_sensor_dts_addr_offset += sizeof(*end_hdr);

	common_dts = (struct sh_dts_sensor_common_info *)(base + g_sensor_dts_addr_offset);
	memset_io(common_dts, 0, sizeof(*common_dts));
	writeb((uint8_t)SH_SENSOR_MAX_INDEX, &common_dts->index);
	pr_info("sensor index %d!\n", SH_SENSOR_MAX_INDEX);
}

static int parse_sensor_info(struct device_node *parent, struct sh_app_dts *sensor_dts, const char *name)
{
	struct device_node *node = NULL;
	struct sh_dts_sensor_group_hdr *hdr;
	uint8_t __iomem *base = (uint8_t __iomem *)sensor_dts;
	int func_idx = get_parse_func_num(name);
	enum sensor_index idx;
	unsigned long size;
	uint32_t child_cnt = 0;
	size_t map_idx;

	if (func_idx < 0 || (size_t)func_idx >= ARRAY_SIZE(functionMap)) {
		pr_err("get parse function failed, ret[%d]!\n", func_idx);
		return -1;
	}
	map_idx = (size_t)func_idx;
	idx = functionMap[map_idx].index;
	size = functionMap[map_idx].size;

	if (!sh_dts_has_space(g_sensor_dts_addr_offset, sizeof(*hdr))) {
		pr_err("sensorhub dts size too big!\n");
		return -ENOMEM;
	}

	functionMap[map_idx].offset = g_sensor_dts_addr_offset;
	hdr = (struct sh_dts_sensor_group_hdr *)(base + g_sensor_dts_addr_offset);
	memset_io(hdr, 0, sizeof(*hdr));
	writeb((uint8_t)idx, &hdr->index);
	g_sensor_dts_addr_offset += sizeof(*hdr);

	for_each_available_child_of_node(parent, node) {
		uint64_t prev_off = g_sensor_dts_addr_offset;
		int pret;

		pret = functionMap[map_idx].parse_function(node, sensor_dts, idx, size);
		if (pret < 0) {
			if (g_sensor_dts_addr_offset > prev_off) {
				memset_io(base + prev_off, 0,
					  (size_t)(g_sensor_dts_addr_offset - prev_off));
				g_sensor_dts_addr_offset = prev_off;
			}
			continue;
		}
		if (g_sensor_dts_addr_offset > prev_off)
			child_cnt++;
	}
	writeb((uint8_t)min_t(uint32_t, child_cnt, U8_MAX), &hdr->child_count);
	pr_info("l%d, this is last node\n", __LINE__);

	return 0;
}

static int parse_sensor_dts(void)
{
	int ret = 0;
	struct sh_app_dts *sensor_dts = shub_get_app_dts();
	struct device_node *root = NULL;
	struct device_node *sensor_node = NULL;
	struct device_node *node = NULL;
	struct ipc_notifier_info dl_info;
	size_t i;

	if (!sensor_dts) {
		pr_err("sensor_dts is null!\n");
		return -ENODEV;
	}

	g_sensor_dts_addr_offset += sizeof(struct sh_app_dts);

	pr_info("sensor_dts %llx %llx!\n", (uint64_t)sensor_dts, g_sensor_dts_addr_offset);
	pr_info("begin parse sensor info\n");
	root = of_find_node_by_name(NULL, "sensorhub");
	if (!root) {
		ret = -EOPNOTSUPP;
		pr_err("sensorhub root node is null!\n");
		goto _err_node;
	}

	if (!of_device_is_available(root)) {
		pr_err("%s,status property is not okay\n", __func__);
		ret = -EOPNOTSUPP;
		goto _err_node;
	}

	sensor_node = of_get_child_by_name(root, "sensordriver");
	if (!sensor_node) {
		ret = -EOPNOTSUPP;
		pr_err("sensordrvier is null!\n");
		goto _err_node;
	}

	if (!of_device_is_available(sensor_node)) {
		pr_err("%s,status property is not okay\n", __func__);
		ret = -EOPNOTSUPP;
		goto _err_node;
	}
	pr_info("support %zu sensors!\n", ARRAY_SIZE(functionMap));
	for (i = 0; i < ARRAY_SIZE(functionMap); i++) {
		node = of_get_child_by_name(sensor_node, functionMap[i].name);
		if (!node) {
			pr_info("l%d, no %s node\n", __LINE__, functionMap[i].name);
			continue;
		}

		if (!of_device_is_available(node)) {
			pr_err("%s,status property is not okay\n", __func__);
			of_node_put(node);
			continue;
		}
		ret = parse_sensor_info(node, sensor_dts, functionMap[i].name);
		of_node_put(node);
		if (ret < 0) {
			pr_err("parse sensor %s info failed!\n", functionMap[i].name);
			continue;
		}
	}
	add_parse_end_info(sensor_dts);

	dl_info.callback = dl_ipc_recv_cb;
	dl_info.arg = sensor_dts;
	ret = sh_register_recv_notifier(SH_SENSOR_DL_IPC_VC,
					SH_SENSOR_DL_IPC_TAG, &dl_info);
	if (ret) {
		struct ipc_notifier_info unreg_info = {
			.callback = dl_ipc_recv_cb,
			.arg = NULL,
		};
		int unreg_ret;

		pr_err("dl register recv fail, ret=%d\n", ret);
		unreg_ret = sh_unregister_recv_notifier(SH_SENSOR_DL_IPC_VC,
							SH_SENSOR_DL_IPC_TAG,
							&unreg_info);
		if (unreg_ret)
			pr_err("dl unregister recv fail, ret=%d\n", unreg_ret);
	} else {
		g_dl_notifier_registered = true;
	}

_err_node:
	of_node_put(sensor_node);
	of_node_put(root);
	return ret;
}

static int parse_virtualsensor_dts(void)
{
	int ret = 0;
	int num = 0;
	uint32_t excluded_types[SH_EXCLUDED_TYPE_NUM] = {0};
	struct sh_app_dts *sensor_dts = shub_get_app_dts();
	struct device_node *root = NULL;
	struct device_node *virtualsensor_node = NULL;

	if (!sensor_dts) {
		pr_err("sensor_dts is null!\n");
		return -ENODEV;
	}

	memset_io(sensor_dts->virtualsensor_info.excluded_types, 0, sizeof(sensor_dts->virtualsensor_info.excluded_types));
	root = of_find_node_by_name(NULL, "sensorhub");
	if (!root) {
		ret = -EOPNOTSUPP;
		pr_err("sensorhub root node is null!\n");
		goto _err_node;
	}

	if (!of_device_is_available(root)) {
		pr_err("%s,status property is not okay\n", __func__);
		ret = -EOPNOTSUPP;
		goto _err_node;
	}

	virtualsensor_node = of_get_child_by_name(root, "virtualsensor");
	if (!virtualsensor_node) {
		ret = -EOPNOTSUPP;
		pr_err("virtualsensor is null!\n");
		goto _err_node;
	}

	if (!of_device_is_available(virtualsensor_node)) {
		pr_err("%s,status property is not okay\n", __func__);
		goto _err_node;
	}

	num = of_property_count_elems_of_size(virtualsensor_node, "excluded_types", sizeof(u32));
	if (num > 0 && num <= SH_EXCLUDED_TYPE_NUM) {
		uint32_t count = (uint32_t)num;
		uint32_t i;

		ret = of_property_read_u32_array(virtualsensor_node, "excluded_types", excluded_types, count);
		if (ret < 0) {
			pr_err("of_property_read_u32_array failed!\n");
			goto _err_node;
		}
		memset_io(sensor_dts->virtualsensor_info.excluded_types, 0, sizeof(sensor_dts->virtualsensor_info.excluded_types));
		for (i = 0; i < count && i < SH_EXCLUDED_TYPE_NUM; i++) {
			writel(excluded_types[i], &sensor_dts->virtualsensor_info.excluded_types[i]);
			pr_info("excluded_types %d!\n", excluded_types[i]);
		}
	} else {
		pr_err("excluded_types num(%d) is invalid!\n", num);
		ret = -1;
	}

_err_node:
	of_node_put(virtualsensor_node);
	of_node_put(root);
	return ret;
}

static int shub_sensor_init(void)
{
	int ret = 0;
	size_t i;

	if (!is_shub_dts_enable()) {
		pr_info("sensorhub dts disabled; standby\n");
		return 0;
	}

	g_sensor_dts_addr_offset = 0;
	g_dl_notifier_registered = false;
	for (i = 0; i < ARRAY_SIZE(functionMap); i++) {
		functionMap[i].offset = 0;
		functionMap[i].valid = 0;
		functionMap[i].dl_val = 0;
	}

	ret = parse_sensor_dts();
	if (ret != 0) {
		pr_err("parse_sensor_dts fail,ret=%d!\n", ret);
		return ret < 0 ? ret : -EIO;
	}

	ret = parse_virtualsensor_dts();
	if (ret != 0) {
		pr_err("parse_virtualsensor_dts fail,ret=%d!\n", ret);
		shub_sensor_unregister_dl_notifier();
		return ret < 0 ? ret : -EIO;
	}

	pr_info("parse shub_sensor dts done!\n");

	return ret;
}

static void shub_sensor_exit(void)
{
	pr_info("shub_sensor exit\n");
	shub_sensor_unregister_dl_notifier();
}

module_init(shub_sensor_init);
module_exit(shub_sensor_exit);
MODULE_DESCRIPTION("XRing SensorHub Sensor DTS Parser Driver");
MODULE_LICENSE("Dual BSD/GPL");
MODULE_SOFTDEP("post: shub_boot");
