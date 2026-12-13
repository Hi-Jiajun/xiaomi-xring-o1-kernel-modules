#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static Contract & Safety-Guard Gate for XRING O1 K-6.5b-Batch3B
(Memory/Storage/RPMB/SMMU + Millet/Miev/Net/USB Gadget + MCA Core & Power).

Verifies Linux 6.18.32-4k porting invariants, Kbuild hygiene across all 22
build units (38 .ko modules), OS4 Kconfig parity flags, Batch3A tail fixes,
inventory consistency, and adversarial review security/lifecycle fixes.
Includes negative-mutation --self-test proving every rule catches regressions.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

KBUILDS_CHECKED = [
    # SG1: Memory / Storage / RPMB / SMMU (6)
    "sibling-recovered/vili-r-oss/drivers/misc/Kbuild",
    "xiaomi-modules/mi_dynamic_readahead/Kbuild",
    "xring-modules/drivers/rpmb/Kbuild",
    "sibling-recovered/zeus-s-oss/drivers/misc/mi-memory/Makefile",
    "sibling-recovered/sheng-u-oss/drivers/staging/mi-perf/mi_mempool/Makefile",
    "xring-modules/drivers/smmu/Kbuild",
    # SG2: Millet / Miev / Migt / Net / USB Gadget (8)
    "sibling-recovered/yupei-w-oss/drivers/staging/miev/Makefile",
    "xring-modules/drivers/migt/Kbuild",
    "xring-modules/drivers/mihw/millet/Makefile",
    "xiaomi-modules/mi_net/ftun/Kbuild",
    "xiaomi-modules/mi_net/miicmpfilter/Kbuild",
    "xiaomi-modules/mi_net/minet/Kbuild",
    "xiaomi-modules/mi_net/slm/Kbuild",
    "sibling-recovered/shuntian-x-oss/drivers/usb/gadget/function/Kbuild",
    # SG3: MCA Core & Power (8)
    "xiaomi-modules/mca/mca_common/Kbuild",
    "xiaomi-modules/mca/mca_strategy/Kbuild",
    "xiaomi-modules/mca/mca_protocol/Kbuild",
    "xiaomi-modules/mca/mca_protocol/protocol_qc/Kbuild",
    "xiaomi-modules/mca/mca_business/business_misc/Kbuild",
    "xiaomi-modules/mca/mca_platform/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/boost_ic/hl7603/Kbuild",
    "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/Kbuild",
]

SOURCE_FILES = [
    "scripts/generate_k65b_inventory.py",
    "scripts/build_k65b_b3b_batch_618.py",
    "xiaomi-modules/vendor_stability/dump_display/dump_display.c",
    "xiaomi-modules/touch_driver/o2/tcm/synaptics_touchcom_core_dev.h",
    "sibling-recovered/vili-r-oss/drivers/misc/hwid.c",
    "xiaomi-modules/mi_dynamic_readahead/dynamic_readahead.c",
    "sibling-recovered/sheng-u-oss/drivers/staging/mi-perf/mi_mempool/mi_mempool.c",
    "xring-modules/drivers/smmu/xring_smmuv3.c",
    "xring-modules/drivers/smmu/xring_smmu_debugfs.c",
    "xring-modules/drivers/rpmb/core.c",
    "xring-modules/drivers/rpmb/cdev.c",
    "sibling-recovered/yupei-w-oss/drivers/staging/miev/midevice.c",
    "sibling-recovered/zeus-s-oss/drivers/misc/mi-memory/mi_ufs_info.c",
    "sibling-recovered/zeus-s-oss/drivers/misc/mi-memory/mem_interface.c",
    "xring-modules/drivers/mihw/millet/millet_core.c",
    "xring-modules/drivers/mihw/millet/millet_hs.c",
    "xring-modules/drivers/mihw/millet/millet_binder.c",
    "xring-modules/drivers/mihw/millet/millet_pkg.c",
    "xiaomi-modules/mi_net/minet/minet_nl.c",
    "xiaomi-modules/mi_net/minet/minet_core.c",
    "xiaomi-modules/mi_net/miicmpfilter/miicmpfilter_core.c",
    "xiaomi-modules/mi_net/slm/stats.c",
    "xiaomi-modules/mi_net/ftun/ftun_main.c",
    "xiaomi-modules/mi_net/ftun/ftun_sw.c",
    "sibling-recovered/shuntian-x-oss/drivers/usb/gadget/function/xm_usb_pri_interface.c",
    "xiaomi-modules/mca/include/mca/common/mca_sysfs.h",
    "xiaomi-modules/mca/include/mca/platform/platform_sc6601a_cid_class.h",
    "xiaomi-modules/mca/mca_common/mca_sysfs.c",
    "xiaomi-modules/mca/mca_common/mca_event.c",
    "xiaomi-modules/mca/mca_common/mca_voter.c",
    "xiaomi-modules/mca/mca_common/mca_log.c",
    "xiaomi-modules/mca/mca_common/mca_charge_interface.c",
    "xiaomi-modules/mca/mca_common/mca_xring_panel.c",
    "xiaomi-modules/mca/mca_platform/mca_platform_loadsw_class.c",
    "xiaomi-modules/mca/mca_hardware_ic/boost_ic/hl7603/hl7603.c",
    "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_cid.c",
    "tests/qemu/run_qemu_k65b_b3b_gate.py",
]


