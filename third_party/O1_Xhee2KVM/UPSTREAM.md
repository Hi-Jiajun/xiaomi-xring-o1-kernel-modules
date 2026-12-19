**English** | [简体中文](UPSTREAM.zh-CN.md)

<!-- SPDX-License-Identifier: GPL-2.0 -->
# O1_Xhee2KVM Upstream Provenance and dijun Minimal Safe Port

## Upstream Metadata

| Field | Value |
| --- | --- |
| Project | `O1_Xhee2KVM` (`xhee2kvm`) |
| Upstream Commit | `c3e68fb50f3de103fee4019dc30e21b59e0e6a32` |
| Upstream Version | `0.16` |
| Upstream Author | `LittlenineEnnea` / `ennea` (git commit author `Littlenine`, `MODULE_AUTHOR("ennea")`) |
| License | `GPL-2.0` (full text in `LICENSE`) |
| Port Revision | `dijun-minimal-r1` |

## Directory Layout

- `upstream/`: verbatim read-only source reference snapshot of upstream commit `c3e68fb50f3de103fee4019dc30e21b59e0e6a32` (all 24 upstream source, build, and documentation files byte-for-byte unmodified; only the non-code README illustration `xhee2kvm.svg` is omitted because it contains `U+00B7` diagram punctuation disallowed by repository text hygiene).
- `dijun/`: independent minimal safe cropped build tree and Linux 6.18 KMI-5 / KMI-6 compatibility layer.
- `LICENSE`: complete GNU General Public License Version 2 (`GPL-2.0`).

## Default Opt-In Isolation Policy

This module is strictly optional and **never** added to default boot manifests, `modules.load`, companion auto-load lists, default 255-module vendor batches, or Recovery auto-load lists.

- Default device node: `/dev/xhee_kvm` (`devname=xhee_kvm`, read-only `0444`). Setting `devname=kvm` is rejected unless `allow_kvm_devname=1` is explicitly supplied.
- Default vCPU ceiling: `max_vcpus=1` (read-only `0444`, clamped to `1..10`).
- XRING device model check and `CurrentEL == EL1` check are strictly enforced (no `force` bypass).

## Compile-Time Cropped Subsystems (vs Upstream v0.16)

1. **`hwtick.c` excluded**: zero `xring,dw-apb-timer` probing, zero `dw_timer0..3` clock/reset/MMIO/IRQ ownership, zero `irq_force_affinity` / `reset_control_put` dependency.
2. **`gic.c` excluded and `stand_aside` removed**: zero host GICD mapping, zero host SPI priority/active-state mending, zero `GICR_CTLR.DPG1NS` writes (zero overlap with `gic_routing.c`), zero debug hardware callbacks (`aside_test`, `gap_test`, `call_test`). Pure software guest shadow GIC (`sgic.c`) and per-CPU local PPI save/restore during `XHEE_VCPU_RUN` are retained.
3. **`hyplog` compiled out**: zero `rsv_mem_log` / `0x43502000` `MEMREMAP_WB` mapping (prevents cache-attribute conflict with DFX `mdr_common.c`) and zero `/proc/xhee_kvm_hyplog`.
4. **`udmabuf` global mutation compiled out**: zero `kernfs` / `module_attribute` traversal and zero modification of `/sys/module/udmabuf/parameters/list_limit`.
5. **`thp` / `mlock` VMA mutation compiled out**: zero `vm_flags_set(VM_HUGEPAGE | VM_LOCKED)` or `mm->locked_vm` direct modification.
6. **`pmu.c` and `idle.c` excluded**: zero guest PMUv3, zero host `perf_event` kernel counters, zero CPU PM QoS latency locks, and zero direct AMU counter reads (`SYS_AMEVCNTR0_CONST_EL0` / `SYS_AMEVCNTR0_INST_RET_EL0`), strictly avoiding Cortex-A725 `CONFIG_ARM64_ERRATUM_3821522` on Linux 6.18.67-4k.

## Hardened P0 Fixes in `dijun/`

- **P0-01 / Symbol Minimization**: replaced `mul_u64_u64_div_u64` with overflow-safe pure-C 128-by-64 division (`xk_math_core.h`), `mutex_lock_killable` with exported `mutex_lock_interruptible`, `kick_all_cpus_sync` with exported `smp_call_function`, `kick_process` with serialized per-CPU `smp_call_function_single_async`, and `find_vma` with exported `find_vma_intersection`. Only `kernel_neon_begin` and `kernel_neon_end` remain as minimal core ARM64 FP/SIMD exports (handled via an independent opt-in kernel whitelist add-on with zero CRC drift on all existing exports).
- **P0-06 / Deterministic Destroy and Quarantine**: `xk_vm_unrealize()` binds `XHEE_VM_DESTROY` acknowledgement to host page release (`xk_lifecycle_core.h`). Normal destroy releases guest-writable memory via `unpin_user_pages_dirty_lock(..., true)`. If `XHEE_VM_DESTROY` returns an error after RAM/stub/xrun pages were exposed to EL2, those pages are quarantined (never unpinned/freed back to Linux), the module is poisoned against new VMs, and a module reference is pinned until reboot.
- **P0-08 / `irqfd` Async Lifecycle Closure**: dedicated module workqueue `xk_irqfd_wq`, `vm->irqfd_lock` serialization, separate `vm->ioevent_lock` (eliminating `wqh.lock` lockdep inversion), single-owner `enum xk_irqfd_state` transition under `vm->irq_lock`, waitqueue removal prior to `cancel_delayed_work_sync()`, `flush_workqueue(xk_irqfd_wq)` before VM teardown completes, and `smp_store_release` / `smp_load_acquire` publication for `vm->realized`.
- **P0-10 / Truthful KVM Capability Reporting**: `KVM_CAP_ARM_PROTECTED_VM`, `KVM_CAP_SYNC_MMU`, `KVM_CAP_ARM_PMU_V3`, and `KVM_CAP_ENABLE_CAP_VM` all truthfully return `0`.
