# Preset state and storage

Owners: [storage arbiter](../../../../firmware/application/storage_arbiter.cpp), [preset operation](../../../../firmware/application/preset_operation.cpp), [preset codec](../../../../firmware/application/preset_codec.cpp), [storage workspace](../../../../firmware/application/preset_storage_workspace.h), [storage job](../../../../firmware/application/preset_storage.cpp), [FAT32 volume](../../../../firmware/application/fat32.cpp), [preset lifecycle](../../../../firmware/application/preset_lifecycle.cpp), [pattern lifecycle](../../../../firmware/application/preset_lifecycle_patterns.cpp), [MIDI recall](../../../../firmware/application/midi_recall.cpp), [bank edit and browse](../../../../firmware/application/wave_bank_work.cpp), [wavetable reader](../../../../firmware/common/wavetable_assets.cpp). Generated limits: [preset limits](../../../../firmware/generated/parameters/preset_limits.json), [preset bindings](../../../../firmware/generated/parameters/preset_bindings.h).

## Contract

| Object | Persisted state |
| --- | --- |
| Timbre Program | One engine's applicable sound fields, modulation state, global bank numbers, authored frame and position. One slot of a Project Program bank. |
| Project | Working sounds A and B including unsaved edits; Mute; per-timbre mode, trigger, roots and pitch shapes; LINEAR phrases; Euclidean settings; native ACID working and selected slots; per-timbre Program bank and slot; per-timbre morph Program bank and slot; morph amount; shared tempo. The folder name gives the Project number. |
| System Config | Startup Project, output mode, screensaver, USB Audio, MIDI routes, groups and Thru sources, per-timbre receive channels and switches, clock source. |
| Pattern | One resident ACID, LINEAR or Euclidean pattern record. Catalog source handles are runtime state. |
| INIT | Firmware defaults used when no valid startup Project is adopted. |

- The active Project defaults to P000.
- Successful Project load and save select the destination, clear MIDI bank selectors and queued recalls (`MidiRecall::reset_project`) and drop Pattern source links. A save still selects the destination when newer edits or a pending LINEAR phrase keep the Project dirty.
- Bank Select and Program Change address Program and Pattern banks of the active Project (`MidiRecall`).
- Program recall replaces the selected timbre's sound and keeps sequence state, the other timbre and System Config. Project recall restores the saved setup and leaves transport stopped. Working edits and portable imports stay unsaved until saved.
- Each timbre keeps a Program address, initially bank 0 slot 1 (`preset::initial_program_address`). Program load, save and kept audition set it; Project load restores it. The address does not change the embedded sound or dirty state. An unavailable address shows `Untitled` and `----`.
- Projects exclude editor drafts, Pattern source handles, live transport phase and cursors, held MIDI roots, pending notes, queues and volatile Master Gain.
- A Pattern source handle is valid only for its active Project, media epoch and captured resident revision.

## Volume and slots

- One FAT32 volume on the USB-A MSC key. Accepted geometry: a superfloppy or one populated primary partition in MBR entry 1 (`FatVolume::partition_table`), 512-byte sectors, 1–64 sectors per cluster in powers of two, two FAT copies (`FatVolume::boot_sector`). Other geometry is rejected before any write.

| Record | Path | Limits and owner |
| --- | --- | --- |
| System Config | `SLATE/CONFIG.SLT` | Unbanked, one record. `preset::config_file` |
| Project | `SLATE/PROJ/Pppp/PROJECT.SLT` | Unbanked; the record sits in slot 1 (`preset::project_record_slot`). |
| Program bank | `SLATE/PROJ/Pppp/Ggg/Bbbb/PROGRAM.SLT` | 128 slots (`preset::slot_max`). |
| Pattern bank | `SLATE/PROJ/Pppp/Ggg/Bbbb/ACID.SLT`, `LINEAR.SLT`, `EUCLID.SLT` | 128 slots per kind (`preset::pattern_kinds`). |
| Bank name | `SLATE/PROJ/Pppp/Ggg/Bbbb/BANK.SLT` | One record in slot 1 (`preset::bank_name_slot`). |
| Shared bank | `SLATE/WAVES/Wnnn.BIN` | W000–W255 (`wavetable_format::max_banks`). |

