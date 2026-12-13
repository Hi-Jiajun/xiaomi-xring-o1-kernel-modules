/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * XRING O1 (dijun / violin) 10-Domain Independent Binary ABI Contracts
 *
 * Dual-environment header (Linux 6.18 kernel + host C11 unit/ABI tests).
 * All byte sizes, field offsets, IOCTL encodings, and hardware register
 * definitions are anchored to OS4.0.5.0 disassembly and ARM DSU-120 TRM 102547.
 */
#ifndef _XRING_O1_ABI_CONTRACTS_H_
#define _XRING_O1_ABI_CONTRACTS_H_

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/ioctl.h>
#include <linux/build_bug.h>
#define XRING_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <sys/ioctl.h>
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;
#define XRING_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* =========================================================================
 * Domain 1: Display Pipeline (xring-drm.ko)
 * ========================================================================= */
struct xring_plane_ext_state {
	u32 layer_side;      /* +0x00 */
	u32 extender_mode;   /* +0x04 */
	u16 axi_id;          /* +0x08 */
	u16 reserved_0a;     /* +0x0a */
	u16 stripe_count;    /* +0x0c */
	u8  source_split_en; /* +0x0e */
	u8  protected_en;    /* +0x0f */
};

struct xring_crtc_ext_state {
	u64 bg_color;            /* +0x00 */
	u8  pu_cfg[8];           /* +0x08 */
	u8  wb_reserve_info[8];  /* +0x10 */
	u64 expect_present_time; /* +0x18 */
	u32 mixer_type;          /* +0x20 */
	u32 keep_power_on;       /* +0x24 */
	u16 lm_width;            /* +0x28 */
	u16 lm_height;           /* +0x2a */
	u8  reserved_tail[28];   /* +0x2c..+0x47 (total 72 B = 0x48) */
};

#define XRING_DPU_CMDLIST_USER_MAGIC   0x7b01ULL
#define XRING_DRM_IOCTL_DPU_DEBUG_CTRL 0x40106444U
#define XRING_DRM_IOCTL_DPU_HW_BLK_NUM 0xc0046445U
#define XRING_DRM_IOCTL_DPU_HW_BLK_INF 0xc0106446U
#define XRING_DRM_IOCTL_DPU_FENCE_NEW  0x40206447U
#define XRING_DRM_IOCTL_DPU_FENCE_SIG  0x40186448U
#define XRING_DRM_IOCTL_DPU_RESET_CTRL 0x40046449U

/* =========================================================================
 * Domain 2: VPU Codec (xring_vdec.ko / xring_venc.ko)
 * ========================================================================= */
#define XRING_VDEC_HW_BUILD_ID_VC9000D    0x1fdeU
#define XRING_VDEC_STATUS_POOL_TAIL_OFF   0x1fc000U
#define XRING_VDEC_STATUS_HW_BUILD_ID_OFF 0x4d4U
#define XRING_VDEC_SWREG_HW_BUILD_ID_IDX  309U
#define XRING_VDEC_IOCTL_RELEASE_OWNERS   0xc008762eU
#define XRING_VDEC_IOCTL_REMOVE_OWNER     0xc008762fU
#define XRING_VENC_IOCTL_CORE_REG_WR      0x40086b36U
#define XRING_VENC_CORE_TYPE_BITMASK      0x0c5fU
#define XRING_VENC_MAX_CORES              4U
#define XRING_VENC_MAX_TYPES              12U
#define XRING_VENC_MAX_REGS               16U

struct xring_vcmd_core_reg_wr_cfg {
	u32 id;       /* +0x00: < 4 */
	u32 type;     /* +0x04: < 12, valid bitmask 0x0c5f */
	u32 reg_num;  /* +0x08: < 16 */
	u32 reg_id;   /* +0x0c: 4-byte register index */
	u32 regs[16]; /* +0x10..+0x4f */
};

/* =========================================================================
 * Domain 3: DRM L1 / MITEE / xr_mem_s1
 * ========================================================================= */
#define XRING_TEE_LOGIN_REE_KERNEL        0x80000000U
#define XRING_SECMEM_CMD_ALLOC            6U
#define XRING_SECMEM_CMD_FREE             7U
#define XRING_SECMEM_HEAP_TUI_DISPLAY     0x1U
#define XRING_SECMEM_HEAP_SYSTEM          0x100U
#define XRING_SECMEM_TUI_SFD_HIGH_MASK    (0x7ULL << 60)
#define XRING_DMABUF_IOCTL_BASE_V2        0xc0405800U
#define XRING_DMABUF_IOCTL_LAST_V2        0xc0405805U

