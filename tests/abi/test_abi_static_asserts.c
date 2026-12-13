/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * L2 Compile-Time _Static_assert ABI Layout & IOCTL Contract Gate
 *
 * Compiled on both host x86_64 and cross aarch64-linux-gnu (LP64) with
 * Android Clang 22.0.1 to lock every OS4.0.5.0 10-domain binary contract.
 */
#include <stddef.h>
#include <stdio.h>
#include "xring_o1_abi_contracts.h"
#include "xring_k3_logic.h"
#include "xring_k4_logic.h"
#include "xring_k5_logic.h"
#include "xring_k6_logic.h"
#include "xring_k65b_b3d_logic.h"
#include "xring_k7_compat.h"
#include "xring_k7_vh_compat.h"
#include "xring_k7_iommu_native_logic.h"

/* Domain 1: Display Pipeline */
XRING_STATIC_ASSERT(sizeof(struct xring_plane_ext_state) == 16, "plane_ext_state must be 16B");
XRING_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, layer_side) == 0x00, "layer_side +0x00");
XRING_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, extender_mode) == 0x04, "extender_mode +0x04");
XRING_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, axi_id) == 0x08, "axi_id +0x08");
XRING_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, stripe_count) == 0x0c, "stripe_count +0x0c");
XRING_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, source_split_en) == 0x0e, "source_split_en +0x0e");
XRING_STATIC_ASSERT(offsetof(struct xring_plane_ext_state, protected_en) == 0x0f, "protected_en +0x0f");

XRING_STATIC_ASSERT(sizeof(struct xring_crtc_ext_state) == 72, "crtc_ext_state must be 72B (0x48)");
XRING_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, bg_color) == 0x00, "bg_color +0x00");
XRING_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, pu_cfg) == 0x08, "pu_cfg +0x08");
XRING_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, wb_reserve_info) == 0x10, "wb_reserve_info +0x10");
XRING_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, expect_present_time) == 0x18, "expect_present_time +0x18");
XRING_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, mixer_type) == 0x20, "mixer_type +0x20");
XRING_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, keep_power_on) == 0x24, "keep_power_on +0x24");
XRING_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, lm_width) == 0x28, "lm_width +0x28");
XRING_STATIC_ASSERT(offsetof(struct xring_crtc_ext_state, lm_height) == 0x2a, "lm_height +0x2a");

/* Domain 2: VPU Codec */
XRING_STATIC_ASSERT(sizeof(struct xring_vcmd_core_reg_wr_cfg) == 80, "vcmd_core_reg_wr_cfg must be 80B (0x50)");
XRING_STATIC_ASSERT(offsetof(struct xring_vcmd_core_reg_wr_cfg, id) == 0x00, "id +0x00");
XRING_STATIC_ASSERT(offsetof(struct xring_vcmd_core_reg_wr_cfg, type) == 0x04, "type +0x04");
XRING_STATIC_ASSERT(offsetof(struct xring_vcmd_core_reg_wr_cfg, reg_num) == 0x08, "reg_num +0x08");
XRING_STATIC_ASSERT(offsetof(struct xring_vcmd_core_reg_wr_cfg, reg_id) == 0x0c, "reg_id +0x0c");
XRING_STATIC_ASSERT(offsetof(struct xring_vcmd_core_reg_wr_cfg, regs) == 0x10, "regs +0x10");
XRING_STATIC_ASSERT(_IOWR('v', 46, unsigned long) == XRING_VDEC_IOCTL_RELEASE_OWNERS, "vdec ioctl 46");
XRING_STATIC_ASSERT(_IOWR('v', 47, unsigned long) == XRING_VDEC_IOCTL_REMOVE_OWNER, "vdec ioctl 47");
XRING_STATIC_ASSERT(_IOW('k', 54, struct xring_vcmd_core_reg_wr_cfg *) == XRING_VENC_IOCTL_CORE_REG_WR, "venc ioctl 54");

/* Domain 3: DRM L1 / MITEE / xr_mem_s1 */
XRING_STATIC_ASSERT(sizeof(struct xr_dmabuf_helper_args_v2) == 64, "xr_dmabuf_helper_args_v2 must be 64B (0x40)");
XRING_STATIC_ASSERT(_IOWR('X', 0, struct xr_dmabuf_helper_args_v2) == XRING_DMABUF_IOCTL_BASE_V2, "dmabuf ioctl base");
XRING_STATIC_ASSERT(_IOWR('X', 5, struct xr_dmabuf_helper_args_v2) == XRING_DMABUF_IOCTL_LAST_V2, "dmabuf ioctl last");

