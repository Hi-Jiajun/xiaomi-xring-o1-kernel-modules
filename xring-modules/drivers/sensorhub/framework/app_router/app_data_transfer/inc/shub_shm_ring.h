/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SHUB_SHM_RING_H__
#define __SHUB_SHM_RING_H__

#include <linux/types.h>
#include <xring_o1_abi_contracts.h>

int shm_manager_init(void);
void shm_manager_uninit(void);
int shub_shm_get_manager_info(struct xring_shub_shm_manager *out);
bool shub_shm_has_packet(void);
int shub_shm_read_packet(u8 *out_buf, u32 out_cap, u32 *out_len);

#endif /* __SHUB_SHM_RING_H__ */
