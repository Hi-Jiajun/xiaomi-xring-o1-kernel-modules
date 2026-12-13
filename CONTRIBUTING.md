**English** | [简体中文](CONTRIBUTING.zh-CN.md)

# Contributing to xiaomi-xring-o1-kernel-modules

## License & Developer Certificate of Origin (DCO 1.1)

All kernel driver sources, patches, Kbuild files, and test harnesses in this repository are licensed under **GNU General Public License v2.0 only (`GPL-2.0-only`)**.

Every commit **must** include a DCO 1.1 sign-off line (`git commit -s`):

```text
Signed-off-by: Your Name <your.email@example.com>
```

Every newly authored source file, script, header, Makefile, Kbuild, or YAML workflow **must** carry an `SPDX-License-Identifier: GPL-2.0-only` header in the top 6 lines.

## Hard Hygiene & Compliance Boundaries

1. **Zero Proprietary Binaries or Firmware Blobs**: Never commit `.ko`, `.o`, `.bin`, `.img`, `.ta`, `.fw`, `.wmfw`, or vendor firmware hex-array headers (such as UFS FFU particle firmware arrays).
2. **Zero Device Tree Duplication**: Device tree sources (`.dts`/`.dtbo`) belong exclusively in the upstream devicetree repository (`xiaomi-dijun-devicetree`), never duplicated here.
3. **Zero Broken Symlinks**: Run `python3 -B scripts/fix_oss_symlinks.py --check --root .` before committing.
4. **Offline L1-L3 Regression Gates**: Every functional driver change must pass:
   - **L1**: Host tri-mode unit tests (`Normal` + `ASan+UBSan+LSan` + `TSan`) and/or KUnit tests;
   - **L2**: Compile-time `_Static_assert` ABI layout checks, `kcfi-ko-gate.py` (`got_relocs=0`, `weak_undef=0`, `.this_module=0x680`, `kcfi_mismatch=0`), `abi-gate.py` zero KMI drift, and `check_repo_hygiene.py --check-dco`;
   - **L3**: Golden binary protocol vector replay and 4-core SMP QEMU `6.18.32-4k` module load/unload stress checks.
