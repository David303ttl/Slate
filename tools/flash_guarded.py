# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Program one verified application profile and exit ROM DFU through the bootloader."""
import argparse
from pathlib import Path
import re
import subprocess
import sys

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit('Run with the pinned Python: python -I -S tools/flash_guarded.py')
sys.path.insert(0, str(Path(__file__).resolve().parent))

from slate_tools.common.paths import ROOT

HARDWARE = ROOT / 'build' / 'hardware'
DEVICE_SESSION = re.compile(r'^\d{8}T\d{6}Z-[0-9a-f]{32}$')
PROFILES = ('normal', 'timing')


def sessions():
    return {path.name for path in HARDWARE.glob('*') if path.is_dir() and DEVICE_SESSION.match(path.name)} \
        if HARDWARE.is_dir() else set()


def run(*arguments):
    command = [sys.executable, '-I', '-S', *arguments]
    print('>', ' '.join(arguments), flush=True)
    subprocess.run(command, cwd=ROOT, check=True)


def device_task(*arguments):
    """Run one guarded device task and return the session directory it created."""
    before = sessions()
    run('tools/slate.py', *arguments)
    created = sorted(sessions() - before)
    if len(created) != 1:
        raise RuntimeError(f'expected one new device session, found {created}')
    return created[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--profile', choices=PROFILES, required=True)
    parser.add_argument('--enter-dfu', action='store_true',
                        help='Enter ROM DFU from the installed application; otherwise ROM DFU must already be active')
    arguments = parser.parse_args()
    if arguments.enter_dfu:
        run('tools/enter_rom_dfu.py')
    flash = device_task('flash-application', '--profile', arguments.profile)
    exit_session = device_task('exit-rom-dfu', '--session', flash)
    print(f'flash session {flash}\nexit session {exit_session}', flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
