# Developer quickstart and HIL

This chapter covers building Slate from source, working with canonical generated parameters, firmware constraints, and running hardware-in-the-loop (HIL) tests over USB-B. Full CLI reference and R5 runners are in `tools/README.md`.

## Build from source

- **Host:** Windows 10/11 x64 (PowerShell + Git) or Linux x86_64/aarch64 (`sh`, `curl`/`wget`, `tar`, `sha256sum`, Git, system `gcc`/`g++` >= 10).
- **Desktop tools & VST3 (optional):** Visual Studio Build Tools (C++ x64 + Windows SDK) on Windows; `libasound2-dev` + `libx11-dev` + `libgl-dev` on Debian/Ubuntu, or `alsa-lib` + `libx11` + `libglvnd` on Arch Linux.
- **Platform verification status:** Windows x64 is verified on hardware and in a live DAW. Linux builds and host tests run in Docker only; bare-metal `usbfs` flashing, ALSA rawmidi/USB audio and live X11/OpenGL desktop/VST3 runs are not yet verified on hardware.

```powershell
git clone https://github.com/David303ttl/Slate.git ; cd Slate
.\tools\slate.ps1 setup
.\tools\slate.ps1 verify
```

```sh
git clone https://github.com/David303ttl/Slate.git && cd Slate
./tools/slate.sh setup
./tools/slate.sh verify
```

`setup` downloads the pinned Python, CMake, Ninja, Arm GNU Toolchain (and UCRT64 GCC on Windows) into `.toolchain/`, verifying SHA-256 checksums against `tools/environment/toolchain.lock.json`.

| Task | Scope / Output |
| --- | --- |
| `generate` | Regenerate `firmware/generated/` and `docs/generated/` from `definitions/` |
| `generate-banks` | Regenerate factory Project `P000` and `WAVES/` into `banks/SLATE/` |
| `check` | Generated freshness, SPDX notices and tracked-doc link checks |
| `test` | Host unit and simulation suites (`--target <name>` for one) |
| `build` / `build-timing` | Normal firmware + bootloader, or Timing firmware (`distr/firmware/timing/`) |
| `verify` / `verify-timing` | Source gates, host tests and image receipts required before flashing |
| `verify-capture` / `verify-editor` | Build and test `distr/Slate Capture.vst3` and `distr/Slate Editor.vst3` |
| `verify-assets` | Verify `banks/SLATE/` against canonical definitions |
| `package-manager` | Freeze standalone `distr/manager/SlateManager[.exe]` |
| `build-quickstart` / `build-docs` | Render `Slate-Quickstart.pdf` or all 10 PDFs under `distr/docs/` |
| `verify-all` | Run every gate and suite above |

## Generated parameters and canonical definitions

Parameters, NRPN/CC bindings, persistence layouts, Flash allocations, DSP tables and editor catalogs have one canonical owner under `definitions/`:

| Input | Generator task | Outputs |
| --- | --- | --- |
| `definitions/parameters/` (`parameters.json`, `identities.json`, `nrpn_layout.json`) | `generate` | `firmware/generated/parameters/` (`parameters.h/.cpp`, `engine_metadata.h`, `midi_map.json`, `preset_bindings.h`, `preset_limits.json`), `firmware/generated/midi/editor_catalog.*`, `docs/generated/parameters/engine_midi.md` |
| `definitions/target/stm32f405.json`, `boot/`, `dsp/`, `midi/`, `diagnostics/`, `wavetables/` | `generate` | `firmware/generated/target/` (`memory_layout.h`, `*_memory.ld`), `boot/`, `dsp/`, `common/`, `diagnostics/`, `wavetables/` |
| `definitions/presets/`, `definitions/wavetables/` | `generate-banks` | `banks/SLATE/PROJ/P000/` and `banks/SLATE/WAVES/` |

- Never hand-edit `firmware/generated/`, `docs/generated/` or `banks/SLATE/`. Edit the canonical JSON or generator/template and rerun `generate` (or `generate-banks`).
- `check`, `test`, `build` and `verify` reject stale or manually modified generated outputs.
- `Slate Editor.vst3` embeds `editor_catalog.json` and checks its 32-byte SHA-256 fingerprint against the R5 `identify` reply; any parameter change requires rebuilding both firmware and editor together.

## Firmware rules and F405 resource envelope

