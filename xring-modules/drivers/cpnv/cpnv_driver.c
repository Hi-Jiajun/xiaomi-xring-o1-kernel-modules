// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room X-Ring O1 (XRING O1 / dijun) CPNV kernel driver.
 *
 * Implements CPU/GPU DIY OPP frequency and voltage offset NV persistence
 * exposed via /dev/xr_cpnv and sysfs attribute efuse_sim (0640), targeting
 * Linux 6.18.32-4k with OS4.0.5.0 ABI parity and hardened hardware power-rail
 * bounds, overflow safety, rwsem synchronization, and privilege checks.
 */

#include "cpnv.h"

#ifndef CPNV_HOST_TEST
#include <linux/arch_topology.h>
#include <linux/capability.h>
#include <linux/cpu.h>
#include <linux/cpumask.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/miscdevice.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/pm_opp.h>
#include <linux/reboot.h>
#include <linux/rwsem.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <soc/xring/securelib/securec.h>
#include <soc/xring/xr_gpufreq.h>
#include <soc/xring/xr_nv_interface.h>
#endif

static_assert(sizeof(struct nv_info_struct) == 0x88, "nv_info_struct size mismatch");
static_assert(NV_DATA_SIZE == 0x74, "NV_DATA_SIZE mismatch");
static_assert(CPNV_TOTAL_NV_SIZE <= (CPNV_NV_ITEM_COUNT * NV_DATA_SIZE),
	      "CPNV NV payload exceeds 5 xr_nv items");

struct cpnv_ioctl_func {
	uint32_t cmd;
	long (*func)(void __user *arg);
};

static struct cpnv_system s_cpnv_system;
static DECLARE_RWSEM(s_nv_rwsem);
static bool s_cpnv_registered;

static inline bool cpnv_dev_id_valid(uint32_t dev_id)
{
	return dev_id >= CPNV_DEV_GPU && dev_id < CPNV_DEV_MAX;
}

static inline bool cpnv_freq_matches(uint32_t prof_freq, uint32_t target_freq)
{
	return ((uint64_t)target_freq + CPNV_FREQ_MATCH_TOL_KHZ >= (uint64_t)prof_freq) &&
	       ((uint64_t)prof_freq + CPNV_FREQ_MATCH_TOL_KHZ >= (uint64_t)target_freq);
}

static inline bool cpnv_freq_passed(uint32_t prof_freq, uint32_t target_freq)
{
	return ((uint64_t)target_freq + CPNV_FREQ_MATCH_TOL_KHZ) < (uint64_t)prof_freq;
}

static struct cpnv_device_profile_list *get_dev_profile_list(uint32_t dev_id)
{
	uint32_t i;

	if (!cpnv_dev_id_valid(dev_id)) {
		CPNV_ERROR("cpnv: Invalid device type %u\n", dev_id);
		return NULL;
	}

	if (!s_cpnv_system.profile_lists || s_cpnv_system.device_cnt == 0) {
		CPNV_ERROR("cpnv: Do not find device %u\n", dev_id);
		return NULL;
	}

	for (i = 0; i < s_cpnv_system.device_cnt; i++) {
		struct cpnv_device_profile_list *list = &s_cpnv_system.profile_lists[i];

		if (list->device_id == dev_id)
			return list->is_enabled ? list : NULL;
	}

	CPNV_ERROR("cpnv: Do not find device %u\n", dev_id);
	return NULL;
}

static uint32_t get_diy_volt(uint32_t freq,
			     const struct cpnv_profile_full *prev,
			     const struct cpnv_profile_full *next)
{
	uint32_t f1 = prev->profile.freq;
	uint32_t f2 = next->profile.freq;
	uint32_t v1 = prev->profile.volt;
	uint32_t v2 = next->profile.volt;
	uint32_t step = s_cpnv_system.status.volt_min_step;
	uint64_t raw_volt;
	uint32_t res;

	if (step == 0 || f2 <= f1 || freq < f1)
		return 0;

	if (v2 <= v1) {
		raw_volt = v1;
	} else {
		uint64_t df = (uint64_t)(freq - f1);
		uint64_t span = (uint64_t)(f2 - f1);
		uint64_t dv = (uint64_t)(v2 - v1);

		if (df > span)
			df = span;
		raw_volt = (uint64_t)v1 + (dv * df) / span;
	}

	raw_volt = ((raw_volt + (uint64_t)step - 1ULL) / (uint64_t)step) * (uint64_t)step;
	if (raw_volt > CPNV_NV_VOLT_MAX)
		raw_volt = CPNV_NV_VOLT_MAX;

	res = (uint32_t)raw_volt;
	CPNV_INFO("cpnv: input freq %u , in %u %u - %u %u, get %u\n",
		  freq, f1, v1, f2, v2, res);
	return res;
}

static uint32_t get_base_volt(const struct cpnv_device_profile_list *list,
			      uint32_t idx, uint32_t freq)
{
	uint32_t cnt = list->all_profile_cnt;
	const struct cpnv_profile_full *prev = NULL;
	const struct cpnv_profile_full *next = NULL;
	uint32_t lo_volt = 0;
	uint32_t hi_volt = 0;
	int32_t lo;
	uint32_t hi;
	uint32_t volt;

	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;

	if (idx >= cnt) {
		CPNV_ERROR("cpnv: input ID %u >= %u\n", idx, cnt);
		return 0;
	}

	if (list->real_profiles[idx].profile.freq == freq)
		return list->real_profiles[idx].base_volt;

	for (lo = (int32_t)idx; lo >= 0; lo--) {
		if (!profile_is_added(&list->real_profiles[lo])) {
			prev = &list->real_profiles[lo];
			lo_volt = prev->base_volt;
			break;
		}
	}

	for (hi = idx + 1U; hi < cnt; hi++) {
		if (!profile_is_added(&list->real_profiles[hi])) {
			next = &list->real_profiles[hi];
			hi_volt = next->base_volt;
			break;
		}
	}

	if (!prev || !next) {
		CPNV_ERROR("cpnv: Add profile invaild\n");
		return 0;
	}

	volt = get_diy_volt(freq, prev, next);
	if (volt == 0)
		return 0;

	if (volt > hi_volt)
		volt = hi_volt;
	if (volt < lo_volt)
		volt = lo_volt;
	return volt;
}

static void get_freq_minmax_volt(const struct cpnv_device_profile_list *list,
				 uint32_t freq, uint32_t *min_v, uint32_t *max_v)
{
	uint32_t cnt = list->all_profile_cnt;
	uint32_t bcnt = list->base_profile_cnt;
	uint32_t lo = 0;
	uint32_t hi = 0;
	uint32_t i = 0;
	bool matched = false;

	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;
	if (bcnt > CPNV_MAX_PROFILE_NUM)
		bcnt = CPNV_MAX_PROFILE_NUM;

	for (i = 0; i < cnt; i++) {
		uint32_t pf = list->real_profiles[i].profile.freq;

		if (cpnv_freq_matches(pf, freq)) {
			matched = true;
			break;
		}
		if (cpnv_freq_passed(pf, freq))
			break;
	}

	if (matched) {
		if (i == 0) {
			lo = bcnt > 0 ? list->base_profiles[0].volt : 0;
		} else {
			uint32_t pv = list->real_profiles[i - 1U].profile.volt;
			uint32_t pb = list->real_profiles[i - 1U].base_volt;

			lo = pv > pb ? pv : pb;
		}

		if (i + 1U >= cnt) {
			hi = bcnt > 0 ? list->base_profiles[bcnt - 1U].volt : 0;
		} else {
			uint32_t nv = list->real_profiles[i + 1U].profile.volt;
			uint32_t nb = list->real_profiles[i + 1U].base_volt;

			hi = nv < nb ? nv : nb;
		}
	} else if (i == 0) {
		lo = bcnt > 0 ? list->base_profiles[0].volt : 0;
		hi = lo;
	} else if (i >= cnt) {
		lo = bcnt > 0 ? list->base_profiles[bcnt - 1U].volt : 0;
		hi = lo;
	} else {
		uint32_t pv = list->real_profiles[i - 1U].profile.volt;
		uint32_t pb = list->real_profiles[i - 1U].base_volt;
		uint32_t nv = list->real_profiles[i].profile.volt;
		uint32_t nb = list->real_profiles[i].base_volt;

		lo = pv > pb ? pv : pb;
		hi = nv < nb ? nv : nb;
	}

	if (min_v)
		*min_v = lo;
	if (max_v)
		*max_v = hi;

	CPNV_INFO("cpnv: get profile[%u] f %u, min volt %u, max volt %u\n",
		  i, freq, min_v ? *min_v : 0U, max_v ? *max_v : 0U);
}

