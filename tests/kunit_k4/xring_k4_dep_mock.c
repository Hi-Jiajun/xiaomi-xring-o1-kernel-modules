// SPDX-License-Identifier: GPL-2.0-only
/*
 * QEMU-only mock provider of 5 external vendor_boot symbols (xr_dfx MDR + fbe ICE)
 * so unmodified production mitee.ko and xr_ufs.ko can be loaded and insmod/rmmod
 * stress-tested inside 4-core SMP QEMU Linux 6.18.32-4k.
 *
 * NEVER shipped in production k4_kos/. Compiling with CONFIG_MODVERSIONS=y also
 * verifies exact DWARF CRC parity against OS4.0.5.0 vendor-modules.symvers.
 */
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/types.h>

#include "dt-bindings/xring/platform-specific/common/mdr/include/mdr_pub.h"
#include "soc/xring/fbe_ca.h"

u32 mdr_register_exception(struct mdr_exception_info_s *e)
{
	return e ? (e->e_modid ? e->e_modid : 1U) : 0U;
}
EXPORT_SYMBOL(mdr_register_exception);

int mdr_register_module_ops(u64 coreid,
			    struct mdr_module_ops *ops,
			    struct mdr_register_module_result *retinfo)
{
	if (!ops || !retinfo)
		return -EINVAL;
	(void)coreid;
	return 0;
}
EXPORT_SYMBOL(mdr_register_module_ops);

int xring_ice_program_key(u32 cap_idx,
			  u32 index,
			  const u8 *wrapped_key,
			  u32 wrapped_key_size,
			  enum xring_ice_cipher_alg cipher_alg,
			  u32 data_unit_size)
{
	(void)cap_idx;
	(void)index;
	(void)wrapped_key;
	(void)wrapped_key_size;
	(void)cipher_alg;
	(void)data_unit_size;
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(xring_ice_program_key);

int xring_ice_evict_key(u32 index)
{
	(void)index;
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(xring_ice_evict_key);

int xring_derive_sw_secret(const u8 *wrapped_key,
			   u32 wrapped_key_size,
			   u8 *secret,
			   u32 *secret_size)
{
	(void)wrapped_key;
	(void)wrapped_key_size;
	(void)secret;
	(void)secret_size;
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(xring_derive_sw_secret);

static int __init xring_k4_dep_mock_init(void)
{
	return 0;
}

static void __exit xring_k4_dep_mock_exit(void)
{
}

module_init(xring_k4_dep_mock_init);
module_exit(xring_k4_dep_mock_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only test mock for xr_dfx MDR and fbe ICE exports");
