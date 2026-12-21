# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Prepare the banks of a wavetable manifest as WAVES/Wnnn.BIN files with an audition WAV for each."""

import argparse
from pathlib import Path
import sys

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit("Run with the pinned Python: python -I -S tools/prepare_wavetables.py")
sys.path.insert(0, str(Path(__file__).resolve().parent))

from slate_tools.images import wavetable_author, wavetable_bank


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        banks = wavetable_author.load_manifest(args.manifest)
        wavetable_bank.write_library(banks, args.output)
        audition = args.output / "audition"
        audition.mkdir(exist_ok=True)
        for number, bank in banks.items():
            path = wavetable_bank.bank_path(args.output, number)
            (audition / f"{path.stem}.wav").write_bytes(wavetable_author.audition_wav(bank))
            print(path)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