static int get_freq_minmax_volt_offset(const struct cpnv_device_profile_list *list,
				       uint32_t freq, int32_t *min_off, int32_t *max_off)
{
	uint32_t cnt = list->all_profile_cnt;
	uint32_t bcnt = list->base_profile_cnt;
	uint32_t lo = 0;
	uint32_t hi = 0;
	uint32_t base_v = 0;
	uint32_t i = 0;
	bool matched = false;

	uint32_t last;
	uint32_t blast;

	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;
	if (bcnt > CPNV_MAX_PROFILE_NUM)
		bcnt = CPNV_MAX_PROFILE_NUM;

	if (cnt == 0 || bcnt == 0) {
		CPNV_ERROR("cpnv: device %u has no opp\n", list->device_id);
		return -EINVAL;
	}

	last = cnt - 1U;
	blast = bcnt - 1U;
	if (last >= CPNV_MAX_PROFILE_NUM || blast >= CPNV_MAX_PROFILE_NUM)
		return -EINVAL;

	if (freq < list->real_profiles[0].profile.freq ||
	    freq > list->real_profiles[last].profile.freq) {
		CPNV_ERROR("cpnv: input freq %u, not in %u - %u\n",
			   freq, list->real_profiles[0].profile.freq,
			   list->real_profiles[last].profile.freq);
		return -EINVAL;
	}

	for (i = 0; i < cnt; i++) {
		uint32_t pf = list->real_profiles[i].profile.freq;

		if (cpnv_freq_matches(pf, freq)) {
			matched = true;
			break;
		}
		if (cpnv_freq_passed(pf, freq))
			break;
	}

	if (matched) {
		if (i >= CPNV_MAX_PROFILE_NUM)
			return -EINVAL;
		if (i == 0) {
			lo = list->base_profiles[0].volt;
		} else {
			uint32_t prev = i - 1U;

			if (prev >= CPNV_MAX_PROFILE_NUM)
				return -EINVAL;
			lo = list->real_profiles[prev].profile.volt >
			     list->real_profiles[prev].base_volt ?
			     list->real_profiles[prev].profile.volt :
			     list->real_profiles[prev].base_volt;
		}

		if (i + 1U >= cnt) {
			hi = list->base_profiles[blast].volt;
		} else {
			uint32_t next = i + 1U;

			if (next >= CPNV_MAX_PROFILE_NUM)
				return -EINVAL;
			hi = list->real_profiles[next].profile.volt <
			     list->real_profiles[next].base_volt ?
			     list->real_profiles[next].profile.volt :
			     list->real_profiles[next].base_volt;
		}

		base_v = list->real_profiles[i].base_volt;
	} else if (i == 0) {
		lo = list->base_profiles[0].volt;
		hi = lo;
		base_v = lo;
	} else {
		uint32_t prev = i - 1U;

		if (prev >= CPNV_MAX_PROFILE_NUM)
			return -EINVAL;
		if (i >= cnt) {
			lo = list->base_profiles[blast].volt;
			hi = lo;
		} else {
			if (i >= CPNV_MAX_PROFILE_NUM)
				return -EINVAL;
			lo = list->real_profiles[prev].profile.volt >
			     list->real_profiles[prev].base_volt ?
			     list->real_profiles[prev].profile.volt :
			     list->real_profiles[prev].base_volt;
			hi = list->real_profiles[i].profile.volt <
			     list->real_profiles[i].base_volt ?
			     list->real_profiles[i].profile.volt :
			     list->real_profiles[i].base_volt;
		}
		base_v = get_base_volt(list, prev, freq);
	}

	if (base_v == 0) {
		CPNV_ERROR("cpnv: Internal Error\n");
		return -EFAULT;
	}

	if (min_off)
		*min_off = (int32_t)((int64_t)lo - (int64_t)base_v);
	if (max_off)
		*max_off = (int32_t)((int64_t)hi - (int64_t)base_v);

	return 0;
}

static int32_t cpnv_clamp_min_offset(const struct cpnv_device_profile_list *list,
				     int32_t raw_min_off)
{
	int64_t margin = (int64_t)list->step_limit *
			 (int64_t)s_cpnv_system.status.volt_min_step;
	int64_t adj = (int64_t)raw_min_off + margin;
	int64_t floor_off = -(int64_t)list->volt_min_limit;

	if (adj > 0)
		adj = 0;
	if (adj < floor_off)
		adj = floor_off;
	return (int32_t)adj;
}

static int32_t cpnv_clamp_max_offset(const struct cpnv_device_profile_list *list,
				     int32_t raw_max_off)
{
	int64_t ceil_off = (int64_t)list->volt_min_limit;
	int64_t adj = (int64_t)raw_max_off;

	if (adj > ceil_off)
		adj = ceil_off;
	return (int32_t)adj;
}

static int cpnv_hw_read(uint8_t *data, uint32_t len)
{
	struct nv_info_struct nv_info;
	uint32_t offset = 0;
	uint32_t i;

	memset(&nv_info, 0, sizeof(nv_info));
	if (len == 0)
		return 0;
	if (!data)
		return -EINVAL;
	if (len > (CPNV_NV_ITEM_COUNT * NV_DATA_SIZE))
		return -ENOSPC;

	for (i = 0; i < CPNV_NV_ITEM_COUNT && offset < len; i++) {
		uint32_t rem = len - offset;
		uint32_t chunk = rem < NV_DATA_SIZE ? rem : NV_DATA_SIZE;
		uint32_t item_id = CPNV_NV_ITEM_START + i;
		int ret;
		errno_t sret;

		nv_info.operation = NV_READ;
		nv_info.item_id = (enum nv_item_id)item_id;
		nv_info.buf.nv_header.item_index = (u16)item_id;

		ret = nv_read_write_item(&nv_info);
		if (ret != 0) {
			CPNV_ERROR("cpnv: failed to read nv item %d\n", nv_info.item_id);
			return ret < 0 ? ret : -EIO;
		}

		sret = memcpy_s(data + offset, rem, nv_info.buf.nv_data, chunk);
		if (sret != EOK) {
			CPNV_ERROR("cpnv: failed to copy data, %d\n", sret);
			return -EFAULT;
		}

		offset += chunk;
	}

	return 0;
}

static int cpnv_hw_write(uint8_t *data, uint32_t len)
{
	struct nv_info_struct nv_info;
	uint32_t offset = 0;
	uint32_t i;

	memset(&nv_info, 0, sizeof(nv_info));
	if (len == 0)
		return 0;
	if (!data)
		return -EINVAL;
	if (len > (CPNV_NV_ITEM_COUNT * NV_DATA_SIZE))
		return -ENOSPC;

	for (i = 0; i < CPNV_NV_ITEM_COUNT && offset < len; i++) {
		uint32_t rem = len - offset;
		uint32_t chunk = rem < NV_DATA_SIZE ? rem : NV_DATA_SIZE;
		uint32_t item_id = CPNV_NV_ITEM_START + i;
		int ret;
		errno_t sret;

		nv_info.item_id = (enum nv_item_id)item_id;
		nv_info.buf.nv_header.crc32 = 0;
		nv_info.buf.nv_header.item_index = (u16)item_id;
		nv_info.buf.nv_header.valid_size = NV_DATA_SIZE;
		nv_info.buf.nv_header.nv_update = 0;
		nv_info.buf.nv_header.key = CPNV_NV_ITEM_KEY;

		if (chunk < NV_DATA_SIZE) {
			nv_info.operation = NV_READ;
			ret = nv_read_write_item(&nv_info);
			if (ret != 0) {
				CPNV_ERROR("cpnv: failed to read nv item %d in write operation\n",
					   nv_info.item_id);
				return ret < 0 ? ret : -EIO;
			}
			nv_info.buf.nv_header.item_index = (u16)item_id;
			nv_info.buf.nv_header.valid_size = NV_DATA_SIZE;
			nv_info.buf.nv_header.key = CPNV_NV_ITEM_KEY;
		}

		nv_info.operation = NV_WRITE;
		sret = memcpy_s(nv_info.buf.nv_data, NV_DATA_SIZE,
				data + offset, chunk);
		if (sret != EOK) {
			CPNV_ERROR("cpnv: failed to copy data, %d\n", sret);
			return -EFAULT;
		}

		ret = nv_read_write_item(&nv_info);
		if (ret != 0) {
			CPNV_ERROR("cpnv: failed to write nv item %d\n", nv_info.item_id);
			return ret < 0 ? ret : -EIO;
		}

		offset += chunk;
	}

	return 0;
}

