# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Check the target CPU, floating-point unit and argument ABI of ELF objects."""
from pathlib import Path
from slate_tools.build import toolchain


def verify_elf_attributes(readelf: str, elf: Path, *, description: str) -> None:
    attributes = toolchain.run([readelf, "-A", str(elf)], capture=True)
    for expected in ("Tag_CPU_arch: v7E-M", "Tag_FP_arch: VFPv4-D16", "Tag_ABI_VFP_args: VFP registers"):
        if expected not in attributes:
            raise RuntimeError(f"{description} lacks {expected!r}; actual attributes:\n{attributes}")
