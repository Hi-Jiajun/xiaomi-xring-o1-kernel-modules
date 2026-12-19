/*
 * SPDX_license-Identifier: GPL-2.0  OR BSD-3-Clause
 * Copyright (c) 2015, Verisilicon Inc. - All Rights Reserved
 * Copyright (c) 2011-2014, Google Inc. - All Rights Reserved
 *
 ********************************************************************************
 *
 * GPL-2.0
 *
 ********************************************************************************
 *
 * This program is free software; you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation; version 2.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program; if not, write to the Free Software Foundation, Inc., 51 Franklin
 * Street, Fifth Floor, Boston, MA 02110-1301, USA.
 *
 ********************************************************************************
 *
 * Alternatively, This software may be distributed under the terms of
 * BSD-3-Clause, in which case the following provisions apply instead of the ones
 * mentioned above :
 *
 ********************************************************************************
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 * list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 * this list of conditions and the following disclaimer in the documentation
 * and/or other materials provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its contributors
 * may be used to endorse or promote products derived from this software without
 * specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 ********************************************************************************
 */

#include <linux/ioctl.h>
#include <linux/types.h>
#include <asm/io.h>
#include <linux/delay.h>
#include "vcx_abnormal_irq.h"
#include "venc_power_manager.h"

#include "venc_trace.h"

extern void vcmd_start(struct hantrovcmd_dev *dev);
extern int vcmd_abort(vcmd_mgr_t *vcmd_mgr, struct hantrovcmd_dev *dev,
					u32 *aborted_id);
extern void _vcmd_kthread_wakeup(vcmd_mgr_t *vcmd_mgr);

/**
 * @brief read vce slice info for outputing encoded slice stream
 */
static void read_vce_slice_info(struct hantrovcmd_dev *dev, volatile void *hwregs)
{
	u32 reg_val;
	struct slice_stream_info *info = &dev->slice_strm_info;

	/* output stream base lsb: reg8 */
	info->output_strm_base_lsb = (u32)ioread32((void __iomem *)(hwregs + 8 * 4));
	/* output stream base msb: reg59 */
	info->output_strm_base_msb = (u32)ioread32((void __iomem *)(hwregs + 59 * 4));
	/* read out slice ready num: reg7 */
	reg_val = (u32)ioread32((void __iomem *)(hwregs + 7 * 4));
	info->slice_rdy_num = (reg_val >> 17) & 0xFF;
	/* size tbl base lsb, which is used for storing slice size: reg10 */
	info->size_tbl_base_lsb = (u32)ioread32((void __iomem *)(hwregs + 10 * 4));
	/* size tbl base msb, which is used for storing slice size: reg58 */
	info->size_tbl_base_msb = (u32)ioread32((void __iomem *)(hwregs + 58 * 4));
}

/**
 * @brief used in interrupt bottom half if need process slice info further
 */
void hook_process_vce_slice_info(struct hantrovcmd_dev *dev)
{
	// customer to do further process if needed.
	// dev->slice_strm_info;
}

/**
 * @brief vce multi-slice abnormal irq
 */
static void process_vce_slice_irq(vcmd_mgr_t *vcmd_mgr, struct hantrovcmd_dev *dev, volatile void *hwregs,
								  struct cmdbuf_obj *obj, u32 irq)
{
	u32 slice_rdy_num;
	u32 *status_va;
	u32 clear_val;

	trace_process_vce_slice_irq("[enc] slice ready: cmdbuf ", obj->cmdbuf_id);
	vcmd_wfd_trace("slice ready: cmdbuf[%d]\n", obj->cmdbuf_id);

	/* VC9000E swreg[1] is RW1C: clear slice_rdy (bit 8) and irq line (bit 0)
	 * while preserving RW config bits and leaving other status bits intact.
	 */
	clear_val = irq & VC9000E_SLICE_RDY_CLR_MASK;
	iowrite32(clear_val, (void __iomem *)(hwregs + VC9000E_INTERRUPT));

	if (obj->slice_run_done == 0 && obj->status_va &&
	    (obj->status_size / sizeof(u32)) > VCMD_SLICE_RDY_NUM) {
		/* status_main_addr is 0 */
		status_va = obj->status_va + 0;

		// read out & backup slice irq related info
		slice_rdy_num = (u32)ioread32((void __iomem *)(hwregs + 0x1C));

		*(status_va + VCMD_SLICE_RDY_INTERRUPT) = clear_val;
		*(status_va + VCMD_SLICE_RDY_NUM) = slice_rdy_num;
	}
	// more info need to be read for outputing encoded slice stream.
	//read_vce_slice_info(&vcmd_mgr->dev_ctx[obj->core_id], hwregs);