/* Domain 4: Audio ASoC / ADSP */
XRING_STATIC_ASSERT(sizeof(struct xring_aud_msg_header) == 8, "xring_aud_msg_header must be 8B");
XRING_STATIC_ASSERT(sizeof(struct xring_aud_cal_context) == 32, "xring_aud_cal_context must be 32B");
XRING_STATIC_ASSERT(_IOWR('C', 223, void *) == XRING_AUD_CAL_IOCTL_DF, "audio cal ioctl 0xc00843df");
XRING_STATIC_ASSERT(_IOWR('C', 228, void *) == XRING_AUD_CAL_IOCTL_E4, "audio cal ioctl 0xc00843e4");

/* Domain 5: System Suspend 10-Segment SHM (0x43651800) */
XRING_STATIC_ASSERT(sizeof(struct xring_pm_subsys_lp) == 32, "subsys_lp stride must be 32B");
XRING_STATIC_ASSERT(sizeof(struct xring_pm_wksrc_stat) == 0x134, "wksrc_stat stride must be 0x134 (308B)");
XRING_STATIC_ASSERT(sizeof(struct xring_pm_last_wakeup) == 8, "last_wakeup must be 8B");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, stage_ts) == 0x000, "stage_ts +0x000");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, subsys_lp) == 0x0E0, "subsys_lp +0x0E0");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, crit_ts) == 0x180, "crit_ts +0x180");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, sys_st_vote_bit) == 0x1D8, "sys_st_vote_bit +0x1D8");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, enter_cnt) == 0x1F4, "enter_cnt +0x1F4");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, sw_wksrc_cnt) == 0x20C, "sw_wksrc_cnt +0x20C");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, wksrc_stat) == 0x6EC, "wksrc_stat +0x6EC");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, last_wakeup) == 0xBBC, "last_wakeup +0xBBC");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, ipc_wakeup_cnt) == 0xBC4, "ipc_wakeup_cnt +0xBC4");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt) == 0xC80, "gpio_wakeup_cnt +0xC80");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt) +
		    81 * sizeof(s32) == 0xDC4,
		    "sys_pm_shm_layout payload end must be 0xDC4");
XRING_STATIC_ASSERT(sizeof(struct xring_sys_pm_shm_layout) == 0xDC8,
		    "sys_pm_shm_layout padded to 8-byte alignment (0xDC8)");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, wksrc_stat) +
		    4 * sizeof(struct xring_pm_wksrc_stat) ==
		    offsetof(struct xring_sys_pm_shm_layout, last_wakeup),
		    "adjacent arithmetic self-consistency: 0x6EC + 4*0x134 == 0xBBC");
XRING_STATIC_ASSERT(offsetof(struct xring_sys_pm_shm_layout, ipc_wakeup_cnt) +
		    47 * sizeof(s32) ==
		    offsetof(struct xring_sys_pm_shm_layout, gpio_wakeup_cnt),
		    "adjacent arithmetic self-consistency: 0xBC4 + 47*4 == 0xC80");

/* Domain 8: SensorHub 32 KiB Ring Buffer (0x45478000) */
XRING_STATIC_ASSERT(sizeof(struct xring_shub_shm_manager) == 64, "shub_shm_manager must be 64B (0x40)");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_manager, ver_or_total) == 0x04, "ver_or_total +0x04");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_manager, buffer_size) == 0x08, "buffer_size +0x08");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_manager, write_pos) == 0x18, "write_pos +0x18");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_manager, read_pos) == 0x1c, "read_pos +0x1c");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_manager, write_cnt) == 0x20, "write_cnt +0x20");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_manager, read_cnt) == 0x24, "read_cnt +0x24");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_manager, shub_init_ready) == 0x2c, "shub_init_ready +0x2c");

XRING_STATIC_ASSERT(sizeof(struct xring_shub_shm_pkt_hdr) == 32, "shub_shm_pkt_hdr must be 32B (0x20)");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_pkt_hdr, magic) == 0x00, "magic +0x00");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_pkt_hdr, data_len) == 0x04, "data_len +0x04");
XRING_STATIC_ASSERT(offsetof(struct xring_shub_shm_pkt_hdr, wrap_marker) == 0x0c, "wrap_marker +0x0c");