struct xr_dmabuf_helper_args_v2 {
	u64 sfd;          /* +0x00: upgraded from u32 to u64 */
	u64 dmabuf_fd;    /* +0x08 */
	u64 size;         /* +0x10 */
	u64 offset;       /* +0x18 */
	u32 heap_type;    /* +0x20 */
	u32 flags;        /* +0x24 */
	u64 aux[3];       /* +0x28..+0x3f (total 64 B = 0x40) */
};

/* =========================================================================
 * Domain 4: Audio ASoC / ADSP (xring_audio_asoc.ko)
 * ========================================================================= */
#define XRING_AUD_SHM_CAL_PHYS   0x49180000ULL
#define XRING_AUD_SHM_MBX_PHYS   0x49280000ULL
#define XRING_AUD_SHM_MBX_SIZE   0x4000U
#define XRING_AUD_CAL_IOCTL_DF   0xc00843dfU
#define XRING_AUD_CAL_IOCTL_E4   0xc00843e4U

struct xring_aud_msg_header {
	u16 msg_id;   /* +0x00 */
	u16 msg_len;  /* +0x02 */
	u32 seq;      /* +0x04 */
};

struct xring_aud_cal_context {
	u64 user_buf; /* +0x00 */
	u32 buf_len;  /* +0x08 */
	u32 cal_type; /* +0x0c */
	u32 scene_id; /* +0x10 */
	u32 port_id;  /* +0x14 */
	u64 reserved; /* +0x18 (total 32 B = 0x20) */
};

/* =========================================================================
 * Domain 5: System Suspend / 5-Coprocessor SHM (xring_sys_pm.ko, 0x43651800)
 * ========================================================================= */
#define XRING_SYS_PM_SCTRL_PHYS      0xE0009000ULL
#define XRING_SYS_PM_SHM_PHYS        0x43651800ULL
#define XRING_SYS_PM_SHM_SIZE        0x2800U
#define XRING_SYS_PM_LMS_RTC_PHYS    0xE0008000ULL
#define XRING_SYS_PM_STAGE_CNT       14U
#define XRING_SYS_PM_SUBSYS_LP_CNT   5U
#define XRING_SYS_PM_CRIT_TS_CNT     11U
#define XRING_SYS_PM_VOTE_ST_CNT     6U
#define XRING_SYS_PM_WKSRC_SUBSYS    4U
#define XRING_SYS_PM_WKSRC_ENTRIES   38U
#define XRING_SYS_PM_IPC_WK_CNT      47U
#define XRING_SYS_PM_GPIO_WK_CNT     81U

struct xring_pm_stage_ts {
	u64 start_cnt;
	u64 end_cnt;
};

struct xring_pm_subsys_lp {
	u64 last_entry;
	u64 last_exit;
	u64 total_duration;
	u64 count;
};

struct xring_pm_wksrc_entry {
	s32 cnt;
	u32 extra;
};

struct xring_pm_wksrc_stat {
	u32 cur_wksrc;
	struct xring_pm_wksrc_entry entries[XRING_SYS_PM_WKSRC_ENTRIES];
};

struct xring_pm_last_wakeup {
	u8  pad_bbc;
	u8  last_ipc_subsys;  /* +0xBBD: 0..3 */
	u16 last_ipc_id;      /* +0xBBE */
	u8  pad_bc0;
	u8  last_gpio_subsys; /* +0xBC1: 0..3 */
	u16 last_gpio_id;     /* +0xBC2 */
};

struct xring_sys_pm_shm_layout {
	struct xring_pm_stage_ts   stage_ts[XRING_SYS_PM_STAGE_CNT];       /* +0x000..+0x0DF */
	struct xring_pm_subsys_lp  subsys_lp[XRING_SYS_PM_SUBSYS_LP_CNT];  /* +0x0E0..+0x17F */
	u64                        crit_ts[XRING_SYS_PM_CRIT_TS_CNT];      /* +0x180..+0x1D7 */
	u32                        sys_st_vote_bit[XRING_SYS_PM_VOTE_ST_CNT]; /* +0x1D8..+0x1EF */
	u32                        reserved_1f0;                           /* +0x1F0..+0x1F3 */
	u32                        enter_cnt[XRING_SYS_PM_VOTE_ST_CNT];    /* +0x1F4..+0x20B */
	s32                        sw_wksrc_cnt[3];                        /* +0x20C..+0x217 */
	u8                         reserved_218[0x6EC - 0x218];            /* +0x218..+0x6EB */
	struct xring_pm_wksrc_stat wksrc_stat[XRING_SYS_PM_WKSRC_SUBSYS];  /* +0x6EC..+0xBBB */
	struct xring_pm_last_wakeup last_wakeup;                           /* +0xBBC..+0xBC3 */
	s32                        ipc_wakeup_cnt[XRING_SYS_PM_IPC_WK_CNT];/* +0xBC4..+0xC7F */
	s32                        gpio_wakeup_cnt[XRING_SYS_PM_GPIO_WK_CNT]; /* +0xC80..+0xDC3 */
};