	/* xiaomi add*/
	process_vce_slice_size(vcmd_mgr, dev, obj, SEND_SLICE_SLICE_READY);

}

/**
 * @brief vce low-latency line-buffer-done abnormal irq (swreg[1] bit 7, RW1C)
 */
static void process_vce_line_buf_irq(volatile void *hwregs,
				     struct cmdbuf_obj *obj, u32 irq)
{
	u32 clear_val = irq & VC9000E_LINE_BUF_CLR_MASK;

	iowrite32(clear_val, (void __iomem *)(hwregs + VC9000E_INTERRUPT));
	if (obj && obj->cmdbuf_run_done == 0 && obj->status_va) {
		u32 max_words = obj->status_size / sizeof(u32);

		if (max_words >= 3U)
			obj->status_va[max_words - 3U] = irq & ASIC_STATUS_LINE_BUFFER_DONE;
	}
}

/**
 * @brief gate specific external abnormal IRQ bits in VCMD EXT_INT_GATE (0x64)
 */
static void vce_gate_ext_abn_irq(struct hantrovcmd_dev *dev, u32 mask)
{
	u32 cur_gate;
	u32 new_gate;

	if (!dev || !dev->hwregs)
		return;

	cur_gate = vcmd_read_reg((const void *)dev->hwregs,
				 VCMD_REGISTER_EXT_INT_GATE_OFFSET);
	new_gate = cur_gate | dev->intr_gate_mask | mask;
	dev->reg_mirror[VCMD_REGISTER_EXT_INT_GATE_OFFSET / 4] = new_gate;
	vcmd_write_reg((const void *)dev->hwregs,
		       VCMD_REGISTER_EXT_INT_GATE_OFFSET, new_gate);
}

/**
 * @brief stop VCE core, RW1C-clear swreg[1]/swreg[118], gate EXT_INT_GATE (0x64),
 *   record fault status, and schedule bottom-half recovery to fail cmdbuf with -EIO.
 */
static noinline void process_vce_fatal_abn_irq(struct hantrovcmd_dev *dev,
					       struct cmdbuf_obj *obj,
					       volatile void *hwregs,
					       u32 reg1, u32 reg118,
					       const char *reason)
{
	u32 reg5;

	/*
	 * VC9000E stop sequence (cf. vcx_normal_driver.c:watchdog_stop_vce):
	 * clear swreg[5] (0x014) bit 0 (HWIF_ENC_E) while preserving upper bits.
	 */
	reg5 = (u32)ioread32((void __iomem *)(hwregs + VC9000E_CTRL_ENABLE));
	if (reg5 & VC9000E_CTRL_ENC_E)
		iowrite32(reg5 & ~VC9000E_CTRL_ENC_E,
			  (void __iomem *)(hwregs + VC9000E_CTRL_ENABLE));

	/*
	 * VC9000E swreg[1] (0x004) and swreg[118] (0x1d8) are RW1C (write-1-to-clear),
	 * unlike VC9000D which is RW0C. Write back set bits to acknowledge and clear.
	 */
	if (reg1)
		iowrite32(reg1, (void __iomem *)(hwregs + VC9000E_INTERRUPT));
	if (reg118 & 0x1U)
		iowrite32(reg118 & 0x1U,
			  (void __iomem *)(hwregs + VC9000E_POLLING_SLICEINFO));

	/*
	 * Immediately gate EXT_ABN_INT_SRC_VCE (bit 16) in VCMD EXT_INT_GATE (0x64)
	 * so level-triggered GICv3 venc_irq cannot storm before BH reset completes.
	 */
	vce_gate_ext_abn_irq(dev, ENC_ABNORMAL_IRQ_MASK);

	/* Record raw fault status only into an active (not-yet-done) cmdbuf slot. */
	if (obj && obj->cmdbuf_run_done == 0) {
		obj->frame_error = 1;
		if (obj->status_va) {
			u32 max_words = obj->status_size / sizeof(u32);

			if (max_words > 1U)
				obj->status_va[1] = reg1;
			if (max_words > 0U)
				obj->status_va[max_words - 1U] = reg1;
			if ((reg118 & 0x1U) && max_words > 118U)
				obj->status_va[118] |= 0x1U;
		}
	}

	/*
	 * Schedule bottom-half abort/reset recovery whenever an active cmdbuf is
	 * executing (including orphan !obj or stale already-done EXE_ID while WORKING).
	 */
	if (!(dev->abn_irq_schedule & ABN_IRQ_SCHEDULE_BUS_ERR) &&
	    ((obj && obj->cmdbuf_run_done == 0) ||
	     dev->state == VCMD_STATE_WORKING)) {
		dev->abn_irq_schedule |= ABN_IRQ_SCHEDULE_BUS_ERR;
#ifdef SUPPORT_WATCHDOG
		if (dev->watchdog_state == WD_STATE_ACTIVE)
			_vcmd_watchdog_pause(dev);
#endif
	}

	vcmd_klog(LOGLVL_WARNING,
		  "VCE %s abnormal irq (swreg1=0x%x, swreg118=0x%x, swreg5=0x%x), gated ext_int_gate.\n",
		  reason, reg1, reg118, reg5);
	if (vsi_dumplvl >= DUMP_REGISTER_LEVEL_BRIEF_ONERROR)
		dump_brief_regs(dev, DUMP_STATE_REG | DUMP_BASE_INFO);
	else
		dump_brief_regs(dev, DUMP_VCMD_REG | DUMP_CORE_REG | DUMP_STATE_REG |
				DUMP_INTERRUPT_REG | DUMP_BASE_INFO);
}