/* Domain 10: UFS 4.0 FBO */
XRING_STATIC_ASSERT(XRING_UFS_SCSI_WRITE_BUFFER == 0x3B, "SCSI WRITE BUFFER 0x3B");
XRING_STATIC_ASSERT(XRING_UFS_SCSI_READ_BUFFER == 0x3C, "SCSI READ BUFFER 0x3C");
XRING_STATIC_ASSERT(XRING_UFS_FBO_SCSI_MODE == 0x1D, "UFS FBO Mode 0x1D");

/* K-4 Extended Contracts (MITEE / mitee_dynamic_secmem / xr_mem_s1 / xr_ufs) */
XRING_STATIC_ASSERT(sizeof(struct xr_dmabuf_helper_args_os4) == 64U, "K-4 xr_dmabuf_helper_args_os4 64B");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, sfd) == 0x08U, "K-4 sfd +0x08");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, header_size) == 0x10U, "K-4 header_size +0x10");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, ppos) == 0x30U, "K-4 ppos +0x30");
XRING_STATIC_ASSERT(offsetof(struct xr_dmabuf_helper_args_os4, reserved) == 0x38U, "K-4 reserved +0x38");
XRING_STATIC_ASSERT(_IOWR('X', 2, struct xr_dmabuf_helper_args_os4) == 0xC0405802U, "K-4 ioctl 2");
XRING_STATIC_ASSERT(_IOWR('X', 3, struct xr_dmabuf_helper_args_os4) == 0xC0405803U, "K-4 ioctl 3");
XRING_STATIC_ASSERT(_IOWR('X', 4, struct xr_dmabuf_helper_args_os4) == 0xC0405804U, "K-4 ioctl 4");
XRING_STATIC_ASSERT(_IOWR('X', 6, struct xr_dmabuf_helper_args_os4) == 0xC0405806U, "K-4 ioctl 6");
XRING_STATIC_ASSERT(_IOWR('X', 7, struct xr_dmabuf_helper_args_os4) == 0xC0405807U, "K-4 ioctl 7");
XRING_STATIC_ASSERT(XRING_K4_UFS_DESC_FBO_MIN_LEN == 18U, "K-4 OS4 DESC 0x0A 18B");
XRING_STATIC_ASSERT(XRING_K4_UFS_ATTR_FBO_OP_CTRL == 0x31U, "K-4 ATTR 0x31");
XRING_STATIC_ASSERT(XRING_K4_UFS_ATTR_FBO_EXE_40 == 0x32U, "K-4 ATTR 0x32");
XRING_STATIC_ASSERT(XRING_K4_UFS_ATTR_FBO_PROG_STATE == 0x33U, "K-4 ATTR 0x33");
XRING_STATIC_ASSERT(XRING_K4_UFS_ATTR_FBO_EXE_31 == 0x38U, "K-4 ATTR 0x38");
XRING_STATIC_ASSERT(XRING_K4_UFS_FBO_MODE_31 == 0x1DU && XRING_K4_UFS_FBO_MODE_40 == 0x02U, "K-4 FBO modes");