/* =========================================================================
 * Domain 7: DSU-120 MPAM Hardware Contract (ARM TRM 102547 r2p1)
 * ========================================================================= */
#define XRING_DSU_MSC_PHYS           0xEB210000ULL
#define XRING_DSU_MSC_SIZE           0x4000U
#define XRING_MPAMF_IDR              0x0000U
#define XRING_MPAMF_MBW_IDR          0x0040U
#define XRING_MPAMCFG_PART_SEL       0x0100U
#define XRING_MPAMCFG_MBW_PROP       0x0500U
#define XRING_MPAMCFG_CPBM           0x1000U
/* Unimplemented registers on DSU-120 (HARDWIRED 0 - MUST NEVER BE WRITTEN) */
#define XRING_MPAMCFG_MBW_MIN_FORBIDDEN   0x0200U
#define XRING_MPAMCFG_MBW_MAX_FORBIDDEN   0x0208U
#define XRING_MPAMCFG_PRI_FORBIDDEN       0x0400U
#define XRING_MSMON_CFG_MON_SEL_FORBIDDEN 0x0800U
#define XRING_DSU120_CPBM_WAYS_MASK       0x00ffU
#define XRING_DSU120_MBW_PROP_MAX         63U

/* =========================================================================
 * Domain 8: SensorHub 32 KiB Ring Buffer (shub_app_router.ko, 0x45478000)
 * ========================================================================= */
#define XRING_SHUB_SHM_PHYS          0x45478000ULL
#define XRING_SHUB_SHM_SIZE          0x8000U
#define XRING_SHUB_SHM_HDR_SIZE      0x40U
#define XRING_SHUB_SHM_DATA_CAP      (XRING_SHUB_SHM_SIZE - XRING_SHUB_SHM_HDR_SIZE)
#define XRING_SHUB_PKT_MAGIC         0xAA1234BBU
#define XRING_SHUB_PKT_WRAP_MARKER   0xFF1234EEU

struct xring_shub_shm_manager {
	u32 reserved_00;     /* +0x00 */
	u32 ver_or_total;    /* +0x04 */
	u32 buffer_size;     /* +0x08 */
	u32 reserved_0c;     /* +0x0c */
	u32 reserved_10;     /* +0x10 */
	u32 stat_14;         /* +0x14 */
	u32 write_pos;       /* +0x18 */
	u32 read_pos;        /* +0x1c */
	u32 write_cnt;       /* +0x20 */
	u32 read_cnt;        /* +0x24 */
	u32 stat_28;         /* +0x28 */
	u32 shub_init_ready; /* +0x2c */
	u32 reserved_tail[4];/* +0x30..+0x3f (total 64 B = 0x40) */
};

struct xring_shub_shm_pkt_hdr {
	u32 magic;       /* +0x00: 0xAA1234BB */
	u32 data_len;    /* +0x04: payload bytes at +0x20 */
	u32 seq_or_type; /* +0x08 */
	u32 wrap_marker; /* +0x0c: 0xFF1234EE triggers wrap to 0 */
	u32 reserved[4]; /* +0x10..+0x1f (total 32 B = 0x20) */
};

/* =========================================================================
 * Domain 10: UFS 4.0 FBO/FBS Standard JEDEC Constants (xr_ufs.ko)
 * ========================================================================= */
#define XRING_UFS_EXT_FEAT_FBO_BIT   0x0400U
#define XRING_UFS_QUERY_DESC_FBO     0x0AU
#define XRING_UFS_ATTR_FBO_CONTROL   0x31U
#define XRING_UFS_ATTR_FBO_THRESH_40 0x32U
#define XRING_UFS_ATTR_FBO_THRESH_31 0x38U
#define XRING_UFS_ATTR_FBO_PROG      0x33U
#define XRING_UFS_FLAG_FBS_FLC       0x13U
#define XRING_UFS_FLAG_FBS_DEFRAG    0x14U
#define XRING_UFS_SCSI_WRITE_BUFFER  0x3BU
#define XRING_UFS_SCSI_READ_BUFFER   0x3CU
#define XRING_UFS_FBO_SCSI_MODE      0x1DU
#define XRING_UFS_FBO_BUF_SIZE       4096U

struct xring_ufs_fbo_desc {
	u8  length;
	u8  desc_idn;
	u16 version;
	u32 lra;
	u32 min_lrs;
	u32 max_lrs;
	u32 rec_lrs;
	u32 max_lrc;
};

#endif /* _XRING_O1_ABI_CONTRACTS_H_ */