static void cpnv_clear_hw_nv(void)
{
	struct nv_info_struct nv_info;
	uint32_t i;

	memset(&nv_info, 0, sizeof(nv_info));
	nv_info.operation = NV_WRITE;
	nv_info.buf.nv_header.valid_size = NV_DATA_SIZE;
	nv_info.buf.nv_header.key = CPNV_NV_ITEM_KEY;

	for (i = 0; i < CPNV_NV_ITEM_COUNT; i++) {
		uint32_t item_id = CPNV_NV_ITEM_START + i;
		errno_t sret;
		int ret;

		nv_info.item_id = (enum nv_item_id)item_id;
		nv_info.buf.nv_header.crc32 = 0;
		nv_info.buf.nv_header.item_index = (u16)item_id;
		nv_info.buf.nv_header.nv_update = 0;
		sret = memset_s(nv_info.buf.nv_data, NV_DATA_SIZE, 0, NV_DATA_SIZE);
		if (sret != EOK) {
			CPNV_ERROR("cpnv: clear nv memset failed\n");
			continue;
		}

		ret = nv_read_write_item(&nv_info);
		if (ret != 0)
			CPNV_ERROR("cpnv: failed to write nv item %d\n", nv_info.item_id);
	}
}

static int __cpnv_add_profile_locked(struct cpnv_device_profile_list *list,
				     uint32_t freq)
{
	uint32_t cnt = list->all_profile_cnt;
	uint32_t i;

	if (list->diy_new_profile_cnt >= CPNV_MAX_DIY_PROFILE_NUM) {
		CPNV_ERROR("cpnv: Exceed max DIY profile count %u\n",
			   CPNV_MAX_DIY_PROFILE_NUM);
		return -ENOSPC;
	}

	if (cnt >= CPNV_MAX_PROFILE_NUM) {
		CPNV_ERROR("cpnv: Profile list exceed %u\n", CPNV_MAX_PROFILE_NUM);
		return -ENOSPC;
	}

	if (cnt < 2U) {
		CPNV_ERROR("cpnv: Add profile invaild\n");
		return -EINVAL;
	}

	freq = (freq / CPNV_FREQ_ROUND_KHZ) * CPNV_FREQ_ROUND_KHZ;
	if ((freq / CPNV_FREQ_ROUND_KHZ) > CPNV_NV_FREQ_MHZ_MAX ||
	    freq <= list->min_freq || freq >= list->max_freq) {
		CPNV_ERROR("cpnv: Input freq %u Exceed freq range %u-%u\n",
			   freq, list->min_freq, list->max_freq);
		return -EINVAL;
	}

	for (i = 0; i + 1U < cnt; i++) {
		uint32_t f_lo = list->real_profiles[i].profile.freq;
		uint32_t f_hi = list->real_profiles[i + 1U].profile.freq;
		uint32_t prev_v;
		uint32_t prev_b;
		uint32_t next_v;
		uint32_t next_b;
		uint32_t min_v;
		uint32_t max_v;
		uint32_t base_v;
		uint32_t k;

		if (freq < f_lo || freq > f_hi)
			continue;

		CPNV_INFO("cpnv: Add freq %u, into %u %u\n", freq, f_lo, f_hi);
		if ((uint64_t)freq < (uint64_t)f_lo + CPNV_MIN_FREQ_GAP_KHZ ||
		    (uint64_t)freq + CPNV_MIN_FREQ_GAP_KHZ > (uint64_t)f_hi) {
			CPNV_ERROR("cpnv: Invalid request %u %u\n", freq, 0U);
			return -EINVAL;
		}

		base_v = get_base_volt(list, i, freq);
		prev_v = list->real_profiles[i].profile.volt;
		prev_b = list->real_profiles[i].base_volt;
		next_v = list->real_profiles[i + 1U].profile.volt;
		next_b = list->real_profiles[i + 1U].base_volt;
		min_v = prev_v > prev_b ? prev_v : prev_b;
		max_v = next_v < next_b ? next_v : next_b;
		if (base_v == 0 || base_v > CPNV_NV_VOLT_MAX ||
		    min_v > max_v || base_v < min_v || base_v > max_v) {
			CPNV_ERROR("cpnv: Add profile invaild\n");
			return -EINVAL;
		}

		CPNV_INFO("cpnv: Offset Mode Get profile added base voltage %u\n", base_v);

		for (k = cnt; k > i + 1U; k--)
			list->real_profiles[k] = list->real_profiles[k - 1U];

		memset(&list->real_profiles[i + 1U], 0, sizeof(list->real_profiles[i + 1U]));
		list->real_profiles[i + 1U].profile.freq = freq;
		list->real_profiles[i + 1U].profile.volt = (uint16_t)base_v;
		list->real_profiles[i + 1U].is_modified = true;
		list->real_profiles[i + 1U].need_test = true;
		list->real_profiles[i + 1U].is_turbo = false;
		list->real_profiles[i + 1U].base_profile_id = CPNV_BASE_PROFILE_INVALID;
		list->real_profiles[i + 1U].base_volt = base_v;

		list->all_profile_cnt = cnt + 1U;
		list->diy_new_profile_cnt++;
		s_cpnv_system.status.need_reboot = true;
		return 0;
	}

	CPNV_ERROR("cpnv: Input freq %u Exceed freq range %u-%u\n",
		   freq, list->real_profiles[0].profile.freq,
		   list->real_profiles[cnt - 1U].profile.freq);
	return -EINVAL;
}

static int __cpnv_add_profile(uint32_t dev_id, uint32_t freq)
{
	struct cpnv_device_profile_list *list;
	int ret;

	CPNV_INFO("cpnv: Try to add %u %u into device %u profile list\n",
		  freq, 0U, dev_id);

	down_write(&s_nv_rwsem);
	list = get_dev_profile_list(dev_id);
	if (!list) {
		up_write(&s_nv_rwsem);
		return -EINVAL;
	}

	ret = __cpnv_add_profile_locked(list, freq);
	up_write(&s_nv_rwsem);
	return ret;
}

/* --- ioctl handlers (20 entries matching OS4.0.5.0 cpnv_funcs table) --- */

static long cpnv_get_freqs(void __user *arg)
{
	struct cpnv_freq_list req;
	struct cpnv_device_profile_list *list;
	uint32_t cnt;
	uint32_t i;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy from User fail\n");
		return -EFAULT;
	}

	CPNV_INFO("cpnv: Request device %u frequency list\n", req.device_id);

	down_read(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}

	cnt = list->all_profile_cnt;
	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;
	req.freq_cnt = cnt;
	for (i = 0; i < cnt; i++)
		req.freqs[i] = list->real_profiles[i].profile.freq;
	up_read(&s_nv_rwsem);

	if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy to User fail\n");
		return -EFAULT;
	}
	return 0;
}

/* Deprecated absolute-voltage ioctls: stock OS4.0.5.0 returns -ENODEV (-19) */
static long cpnv_get_profiles(void __user *arg)
{
	(void)arg;
	return -ENODEV;
}

static long cpnv_get_max_volt(void __user *arg)
{
	(void)arg;
	return -ENODEV;
}

static long cpnv_get_min_volt(void __user *arg)
{
	(void)arg;
	return -ENODEV;
}

static long cpnv_get_next_freq(void __user *arg)
{
	struct cpnv_freq_req req;
	struct cpnv_device_profile_list *list;
	uint32_t cnt;
	uint32_t i;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy from User fail\n");
		return -EFAULT;
	}

	down_read(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}

	cnt = list->all_profile_cnt;
	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;
	if (cnt == 0) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}

	for (i = 0; i < cnt; i++) {
		if (list->real_profiles[i].profile.freq >= req.in_freq)
			break;
	}
	if (i >= cnt)
		i = cnt - 1U;

	if (i >= CPNV_MAX_PROFILE_NUM) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}
	if (i + 1U >= cnt) {
		req.out_freq = list->real_profiles[i].profile.freq;
	} else if (list->real_profiles[i].profile.freq > req.in_freq) {
		req.out_freq = list->real_profiles[i].profile.freq;
	} else {
		uint32_t next = i + 1U;

		if (next >= CPNV_MAX_PROFILE_NUM) {
			up_read(&s_nv_rwsem);
			return -EINVAL;
		}
		req.out_freq = list->real_profiles[next].profile.freq;
	}
	up_read(&s_nv_rwsem);

	CPNV_INFO("cpnv: Get device %u freq %u next freq %u\n",
		  req.device_id, req.in_freq, req.out_freq);

	if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy to User fail\n");
		return -EFAULT;
	}
	return 0;
}