- Projects P000–P127 (`project_count`). Each Project addresses 128 bank numbers (`bank_count`) in groups of 16 (`banks_per_group`). Bank 0–127 maps to `Ggg/Bbbb`: group = bank ÷ 16 as two digits, bank folder = bank as three digits.
- Slot files hold fixed sector-aligned records with no catalog header. Maximum record sizes from [preset limits](../../../../firmware/generated/parameters/preset_limits.json):

| Record | Local max bytes | Portable max bytes |
| --- | ---: | ---: |
| System Config | 245 | — |
| Project | 8,763 | — |
| Program | 2,162 | 2,158 |
| ACID / LINEAR / Euclidean Pattern | 166 / 228 / 239 | 147 / 209 / 220 |
| Bank name | 40 | — |

### Bank names

- A bank name belongs to one bank folder of one Project and covers its Programs and Patterns. A missing or unreadable `BANK.SLT` means unnamed.
- The panel reads it when the Program screen opens or changes bank or media (`PresetLifecycle::start_bank_name_read`). A recall or save interrupts the read.
- `BANK NAME` mode renames it (`PresetLifecycle::start_bank_name_write`). The name is required; a rename of an empty bank creates its folder.
- Slate Manager renames it on the mounted key. Program and Pattern slot copies do not carry it; a Project copy does.

### Directory scan

Scans count 32-byte directory entries against these limits (`fat32_volume.h`, `fat32.h`):

| Directory | Entry limit |
| --- | ---: |
| Root | 512 |
| `SLATE` | 64 |
| `PROJ` and `WAVES` | 512 (128 project folders or 256 bank files, 2 dot entries, 64 spare entries) |
| Project folder | 64 |
| Group and bank folders | 32 each |

- Scans validate mirrored chains, directory identity and entry type. Loops, duplicate names, malformed chains and incomplete scans never establish vacancy or absence.
- A save checks free space for the full path and file before writing.
- A bank scan returns the populated-bank count and bitmap for a banked kind. A browse page reports whether the kind's file exists (`Fat32::scan_banks`).
- Pattern DELETE clears the selected record. Program and Project deletion are not exposed.

### Slot ownership

- Each timbre keeps one volatile Pattern source handle per kind: active Project, bank, slot, payload CRC, media epoch and resident revision.
- SAVE requires the same epoch and matching payload CRC. SAVE AS selects an explicit destination. RENAME updates the record name and CRC. DELETE clears matching handles. Project load and save and portable import clear the relation.

## USB-A block transport

Owners: `firmware/platform/usb_host_port.c` (OTG_HS in embedded full-speed PHY mode, one nonperiodic channel) and `firmware/common/usb_msc.cpp` (`UsbMsc`).

- One submission carries a whole data phase. The OTG_HS IRQ (priority 3) writes IN data into the submitter's buffer and feeds OUT packets as the TX FIFO drains. Audio (0), DIN (1) and USB-B device (2) have higher urgency.
- One alternate-zero SCSI transparent BOT interface, full-speed bulk endpoints, LUN 0. Probe: INQUIRY, TEST UNIT READY, REQUEST SENSE, READ CAPACITY(10).
- READ(10) and WRITE(10) move 1–64 blocks (`msc_group_blocks_max`). Application single-sector I/O uses one block in the MSC workspace. Group reads fill the caller's buffer and report the received block prefix (`streamed_blocks`).
- The BOT CSW signature, tag, residue and actual length must match before a completion is published.
- After a NAK or STALL, the acknowledged packet prefix sets the next submission. Packet retry after a NAK waits at least 100 µs (`retry_packet_us`).
- Command timeout: 1 s from issue (`command_us`). Enumeration: 3 s (`enumeration_us`).
- A transient read retries once within its original deadline (warming and aborted-command sense only).
- Recovery: at most once per attachment (`recovery_used_`). BOT reset and both halt clears after configuration, or a port reset before configuration. Uncertain writes are not replayed.

