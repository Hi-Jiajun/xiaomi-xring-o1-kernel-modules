// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room CPNV binary NV parser, recovery validator, backup, and serializer
 * matching X-Ring O1 OS4.0.5.0 cpnv.ko binary format with atomic pre-validation.
 */

#include "cpnv.h"

#ifndef CPNV_HOST_TEST
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <soc/xring/securelib/securec.h>
#endif

static __attribute__((__noinline__)) bool cpnv_nv_rd16(const uint8_t *buf, uint32_t cap,
						       uint32_t off, uint16_t *out)
{
	return cpnv_buf_get_le16(buf, cap, off, out);
}

static __attribute__((__noinline__)) bool cpnv_nv_wr16(uint8_t *buf, uint32_t cap,
						       uint32_t off, uint16_t v)
{
	return cpnv_buf_put_le16(buf, cap, off, v);
}

static int cpnv_backup(struct cpnv_system *cpnv)
{
	uint8_t nv_buf[CPNV_TOTAL_NV_SIZE];
	int ret;
	errno_t sret;

	if (!cpnv || !cpnv->nv_ops.nv_read || !cpnv->nv_ops.nv_write) {
		CPNV_ERROR("cpnv_parse: CPNV system not ready\n");
		return -EINVAL;
	}

	memset(nv_buf, 0, sizeof(nv_buf));
	ret = cpnv->nv_ops.nv_read(nv_buf, CPNV_TOTAL_NV_SIZE);
	if (ret != 0) {
		CPNV_ERROR("cpnv_parse: Read nv error when backup nv %d\n", ret);
		return ret < 0 ? ret : -EIO;
	}

	sret = memcpy_s(nv_buf + CPNV_ACTIVE_NV_SIZE, CPNV_BACKUP_NV_SIZE,
			nv_buf, CPNV_ACTIVE_NV_SIZE);
	if (sret != EOK) {
		CPNV_ERROR("cpnv_parse: Backup NV Failed, ret = %d\n", sret);
		return -EFAULT;
	}

	ret = cpnv->nv_ops.nv_write(nv_buf, CPNV_TOTAL_NV_SIZE);
	if (ret != 0) {
		CPNV_ERROR("cpnv_parse: Backup write NV failed\n");
		return ret < 0 ? ret : -EIO;
	}

	CPNV_INFO("cpnv_parse: Backup finish\n");
	return 0;
}

