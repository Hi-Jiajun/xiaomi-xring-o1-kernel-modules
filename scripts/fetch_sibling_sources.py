#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Fetch verified GPL-2.0 sibling kernel module sources from MiCode branches.

Recovers the 15 vendor modules omitted from dijun-v-oss plus the core suspend/
resume driver x_sys_pm.c from violin-v-oss, recording exact branch, commit SHA,
upstream path, and SHA-256 provenance in sibling-recovered/MANIFEST.json.
Vendor UFS firmware hex-array headers are explicitly excluded to preserve the
zero-proprietary-firmware repository boundary.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

REPO_SLUG = "MiCode/Xiaomi_Kernel_OpenSource"

# Excluded binary/firmware hex-array headers (never imported into source repo)
EXCLUDED_BASENAMES = {
    "HG_HBL190_1001.h",
    "XBSTOR_UFS2_2_0316.h",
}

SIBLING_SPECS = [
    {
        "module": "hwid",
        "branch": "vili-r-oss",
        "paths": ["drivers/misc/hwid.c", "include/linux/hwid.h"],
        "notes": "Bucket B #1: hwid.ko core GPL-2.0 reference",
    },
    {
        "module": "xring_sys_pm",
        "branch": "violin-v-oss",
        "paths": ["xring-modules/drivers/pm"],
        "notes": "Bucket C #1 (same XRING O1 SoC): core suspend/resume driver x_sys_pm.c",
    },
    {
        "module": "sc96231_comp",
        "branch": "violin-v-oss",
        "paths": ["xiaomi-modules/mca/mca_hardware_ic/wireless_ic/sc96231_tx"],
        "notes": "Bucket B #2: sc96231 wireless TX/RX driver (same XRING O1 family)",
    },
    {
        "module": "xm_charger",
        "branch": "violin-v-oss",
        "paths": ["xiaomi-modules/mca/mca_pogo/battmngr", "xiaomi-modules/mca/mca_pogo/inc"],
        "optional_paths": ["xiaomi-modules/mca/mca_pogo/inc"],
        "notes": "Bucket B #3: xm_charger.ko sources from violin-v-oss",
    },
    {
        "module": "nanosic_platform",
        "branch": "violin-v-oss",
        "paths": ["xiaomi-modules/mca/mca_pogo/extSOC"],
        "notes": "Bucket B #4: nanosic_platform.ko sources from violin-v-oss",
    },
    {
        "module": "xm_battmngr_init",
        "branch": "violin-v-oss",
        "paths": ["xiaomi-modules/mca/mca_pogo/init"],
        "notes": "Bucket B #5: xm_battmngr_init.ko sources from violin-v-oss",
    },
    {
        "module": "xm_utils",
        "branch": "violin-v-oss",
        "paths": ["xiaomi-modules/mca/mca_pogo/utils"],
        "notes": "Bucket B #6: xm_utils.ko sources from violin-v-oss",
    },
    {
        "module": "miev",
        "branch": "yupei-w-oss",
        "paths": ["drivers/staging/miev"],
        "notes": "Bucket B #7: miev.ko exception event driver",
    },
    {
        "module": "cpq",
        "branch": "yupei-w-oss",
        "paths": ["block/cpq"],
        "notes": "Bucket B #8: cpq.ko block I/O scheduler",
    },
    {
        "module": "xm_usb_pri_interface",
        "branch": "shuntian-x-oss",
        "paths": ["drivers/usb/gadget/function/xm_usb_pri_interface.c"],
        "notes": "Bucket B #9: xm_usb_pri_interface.ko USB gadget function",
    },
    {
        "module": "mi_mempool",
        "branch": "sheng-u-oss",
        "paths": ["drivers/staging/mi-perf/mi_mempool"],
        "notes": "Bucket B : mi_mempool.ko memory pool",
    },
    {
        "module": "xm_power",
        "branch": "shennong-u-oss",
        "paths": ["drivers/power/xm_power"],
        "notes": "Bucket B #11: xm_power.ko power interface",
    },
    {
        "module": "mi_thermal_interface",
        "branch": "zeus-s-oss",
        "paths": [
            "drivers/thermal/mi_thermal_interface.c",
            "drivers/thermal/mi_thermal_interface.h",
            "include/linux/mi_thermal_interface.h",
        ],
        "optional_paths": [
            "drivers/thermal/mi_thermal_interface.h",
            "include/linux/mi_thermal_interface.h",
        ],
        "notes": "Bucket B : mi_thermal_interface.ko independent baseline",
    },
    {
        "module": "mi_memory",
        "branch": "zeus-s-oss",
        "paths": ["drivers/misc/mi-memory"],
        "notes": "Bucket B #13: mi_memory.ko DRAM/UFS info sysfs",
    },
    {
        "module": "iorap2",
        "branch": "yupei-w-oss",
        "paths": ["mm/launch_boost"],
        "notes": "Bucket B #14: iorap2.ko launch boost prefetcher",
    },
    {
        "module": "ufs_ffu",
        "branch": "erhu-w-oss",
        "paths": ["drivers/scsi/mi_ufs/mi_ffu"],
        "notes": "Bucket B #15: ufs_ffu.ko driver logic only (firmware hex arrays excluded)",
    },
]


def clean_env() -> dict[str, str]:
    env = dict(os.environ)
    for k in ("HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy", "ALL_PROXY", "all_proxy"):
        env.pop(k, None)
    return env


