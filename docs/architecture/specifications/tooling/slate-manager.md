# Slate Manager

The standalone Windows/Linux application for application and bootloader updates, Project libraries and shared wavetable banks on the USB key. It uses the tooling owners below and adds no device protocol.

| Function | Owner modules under `tools/slate_tools/` |
| --- | --- |
| Application and bootloader update | `device/firmware_update.py`, `device/rom_entry.py`, `device/developer_flash.py`, `device/rom_exit.py`, `device/rom_dfu.py` |
| Preset slot files | `common/preset_files.py` (`SlotFile`, `frame_local`, `unframe_local`) |
| Library inspection | `images/preset_reader.py` (persisted fields and sounds), `images/preset_preview.py` (slot summaries), `manager/inspector.py` (display) |
| Project folders | `images/project_files.py` (Project folders, slot transfer, bank reference scan) |
| Wavetable banks | `images/wav_source.py` (WAV decoding), `images/wavetable_author.py` (source conditioning and preparation), `images/wavetable_bank.py` (bank writer and verifier), `images/wave_library.py` (numbered bank edits and their effects) |
| GUI and bundle | `manager/`, `build/manager_package.py`; entry `tools/slate_manager.py` |

## Navigation

- Manager windows use one dark palette. Native OS dialogs follow system settings.
- Library opens at launch. Projects, Library and Wavetables share one SLATE folder. Selecting a key root resolves its SLATE subfolder. Cross-key transfers choose the other folder separately.
- The last selection is stored in `%LOCALAPPDATA%\Slate Manager\folder.txt`. Only an existing directory is restored. Firmware works without a folder.
- Folder changes are blocked during a worker operation. Replacing unsaved Library edits asks for confirmation. Cancelling navigation preserves the folder, document, selectors and edits.
- Double-click an existing Project or press Enter to open its Library. Shared banks are listed on first access after a folder change.
- Library bank choices show each bank's [name](../control/preset-state-and-recovery.md#bank-names). **Rename bank** writes `BANK.SLT` at once, apart from unsaved slot edits. The status bar shows the latest message and the log expands on request.

## Application update