static int cpnv_validate_device_record(const uint8_t *nv_buf, uint32_t pos,
				       const struct cpnv_device_profile_list *list,
				       uint32_t *next_pos_out)
{
	uint32_t rem;
	uint64_t dh;
	uint8_t magic;
	uint32_t nv_dev_id;
	uint32_t nv_prof_cnt;
	uint32_t nv_diy_cnt;
	uint16_t diy_base_volt[CPNV_MAX_DIY_PROFILE_NUM];
	uint16_t diy_freq_mhz[CPNV_MAX_DIY_PROFILE_NUM];
	uint32_t need_bytes;
	uint32_t diy_idx = 0;
	uint32_t base_idx = 0;
	uint32_t j;

	if (pos > CPNV_ACTIVE_NV_SIZE)
		return -E_CPNV_NO_SPACE;

	rem = CPNV_ACTIVE_NV_SIZE - pos;
	if (rem < CPNV_NV_DEV_HDR_SIZE ||
	    !cpnv_buf_get_le64(nv_buf, CPNV_ACTIVE_NV_SIZE, pos, &dh)) {
		CPNV_ERROR("cpnv_parse: length invalid %u < %lu\n",
			   rem, (unsigned long)CPNV_NV_DEV_HDR_SIZE);
		return -E_CPNV_NO_SPACE;
	}

	magic = (uint8_t)((dh >> CPNV_DEV_HDR_MAGIC_SHIFT) & CPNV_DEV_HDR_MAGIC_MASK);
	if (magic != CPNV_NV_DEV_MAGIC) {
		CPNV_ERROR("cpnv_parse: nv invalid, device %u input magic %c (0x%02x)\n",
			   list->device_id,
			   (magic >= 0x20U && magic < 0x7fU) ? (char)magic : '?',
			   magic);
		return -E_CPNV_NV_FORMAT;
	}

	nv_prof_cnt = (uint32_t)((dh >> CPNV_DEV_HDR_PROF_CNT_SHIFT) &
				 CPNV_DEV_HDR_PROF_CNT_MASK);
	if (nv_prof_cnt > CPNV_MAX_PROFILE_NUM) {
		CPNV_ERROR("cpnv_parse: nv invalid, device %u profile cnt %u > %u\n",
			   list->device_id, nv_prof_cnt, CPNV_MAX_PROFILE_NUM);
		return -E_CPNV_NV_FORMAT;
	}

	nv_dev_id = (uint32_t)(dh & CPNV_DEV_HDR_ID_MASK);
	if (nv_dev_id != list->device_id) {
		CPNV_ERROR("cpnv_parse: nv invalid, nv device id %u != %u not valid\n",
			   nv_dev_id, list->device_id);
		return -E_CPNV_NV_FORMAT;
	}

	if (list->all_profile_cnt > CPNV_MAX_PROFILE_NUM ||
	    nv_prof_cnt != list->all_profile_cnt) {
		CPNV_ERROR("cpnv_parse: nv invalid, device %u profile cnt not patch, nv %u : dtb %u\n",
			   nv_dev_id, nv_prof_cnt, list->all_profile_cnt);
		return -E_CPNV_NV_FORMAT;
	}

	nv_diy_cnt = (uint32_t)((dh >> CPNV_DEV_HDR_DIY_CNT_SHIFT) &
				CPNV_DEV_HDR_DIY_CNT_MASK);
	if (nv_diy_cnt > CPNV_MAX_DIY_PROFILE_NUM) {
		CPNV_ERROR("cpnv_parse: nv invalid, diy profile cnt %u > %u\n",
			   nv_diy_cnt, CPNV_MAX_DIY_PROFILE_NUM);
		return -E_CPNV_NV_FORMAT;
	}

	if (rem < CPNV_NV_DEV_FIXED_SIZE) {
		CPNV_ERROR("cpnv_parse: length invalid %u < %u\n",
			   rem - CPNV_NV_DEV_HDR_SIZE, CPNV_NV_DIY_FREQ_SIZE);
		return -E_CPNV_NO_SPACE;
	}

	need_bytes = CPNV_NV_DEV_OVERHEAD + (nv_prof_cnt * 2U);
	if (need_bytes > rem) {
		CPNV_ERROR("cpnv_parse: length invalid %u < %u\n",
			   rem - CPNV_NV_DEV_FIXED_SIZE,
			   (nv_prof_cnt * 2U) + CPNV_NV_DEV_TAIL_SIZE);
		return -E_CPNV_NV_FORMAT;
	}

	for (j = 0; j < CPNV_MAX_DIY_PROFILE_NUM; j++) {
		diy_base_volt[j] = (uint16_t)((dh >> CPNV_DEV_HDR_BASE_VOLT_SHIFT(j)) &
					      CPNV_DEV_HDR_BASE_VOLT_MASK);
		if (!cpnv_buf_get_le16(nv_buf, CPNV_ACTIVE_NV_SIZE,
				       pos + CPNV_NV_DEV_HDR_SIZE + (j * 2U),
				       &diy_freq_mhz[j]))
			return -E_CPNV_NO_SPACE;
	}

	for (j = 0; j < nv_prof_cnt && j < CPNV_MAX_PROFILE_NUM; j++) {
		uint32_t freq = list->real_profiles[j].profile.freq;
		uint16_t volt = list->real_profiles[j].profile.volt;
		uint16_t pe = 0;
		bool matched_diy = false;
		bool is_added;
		bool is_mod;

		if (!cpnv_nv_rd16(nv_buf, CPNV_ACTIVE_NV_SIZE,
				  pos + CPNV_NV_DEV_FIXED_SIZE + (j * 2U), &pe))
			return -E_CPNV_NV_FORMAT;

		if (diy_idx < nv_diy_cnt && diy_idx < CPNV_MAX_DIY_PROFILE_NUM &&
		    freq != 0 && diy_freq_mhz[diy_idx] != 0 &&
		    freq == ((uint32_t)diy_freq_mhz[diy_idx] * CPNV_FREQ_ROUND_KHZ)) {
			if (diy_base_volt[diy_idx] == 0) {
				CPNV_ERROR("cpnv_parse: nv invalid, device %u profile_id %u freq %u volt %u\n",
					   list->device_id, j, freq, 0U);
				return -E_CPNV_NV_FORMAT;
			}
			matched_diy = true;
			diy_idx++;
		} else {
			if (freq == 0 || volt == 0) {
				CPNV_ERROR("cpnv_parse: Input profile error, f %u, v %u\n",
					   freq, volt);
				return -E_CPNV_NV_FORMAT;
			}
			if (base_idx >= CPNV_MAX_PROFILE_NUM)
				return -E_CPNV_NV_FORMAT;
			base_idx++;
		}

		if (pe & CPNV_PROF_NEED_TEST_BIT) {
			CPNV_ERROR("cpnv_parse: nv invalid, device %u profile_id %u freq %u NEED TEST, firmware not support\n",
				   list->device_id, j, freq);
			return -E_CPNV_NV_FORMAT;
		}

		is_added = (pe & CPNV_PROF_IS_ADDED_BIT) != 0;
		if (matched_diy != is_added) {
			CPNV_ERROR("cpnv_parse: nv invalid, device %u profile_id %u freq %u not added\n",
				   list->device_id, j, freq);
			return -E_CPNV_NV_FORMAT;
		}

		is_mod = (pe & CPNV_PROF_IS_MODIFIED_BIT) != 0;
		if (!is_mod && matched_diy) {
			CPNV_ERROR("cpnv_parse: nv invalid, device %u profile_id %u freq %u added but not modified\n",
				   list->device_id, j, freq);
			return -E_CPNV_NV_FORMAT;
		}

		if (is_mod) {
			uint16_t nv_volt = (uint16_t)((pe >> CPNV_PROF_VOLT_SHIFT) &
						      CPNV_PROF_VOLT_MASK);
			if (nv_volt == 0) {
				CPNV_ERROR("cpnv_parse: nv invalid, device %u profile_id %u freq %u volt %u\n",
					   list->device_id, j, freq, 0U);
				return -E_CPNV_NV_FORMAT;
			}
		}
	}

	if (diy_idx != nv_diy_cnt) {
		CPNV_ERROR("cpnv_parse: System not found find %u DIY freqency, only %u\n",
			   nv_diy_cnt, diy_idx);
		return -E_CPNV_NV_FORMAT;
	}

	*next_pos_out = pos + need_bytes;
	return 0;
}