- **Languages:** C++17 (`-std=c++17 -fno-exceptions -fno-rtti`) for synthesis core, engines, application and boot/bootloader; C11 (`-std=c11`) for `firmware/platform/` startup, IRQs and direct-register peripherals. Engines include no platform headers.
- **Real-time & numeric rules:** Binary32 (`float`) or integer arithmetic only (no `double`, `long double`, FP64 literals or FP64 library helpers); no runtime heap, dynamic global/static constructors, virtual dispatch in per-sample DSP, oversampling or internal sample-rate substeps.
- **Cycle budgets (168 MHz):** **127,904 cycles** per 32-frame audio block (~42.03 kHz native rate) and **16,800 cycles** (100 µs) per foreground service slice.
- **Memory placement:** Application state, `ApplicationRuntime`, bounded I/O workspaces and DMA buffers live in **SRAM1** (`112 KiB`); CPU-only synthesis state, scratch and the 16 KiB application stack live in **CCM** (never place a DMA buffer in CCM); code executes from Flash.

## Hardware-in-the-loop (HIL) over USB-B

Once the Slate bootloader is installed on the PreenFM2 R5, no ST-Link or **JMP3** short is needed for day-to-day firmware development. Connect **USB-B** to the host (with a prepared FAT32 key in **USB-A** and the one-time `0483:DF11` WinUSB/udev setup completed):

1. **Automated reset, flash and boot:** `tools/enter_rom_dfu.py` sends a replay-protected SysEx reset over the `Slate` USB MIDI port to enter STM32 ROM DFU. `flash-application` snapshots Flash, writes application sectors 4–11 with exact readback while preserving the bootloader, and `exit-rom-dfu` boots through `0x08000000`.
2. **One-step Timing flash:** Keep a Timing image on the R5 while developing and profiling (`verify-timing`, then `tools/flash_guarded.py --profile timing --enter-dfu`).
3. **Remote control, profiling and audio capture:** `Timing` builds enable DWT cycle probes, foreground slice counters and stack high-water reporting. Runners automate MIDI/SysEx (`Slate` / `Slate Control`), panel buttons, LCD readback, `tools/usb_audio.py`, and isolated REAPER sessions recording 48 kHz USB Audio over the same **USB-B** cable through `Slate Capture.vst3`. Pass `--dfu-exit <exit-session>` to reuse a flashed image across runners.

```powershell
.\tools\slate.ps1 verify-timing
.\.toolchain\python\python.exe -I -S tools/flash_guarded.py --profile timing --enter-dfu
```

| Runner | Image | Scope |
| --- | --- | --- |
| `tools/measure_linear.py`, `tools/measure_sub.py` | Timing | Producer cycle load across engine pairs, modulation, Drive and clock rates |
| `tools/slate.py measure-runtime` | Timing | MIDI/panel/foreground/stack counters (`--midi-port Slate --din-port <port>`) |
| `tools/qualify_panel.py` | Timing | Panel navigation, edits, randomizer, morph, output controls and LCD graph checks |
| `tools/qualify_engine_midi.py` | Timing | Every generated CC and NRPN route across engines, timbres, DIN and USB |
| `tools/qualify_recall.py` | Normal / Timing | MIDI CC0/CC32/Program Change recall across Program, ACID, LINEAR and Euclidean |
| `tools/qualify_sequencer_reaper.py` | Timing | Sequencer articulation, clock, MIDI out, filters, morph modulation and capture latency via REAPER |
| `tools/qualify_sub_playback.py` | Normal | Normal-image SUB audio, articulation and NRPN playback via REAPER |

- **Scratch profiling probes:** Wrap hot spans in `ProfileProbe` / `ForegroundProbe` under `#if defined(SLATE_TIMING)`, run `verify-timing`, flash, measure with `--hot-path`, and read scopes via `tools/profile_scopes.py`. Remove scratch probes before committing.

> **Note** Never modify the bootloader (`service-bootloader --hardware-boot`) without **JMP3** shorted and explicit review. Normal HIL flashing touches application sectors only.

## Architecture and contracts

- `docs/architecture/SLATE_ARCHITECTURE.md`: module map, audio block path, foreground service loop and memory placement.
- `docs/architecture/specifications/`: subsystem contracts (engines, modulation, signal path, MIDI/SysEx, F405 resource envelope, tooling boundary).
- `docs/STATUS.md`: current qualification scope and R5 Timing budget measurements.