def load_files(root: Path, overrides: dict[str, str] | None = None) -> dict[str, str]:
    out: dict[str, str] = {}
    for rel in sorted(set(KBUILDS_CHECKED + SOURCE_FILES)):
        if overrides and rel in overrides:
            out[rel] = overrides[rel]
        else:
            p = root / rel
            out[rel] = p.read_text(encoding="utf-8", errors="replace") if p.is_file() else ""
    return out


def evaluate_contracts(root: Path, overrides: dict[str, str] | None = None) -> list[tuple[str, str]]:
    files = load_files(root, overrides)
    violations: list[tuple[str, str]] = []

    def req(code: str, cond: bool, msg: str) -> None:
        if not cond:
            violations.append((code, msg))

    # --- R1: Kbuild / Makefile hygiene across all 22 Batch3B build units ---
    req("R1_KBUILD_COUNT_22", len(KBUILDS_CHECKED) == 22, "Must check all 22 Batch3B Kbuilds")
    for kb in KBUILDS_CHECKED:
        txt = files[kb]
        req("R1_KBUILD_EXISTS", bool(txt.strip()), f"{kb} must exist and be non-empty")
        req("R1_KBUILD_NO_INCOMPAT_PTR", "-Wno-incompatible-pointer-types" not in txt,
            f"{kb} must not silence -Wincompatible-pointer-types")
        req("R1_KBUILD_NO_IMPLICIT_DECL", "-Wno-implicit-function-declaration" not in txt,
            f"{kb} must not silence -Wimplicit-function-declaration")
        req("R1_KBUILD_NO_UNCOND_WNO_ERROR",
            not re.search(r"(?:^|\s)-Wno-error(?:\s|$)", txt),
            f"{kb} must not pass unconditional -Wno-error")
        req("R1_KBUILD_NO_LDFLAGS_STRIP",
            not re.search(r"ldflags-y\s*[:+]?=\s*.*(?:-s\b|--strip-all)", txt),
            f"{kb} must not strip symbol tables via ldflags-y")

    req("R1_MINET_NO_DOTSLASH", "./minet_" not in files["xiaomi-modules/mi_net/minet/Kbuild"],
        "minet/Kbuild must omit ./ prefixes so Kbuild defines -DMODULE")
    req("R1_MIICMP_NO_DOTSLASH", "./miicmpfilter_" not in files["xiaomi-modules/mi_net/miicmpfilter/Kbuild"],
        "miicmpfilter/Kbuild must omit ./ prefixes so Kbuild defines -DMODULE")
    req("R1_MCA_COMMON_SELECTORS",
        "CONFIG_MCA_WORKQUEUE_ONLY" in files["xiaomi-modules/mca/mca_common/Kbuild"]
        and "CONFIG_MCA_SYSFS_ONLY" in files["xiaomi-modules/mca/mca_common/Kbuild"]
        and "CONFIG_MCA_CHARGE_IF_ONLY" in files["xiaomi-modules/mca/mca_common/Kbuild"],
        "mca_common/Kbuild must expose both B3A CONFIG_MCA_WORKQUEUE_ONLY and B3B selectors")

    # --- R2: Inventory & Builder OS4 Kconfig Parity ---
    inv = files["scripts/generate_k65b_inventory.py"]
    req("R2_INV_BATCH3B_SPLIT",
        "K65b_Batch3B" in inv and "K65b_Batch3C_Rest" in inv
        and "Blocked_Missing_UFS_FFU_FW" in inv,
        "generate_k65b_inventory.py must define K65b_Batch3B and K65b_Batch3C_Rest")

    bld = files["scripts/build_k65b_b3b_batch_618.py"]
    req("R2_BLD_GATES_PRESENT",
        "--unified-b1b2b3a3b" in bld and "scan_ubsan_brk_551e" in bld
        and "audit_os4_symbol_parity" in bld and "--btf-compare" in bld,
        "build_k65b_b3b_batch_618.py must implement unified-b1b2b3a3b, brk #0x551e, OS4 parity, and BTF compare")
    req("R2_BLD_SUBPMIC_TCPC_FLAGS",
        "-DCONFIG_TCPC_CLASS=1 -DCONFIG_USB_POWER_DELIVERY=1" in bld,
        "subpmic_sc6601a_cid must define -DCONFIG_TCPC_CLASS=1 -DCONFIG_USB_POWER_DELIVERY=1")
    req("R2_BLD_SMMU_DOMAIN_SHARE",
        "CONFIG_XRING_SMMU_DOMAIN_SHARE=y" in bld and "-DCONFIG_XRING_SMMU_DOMAIN_SHARE=1" in bld,
        "xring_smmu must enable CONFIG_XRING_SMMU_DOMAIN_SHARE matching OS4")
    req("R2_BLD_MIEV_AND_RPMB_FLAGS",
        "-DCONFIG_MIEV_MODULE=1" in bld and "-DCONFIG_XRING_RPMB_INTF_DEV=1" in bld,
        "miev and xr_rpmb must pass their OS4 feature macros in EXTRA_CFLAGS")

    # --- R3: SG1 Memory/Storage/RPMB/SMMU + B3A Tail Fixes ---
    dd = files["xiaomi-modules/vendor_stability/dump_display/dump_display.c"]
    req("R3_B3A_TAIL_DUMP_FINGERPRINT",
        "EXPORT_SYMBOL(dump_fingerprint);" in dd and "dump_fingerprint[128]" in dd,
        "dump_display must export char dump_fingerprint[128] (OS4 CRC 0xad3655bd)")
    syna_h = files["xiaomi-modules/touch_driver/o2/tcm/synaptics_touchcom_core_dev.h"]
    req("R3_B3A_TAIL_SYNA_CRC6_MASK",
        "crc6_table[(r >> 4) & 0x0F]" in syna_h or "crc6_table[(r >> 4) & 0x0f]" in syna_h,
        "synaptics_tcm2 syna_tcm_crc6 must mask nibble index to eliminate UBSAN brk #0x551e")
    hwid = files["sibling-recovered/vili-r-oss/drivers/misc/hwid.c"]
    req("R3_HWID_INIT_RETURN_AND_PUT",
        "return 0;\n\nsys_fail:" in hwid and "kobject_put(hwid_kobj);" in hwid,
        "hwid_module_init must return 0 on success and balance kobject ref via kobject_put")
    req("R3_HWID_GET_HW_VERSION",
        "EXPORT_SYMBOL(get_hw_version);" in hwid and "module_param(hwversion, charp, 0444);" in hwid,
        "hwid must export get_hw_version() with hwversion charp param for xr_isp parity")
    req("R3_DRA_TP_SYNC",
        "tracepoint_synchronize_unregister();" in files["xiaomi-modules/mi_dynamic_readahead/dynamic_readahead.c"],
        "dynamic_readahead exit must call tracepoint_synchronize_unregister()")
    mp = files["sibling-recovered/sheng-u-oss/drivers/staging/mi-perf/mi_mempool/mi_mempool.c"]
    req("R3_MEMPOOL_TP_SYNC",
        "tracepoint_synchronize_unregister();" in mp,
        "mi_mempool exit must call tracepoint_synchronize_unregister()")
    req("R3_MEMPOOL_THRESHOLD_OVERFLOW",
        "kstrtouint(buf, 0, &val)" in mp and "val > 65536U" in mp and "sysfs_emit_at(" in mp,
        "mi_mempool must prevent signed 32-bit threshold overflow and use sysfs_emit_at")
    req("R3_SMMU_NO_MODULE_EXIT",
        not re.search(r"^\s*module_exit\s*\(", files["xring-modules/drivers/smmu/xring_smmuv3.c"], re.M),
        "xring_smmu must omit module_exit because android_rvh_iommu_setup_dma_ops cannot be unregistered")
    smmu_dbg = files["xring-modules/drivers/smmu/xring_smmu_debugfs.c"]
    req("R3_SMMU_DBG_BOUNDS",
        "len >= sizeof(cmd)" in smmu_dbg and "*para_num >= SMMU_INFO_MAX" in smmu_dbg
        and "g_smmu_info_num >= SMMU_INFO_MAX" in smmu_dbg and "debugfs_remove_recursive(" in smmu_dbg,
        "xring_smmu_debugfs must enforce NUL room, param cap, info_num cap, and recursive removal")
    rpmb_core = files["xring-modules/drivers/rpmb/core.c"]
    req("R3_RPMB_IDA_618",
        "ida_alloc(" in rpmb_core and "ida_free(" in rpmb_core and "ida_simple_" not in rpmb_core,
        "xr_rpmb core must use Linux 6.18 ida_alloc/ida_free")
    rpmb_cdev = files["xring-modules/drivers/rpmb/cdev.c"]
    req("R3_RPMB_ZERO_AND_SENSITIVE",
        rpmb_cdev.count("kzalloc(") >= 8
        and rpmb_cdev.count("if (!ret && copy_to_user(") == 4
        and rpmb_cdev.count("kfree_sensitive(") >= 12,
        "xr_rpmb cdev ioctls must kzalloc, gate copy_to_user on !ret, and kfree_sensitive buffers")
    mi_ufs = files["sibling-recovered/zeus-s-oss/drivers/misc/mi-memory/mi_ufs_info.c"]
    mi_mem_if = files["sibling-recovered/zeus-s-oss/drivers/misc/mi-memory/mem_interface.c"]
    req("R3_MI_MEMORY_UFS_REFCOUNT",
        '"ufshcd"' in mi_ufs and "scsi_device_put(ufs_sdev);" in mi_ufs
        and "static struct scsi_device *sdev" not in mi_ufs
        and "!hba || !hba->dev" in mi_mem_if,
        "mi_memory must validate hostt->proc_name == ufshcd, hold scsi_device ref across dump, and check hba->dev")

    # --- R4: SG2 Millet / Miev / Net / USB Gadget ---
    miev = files["sibling-recovered/yupei-w-oss/drivers/staging/miev/midevice.c"]
    req("R4_MIEV_GUARDS",
        "kfifo_out_peek(" in miev
        and "in_task() && !irqs_disabled() && !in_atomic()" in miev
        and "if (!try_module_get(THIS_MODULE))" in miev
        and "if (!READ_ONCE(bInited))" in miev
        and "if (p_wk != NULL && p_wk->msg == NULL)" in miev,
        "miev must check kfifo_out_peek short read, atomic context, try_module_get, locked bInited, and null msg slot reset")
    mc = files["xring-modules/drivers/mihw/millet/millet_core.c"]
    req("R4_MILLET_NL_AND_UBSAN",
        "skb->len < nlh->nlmsg_len" in mc
        and "READ_ONCE(payload->owner)" in mc
        and "struct millet_data data = { 0 };" in mc
        and "kstrtoint_from_user(" in mc
        and "spin_lock_init(&millet_sk.mod[i].lock);" in mc,
        "millet_core must check skb->len, cache owner (no brk #0x551e), zero stack data, use kstrtoint_from_user, and init spinlocks")
    req("R4_MILLET_CORE_SRCU_AND_SOCK",
        "synchronize_srcu(&millet_hook_srcu);" in mc
        and "nl_sk = READ_ONCE(sk->sock);" in mc
        and "if (!nl_sk)" in mc
        and "spin_lock_init(&millet_sk.mod[type].lock);" not in mc,
        "millet_core must synchronize hook teardown with SRCU, check sk->sock, and avoid re-initializing live spinlocks")
    mhs = files["xring-modules/drivers/mihw/millet/millet_hs.c"]
    req("R4_MILLET_HS_ZERO_STACK",
        "struct millet_data data = { 0 };" in mhs,
        "millet_hs hs_recv_hook must zero-initialize stack struct millet_data before netlink send")
    mbnd = files["xring-modules/drivers/mihw/millet/millet_binder.c"]
    req("R4_MILLET_BINDER_SRC_GUARD",
        mbnd.count("if (unlikely(!dst || !src))") == 4,
        "millet_binder hooks must guard both dst and src against NULL before get_task_struct")
    mpkg = files["xring-modules/drivers/mihw/millet/millet_pkg.c"]
    req("R4_MILLET_PKG_ZERO_STACK",
        mpkg.count("struct millet_data data = { 0 };") == 2
        and mpkg.rfind("nf_unregister_net_hooks(") < mpkg.rfind("unregister_millet_hook(PKG_TYPE);"),
        "millet_pkg must zero stack struct millet_data and unregister netfilter hooks before millet hook")
    mnl = files["xiaomi-modules/mi_net/minet/minet_nl.c"]
    req("R4_MINET_PASS_NLA_LEN",
        "nla_len(opt_attrs[MINET_ATTR_COMMON])" in mnl,
        "minet_nl must pass nla_len to minet_set_app")
    mcore = files["xiaomi-modules/mi_net/minet/minet_core.c"]
    req("R4_MINET_BOUNDS_AND_EXIT",
        "len < sizeof(set_app)" in mcore and "sa->cnt > max_uids" in mcore
        and "struct_size(nf, afi, max_cnt)" in mcore
        and mcore.rfind("kthread_stop(") < mcore.rfind("minet_nl_finit();")
        and mcore.rfind("minet_nl_finit();") < mcore.rfind("kfree(g_minet);")
        and "if (kthread_should_stop())" in mcore,
        "minet_core must validate nla_len/cnt, use struct_size, stop kthread before minet_nl_finit, and exit loop promptly")
    icmp = files["xiaomi-modules/mi_net/miicmpfilter/miicmpfilter_core.c"]
    req("R4_MIICMP_SAFE_PARSE_AND_LOCK",
        "skb_header_pointer(" in icmp and 'strcmp(interface, "wlan0")' in icmp
        and "DEFINE_MUTEX(miicmpfilter_lock)" in icmp
        and "static char unreached_ip" not in icmp
        and "net_exiting" in icmp
        and icmp.rfind("nf_unregister_net_hooks(") < icmp.rfind("unregister_genl_family("),
        "miicmpfilter must use skb_header_pointer, exact strcmp, mutex lock, net_exiting guard, and unregister nf before genl")
    sla = files["xiaomi-modules/mi_net/slm/stats.c"]
    req("R4_SLA_NO_ATOMIC_PROC_REMOVE",
        "list_splice_init(&sla_iface_list, &dead_list);" in sla
        and "!count || count >= CONFIG_CMD_MAX" in sla
        and ".proc_release = single_release" in sla
        and sla.rfind("proc_remove(config_file);") < sla.rfind("nf_unregister_net_hooks(")
        and sla.rfind("nf_unregister_net_hooks(") < sla.rfind("sla_stats_disable_locked(true);")
        and sla.rfind("sla_stats_disable_locked(true);") < sla.rfind("proc_remove(sla_dir);")
        and "vma->vm_pgoff != 0 || size == 0 || size > PAGE_ALIGN(STATS_BUF_SIZE)" in sla
        and "PAGE_SHARED" not in sla
        and "struct sla_mmap_buf" in sla
        and "sla_valid_iface_name(" in sla
        and "spin_lock_irqsave(&list_spin_lock" in sla,
        "sla must enforce config_file->nf_unreg->drain->sla_dir deinit order, mmap bounds/prot, kref buf, iface validation, and irqsave list lock")
    ft_main = files["xiaomi-modules/mi_net/ftun/ftun_main.c"]
    ft_sw = files["xiaomi-modules/mi_net/ftun/ftun_sw.c"]
    req("R4_FTUN_KFREE_SENSITIVE",
        "kfree_sensitive(ctx->tx.iv)" in ft_main
        and "kfree_sensitive(tls_ctx->rx.iv)" in ft_sw
        and "len < 0 || ((size_t)len < sizeof(*conf_info))" in ft_main
        and "FMODE_PATH" in ft_sw and "FMODE_WRITE" in ft_sw,
        "ftun must release TLS IV with kfree_sensitive, reject negative optlen, and guard FIFO FMODE_PATH/FMODE_WRITE")
    xmusb = files["sibling-recovered/shuntian-x-oss/drivers/usb/gadget/function/xm_usb_pri_interface.c"]
    req("R4_XMUSB_UNLOCK_BEFORE_SYNC_CANCEL",
        "&dev->kref.refcount" in xmusb
        and xmusb.find("spin_unlock_irqrestore(&xm_dev_instance_lock, flags);", xmusb.find("put_xm_dev"))
        < xmusb.find("__xm_dev_instance_release(&dev->kref);", xmusb.find("put_xm_dev"))
        and not re.search(r"cancel_work(?:_sync)?\s*\(\s*&dev->hid_work\s*\)", xmusb)
        and "dev->release_work" in xmusb
        and "xm_send_uevent_safe(" in xmusb
        and "wLength > USB_COMP_EP0_BUFSIZ" in xmusb,
        "xm_usb_pri_interface must drop lock before release, never cancel uninit hid_work, defer atomic teardown, guard uevent device, and bound EP0 wLength")

    # --- R5: SG3 MCA Core & Power ---
    req("R5_MCA_SYSFS_ATTR_INT",
        "int sysfs_attr_name;" in files["xiaomi-modules/mca/include/mca/common/mca_sysfs.h"],
        "mca_sysfs_attr_info.sysfs_attr_name must be int to match OS4 0x20 ldr w8 and CRC")
    msys = files["xiaomi-modules/mca/mca_common/mca_sysfs.c"]
    req("R5_MCA_SYSFS_LINK_ROLLBACK",
        "sysfs_remove_group(&target_dev->kobj, group);\n\t\tput_device(dev);\n\t\treturn -1;" in msys
        and "attr_size <= 0" in msys and "size < 0" in msys
        and "dput(dir);" in msys
        and "g_mca_dbg_dir = NULL;" in msys
        and "g_mca_dbg_groups" in msys,
        "mca_sysfs must roll back group with put_device, release debugfs_lookup dentry ref, null ERR_PTR root, and free tracked attr_data")
    req("R5_MCA_CID_BOOL_RET",
        "bool (*get_cid_status)(bool *status, void *data);" in files["xiaomi-modules/mca/include/mca/platform/platform_sc6601a_cid_class.h"],
        "sc6601a_cid_ops.get_cid_status must return bool matching OS4 CRC 0x7fd67502")
    voter = files["xiaomi-modules/mca/mca_common/mca_voter.c"]
    req("R5_MCA_VOTER_CLEANUP",
        "votable_type < 0 || votable_type >= NUM_VOTABLE_TYPES" in voter
        and voter.count("list_del(&votable->list);") >= 4
        and "default:\n\t\trc = -EINVAL;\n\t\tgoto out;" in voter
        and "module_exit(mca_voter_exit);" in voter,
        "mca_voter must reject negative type, unlock votable on invalid type default, unlink on debugfs failure, and clean debug_root on exit")
    req("R5_MCA_LOG_INDEX_STRICT",
        "value >= MCA_LOG_BUFF_COUNT || value < 0" in files["xiaomi-modules/mca/mca_common/mca_log.c"],
        "mca_log must reject value == MCA_LOG_BUFF_COUNT (no off-by-one)")
    cif = files["xiaomi-modules/mca/mca_common/mca_charge_interface.c"]
    req("R5_MCA_CIF_GUARDS",
        "rd_len < 2" in cif and "sysfs_emit_at(" in cif and "strscpy(value_str" in cif and "strcpy(" not in cif,
        "mca_charge_interface must guard rd_len < 2, use sysfs_emit_at, and avoid unbounded strcpy")
    lsw = files["xiaomi-modules/mca/mca_platform/mca_platform_loadsw_class.c"]
    req("R5_MCA_LOADSW_BOUNDS",
        "val.intval" in lsw and "i >= MCA_LOADSW_MAX_NUM" in lsw
        and "dev_set_drvdata(loadsw->sysfs_dev[i], NULL);" in lsw
        and "sysfs_dev[j]" not in lsw,
        "mca_platform_loadsw_class must print val.intval and fix j==MAX OOB dev_set_drvdata")
    pnl = files["xiaomi-modules/mca/mca_common/mca_xring_panel.c"]
    req("R5_MCA_PANEL_LIFECYCLE",
        "g_panel = panel_dev;" in pnl and "panel_dev->notifier_cookie = cookie;" in pnl
        and "pnode = NULL;" in pnl and "IS_ERR_OR_NULL(panel_dev->notifier_cookie)" in pnl,
        "mca_xring_panel must publish g_panel, store notifier_cookie, and clear pnode after put")
    hl = files["xiaomi-modules/mca/mca_hardware_ic/boost_ic/hl7603/hl7603.c"]
    req("R5_HL7603_VAL_NULL_GUARD",
        "if (info->suport_hbm && val)" in hl
        and 'debugfs_lookup_and_remove("hl7603", dbg_root);' in hl
        and "ret |= hl7603_set_voltage_threshold" not in hl,
        "hl7603 must check val != NULL, bail on parse_dt failure, and remove debugfs entry in remove()")
    cid = files["xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_cid.c"]
    req("R5_SUBPMIC_CID_REMOVE_AND_RESUME",
        "atomic_read(&sc->removing)" in cid and "cancel_work_sync(&sc->cid_work);" in cid
        and "disable_irq(sc->irq);" in cid
        and "platform_class_buckchg_ops_cid_register(MAIN_BUCK_CHARGER, NULL, NULL);" in cid
        and "device_init_wakeup(sc->dev, false);" in cid
        and "dev_get_drvdata(dev)" in cid
        and all("to_i2c_client(" not in ln.split("/*")[0].split("//")[0] for ln in cid.splitlines()),
        "subpmic_sc6601a_cid must disable IRQ, unregister NULL ops, clear wakeup, interrupt wait loop on remove, and avoid bogus to_i2c_client")

    # --- R5 extra: mca_event fail-closed register/unregister & negative event_len guard ---
    mev = files["xiaomi-modules/mca/mca_common/mca_event.c"]
    req("R5_MCA_EVENT_FAIL_CLOSED",
        mev.count("if (type >= MCA_EVENT_TYPE_END || !nb)\n\t\treturn -EINVAL;") == 2
        and "n_data->event_len < 0 || n_data->event_len >= MCA_EVENT_NOTIFY_SIZE" in mev,
        "mca_event must reject invalid type/nb with -EINVAL and reject negative event_len before memcpy")

    # --- R6: QEMU Gate Strict Parsing & 13 Fault Patterns ---
    qgate = files["tests/qemu/run_qemu_k65b_b3b_gate.py"]
    req("R6_QEMU_13_FAULTS",
        all(f'"{k}"' in qgate for k in (
            "oops", "unhandled", "cfi", "bug", "kasan", "panic", "warn",
            "atomic_sleep", "refcount", "list_corrupt", "ubsan",
            "sym_crc_mismatch", "sym_unknown",
        )) and "re.compile(" in qgate and "issubset(" in qgate,
        "QEMU B3B gate must use strict regex module parsing, issubset(), and all 13 fault patterns")

    return violations


