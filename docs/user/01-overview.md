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
| Storage | FAT32 USB key: Projects (including factory `P000` Programs and Pattern banks), Programs, Patterns, wavetable banks, System Config |
| Output | Analog stereo out, USB Audio (48 kHz, 16-bit, stereo), and DIN/USB MIDI OUT (sequencer notes, Clock, Transport) |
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

## Documentation set

| Guide | Scope |
| --- | --- |
| `Slate-Quickstart.pdf` | Hardware setup, flashing, first 10 minutes, VST3 setup, developer build and HIL loop |
| `Slate-Manual.pdf` | Complete end-to-end manual and all reference tables |
| `Slate-Signal-Chain.pdf` | [Signal chain](05-signal-chain.md#signal-chain): sources, Utility, Low-pass, Drive, Direct lanes, VCA and output |
| `Slate-Sequencer-and-Modulation.pdf` | [Sequencing](06-sequencing.md#sequencing-and-clock) and [Modulation](15-modulation.md#modulation-and-interaction) and how they relate |
| `Slate-Desktop-Tools.pdf` | [Desktop tools](07-desktop-tools.md#desktop-tools): Slate Manager, Slate Capture (VST3) and Slate Editor (VST3) |
| `Slate-Engine-SUB.pdf` | [SUB engine](10-sub.md#sub-engine) |
| `Slate-Engine-Acid.pdf` | [Acid engine](11-acid.md#acid-engine) |
| `Slate-Engine-Wavetable.pdf` | [Wavetable engine](12-wavetable.md#wavetable-engine) |
| `Slate-Engine-FM.pdf` | [FM engine](13-fm.md#fm-engine) and all 34 algorithm graphs |
| `Slate-Engine-Kick.pdf` | [Kick engine](14-kick.md#kick-engine) |