static uint32_t cpnv_apply_device_record(const uint8_t *nv_buf, uint32_t pos,
					 struct cpnv_device_profile_list *list)
{
	uint64_t dh = 0;
	uint32_t nv_prof_cnt;
	uint32_t nv_diy_cnt;
	uint16_t diy_base_volt[CPNV_MAX_DIY_PROFILE_NUM];
	uint16_t diy_freq_mhz[CPNV_MAX_DIY_PROFILE_NUM];
	uint32_t diy_idx = 0;
	uint32_t base_idx = 0;
	uint32_t j;

	if (!cpnv_buf_get_le64(nv_buf, CPNV_ACTIVE_NV_SIZE, pos, &dh))
		return CPNV_ACTIVE_NV_SIZE;

	nv_prof_cnt = (uint32_t)((dh >> CPNV_DEV_HDR_PROF_CNT_SHIFT) &
				 CPNV_DEV_HDR_PROF_CNT_MASK);
	nv_diy_cnt = (uint32_t)((dh >> CPNV_DEV_HDR_DIY_CNT_SHIFT) &
				CPNV_DEV_HDR_DIY_CNT_MASK);
	if (nv_prof_cnt > CPNV_MAX_PROFILE_NUM || nv_diy_cnt > CPNV_MAX_DIY_PROFILE_NUM)
		return CPNV_ACTIVE_NV_SIZE;

	for (j = 0; j < CPNV_MAX_DIY_PROFILE_NUM; j++) {
		diy_base_volt[j] = (uint16_t)((dh >> CPNV_DEV_HDR_BASE_VOLT_SHIFT(j)) &
					      CPNV_DEV_HDR_BASE_VOLT_MASK);
		if (!cpnv_buf_get_le16(nv_buf, CPNV_ACTIVE_NV_SIZE,
				       pos + CPNV_NV_DEV_HDR_SIZE + (j * 2U),
				       &diy_freq_mhz[j]))
			return CPNV_ACTIVE_NV_SIZE;
	}

	list->diy_new_profile_cnt = nv_diy_cnt;