def run_self_test(root: Path) -> bool:
    base = load_files(root)
    mutations: list[tuple[str, str, str, str]] = [
        ("R1_KBUILD_NO_INCOMPAT_PTR", KBUILDS_CHECKED[0], "", "\nccflags-y += -Wno-incompatible-pointer-types\n"),
        ("R1_KBUILD_NO_IMPLICIT_DECL", KBUILDS_CHECKED[1], "", "\nccflags-y += -Wno-implicit-function-declaration\n"),
        ("R1_KBUILD_NO_UNCOND_WNO_ERROR", KBUILDS_CHECKED[2], "", "\nccflags-y += -Wno-error\n"),
        ("R1_KBUILD_NO_LDFLAGS_STRIP", KBUILDS_CHECKED[5], "", "\nldflags-y += --strip-all\n"),
        ("R1_MINET_NO_DOTSLASH", "xiaomi-modules/mi_net/minet/Kbuild", "minet_core.o", "./minet_core.o"),
        ("R1_MIICMP_NO_DOTSLASH", "xiaomi-modules/mi_net/miicmpfilter/Kbuild", "miicmpfilter_core.o", "./miicmpfilter_core.o"),
        ("R1_MCA_COMMON_SELECTORS", "xiaomi-modules/mca/mca_common/Kbuild", "CONFIG_MCA_WORKQUEUE_ONLY", "CONFIG_REMOVED"),
        ("R2_INV_BATCH3B_SPLIT", "scripts/generate_k65b_inventory.py", "K65b_Batch3C_Rest", "REMOVED"),
        ("R2_BLD_GATES_PRESENT", "scripts/build_k65b_b3b_batch_618.py", "scan_ubsan_brk_551e", "removed_fn"),
        ("R2_BLD_SUBPMIC_TCPC_FLAGS", "scripts/build_k65b_b3b_batch_618.py", "-DCONFIG_TCPC_CLASS=1 -DCONFIG_USB_POWER_DELIVERY=1", ""),
        ("R2_BLD_SMMU_DOMAIN_SHARE", "scripts/build_k65b_b3b_batch_618.py", "CONFIG_XRING_SMMU_DOMAIN_SHARE=y", ""),
        ("R2_BLD_MIEV_AND_RPMB_FLAGS", "scripts/build_k65b_b3b_batch_618.py", "-DCONFIG_MIEV_MODULE=1", ""),
        ("R3_B3A_TAIL_DUMP_FINGERPRINT", "xiaomi-modules/vendor_stability/dump_display/dump_display.c", "EXPORT_SYMBOL(dump_fingerprint);", ""),
        ("R3_B3A_TAIL_SYNA_CRC6_MASK", "xiaomi-modules/touch_driver/o2/tcm/synaptics_touchcom_core_dev.h", "& 0x0F", ""),
        ("R3_HWID_INIT_RETURN_AND_PUT", "sibling-recovered/vili-r-oss/drivers/misc/hwid.c", "return 0;\n\nsys_fail:", "sys_fail:"),
        ("R3_HWID_GET_HW_VERSION", "sibling-recovered/vili-r-oss/drivers/misc/hwid.c", "EXPORT_SYMBOL(get_hw_version);", ""),
        ("R3_DRA_TP_SYNC", "xiaomi-modules/mi_dynamic_readahead/dynamic_readahead.c", "tracepoint_synchronize_unregister();", ""),
        ("R3_MEMPOOL_TP_SYNC", "sibling-recovered/sheng-u-oss/drivers/staging/mi-perf/mi_mempool/mi_mempool.c", "tracepoint_synchronize_unregister();", ""),
        ("R3_MEMPOOL_THRESHOLD_OVERFLOW", "sibling-recovered/sheng-u-oss/drivers/staging/mi-perf/mi_mempool/mi_mempool.c", "val > 65536U", "0"),
        ("R3_SMMU_NO_MODULE_EXIT", "xring-modules/drivers/smmu/xring_smmuv3.c", "", "\nmodule_exit(arm_smmu_exit);\n"),
        ("R3_SMMU_DBG_BOUNDS", "xring-modules/drivers/smmu/xring_smmu_debugfs.c", "*para_num >= SMMU_INFO_MAX", "0"),
        ("R3_RPMB_IDA_618", "xring-modules/drivers/rpmb/core.c", "ida_alloc(", "ida_simple_get("),
        ("R3_RPMB_ZERO_AND_SENSITIVE", "xring-modules/drivers/rpmb/cdev.c", "kfree_sensitive(", "kfree("),
        ("R3_MI_MEMORY_UFS_REFCOUNT", "sibling-recovered/zeus-s-oss/drivers/misc/mi-memory/mi_ufs_info.c", '"ufshcd"', '"other"'),
        ("R4_MIEV_GUARDS", "sibling-recovered/yupei-w-oss/drivers/staging/miev/midevice.c", "if (!READ_ONCE(bInited))", "if (0)"),
        ("R4_MILLET_NL_AND_UBSAN", "xring-modules/drivers/mihw/millet/millet_core.c", "READ_ONCE(payload->owner)", "payload->owner"),
        ("R4_MILLET_CORE_SRCU_AND_SOCK", "xring-modules/drivers/mihw/millet/millet_core.c", "synchronize_srcu(&millet_hook_srcu);", ""),
        ("R4_MILLET_HS_ZERO_STACK", "xring-modules/drivers/mihw/millet/millet_hs.c", "struct millet_data data = { 0 };", "struct millet_data data;"),
        ("R4_MILLET_BINDER_SRC_GUARD", "xring-modules/drivers/mihw/millet/millet_binder.c", "if (unlikely(!dst || !src))", "if (unlikely(!dst))"),
        ("R4_MILLET_PKG_ZERO_STACK", "xring-modules/drivers/mihw/millet/millet_pkg.c", "struct millet_data data = { 0 };", "struct millet_data data;"),
        ("R4_MINET_PASS_NLA_LEN", "xiaomi-modules/mi_net/minet/minet_nl.c", "nla_len(opt_attrs[MINET_ATTR_COMMON])", "0"),
        ("R4_MINET_BOUNDS_AND_EXIT", "xiaomi-modules/mi_net/minet/minet_core.c", "if (kthread_should_stop())", "if (0)"),
        ("R4_MIICMP_SAFE_PARSE_AND_LOCK", "xiaomi-modules/mi_net/miicmpfilter/miicmpfilter_core.c", "net_exiting", "unused_flag"),
        ("R4_SLA_NO_ATOMIC_PROC_REMOVE", "xiaomi-modules/mi_net/slm/stats.c", "vma->vm_page_prot", "PAGE_SHARED"),
        ("R4_FTUN_KFREE_SENSITIVE", "xiaomi-modules/mi_net/ftun/ftun_main.c", "len < 0 || ((size_t)len < sizeof(*conf_info))", "len < sizeof(*conf_info)"),
        ("R4_XMUSB_UNLOCK_BEFORE_SYNC_CANCEL", "sibling-recovered/shuntian-x-oss/drivers/usb/gadget/function/xm_usb_pri_interface.c", "wLength > USB_COMP_EP0_BUFSIZ", "0"),
        ("R5_MCA_SYSFS_ATTR_INT", "xiaomi-modules/mca/include/mca/common/mca_sysfs.h", "int sysfs_attr_name;", "u8 sysfs_attr_name;"),
        ("R5_MCA_SYSFS_LINK_ROLLBACK", "xiaomi-modules/mca/mca_common/mca_sysfs.c", "dput(dir);", ""),
        ("R5_MCA_EVENT_FAIL_CLOSED", "xiaomi-modules/mca/mca_common/mca_event.c", "n_data->event_len < 0 || ", ""),
        ("R5_MCA_CID_BOOL_RET", "xiaomi-modules/mca/include/mca/platform/platform_sc6601a_cid_class.h", "bool (*get_cid_status)", "int (*get_cid_status)"),
        ("R5_MCA_VOTER_CLEANUP", "xiaomi-modules/mca/mca_common/mca_voter.c", "default:\n\t\trc = -EINVAL;\n\t\tgoto out;", "default:\n\t\treturn -EINVAL;"),
        ("R5_MCA_LOG_INDEX_STRICT", "xiaomi-modules/mca/mca_common/mca_log.c", "value >= MCA_LOG_BUFF_COUNT", "value > MCA_LOG_BUFF_COUNT"),
        ("R5_MCA_CIF_GUARDS", "xiaomi-modules/mca/mca_common/mca_charge_interface.c", "rd_len < 2", "rd_len == 0"),
        ("R5_MCA_LOADSW_BOUNDS", "xiaomi-modules/mca/mca_platform/mca_platform_loadsw_class.c", "val.intval", "val.boolval"),
        ("R5_MCA_PANEL_LIFECYCLE", "xiaomi-modules/mca/mca_common/mca_xring_panel.c", "g_panel = panel_dev;", ""),
        ("R5_HL7603_VAL_NULL_GUARD", "xiaomi-modules/mca/mca_hardware_ic/boost_ic/hl7603/hl7603.c", 'debugfs_lookup_and_remove("hl7603", dbg_root);', ""),
        ("R5_SUBPMIC_CID_REMOVE_AND_RESUME", "xiaomi-modules/mca/mca_hardware_ic/subpmic/xm_subpmic/subpmic_sc6601/subpmic_sc6601a_cid.c", "disable_irq(sc->irq);", ""),
        ("R6_QEMU_13_FAULTS", "tests/qemu/run_qemu_k65b_b3b_gate.py", '"atomic_sleep"', '"removed"'),
        ("R4_SLA_NO_ATOMIC_PROC_REMOVE", "xiaomi-modules/mi_net/slm/stats.c", "sla_stats_disable_locked(true);", ""),
        ("R4_XMUSB_UNLOCK_BEFORE_SYNC_CANCEL", "sibling-recovered/shuntian-x-oss/drivers/usb/gadget/function/xm_usb_pri_interface.c", "/* hid_work is never", "cancel_work_sync(&dev->hid_work); /*"),
    ]
    passed = 0
    for code, rel, old, new in mutations:
        src = base[rel]
        if old:
            mutated = src.replace(old, new)
        else:
            mutated = src + new
        viols = evaluate_contracts(root, {rel: mutated})
        codes = {v[0] for v in viols}
        if code in codes:
            passed += 1
        else:
            print(f"[SELFTEST FAIL] mutation did not trigger {code} on {rel} (got {sorted(codes)})", file=sys.stderr)
    print(f"K65B_B3B_CONTRACT_SELFTEST passed={passed}/{len(mutations)}")
    return passed == len(mutations)


def main() -> int:
    ap = argparse.ArgumentParser(description="Static contract gate for XRING O1 K-6.5b-Batch3B.")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    root = Path(args.repo_root).resolve()

    ok = True
    if args.self_test:
        ok = run_self_test(root) and ok
    viols = evaluate_contracts(root)
    print(f"K65B_B3B_CONTRACTS violations={len(viols)}")
    for c, m in viols:
        print(f"  [{c}] {m}", file=sys.stderr)
    return 0 if (ok and not viols) else 1


if __name__ == "__main__":
    raise SystemExit(main())
