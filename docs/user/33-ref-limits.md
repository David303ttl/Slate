# Limits and factory content

## Limits

<!-- @generate limits -->

| Item | Value |
| --- | --- |
| Timbres | 2 |
| LFOs per timbre | 3 |
| Modulation routes per timbre | 8 |
| Modulation sequence steps | 1–16 |
| LINEAR phrase cells | 0–64 |
| ACID timing events | 1–64 |
| Resident ACID slots per timbre | 16 |
| Step conditions | 43 |
| Euclidean steps | 1–64 |
| Held notes per timbre | 16 |
| Internal tempo | 20–300 BPM |
| Firmware files on the key | `FW000001.BIN`–`FW000032.BIN` |
| Audio block | 32 frames |
| Native sample rate | about 42.03 kHz |
| USB Audio | 48 kHz, 16-bit, stereo |

## Factory Programs

Project `P000` holds the factory Programs.

<!-- @generate factory_banks -->

### Categories

<!-- @generate categories -->

## Factory Patterns

Project `P000` also holds the factory Patterns (`B000`: 128 ACID, 128 LINEAR mixed, 16 Euclidean; `B001`: 128 LINEAR kick/percussion, 16 Euclidean).

<!-- @generate factory_patterns -->

## Wavetable banks

<!-- @generate wavetable_banks -->

## Licence

Slate firmware, Slate Capture, Slate Editor, Slate Manager and the development tools are licensed GPL-3.0-only. Copyright 2026 Pawel Marczak. The full text is in the repository file `LICENSE`. Third-party components keep their own licences: the toolchain, the VST3 SDK, Dear ImGui, Python and PyInstaller.