static long cpnv_get_prev_freq(void __user *arg)
{
	struct cpnv_freq_req req;
	struct cpnv_device_profile_list *list;
	uint32_t cnt;
	uint32_t i;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy from User fail\n");
		return -EFAULT;
	}

	down_read(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}

	cnt = list->all_profile_cnt;
	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;
	if (cnt == 0) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}

	for (i = 0; i < cnt; i++) {
		if (list->real_profiles[i].profile.freq >= req.in_freq)
			break;
	}
	if (i >= cnt)
		i = cnt - 1U;

	if (i >= CPNV_MAX_PROFILE_NUM) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}
	if (i == 0) {
		req.out_freq = list->real_profiles[0].profile.freq;
	} else if (list->real_profiles[i].profile.freq < req.in_freq) {
		req.out_freq = list->real_profiles[i].profile.freq;
	} else {
		uint32_t prev = i - 1U;

		if (prev >= CPNV_MAX_PROFILE_NUM) {
			up_read(&s_nv_rwsem);
			return -EINVAL;
		}
		req.out_freq = list->real_profiles[prev].profile.freq;
	}
	up_read(&s_nv_rwsem);

	CPNV_INFO("cpnv: Get device %u freq %u prev freq %u\n",
		  req.device_id, req.in_freq, req.out_freq);

	if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy to User fail\n");
		return -EFAULT;
	}
	return 0;
}

static long cpnv_add_profile(void __user *arg)
{
	(void)arg;
	return -ENODEV;
}

static long cpnv_update_profile(void __user *arg)
{
	(void)arg;
	return -ENODEV;
}

static long cpnv_reset_profiles(void __user *arg)
{
	uint32_t d;

	(void)arg;
	CPNV_INFO("cpnv: Request Clear profiles\n");

	down_write(&s_nv_rwsem);
	if (!s_cpnv_system.profile_lists) {
		up_write(&s_nv_rwsem);
		return -EINVAL;
	}

	for (d = 0; d < s_cpnv_system.device_cnt; d++) {
		struct cpnv_device_profile_list *list = &s_cpnv_system.profile_lists[d];
		uint32_t cnt = list->all_profile_cnt;
		uint32_t bcnt = list->base_profile_cnt;
		uint32_t i;

		if (cnt > CPNV_MAX_PROFILE_NUM)
			cnt = CPNV_MAX_PROFILE_NUM;
		if (bcnt > CPNV_MAX_PROFILE_NUM)
			bcnt = CPNV_MAX_PROFILE_NUM;

		for (i = 0; i < cnt; i++) {
			int32_t bid = list->real_profiles[i].base_profile_id;
			uint32_t uid;

			if (bid == CPNV_BASE_PROFILE_INVALID)
				continue;
			if (bid < 0)
				continue;
			uid = (uint32_t)bid;
			if (uid >= bcnt || uid > i)
				continue;

			list->real_profiles[i].is_modified = false;
			list->real_profiles[i].need_test = false;
			list->real_profiles[i].profile = list->base_profiles[uid];
			list->real_profiles[i].base_volt = list->base_profiles[uid].volt;
			if (uid != i)
				list->real_profiles[uid] = list->real_profiles[i];
		}

		for (i = bcnt; i < cnt; i++)
			memset(&list->real_profiles[i], 0, sizeof(list->real_profiles[i]));

		list->diy_new_profile_cnt = 0;
		list->all_profile_cnt = bcnt;
	}

	s_cpnv_system.status.need_reboot = true;
	up_write(&s_nv_rwsem);
	return 0;
}

static long cpnv_reset_profile(void __user *arg)
{
	struct cpnv_volt_req req;
	struct cpnv_device_profile_list *list;
	uint32_t cnt;
	uint32_t bcnt;
	uint32_t i;
	bool found = false;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy from User fail\n");
		return -EFAULT;
	}

	CPNV_INFO("cpnv: Reset Device %u freq %u\n", req.device_id, req.freq);

	down_write(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_write(&s_nv_rwsem);
		CPNV_ERROR("cpnv: device %u not found\n", req.device_id);
		return -EINVAL;
	}

	cnt = list->all_profile_cnt;
	bcnt = list->base_profile_cnt;
	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;
	if (bcnt > CPNV_MAX_PROFILE_NUM)
		bcnt = CPNV_MAX_PROFILE_NUM;

	for (i = 0; i < cnt; i++) {
		uint32_t pf = list->real_profiles[i].profile.freq;

		if (cpnv_freq_matches(pf, req.freq)) {
			found = true;
			break;
		}
		if (cpnv_freq_passed(pf, req.freq))
			break;
	}

	if (!found) {
		up_write(&s_nv_rwsem);
		CPNV_ERROR("cpnv: device %u freq %u not found\n",
			   req.device_id, req.freq);
		return -EINVAL;
	}

	if (profile_is_added(&list->real_profiles[i])) {
		uint32_t k;

		for (k = i; k + 1U < cnt; k++)
			list->real_profiles[k] = list->real_profiles[k + 1U];
		memset(&list->real_profiles[cnt - 1U], 0,
		       sizeof(list->real_profiles[cnt - 1U]));
		list->all_profile_cnt = cnt - 1U;
		if (list->diy_new_profile_cnt > 0)
			list->diy_new_profile_cnt--;
	} else {
		int32_t bid = list->real_profiles[i].base_profile_id;

		if (bid < 0 || (uint32_t)bid >= bcnt) {
			up_write(&s_nv_rwsem);
			CPNV_ERROR("cpnv: Internal Error\n");
			return -EINVAL;
		}
		list->real_profiles[i].is_modified = false;
		list->real_profiles[i].need_test = false;
		list->real_profiles[i].profile = list->base_profiles[bid];
		list->real_profiles[i].base_volt = list->base_profiles[bid].volt;
	}

	req.volt = 0;
	s_cpnv_system.status.need_reboot = true;
	up_write(&s_nv_rwsem);

	if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy to User fail\n");
		return -EFAULT;
	}
	return 0;
}

static long cpnv_get_available_freq_range(void __user *arg)
{
	struct cpnv_freq_range req;
	struct cpnv_device_profile_list *list;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy from User fail\n");
		return -EFAULT;
	}

	down_read(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_read(&s_nv_rwsem);
		CPNV_ERROR("cpnv: device %u not found\n", req.device_id);
		return -EINVAL;
	}

	req.min_freq = list->min_freq;
	req.max_freq = list->max_freq;
	up_read(&s_nv_rwsem);

	CPNV_INFO("cpnv: Request device %u available frequency range %u-%u\n",
		  req.device_id, req.min_freq, req.max_freq);

	if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy to User fail\n");
		return -EFAULT;
	}
	return 0;
}

static long cpnv_get_test_info(void __user *arg)
{
	uint32_t info;

	down_read(&s_nv_rwsem);
	info = s_cpnv_system.status.test_status;
	up_read(&s_nv_rwsem);

	CPNV_INFO("cpnv: Reboot selfcheck info %d\n", info);

	if (copy_to_user((void __user *)arg, &info, sizeof(info))) {
		CPNV_ERROR("cpnv: Copy to User fail\n");
		return -EFAULT;
	}
	return 0;
}

static long cpnv_get_device_list(void __user *arg)
{
	struct cpnv_device_list out;
	errno_t sret;
	uint32_t i;

	CPNV_INFO("cpnv: Request device list\n");

	sret = memset_s(&out, sizeof(out), 0, sizeof(out));
	if (sret != EOK) {
		CPNV_ERROR("cpnv: secure memset failed, ret %u\n", (uint32_t)sret);
		return -EFAULT;
	}

	down_read(&s_nv_rwsem);
	if (s_cpnv_system.profile_lists) {
		for (i = 0; i < s_cpnv_system.device_cnt; i++) {
			uint32_t dev_id = s_cpnv_system.profile_lists[i].device_id;
			struct cpnv_device_profile_list *list = get_dev_profile_list(dev_id);

			if (!list)
				continue;
			if (out.device_cnt >= CPNV_DEV_MAX)
				break;
			out.device_ids[out.device_cnt++] = dev_id;
		}
	}
	up_read(&s_nv_rwsem);

	if (copy_to_user((void __user *)arg, &out, sizeof(out))) {
		CPNV_ERROR("cpnv: Copy to User Fail\n");
		return -EFAULT;
	}
	return 0;
}