/**
 * @brief proccess vce input segment polling timeout irq
 */
static void proccess_vce_segment_polling_timeout_irq(vcmd_mgr_t *vcmd_mgr,
					struct hantrovcmd_dev *dev, volatile void *hwregs,
					struct cmdbuf_obj *obj, u32 irq)
{
	trace_proccess_vce_segment_polling_timeout_irq("[enc] slice info poll timeout: cmdbuf ", obj->cmdbuf_id);
	vcmd_wfd_trace("slice info poll timeout: cmdbuf[%d]\n", obj->cmdbuf_id);

	/* clear segment polling timeout err irq (RW1C) */
	iowrite32(irq & 0x1U, (void __iomem *)(hwregs + VC9000E_POLLING_SLICEINFO));
	/* mark this cmdbuf as input segment polling timeout err */
	obj->segment_polling_timeout = 1;
	dev->segment_polling_timeout = 1;
	_vcmd_kthread_wakeup(vcmd_mgr);
}

void process_vce_abn_irq(vcmd_mgr_t *vcmd_mgr, struct hantrovcmd_dev *dev,
						struct cmdbuf_obj *obj)
{
	struct vcmd_subsys_info *subsys;
	volatile void *hwregs;
	unsigned long flags;
	u32 reg1;
	u32 reg118;
	bool active_obj;
	bool handled = false;

	if (!dev)
		return;
	if (!dev->subsys_info) {
		vce_gate_ext_abn_irq(dev, ENC_ABNORMAL_IRQ_MASK);
		return;
	}
	subsys = dev->subsys_info;
	hwregs = subsys->hwregs[SUB_MOD_MAIN];
	if (!hwregs) {
		vce_gate_ext_abn_irq(dev, ENC_ABNORMAL_IRQ_MASK);
		return;
	}

	spin_lock_irqsave(&dev->abn_irq_lock, flags);
	/* read VCE swreg[1] (0x004) and input segment poll timeout swreg[118] (0x1d8) */
	reg1 = (u32)ioread32((void __iomem *)(hwregs + VC9000E_INTERRUPT));
	reg118 = (u32)ioread32((void __iomem *)(hwregs + VC9000E_POLLING_SLICEINFO));

	if (reg1 & (VCE_STATUS_FATAL_IRQ_MASK | VCE_STATUS_EXTRA_ERR_MASK)) {
		process_vce_fatal_abn_irq(dev, obj, hwregs, reg1, reg118, "fatal");
		spin_unlock_irqrestore(&dev->abn_irq_lock, flags);
		return;
	}

	/*
	 * Only dispatch non-fatal handlers for an active (!cmdbuf_run_done) cmdbuf
	 * with a valid vcmd_mgr; stale completed slots (possibly being unmapped in
	 * release_cmdbuf) or orphan IRQs fall through to stop/clear/gate safely.
	 */
	active_obj = (obj != NULL && obj->cmdbuf_run_done == 0 && vcmd_mgr != NULL);
	if ((reg1 & ASIC_STATUS_SLICE_READY) && active_obj) {
		/* slice rdy process */
		process_vce_slice_irq(vcmd_mgr, dev, hwregs, obj, reg1);
		dev->abn_irq_schedule |= ABN_IRQ_SCHEDULE_SLICE_RDY;
		handled = true;
	}
	if ((reg1 & ASIC_STATUS_LINE_BUFFER_DONE) && active_obj) {
		/* low-latency line buffer done process */
		process_vce_line_buf_irq(hwregs, obj, reg1);
		handled = true;
	}
	if ((reg118 & 0x1U) && active_obj) {
		proccess_vce_segment_polling_timeout_irq(vcmd_mgr, dev, hwregs, obj, reg118);
		handled = true;
	}

