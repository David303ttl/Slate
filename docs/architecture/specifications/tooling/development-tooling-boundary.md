# Local development and standalone F405 build

## Contract

- Local CLI (`tools/slate.ps1 <task> [options]` on Windows x64, `tools/slate.sh <task> [options]` on Linux x86_64/aarch64, running `tools/slate.py` under the pinned Python) over standalone CMake and Ninja with the pinned Cortex-M4F toolchain. No CI or IDE dependency.
- C++17 and C11 under the platform and language boundaries in AGENTS.md. Audits cover the FPU ABI, source policy, generated inputs, linker ownership and reachable runtime.
- The bootloader and application share one [generated target allocation](../platform/bootloader-maintenance-boundary.md#generated-target-allocation). The [parameter generator](../runtime/shared-parameter-contract.md#authored-schema-and-generated-interface) owns parameter artifacts.
- Code, schemas, ledgers, the toolchain lock and generated definitions drive tools and tests. Documentation is never an input.
- Writes require a complete image inspection and exact guarded readback.

## Verification

- Run local checks for the sources a change affects and for both ARM images.
- Keep focused production-source tests for musical behavior, numeric bounds, published formats and recovery.
- Build and host results establish behavior and image fit only. R5 qualification uses representative supported music ([resource envelope](../platform/f405-resource-envelope.md)).

## Local environment and command contract

- The [toolchain lock](../../../../tools/environment/toolchain.lock.json) owns per-platform package URLs and SHA-256 (`windows-x86_64`, `linux-x86_64`, `linux-aarch64`), archive layout, tool paths and version patterns, compile and link option sets, and the rejected ambient variables.
- `setup` (`tools/slate_tools/setup_toolchain.py`) downloads each platform package, verifies its SHA-256 and extracts it into the toolchain directory (`.toolchain/`, or `SLATE_TOOLCHAIN_DIR`). It is the only task that downloads. `slate.ps1` / `slate.sh` installs the pinned Python first.
- Pinned tools resolve only at their locked path under the toolchain directory; `PATH` is not searched for them. On Linux, `hostCc` and `hostCxx` resolve system `gcc`/`g++` on `PATH` and validate version, target architecture and the locked C11/C++17 profile. A missing or wrong-version pinned tool fails with the `setup` command. On Windows, a toolchain directory under `C:\Temp` is rejected.
- Each task validates only the tools it uses. `doctor` validates every pinned tool and probes the host and ARM compilers.
- Variables in `rejectedEnvironment` and `rejectedCMakeProjectHooks` are removed from the task process. Direct CMake configuration outside the CLI rejects them. Compile, link and conversion commands must match the locked option sets exactly. Unknown options and response files fail.
- Paths with spaces and non-ASCII names work. Published artifacts contain no absolute host paths.
- [Task names](../../../../tools/slate_tools/command_contract.py) · [Tools guide](../../../../tools/README.md)
- Sources, fixtures and scripts stay in tracked directories. Factory banks stay in `banks/SLATE/`. Other outputs go to `build/`, `artifacts/` or `distr/`.

### Builds

- `build`: Normal application and bootloader. `build-timing`: Timing application, in `build/firmware-timing`.
- `verify`, `verify-timing`, `verify-assets`, `verify-capture` and `verify-editor` run their scoped gates and write receipts. `verify-all` runs every gate and suite.
- `package-manager`: freezes `SlateManager[.exe]`. `build-quickstart`: renders `distr/docs/Slate-Quickstart.pdf`. `build-docs`: renders the Quickstart, full User Manual, Signal Chain, Sequencer & Modulation, Desktop Tools, and per-engine PDFs under `distr/docs/`. `pack-release`: validates verification receipts, `SlateManager` inspection, all rendered PDFs under `distr/docs/` and `docs/user/guide.json`, then writes release archives under `distr/release/`.
- Optimization (`production.imageOptimization`): application C++17 `-O3`, application C11 `-O2`, bootloader `-O2`. No heap closure.
- Source and image checks: platform-header isolation, generated constants, bounded static state, vectors, layout, constructor and unwind sections, forbidden runtime dependencies (`ELF_FORBIDDEN_SYMBOLS`, including software FP64 helpers), and the ELF attribute audit.
- Image metadata: [application image format](../platform/bootloader-maintenance-boundary.md#application-image-encoding). Source identity covers firmware sources, generated inputs, linker inputs and build settings. Build identity covers the ARM tools and audited commands.
- `definitions/build/image_versions.json` owns both image versions.

| Output | Path |
| --- | --- |
| Application image | `distr/firmware/slate_firmware_v<version>.bin` (with `.elf` and `.map`) |
| Bootloader image | `distr/bootloader/slate_bootloader_v<version>.bin` |
| Timing image | `distr/firmware/timing/` |
| Slate Capture bundle | `distr/Slate Capture.vst3` |
| Slate Editor bundle | `distr/Slate Editor.vst3` |
| Slate Manager | `distr/manager/SlateManager[.exe]` |
| User guides | `distr/docs/` (`Slate-Quickstart.pdf`, `Slate-Manual.pdf`, topic and engine PDFs) |
| Release archives | `distr/release/Slate-v<version>-<platform>.{zip,tar.gz}`, `Slate-v<version>-factory-content.zip` |
| Factory wavetable banks | `banks/SLATE/WAVES/` ([format](../engines/wavetable-flash-profile.md#bank-file-format)) |
| Factory project | `banks/SLATE/PROJ/P000/` |
| Verification receipts | `build/verification/{normal,timing,bootloader,wavetable,preset-bank,capture,editor}.json` |

## Timing build isolation

Normal and Timing builds both enable the producer cycle meter. Timing adds detailed profiling and developer diagnostics. The build audit checks this split. The [realtime kernel](../runtime/realtime-kernel.md#cycle-diagnostics) owns measurement behavior.

## Developer recovery backend

- Platform-dispatched USB control transport (`tools/slate_tools/device/usb_transport.py`): Windows SetupAPI/WinUSB (`windows_usb.py`) and Linux `usbfs`/`sysfs` (`linux_usb.py`), with no external programmer or third-party Python dependency. Windows requires WinUSB bound to `0483:DF11`; Linux requires udev permissions for `0483:DF11`.
- Platform-dispatched host MIDI transport (`tools/slate_tools/device/midi_transport.py`): Windows WinMM (`windows_midi.py`) and Linux ALSA rawmidi (`linux_midi.py`, `/proc/asound` and `/dev/snd/midiC*D*`).
- Exactly one compatible ROM DFU device. USB identity, DFU capabilities and Flash geometry are checked.
- Before erase, a complete Flash snapshot is saved. After programming, every other owner must match the snapshot and the image must read back exactly.
- Application writes require the installed bootloader to equal the verified bootloader BIN. Bootloader replacement is a separate task with hardware ROM entry and explicit user approval.
- No mass erase, unprotect, option-byte or protection writes, and no automatic retry after a partial write. Readout or sector write protection stops programming.
- `exit-rom-dfu` requires a successful `flash-application` session, rereads every owner and leaves through the bootloader base (`0x08000000`), never the application vector. Success deletes both sessions' raw images.
- Bounds (`tools/slate_tools/device/`): 5 s per control transfer (`TRANSFER_TIMEOUT_MS`), 30 s per erase or download (`OPERATION_TIMEOUT_SECONDS`), 900 s per session (`SESSION_TIMEOUT_SECONDS`).
- Entry and exit procedure: [R5 service contract](../platform/bootloader-maintenance-boundary.md#usb-dfu).

## Software licensing gate

[Repository licensing](../../../../README.md#licensing): GPL-3.0-only. `tools/slate_tools/common/licensing.py` requires the `GPL-3.0-only` identifier and at least one dated copyright line, from any holder, in `firmware/`, `tools/`, `tests/` and `cmake/`, the root `CMakeLists.txt` and generated sources. The gate runs with the production build checks. Third-party source is excluded.