static long cpnv_update_profile_offset(void __user *arg)
{
	struct cpnv_volt_offset_req req;
	struct cpnv_device_profile_list *list;
	struct cpnv_profile_full *pf;
	uint32_t cnt;
	uint32_t i;
	bool found = false;
	uint32_t min_v = 0;
	uint32_t max_v = 0;
	int64_t target_v;
	int32_t min_off;
	int32_t max_off;
	uint32_t step;
	uint64_t abs_off;
	bool mark;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;

	CPNV_INFO("cpnv: Update device %u profile offset %u %d\n",
		  req.device_id, req.freq, req.volt_offset);

	down_write(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_write(&s_nv_rwsem);
		return -EINVAL;
	}

	cnt = list->all_profile_cnt;
	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;

	for (i = 0; i < cnt; i++) {
		uint32_t f = list->real_profiles[i].profile.freq;

		if (cpnv_freq_matches(f, req.freq)) {
			found = true;
			break;
		}
		if (cpnv_freq_passed(f, req.freq))
			break;
	}

	if (!found) {
		up_write(&s_nv_rwsem);
		CPNV_ERROR("cpnv: device %u freq %u not found\n",
			   req.device_id, req.freq);
		return -EINVAL;
	}

	pf = &list->real_profiles[i];
	if (pf->is_turbo) {
		up_write(&s_nv_rwsem);
		CPNV_ERROR("cpnv: input device %u freq %u is turbo freq\n",
			   req.device_id, req.freq);
		return -EINVAL;
	}

	step = s_cpnv_system.status.volt_min_step;
	abs_off = req.volt_offset < 0 ?
		  (uint64_t)(-(int64_t)req.volt_offset) :
		  (uint64_t)req.volt_offset;
	if (step == 0 || (abs_off % step) != 0) {
		CPNV_ERROR("cpnv: Input volt offset %d not aligned to step %u\n",
			   req.volt_offset, step);
		up_write(&s_nv_rwsem);
		return -EINVAL;
	}

	get_freq_minmax_volt(list, req.freq, &min_v, &max_v);
	target_v = (int64_t)pf->base_volt + (int64_t)req.volt_offset;
	if (target_v <= 0 || target_v > (int64_t)CPNV_NV_VOLT_MAX ||
	    target_v < (int64_t)min_v || target_v > (int64_t)max_v) {
		CPNV_ERROR("cpnv: Input volt %u Exceed volt range %u-%u\n",
			   target_v < 0 ? 0U : (uint32_t)target_v, min_v, max_v);
		up_write(&s_nv_rwsem);
		return -EINVAL;
	}

	/* Enforce DTB step_limit & volt_min_limit kernel-side (fail-closed) */
	min_off = cpnv_clamp_min_offset(list,
					(int32_t)((int64_t)min_v - (int64_t)pf->base_volt));
	max_off = cpnv_clamp_max_offset(list,
					(int32_t)((int64_t)max_v - (int64_t)pf->base_volt));
	if (req.volt_offset != 0 &&
	    (req.volt_offset < min_off || req.volt_offset > max_off)) {
		int64_t lo_log = (int64_t)pf->base_volt + (int64_t)min_off;
		int64_t hi_log = (int64_t)pf->base_volt + (int64_t)max_off;

		CPNV_ERROR("cpnv: Input volt %u Exceed volt range %u-%u\n",
			   (uint32_t)target_v,
			   lo_log < 0 ? 0U : (uint32_t)lo_log,
			   hi_log < 0 ? 0U : (uint32_t)hi_log);
		up_write(&s_nv_rwsem);
		return -EINVAL;
	}

	CPNV_INFO("cpnv: Update profile[%u] f:%u v:%d\n",
		  i, req.freq, (int32_t)target_v);

	pf->profile.volt = (uint16_t)target_v;
	mark = (req.volt_offset != 0) || profile_is_added(pf);
	pf->is_modified = mark;
	pf->need_test = mark;
	s_cpnv_system.status.need_reboot = true;
	up_write(&s_nv_rwsem);
	return 0;
}

static long cpnv_add_profile_offset(void __user *arg)
{
	struct cpnv_volt_offset_req req;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;

	return __cpnv_add_profile(req.device_id, req.freq);
}

static long cpnv_get_max_volt_offset(void __user *arg)
{
	struct cpnv_volt_offset_req req;
	struct cpnv_device_profile_list *list;
	int ret;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy from User fail\n");
		return -EFAULT;
	}

	down_read(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}

	ret = get_freq_minmax_volt_offset(list, req.freq, NULL, &req.volt_offset);
	if (ret == 0)
		req.volt_offset = cpnv_clamp_max_offset(list, req.volt_offset);
	up_read(&s_nv_rwsem);

	CPNV_INFO("cpnv: Get device %u freq %u max offset volt %d, ret %d\n",
		  req.device_id, req.freq, req.volt_offset, ret);

	if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy to User fail\n");
		return -EFAULT;
	}
	return ret;
}

static long cpnv_get_min_volt_offset(void __user *arg)
{
	struct cpnv_volt_offset_req req;
	struct cpnv_device_profile_list *list;
	int ret;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy from User fail\n");
		return -EFAULT;
	}

	down_read(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}

	ret = get_freq_minmax_volt_offset(list, req.freq, &req.volt_offset, NULL);
	if (ret == 0)
		req.volt_offset = cpnv_clamp_min_offset(list, req.volt_offset);
	up_read(&s_nv_rwsem);

	CPNV_INFO("cpnv: Get device %u freq %u min offset volt %d, ret %d\n",
		  req.device_id, req.freq, req.volt_offset, ret);

	if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy to User fail\n");
		return -EFAULT;
	}
	return ret;
}

static long cpnv_get_profile_offset(void __user *arg)
{
	struct cpnv_profile_offset_list req;
	struct cpnv_device_profile_list *list;
	uint32_t cnt;
	uint32_t i;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy from User fail\n");
		return -EFAULT;
	}

	down_read(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_read(&s_nv_rwsem);
		return -EINVAL;
	}

	CPNV_INFO("cpnv: Request device %u profile offset list\n", req.device_id);

	cnt = list->all_profile_cnt;
	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;
	req.profile_cnt = cnt;

	for (i = 0; i < cnt; i++) {
		const struct cpnv_profile_full *pf = &list->real_profiles[i];
		int64_t diff = (int64_t)pf->profile.volt - (int64_t)pf->base_volt;

		if (diff > S16_MAX)
			diff = S16_MAX;
		else if (diff < S16_MIN)
			diff = S16_MIN;

		req.profiles[i].freq = pf->profile.freq;
		req.profiles[i].volt_offset = (int16_t)diff;

		if (profile_is_added(pf))
			req.profiles[i].profile_type = CPNV_PROFILE_ADDED;
		else if (pf->is_modified)
			req.profiles[i].profile_type = CPNV_PROFILE_MODIFIED;
		else if (pf->is_turbo)
			req.profiles[i].profile_type = CPNV_PROFILE_TURBO;
		else
			req.profiles[i].profile_type = CPNV_PROFILE_BASE;
	}
	up_read(&s_nv_rwsem);

	if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy to User fail\n");
		return -EFAULT;
	}
	return 0;
}

static long cpnv_get_need_reboot_flag(void __user *arg)
{
	uint8_t flag;

	down_read(&s_nv_rwsem);
	flag = s_cpnv_system.status.need_reboot ? 1U : 0U;
	up_read(&s_nv_rwsem);

	CPNV_INFO("cpnv: Get reboot flag %u\n", flag);

	if (copy_to_user((void __user *)arg, &flag, sizeof(flag))) {
		CPNV_ERROR("cpnv: Copy to User Fail\n");
		return -EFAULT;
	}
	return 0;
}