- Admission: the selected `.bin` must pass full [application image admission](../platform/bootloader-maintenance-boundary.md#flash-allocation-and-image-boundary) (manifest, layout identity, vectors and SHA-256) before any device access. Repository build receipts are not required.
- Entry: a [replay-protected public SysEx ROM DFU reset](../control/midi-control-and-sysex-protocol.md#public-frame) on a selected MIDI port (WinMM on Windows, ALSA rawmidi on Linux), or a device already in ROM DFU from the maintenance menu. Exactly one compatible ROM DFU device must enumerate within 10 s (`ENUMERATION_TIMEOUT_SECONDS`).
- Device checks: WinUSB binding (Windows) or `usbfs` access (Linux), valid DfuSe descriptors, ROM Flash geometry, RDP level 0 and no write protection on application sectors. The Manager installs no drivers, changes no protection and performs no mass erase.
- Before erase, the installed bootloader is read and must have valid vectors. Flash is snapshotted. Only application sectors 4–11 are erased and programmed. Bootloader sectors 0–3 are preserved.
- Before exit, the application readback must match exactly and bootloader sectors must match the snapshot. The exit selects `0x08000000` and requires `dfuMANIFEST`. The application vector is never targeted.
- Session files: `%LOCALAPPDATA%\Slate Manager\sessions\<UTC>-<id>\` hold `session.json`, the pre-write snapshot and readbacks. Failed sessions are kept for recovery.

## Bootloader update

Separate **Bootloader** tab (`update_bootloader`, task `slate-manager-bootloader`). Bootloader [replacement is a service operation](../platform/bootloader-maintenance-boundary.md#usb-dfu) and is never part of the application update.

- Admission: the selected `.bin` must fit the bootloader allocation (sectors 0–3) and have valid initial stack and reset vectors. The image carries no manifest, so nothing else identifies it. The user confirms the replacement in a warning dialog showing JMP3 and USB-B.
- Entry: hardware ROM entry only. The user disconnects USB, shorts JMP3 and connects USB-B. No MIDI reset is sent. Exactly one compatible ROM DFU device must enumerate within 10 s.
- Device checks: those of the application update, with the write-protection check on the sectors the image overlaps. The installed bootloader may be damaged or absent and is not required to be valid.
- Flash is snapshotted. Only the bootloader sectors the image overlaps are erased and programmed. Application sectors 4–11 are never written.
- After the write, the bootloader readback must equal the image and the application sector contents must match the snapshot. The Manager does not leave ROM DFU. The user disconnects USB, opens JMP3 and reconnects so the new bootloader validates the application.
- Session files as for the application update.

## Projects and preset slot files

- Projects tab: the 128 `SLATE/PROJ/P000`–`P127` folders hold `PROJECT.SLT` and project-local banks. New creates an INIT Project record. Duplicate, swap, renumber and delete operate on Project folders and their local files. Duplicate and renumber refuse an existing target. A duplicate is published only after the whole folder is copied. A failed swap is undone, and the recovery paths are reported if restoration fails. Delete asks for confirmation. These operations do not copy, rename or delete shared wavetable banks.
- Library edits the selected Project's `PROJECT.SLT` and its bank files under `Ggg/Bbbb` (`PROGRAM.SLT`, `ACID.SLT`, `LINEAR.SLT`, `EUCLID.SLT`), using [generated geometry](../control/preset-state-and-recovery.md#volume-and-slots). The bundled limits supply Project folders, Pattern kinds, labels, paths and extents.
- Load rejects a wrong file size, malformed header, wrong kind or slot, extent overrun, CRC mismatch or invalid local name. A rejected file is not modified. Imported records are bounded by the selected file geometry, and out-of-range source slots are rejected.
- Single-slot export and import transfer the local `SLTR` record (`.sltr`). Exports keep the export suffix and stay outside shared bank folders. A slot import rejects a record of another kind before any change.
- Programs and Patterns support move with shift, swap, copy, clear and rename. Program copies keep their bank numbers. Every slot change restamps its record and CRC.
- Edits bind to the opened path and original bytes. Cancelling navigation restores the selectors. Same-file copies use the open document. An occupied slot asks before it is overwritten.
- Save rejects a file whose bytes differ from the opened bytes, re-admits the encoded image and replaces the target through a same-directory temporary file (`common/files.py`, `os.replace`).

## Library previews

- Previews are read-only summaries of the open document, including pending slot changes. **Used only** filters by record presence and keeps physical slot numbers. Empty files expose all destinations. Unreadable content stays marked **Preview unavailable**. The framing checks above still apply.
- Each occupied Pattern shows a rhythm strip, up to 16 positions per row for the selection. Pattern timing follows the [sequencer contract](../runtime/performance-runtime-and-publication.md).

| Kind | Display |
| --- | --- |
| ACID | Active timing length, meter, grid, notes relative to C3, Accent and outgoing Slide. Only NOTE consumes a pitch. |
| LINEAR | Phrase length, signed semitones from root and note velocity. REST and TIE hide retained note fields. |
| EUCLIDEAN | Rotated pulse positions, Steps, Pulses, Rotation, Source Division and Density Lock. A zero-pulse rhythm occupies its slot. |
| Program | Engine, low-pass type, oscillator or operator settings, referenced shared numbers and frames, using the same decoded fields and bank lanes as the dependency scan. Schematic Amp (not FM), Filter and Mod ADSRs with stored values. |

## Shared wavetable banks

- Each populated `SLATE/WAVES/W000.BIN`–`W255.BIN` is one independently validated bank. Gaps are allowed and W000 is valid. The filename gives the global bank number shared by every Project.
- MORPH banks: 16 frames of 128 samples (`morph_frames`, `morph_cycle_samples`). SINGLE banks: 1–32 independent frames of 256 samples (`single_maximum_frame_count`, `single_cycle_samples`). FM WT operators accept SINGLE banks only. Format: [bank file format](../engines/wavetable-flash-profile.md#bank-file-format). Sharing rules: [shared USB banks](../control/preset-state-and-recovery.md#shared-usb-banks).
- The bank editor imports a validated BIN or WAV audio. Multiple WAV files are read in natural filename order, one cycle each. A single WAV requires an explicit whole cycle or an exact frame length. A divisible `clm ` frame length is suggested when present. Partial frames and non-finite samples are rejected.
- Channels are averaged to mono in binary64 (`wav_source.py`). Each source length is projected onto a periodic Fourier basis ([authoring](../engines/wavetable-flash-profile.md#authoring-and-row-geometry)). Silent or DC-only inputs and frames that lose more than half their AC power at the bank cutoff are flagged. The ordered collection is prepared before SINGLE banks are split. Stored banks convert from their richest row. BIN transfers keep PCM unchanged. Frames can be renamed, reordered or removed as a SINGLE bank.
- Preview: prepared audio is reconstructed at 48 kHz from 240-sample periods (200 Hz, `PITCH_HZ`, `AUDITION_RATE_HZ`). MORPH previews loop whole periods or blend adjacent positions per sample. Validated BIN exports go outside the shared library.
- Bank editor: **New bank** takes sources together. **Save as new** starts at the displayed number and **Replace** changes the selected number for every Project. Double-clicking a bank edits name, type, waves and order. **Import WAV / BIN** replaces the editor contents.

| Source | Import |
| --- | --- |
| Separate single-cycle WAVs | Each whole file is one wave. Order follows numeric filenames and can be changed with ↑ / ↓. |
| One single-cycle WAV | **Whole file**. |
| One wavetable WAV | Samples per frame from the export settings, frame count confirmed. A length that divides the file exactly can still be wrong. |
| One Slate BIN | Validated bank with its name, type and prepared audio. |

- Source waves: exactly one period each, no silence, no extra copy of the first sample. Lengths and WAV rates can differ. Phase and sharp edges are preserved. Flagged rows (silence, channel cancellation, high-harmonic loss) need review before saving.
- SINGLE: independently selectable waves, required for FM. Above 32 waves, each part is previewed in the bank selector and given consecutive free numbers. MORPH: continuous sweep between first and last waves, reduced to 16 positions. MORPH converts to SINGLE by extracting its 16 positions. Lost detail is not recovered, so conversion imports the original WAV.
- Names are 1–16 printable ASCII characters. Preview controls: source-row selection, **Play** (hold position), slider or arrow keys, **Sweep**, **Stop**.
- **Details** lists saved references from the last refresh and **Refresh** rereads the key. Unsaved Library changes are excluded. **More**: Duplicate, Renumber, Copy from key, Export BIN, Delete. Export targets lie outside the shared WAVES folder. A name-only replacement updates the display name directly.
- New banks are saved only to vacant consecutive numbers. Replacement changes only the explicitly selected number and requires any additional numbers to be vacant. Renaming changes the display name only. Assigning a different number changes the reference target.
- Every affected number is reviewed before writing, including vacant destinations and both ends of a move. The review lists affected Project snapshots and Program slots across all Projects, W000 engine defaults, kind and frame consequences, and incomplete reads. Valid neighbours of damaged records stay in the report. Renumbering leaves stored references unchanged.
- Same-key copies keep bank numbers without copying PCM. **Copy to key** resolves all active Program dependencies at their original numbers. Source banks must be valid, and SINGLE for FM. Identical bank files are skipped. The destination slot and shared changes are reviewed together.
- Bank selections whose files no longer match the reviewed state are rejected before review, including damaged files. Reviewed destination files are rechecked before writing. The Program is written last. On failure, completed bank writes are restored where possible, and failed restorations are reported. Power loss can leave a partial multi-file edit.

## Packaging

- `package-manager` installs `tools/environment/manager-packaging.txt` (hash-pinned PyInstaller wheels, build only) into `build/manager-packaging/` and freezes one windowed executable from `tools/slate_manager.py` (with `slate_manager.ico` as the Windows executable icon).
- The bundle carries the `RUNTIME_DEFINITIONS` of `manager/runtime.py` (including `slate_manager.png` and `slate_manager.ico` for window icons) at repository-relative paths. Packaging runs the frozen `--self-check` and fails on any missing definition or import.
- Output: `distr/manager/SlateManager[.exe]` with `inspection.json` (SHA-256, size, Python version, packaging set and definition hashes) and bundled Python / PyInstaller third-party notices.

## Verification

- Test factory Pattern previews, hidden pitch and timing data, zero and full pulse density, invalid fields, all Program engines, shared-folder restoration, cancelled navigation and selection updates in the UI widgets.
- Project lifecycle, slot copies with unchanged shared-bank references, shared-bank authoring, file round trips for both kinds, incomplete dependency scans and replacement warnings, `SLTR` vectors against the independent preset oracle, slot editing and corruption rejection, WAV decoding across supported formats, and the application and bootloader update sequences against a Flash model. Also: preservation of bootloader sectors 0–3, and the self-check in a tree holding only the declared runtime definitions.
