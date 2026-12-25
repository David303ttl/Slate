# Slate

Synthesizer firmware, bootloader, library manager and DAW plug-ins for the **PreenFM2 R5** (STM32F405RG).

| Item | Details |
| --- | --- |
| Hardware | PreenFM2 R5 (STM32F405RG), FAT32 USB-A key (512-byte sectors), USB-B host link, DIN MIDI, stereo analog out / 48 kHz USB Audio |
| Synthesis | Bi-timbral monophonic; per-timbre **SUB**, **Acid**, **Wavetable**, **FM**, **Kick** |
| Note sources | DIN/USB MIDI, **LINEAR**, **EUCLIDEAN DIRECT**, **ACID** |
| Desktop & DAW | **Slate Manager** (standalone), **Slate Capture** (VST3), **Slate Editor** (VST3) — Windows x64 (verified); Linux (unverified on hardware/DAW) |
| Firmware stack | C++17 synthesis and application; C11 startup, IRQ and peripherals |
| Contracts & status | [Architecture](docs/architecture/SLATE_ARCHITECTURE.md) · [Tooling contract](docs/architecture/specifications/tooling/development-tooling-boundary.md) · [Status](docs/STATUS.md) |

## Install from Releases

Pre-built binaries and `Slate-Quickstart.pdf` are published on [Releases](https://github.com/David303ttl/Slate/releases) (only **Windows x64** builds are verified on hardware and in a live DAW; Linux builds and host tests have only run in Docker without real USB/ALSA hardware or X11/DAW testing):

- `Slate-v<version>-<platform>.zip` / `.tar.gz`: `bootloader/`, `firmware/`, `manager/SlateManager[.exe]`, `Slate Capture.vst3`, `Slate Editor.vst3`, `Slate-Quickstart.pdf`, `LICENSE`.
- `Slate-v<version>-factory-content.zip`: `SLATE/PROJ/P000` (factory Programs and Patterns) and `SLATE/WAVES/` (shared wavetable banks).

### 1. One-time USB driver setup (`0483:DF11`)

Required on the host before **Slate Manager** can flash over USB-B:

- **Windows:** Enter ROM DFU on the R5 (Step 2 below), open **Zadig**, enable **Options → List All Devices**, select `STM32 BOOTLOADER` (`0483:DF11`), and install **WinUSB**.
- **Linux:** Add a udev rule granting access to `0483:DF11` (`SUBSYSTEM=="usb", ATTR{idVendor}=="0483", ATTR{idProduct}=="df11", MODE="0660", GROUP="plugdev"`) and reload udev rules.

### 2. Flash bootloader and firmware

Never fit or remove **JMP3** while the R5 is powered.

- **First-time install (stock PreenFM2 R5):**
  1. Disconnect USB and power, short **JMP3** on the R5 board, then connect **USB-B** (leave **USB-A** empty).
  2. Open **Slate Manager → Bootloader**, select `bootloader/slate_bootloader_v<version>.bin`, and click **Program bootloader**.
  3. Disconnect **USB-B**, remove the **JMP3** short, and reconnect power/USB-B. The R5 boots into `SLATE RECOVERY`.
  4. Flash `firmware/slate_firmware_v<version>.bin` using either:
     - **Slate Manager → Firmware:** select **ROM DFU** on the R5 Maintenance menu, choose **Slate is already in ROM DFU** in Slate Manager, and click **Flash firmware**.
     - **FAT32 USB key (standalone):** copy `firmware/slate_firmware_v<version>.bin` to `SLATE/FW000001.BIN` on the USB key, fit it in **USB-A**, and run **Firmware Update** from the Maintenance menu.
- **Updating Slate later (no JMP3):**
  - **Over USB-B:** close any DAW holding the `Slate` MIDI port, open **Slate Manager → Firmware**, select **Reset the running Slate through MIDI port** (`Slate`), and click **Flash firmware**.
  - **From USB key:** copy the `.bin` to `SLATE/FW000001.BIN`, hold **MENU/BACK** at power-on (or open **TOOLS → Recovery**), and run **Firmware Update**.

Full flashing and hardware details: [docs/user/02-setup.md](docs/user/02-setup.md#install-or-update-firmware).

### 3. Prepare the USB key

1. Format a USB key as **FAT32** (single MBR partition or superfloppy, 512-byte sectors) and back up existing data.
2. Copy `P000` from `Slate-v<version>-factory-content.zip` (or [banks/SLATE/PROJ/P000](banks/SLATE/PROJ/P000)) to `SLATE/PROJ/P000`, and [wavetable banks](banks/SLATE/WAVES) to `SLATE/WAVES/`. You can expose the fitted key over USB-B via **TOOLS → Recovery → USB Drive** (or hold **MENU/BACK** at power-on).
3. On Slate, browse Programs with **TOOLS → Program** ([controls](docs/architecture/specifications/control/operator-ui-and-scale-contract.md#program-selection)) and Projects with **TOOLS → Projects**.

### 4. Install VST3 plug-ins

Copy `Slate Capture.vst3` and `Slate Editor.vst3` where your DAW scans for VST3 plug-ins (e.g. `%LOCALAPPDATA%\Programs\Common\VST3` on Windows) and rescan. Both appear as VST3 instruments under vendor `David303ttl`:

- **Slate Capture:** records Slate's 48 kHz stereo USB Audio in real time (`MIX` or `SPLIT` A/B mono buses). Enable **TOOLS → Setup → USB Audio → ON** on Slate, set the DAW to 48 kHz, and route MIDI separately.
- **Slate Editor:** edits parameters, automates lanes, and browses USB key libraries over USB MIDI cable 1 (`Slate Control`). Opening a project does not overwrite Slate until **Restore DAW State** is clicked.

Desktop tool details: [docs/user/07-desktop-tools.md](docs/user/07-desktop-tools.md).

## Build from source

- **Host:** Windows 10/11 x64 (PowerShell + Git) or Linux x86_64/aarch64 (`sh`, `curl`/`wget`, `tar`, `sha256sum`, Git, system `gcc`/`g++` >= 10). Rules: [DEVELOPMENT.md](DEVELOPMENT.md), [AGENTS.md](AGENTS.md).
- **Toolchain:** `setup` downloads the pinned Python, CMake, Ninja, Arm GNU Toolchain (and UCRT64 GCC on Windows) into the git-ignored `.toolchain/`, verifying SHA-256 checksums against [toolchain.lock.json](tools/environment/toolchain.lock.json).
- **Desktop tools & VST3 (optional):** requires Visual Studio Build Tools (C++ x64 + Windows SDK) on Windows, or `libasound2-dev` (plus `libx11-dev` and `libgl-dev` for Slate Editor) on Debian/Ubuntu, or `alsa-lib` (plus `libx11` and `libglvnd`) on Arch Linux.
- **Linux status:** Linux builds and host tests (`check`, `test`, `build`, `verify-capture`, `verify-editor`) are tested in Docker only; bare-metal `usbfs` flashing, ALSA rawmidi/USB audio, and live X11/OpenGL VST3/Manager runs are not yet verified on hardware.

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

If PowerShell blocks scripts on Windows, run `Set-ExecutionPolicy -Scope CurrentUser RemoteSigned` once.

| Task | Output / Scope |
| --- | --- |
| `build` | Normal firmware (`distr/firmware/`) and bootloader (`distr/bootloader/`) |
| `verify` | Source checks, host tests, and Normal + bootloader verification |
| `verify-capture`, `verify-editor` | Build and test `distr/Slate Capture.vst3` and `distr/Slate Editor.vst3` |
| `verify-assets` | Verify `banks/SLATE/` against canonical definitions |
| `package-manager` | Freeze standalone `distr/manager/SlateManager[.exe]` |
| `build-quickstart`, `build-docs` | Render `Slate-Quickstart.pdf`, or all 10 user/engine/topic PDFs in `distr/docs/` |
| `verify-all` | Run all checks, host tests, firmware, asset, and VST3 gates |
| `pack-release` | Pack release archives and checksums into `distr/release/` |

- **Hardware-in-the-loop (R5 over USB-B):** Once the Slate bootloader is installed, no ST-Link or **JMP3** is needed for development. Connect **USB-B** (with a FAT32 key in **USB-A**): scripts reset the running firmware into ROM DFU over MIDI SysEx, flash and verify readback (`verify-timing` + `tools/flash_guarded.py --profile timing --enter-dfu`), reboot into the new image, drive controls/panel/diagnostics over USB SysEx, and capture 48 kHz USB Audio through REAPER + Slate Capture ([development loop](tools/README.md#development-loop), [R5 checks](tools/README.md#r5-checks)).

Full CLI, R5 measurement, and release packaging reference: [tools/README.md](tools/README.md).

## Repository map

| Path | Contents |
| --- | --- |
| `firmware/` | Production firmware (synthesis core, engines, application, platform, bootloader) |
| `docs/user/` | User & developer guides ([overview](docs/user/01-overview.md), [setup](docs/user/02-setup.md), [signal chain](docs/user/05-signal-chain.md), [sequencing](docs/user/06-sequencing.md), [modulation](docs/user/15-modulation.md), [desktop tools](docs/user/07-desktop-tools.md)) |
| `docs/architecture/` | Architecture overview and subsystem specifications |
| `docs/STATUS.md` | Current status and R5 Timing budget results |
| `tools/` | `slate.ps1`/`slate.sh` CLI, build/verification tools, Slate Manager, Slate Capture, Slate Editor |
| `definitions/` | Canonical parameter, MIDI, platform, boot, build, preset and wavetable definitions |
| `banks/SLATE/` | Factory project (`P000`) and shared wavetable banks in USB-key layout |
| `tests/fixtures/` | Host and REAPER test fixtures |
| `distr/` | Git-ignored firmware, bootloader, VST3, manager, quickstart and release outputs |

## Licensing

- Copyright (C) 2026 Pawel Marczak. Licence: **GPL-3.0-only**, full text in [LICENSE](LICENSE).
- Scope: firmware, Slate Capture, Slate Editor, tools, tests, build definitions, source templates, generated source and Slate-authored machine-readable definitions.
- Software files carry SPDX copyright and licence notices; comment-free JSON carries none. `check`, `test`, `build` and `verify` reject missing or invalid notices.
- Contributors: name yourself in the `SPDX-FileCopyrightText` line of new files, add your own line to files you change substantively, and keep existing notices. The licence identifier stays `GPL-3.0-only`.
- Third-party components keep their own licences: the toolchain and the desktop-tool dependencies fetched at configure time (VST3 SDK, Dear ImGui).
- Documentation has no separate licence grant.

## Acknowledgments

- Slate runs on the open-hardware PreenFM2 R5 designed by Xavier Hosxe ([Ixox/preenfm2](https://github.com/Ixox/preenfm2), [`hardware/`](https://github.com/Ixox/preenfm2/tree/master/hardware)). The PreenFM2 firmware, also by Xavier Hosxe (GPL-3.0-or-later per its source headers), served as an early reference for bringing up the board.
- Slate firmware is an independent implementation and includes no PreenFM2 source. Board pin assignments (`firmware/platform/board_pins.h`) are facts of the R5 design and match its published R5d netlist and PreenF405 schematic.
- The upstream repository states no licence for its `hardware/` files. Slate redistributes none of them.
- PreenFM2 is a project of its author; Slate is not affiliated with or endorsed by it.