static long cpnv_modify_diy_freq(void __user *arg)
{
	struct cpnv_modify_freq_req req;
	struct cpnv_device_profile_list *list;
	struct cpnv_profile_full saved;
	bool saved_reboot;
	uint32_t cnt;
	uint32_t i;
	uint32_t k;
	bool found = false;
	int ret;

	memset(&req, 0, sizeof(req));
	if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		CPNV_ERROR("cpnv: Copy from User fail\n");
		return -EFAULT;
	}

	CPNV_INFO("cpnv: Diy Modify Device %u Freq %u -> %u\n",
		  req.device_id, req.old_freq, req.new_freq);

	down_write(&s_nv_rwsem);
	list = get_dev_profile_list(req.device_id);
	if (!list) {
		up_write(&s_nv_rwsem);
		CPNV_ERROR("cpnv: device %u not found\n", req.device_id);
		return -EINVAL;
	}

	cnt = list->all_profile_cnt;
	if (cnt > CPNV_MAX_PROFILE_NUM)
		cnt = CPNV_MAX_PROFILE_NUM;

	for (i = 0; i < cnt; i++) {
		uint32_t pf = list->real_profiles[i].profile.freq;

		if (cpnv_freq_matches(pf, req.old_freq)) {
			found = true;
			break;
		}
		if (cpnv_freq_passed(pf, req.old_freq))
			break;
	}

	if (!found) {
		CPNV_ERROR("cpnv: device %u freq %u not found\n",
			   req.device_id, req.old_freq);
		up_write(&s_nv_rwsem);
		return -EINVAL;
	}

	if (!profile_is_added(&list->real_profiles[i])) {
		CPNV_ERROR("cpnv: device %u profile[%d] freq %u is not diy added profile\n",
			   req.device_id, (int)i, req.old_freq);
		up_write(&s_nv_rwsem);
		return -EINVAL;
	}

	/* Atomic remove + insert under one write lock; roll back on insert failure */
	saved = list->real_profiles[i];
	saved_reboot = s_cpnv_system.status.need_reboot;
	{
		uint32_t saved_diy_cnt = list->diy_new_profile_cnt;

		for (k = i; k + 1U < cnt; k++)
			list->real_profiles[k] = list->real_profiles[k + 1U];
		memset(&list->real_profiles[cnt - 1U], 0,
		       sizeof(list->real_profiles[cnt - 1U]));
		list->all_profile_cnt = cnt - 1U;
		if (list->diy_new_profile_cnt > 0)
			list->diy_new_profile_cnt--;

		CPNV_INFO("cpnv: Try to add %u %u into device %u profile list\n",
			  req.new_freq, 0U, req.device_id);
		ret = __cpnv_add_profile_locked(list, req.new_freq);
		if (ret != 0) {
			for (k = cnt - 1U; k > i; k--)
				list->real_profiles[k] = list->real_profiles[k - 1U];
			list->real_profiles[i] = saved;
			list->all_profile_cnt = cnt;
			list->diy_new_profile_cnt = saved_diy_cnt;
			s_cpnv_system.status.need_reboot = saved_reboot;
			CPNV_ERROR("cpnv: Device Add profile fail\n");
		}
	}

	up_write(&s_nv_rwsem);
	return ret;
}

static const struct cpnv_ioctl_func cpnv_funcs[CPNV_IOC_MAXNR] = {
	{ CPNV_IOC_GET_FREQS, cpnv_get_freqs },
	{ CPNV_IOC_GET_PROFILES, cpnv_get_profiles },
	{ CPNV_IOC_GET_MAX_VOLT, cpnv_get_max_volt },
	{ CPNV_IOC_GET_MIN_VOLT, cpnv_get_min_volt },
	{ CPNV_IOC_GET_NEXT_FREQ, cpnv_get_next_freq },
	{ CPNV_IOC_GET_PREV_FREQ, cpnv_get_prev_freq },
	{ CPNV_IOC_ADD_PROFILE, cpnv_add_profile },
	{ CPNV_IOC_UPDATE_PROFILE, cpnv_update_profile },
	{ CPNV_IOC_RESET_PROFILES, cpnv_reset_profiles },
	{ CPNV_IOC_RESET_PROFILE, cpnv_reset_profile },
	{ CPNV_IOC_GET_AVAIL_FREQ_RANGE, cpnv_get_available_freq_range },
	{ CPNV_IOC_GET_TEST_INFO, cpnv_get_test_info },
	{ CPNV_IOC_GET_DEVICE_LIST, cpnv_get_device_list },
	{ CPNV_IOC_UPDATE_PROFILE_OFFSET, cpnv_update_profile_offset },
	{ CPNV_IOC_ADD_PROFILE_OFFSET, cpnv_add_profile_offset },
	{ CPNV_IOC_GET_MAX_VOLT_OFFSET, cpnv_get_max_volt_offset },
	{ CPNV_IOC_GET_MIN_VOLT_OFFSET, cpnv_get_min_volt_offset },
	{ CPNV_IOC_GET_PROFILE_OFFSET, cpnv_get_profile_offset },
	{ CPNV_IOC_GET_NEED_REBOOT_FLAG, cpnv_get_need_reboot_flag },
	{ CPNV_IOC_MODIFY_DIY_FREQ, cpnv_modify_diy_freq },
};

static bool cpnv_ioctl_is_mutating(uint32_t nr)
{
	switch (nr) {
	case 0x06:
	case 0x07:
	case 0x08:
	case 0x09:
	case 0x0d:
	case 0x0e:
	case 0x13:
		return true;
	default:
		return false;
	}
}

static long cpnv_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	uint32_t magic;
	uint32_t nr;

	(void)file;

	if (_IOC_DIR(cmd) != _IOC_NONE) {
		if (!access_ok((void __user *)arg, _IOC_SIZE(cmd))) {
			CPNV_ERROR("cpnv: invalid user uarg\n");
			return -EFAULT;
		}
	}

	magic = _IOC_TYPE(cmd);
	if (magic != CPNV_IOC_MAGIC) {
		CPNV_ERROR("cpnv: invalid magic %u\n", magic);
		return -EINVAL;
	}

	nr = _IOC_NR(cmd);
	if (nr >= CPNV_IOC_MAXNR) {
		CPNV_ERROR("cpnv: invalid cmd, %u > %d\n", nr, CPNV_IOC_MAXNR);
		return -ERANGE;
	}

	if (cpnv_funcs[nr].cmd != cmd) {
		CPNV_ERROR("cpnv: cmd not match!\n");
		CPNV_ERROR("cpnv: cmd: %u, desire cmd: %u, idx %u\n",
			   cmd, cpnv_funcs[nr].cmd, nr);
		return -ENOENT;
	}

	if (cpnv_ioctl_is_mutating(nr) && !capable(CAP_SYS_ADMIN))
		return -EPERM;

	if (!cpnv_funcs[nr].func)
		return -ENOENT;

	return cpnv_funcs[nr].func((void __user *)arg);
}

static int cpnv_open(struct inode *inode, struct file *file)
{
	(void)inode;
	(void)file;
	return 0;
}

static int cpnv_release(struct inode *inode, struct file *file)
{
	(void)inode;
	(void)file;
	return 0;
}

static ssize_t efuse_sim_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	uint8_t val;

	(void)dev;
	(void)attr;
	down_read(&s_nv_rwsem);
	val = s_cpnv_system.status.efuse_sim;
	up_read(&s_nv_rwsem);
	return scnprintf(buf, PAGE_SIZE, "%u\n", val);
}

static ssize_t efuse_sim_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	uint8_t val = 0;
	uint8_t old_val;
	int ret;

	(void)attr;
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtou8(buf, 0, &val);
	if (ret != 0) {
		dev_err(dev, "Set sim efuse failed, input %.32s, ret %d\n", buf, ret);
		return ret;
	}

	if (val >= CPNV_MAX_EFUSE_SIM) {
		dev_err(dev, "sim efuse too large, input %u\n", val);
		return -EINVAL;
	}

	down_write(&s_nv_rwsem);
	old_val = s_cpnv_system.status.efuse_sim;
	s_cpnv_system.status.efuse_sim = val;
	ret = cpnv_update(&s_cpnv_system);
	if (ret != 0) {
		s_cpnv_system.status.efuse_sim = old_val;
		up_write(&s_nv_rwsem);
		CPNV_ERROR("cpnv: CPNV update NV failed, ret %d\n", ret);
		return ret < 0 ? ret : -EIO;
	}
	up_write(&s_nv_rwsem);
	return (ssize_t)count;
}

static DEVICE_ATTR(efuse_sim, 0640, efuse_sim_show, efuse_sim_store);

static struct attribute *cpnv_attrs[] = {
	&dev_attr_efuse_sim.attr,
	NULL,
};

static const struct attribute_group cpnv_group = {
	.attrs = cpnv_attrs,
};

static const struct attribute_group *cpnv_groups[] = {
	&cpnv_group,
	NULL,
};

static const struct file_operations cpnv_fops = {
	.owner = THIS_MODULE,
	.open = cpnv_open,
	.release = cpnv_release,
	.unlocked_ioctl = cpnv_ioctl,
};