/* K-5 Extended Contracts (xring_vpu_memmap / xring_vdec / xring_venc / xring_audio_asoc / hw_third) */
XRING_STATIC_ASSERT(XRING_K5_VDEC_POOL_TOTAL_SIZE == 0x200000U, "K-5 vdec 2MiB pool");
XRING_STATIC_ASSERT(XRING_K5_VDEC_REGBUF_POOL_OFF == 0x1fc000U, "K-5 vdec tail 0x1fc000");
XRING_STATIC_ASSERT(XRING_K5_VDEC_HW_BUILD_ID_OFF == 0x4d4U, "K-5 vdec swreg[309] +0x4d4");
XRING_STATIC_ASSERT(_IOWR('v', 46, unsigned long) == 0xc008762eU, "K-5 vdec ioctl 46 release_owners");
XRING_STATIC_ASSERT(_IOWR('v', 47, unsigned long) == 0xc008762fU, "K-5 vdec ioctl 47 release_owner");
XRING_STATIC_ASSERT(sizeof(struct xring_k5_vcmd_reg_wr_cfg) == 80U, "K-5 venc reg_wr_cfg 80B");
XRING_STATIC_ASSERT(offsetof(struct xring_k5_vcmd_reg_wr_cfg, regs) == 0x10U, "K-5 venc regs +0x10");
XRING_STATIC_ASSERT(_IOW('k', 54, struct xring_k5_vcmd_reg_wr_cfg *) == 0x40086b36U, "K-5 venc ioctl 54");
XRING_STATIC_ASSERT(_IOWR('C', 223, void *) == 0xc00843dfU, "K-5 audio_cal ioctl 223");
XRING_STATIC_ASSERT(_IOWR('C', 228, void *) == 0xc00843e4U, "K-5 audio_cal ioctl 228");
XRING_STATIC_ASSERT(sizeof(struct xring_k5_aud_cal_ctx) == 32U, "K-5 aud_cal_ctx 32B");
XRING_STATIC_ASSERT(sizeof(struct xring_k5_aud_scene_content) == 48U, "K-5 aud_scene_content 48B");
XRING_STATIC_ASSERT(sizeof(struct xring_k5_aud_pipeline_ctx) == 40U, "K-5 aud_pipeline_ctx 40B");
XRING_STATIC_ASSERT(sizeof(struct xring_k5_aud_cal_msg_39) == 39U, "K-5 aud_cal_msg_39 39B");
XRING_STATIC_ASSERT(sizeof(struct xring_k5_aud_bt_codec_cfg) == 25U, "K-5 aud_bt_codec_cfg 25B");
XRING_STATIC_ASSERT(sizeof(struct xring_k5_aud_mbx_hdr) == 32U, "K-5 aud_mbx_hdr 32B");
XRING_STATIC_ASSERT(offsetof(struct xring_k5_aud_mbx_hdr, put_msg_idx) == 0x0cU, "K-5 mbx put_msg_idx +0x0c");
XRING_STATIC_ASSERT(offsetof(struct xring_k5_aud_mbx_hdr, get_msg_cnt) == 0x10U, "K-5 mbx get_msg_cnt +0x10");

/* K-6 Extended Contracts (xring-drm / shub_app_router / xr_firq / usb / redriver / ps5169 / npu_freq / hpc / thermal) */
XRING_STATIC_ASSERT(sizeof(struct xring_dpu_source_split) == 24U, "K-6 source_split 24B");
XRING_STATIC_ASSERT(sizeof(struct xring_dpu_debug_ctrl) == 16U, "K-6 DPU_DEBUG_CTRL 16B");
XRING_STATIC_ASSERT(sizeof(struct xring_dpu_hw_blk_num) == 4U, "K-6 DPU_HW_BLK_NUM 4B");
XRING_STATIC_ASSERT(sizeof(struct xring_dpu_hw_blk_info) == 16U, "K-6 DPU_HW_BLK_INFO 16B");
XRING_STATIC_ASSERT(sizeof(struct xring_dpu_hw_cap_entry) == 56U, "K-6 dpu_hw_cap_entry 56B");
XRING_STATIC_ASSERT(offsetof(struct xring_dpu_hw_cap_entry, blk_count) == 0x20U, "K-6 cap blk_count +0x20");
XRING_STATIC_ASSERT(sizeof(struct xring_dpu_fence_create_arg) == 32U, "K-6 DPU_FENCE_CREATE 32B");
XRING_STATIC_ASSERT(offsetof(struct xring_dpu_fence_create_arg, out_fence_ptr_a) == 0x10U, "K-6 fence_ptr_a +0x10");
XRING_STATIC_ASSERT(offsetof(struct xring_dpu_fence_create_arg, out_fence_ptr_b) == 0x18U, "K-6 fence_ptr_b +0x18");
XRING_STATIC_ASSERT(sizeof(struct xring_dpu_fence_signal_arg) == 24U, "K-6 DPU_FENCE_SIGNAL 24B");
XRING_STATIC_ASSERT(offsetof(struct xring_dpu_fence_signal_arg, release_fence_fd) == 0x10U, "K-6 rel_fd +0x10");
XRING_STATIC_ASSERT(offsetof(struct xring_dpu_fence_signal_arg, present_fence_fd) == 0x14U, "K-6 pres_fd +0x14");
XRING_STATIC_ASSERT(sizeof(struct xring_dpu_reset_ctrl_arg) == 4U, "K-6 DPU_RESET_CTRL 4B");
XRING_STATIC_ASSERT(_IOW('d', 0x44, struct xring_dpu_debug_ctrl) == 0x40106444U, "K-6 DRM ioctl 0x44");
XRING_STATIC_ASSERT(_IOWR('d', 0x45, struct xring_dpu_hw_blk_num) == 0xc0046445U, "K-6 DRM ioctl 0x45");
XRING_STATIC_ASSERT(_IOWR('d', 0x46, struct xring_dpu_hw_blk_info) == 0xc0106446U, "K-6 DRM ioctl 0x46");
XRING_STATIC_ASSERT(_IOW('d', 0x47, struct xring_dpu_fence_create_arg) == 0x40206447U, "K-6 DRM ioctl 0x47");
XRING_STATIC_ASSERT(_IOW('d', 0x48, struct xring_dpu_fence_signal_arg) == 0x40186448U, "K-6 DRM ioctl 0x48");
XRING_STATIC_ASSERT(_IOW('d', 0x49, struct xring_dpu_reset_ctrl_arg) == 0x40046449U, "K-6 DRM ioctl 0x49");
XRING_STATIC_ASSERT(sizeof(struct xring_mi_disp_dp_in_req) == 16U, "K-6 mi_disp dp_in 16B");
XRING_STATIC_ASSERT(_IOWR('D', 0x12, struct xring_mi_disp_dp_in_req) == 0xc0104412U, "K-6 MI_DISP ioctl 0x12");
XRING_STATIC_ASSERT(sizeof(struct xring_shub_shm_manager) == 64U, "K-6 shub_shm_manager 64B");
XRING_STATIC_ASSERT(sizeof(struct xring_shub_shm_pkt_hdr) == 32U, "K-6 shub_shm_pkt_hdr 32B");
XRING_STATIC_ASSERT(sizeof(struct xring_npu_profile_info) == 16U, "K-6 npu_profile_info 16B");
XRING_STATIC_ASSERT(sizeof(struct xring_npu_usage_shm) == 0x80U, "K-6 npu_usage_shm 128B");
XRING_STATIC_ASSERT(offsetof(struct xring_npu_usage_shm, freqs) == 0x04U, "K-6 npu freqs +0x04");
XRING_STATIC_ASSERT(offsetof(struct xring_npu_usage_shm, ticks) == 0x40U, "K-6 npu ticks +0x40");
XRING_STATIC_ASSERT(sizeof(struct xring_dpu_hw_blk_entry) == 16U, "K-6 dpu_hw_blk_entry 16B");
XRING_STATIC_ASSERT(offsetof(struct xring_dpu_hw_blk_entry, blk_type) == 0x00U, "K-6 blk_entry type +0x00");
XRING_STATIC_ASSERT(offsetof(struct xring_dpu_hw_blk_entry, blk_id) == 0x04U, "K-6 blk_entry id +0x04");
XRING_STATIC_ASSERT(offsetof(struct xring_dpu_hw_blk_entry, addr) == 0x08U, "K-6 blk_entry addr +0x08");
XRING_STATIC_ASSERT(offsetof(struct xring_dpu_hw_blk_entry, len) == 0x0cU, "K-6 blk_entry len +0x0c");