## Firmware files

- Maintenance scans `SLATE` for `FW000001.BIN`–`FW000032.BIN` (`MaintenanceFiles::slots` = 32). Numbering may be sparse. Files list in slot order within the 10 s browse deadline after mount.
- Duplicate owned names or an incomplete scan fail the browse. Only the selected file streams. Cluster count, mirrored links and end-of-chain must agree with its directory size.
- Admission and installation: [firmware from USB](../platform/bootloader-maintenance-boundary.md#firmware-from-usb).

## Foreground service and memory

- One application foreground owner admits mount, browse, save, recall, startup and public object transfer. One bounded job owns one semantic candidate. The codec handles records, FAT32 handles media I/O, and the control and sequencer owners capture and adopt state.
- Work advances in bounded slices. Media waits yield to audio refill.

| Work | Slices | Owner |
| --- | --- | --- |
| Save | Capture, then record encode | `Phase::capture`, `Phase::store` |
| INIT Project | Shared fields and INIT pattern; each timbre's sequence fields; each sound | `project_initialization_parts` |
| Project adoption morph state | One write per timbre | `PresetMorph::adopt_project_sound` |
| Config restore and capture | 8 fields per slice | `PresetLifecycle::visit_config_step` |

- The media epoch is 32-bit. It fences handles, directory cursors, confirmations and asynchronous completions. Request identity fences completions against workspace reuse.
- Disconnect, reset or shutdown retires the epoch. Bytes stay allocated until DMA and controller use end. Epoch exhaustion rejects new admission until restart (`UsbMsc::new_epoch`).
- Mount I/O waits for an active transfer to release the lane. A media error reading sector zero polls every 100 ms (`fat::mount_poll_us`) within the attachment deadline.

| Operation | Bound |
| --- | --- |
| Mount per attachment | 3 s absolute (`fat::mount_us`) |
| USB control or MSC command | 1 s from issue |
| Transient read retry | One retry within the original deadline |
| Transport recovery | One reset per attachment; uncertain writes are not replayed |
| Startup restore through commit decision | 3 s from application startup (`PresetLifecycle::startup_duration_us`) |
| Interactive storage job | 10 s from submission or the last accepted continuation (`fat::job_duration_us`) |

The earliest applicable deadline wins. Candidate, job and workspace maxima: [F405 resource envelope](../platform/f405-resource-envelope.md#preset-job-overlap).

## Fixed-slot save and load

- SAVE validates the directory entry, exact file size, mirrored chain and slot extent, then writes only the selected slot sectors. New files are allocated and initialized before their directory entries publish. Success follows the final WRITE(10). Padding is zero-filled.
- LOAD validates record identity, format value, length, CRC and semantic payload before adoption. Missing, empty, malformed or unreadable records leave live state unchanged.
- Startup falls back to INIT when Config or the selected Project cannot be read.
- A WRITE(10) can remain in media cache. Power loss can damage the selected slot; a later load rejects it.

## Factory project

P000 is generated from [official_banks.json](../../../../definitions/presets/official_banks.json), its Program sources and [patterns.json](../../../../definitions/presets/patterns.json) into [banks/SLATE/PROJ/P000](../../../../banks/SLATE/PROJ/P000). Factory banks populate [banks/SLATE/WAVES](../../../../banks/SLATE/WAVES).

Banks, names, categories and shared banks: [factory Programs](factory-programs.md). Patterns: B000 holds ACID, LINEAR and Euclidean, B001 LINEAR kick and percussion (all 128 slots) and Euclidean. B000 LINEAR slots: 1–20 and 65–80 bass, 21–36 and 81–92 riffs and leads, 37–48 and 93–102 stabs and plucks, 103–112 drones, 49–64 and 113–122 kick and percussion, 123–128 effects.

### Portability

- Same-key Program copy keeps global bank numbers and never writes shared files.
- A Project folder omits shared waveforms. For a different key, resolve every referenced bank, compare destination content and handle conflicts before copying to the same numbers. Report missing dependencies and incomplete scans.

## Save and recall

- Panel, MIDI and public SysEx requests use the same preset owner. A complete candidate is validated, engine pairing is checked and bank numbers are resolved. State publishes at the engine and sequencer boundaries. Rejected or busy work leaves live state unchanged.
- One timbre at a time runs FM or WT. A recall that would place a second FM or WT timbre returns `WT/FM IN USE` (`FatStatus::engine_pair`).
- The recall FIFO holds 8 entries (`MidiRecall::capacity`). A recall held at confirmation, or beyond the FIFO, returns BUSY. Dequeue revalidates source generation, route and filter permissions and receive switches (`MidiRecall::source_current`).
- A save captures committed values and the working revision of its scope. It clears that scope's dirty baseline only if the captured revisions still match after the write. Program save cannot mark a Project clean.
- Program recall checks only targeted unsaved sound. Project recall checks the complete candidate. Public object import changes working state and requires an explicit save.
- Startup loads valid System Config or compiled defaults, then the selected Project or INIT. The first accepted playable note, START/CONTINUE, explicit recall, or working-state or config edit takes over a pending startup load. A ready startup candidate cannot overwrite that action. Passive clock, filtered input and read-only queries do not take over. Removing or reinserting media does not replace live state.
- Recall preparation resumes across foreground slices. An incomplete candidate is invisible to audio. A superseding request retires its candidate. Publication adopts only a complete validated state.

## Persistence record contract

- One record grammar. Format value `1` (`preset::initial_version`). Unsupported records fail validation without mutation. Integers are little-endian.
- Local envelope: 20 bytes. Portable Program and Pattern objects: 16-byte `SLPO` envelope without catalog identity. Portable Patterns omit the storage name. System Config, Project and Bank name have no portable form.

| Local offset | Size | Field |
| ---: | ---: | --- |
| 0 | 4 | `SLTR` |
| 4 | 2 | Format value `1` |
| 6 | 1 | Object kind: Program 1, Project 2, Config 3, ACID 4, LINEAR 5, Euclidean 6, Bank name 7 |
| 7 | 1 | Reserved, zero |
| 8 | 2 | Slot |
| 10 | 2 | Reserved, zero |
| 12 | 4 | Payload length |
| 16 | 4 | CRC-32/ISO-HDLC |
| 20 | Declared length | Payload |

| Portable offset | Size | Field |
| ---: | ---: | --- |
| 0 | 4 | `SLPO` |
| 4 | 2 | Format value `1` |
| 6 | 1 | Object kind |
| 7 | 1 | Reserved, zero |
| 8 | 4 | Payload length |
| 12 | 4 | CRC-32/ISO-HDLC |
| 16 | Declared length | Payload |

- CRC-32/ISO-HDLC (`crc_polynomial` 0xEDB88320, init and xor-out `0xFFFFFFFF`). Local records cover header bytes 0–15 and the payload. Portable records cover bytes 0–11 and the payload. Sector padding is excluded.
- Local and portable Programs start with a 20-byte zero-padded printable ASCII name and one category byte indexing [categories.json](../../../../definitions/presets/categories.json). Index 0 is `----`. Unknown indexes are rejected.
- Pattern names are up to 15 printable ASCII bytes.
- A Bank name payload is one 20-byte zero-padded printable ASCII name.

### Semantic payload

- A parameter list starts with a 16-bit field count. Each field holds a 2-byte persistence ID, a codec tag, a 1-byte value length and the value.
- Codec tags: 1 binary32, 2 signed 32-bit integer, 3 ASCII enum token, 4 unsigned one-byte bank number (asset reference).
- IDs are strictly ascending. The payload contains exactly the generated fields for the object and engine. Invalid fields, duplicate or unknown IDs, trailing bytes and invalid engine combinations are rejected.

| Kind | Payload |
| --- | --- |
| Program | Name, category, engine selector and applicable generated sound fields. |
| Project | Shared fields including loop length and Start Loop; A and B sounds and Project fields; per timbre the 64 Euclidean step cells, LINEAR phrase, 16 resident ACID patterns and selected slots. |
| System Config | Shared Config fields, then A and B Config fields. |
| Native ACID Pattern | 64 pitch bytes, 64 timing bytes, then Length, Meter and Grid (3 bytes). Pitch bits encode note, octave, Accent and outgoing Slide. A timing byte holds NOTE/REST/TIE in bits 0–1 and the COND code in bits 2–7. Generated validation owns legal codes and ranges. |
| LINEAR Pattern | Count byte, then steps of 3 bytes: kind byte (NOTE/REST/TIE in bits 0–1, COND in bits 2–7), signed pitch offset, velocity. An empty phrase is invalid for a catalog Pattern. |
| Euclidean Pattern | Generated Euclidean rhythm fields, including Velocity Random, then 64 cells of 2 bytes: COND byte, velocity byte. Validated as one rhythm. |

## Shared USB banks

- The filename gives the global number. All 256 byte values are valid bank numbers.
- WT sounds store both bank numbers and both authored POS/FRM pairs. Each FM operator keeps its selector settings and depends on a bank only when its waveform is WT. A resolved flag distinguishes absence from W000. Built-in FM, SUB and Acid need no files.
- Sounds never store a bank digest, bank kind, sample or Project-wide selector.
- FM WT operators accept SINGLE banks only (`WavetableResidency`, `FatStatus::unsupported`).
- Exact generated field sets, tags, lengths, CRC and end-of-record checks reject unsupported layouts before mutation, including portable import.
- Save writes only accepted state. Neither save writes the other file. Overwriting a slot cannot change the snapshot.
- Recall resolves the embedded sounds or the selected Program only. Validation before adoption covers both sounds, dependencies, media epoch, request identity, control generations and queued permissions. Staged sequence changes roll back on rejection.
- Reloading a number reads current metadata even if RAM holds that number. The validated digest and frame are compared before reuse.
- A recall that neither replaces nor introduces a WT or FM sound leaves the other timbre's resident banks unchanged.
- Sound equality compares authored values. Program metadata belongs to A. LOAD B and blending preserve it. A category draft affects Program dirty state only. Categories have no scalar, modulation, CC or NRPN binding.
- Replacing a bank number changes every later recall of a sound that references it, including saved snapshots. Published RAM banks stay playable after removal.
- Direct lookup scans the bounded directory for one unambiguous short name. Catalog pages hold 16 entries with one presence bit each. Pages are invalidated on epoch change. Incomplete or ambiguous scans never establish absence.
- Bank format and resident lifetime: [bank format](../engines/wavetable-flash-profile.md#bank-file-format).

## Per-timbre preset morph

- Storage: `authored_a` and `morph_b` per timbre in `MorphStore` (SRAM2 `.sram2_bss`, `firmware/application/preset_morph.h`). The effective blend `blend(A, B, m)` with `m ∈ [0.0, 1.0]` is `ControlSnapshot::values`, held in the CCM synthesis runtime (`firmware/core/synthesis_kernel.h`).
- **Authoritative A:** panel display, encoder edits, MIDI CC/NRPN edits, MIDI TX, SysEx and editor readback, and Project save read and write `authored_a` through one editable view.
- **Morph result save:** while morph is active, Program save and `SLPO` export capture the blend at the authored amount without MORPH modulation. The new Program's A, B, amount, A's Program address and dirty state are unchanged. Saving waits for a pending morph plan. Overwriting an occupied slot, including A's or B's, requires confirmation.
- **Edits:** with both amounts zero, sound edits stage directly and mirror accepted values into `authored_a`. While morph is active with a positive amount, edits apply to A and the blend restages. Pending A edits survive the first nonzero blend.
- **Same-engine rule:** morph is active only when `b_loaded` and `morph_b.engine == authored_a.engine`. A mismatch leaves B loaded and stored but suspends morph (`ENGINE MISMATCH`; audible sound stays `authored_a`).
- **Interpolation laws** per parameter, declared in the generated schema:
  - `native`: binary32 lerp.
  - `editor_scale`: lerp in index space across `editor_positions`.
  - `snap`: switches at 0.51 rising and 0.49 falling (`morph_snap_rise_threshold`, `morph_snap_fall_threshold`).
  - Blended `(filter.utility.base, filter.utility.width)` passes `UtilityFilterPrepared::constrain()` before staging.
- **Semantic modulation routes:** active `(source, destination)` pairs match regardless of slot index.
  - `|unique(A ∪ B)| ≤ 8` (`SLATE_MODULATION_ROUTE_COUNT`): all unique routes stay active over `[0, 1]`, A-only scaled by `(1 − m)` and B-only by `m`.
  - Above 8 (`plan.routes.over_eight`): matched routes interpolate over `[0, 1]`. Unmatched A routes fade to 0 at 0.5. Unmatched B routes fade `0 → depth` over `[0.5, 1.0]`. Crossings use the 0.51/0.49 hysteresis.
- **MORPH destination:** `morph.amount` (`PERF MORPH`, CC 106, performance scope, all engines). A MORPH route moves the morph targets at the modulation refresh rate. The authored amount stays the displayed, stored, readback and dirty-tracked value, and the only amount the foreground reblend uses. Targets and exclusions: [modulation](../runtime/modulation-contract.md).
  - A's MORPH rows keep their A slots at full depth at every `m`. B's MORPH rows are stored and ignored.
  - With no B loaded, an engine mismatch or Audition bypass, the route has no targets. Destination selection stays available.
- **Shared USB banks:** with distinct WT or FM banks in A and B, `WavetableResidency` pins A and B in two of its three PCM pairs (`wavetable_pair_count`). The third pair serves fade retirement and loading. Crossing 0.51/0.49 swaps published banks without USB I/O. A bank edit on a timbre with B loaded builds its request from authored A and stages A at amount zero (`PresetMorph::stage_bank_edit`); B's pair is then pinned again and the blend restages (`finish_bank_edit`). Audition releases B's pinned pair (morph is bypassed) and restores it when Audition ends.
- **Dirty tracking:** changing `morph.amount`, `LOAD B` or `CLEAR B` marks the Project dirty only. Program A's state is unchanged.
- **Project reload:** the Project is adopted first. Each timbre's B Program is then restored from `(morph.program_bank, morph.program_slot)` when slot ≠ 0. A missing, corrupt or engine-mismatched B record sets `b_loaded` false without failing Project load or mutating stored data.

### Failure and cancellation

- A missing required WT file, an FM WT operator selecting a MORPH bank, malformed data or a failed transfer rejects the whole candidate. A live failure preserves the playing sound and its controls. Unusable startup uses stopped INIT.
- Only established absence of an FM WT bank silences that operator alone. The authored frame is retained and the effective frame clamped. A missing required bank never resolves to W000.
- A confirmed panel selection supersedes pending I/O. Cancellation is by request identity; stale completions are discarded after transport ownership drains. BACK cancels a pending audition and restores from pinned RAM.
- A WT or FM original keeps its engine claim. The other timbre refuses a WT or FM recall with BUSY until the audition ends. Latency bounds: [playback contract](../engines/wavetable-flash-profile.md#responsiveness).
- [Slate Manager](../tooling/slate-manager.md) owns destructive-operation warnings, dependency scans and cross-key copies.

## Verification

- Host record coverage: [preset tests](../../../../tools/slate_tools/checks/preset_tests.py), [preset codec harness](../../../../tests/host/preset_host.cpp), [FAT32 harness](../../../../tests/host/fat32.cpp).
- Host tests cover removal, timeout, power-loss and damaged-media paths.
- R5 checks cover normal use: mounted-key save and load; startup takeover and INIT fallback; shared bank resolution, cancellation, replacement, failed second-lane reads and audio and input behavior. During mount, browse, save and recall, verify playable audio, timely input, foreground slice limits, and no storage-related underruns or deadline misses.