static struct miscdevice cpnv_miscdev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = CPNV_MISC_DEV_NAME,
	.fops = &cpnv_fops,
	.groups = cpnv_groups,
	.mode = 0600,
};

static int cpnv_reboot_notifier_call(struct notifier_block *nb,
				     unsigned long action, void *data)
{
	int ret;

	(void)nb;
	(void)data;

	/* Serialize multi-item (0x2c..0x2e) NV writes & tail RMW with write lock */
	down_write(&s_nv_rwsem);
	ret = cpnv_update(&s_cpnv_system);
	up_write(&s_nv_rwsem);

	if (ret != 0)
		CPNV_ERROR("cpnv: CPNV update NV failed, ret %d, reboot type %ld\n",
			   ret, action);

	return NOTIFY_DONE;
}

static struct notifier_block cpnv_reboot_notifier = {
	.notifier_call = cpnv_reboot_notifier_call,
	.priority = INT_MAX,
};

/* --- DTB and OPP loading --- */

static int cpnv_load_opp_table(struct device *dev,
			       struct cpnv_device_profile_list *list)
{
	unsigned long freq = 0;
	int opp_cnt;
	int i;
	uint32_t out_idx = 0;
	uint8_t dev_id = list->device_id;

	opp_cnt = dev_pm_opp_get_opp_count(dev);
	if (opp_cnt <= 0) {
		CPNV_ERROR("cpnv: device %u has no opp\n", dev_id);
		return -EINVAL;
	}

	if ((uint32_t)opp_cnt > CPNV_MAX_PROFILE_NUM) {
		CPNV_ERROR("cpnv: opp count %d too large\n", opp_cnt);
		return -ENOSPC;
	}

	for (i = 0; i < opp_cnt; i++, freq++) {
		struct dev_pm_opp *opp;
		struct device_node *np;
		unsigned long volt_uv;
		uint64_t freq_khz;
		uint64_t volt_mv;
		bool is_turbo;

		opp = dev_pm_opp_find_freq_ceil(dev, &freq);
		if (IS_ERR_OR_NULL(opp)) {
			CPNV_ERROR("cpnv: device %d failed to find opp %lu\n",
				   dev_id, freq);
			return opp ? (int)PTR_ERR(opp) : -EINVAL;
		}

		np = dev_pm_opp_get_of_node(opp);
		if (IS_ERR_OR_NULL(np)) {
			CPNV_ERROR("cpnv: device %d failed to get of node\n", dev_id);
			dev_pm_opp_put(opp);
			return -ENODEV;
		}

		/* Skip virtual-freq OPP entries (e.g. opp-type = "gpu-virtual-freq") */
		if (of_find_property(np, "opp-type", NULL)) {
			of_node_put(np);
			dev_pm_opp_put(opp);
			continue;
		}

		volt_uv = dev_pm_opp_get_voltage(opp);
		if (volt_uv == 0) {
			CPNV_ERROR("cpnv: Device %d get profile id %u volt failed\n",
				   dev_id, (uint32_t)i);
			of_node_put(np);
			dev_pm_opp_put(opp);
			return -EINVAL;
		}

		is_turbo = of_find_property(np, "turbo-mode", NULL) != NULL;
		of_node_put(np);
		dev_pm_opp_put(opp);

		if (out_idx >= CPNV_MAX_PROFILE_NUM) {
			CPNV_ERROR("cpnv: opp count %d too large\n", opp_cnt);
			return -ENOSPC;
		}

		freq_khz = (uint64_t)freq / DTB_CPU_FREQ_SCALE;
		volt_mv = (uint64_t)volt_uv / DTB_CPU_VOLT_SCALE;
		if (freq_khz == 0 || freq_khz > U32_MAX ||
		    volt_mv == 0 || volt_mv > CPNV_NV_VOLT_MAX) {
			CPNV_ERROR("cpnv: profile invalid %u %u\n",
				   (uint32_t)freq_khz, (uint32_t)volt_mv);
			return -EINVAL;
		}
		if (out_idx > 0 &&
		    (uint32_t)freq_khz <= list->real_profiles[out_idx - 1U].profile.freq) {
			CPNV_ERROR("cpnv: profile invalid %u %u\n",
				   (uint32_t)freq_khz, (uint32_t)volt_mv);
			return -EINVAL;
		}

		list->real_profiles[out_idx].profile.freq = (uint32_t)freq_khz;
		list->real_profiles[out_idx].profile.volt = (uint16_t)volt_mv;
		list->real_profiles[out_idx].is_turbo = is_turbo;
		if (is_turbo) {
			list->real_profiles[out_idx].base_profile_id = CPNV_BASE_PROFILE_INVALID;
			list->real_profiles[out_idx].base_volt = (uint32_t)volt_mv;
		}
		out_idx++;
	}

	if (out_idx == 0) {
		CPNV_ERROR("cpnv: device %u has no opp\n", dev_id);
		return -EINVAL;
	}

	list->all_profile_cnt = out_idx;
	return 0;
}

static int __init cpnv_load_cpu_opp_table(void)
{
	bool loaded[CPNV_DEV_MAX] = { false };
	int cpu;

	for_each_possible_cpu(cpu) {
		int cluster_id = topology_cluster_id(cpu);
		uint32_t dev_id;
		struct device *cpu_dev;
		struct cpnv_device_profile_list *list;
		int ret;

		if (cluster_id < 0 ||
		    cluster_id >= (int)(CPNV_DEV_MAX - CPNV_CPU_CLUSTER_ID_BASE)) {
			CPNV_ERROR("cpnv: Device ID %u invalid\n", (uint32_t)cluster_id);
			return -EINVAL;
		}

		dev_id = (uint32_t)cluster_id + CPNV_CPU_CLUSTER_ID_BASE;
		if (loaded[dev_id])
			continue;

		cpu_dev = get_cpu_device(cpu);
		if (!cpu_dev) {
			CPNV_ERROR("cpnv: Get cpu %d device failed\n", cpu);
			continue;
		}

		list = get_dev_profile_list(dev_id);
		if (!list) {
			CPNV_ERROR("cpnv: Device ID %u invalid\n", dev_id);
			return -EINVAL;
		}

		ret = cpnv_load_opp_table(cpu_dev, list);
		if (ret != 0) {
			CPNV_ERROR("cpnv: Load cluster %u cpu %u profile table failed\n",
				   (uint32_t)cluster_id, (uint32_t)cpu);
			return ret;
		}
		loaded[dev_id] = true;
	}

	return 0;
}

static int __init cpnv_load_gpu_opp_table(void)
{
	struct cpnv_device_profile_list *list;
	struct device *gpufreq_dev;
	int ret;

	list = get_dev_profile_list(CPNV_DEV_GPU);
	if (!list) {
		/* GPU node status = "disabled" on o2s: benign, return 0 */
		CPNV_ERROR("cpnv: GPU not support\n");
		return 0;
	}

	gpufreq_dev = xr_get_gpufreq_device();
	if (IS_ERR_OR_NULL(gpufreq_dev) || !gpufreq_dev->parent) {
		CPNV_ERROR("cpnv: Get gpu device failed\n");
		return -ENODEV;
	}

	ret = cpnv_load_opp_table(gpufreq_dev->parent, list);
	if (ret != 0) {
		CPNV_ERROR("cpnv: Get gpu profile table failed\n");
		return ret;
	}

	return 0;
}

static void cpnv_free_profile_lists(void)
{
	kfree(s_cpnv_system.profile_lists);
	s_cpnv_system.profile_lists = NULL;
	s_cpnv_system.device_cnt = 0;
}