/* K-6.5b-Batch3D Extended Contracts (tail-33 Class-A 13 modules) */
XRING_STATIC_ASSERT(sizeof(struct xr_b3d_plat_hook_entry) == 16U, "B3D plat_hook_entry 16B");
XRING_STATIC_ASSERT(offsetof(struct xr_b3d_plat_hook_entry, id) == 0x00U, "B3D plat_hook id +0x00");
XRING_STATIC_ASSERT(offsetof(struct xr_b3d_plat_hook_entry, fn) == 0x08U, "B3D plat_hook fn +0x08");
XRING_STATIC_ASSERT(sizeof(struct xr_b3d_plat_table) == 0xd0U, "B3D g_plat_hook_table 208B (13*16)");
XRING_STATIC_ASSERT(sizeof(struct xr_b3d_freq_shm_payload) == 84U, "B3D freq SHM payload 84B");
XRING_STATIC_ASSERT(XR_B3D_FREQ_SMC_FID == 0xc3002303ULL, "B3D freq SMC FID 0xc3002303");
XRING_STATIC_ASSERT(XR_B3D_FREQ_IDX_BCL == 0U && XR_B3D_FREQ_IDX_DDR_CUR == 1U &&
		    XR_B3D_FREQ_IDX_GPU0_CUR == 5U && XR_B3D_FREQ_IDX_CLUSTER0_CUR == 16U &&
		    XR_B3D_FREQ_IDX_DSU_CUR == 20U, "B3D freq OS4 BL31 SHM exact word offsets");