	if (!handled) {
		/* Unrecognized, residual, or orphan VCE abnormal IRQ: stop/clear/gate. */
		process_vce_fatal_abn_irq(dev, obj, hwregs, reg1, reg118, "unhandled");
	}
	spin_unlock_irqrestore(&dev->abn_irq_lock, flags);

}

#define REGS_OFFSET_IN_CMDBUF         422 //422 for xiaomi side
#define CMDBUF_DATA(va, off)          ((va) + (off) - REGS_OFFSET_IN_CMDBUF)

static void change_cmdbuf_for_ufbc_dec_err(struct cmdbuf_obj *obj)
{
	//change ufbcEnable to 0.
	*CMDBUF_DATA(obj->cmd_va, 435) = *CMDBUF_DATA(obj->cmd_va, 435) & 0xe;
	//change format to NV12.
	*CMDBUF_DATA(obj->cmd_va, 482) = *CMDBUF_DATA(obj->cmd_va, 482) & 0x1fffffff;
	//change input cb address to y address.
	*CMDBUF_DATA(obj->cmd_va, 457) = *CMDBUF_DATA(obj->cmd_va, 456);
	//change input cr address to y address.
	*CMDBUF_DATA(obj->cmd_va, 458) = *CMDBUF_DATA(obj->cmd_va, 456);
	//change input cb address to y address.(MSB)
	*CMDBUF_DATA(obj->cmd_va, 498) = *CMDBUF_DATA(obj->cmd_va, 497);
	//change input cr address to y address.(MSB)
	*CMDBUF_DATA(obj->cmd_va, 499) = *CMDBUF_DATA(obj->cmd_va, 497);
}

static void change_cmdbuf_for_segment_polling_timeout(struct cmdbuf_obj *obj)
{
	// disable input segment poll(bit3)
	/* 445 is the position of vce reg1, 562 is vce reg118,
	 * should set it according to your cmdbuf WREG.
	 */
	*CMDBUF_DATA(obj->cmd_va, 562) = *CMDBUF_DATA(obj->cmd_va, 562) & (~0x8);
}

/**
 * @brief process flow of abnormal err irq
 *   when dev->ufbc_decoder_err = 1, process for ufbc decoder err
 *   when dev->segmen_polling_timeout = 1, process for vce input
 *      segmen polling timeout.
 */

