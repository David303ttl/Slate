# MIDI sound control and diagnostic transport


## Owners

| Concern | Owner |
| --- | --- |
| Capture, framing, port admission | [`midi_service.cpp`](../../../../firmware/application/midi_service.cpp) `MidiService`; [`midi_capture.c`](../../../../firmware/platform/midi_capture.c) |
| Channel matching, notes, sustain | [performance routing](../runtime/performance-routing-and-note-ownership.md#2-admission-and-input-precedence) |
| Shared clock and transport | [shared transport](../runtime/performance-runtime-and-publication.md#shared-transport) |
| Sound and performance edit admission | [`midi_edit_dispatcher.cpp`](../../../../firmware/application/midi_edit_dispatcher.cpp) `MidiEditDispatcher` |
| Bank Select, Program Change, recall queue | [`midi_recall.cpp`](../../../../firmware/application/midi_recall.cpp) `MidiRecall`; `PresetLifecycle::accept_program_message` in [`preset_lifecycle.cpp`](../../../../firmware/application/preset_lifecycle.cpp) |
| Public SysEx dispatch and sessions | [`public_sysex_service.cpp`](../../../../firmware/application/public_sysex_service.cpp) `PublicSysExService`; [`public_midi.cpp`](../../../../firmware/application/public_midi.cpp) `PublicMidi` |
| Scalars, catalogs, libraries, transfers | [`public_editor.cpp`](../../../../firmware/application/public_editor.cpp), [`public_catalog.cpp`](../../../../firmware/application/public_catalog.cpp), [`public_library.cpp`](../../../../firmware/application/public_library.cpp), [`public_object_transfer.cpp`](../../../../firmware/application/public_object_transfer.cpp) |
| Timing diagnostics | [`diagnostic_midi.cpp`](../../../../firmware/application/diagnostic_midi.cpp) `DiagnosticMidi` |
| Generated contracts | [`wire.json`](../../../../definitions/midi/wire.json), [`midi_map.json`](../../../../firmware/generated/parameters/midi_map.json), [`editor_catalog.json`](../../../../firmware/generated/midi/editor_catalog.json), [`parameters.json`](../../../../definitions/parameters/parameters.json) |

## Generated parameter edits

- DIN and USB `cable 0` accept generated writes for timbre SOUND, ENV, MOD and PERF fields with a `midi` binding (`midi_map.json`, scope `timbre`).
- Scope `performance`: `acid.*`, `euclidean.*`, `linear.*`, `sequencer.*`, `pitch.*`, `morph.amount`, `output.*` (including `output.timbre_mute`, Project-persisted).
- Scope `global`: `transport.internal_tempo`, `transport.loop`, `transport.loop_bars`, `transport.start_loop`. A global write is queued once (`MidiEditDispatcher::enqueue_performance`).
- `morph.amount`: CC106 and NRPN; `float32`, persisted per timbre in the Project (`parameters.json`).
- `engine.selector.engine` NRPN codes: `0` SUB, `1` ACID, `2` WAVETABLE, `3` FM, `4` KICK.
- Outside the write surface: System Config (`midi.*`, `system.*`, `output.master_gain`), other TOOLS controls, panel actions, editor selections and read-only fields. Their `parameters.json` entries carry `nrpn_excluded`. Device-scope scalars are reachable only through USB public SysEx.
- Engine switches that need confirmation are rejected on DIN and return a confirmation reply on USB (`public_editor.cpp`, `ControlStageStatus::confirmation_required`).

## Wavetable selection

Ordered CC pairs from `midi_map.json` `cc_pairs`; high byte first, low byte second.

| Parameter | High CC | Low CC | Range |
| --- | --- | --- | --- |
| `engine.wt.osc1.bank` | 85 | 111 | 0–255 |
| `engine.wt.osc2.bank` | 87 | 33 | 0–255 |

- First CC stores its value per `[port][channel]` in `MidiEditDispatcher::pairs_`. The matching low CC writes `high × 128 + low` through `slate_parameter_validate`, so a high value above 1 is ignored.
- A low CC without a stored high value has no effect.
- Any other control change on that port and channel clears the stored high value (`MidiEditDispatcher::accept`). Any non-control channel message, Program Change or Bank Select clears it too (`interrupt_pair` in `application_runtime.cpp`).
- Reset, RX disable, group disable and channel change clear it (`reset_source`, `retire_groups`, `fence_channel`).
- DIN and USB latch independently. CC0, CC32 and Program Change keep their Bank Select roles.

## Edit application order

- Sound targets: at most `midi_edit_target_capacity` (16) pending targets. Overflow is dropped and counted (`MidiEditDispatcher::enqueue_targets`).
- Performance records: `midi_performance_edit_capacity` (4). Overflow is dropped and counted (`enqueue_performance`).
- Each record stores the binding, route and phrase or ACID slot identity captured at admission. `take_next` and `target_current` revalidate binding generation, route generation, engine mask and channel before application. Stale targets are removed.
- Performance records apply in capture-time order within the block window (`next_performance_edit`, `MidiBlockWindow::precedes`).
- Ordered parameter edits carry the capture time of their completing byte or USB Event Packet ([physical MIDI](physical-midi-service-and-resource-contract.md#input-delivery-and-recovery)).
- Render handoff: at most `maximum_block_due_event_records` (12) due musical records per block, with `midi_performance_edit_capacity` additional edit records (`block_input_events.h`).
- Source generation change, RX disable and System Reset retire the affected source's pending edits (`synchronize_source`, `retire_groups`, `reset_source`, `retire_performance_edits`).

## CC shortcuts

- A direct shortcut is one 7-bit Control Change on the timbre's receive channel. It does not depend on NRPN selection (`MidiEditDispatcher::enqueue_cc`).
- Resolution uses `slate_parameter_cc_binding(engine_mask, cc)` for each timbre's active engine. One CC may address different fields on disjoint engine sets.
- Generated examples ([`midi_map.json`](../../../../firmware/generated/parameters/midi_map.json) `cc`):

| CC | Parameter | Projection |
| --- | --- | --- |
| 5 | `engine.{sub,fm,wt}.articulation.portamento_time` | native range 0–5 s |
| 7 | `output.timbre_level` | editor grid, centre wire 64 |
| 14 | `mod.lfo.1.rate` | `lfo_rate` editor scale |
| 65 | `engine.{sub,fm,wt}.articulation.portamento_mode` | switch OFF/ON |
| 68 | `engine.{sub,fm,wt}.articulation.transition` | switch: 0–63 RETRIGGER, 64–127 LEGATO |
| 102 | `engine.{sub,fm,wt}.articulation.portamento_mode` | choice codes OFF 0, ON 1, AUTO 2 |
| 106 | `morph.amount` | editor grid, 1001 positions |

- Protocol controllers take no parameter route: CC0/32 (Bank Select), CC6/38 (Data Entry), CC96/97 (increment/decrement, no effect), CC98–101 (NRPN/RPN selectors).
- CC120–127 are Channel Mode messages and are reserved on every engine (`MIDI_CHANNEL_MODE_FIRST_CC`, `parameter_validation.py`).
- The generator accepts CC32–63 and CC88 only as the low byte of an ordered pair (`MIDI_STANDARD_PREFIX_CC`, `parameter_validation.py`).
- CC64 sustain and CC120/123 scoped cleanup belong to the [note owner](../runtime/performance-routing-and-note-ownership.md#lifecycle-and-release).
- Queued targets whose binding or route generation changed are retired; no edit publishes to a replacement binding.

## NRPN automation

### Address and target

| Field | Span | Index |
| --- | --- | --- |
| `linear.step_kind`, `linear.step_offset`, `linear.step_velocity`, `linear.step_condition` | 64 | one-based cell `s`: `base + s − 1` |
| `euclidean.step_condition`, `euclidean.step_velocity` | 64 | step position; no slot or incarnation |
| `acid.length`, `acid.meter`, `acid.grid` | 16 | resident slot |
| `acid.pitch_*`, `acid.time_*` | 1024 | `(slot − 1) × 64 + (position − 1)` |

- Address = `128 × MSB + LSB`. `16383` (`127:127`) is null (`nrpn_null_address`). Musical addresses are `0x0000–0x3FFE`; the USB-only scalar band is `0x4000–0x40FF` (`wire.json` `public_scalar_band`).
- LINEAR writes carry the route's `phrase_identity`. ACID writes capture the resident slot identity at admission (`capture_acid_slot`) and apply only while it still matches.
- Panel page, A/B selection and editor cursor do not affect the address.
- Scope decides fan-out: `timbre` fields reach each matching timbre with an applicable binding on the receive channel. `performance` and `global` fields are queued once per admitted route set.

### Selector and Data Entry

- Selector: CC99 (MSB) and CC98 (LSB), in either order. Each half replaces its pending value. A complete pair selects the address (`select_address`). An unassigned, null, system-scope or span-zero address leaves no selection.
- The first selector byte clears the current selection and Data Entry latch.
- CC6 on a binding without `nrpn_requires_fine` writes the 7-bit value at once. On a binding with `nrpn_requires_fine` (Utility Base and Width, WT and FM bank numbers) it latches the MSB and waits for CC38.
- CC38 after a fine-capable binding writes `128 × MSB + LSB`. Repeated CC38 refines the latched MSB. On a coarse-only binding CC38 has no effect.
- CC6 or CC38 while a selector half is pending clears the partial selector and writes nothing.
- CC101, CC100 and CC121 clear the channel's selection, partial selector and Data Entry latch (`clear_channel`).
- Clears also run on source generation change, RX disable of the parameter group and channel generation change. Consumed protocol CCs produce no write.

### Value projection

- Enum and Boolean NRPN values carry choice codes in CC6 (7-bit) or a 14-bit wire value with `wire % 128 == 0`, code `wire / 128` (`slate_parameter_nrpn_value`). Boolean false/true are `0`/`1`. Unassigned codes are rejected.
- `linear.step_kind` codes: NOTE `0`, REST `1`, TIE `2`.
- Numeric editor grids: for wire `w`, maximum `M` (127 or 16383) and last position `P` (positions − 1), the position is `round(w × P / M)`, halves upward (`midi_grid_position`, `parameters.cpp`). Panel and MIDI share this resolver.
- Centred controls reach their zero position at wire 64 (`center_wire`).
- `nrpn_requires_fine` is true for `filter.utility.base` and `filter.utility.width`; both bytes are required.
- Bank numbers are absolute 0–255 on NRPN (`absolute_bank_number`, `requires_fine`): CC6 carries the high bit (0 or 1), CC38 the low seven bits.
- `owner_constraints.coupled_utility_window` applies to Base and Width.

### Generated map

- `midi_map.json` is the sole NRPN and CC allocation record for firmware and the controller map; NRPN addresses come from [`nrpn_layout.json`](../../../../definitions/parameters/nrpn_layout.json) ([layout rules](../runtime/shared-parameter-contract.md#nrpn-layout)). The [generated engine controller reference](../../../generated/parameters/engine_midi.md) renders the engine routes.
- Regenerate producers, consumers and fixtures together when the layout changes.

## Program Change

| Message | Effect |
| --- | --- |
| CC0 `v` | Library: `0` Program, `1` ACID, `2` LINEAR, `3` Euclidean. Clears the stored bank LSB (bank 000). Values 4–127 are not supported and block Program Change until a valid CC0 or selector reset. |
| CC32 `v` | Bank `0`–`127` of the active project's library. Library defaults to Program when CC0 has not been sent. |
| PC `p` | Slot `p + 1` (001–128). |

- `program_group` (`midi_group_bit(preset::MidiGroup::program)`) admits Bank Select and Program Change per port and channel.
- `MidiRecall::decode` resolves targets: exact receive-channel match, then per-timbre Program Receive (`midi.program_receive`, default ON) for Program or Pattern Receive (`midi.pattern_receive`, default OFF) for Patterns. With no eligible timbre, the message is consumed before storage.
- Selectors reset on port reset (`reset_source`), project change (`reset_project`) and channel generation change. CC121 does not clear them.
- Recalls queue in `MidiRecall` (capacity 8, `MidiRecall::capacity`). A full queue, a held Program confirmation or a storage conflict returns BUSY (`accept_program_message`, `queue_midi_recall`). A second recall during a confirmation is BUSY and does not replace the first.
- `MidiRecall::source_current` revalidates port, Program group, project, media epoch, channel route, receive switches and target route generations at dequeue. Invalid entries are dropped silently.
- Pattern recall launches an immutable playback snapshot without changing working Patterns or their source handles.
- Vectors (channel 1, hexadecimal): `C0 00` → Program bank 000 slot 001; `B0 20 05`, `C0 00` → bank 005 slot 001; `B0 00 01`, `B0 20 05`, `C0 7F` → ACID bank 005 slot 128. Send CC0, CC32 and PC in that order for a deterministic recall.
- R5 check: [Program Change and Pattern recall](../../../../tools/README.md#r5-checks).

## Public SysEx

### Scope

- Requests arrive on DIN, USB `cable 0` and USB `cable 1` (SysEx only). Reply port and cable match the request.
- Session slots: `public_sysex::session_slot_count` = 3 (DIN, USB cable 0, USB cable 1).
- Permission groups `identity`, `editor` and `presets` (`wire.json` `group`) need matching RX and TX masters on the requesting port (`source_allowed`). USB cables 0 and 1 share USB masters. A disallowed request is rejected before mutation.
- USB-only (`Status::unsupported` on DIN): commands `panel`, `reboot`, `session_renew`, `asset_list`, `catalog_list`, `device_action`, `confirm_decision` (`usb_only(Command)`, `public_sysex_format.h`).
- USB-only actions: Program and Project library actions (`public_library.cpp`), Pattern `preview`, `load`, `save`, `save_as`, `rename`, `erase`, and sequencer `capture_*` actions (`usb_only(LibraryPatternAction)`, `usb_only(SequencerAction)`).
- USB-only scalars: every catalog scalar (address band `0x4000–0x40FF`) and every `Device`-scope scalar (`public_editor.cpp`).
- Available on DIN and USB: `identify`, `parameter_read`, `parameter_write` for generated NRPN addresses and `a`/`b`/`shared`, `export_*`/`import_*`/`abort`, `pattern_status`, `live_status`, `sequencer_action` (transport), `rom_dfu`, `usb_audio`.
- Not in the command set: whole-Project transfer and bulk filesystem access.

### Sessions and mutations

- `session_generation` (`u32`) is the first 4 bytes of every stateful request body. `identify` reports it. Generations come from `PublicMidi::renew` (`next_token`).
- `mutation_id` is the frame transaction field (`TX`), nonzero, 14-bit. `PublicMidi::admits` accepts only ids above the session's last committed id.
- One outstanding mutation per session (`PublicMidi::Session::mutation`). Terminal receipts store the reply for replay: `parameter_write`, `import_commit`, `sequencer_action`, `session_renew`, `library_action`, `confirm_decision` and `device_action` (`terminal_retry` in `public_sysex_service.cpp`).
- `session_renew` carries `expected_generation`. It rotates the generation only on match and when no object transfer, scalar write, library job or catalog job is unresolved (`PublicSysExService::session_renew`). Otherwise it returns REJECTED or BUSY.
- Adoption and reply delivery are separate. A committed mutation is not undone when its reply is dropped or permission is revoked (`PublicMidi::commit`).
- Timeouts (`wire.json`): object transfers expire after `idle_timeout_us` 5 s or `absolute_timeout_us` 30 s. Terminal receipts last `receipt_timeout_us` 10 s. ConfirmState lasts `confirm_timeout_us` 10 s. Reset tokens last `reset_token_timeout_us` 2 s.
- Source loss, revoked permission or filter change cancels uncommitted work and restores session-owned audition (`PublicSysExService::retire_source`, `PresetOperation` audition owner).

### Public frame

- Frame: `F0 7D MODEL DEVICE VERSION CMD TARGET TX0 TX1 SEQ0 SEQ1 LEN0 LEN1 DATA… CRC0 CRC1 CRC2 F7`.
- Development identity from `wire.json`: manufacturer `7D`, `MODEL` `02`, `DEVICE` `01`, `VERSION` `01`. Frames with another identity, command or structure get no reply (`frame_command`, `Frame::receive`).
- `TX` (14-bit, little-endian low 7 bits first) is the mutation id; `TX = 0` is rejected. `SEQ` is 14-bit. `LEN` is the decoded body length (14-bit).
- Reply: `CMD | 0x40` with the same `TARGET`, `TX` and `SEQ`. Decoded reply byte 0 is `STATUS`; `LEN` counts status plus payload (`Frame::begin_reply`).
- Packing: groups of up to seven octets, each behind a mask byte carrying bit 7 of each octet. Unused mask bits must be zero (`sysex_wire::pack_group`, `unpack_group`).
- CRC: CRC-16/CCITT-FALSE (init `0xFFFF`, polynomial `0x1021`) over `MODEL` through packed data, sent as three 7-bit parts, low part first (`sysex_wire::crc`, `store_crc`).
- Limits: decoded body `max_body_bytes` 192; wire frame `midi_sysex_wire_limit_bytes` 256. `chunk_bytes` 188 for `export_chunk` and `import_chunk`. Program transfers ≤ `program_transfer_max_bytes` 2158; Pattern transfers ≤ `pattern_transfer_max_bytes` 220.
- Frame and CRC work runs in bounded foreground slices (`Frame::decode_slice`, `Frame::encode_slice`).

### Command table and exact byte layouts

The [wire definition](../../../../definitions/midi/wire.json) owns command codes, targets, permissions, action codes and field order. [`public_sysex_format.h`](../../../../firmware/generated/common/public_sysex_format.h) owns offsets, lengths and paging constants. [`editor_catalog.json`](../../../../firmware/generated/midi/editor_catalog.json) is the host catalog.

| Code | Command | Group | Access | Targets | Confirm |
| --- | --- | --- | --- | --- | --- |
| 1 | `identify` | identity | DIN, USB | `device` | |
| 2 | `parameter_read` | editor | DIN, USB | `a`, `b`, `shared`, `device` | |
| 3 | `parameter_write` | editor | DIN, USB | `a`, `b`, `shared`, `device` | yes |
| 4 | `export_begin` | presets | DIN, USB | `a`, `b`, `pattern` | |
| 5 | `export_chunk` | presets | DIN, USB | `a`, `b`, `pattern` | |
| 6 | `import_begin` | presets | DIN, USB | `a`, `b`, `pattern` | |
| 7 | `import_chunk` | presets | DIN, USB | `a`, `b`, `pattern` | |
| 8 | `import_commit` | presets | DIN, USB | `a`, `b`, `pattern` | yes |
| 9 | `abort` | presets | DIN, USB | `a`, `b`, `pattern` | |
| 10 | `library_action` | presets | DIN, USB (sub-actions per family) | `a`, `b`, `device`, `pattern` | yes |
| 11 | `pattern_status` | editor | DIN, USB | `pattern` | |
| 12 | `live_status` | editor | DIN, USB | `device` | |
| 13 | `sequencer_action` | editor | DIN, USB (capture actions USB) | `shared` | |
| 14 | `rom_dfu` | editor | DIN, USB | `device` | |
| 15 | `usb_audio` | editor | DIN, USB | `device` | |
| 16 | `panel` | editor | USB | `device` | |
| 17 | `reboot` | editor | USB | `device` | |
| 18 | `session_renew` | editor | USB | `device` | |
| 19 | `asset_list` | editor | USB | `device` | |
| 20 | `catalog_list` | presets | USB | `device` | |
| 21 | `device_action` | editor | USB | `device` | yes |
| 22 | `confirm_decision` | original | USB | `device`, `a`, `b`, `shared`, `pattern` | |

- Targets: `device` 0, `a` 1, `b` 2, `shared` 3, `pattern` 4.
- Library families: Program kind `1` (actions `audition` 0, `audition_keep` 1, `audition_cancel` 2, `load` 3, `save` 4, `rename` 5, `morph_load_b` 6, `morph_clear_b` 7); Project kind `2` (`load` 0, `save` 1, `init` 2); Pattern (`preview` 0 … `return_to_working` 10).
- Device actions: `save_config` 0, `panic` 1, `enter_maintenance` 2. Confirm decisions: `cancel` 0, `confirm` 1.
- Sequencer USB actions: `capture_arm` 16, `capture_rest` 17, `capture_tie` 18, `capture_finish` 19, `capture_cancel` 20, `transport_start` 32, `transport_stop` 33, `transport_continue` 34, `note_rearm` 35.
- Layout examples (offsets in `public_sysex_format.h`):

| Structure | Bytes | Layout |
| --- | --- | --- |
| `identify` reply | 62 | command bitmap `u64`, max body `u16`, Program and Pattern max `u32`, Pattern kind mask `u32`, feature flags `u32`, catalog SHA-256 (32), session generation `u32` |
| `confirm` reply | 17 | `confirm_token` `u32`, reason `u8`, target `u8`, kind `u8`, bank `u8`, slot or project `u8`, observed revision `u32`, media epoch `u32` |
| `library_program` | 21 | header 11 (session generation `u32`, kind, action, expected project, expected media epoch `u32`), bank, slot, expected sound incarnation `u32`, expected sound revision `u32` |
| `library_program_named` | 41 | `library_program` plus 20-byte name |
| `library_project` | 12 | header plus target project |
| `library_pattern_slot` / `_named` | 24 / 39 | header, identity, bank, slot, optional 15-byte name |
| `parameter_write` request | 16 + value | session generation `u32`, address `u16`, `guard_a` `u32`, `guard_b` `u32`, codec `u8`, length `u8`, value |
| `parameter_read` request | 2 × n | 1–32 addresses `u16` (`parameter_read_max_count`) |
| `parameter_read` reply | 1 + records | count `u8`, then per address: codec `u8`, length `u8`, value |
| `asset_list` reply entry | 19 | bank number, kind, frame count, 16-byte name |
| `pattern_status` reply | 175 | selector, playing, editor, staged and queued identities, pending, job, 16 working records, library sources |

- `asset_list`: `start_index` `u8` (absolute number), `max_count` `u8` (1–8, `asset_list_max_count`), `expected_media_epoch` `u32` (zero for the first page). Reply: `media_epoch` `u32`, `start_index`, `scanned_count`, `returned_count`, then populated entries in ascending order.
- `parameter_read`: records in request order, up to the last whole one that fits (`count`). Length 0 marks an unreadable address. 6 records per foreground pass (`reads_per_slice`, `public_editor.cpp`).
- `catalog_list` pages: Projects 16 per page (`catalog_list_project_max_entries`), Program 7 (`catalog_list_program_max_entries`), Pattern 10 (`catalog_list_pattern_max_entries`). `catalog_banks` returns a populated-bank bitmap for one kind.
- `live_status` reports per timbre: active engine, sound incarnation and revision, sequencer mode and trigger, playhead, pending class, phrase identity, `source_steps`, `consumed_events`, Program bank and slot, sound name, four wavetable selections and `morph_bank`, `morph_slot`, `morph_state` (`unloaded` 0, `active` 1, `engine_mismatch` 2, `missing` 3).
- `live_status` header `device_flags` (`live_status_device`): bit 0 USB Audio enabled, 1 reconnecting, 2 failed, 3 Config unsaved (working settings differ from the stored Config record).
- `source_steps` counts scheduled boundaries, NOTE triggers and Euclidean mask evaluations. `consumed_events` counts downstream LINEAR or ACID cells and DIRECT notes.

#### Public-editor scalar address bands, guards and confirmations

- Address bands: `0x0000–0x3FFE` generated NRPN surface; `0x3FFF` null; `0x4000–0x40FF` USB-only public scalars (`public_scalar_first` 16384, `public_scalar_count` 256). Names, addresses and scopes come from `editor_catalog.json` and [`nrpn_layout.json`](../../../../definitions/parameters/nrpn_layout.json).
- Guards (`parameter_write` `guard_a`, `guard_b`): `0, 0` is unguarded automation; inapplicable fields are silently ignored. Otherwise:

| Target | `guard_a` | `guard_b` |
| --- | --- | --- |
| Timbre sound | `sound_incarnation` | `0` |
| LINEAR cell | `phrase_identity` | `0` |
| ACID slot | slot incarnation | working revision |
| Device or global | `config_revision` | `0` |

- Mismatch returns REJECTED. Absent or inapplicable targets return UNSUPPORTED.
- `ConfirmState` (`PresetOperation`): reasons `discard_sound` 1, `discard_project` 2, `overwrite_slot` 3, `enter_maintenance` 4, `discard_capture` 5. Expires after 10 s, on panel resolution, media epoch change, source loss or filter revocation. A pending panel confirmation returns BUSY to conflicting SysEx operations.
- Host catalog: canonical JSON (sorted keys, compact separators, UTF-8). Excludes the fingerprint, timestamps, build paths and live state. Its SHA-256 is reported by `identify` and written to the host artifact (`editor_catalog.py`).

#### Engine ids

`EngineId`, the `engine.selector.engine` choice and its NRPN code are one value per engine, listed in the [generated engine reference](../../../generated/parameters/engine_midi.md). `0xFF` is `EngineId::unbound`. `live_status` and `catalog_list` report `EngineId`. The `engines` order in `parameters.json` defines the id and must match the selector choices (`engine_metadata.h`).

#### Status codes

| Code | Status | Meaning |
| --- | --- | --- |
| 0 | `OK` | Command completed |
| 1 | `BUSY` | Owner occupied, pending publication or active confirmation |
| 2 | `INVALID` | Malformed body or value |
| 3 | `UNSUPPORTED` | Capability, target, address or access path unavailable |
| 4 | `REJECTED` | Stale guard, incarnation or revision, media conflict or owner rejection |
| 5 | `SEQUENCE` | Bad order, session mismatch, conflicting `TX` or expired mutation id |
| 6 | `STAGED` | Accepted, awaiting event or wrap publication |
| 7 | `CONFIRM` | Pending discard, overwrite or maintenance decision |
| 8 | `CANCELLED` | Retired before commit |

## Timing diagnostic wire boundary

Owners: [`runtime_diagnostics` definition](../../../../definitions/diagnostics/runtime.json) (constants and fields), [`DiagnosticMidi`](../../../../firmware/application/diagnostic_midi.cpp) (admission, replay, reply lifetime) and the [physical MIDI contract](physical-midi-service-and-resource-contract.md#diagnostic-peripheral-acceptance).

```text
F0 7D 01 00 01 00 31 TX0 TX1 SEQ0 SEQ1 LEN0 LEN1 DATA… CRC0 CRC1 CRC2 F7
```

- Reply command `0x71`. Request command `0x31` (`command` 49). Major 1, minor 0. Device byte `00` (identity check in `accept_diagnostic_request`).
- Offsets: transaction 7, sequence 9 (must be zero), length 11, payload 13. Payload ≤ 192 decoded bytes; frame ≤ 256 wire bytes.
- Reply timeout `transfer_timeout_us` 500000 µs (`begin_reply`). A source generation change aborts the reply.
- DIN accepts `snapshot`, `phase_snapshot`, `workload_status`, `program_state_a` and `program_state_b`. Parameter, profile, MSC, `midi_edit_status` and `usb_timing` operations are USB-only.
- Non-read-only operations need strictly increasing transaction ids within the USB capture generation (`pause_transaction_`).
- Parameter operation payload (10 bytes): operation `u8`, timbre `u8` (offset 1), parameter index `u32` LE (offset 2), scalar bits `u32` LE (offset 6), from `diagnostic_format.h`. Read requests carry zero scalar bits.
- `usb_timing` fields: `runtime.json` `usb_timing_fields`. `midi_edit_status` fields: `midi_edit_fields`.
- Normal images exclude timing and test operations (`SLATE_TIMING`).
- Diagnostic replies share the MIDI sender with Thru and public replies ([MidiTransmit](../../../../firmware/application/midi_transmit.cpp)).
- MIDI does not authorize Flash programming. Maintenance and recovery belong to the [bootloader](../platform/bootloader-maintenance-boundary.md).

## Qualification

- Host suites: [`tests/host/midi.cpp`](../../../../tests/host/midi.cpp), [`tests/host/midi_transmit.cpp`](../../../../tests/host/midi_transmit.cpp), `tests/host/application_runtime/`, and the `public-sysex` runner (`tools/slate_tools/checks/host_tests.py`). Run with `python tools/slate.py test --target <name>`.
- Host framing and stop-and-wait transactions: [`public_sysex.py`](../../../../tools/slate_tools/device/public_sysex.py).
- R5 checks: [`qualify_engine_midi.py`](../../../../tools/qualify_engine_midi.py) writes every generated CC, CC pair and NRPN route on both timbres over DIN and USB across the engine mixes and scores each against readback; the run fails when any generated route is unexercised. [`qualify_recall.py`](../../../../tools/qualify_recall.py) checks Program Change and Pattern recall on DIN and USB. [`midi_automation.py`](../../../../tools/slate_tools/device/midi_automation.py) sends ordinary edits from the generated map.
- ACID qualification: [Acid engine](../engines/acid-engine.md#qualification). Wavetable verification: [Wavetable engine](../engines/wavetable-engine.md#verification-obligations).