	for (j = 0; j < nv_prof_cnt && j < CPNV_MAX_PROFILE_NUM; j++) {
		struct cpnv_profile_full *pf = &list->real_profiles[j];
		uint16_t pe = 0;
		bool is_mod;

		if (!cpnv_buf_get_le16(nv_buf, CPNV_ACTIVE_NV_SIZE,
				       pos + CPNV_NV_DEV_FIXED_SIZE + (j * 2U), &pe))
			return CPNV_ACTIVE_NV_SIZE;

		is_mod = (pe & CPNV_PROF_IS_MODIFIED_BIT) != 0;

		if (diy_idx < nv_diy_cnt && diy_idx < CPNV_MAX_DIY_PROFILE_NUM &&
		    pf->profile.freq != 0 && diy_freq_mhz[diy_idx] != 0 &&
		    pf->profile.freq == ((uint32_t)diy_freq_mhz[diy_idx] * CPNV_FREQ_ROUND_KHZ)) {
			pf->base_profile_id = CPNV_BASE_PROFILE_INVALID;
			pf->base_volt = diy_base_volt[diy_idx];
			diy_idx++;
		} else if (base_idx < CPNV_MAX_PROFILE_NUM) {
			list->base_profiles[base_idx] = pf->profile;
			pf->base_profile_id = (int32_t)base_idx;
			pf->base_volt = pf->profile.volt;
			base_idx++;
		}

		pf->need_test = false;
		pf->is_modified = is_mod;
		if (is_mod) {
			pf->profile.volt = (uint16_t)((pe >> CPNV_PROF_VOLT_SHIFT) &
						      CPNV_PROF_VOLT_MASK);
		}
	}

	list->base_profile_cnt = base_idx;
	return pos + CPNV_NV_DEV_OVERHEAD + (nv_prof_cnt * 2U);
}

int cpnv_parse_recover(struct cpnv_system *cpnv)
{
	uint8_t nv_buf[CPNV_ACTIVE_NV_SIZE];
	uint16_t sys_hdr;
	uint8_t nv_dev_cnt;
	bool oc_enable;
	uint8_t test_status;
	uint8_t efuse_sim;
	uint32_t pos;
	uint32_t d;
	int ret;

	memset(nv_buf, 0, sizeof(nv_buf));

	if (!cpnv || !cpnv->nv_ops.nv_read || cpnv->device_cnt == 0 ||
	    !cpnv->profile_lists || cpnv->device_cnt > CPNV_NV_MAX_DEV_CNT) {
		CPNV_ERROR("cpnv_parse: CPNV system not ready\n");
		return -EINVAL;
	}

	ret = cpnv->nv_ops.nv_read(nv_buf, CPNV_ACTIVE_NV_SIZE);
	if (ret != 0) {
		CPNV_ERROR("cpnv_parse: NV read data failed, ret = %d\n", ret);
		return ret < 0 ? ret : -EIO;
	}

	sys_hdr = cpnv_get_le16(nv_buf);
	nv_dev_cnt = (uint8_t)((sys_hdr >> CPNV_SYS_DEV_CNT_SHIFT) & CPNV_SYS_DEV_CNT_MASK);
	if (nv_dev_cnt != cpnv->device_cnt) {
		CPNV_ERROR("cpnv_parse: nv invalid, device cnt\n");
		CPNV_ERROR("cpnv_parse: parse data failed, firmware not support, reset NV\n");
		return -E_CPNV_NV_FORMAT;
	}

	if (sys_hdr & CPNV_SYS_NEED_TEST_BIT) {
		CPNV_ERROR("cpnv_parse: System Need test, firmware not support CPNV\n");
		CPNV_ERROR("cpnv_parse: parse data failed, firmware not support, reset NV\n");
		return -E_CPNV_NV_FORMAT;
	}

	oc_enable = (sys_hdr & CPNV_SYS_OC_ENABLE_BIT) != 0;
	test_status = (uint8_t)((sys_hdr >> CPNV_SYS_TEST_STATUS_SHIFT) &
				CPNV_SYS_TEST_STATUS_MASK);
	efuse_sim = (uint8_t)((sys_hdr >> CPNV_SYS_EFUSE_SIM_SHIFT) &
			      CPNV_SYS_EFUSE_SIM_MASK);

	if (!oc_enable) {
		cpnv->status.overclock_enable = false;
		cpnv->status.test_status = test_status;
		cpnv->status.efuse_sim = efuse_sim;
		CPNV_INFO("cpnv_parse: OC not enable, exit parse NV\n");
		return CPNV_DIY_NOT_ENABLE;
	}

	/* Atomic pre-validation pass: reject corrupt NV before mutating any device state */
	pos = CPNV_NV_SYS_HDR_SIZE;
	for (d = 0; d < cpnv->device_cnt; d++) {
		uint32_t next_pos = pos;

		ret = cpnv_validate_device_record(nv_buf, pos, &cpnv->profile_lists[d],
						  &next_pos);
		if (ret != 0) {
			CPNV_ERROR("cpnv_parse: Parse device %u Failed\n", d + 1U);
			CPNV_ERROR("cpnv_parse: parse data failed, firmware not support, reset NV\n");
			return ret;
		}
		pos = next_pos;
	}

	if (!cpnv->nv_ops.nv_write) {
		CPNV_ERROR("cpnv_parse: CPNV system not ready\n");
		return -EINVAL;
	}

	ret = cpnv_backup(cpnv);
	if (ret != 0) {
		CPNV_ERROR("cpnv_parse: Backup Failed, %d\n", ret);
		return ret;
	}

	/* Commit validated state only after backup succeeds (strictly atomic) */
	cpnv->status.overclock_enable = true;
	cpnv->status.test_status = test_status;
	cpnv->status.efuse_sim = efuse_sim;

	pos = CPNV_NV_SYS_HDR_SIZE;
	for (d = 0; d < cpnv->device_cnt; d++)
		pos = cpnv_apply_device_record(nv_buf, pos, &cpnv->profile_lists[d]);

	CPNV_INFO("cpnv_parse: Enable DIY Frequency Scaling\n");
	return 0;
}