void process_abnormal_err_irq(vcmd_mgr_t *vcmd_mgr, struct hantrovcmd_dev *dev)
{
	u32 aborted_id;
	u32 mode;
	u32 curr_id;
	struct cmdbuf_obj *obj;
	unsigned long flags;

	if (!vcmd_mgr || !dev || !dev->hwregs)
		return;

	spin_lock_irqsave(dev->spinlock, flags);
	if (dev->state == VCMD_STATE_POWER_OFF) {
		dev->ufbc_decoder_err = 0;
		dev->segment_polling_timeout = 0;
		spin_unlock_irqrestore(dev->spinlock, flags);
		return;
	}
	mode = dev->abort_mode;
	curr_id = vcmd_get_register_value((const void *)dev->hwregs,
							dev->reg_mirror,
							HWIF_VCMD_CMDBUF_EXE_ID);
	if (curr_id >= SLOT_NUM_CMDBUF) {
		vcmd_klog(LOGLVL_ERROR, "%s: invalid curr_id %u (>= %u)\n",
			  __func__, curr_id, SLOT_NUM_CMDBUF);
		dev->ufbc_decoder_err = 0;
		dev->segment_polling_timeout = 0;
		spin_unlock_irqrestore(dev->spinlock, flags);
		return;
	}
	obj = &vcmd_mgr->objs[curr_id];

	/* abort vcmd by immediate mode */
	dev->abort_mode = 1;
	vcmd_set_reg_mirror(dev->reg_mirror, HWIF_VCMD_ABORT_MODE, 0x1);
	spin_unlock_irqrestore(dev->spinlock, flags);

	/* catch abnormal error irq trace */
	trace_process_abnormal_err_irq("[enc] abnormal error irq: cmdbuf ", curr_id);

	vcmd_abort(vcmd_mgr, dev, &aborted_id);
	spin_lock_irqsave(dev->spinlock, flags);
	/* recover the abort mode */
	dev->abort_mode = mode;
	vcmd_set_reg_mirror(dev->reg_mirror, HWIF_VCMD_ABORT_MODE, mode);
	if (dev->state == VCMD_STATE_IDLE) {
		/* changing cmdbuf content only for the owning active cmdbuf with sufficient size */
		if (dev->ufbc_decoder_err) {
			dev->ufbc_decoder_err = 0;
			if (obj->ufbc_decoder_err && obj->cmd_va &&
			    obj->cmdbuf_run_done == 0 &&
			    obj->cmdbuf_size >= (499U - REGS_OFFSET_IN_CMDBUF + 1U) * sizeof(u32))
				change_cmdbuf_for_ufbc_dec_err(obj);
		}
		if (dev->segment_polling_timeout) {
			dev->segment_polling_timeout = 0;
			if (obj->segment_polling_timeout && obj->cmd_va &&
			    obj->cmdbuf_run_done == 0 &&
			    obj->cmdbuf_size >= (562U - REGS_OFFSET_IN_CMDBUF + 1U) * sizeof(u32))
				change_cmdbuf_for_segment_polling_timeout(obj);
		}
		vcmd_start(dev);
	} else {
		/* Clear pending flags so kthread does not livelock and starve watchdog. */
		dev->ufbc_decoder_err = 0;
		dev->segment_polling_timeout = 0;
		vcmd_klog(LOGLVL_ERROR, "hantrovcmd: abort vcmd failed!\n");
	}
	spin_unlock_irqrestore(dev->spinlock, flags);
}

/**
 * @brief process ufbc abnormal irq
 */
void process_ufbc_abn_irq(vcmd_mgr_t *vcmd_mgr, struct hantrovcmd_dev *dev,
						struct cmdbuf_obj *obj)
{
	struct vcmd_subsys_info *subsys;
	volatile void *hwregs;
	unsigned long flags;
	u32 irq;

	if (!dev)
		return;
	if (!dev->subsys_info) {
		vce_gate_ext_abn_irq(dev, UFBC_ABNORMAL_IRQ_MASK);
		return;
	}
	subsys = dev->subsys_info;
	hwregs = subsys->hwregs[SUB_MOD_UFBC];
	if (!hwregs) {
		vce_gate_ext_abn_irq(dev, UFBC_ABNORMAL_IRQ_MASK);
		return;
	}

	if (obj)
		trace_process_ufbc_abn_irq("[enc] ufbc decode error: cmdbuf ", obj->cmdbuf_id);

	spin_lock_irqsave(&dev->abn_irq_lock, flags);
	irq = (u32)ioread32((void __iomem *)(hwregs + 0x20)); //ufbc reg8
	/* clear ufbc decoder err irq (RW1C) */
	if (irq)
		iowrite32(irq, (void __iomem *)(hwregs + 0x20));
	if (irq == 0x1U && obj && obj->cmdbuf_run_done == 0 && vcmd_mgr) {
		/* mark this cmdbuf as ufbc decoder err */
		obj->ufbc_decoder_err = 1;
		dev->ufbc_decoder_err = 1;
		_vcmd_kthread_wakeup(vcmd_mgr);
	} else {
		/* Orphan or unrecognized UFBC abnormal IRQ: gate bit 28 to prevent storm. */
		vce_gate_ext_abn_irq(dev, UFBC_ABNORMAL_IRQ_MASK);
		if (!(dev->abn_irq_schedule & ABN_IRQ_SCHEDULE_BUS_ERR) &&
		    ((obj && obj->cmdbuf_run_done == 0) ||
		     dev->state == VCMD_STATE_WORKING)) {
			dev->abn_irq_schedule |= ABN_IRQ_SCHEDULE_BUS_ERR;
#ifdef SUPPORT_WATCHDOG
			if (dev->watchdog_state == WD_STATE_ACTIVE)
				_vcmd_watchdog_pause(dev);
#endif
		}
		vcmd_klog(LOGLVL_WARNING,
			  "UFBC unhandled/orphan abnormal irq=0x%x, gated ext_int_gate.\n", irq);
	}
	spin_unlock_irqrestore(&dev->abn_irq_lock, flags);
}