def gh_api_json(endpoint: str, env: dict[str, str], allow_404: bool = False):
    proc = subprocess.run(["gh", "api", endpoint], env=env, capture_output=True, text=True)
    if proc.returncode != 0:
        if allow_404 and "404" in proc.stderr:
            return None
        raise RuntimeError(f"gh api {endpoint} failed: {proc.stderr.strip()}")
    return json.loads(proc.stdout)


def gh_api_raw(endpoint: str, env: dict[str, str]) -> bytes:
    proc = subprocess.run(
        ["gh", "api", endpoint, "-H", "Accept: application/vnd.github.raw+json"],
        env=env,
        capture_output=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"gh api raw {endpoint} failed: {proc.stderr.decode('utf-8', 'replace').strip()}")
    return proc.stdout


def fetch_tree(branch: str, remote_path: str, dst_root: Path, env: dict[str, str], allow_404: bool, excluded_log: list[dict]) -> list[dict]:
    data = gh_api_json(f"repos/{REPO_SLUG}/contents/{remote_path}?ref={branch}", env, allow_404=allow_404)
    if data is None:
        return []

    records: list[dict] = []
    if isinstance(data, list):
        for entry in sorted(data, key=lambda x: x["name"]):
            ename = entry["name"]
            epath = entry["path"]
            etype = entry["type"]
            if etype == "dir":
                records.extend(fetch_tree(branch, epath, dst_root, env, allow_404=False, excluded_log=excluded_log))
            elif etype == "file":
                if ename in EXCLUDED_BASENAMES:
                    excluded_log.append({
                        "branch": branch,
                        "upstream_path": epath,
                        "size": entry.get("size", 0),
                        "reason": "excluded proprietary UFS firmware hex-array blob header",
                    })
                    continue
                records.extend(fetch_tree(branch, epath, dst_root, env, allow_404=False, excluded_log=excluded_log))
        return records

    # Single file
    fname = data["name"]
    if fname in EXCLUDED_BASENAMES:
        excluded_log.append({
            "branch": branch,
            "upstream_path": data["path"],
            "size": data.get("size", 0),
            "reason": "excluded proprietary firmware blob header",
        })
        return []

    if data.get("encoding") == "base64" and data.get("content"):
        raw = base64.b64decode(data["content"])
    else:
        raw = gh_api_raw(f"repos/{REPO_SLUG}/contents/{data['path']}?ref={branch}", env)

    if b"\x00" in raw:
        excluded_log.append({
            "branch": branch,
            "upstream_path": data["path"],
            "size": len(raw),
            "reason": "excluded binary file containing NUL bytes",
        })
        return []

    local_rel = Path(branch) / data["path"]
    out_file = dst_root / local_rel
    out_file.parent.mkdir(parents=True, exist_ok=True)
    out_file.write_bytes(raw)
    records.append({
        "local_path": str(local_rel),
        "upstream_path": data["path"],
        "bytes": len(raw),
        "sha256": hashlib.sha256(raw).hexdigest(),
    })
    return records


def main() -> int:
    ap = argparse.ArgumentParser(description="Fetch verified MiCode sibling GPL-2.0 kernel module sources.")
    ap.add_argument("--out", default="sibling-recovered", help="Output directory inside repository.")
    args = ap.parse_args()

    out_root = Path(args.out).resolve()
    out_root.mkdir(parents=True, exist_ok=True)
    env = clean_env()

    branch_commits: dict[str, str] = {}
    for spec in SIBLING_SPECS:
        br = spec["branch"]
        if br not in branch_commits:
            ref_info = gh_api_json(f"repos/{REPO_SLUG}/commits/{br}", env)
            branch_commits[br] = ref_info["sha"]

    manifest_modules = []
    excluded_files: list[dict] = []
    total_files = 0
    total_bytes = 0

    for spec in SIBLING_SPECS:
        mod = spec["module"]
        br = spec["branch"]
        optional = set(spec.get("optional_paths", []))
        mod_files: list[dict] = []
        for rpath in spec["paths"]:
            mod_files.extend(
                fetch_tree(br, rpath, out_root, env, allow_404=(rpath in optional), excluded_log=excluded_files)
            )
        if not mod_files:
            raise RuntimeError(f"Failed to recover any files for {mod} from {br}")
        total_files += len(mod_files)
        total_bytes += sum(f["bytes"] for f in mod_files)
        manifest_modules.append({
            "module": mod,
            "branch": br,
            "commit_sha": branch_commits[br],
            "notes": spec["notes"],
            "file_count": len(mod_files),
            "files": mod_files,
        })
        print(f"[RECOVERED] {mod:<22} branch={br:<15} files={len(mod_files):<3} sha={branch_commits[br][:12]}")

    manifest = {
        "upstream_repo": REPO_SLUG,
        "license": "GPL-2.0-only",
        "recovered_module_count": len(manifest_modules),
        "bucket_b_count": 15,
        "bucket_c_core_count": 1,
        "total_files": total_files,
        "total_bytes": total_bytes,
        "excluded_blobs": excluded_files,
        "modules": manifest_modules,
    }
    (out_root / "MANIFEST.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"SIBLING_RECOVERY_PASS modules={len(manifest_modules)} files={total_files} bytes={total_bytes} excluded_blobs={len(excluded_files)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
