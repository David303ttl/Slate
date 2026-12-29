# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Select the USB Audio setting of the running Normal or Timing image over USB MIDI."""
import argparse
from pathlib import Path
import sys

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit('Run with the pinned Python: python -I -S tools/usb_audio.py')
sys.path.insert(0, str(Path(__file__).resolve().parent))

from slate_tools.device import usb_audio_setting
from slate_tools.device.midi_transport import APPLICATION_PORT


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('state', choices=('on', 'off', 'status'))
    state = parser.parse_args().state
    if state == 'on':
        # A fresh OFF to ON transition starts a new USB source generation.
        usb_audio_setting.enable(APPLICATION_PORT)
    elif state == 'off':
        usb_audio_setting.select(APPLICATION_PORT, False)
    print(f"USB Audio {'ON' if usb_audio_setting.read(APPLICATION_PORT)['enabled'] else 'OFF'}", flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
