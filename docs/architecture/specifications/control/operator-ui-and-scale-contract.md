# Operator panel and workflows

## Panel

- Hardware: 20×4 character display, four encoders E1–E4, section buttons SOUND, ENV, MOD, SEQ and PERF, A/B selection, MENU/BACK and one shared PUSH (`board_pins.h`, `panel.c`).
- Serial input map (`board_pins.h`): encoder phase pairs (low, high) are E1 13/11, E2 12/0, E3 7/1 and E4 6/2.
- Active-low inputs: SOUND 8, ENV 15, MOD 9, SEQ 14, PERF 10, A/B 4, MENU/BACK 3 and PUSH 5.
- The [platform panel boundary](../platform/bootloader-maintenance-boundary.md#startup-implementation-contract) owns sampling and debounce. The panel service decodes inputs ([`panel_service.cpp`](../../../../firmware/application/panel_service.cpp)).
- Each timbre remembers its page in every section (`sound_panel.cpp`). Engine or sequencer-mode changes clamp the remembered page to an applicable one.
- BACK keeps the last 8 editor page changes (`SoundPanel::editor_history_capacity`). With no earlier page it opens TOOLS.
- Each encoder edits its labelled field. PUSH executes the displayed selection or action.
- Highlighting a selection leaves live state unchanged until confirmation.
- Non-parameter actions call the owning foreground service. Panel display and sampling are bounded foreground work.
- Modifier shortcuts: hold PERF and press SOUND to open the selected engine's Low-pass page, and press SOUND again for FILTER. Hold PERF and press ENV for FILT ENV. An unmodified PERF press opens PERF on release (`sound_panel.cpp`).
- Generated parameter definitions own bindings, labels, units, formats and applicability. A panel setting has exactly one page binding. Declared index cursors and Kick PERF mirrors ([Kick panel](../engines/kick-engine.md#panel-and-midi)) are the only repeated placements (`parameter_validation.py`).
- A page may name one alternate selector with up to three choices.

### Encoder acceleration

Applies to numeric sound, performance, sequence and output fields and to Program, Project and Pattern slots, on consecutive physical detents of the same encoder and direction (`SoundPanel::accelerated_detents`).

| Interval between detents | Steps per detent |
| --- | --- |
| 120 ms or more | 1 |
| 20 ms or less | maximum |
| between | `1 + (max − 1) × speed²`, speed = (120 ms − interval) ÷ 100 ms |

- Maximum steps = ⌊positions ÷ 24⌋, at least 1 (`fast_detent_steps`). Fields with fewer than 48 positions keep single steps.
- Slots use `preset::slot_max / 24` as their maximum.
- Choices, bank numbers, cursors (LINEAR step and position, Euclidean step, ACID pitch and time indices) do not accelerate.
- Low-pass cutoff steps 1/200 of its normalized range (`filter.synthesis.lowpass.cutoff` editor step 0.005).
- LFO Rate uses the `lfo_rate` editor scale: 0.01 Hz to 1 Hz, 0.05 Hz to 5 Hz, 0.1 Hz above (`parameters.json` `editor_scales`).

### Status

- Status uses one screen on Normal and Timing. Rows: `NOW` (current block) and `WORST` (maximum), each with cycles and percentage of the block deadline (`status.cpp`, `audio_load_display.h`).
- The title reports an unavailable counter. A value above its field is marked `OVR` (`status.cpp`).
- Encoder turns on Status have no action.

## Parameter editor layout (LOCKED)

| LCD row | Timbre parameter pages |
| --- | --- |
| 1 | Timbre, engine, page label and right-aligned `page/count` |
| 2 | E1–E4 labels |
| 3 | E1–E4 values |
| 4 | Blank or page status |

- Row width: `LOCKED_DISPLAY_COLUMNS` = 20 (`shared_contracts.py`). Four encoder slots of 5 cells each (`PANEL_VALUE_COLUMNS`). Field right edges are columns 5, 10, 15 and 20.
- Labels use at most 4 cells. Values use at most 5 cells. Timbre page labels use at most 8 cells (`TIMBRE_PAGE_LABEL_COLUMNS`, `parameter_validation.py`).
- A field starts at column 1, 6, 11 or 16 for E1–E4 and is sized for its longest label or value. Generation rejects a field wider than its slot.
- A right-aligned value keeps its last cell at the field's right edge, for example the percent sign of `50%` and `100%`.
- An unassigned slot has no field.
- Column 15 of row 1 shows `!` for a rejected edit and keeps the heading and values (`heading_feedback_column`).
- Row 4 carries no transient encoder detail. Unavailable values show `--`.
- Display cells are printable ASCII. Graph line cells use CGRAM glyphs 1–8, one lit pixel row each, loaded by the display service (`display_service.cpp`); ROM `|` joins steps over more than one row, so frames and the public `panel` reply stay 7-bit.
- Frequencies drop decimals as magnitude grows, switch to kilohertz with suffix `K`, and show `18.9K` at the filter cutoff maximum (`sound_panel.cpp` format rules).
- Envelope times use the `m` unit suffix for milliseconds (`sound_panel.cpp` format rules).
- Utility shows `BYPASS` on row 4 with BASE and WDTH. The [signal path](../runtime/signal-path.md#utility-filter) owns the bypass tuple.
- Graph view: PUSH GRAPH on a page with `graph_view` (`curve_graph.cpp`, `SoundPanel::render_graph_view`). Encoders stay live; the line follows each edit. Lines and the Utility `BYPASS` hint show the published sound, the audible blend while Morph blends; field values show A.
  - Row 1: timbre, page label, last-turned field label, value right-aligned.
  - Rows 2–4: one-pixel line, 24 levels, 20 columns. Timed segments take 2–5 columns: 2, plus one at each of 10 ms, 100 ms and 1 s.

| Page | Drawn | Width |
| --- | --- | --- |
| AMP ADSR, FILT ENV, MOD1, MOD2 | Prepared ADSR, stage shapes `envelope_stage_value` | Sustain 4 columns |
| Kick BODY EG | Attack, Hold, Decay with Decay Curve (`FallingCurve`) | Decay fills the rest |
| Kick PUNCH EG | Attack, Decay with Decay Curve; while SWP is the last-turned field, the sweep | Decay fills the rest |
| Kick SWEEP | Pitch in semitones of Depth: Drop to Knee, Settle to the note, Sweep Curve | Drop and Settle split 20 by column weight |
- FM operator pages show the role tag and `PUSH OPn`. Roles: `C` LEVEL ≠ 0, `M` a route of the selected algorithm leaves the operator with depth ≠ 0, `B` both, `-` neither.
- FM ALGO row 4 shows the role strip and `PUSH MAP`. PUSH toggles the panel-local topology map ([FM map](../engines/fm-engine.md#map-drawing-grammar)).

### Page rows at a glance

| Row | SUB MIX at maximum levels | Utility in bypass | Low-pass at control limits |
| --- | --- | --- | --- |
| 1 | `A SUB MIX        1/6` | `A SUB UTILITY    4/6` | `B SUB Low-pass   5/6` |
| 2 | ` SAW PULS  SUB NOIS ` | ` BASE  WDTH         ` | `  CUT  RES TRK% ENV%` |
| 3 | `100% 100% 100% 100% ` | `   20 18.9K         ` | `18.9K 100% -100 +100` |
| 4 | | `BYPASS` | |

## Play and edit

| Control | Action |
| --- | --- |
| SOUND | Selected engine's sound, Utility, Low-pass and FILTER pages, or USB bank selection |
| ENV | Amplitude, pitch and FILTER envelope pages |
| MOD | LFO, route and modulation-sequence pages ([modulation contract](../runtime/modulation-contract.md)) |
| SEQ | Mode (OFF, LINEAR, EUCLIDEAN DIRECT, ACID), transport, pitch shape (KEY), and mode-specific authoring pages |
| PERF | DYNAMICS, OUTPUT (level, Mute, engine selector), MORPH (amount, `LOAD B`, `CLEAR B`), RANDOM, RND GRP; Kick mix and hit pages on Kick timbres |
| TOOLS | Panic, Recovery, Status, Program, Projects, Loop, Setup |

- Page order, labels, bindings and applicability come from `parameters.json` `pages` (`sound_panel.cpp` page filter).
- SOUND and ENV cycle through the selected engine's pages. MOD opens the modulation pages. A/B selects the edit target.
- PERF OUTPUT assigns E4 to engine selection. Selecting an engine shows BUSY while it switches, and an unsuccessful switch keeps the active engine with `!`. A switch that discards dirty sound requires PUSH confirmation.
- Pages: PERF DYNAMICS (E1 VCA%, E2 VCF%, E3 ALVL, E4 AFLT); PERF OUTPUT (E1 LEVL, E2 MUTE, E3 VCRV, E4 ENG); SEQ MODE (trigger choices CLK, EUC, NOTE from `sequencer.trigger`); SEQ TRANSP (E2 BPM from `transport.internal_tempo`, E4 STOP/WAIT/PLAY/LOST).
- PERF RANDOM and RND GRP ([program randomizer](#program-randomizer)).
- SEQ orders MODE, TRANSP and KEY first in every mode. The Project loop clock is on TOOLS LOOP.
- TOOLS LOOP: E1 LEN `AUTO` or 1–16 bars, E2 Start Loop 1–8, E3 running loop 1–840. Row 4 shows `A PASSES` under AUTO or `BAR bb/nn` for multi-bar loops. PUSH resets every count to Start Loop.
- SEQ KEY: E1 transpose octave, E2 transpose semitone, E3 scale root, E4 scale (applies to every mode, [pitch shape](../engines/shared-pitch.md#pitch-shape)).
- SEQ TRANSP E3 sets LNCH (`NOW`, `WRAP`, `BAR`). BPM edits stored internal tempo. External clock selection is on MIDI RECEIVE.
- LINEAR and ACID authoring: a draft captures slot incarnation, position and original value. PUSH commits the draft, MENU/BACK discards it. A stale draft is rejected with `!` and the latest value is shown.
- ACID PITCH and MODS expose 64 positions as four 16-position views. ACID TIME and RHYTHM group positions into bars of the Pattern's Meter and Grid (display only).
- ACID SETUP QUEUE freezes the selected editor revision. Library LOAD requests playback selection without a separate QUEUE gesture.
- Library pages (ACID, LINEAR, Euclidean): LOAD, SAVE, SAVE AS, RENAME, DELETE and WORK. SAVE AS requires an explicit bank and slot and confirmation for an occupied record. RENAME edits up to 15 printable characters (`library_pattern_named` name length). DELETE zeroes only the selected catalog record. Completion is reported after the bounded storage job.
- Destructive actions and LOAD that discard unsaved work require PUSH confirmation. `Overwrite` and `discard edits` are the confirmation labels.
- Panic clears both timbres' notes and pedals. Recovery presents the maintenance request for a separate confirmation.
- Row 4 of SEQ TRANSP and the playhead shows actual gate state for both timbres, the selected timbre's mode, playing and editor slots, and pending state where space permits. No LCD timer drives the playhead.

### Confirmation

- PUSH submits the displayed operation. Occupied slots and Config require `PUSH Overwrite`. A recall that discards unsaved state requires `PUSH discard edits`.
- MENU/BACK dismisses a confirmation or leaves the browser. It cancels an uncommitted recall or a save before its first write.
- A competing request receives BUSY and leaves the confirmation in place ([preset owner](preset-state-and-recovery.md#save-and-recall)).

## Program randomizer

Owner: `ProgramRandomizer` (`program_randomizer.cpp`). Panel: `SoundPanel::turn_random`, `press_random`, `render_random_page`. Metadata: [randomizer metadata](../runtime/shared-parameter-contract.md#randomizer-metadata).

| Page | E1 | E2 | E3 | E4 |
| --- | --- | --- | --- | --- |
| RANDOM | MODE `MUT`/`FULL`/`UNDO` | AMT 0–100% (`--` outside MUT) | — | PERF ON/OFF |
| RND GRP | OSC | FILT | ENV | MOD |

- Per-timbre volatile settings. Defaults: MUT, 25%, OSC/FILT/ENV/MOD on, PERF off.
- Base sound: the sound before the first roll while the incarnation and effective A revision match the last roll; otherwise the working sound, which becomes the new base. Every roll varies the base; rolls never accumulate.
- Each roll draws the next values of the timbre's stream (`noise_advance`, `randomize_stream_salts`).
- PUSH starts a roll or UNDO. `!` when the editor is busy, a preset job, save or audition runs, the sound has an unpublished edit, Morph is staging, or a roll runs.
- Row 4: `BUSY`, `ROLLING`, `PUSH:UNDO`, `PUSH:ROLL  UNDO:E1`, `PUSH:ROLL`.

| Mode | Numeric field | Enum or bool |
| --- | --- | --- |
| MUT | Uniform fine-grid offset from the base within ±AMT of the grid span, clamped to `randomize.min`..`max` widened to include the base value | Redrawn with probability AMT |
| FULL | Uniform within `randomize.min`..`max` | Uniform choice |

| Phase, one foreground slice each | Work |
| --- | --- |
| generate | `randomize_parameters_per_slice` (4) enabled fields of the base (authored A while Morph is audible, else published); tracks the loudest audible level. A reroll stages every section |
| constrain | Loudest audible level raised to `SLATE_RANDOMIZE_AUDIBLE_FLOOR`; bank selectors keep the source references; illegal or MORPH-target route rows cleared; FULL keeps a drawn 0–`SLATE_RANDOMIZE_ROUTE_COUNT_MAX` rolled rows |
| utility | Utility pair constrained; the prepared window is passed to staging |
| stage | Blending timbre: `PresetMorph::set_authored_sound` marks A dirty and Morph restages the blend. Otherwise one `SynthesisRuntime::stage_morph` step per slice with the changed sections and the accepted banks |
| settle | Waits for publication and, on a blending timbre, for the Morph plan and blend. A direct roll then writes A without marking it dirty |

- Abandoned when the incarnation or effective A revision changes before staging.
- UNDO (no generate or constrain) restores the sound before the first roll while the incarnation and effective A revision match the last roll.
- Morph B, its address, the Morph amount and the Program name are never written.
- Same base, settings and roll count give identical values on host and target.

## Screensaver

- `system.screensaver` (`SAVR`) selects OFF, 1, 2, 5 or 10 min of panel inactivity (default 2 min, System Config, `screensaver_idle_minutes`).
- After the selected idle time, the display shows falling characters. Each frame is 500 ms (`screensaver_frame_us`).
- Each column shifts down one row per frame. A new glyph appears at the top when the next draw from one shared xorshift32 generator has `(value & 3) == 0`; the glyph index comes from bits 8 and up. The generator is seeded from the activation time. Glyphs: `0–9`, `A–Z`, `@#$%&*+-=<>?/\|` (`application_runtime.cpp`).
- A held button delays sleep. The first debounced press or complete detent wakes the view and is consumed with its button release (`application_runtime.cpp`).
- Audio, MIDI and sequencing continue. MIDI traffic and Timing diagnostics are independent of panel activity.

## Program selection

- TOOLS → Program: TIMBRE selects A or B. E1 selects Program bank 000–127 (`bank_count` 128). E2 selects slot 001–128 (`slot_max` 128) of the active Project (P000–P127, `project_count` 128).
- Each timbre opens at its [Program address](preset-state-and-recovery.md#contract). LOAD opens by default. PERF MORPH `LOAD B` opens the browser in B-slot load mode with its own browsing address.
- Browser modes on E3: AUDITION, LOAD, SAVE and BANK NAME (`PresetMode`). The Morph B browser has no modes.
- Row 4 shows the [bank name](preset-state-and-recovery.md#bank-names) of a named bank: in place of the unfiltered LOAD hint, and in the other modes after E1 until another encoder turns.
- BANK NAME shows Project, bank and name, or `(unnamed)`. PUSH opens the name editor (up to 20 characters, no category); PUSH saves, BACK cancels. E2 and E4 do nothing.
- LOAD browses stored name, category and engine while the current sound plays. A recall that changes engines shows both engines in the heading.
- SAVE writes the working sound, name and category, and opens at the timbre's Program address, also while Morph blends. An occupied slot requires `PUSH Overwrite`. Changing bank, slot, timbre or operation clears the confirmation.
- Names: up to 20 printable ASCII characters (`library_program_named` 20-byte name). Categories are stored with the Program (`wire.json` `catalog_program_entry`).
- AUDITION plays each valid highlighted Program. PUSH keeps the heard Program in working memory. BACK, switching mode or timbre, or losing the key restores the original sound from RAM. An empty or invalid slot disables Keep.
- Save and recall outcomes are reported as busy, failure or completion. Storage deadlines are defined in the [preset contract](preset-state-and-recovery.md#foreground-service-and-memory).

## Setup

- TOOLS → Setup lists `General`, `USB Audio`, `MIDI` and `Save Config` (E1 selects, PUSH opens). BACK from a section returns to the list (`SetupSection`, `sound_panel.cpp`).
- Every Setup field is a System Config setting. Edits apply at once and stay unsaved until Save Config.
- Unsaved: working settings differ from the stored or restored Config record (`PresetLifecycle::config_dirty`). Any panel, SysEx or USB Audio change counts.
- Unsaved marker: `*` in column 20 of every Setup heading (General: `GENERAL*`). The list shows `Unsaved changes` or `Saved`.
- Save Config and PUSH on General save the Config record. An existing record requires `PUSH Overwrite`.
- BACK from the list or a section button inside Setup with unsaved settings shows `SAVE CONFIG?` / `PUSH Save  BACK Keep`. PUSH saves. BACK or the section button again leaves and keeps the working values without saving them.

| Section | Controls |
| --- | --- |
| General | E2 START (startup Project or INIT), E3 SAVR, E4 MODE (`setup.general` page) |
| USB Audio | E1 OFF/ON; PUSH applies |
| MIDI | RECEIVE → PORTS → FILTERS → THRU → CC SRC → OUT |

## USB Audio setting

- Setup → USB Audio shows `MIDI ONLY` when OFF and `48K 16BIT STEREO` when ON. PUSH applies the change as a Config edit (`system.usb_audio`, default OFF). Save Config stores it; a saved ON restores at startup and reconnects USB.
- Failures are shown in the status and TOOLS pages ([USB Audio contract](physical-midi-service-and-resource-contract.md#usb-audio-capture)).

## MIDI settings

- RECEIVE (Setup → MIDI): E1 `CHAN` (receive channel of the A/B target), E2 `CLK` (shared clock source), E3 `PC` (Program Receive, default ON), E4 `PAT` (Pattern Receive, default OFF). Row 4 shows `PUSH PORTS CLK=SYS`. Labels come from `parameters.json`.
- PORTS: E1–E4 select `DINR`, `DINT`, `USBR`, `USBT` masters. Each displays `OFF`, `ALL`, `MIX` or `NONE` from its enabled state and selected groups. An unavailable direction shows `--` and ignores turns.
- FILTERS (PUSH on PORTS): E1 selects the direction, E2 selects ALL or one group, E3 sets it ON or OFF. ALL shows `MIX` when group choices differ. E3 applies to the selected group or the entire supported set. The RX selection stays editable with its master off.
- THRU (PUSH on FILTERS): E1 and E2 select the DIN and USB output sources OFF, DIN or USB ([MIDI Thru](physical-midi-service-and-resource-contract.md#midi-thru)).
- CC SRC (PUSH on THRU): E1–E4 select assignable CC A–D from the generated eligible list. Defaults CC16–CC19. Protocol controllers and controllers bound on every engine are not selectable (`midi.source_cc.*`).
- BACK walks back through CC SRC, THRU, FILTERS and PORTS to the Setup list. BACK from RECEIVE returns to the Setup list.
- Receive-channel range, defaults and matching: [routing contract](../runtime/performance-routing-and-note-ownership.md#2-admission-and-input-precedence). Group membership and cleanup: [port settings](physical-midi-service-and-resource-contract.md#midi-port-settings).

## 3.1 Master output controls

- The analog volume potentiometer attenuates the stereo output after the DAC.
- `output.master_gain` (SYSTEM AUDIO page) is device-global, starts at 0 dB and is volatile (`parameters.json` `startup` 0, persistence none). Its range and conversion come from the [signal path](../runtime/signal-path.md#gain-domain-and-output-safety) and its descriptor.
- Timbre Mute is on PERF OUTPUT. It is Project-persisted per timbre (`output.timbre_mute`).
- Setup General E4 MODE selects `MIX` or `SPLIT` and persists Output Mode in System Config (`output.mode` startup `mix`). In SPLIT, A is left and B is right for both DAC and USB Audio.

## Verification

- Host: [`tests/host/application_runtime/panel.cpp`](../../../../tests/host/application_runtime/panel.cpp), [`sequencers.cpp`](../../../../tests/host/application_runtime/sequencers.cpp) and [`midi.cpp`](../../../../tests/host/application_runtime/midi.cpp).
- R5: [`qualify_panel.py`](../../../../tools/qualify_panel.py) scores panel navigation, audio load, capture, preset and Config workflows. The [R5 checks](../../../../tools/README.md#r5-checks) describe the runs.
- Sequencer audio checks: [tools README](../../../../tools/README.md#reaper-capture-and-offline-scoring).