int cpnv_update(struct cpnv_system *cpnv)
{
	uint8_t nv_buf[CPNV_ACTIVE_NV_SIZE];
	uint16_t sys_hdr;
	uint32_t pos = CPNV_NV_SYS_HDR_SIZE;
	uint32_t d;

	memset(nv_buf, 0, sizeof(nv_buf));

	if (!cpnv || !cpnv->nv_ops.nv_write || cpnv->device_cnt == 0 ||
	    !cpnv->profile_lists || cpnv->device_cnt > CPNV_NV_MAX_DEV_CNT) {
		CPNV_ERROR("cpnv_parse: CPNV system not ready\n");
		return -EINVAL;
	}

	sys_hdr = (uint16_t)(((uint32_t)(cpnv->device_cnt & CPNV_SYS_DEV_CNT_MASK)
			      << CPNV_SYS_DEV_CNT_SHIFT) |
			     ((uint32_t)(cpnv->status.efuse_sim & CPNV_SYS_EFUSE_SIM_MASK)
			      << CPNV_SYS_EFUSE_SIM_SHIFT));

	for (d = 0; d < cpnv->device_cnt; d++) {
		const struct cpnv_device_profile_list *list = &cpnv->profile_lists[d];
		uint32_t prof_cnt = list->all_profile_cnt;
		uint32_t diy_cnt = list->diy_new_profile_cnt;
		uint32_t rec_len;
		uint64_t dh;
		uint16_t diy_base_volt[CPNV_MAX_DIY_PROFILE_NUM] = { 0, 0, 0 };
		uint32_t diy_idx = 0;
		uint32_t j;
		uint32_t tail_off;

		if (prof_cnt > CPNV_MAX_PROFILE_NUM) {
			CPNV_ERROR("cpnv_parse: nv invalid, device %u profile cnt %u > %u\n",
				   list->device_id, prof_cnt, CPNV_MAX_PROFILE_NUM);
			return -EINVAL;
		}
		if (diy_cnt > CPNV_MAX_DIY_PROFILE_NUM) {
			CPNV_ERROR("cpnv_parse: diy frequencys too much\n");
			return -EINVAL;
		}
		if (list->device_id > CPNV_DEV_HDR_ID_MASK)
			return -EINVAL;

		rec_len = CPNV_NV_DEV_OVERHEAD + (prof_cnt * 2U);
		if (pos > CPNV_ACTIVE_NV_SIZE || rec_len > (CPNV_ACTIVE_NV_SIZE - pos)) {
			CPNV_ERROR("cpnv_parse: buffer size %lu < %u\n",
				   (unsigned long)CPNV_ACTIVE_NV_SIZE, pos + rec_len);
			return -E_CPNV_NO_SPACE;
		}

		dh = ((uint64_t)list->device_id & CPNV_DEV_HDR_ID_MASK) |
		     (((uint64_t)prof_cnt & CPNV_DEV_HDR_PROF_CNT_MASK)
		      << CPNV_DEV_HDR_PROF_CNT_SHIFT) |
		     (((uint64_t)diy_cnt & CPNV_DEV_HDR_DIY_CNT_MASK)
		      << CPNV_DEV_HDR_DIY_CNT_SHIFT) |
		     ((uint64_t)CPNV_NV_DEV_MAGIC << CPNV_DEV_HDR_MAGIC_SHIFT);

		for (j = 0; j < prof_cnt && j < CPNV_MAX_PROFILE_NUM; j++) {
			const struct cpnv_profile_full *pf = &list->real_profiles[j];
			uint16_t pe;
			bool added = profile_is_added(pf);

			if (pf->profile.volt > CPNV_NV_VOLT_MAX ||
			    (pf->is_modified && pf->profile.volt == 0)) {
				CPNV_ERROR("cpnv_parse: nv invalid, device %u profile_id %u freq %u volt %u\n",
					   list->device_id, j, pf->profile.freq, pf->profile.volt);
				return -EINVAL;
			}

			pe = (uint16_t)(((uint32_t)pf->profile.volt & CPNV_PROF_VOLT_MASK)
					<< CPNV_PROF_VOLT_SHIFT);
			if (added)
				pe |= CPNV_PROF_IS_ADDED_BIT;
			if (pf->is_modified) {
				pe |= CPNV_PROF_IS_MODIFIED_BIT;
				sys_hdr |= CPNV_SYS_OC_ENABLE_BIT;
				dh |= CPNV_DEV_HDR_MODIFIED_BIT;
			}
			if (pf->need_test) {
				pe |= CPNV_PROF_NEED_TEST_BIT;
				sys_hdr |= CPNV_SYS_NEED_TEST_BIT;
			}
			if (!cpnv_nv_wr16(nv_buf, CPNV_ACTIVE_NV_SIZE,
					  pos + CPNV_NV_DEV_FIXED_SIZE + (j * 2U), pe))
				return -E_CPNV_NO_SPACE;

			if (added) {
				uint32_t freq_mhz = pf->profile.freq / CPNV_FREQ_ROUND_KHZ;

				if (diy_idx >= CPNV_MAX_DIY_PROFILE_NUM) {
					CPNV_ERROR("cpnv_parse: diy frequencys too much\n");
					return -EINVAL;
				}
				if (freq_mhz == 0 || freq_mhz > CPNV_NV_FREQ_MHZ_MAX ||
				    pf->base_volt == 0 ||
				    pf->base_volt > CPNV_NV_VOLT_MAX) {
					CPNV_ERROR("cpnv_parse: Input profile error, f %u, v %u\n",
						   pf->profile.freq, pf->base_volt);
					return -EINVAL;
				}
				diy_base_volt[diy_idx] = (uint16_t)pf->base_volt;
				if (!cpnv_buf_put_le16(nv_buf, CPNV_ACTIVE_NV_SIZE,
						       pos + CPNV_NV_DEV_HDR_SIZE + (diy_idx * 2U),
						       (uint16_t)freq_mhz))
					return -E_CPNV_NO_SPACE;
				diy_idx++;
			}
		}

		if (diy_idx != diy_cnt) {
			CPNV_ERROR("cpnv_parse: diy frequencys too much\n");
			return -EINVAL;
		}

		for (j = 0; j < CPNV_MAX_DIY_PROFILE_NUM; j++) {
			dh |= ((uint64_t)diy_base_volt[j] & CPNV_DEV_HDR_BASE_VOLT_MASK)
			      << CPNV_DEV_HDR_BASE_VOLT_SHIFT(j);
		}
		if (!cpnv_buf_put_le64(nv_buf, CPNV_ACTIVE_NV_SIZE, pos, dh))
			return -E_CPNV_NO_SPACE;
		tail_off = pos + rec_len - 1U;
		if (tail_off >= CPNV_ACTIVE_NV_SIZE)
			return -E_CPNV_NO_SPACE;
		nv_buf[tail_off] = 0;
		pos += rec_len;
	}

	cpnv_put_le16(nv_buf, sys_hdr);

	CPNV_INFO("cpnv_parse: CPNV update\n");
	{
		int ret = cpnv->nv_ops.nv_write(nv_buf, CPNV_ACTIVE_NV_SIZE);

		if (ret != 0)
			return ret < 0 ? ret : -EIO;
	}
	return 0;
}
