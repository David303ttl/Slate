# Overview

## What Slate is

Slate is firmware for the PreenFM2 R5. It runs two independent monophonic timbres, **A** and **B**.

| Item | Value |
| --- | --- |
| Timbres | A and B, each one voice |
| Engines per timbre | SUB, Acid, Wavetable, FM, Kick |
| Note sources | DIN or USB MIDI, LINEAR, EUCLIDEAN DIRECT, ACID |
| Per-timbre modulation | 3 LFOs, FILTER ADSR, 2 MOD ADSRs, a 1–16 step modulation sequence, 8 routes |
| Filters | CLEAN12, LADDER24, MS20 and DIODE18 low-pass; 6 Drive types; Utility high-pass/low-pass window |
| Output | Analog stereo out and USB Audio (48 kHz, 16-bit, stereo) |
| Storage | FAT32 USB key: Projects, Programs, Patterns, wavetable banks, System Config |
| Desktop tools | Slate Manager, Slate Capture (VST3), Slate Editor (VST3) |

<!-- @generate engine_ids -->

- FM and Wavetable cannot run on both timbres at once. See [Change engine](04-panel.md#change-engine).
- Terms: a **Program** is one saved sound. A **Project** holds 128 banks of 128 Program slots. A **Pattern** is a saved sequence.

## What you need

| Item | Use |
| --- | --- |
| PreenFM2 R5 running Slate | The instrument |
| FAT32 USB stick | Sounds, wavetable banks, System Config, optional firmware files |
| USB-B cable to a computer | MIDI, USB Audio, drive mode, firmware update, Slate Editor |
| Audio connection from the audio jacks, or USB Audio | Listening and recording |
| MIDI source (DIN, or USB through the computer) | Playing notes |
| Windows 10/11 x64 or Linux (x86_64, aarch64) | Slate Manager, Slate Capture, Slate Editor |

## First session

1. Connect the instrument. See [Hardware setup](02-setup.md#hardware-setup).
2. Install the bootloader and firmware if the R5 does not run Slate yet. See [Install or update firmware](02-setup.md#install-or-update-firmware).
3. Prepare the USB key with factory sounds and wavetables. See [Prepare the USB key](02-setup.md#prepare-the-usb-key).
4. Load a Program and play. See [First 10 minutes with the box](03-first-10-minutes.md#first-10-minutes-with-the-box).
5. Learn the panel. See [Panel](04-panel.md#panel).
