#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: GPL-2.0
"""Static contract, cropping, isolation, and hygiene gate for O1_Xhee2KVM
minimal safe port (third_party/O1_Xhee2KVM/).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

FORBIDDEN_DIJUN_PATTERNS = [
    ("xring,dw-apb-timer", re.compile(r"xring,dw-apb-timer")),
    ("rsv_mem_log", re.compile(r"\brsv_mem_log\b")),
    ("MEMREMAP_WB", re.compile(r"\bMEMREMAP_WB\b")),
    ("xhee_kvm_hyplog", re.compile(r"\bxhee_kvm_hyplog\b")),
    ("xk_udmabuf", re.compile(r"\bxk_udmabuf")),
    ("kset_find_obj", re.compile(r"\bkset_find_obj\b")),
    ("kernfs_find_and_get", re.compile(r"\bkernfs_find_and_get\b")),
    ("VM_HUGEPAGE", re.compile(r"\bVM_HUGEPAGE\b")),
    ("VM_LOCKED", re.compile(r"\bVM_LOCKED\b")),
    ("locked_vm", re.compile(r"\blocked_vm\b")),
    ("perf_event_create_kernel_counter", re.compile(r"\bperf_event_create_kernel_counter\b")),
    ("perf_event_read_local", re.compile(r"\bperf_event_read_local\b")),
    ("perf_event_release_kernel", re.compile(r"\bperf_event_release_kernel\b")),
    ("SYS_AMEVCNTR0", re.compile(r"\bSYS_AMEVCNTR0")),
    ("SYS_AMCNTENSET0", re.compile(r"\bSYS_AMCNTENSET0")),
    ("SYS_AMUSERENR", re.compile(r"\bSYS_AMUSERENR")),
    ("XK_GICR_CTLR_DPG1NS", re.compile(r"\bXK_GICR_CTLR_DPG1NS\b")),
    ("aside_test", re.compile(r"\baside_test\b")),
    ("gap_test", re.compile(r"\bgap_test\b")),
    ("call_test", re.compile(r"\bcall_test\b")),
    ("xk_beyond_cpuset", re.compile(r"\bxk_beyond_cpuset\b")),
    ("irq_force_affinity", re.compile(r"\birq_force_affinity\b")),
    ("reset_control_put", re.compile(r"\breset_control_put\b")),
    ("irq_find_host", re.compile(r"\birq_find_host\b")),
    ("kick_process", re.compile(r"\bkick_process\s*\(")),
    ("kick_all_cpus_sync", re.compile(r"\bkick_all_cpus_sync\s*\(")),
    ("find_vma", re.compile(r"\bfind_vma\s*\(")),
    ("mul_u64_u64_div_u64", re.compile(r"\bmul_u64_u64_div_u64\s*\(")),
    ("mutex_lock_killable", re.compile(r"\bmutex_lock_killable\s*\(")),
    ("hrtimer_setup_sleeper_on_stack", re.compile(r"\bhrtimer_setup_sleeper_on_stack\b")),
    ("hrtimer_sleeper_start_expires", re.compile(r"\bhrtimer_sleeper_start_expires\b")),
]

FORBIDDEN_KBUILD_OBJS = ["hwtick.o", "gic.o", "idle.o", "pmu.o"]

REQUIRED_AUTOLOAD_ISOLATION_PATHS = [
    "xring-modules",
    "xiaomi-modules",
    "configs/O1",
    "configs/xiaomi",
    "scripts/build_all_61867_kmi6.py",
    "scripts/build_domains_618.py",
    "scripts/build_k3_batch_618.py",
    "scripts/build_k4_batch_618.py",
    "scripts/build_k5_batch_618.py",
    "scripts/build_k6_batch_618.py",
]

RX_HOST_PATH = re.compile(r"/home/[a-zA-Z0-9._-]+")
RX_MIDDOT = re.compile(r"[\u00b7\u30fb]")


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify O1_Xhee2KVM minimal safe port contracts")
    ap.add_argument("--repo", default=str(Path(__file__).resolve().parent.parent))
    ap.add_argument("--upstream-ref", default="", help="Optional read-only upstream snapshot dir for byte-level parity")
    ap.add_argument("--json", default="", help="Optional JSON report path")
    args = ap.parse_args()

    repo = Path(args.repo).resolve()
    base = repo / "third_party/O1_Xhee2KVM"
    up_dir = base / "upstream"
    dj_dir = base / "dijun"
    errors: list[str] = []
    checks: list[dict[str, object]] = []

    def record(name: str, ok: bool, detail: str) -> None:
        checks.append({"check": name, "passed": ok, "detail": detail})
        if not ok:
            errors.append(f"{name}: {detail}")

    # 1. Required files and GPL-2.0 provenance
    lic_p = base / "LICENSE"
    up_md = base / "UPSTREAM.md"
    lic_ok = lic_p.is_file() and "GNU GENERAL PUBLIC LICENSE" in lic_p.read_text(encoding="utf-8", errors="replace")
    record("license_gpl2", lic_ok, f"{lic_p.name} present and contains GNU GPL v2")

    up_txt = up_md.read_text(encoding="utf-8", errors="replace") if up_md.is_file() else ""
    prov_ok = (
        "c3e68fb50f3de103fee4019dc30e21b59e0e6a32" in up_txt
        and "ennea" in up_txt
        and "GPL-2.0" in up_txt
    )
    record("upstream_provenance", prov_ok, "UPSTREAM.md records commit c3e68fb, author ennea, GPL-2.0")

    # 2. Optional byte-for-byte upstream source snapshot verification
    omitted_non_source = {"xhee2kvm.svg"}
    up_files = sorted(p.name for p in up_dir.iterdir() if p.is_file()) if up_dir.is_dir() else []
    record("upstream_snapshot_nonempty", len(up_files) == 24, f"{len(up_files)} source/doc files in upstream/")
    if args.upstream_ref:
        ref_dir = Path(args.upstream_ref).resolve()
        ref_files = sorted(
            p.name for p in ref_dir.iterdir() if p.is_file() and p.name not in omitted_non_source
        )
        mismatches = []
        if up_files != ref_files:
            mismatches.append(f"file list differs: {set(up_files) ^ set(ref_files)}")
        else:
            for fn in up_files:
                if sha256_file(up_dir / fn) != sha256_file(ref_dir / fn):
                    mismatches.append(fn)
        record("upstream_snapshot_parity", len(mismatches) == 0, f"mismatches={mismatches}")

    # 3. Kbuild compile-time exclusion check
    kbuild_txt = (dj_dir / "Kbuild").read_text(encoding="utf-8") if (dj_dir / "Kbuild").is_file() else ""
    obj_lines = [ln for ln in kbuild_txt.splitlines() if not ln.strip().startswith("#")]
    obj_blob = "\n".join(obj_lines)
    bad_objs = [o for o in FORBIDDEN_KBUILD_OBJS if re.search(rf"(?<![A-Za-z0-9_]){re.escape(o)}\b", obj_blob)]
    record("kbuild_cropped_objs", len(bad_objs) == 0, f"forbidden objs in Kbuild={bad_objs}")

    # 4. Forbidden hardware takeover / trimmed symbol scan across dijun/
    hits: list[str] = []
    for p in sorted(dj_dir.iterdir()):
        if not p.is_file() or p.suffix not in (".c", ".h", ".S"):
            continue
        txt = p.read_text(encoding="utf-8", errors="replace")
        # Strip C comments for symbol/token scan
        no_cmt = re.sub(r"/\*.*?\*/", "", txt, flags=re.DOTALL)
        no_cmt = re.sub(r"//[^\n]*", "", no_cmt)
        for label, rx in FORBIDDEN_DIJUN_PATTERNS:
            if rx.search(no_cmt):
                hits.append(f"{p.name}:{label}")
    record("dijun_forbidden_tokens", len(hits) == 0, f"hits={hits}")

    # 5. Attribution, default devname=xhee_kvm, default max_vcpus=1, P0-10 caps
    main_txt = (dj_dir / "main.c").read_text(encoding="utf-8")
    life_txt = (dj_dir / "xk_lifecycle_core.h").read_text(encoding="utf-8")
    attr_ok = (
        'MODULE_LICENSE("GPL")' in main_txt
        and 'MODULE_AUTHOR("ennea")' in main_txt
        and 'MODULE_VERSION("0.16")' in main_txt
        and 'xk_devname = "xhee_kvm"' in main_txt
        and "xk_max_vcpus = 1;" in main_txt
        and "case KVM_CAP_ARM_PROTECTED_VM:" in life_txt
        and "case KVM_CAP_SYNC_MMU:" in life_txt
    )
    record("dijun_defaults_and_attribution", attr_ok, "GPL/ennea/0.16, devname=xhee_kvm, max_vcpus=1, P0-10 caps")

    # 6. Zero auto-load references in production trees / batch scripts
    autoload_hits: list[str] = []
    for rel in REQUIRED_AUTOLOAD_ISOLATION_PATHS:
        target = repo / rel
        if target.is_file():
            if "xhee2kvm" in target.read_text(encoding="utf-8", errors="replace"):
                autoload_hits.append(rel)
        elif target.is_dir():
            for fp in target.rglob("*"):
                if fp.is_file() and fp.suffix in (".c", ".h", ".py", ".sh", ".mk", ".conf", ".fragment", ".common", ".dijun", "") and fp.stat().st_size < 2_000_000:
                    if "xhee2kvm" in fp.read_text(encoding="utf-8", errors="replace"):
                        autoload_hits.append(str(fp.relative_to(repo)))
    record("zero_autoload_references", len(autoload_hits) == 0, f"hits={autoload_hits}")

    # 7. Hygiene: zero middot (U+00B7/U+30FB) and zero /home/<user> paths across all committed O1_Xhee2KVM files
    hygiene_bad: list[str] = []
    authored_paths = [
        base / "LICENSE",
        base / "UPSTREAM.md",
        *sorted(up_dir.glob("*")),
        *sorted(dj_dir.glob("*")),
        *sorted((repo / "configs/xhee2kvm").glob("*")),
        *sorted((repo / "tests/xhee2kvm").glob("*")),
        repo / "scripts/build_xhee2kvm_618.py",
        repo / "scripts/check_xhee2kvm_contracts.py",
    ]
    for fp in authored_paths:
        if not fp.is_file():
            continue
        txt = fp.read_text(encoding="utf-8", errors="replace")
        if RX_MIDDOT.search(txt):
            hygiene_bad.append(f"middot:{fp.relative_to(repo)}")
        if RX_HOST_PATH.search(txt):
            hygiene_bad.append(f"host_path:{fp.relative_to(repo)}")
    record("authored_hygiene", len(hygiene_bad) == 0, f"issues={hygiene_bad}")

    summary = {"passed": len(errors) == 0, "total_checks": len(checks), "failed": len(errors), "checks": checks, "errors": errors}
    if args.json:
        jp = Path(args.json)
        jp.parent.mkdir(parents=True, exist_ok=True)
        jp.write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    for c in checks:
        print(f"{'PASS' if c['passed'] else 'FAIL'}  {c['check']}: {c['detail']}")
    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