XRING_STATIC_ASSERT(XR_B3D_FAULT_MAX_SLOTS == 16U, "B3D fault_report 16 dedup slots");
XRING_STATIC_ASSERT(XR_B3D_FAULT_MIEV_0 == 910021002U &&
		    XR_B3D_FAULT_MIEV_1 == 910021003U &&
		    XR_B3D_FAULT_MIEV_2 == 910021004U, "B3D fault_report MIEV IDs");
XRING_STATIC_ASSERT(XR_B3D_MEM_FAULT_EVENT_ID == 902006702U, "B3D mem_fault_events 902006702");
XRING_STATIC_ASSERT(sizeof(struct xr_b3d_mem_fault_data) == 8U + 24U * 8U, "B3D mem_fault_data 200B");
XRING_STATIC_ASSERT(sizeof(struct xr_b3d_mtdoops_header) == 16U, "B3D mtdoops_header 16B");
XRING_STATIC_ASSERT(offsetof(struct xr_b3d_mtdoops_header, magic) == 0x00U, "B3D mtdoops magic +0x00");
XRING_STATIC_ASSERT(offsetof(struct xr_b3d_mtdoops_header, flags) == 0x08U, "B3D mtdoops flags +0x08");
XRING_STATIC_ASSERT(offsetof(struct xr_b3d_mtdoops_header, record_seq) == 0x0cU, "B3D mtdoops seq +0x0c");
XRING_STATIC_ASSERT(XR_B3D_MTDOOPS_MAGIC == 0x56775af41bcde0f0ULL, "B3D mtdoops magic constant");
XRING_STATIC_ASSERT(XR_B3D_RSS_EVENT_ID == 50004U, "B3D mi_rss_monitor event id 50004");
XRING_STATIC_ASSERT(XR_B3D_RSS_HT_BUCKETS == 1024U, "B3D mi_rss_monitor 1024 hash buckets");
XRING_STATIC_ASSERT(XR_B3D_WQ_VIP_FLAG == 0x4000U &&
		    XR_B3D_WQ_KVERITYD_FLAGS == 0x401aU &&
		    XR_B3D_WQ_LOOP_FLAGS == 0x4006U, "B3D mi_wq_dynamic_priority OS4 VIP flags");
XRING_STATIC_ASSERT(XRING_K7_COMPAT_MIN_MAJOR == 6U &&
		    XRING_K7_COMPAT_MIN_MINOR == 18U &&
		    XRING_K7_COMPAT_TARGET_MAJOR == 7U &&
		    XRING_K7_COMPAT_TARGET_MINOR == 3U, "K7 compat version targets 6.18 -> 7.3");
XRING_STATIC_ASSERT(XRING_K7_VH_COMPAT_API_REV == 1U, "K7 vendor hook compat rev 1");
XRING_STATIC_ASSERT(XRING_K7_IOMMU_NATIVE_API_REV == 1U, "K7-4 IOMMU native rev 1");
XRING_STATIC_ASSERT(sizeof(struct xring_vip_io_cfg_abi) == 8U, "os_cpu_vip_sched vip_io_cfg 8B");
XRING_STATIC_ASSERT(sizeof(struct xring_vip_wait_thres_abi) == 16U, "os_cpu_vip_sched wait_thres 16B");
XRING_STATIC_ASSERT(_IOW('x', 30, struct xring_vip_io_cfg_abi) == XRING_VIP_CMD_SET_PRIO,
		    "os_cpu_vip_sched CMD_SET_VIP_PRIO == 0x4008781e");
XRING_STATIC_ASSERT(_IOW('x', 36, struct xring_vip_wait_thres_abi) == XRING_VIP_CMD_SET_WAIT_THRES,
		    "os_cpu_vip_sched CMD_SET_VIP_WAIT_THRES == 0x40107824");
XRING_STATIC_ASSERT(XRING_VIP_OPT_WAIT_UTIL_THRES == 256UL,
		    "os_cpu_vip_sched optimistic_wait threshold == SCHED_CAPACITY_SCALE >> 2 (256)");
XRING_STATIC_ASSERT(XRING_VIP_TASK_VENDOR_LAST_WAKE_OFF == 0x120U &&
		    XRING_VIP_TASK_VENDOR_LAST_ENQ_OFF == 0x130U &&
		    XRING_VIP_TASK_VENDOR_VIP_OFF == 0x210U,
		    "os_cpu_vip_sched OS4 vendor_data offsets 0x120/0x130/0x210");

int main(void)
{
	printf("L2_STATIC_ASSERT_ABI_PASS domains=10 ptr_size=%zu\n", sizeof(void *));
	return 0;
}
