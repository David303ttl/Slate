# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Incremental native build graph shared by asset tools and host checks."""

from contextlib import nullcontext

from slate_tools.build import toolchain

_configured = False
_lock = nullcontext()


def use_lock(lock) -> None:
    """Serialize host builds with the processes that share this lock."""
    global _lock
    _lock = lock


def adopt(lock) -> None:
    """Join a parent that has configured the host build."""
    global _configured
    _configured = True
    use_lock(lock)


def configure() -> None:
    global _configured
    if not _configured:
        toolchain.run([toolchain.tool('SLATE_CMAKE'), '--preset', 'host-tests'])
        _configured = True


def build_targets(*targets: str) -> None:
    if not targets or any(not isinstance(target, str) or not target.strip() for target in targets):
        raise ValueError('at least one nonempty host build target is required')
    with _lock:
        configure()
        toolchain.run([toolchain.tool('SLATE_CMAKE'), '--build', '--preset', 'host-tests',
                       '--target', *targets, '--parallel'])
