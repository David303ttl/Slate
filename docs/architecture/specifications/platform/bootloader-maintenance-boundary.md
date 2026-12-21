# Bootloader, firmware update and maintenance boundary

## Contract

- The Slate bootloader validates the installed application and provides USB Drive, USB-A firmware installation and confirmed ROM DFU.
- The application resolves [shared USB banks](../control/preset-state-and-recovery.md#shared-usb-banks) under the [bank file format](../engines/wavetable-flash-profile.md#bank-file-format) and plays resident data.

## Flash allocation and image boundary

The fixed STM32F405RG has one 1 MiB main Flash array. End addresses are inclusive.

| Owner | F405 erase sectors | Address range | Allocation |
|---|---|---|---:|
| Slate bootloader | 0–3 | `0x08000000–0x0800FFFF` | 64 KiB |
| One application image, including manifest and commit word | 4–11 | `0x08010000–0x080FFFFF` | 960 KiB |

Sector sizes: 16 KiB for sectors 0–3, 64 KiB for sector 4, 128 KiB for sectors 5–11 (`definitions/target/stm32f405.json`).

- The target definition feeds linker scripts, startup and vector relocation, package generation and validation, and the DFU and readback tools. The generated linker scripts `ASSERT` the bounds, and overflow fails the build. Bootloader and application code, constants, initializers and image metadata must fit their allocations.
- Application programming (the USB updater and the developer programmers) writes only sectors 4–11. Out-of-range erase or program operations and malformed lengths are rejected before any Flash change.
- Runtime wavetable bank reads and replacement use the FAT32 USB key. They never erase or program internal Flash.
- One application image. No second slot, rollback copy, request sector or configuration partition.

## Generated target allocation

- `definitions/target/stm32f405.json` is the numeric authority. Generated linker scripts, C constants and host metadata under `firmware/generated/target/` derive from it. Generated ranges use exclusive ends. Named validator invariants reject changes to fixed F405 geometry and locked BOOT allocations.
- Stacks: bootloader, 16 KiB descending from the top of SRAM1 (`0x2001C000`). Application, 16 KiB at the top of CCM (`0x10010000`). Ordinary sections cannot consume either reservation.
- SRAM2 excludes the 16-byte reset record. CCM is CPU-only and cannot hold DMA buffers.
- Linker checks (`firmware/generated/target/{bootloader,application}_memory.ld`): stack bounds equal the allocation, stack top is 8-byte aligned, and the stack does not overlap SRAM1 allocations.
- `--orphan-handling=error` is listed in `required_link_flags` of `memory_layout.json`. The linker script alone does not enable it, so links must pass the flag.
- Startup (shared C11, `firmware/platform/startup.c`): copies and clears `.data`, `.bss`, `.sram2_*` and `.ccm_*` using the generated load, start and end symbols. Leaves `.noinit` and the reset reservation untouched. Selects the linked vector base, enables the FPU and enters C++17 through a C ABI with interrupts masked. Default faults and image termination halt.
- The bootloader reset hook snapshots and consumes requests before section initialization. Application startup never captures or consumes them.
- Stack watermark: startup measures unused stack before reset capture, excluding a 512-byte active-frame guard (`SLATE_STACK_ACTIVE_FRAME_GUARD_BYTES`). Diagnostics report a conservative bound that includes the guard.

## Entry and reset requests

- Normal reset boots a validated application with no maintenance stop. After initializing only the panel-input hardware, the boot code samples raw MENU/BACK every 1 ms (`SLATE_PANEL_SCAN_MS`) across a 50 ms window (`SLATE_ENTRY_WINDOW_MS`). Held throughout the window enters maintenance; otherwise boot continues.
- Entry applies at power-on and ordinary reset. It is independent of application UI code, USB enumeration and a readable user key.
- Before acting on the maintenance menu, the boot code requires release of the entry control (10 ms debounce, `SLATE_BUTTON_DEBOUNCE_MS`).
- No valid application: maintenance is entered automatically. [Preset fallback](../control/preset-state-and-recovery.md#fixed-slot-save-and-load) owns user storage recovery.
- Local entry: confirmed `TOOLS → RECOVERY → MAINTENANCE REQUEST`. The application writes the guarded reset record after confirmation. ROM DFU is selected from maintenance.
- Panel maintenance and the public SysEx ROM DFU reset stop foreground storage service immediately. The application requests audio stop and resets when output is stopped or fault-held. The audio stop deadline forces fault hold if the DAC does not stop. An unfinished save has no success result. Interrupted replacements follow the [fixed-slot save contract](../control/preset-state-and-recovery.md#fixed-slot-save-and-load).
- Boot admission and maintenance access are independent of key presence and filesystem health.
- The panel maintenance request requires confirmation and discloses unsaved working state.

### Reset record

- Location: 16 bytes at `0x2001FFF0–0x2001FFFF` in both linker scripts, outside `.data`, `.bss`, heap, stacks and USB/DMA workspaces.
- Four aligned 32-bit words: magic, command, complement of magic, complement of command (`firmware/boot/reset_contract.h`).

| Constant | Value |
| --- | --- |
| `SLATE_RESET_MAGIC` | `0x534C5251` |
| `SLATE_RESET_MAINTENANCE` (maintenance request) | `1` |
| `SLATE_RESET_ROM_DFU` (ROM DFU request) | `2` |

- Publication (`slate_reset_publish`): invalidate magic, write command and complements, publish magic last, barrier, then request a system reset. There is no persistent Flash request record.
- Early boot snapshots RCC_CSR and the record before section initialization, clears the record and reset flags, then acts on the snapshot (`slate_reset_classify`).
- A record is honored only when the software reset cause is set and no cause other than software or pin is recorded. Pin-only resets do not qualify. Magic, complements and command must be valid. All other records are ignored and cleared. Reset flags are cleared on every boot.
- A valid ROM DFU request takes the early handoff below. A maintenance request enters the maintenance environment. Requests are consumed once and never authorize erase or programming.

## USB Drive

- Enter through the confirmed maintenance request and select **USB Drive**. The fitted USB-A stick is exposed as one writable removable disk over USB-B. Windows owns the filesystem while the screen is active. The bootloader forwards sector reads and writes to the medium. Internal Flash has no disk address.
- Data moves in groups of up to 64 blocks (`msc_group_blocks_max`) through two alternating 32 KiB buffers (`usb_drive.h`, `group_buffers`).
  - READ(10): each sector streams to the host once. The next group is fetched when its buffer is free. The CSW waits for the medium.
  - WRITE(10): the next group is received while the medium writes the current one. Only confirmed groups count. A failed group discards queued data and reports unconfirmed bytes as residue.
  - USB-B bulk OUT: eight-packet queue (`drive_out_slots`).
- Keep USB-B disconnected while the key enumerates and validates its 512-byte block capacity. Show `Waiting for USB key`. BACK remains available.
- Install factory sounds by copying a project folder, such as `SLATE/PROJ/P000`, to the same path on the drive. Eject in Windows, press BACK on the R5 and choose **Boot Synth**. The stick stays fitted. Normal startup skips USB Drive.
- BACK stops accepting new disk commands and resets to maintenance when the outstanding sector request finishes or after 1 s (`exit_timeout_us`), whichever is first.

## Startup implementation contract

- C11 direct-register platform code derived from ST RM0090 register definitions and the Cortex-M4 register contract.
- Panel mapping (`firmware/platform/panel_controls.h`, `board_pins.h`): physical S1 is MENU/BACK at serial bit 3. Encoder 1 uses bits 11 and 13; its push uses bit 5. S2 is not used for boot entry.
- Serial scan: 16 bits per scan (`SLATE_PANEL_SERIAL_BITS`). PA6 parallel-load, PA7 serial data, PA8 clock. Each latch and clock phase is held for at least 500 ns (`SLATE_PANEL_MINIMUM_PHASE_NANOSECONDS`), which is 84 core cycles at 168 MHz. This bounds the serial clock to 1 MHz or less. Before PLL setup, the 16 MHz HSI timebase gives 5.25 µs per phase.
- Encoder: one clockwise detent advances in displayed menu order and wraps. Counterclockwise reverses. A partial detent selects nothing.
- Menu items: Boot Synth, USB Drive, Firmware Update, ROM DFU (`firmware/generated/boot/maintenance.h`).
- Character display: 20×4 OLED, 4-bit interface. PA0 RS, PA1 enable, PA2–PA5 D4–D7, R/W grounded (`SLATE_DISPLAY_*` in `board_pins.h`). Timing: 50 ms power settle, 5 ms and 1 ms initialization spacing, 2 ms clear, 50 µs ordinary command spacing (`display_registers.h`). The interface has no readback and cannot prove an attached display.
- Clock: 12 MHz HSE, PLL M=12, N=336, P=2, Q=7 for 168 MHz. APB1 /4, APB2 /2. Flash latency 5 wait states with prefetch and caches (`clock_registers.h`, `SLATE_FLASH_168MHZ_ACCESS`). Maintenance initializes its own clocks and peripherals.
- Every hardware wait has a finite poll budget and returns failure. No clock or timebase failure authorizes application transfer. Clock, input and display failures stay observable through diagnostics and never trigger Flash operations.
- Raw entry sampling uses the reset HSI timebase before HSE and PLL setup. Samples use absolute 1 ms deadlines over the 50 ms window, both endpoints included, with unsigned counter differences. Any observed release defeats entry.
- Early ROM entry: runs immediately after reset capture, before clock and panel initialization. Enables SYSCFG, maps system memory at address zero, selects the system-memory vector base and transfers using the ROM vectors at `0x1FFF0000` (`SLATE_ROM_VECTOR_ADDRESS`). Interrupt sources and pending states are cleared. The final transfer is a naked assembly boundary that installs privileged Thread MSP and reset masks and branches without using the old stack. ROM reconnect behavior requires R5 execution.
- Image integrity: an original bounded SHA-256 implementation of [FIPS 180-4](https://doi.org/10.6028/NIST.FIPS.180-4) (`firmware/common/sha256.h`). The `Sha256` state is 112 bytes. Admission (`admit_image`, `ImageWorkspace`) uses a caller-owned workspace of 432 bytes: manifest 256, read chunk 64 and hash state 112. Reads are checked and bounded by the declared length. The hash context requires explicit initialization and one finalization.

## Application validation and handoff

- The vector table begins at `0x08010000`. The manifest and commit word sit at image offsets 512–767, inside the first application erase sector, outside the vector table.
- Before every application entry, including Boot Synth, the bootloader requires:
  - a valid commit word;
  - a supported manifest;
  - matching target, layout and boot ABI;
  - a bounded image length;
  - a matching SHA-256 over the installed image.
- Initial stack: 8-byte aligned, inside SRAM1 (below the reset reservation), SRAM2 below the reset reservation, or CCM. Reset vector: Thumb, inside the declared executable range (`image_admission.cpp`).
- Integrity is corruption detection, not authentication.
- Failed validation stays in maintenance with a reason and recovery actions. The bootloader never jumps to a partial image.
- Handoff: stop SysTick and bootloader peripheral and DMA activity. Disable and clear bootloader interrupts, pending NVIC state, pending SysTick and PendSV. Set `VTOR` to the application vector table. Use synchronization barriers. Enter privileged Thread mode with `CONTROL=0` and `PRIMASK=BASEPRI=FAULTMASK=0`, using the application's initial MSP and reset handler. No C or C++ code runs on the old stack. Application startup keeps its vector base and initializes its own clocks and peripherals.

## Application image encoding

Schema 1. `tools/slate_tools/images/application_format.py` owns field order, widths and constants. Target generation emits `application_format.h` and the same descriptor in `memory_layout.json`. Integers are unsigned 32-bit little-endian. Offsets are relative to the manifest unless stated otherwise. Byte arrays are stored verbatim.

| Offset | Bytes | Field / accepted value |
| ---: | ---: | --- |
| 0 | 8 | Magic `SLATEAPP` |
| 8 | 4 | Schema version `1` |
| 12 | 4 | Manifest block size `256` |
| 16 | 16 | Target `stm32f405rg`, ASCII with trailing NUL bytes |
| 32 | 32 | Raw SHA-256 layout identity from generated target metadata |
| 64 | 4 | Required boot ABI `1`; exact equality |
| 68 | 4 | Load address, exactly the generated application base |
| 72 | 4 | Padded image length |
| 76 | 4 | Content length: linked BIN length before trailing alignment padding |
| 80 | 4 | Executable offset from image base (linked `.text`) |
| 84 | 4 | Executable length (linked `.text`) |
| 88 | 32 | Source identity SHA-256 |
| 120 | 32 | Build identity SHA-256 |
| 152 | 32 | Image SHA-256 |
| 184 | 68 | Reserved, all `0xFF` |
| 252 | 4 | Commit `0x534C4154`; erased `0xFFFFFFFF` and all other values are invalid for entry |

- Content includes the complete fixed block and the executable range, and exceeds 768 bytes. Image length is content length rounded up to four bytes. It equals the received file length exactly. Trailing alignment bytes are `0xFF`. Gaps keep linker zero fill and are covered by the digest. No appended container bytes are accepted.
- The executable offset is at least 768, the length is positive, and the range lies within content.
- Image SHA-256 covers image bytes in increasing address order, omitting only offsets 664–695 (digest) and 764–767 (commit).
- Source identity (`image_source_identity`, `tools/slate_tools/build/production.py`): SHA-256 over every input in sorted repository-relative POSIX order. Each path and content is prefixed by its unsigned 64-bit little-endian byte length, with CRLF normalized to LF. Inputs: the image's firmware sources and included headers, `memory_layout.json`, `<image>_memory.ld`, root `CMakeLists.txt`, the production and image CMake inputs. Then the image build configuration and the production preset identity, as canonical JSON.
- Build identity (`_build_identity`): SHA-256 of canonical JSON. Contents: ARM compile profile, common compile flags, ARM tool versions, the ARM toolchain package SHA-256, ARM runtime libraries, and the audited compile and link commands.
- `build` emits and reads back `build/firmware/slate_application.developer.bin` through the host verifier. Packaged developer BINs contain a valid commit word. Raw application BIN and HEX keep the erased metadata reservation and are not boot-admissible.
- `verify` covers deterministic packaging, fixed wire and hash vectors, malformed lengths, incompatible metadata, integrity and commit errors, destination bounds, padding and invalid vectors.

## Maintenance boundary

Normal runtime owns audio, musical MIDI, UI and bounded foreground storage. USB Host MSC and filesystem callbacks publish completion to foreground and leave audio state untouched. Wavetable playback uses validated bank data resident in RAM. Maintenance requires stopped audio and exclusive access before changing the application.

### Firmware from USB

- Select `Firmware Update` in stopped-audio maintenance, including when the installed image is invalid. The picker lists occupied [firmware slots](../control/preset-state-and-recovery.md#firmware-files). Enc1 selects a slot. BACK resets to maintenance. One PUSH starts validation, programming, verification and reboot.
- Copy the offline-verified `slate_application.developer.bin` to a firmware slot on the key. Shared boot admission checks the selected file, including its exact length and packaged commit word, before erase. Programming rewinds the same file and checks the attachment epoch. Install deadline: 120 s from PUSH through verification (`install_us`).
- Writer order: erase sector 4 first and check that the commit word reads erased. Erase sectors 5–11. Stream aligned chunks, skipping the commit word. Generated bounds restrict erase and program operations to the application. USB transactions finish before each Flash operation, and USB service runs between chunks. The USB key is read-only.
- Timeouts (TIM2 counter): sector 4 erase 1.2 s (`FLASH_ERASE_METADATA_TIMEOUT_US`), other sector erase 2.2 s (`FLASH_ERASE_LARGE_TIMEOUT_US`), word program 200 µs (`FLASH_PROGRAM_TIMEOUT_US`). Launch, busy poll and timeout reset execute from initialized SRAM1 with interrupts masked. A busy timeout requests a system reset. The writer resets the Flash caches before physical readback.
- Shared admission verifies the physical readback with the commit word erased. The installer compares length and SHA-256 with the admitted file and checks the attachment and deadline before commit. It programs the valid commit word last and reads it back before the normal reset. On failure, the picker shows an error and resets to maintenance for a USB retry or confirmed ROM DFU. An interrupted install leaves an image that normal admission rejects.

| Display row | Picker text (`firmware/generated/boot/maintenance.h`) |
| --- | --- |
| 1 | `FW FROM USB` |
| 2 | `FW000002.BIN` |
| 3 | `ENC1: SELECT` |
| 4 | `PUSH INSTALL  BACK` |

Rows are padded to 20 cells (`SLATE_DISPLAY_COLUMNS`). Failures show a short error.

### USB DFU

USB DFU is the developer and recovery flashing path and the [Slate Manager application update path](../tooling/slate-manager.md#application-update).

- Maintenance `ROM DFU` confirms the action, writes the one-shot request and resets the MCU. Early startup consumes the request before normal clock, USB or maintenance initialization. It maps system memory, sets the ROM vector base, loads MSP and reset entry from `0x1FFF0000` and branches with the reset interrupt-mask state. The F405 sequence follows [ST AN2606](https://www.st.com/resource/en/application_note/an2606-stm32-microcontroller-system-memory-boot-mode-stmicroelectronics.pdf).
- Any installed application accepts the [replay-protected public SysEx ROM DFU reset](../control/midi-control-and-sysex-protocol.md#public-frame). It stops audio before ROM entry.
- After programming, readback and owner-preservation checks, `exit-rom-dfu` authenticates the named flash session, repeats all owner reads, validates the installed bootloader vectors, selects `0x08000000` and requires the ROM's `dfuMANIFEST` response. The ROM then hands control to the Slate bootloader, which performs normal application validation. The operation never targets the application vector directly. Manual reset or power cycling is the fallback.
- Software ROM entry does not clear or power-cycle the character OLED.
- Hardware entry (BOOT0 high and BOOT1 low at reset, reserved for recovery when software entry is unavailable, including a damaged bootloader, and for bootloader provisioning) uses JMP3 on the identified R5 assembly. With USB as the only power source: disconnect USB, short JMP3, connect the USB-B device cable. Return by disconnecting USB, opening JMP3 and reconnecting. Do not move the short while powered. Do not confuse the USB-A user-key host port with the USB-B device port. BOOT0 returns low before normal boot.
- Bootloader replacement is a separate service operation through hardware ROM entry. Explicit user approval is required before any bootloader replacement. A layout change that needs replacement does not authorize it. The application programming path and the maintenance menu cannot replace the bootloader or change protection settings. The [Slate Manager bootloader update](../tooling/slate-manager.md#bootloader-update) is the separate service operation for the Windows user.
- [Windows guarded tasks](../tooling/development-tooling-boundary.md#developer-recovery-backend) provide distinct application and bootloader service operations over WinUSB. Sequence: `python tools/slate.py device-info`, then `python tools/slate.py preview-bootloader`. Only `python tools/slate.py service-bootloader --hardware-boot` writes the bootloader. After its readback succeeds: `python tools/slate.py preview-application`, then `python tools/slate.py flash-application` for the packaged developer application. Device tasks require exactly one present compatible ROM DFU device.
- Neither programming operation mass-erases or changes protection. Both stop on read-protected Flash or on write protection of an intended sector. Normal application tasks cannot write the bootloader. Complete pre- and post-readbacks establish that the bootloader is preserved. No permanent protection setting is selected. BOOT-006 owns image and readback SHA-256 evidence.
- Different installed layout: verify application and bootloader compatibility for the selected layout, ask the user before replacing the bootloader, and program the matching application only after compatible boot admission. Application images require the current generated layout identity.

## Verification

- Check linked and packaged images and guarded programming against the generated Flash ownership and SRAM request and stack bounds. Verify exact readback of the application and the preserved bootloader.
- Host tests cover malformed reset requests, rejected images and interrupted installation.
- R5 checks cover normal boot, maintenance entry, Boot Synth, USB Drive and ROM DFU. [Guarded device workflow](../../../../tools/README.md#development-loop).
- Shared bank reads and replacement leave the application running and cause no internal Flash erase or program operation.