static int __init cpnv_init_from_dtb(void)
{
	struct device_node *root = NULL;
	struct device_node *child = NULL;
	bool seen_id[CPNV_DEV_MAX] = { false };
	uint32_t child_cnt = 0;
	uint32_t idx = 0;
	size_t alloc_sz;
	int ret;

	cpnv_free_profile_lists();

	root = of_find_compatible_node(NULL, NULL, "xring,cpnv");
	if (IS_ERR_OR_NULL(root)) {
		CPNV_ERROR("cpnv: Get DTS Node Failed, err=%ld\n",
			   root ? PTR_ERR(root) : 0L);
		return -ENODEV;
	}

	if (!of_device_is_available(root)) {
		CPNV_ERROR("cpnv: Device not Support\n");
		of_node_put(root);
		return -ENODEV;
	}

	ret = of_property_read_u32(root, "min_volt_step",
				   &s_cpnv_system.status.volt_min_step);
	if (ret < 0) {
		CPNV_ERROR("cpnv: Get cpnv min volt step failed, %d\n", ret);
		of_node_put(root);
		return ret;
	}
	if (s_cpnv_system.status.volt_min_step == 0 ||
	    s_cpnv_system.status.volt_min_step > CPNV_MAX_VOLT_STEP_MV) {
		CPNV_ERROR("cpnv: Get cpnv min volt step failed, %u\n",
			   s_cpnv_system.status.volt_min_step);
		of_node_put(root);
		return -EINVAL;
	}

	for_each_child_of_node(root, child)
		child_cnt++;

	if (child_cnt == 0 || child_cnt >= CPNV_DEV_MAX) {
		CPNV_ERROR("cpnv: Get device count from DTB failed\n");
		of_node_put(root);
		return child_cnt == 0 ? -ENODEV : -EINVAL;
	}

	s_cpnv_system.device_cnt = (uint8_t)child_cnt;
	alloc_sz = (size_t)child_cnt * sizeof(struct cpnv_device_profile_list);
	s_cpnv_system.profile_lists = kzalloc(alloc_sz, GFP_KERNEL);
	if (!s_cpnv_system.profile_lists) {
		s_cpnv_system.device_cnt = 0;
		CPNV_ERROR("cpnv: Kzalloc fail, size %llu\n", (unsigned long long)alloc_sz);
		of_node_put(root);
		return -ENOMEM;
	}

	for_each_child_of_node(root, child) {
		struct cpnv_device_profile_list *entry;
		uint32_t dev_id = 0;

		if (idx >= s_cpnv_system.device_cnt) {
			of_node_put(child);
			break;
		}
		entry = &s_cpnv_system.profile_lists[idx];

		ret = of_property_read_string(child, "device_name", &entry->device_name);
		if (ret != 0) {
			CPNV_ERROR("cpnv: Get DTB child name failed, %d\n", ret);
			goto err_child;
		}

		ret = of_property_read_u32(child, "id", &dev_id);
		if (ret < 0) {
			CPNV_ERROR("cpnv: Get DTB device id failed %d\n", ret);
			goto err_child;
		}

		if (!cpnv_dev_id_valid(dev_id) || seen_id[dev_id]) {
			CPNV_ERROR("cpnv: DTB device id %u out range\n", dev_id);
			ret = -ENODEV;
			goto err_child;
		}
		seen_id[dev_id] = true;
		entry->device_id = (uint8_t)dev_id;

		ret = of_property_read_u32(child, "min_freq", &entry->min_freq);
		if (ret < 0) {
			CPNV_ERROR("cpnv: Get DTB child min freq failed, %d\n", ret);
			goto err_child;
		}

		ret = of_property_read_u32(child, "max_freq", &entry->max_freq);
		if (ret < 0) {
			CPNV_ERROR("cpnv: get DTB child max freq failed, %d\n", ret);
			goto err_child;
		}

		if (entry->min_freq >= entry->max_freq) {
			CPNV_ERROR("cpnv: get DTB child max freq failed, %d\n", -EINVAL);
			ret = -EINVAL;
			goto err_child;
		}

		ret = of_property_read_u32(child, "step_limit", &entry->step_limit);
		if (ret < 0) {
			CPNV_ERROR("cpnv: get DTB child step limit failed, %d\n", ret);
			goto err_child;
		}
		if (entry->step_limit > CPNV_MAX_PROFILE_NUM) {
			CPNV_ERROR("cpnv: get DTB child step limit failed, %d\n", -EINVAL);
			ret = -EINVAL;
			goto err_child;
		}

		ret = of_property_read_u32(child, "volt_min_limit", &entry->volt_min_limit);
		if (ret < 0) {
			CPNV_ERROR("cpnv: get DTB child step volt min failed, %d\n", ret);
			goto err_child;
		}
		if (entry->volt_min_limit > CPNV_NV_VOLT_MAX) {
			CPNV_ERROR("cpnv: get DTB child step volt min failed, %d\n", -EINVAL);
			ret = -EINVAL;
			goto err_child;
		}

		entry->is_enabled = of_device_is_available(child);
		idx++;
	}

	of_node_put(root);
	root = NULL;

	ret = cpnv_load_cpu_opp_table();
	if (ret != 0)
		return ret;

	return cpnv_load_gpu_opp_table();

err_child:
	of_node_put(child);
	of_node_put(root);
	return ret;
}

static int __init cpnv_reset_base_profiles(void)
{
	uint32_t d;

	CPNV_INFO("cpnv: Reset NV\n");
	s_cpnv_system.status.overclock_enable = false;

	for (d = 0; d < s_cpnv_system.device_cnt; d++) {
		struct cpnv_device_profile_list *list = &s_cpnv_system.profile_lists[d];
		uint32_t cnt = list->all_profile_cnt;
		uint32_t j;

		if (cnt > CPNV_MAX_PROFILE_NUM)
			return -EINVAL;

		for (j = 0; j < cnt; j++) {
			struct cpnv_profile_full *pf = &list->real_profiles[j];

			pf->is_modified = false;
			pf->need_test = false;
			if (pf->profile.freq == 0 || pf->profile.volt == 0) {
				CPNV_ERROR("cpnv: profile invalid %u %u\n",
					   pf->profile.freq, pf->profile.volt);
				return -ENODEV;
			}
			list->base_profiles[j] = pf->profile;
			pf->base_profile_id = (int32_t)j;
			pf->base_volt = pf->profile.volt;
		}

		list->diy_new_profile_cnt = 0;
		list->base_profile_cnt = cnt;
	}

	return 0;
}

static int __init cpnv_init(void)
{
	int ret;

	cpnv_free_profile_lists();
	memset(&s_cpnv_system, 0, sizeof(s_cpnv_system));
	s_cpnv_registered = false;

	ret = cpnv_init_from_dtb();
	if (ret != 0) {
		CPNV_ERROR("cpnv: CPNV load dtb info failed\n");
		if (ret == -ENODEV) {
			cpnv_free_profile_lists();
			return 0;
		}
		goto err_clear_nv;
	}

	s_cpnv_system.nv_ops.nv_write = cpnv_hw_write;
	s_cpnv_system.nv_ops.nv_read = cpnv_hw_read;

	ret = cpnv_parse_recover(&s_cpnv_system);
	if (ret != 0) {
		if (ret < 0) {
			CPNV_INFO("cpnv: Parse NV info failed, %d\n", ret);
			s_cpnv_system.status.overclock_enable = false;
			s_cpnv_system.status.need_reboot = false;
			s_cpnv_system.status.test_status = 0;
			s_cpnv_system.status.efuse_sim = 0;
			ret = cpnv_init_from_dtb();
			if (ret != 0) {
				CPNV_ERROR("cpnv: failed to load opp table\n");
				goto err_clear_nv;
			}
		}

		ret = cpnv_reset_base_profiles();
		if (ret != 0)
			goto err_clear_nv;
	}

	ret = register_reboot_notifier(&cpnv_reboot_notifier);
	if (ret != 0) {
		CPNV_ERROR("cpnv: failed to register reboot notifier, %d\n", ret);
		goto err_clear_nv;
	}

	ret = misc_register(&cpnv_miscdev);
	if (ret != 0) {
		CPNV_ERROR("cpnv: failed to register cpnv device\n");
		unregister_reboot_notifier(&cpnv_reboot_notifier);
		cpnv_free_profile_lists();
		return ret;
	}

	s_cpnv_registered = true;
	return 0;

err_clear_nv:
	cpnv_clear_hw_nv();
	cpnv_free_profile_lists();
	CPNV_ERROR("cpnv: CPNV Init Fail\n");
	return ret;
}

static void __exit cpnv_exit(void)
{
	if (s_cpnv_registered) {
		misc_deregister(&cpnv_miscdev);
		unregister_reboot_notifier(&cpnv_reboot_notifier);
		s_cpnv_registered = false;
	}
	down_write(&s_nv_rwsem);
	cpnv_free_profile_lists();
	up_write(&s_nv_rwsem);
}

#ifndef CPNV_HOST_TEST
module_init(cpnv_init);
module_exit(cpnv_exit);

MODULE_SOFTDEP("pre: xr_nv");
MODULE_SOFTDEP("pre: xr_cpufreq");
MODULE_SOFTDEP("pre: xr_gpufreq");
MODULE_AUTHOR("Hi-Jiajun <Hi-Jiajun@users.noreply.github.com>");
MODULE_DESCRIPTION("X-ring CPNV driver");
MODULE_LICENSE("GPL v2");
#endif
