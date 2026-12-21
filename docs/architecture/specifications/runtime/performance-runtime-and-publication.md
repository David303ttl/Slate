# Performance runtime and publication

[Operator UI](../control/operator-ui-and-scale-contract.md) · [Transport](#shared-transport) · [Routing](performance-routing-and-note-ownership.md)

## Modes and triggers

Owners: `SequencerRuntime` ([header](../../../../firmware/application/sequencer_runtime.h)) for mode, trigger and generated events; `SharedTransport` ([header](../../../../firmware/application/shared_transport.h)) for clock source and position.

| Mode (`LINEAR_MODE`) | Trigger (`SEQUENCER_TRIGGER`) | Generated events |
| --- | --- | --- |
| OFF (0) | — | Direct MIDI note (`BlockHandoff::apply_transition`). |
| LINEAR (1) | CLOCK (0, default), EUCLIDEAN (1), NOTE (2) | One authored LINEAR cell per trigger event. |
| EUCLIDEAN DIRECT (2) | — | One note per audible Euclidean pulse at the playback root, at the step velocity moved by Velocity Random. |
| ACID (3) | CLOCK (default) or EUCLIDEAN; NOTE rejected by `write_setting` | One native ACID timing event per clock event or Euclidean pulse. |

- A Euclidean trigger drives the selected LINEAR or ACID generator and emits no second stream (`euclidean_source`).
- ACID Grid sets its own 48- or 64-tick event lattice, independent of the Euclidean source division.
- A trigger change fences that timbre's trigger work. A mode change clears its input, library playback and NOTE session, and cancels ACID transactions when leaving ACID. Transport origin and LINEAR/ACID cursors are kept (`BlockHandoff::set_linear_setting_at`, `SequencerRuntime::publish_setting`).

## Shared transport

### Contract

- Clock source: `ClockSource` `internal_master` (default), `din` or `usb`. Only explicit writes change it; there is no automatic source selection (`SharedTransport::write_setting`).
- Internal tempo: 20–300 BPM, default 120 (`transport.internal_tempo`). A tempo edit is refused while a performance replacement is fading (`BlockHandoff::set_transport_setting`).
- Note input is independent of the selected clock source.
- Source selection and tempo persist through [preset state](../control/preset-state-and-recovery.md).

#### Shared position

| Item | Value | Owner |
| --- | --- | --- |
| Quarter note | 192 grid ticks; whole note 768 (one transport bar) | `grid_ticks_per_quarter_note`, `grid_ticks_per_whole_note` (`firmware/core/modulation_clock.h`) |
| MIDI Clock | 24 per quarter note; 8 grid ticks per pulse | `grid_ticks_per_midi_clock` |
| Song Position | 6 MIDI Clock pulses = 48 grid ticks | `grid_ticks_per_song_position` |
| Internal clock | Derived from the sample count; sub-tick remainder kept in `GridPosition::sub_tick` | `SharedTransport::phase_at`, `position` |
| Regular divisions | 23 ([catalog](#shared-tempo-and-step-division)) | `SLATE_PARAMETER_LINEAR_DIVISION_FRACTIONS` |
| ACID events | 48 ticks straight, 64 triplet | `acid_straight_event_ticks`, `acid_triplet_event_ticks` (`acid_interpreter.h`) |

- Timbre divisions derive from the shared position.
- `SharedTransport::due` maps a grid position to its sample inside an unrendered window without walking intermediate ticks.

#### External clock

- Rate bound: a pulse is accepted when it and the previous accepted interval together span at least two minimum (300 BPM) pulse intervals less 1 ms (`pulse_interval_tolerance_us`, `previous_interval_us_`); the first interval alone needs one minimum interval less 1 ms. A jittered pulse followed by an early one is kept; a sustained faster source is rejected. Intervals above the 20 BPM maximum plus 1 ms expire the clock. Projected periods clamp to the nominal range (`SharedTransport::observe_clock`).
- A projection within one pulse that falls before the latest pulse's eligible sample is offered at that eligible sample (`SharedTransport::due`); such a target was not offerable before that pulse.
- Duplicate, non-forward and below-minimum observations are ignored (`observe_clock`).
- The first valid pulse after loss anchors the frozen position. The next valid interval enables projection. Elapsed steps are not replayed.
- Projection covers one pulse boundary (`phase_at`).
- Clock loss is detected 1.5 projected pulse periods after the last pulse. Before a period is measured, the maximum accepted interval bounds the gap (`pulse_gap_us`, `check_clock_loss`).
- Reset or disable of the selected port retires its clock observation (`BlockHandoff::retire_midi_groups`, `reconcile_recovery`).
- A source change clears the external modulation tempo until the new source supplies an interval (`write_setting`). Synced LFOs read `modulation_point` ([modulation sequencer](modulation-contract.md#modulation-sequencer)).

#### Launch timing

`transport.launch` (`SLATE_PARAMETER_TRANSPORT_LAUNCH`, device parameter address 16406 / `0x4016`, persisted in system config `CONFIG`, default Next Wrap) selects when a running Pattern selection takes effect for ACID, LINEAR and Euclidean. The operator control is SEQ TRANSP ([UI](../control/operator-ui-and-scale-contract.md)).

| Value (`LaunchMode`) | Boundary |
| --- | --- |
| `Now` (0) | Next eligible sample. The launch re-times the step grid (`SequencerRuntime::apply_launch`). |
| `Next Wrap` (1, default) | Wrap of the playing Pattern: LINEAR phrase wrap, ACID timing wrap or Euclidean source cycle. |
| `Next Bar` (2) | Next bar tick (768 ticks) at or after the request. Step and source anchors move to that tick. |

- A queued Next Bar launch is recomputed for tick 0 on START (`SequencerRuntime::retime`).
- A selection while stopped adopts without a note in every mode (`SequencerRuntime::arm_launch`, `BlockHandoff::load_pattern`).

#### Command lifecycle

| Command | Result |
| --- | --- |
| START | Ends any capture and clears its input. Releases generated gates through the transport generation fence, sets position zero, restarts loop counts at Start Loop, rearms NOTE sessions and LINEAR cursors, resets ACID interpreters and publishes the pending Euclidean rhythm (`BlockHandoff::apply_transport_command`, `SequencerRuntime::start`, `SharedTransport::command`). |
| STOP | Releases generated gates through the generation fence. Keeps position, phrase and Pattern cursors, NOTE session and loop counts. Clock pulses still update timing observations without advancing playback. |
| CONTINUE | Resumes from the retained position at eligible future samples without replaying elapsed steps. Ends any capture first. Cursors and sessions are kept. |
| Song Position Pointer | Sets position to the value × 48 ticks. Clears predictions and generated gates. Cursors are kept. Emits no note on reposition alone (`reconcile_performance`, `reconcile_clock`). |
| Source change or loss | Advances the transport generation (`invalidate_clock`), releases generated gates and freezes at the last valid position. Due actions resume only after reacquisition (`SharedTransport::due`). |

#### Due-time projection

- Clock observations keep capture time, mapped sample and eligible sample (`ClockObservation`).
- The transport generation fences stale work after source loss, reposition, START and source switch (`TransportDue::generation`).
- Due events are never placed in already rendered samples (`SharedTransport::due`, `BlockHandoff::render_due_before`).

Host targets: `shared_transport` (`tests/host/shared_transport.cpp`) and `block_handoff` (`tests/host/block_handoff/sequencer.cpp`, `launch.cpp`), registered in `cmake/SlateHostTests.cmake`.

## Pattern

Each timbre owns one LINEAR phrase of 0–64 cells (`LinearPhrase`, `linear_phrase_capacity`). Length 0 is the initialization and recall state and emits no events (`SequencerRuntime::due`, `advance_step`).

| Cell field | Values | Default |
| --- | --- | --- |
| Kind | NOTE, REST, TIE (`LinearStepKind`) | NOTE |
| Offset | −127…127 semitones from the playing root | 0 |
| Velocity | 1–127 | 100 |
| COND | Step condition code 0–42 ([below](#step-conditions-and-loop-clock)) | 1:1 |

- REST and TIE cells hide offset, velocity and COND in the panel and keep their stored values (`sound_panel.cpp` read path, `SequencerRuntime::set_step_field`).

| Setting | Default | Range / owner |
| --- | --- | --- |
| LINEAR mode | OFF | 0–3 (`LINEAR_MODE`) |
| Trigger | CLOCK | CLOCK, EUCLIDEAN, NOTE (`SEQUENCER_TRIGGER`) |
| Division | 1/16 | 23 divisions (`LINEAR_DIVISION`) |
| Gate | 50 % | 1–100 (`LINEAR_GATE_PERCENT`) |
| Latch | OFF | ON/OFF (`LINEAR_LATCH`) |
| Record root | MIDI 60 | 0–127 (`LINEAR_RECORD_ROOT`); not writable during capture |
| Playback root | MIDI 60 | 0–127 (`LINEAR_PLAYBACK_ROOT`) |
| Euclidean Mute | OFF | ON/OFF (`EUCLIDEAN_MUTE`) |

EUCLIDEAN DIRECT gate duration uses its source division instead of the LINEAR division.

### Capture

- Capture arms only when stopped and in LINEAR mode. One capture owner exists at a time (`SequencerRuntime::capture_action`, `capture_owner_`).
- Accepted Note Ons on the receive channel append NOTE cells, including repeats. REST and TIE actions append one cell. Hold duration, Note Off and gaps append nothing (`SequencerRuntime::append_note`).
- Capture auditions through the timbre's mono path (`BlockHandoff::apply_input_event`).
- Capacity is 64 cells. At FULL, the capture owner's Note Ons are not admitted and the phrase does not wrap (`DirectMidiInputOwner::accept`, `append_step`).
- FINISH publishes a nonempty, valid candidate and sets the playback root to the record root. CANCEL and failed publication keep accepted data (`capture_action`, `replace_phrase`).
- Capture ends before START or CONTINUE begins playback.

### Edit publication

- Cell edits publish before the next consumed event (`publish_pending` in `advance_step`).
- INSERT, DELETE and LINEAR LOAD publish at the playing phrase's wrap. They publish immediately while stopped or over an empty phrase, and that adoption re-times the grid (`accept_structural_edit`, `load_working_linear_pattern`).
- Content edits coalesced with a pending structural candidate publish with it at wrap (`edit_step`).
- Each phrase wrap increments the LINEAR pass count used by LEN AUTO (`advance_step`).

### LINEAR roots and NOTE trigger

- CLOCK and EUCLIDEAN triggers use the playback root, or a MIDI root override ([routing](performance-routing-and-note-ownership.md#3-roots-sustain-and-capture)).
- The NOTE trigger requires a playing transport (`SequencerRuntime::note_on`):
  - The first eligible Note On sets the session root and consumes no cell.
  - Each later eligible Note On consumes one cell, including equal-sample repeats.
  - Note Ons while stopped or after clock loss set nothing and are not replayed.
  - Loss of the session root's port clears only the session root. The cursor is kept (`retire_note_root`).
  - START resets the session and cursor. Mode exit and trigger change reset the session. STOP, CONTINUE and clock loss or reacquisition keep both.
  - Note Off and CC64 never change the session.

## Playback

- NOTE resolves root plus cell offset through `resolve_linear_pitch` and `SharedPitchService::resolve` (shape applied once), then admits one articulation at the cell velocity (`BlockHandoff::apply_linear_step`).
- REST releases the owned articulation at its trigger. TIE keeps a live articulation and is silent without one.
- The next cell's kind is known at each step (`advance_step`). When it is TIE, no ordinary release is scheduled (`schedule_release`). Otherwise the articulation releases at onset plus gate, or at the terminal TIE.
- Gate ticks: `max(1, floor((divisionTicks × gatePercent + 50) / 100))`. `divisionTicks` comes from the division catalog below (`SequencerRuntime::gate_ticks`).
- Accepted MIDI actions at a sample apply before generated events at that sample (`BlockHandoff::render_due_before`). Actions resolve to samples through the transport. Rendering splits only at actual actions (`render_until`).
- Each release matches its captured articulation owner (`release_captured`, `same_handle`).
- Retained phrases stay available while another mode is selected.

## Shared tempo and step division

Division ticks are `768 × numerator / denominator` (`division_ticks`, `sequencer_runtime.cpp`). The table is independent of sample rate.

| Family | Fraction of a whole note | Grid ticks |
| --- | --- | ---: |
| Straight | `2/1` | 1536 |
| Straight | `1/1` | 768 |
| Straight | `1/2` | 384 |
| Straight | `1/4` | 192 |
| Straight | `1/8` | 96 |
| Straight | `1/16` | 48 |
| Straight | `1/32` | 24 |
| Straight | `1/64` | 12 |
| Dotted | `3/2` | 1152 |
| Dotted | `3/4` | 576 |
| Dotted | `3/8` | 288 |
| Dotted | `3/16` | 144 |
| Dotted | `3/32` | 72 |
| Dotted | `3/64` | 36 |
| Dotted | `3/128` | 18 |
| Dotted | `3/256` | 9 |
| Tuplet (triplet) | `2/3` | 512 |
| Tuplet (triplet) | `1/3` | 256 |
| Tuplet (triplet) | `1/6` | 128 |
| Tuplet (triplet) | `1/12` | 64 |
| Tuplet (triplet) | `1/24` | 32 |
| Tuplet (triplet) | `1/48` | 16 |
| Tuplet (triplet) | `1/96` | 8 |

The fastest division is 1/96, eight grid ticks, one MIDI Clock pulse.

## Euclidean generator

Each timbre owns Steps, Pulses, Rotation, Density Lock with its reference ratio, source division, DIRECT Mute, Velocity Random, and per-step COND and velocity.

| Setting | Range | Default |
| --- | --- | --- |
| Steps `N` | 1–64 | 16 |
| Pulses `K` | 0–`N` | 4 |
| Rotation `R` | 0–`N−1` | 0 |
| Density Lock | ON/OFF | ON |
| Source division | 23 regular divisions | 1/16 |
| DIRECT Mute | ON/OFF | OFF |
| Velocity Random | 0–100 % | 0 |
| Step velocity | 1–127 | 100 |
| Step COND | 0–42 | 1:1 |

- Mask: for position `i` in `0…N−1`, pulse when `(i × K) mod N < K`. The pulse is stored at bit `(i + R) mod N` of a 64-bit mask. `K = 0` gives no pulses and `K = N` gives all pulses (`prepare_euclidean`).
- Preparation builds the mask and controls as one working-revision candidate outside realtime work (`adopt_euclidean`).
- Density Lock: Pulses edits capture the reference ratio. Steps edits scale Pulses by `(Pref × N + Nref / 2) / Nref`, keep at least one pulse for a nonzero reference and clamp to `N`. With the lock OFF, absolute Pulses are clamped to `N`. Rotation is normalized modulo `N` after Steps edits (`set_euclidean_steps`).
- Source position: `floor((tick − anchor) / sourceTicks) mod N`. The anchor is the start tick, or the onset that launched a wrap (`take_euclidean_step`).
- A source onset consumes one downstream event for a pulse. A rest consumes none. A muted DIRECT pulse consumes none. The source position advances in every case.
- A pulse whose COND fails is silenced: no DIRECT note. A driven LINEAR or ACID step sounds only if the pulse COND and its own COND both pass (`StepGate`, `take_euclidean_acid_event`).
- Pass count for LEN AUTO: `floor(floor((onset − anchor) / sourceTicks) / N)` plus the row offset (`euclidean_pass`).
- DIRECT velocity: the step velocity moves toward a pseudo-random target in 60–120 by Velocity Random percent, rounded and clamped to 60–120. The draw uses a per-timbre stream that COND chance draws do not share (`randomized_euclidean_velocity`).
- Edits publish before the next eligible source step (`publish_euclidean`). The source division adopts at the old source boundary on the new lattice (`take_euclidean_step`). Edits never move the anchor; restoring a value restores alignment.

## Step conditions and loop clock

- Catalog: 43 generated codes, `step_condition_rules`. Code 0 is 1:1. Codes 0–35 are the A:B loop counts for B = 1–8 in canonical order. Codes 36–42 are chances of 10, 25, 33, 50, 67, 75 and 90 % (`step_condition_canonical`).
- Storage: a LINEAR cell keeps its COND above the kind bits of its kind byte (`pack_step_kind`, `preset_codec.cpp`). An ACID NOTE keeps it in its timing byte, so the payload stays 131 bytes. A Euclidean step keeps COND and velocity as two-byte cells (`euclidean_cell_bytes` = 2) in the 64-cell rhythm record.
- Evaluation happens at the step onset. A:B tests the row pass count (LEN AUTO) or the shared loop count (LEN 1–16). Chance codes draw from the timbre's chance stream; loop codes do not advance it (`step_condition_passes`, `condition_loop`).
- Failure: a failed LINEAR NOTE plays as REST and the cursor advances. A failed ACID NOTE plays as REST, consumes its pitch position and ends the articulation (`acid_interpreter_consume`). A silenced Euclidean pulse fails every code.
- Every count wraps at 840, the least common multiple of 1–8 (`step_condition_loop_cycle`).
- LOOP LEN 0 (AUTO, default): each row counts its own passes. LINEAR counts phrase wraps, ACID counts timing wraps and Euclidean counts source passes.
- LOOP LEN 1–16 bars: `loop = (Start Loop − 1 + floor(tick / (LEN × 768))) mod 840`. Both timbres read the same count in every mode (`SharedTransport::loop_index`).
- A LEN edit applies at the next loop boundary, or at the next bar when leaving AUTO (`set_loop_bars`). LOOP renumbers the running count and keeps boundaries (`set_loop`). START sets every count to Start Loop (`restart_loop`).
- Project saves LEN and Start Loop (1–8). Running counts are not saved (`publish_loop_settings`, `project_revision_`).

## Native ACID Pattern

Canonical payload: 131 bytes (`AcidPatternPayload`, `acid_pattern_payload_bytes`), preset encoding owned by the [preset contract](../control/preset-state-and-recovery.md#semantic-payload).

| Field | Bytes | Content |
| --- | ---: | --- |
| Pitch positions | 64 | Note 0–12 (C through upper C), octave index 0–3 (−1/0/+1/+2), Accent, outgoing Slide |
| Timing positions | 64 | NOTE, REST or TIE, with COND |
| Length | 1 | 1–64 timing events, default 16 |
| Meter | 1 | 4/4 (0, default) or 3/4 (1) |
| Grid | 1 | Straight 1/16 (0, default) or triplet 1/8 (1) |

- Pitch: key = root + note + (octave index − 1) × 12, where index 1 is the base octave. The key resolves through shared pitch and is clamped to MIDI 0–127 (`acid_interpreter_consume`, `SharedPitchService::resolve`).
- Authored root: MIDI 48 by default, range 0–127 (`ACID_ROOT`).
- Note velocity is 100 (`nominal_step_velocity`). Accent is a flag on the note, not a velocity value.
- Timing: NOTE consumes the next pitch position. REST and TIE consume none. Timing wrap resets pitch consumption only.
- Grid: straight events last 48 ticks with a 24-tick gate; triplet events last 64 ticks with a 40-tick gate. No gate percentage control exists (`grid_timing`).
- Meter groups a bar of `Meter beats × 192 / Grid event ticks` positions: 16 and 12 on straight, 12 and 9 on triplet (`acid_bar_positions`). Meter is display grouping only. Next Bar remains 768 transport ticks.
- Length shortening keeps hidden positions. Timing positions beyond Length are not played.
- Outgoing Slide connects to the next pitch-bearing NOTE through continuing TIEs. REST breaks the connection. A NOTE sets the Accent latch, and REST and TIE keep it (`acid_interpreter_consume`).
- A new or cleared Pattern has C at the base octave, Accent and Slide OFF, timing NOTE at all positions and COND 1:1 (`initialize_acid_pattern`).
- Trigger: each clock event or Euclidean pulse consumes one timing event. A Euclidean rest consumes none. A zero-pulse Euclidean trigger consumes no ACID event, so it cannot advance the ACID timing wrap or adopt a Next Wrap ACID launch. Now and Bar launches still apply at their transport tick (`take_euclidean_acid_event`, `publish_acid_wrap`).
- Interpreter cursors reset at START and at Project recall. Launch adoption releases the previous articulation (`acid_interpreter_start`, `release_pattern_owner`).

## Resident slots, edits and launch

- Each timbre has 16 resident working slots, plus four payload roles: active, staged edit, frozen launch and preparation. Each timbre holds 20 payloads of 131 bytes. Both timbres total 5,240 bytes (`acid_working_slot_count`, `acid_payload_role_count`, `acid_total_payload_bytes`).
- Playing, editor and queued references are distinct identities (`AcidResidentState`).
- Each timbre has at most one PITCH draft and one TIME draft. A draft records slot incarnation, position and original value. Changing editor slot or drafted position requires commit or discard (`select_acid_editor_slot`, `pitch_draft`, `time_draft`).
- An in-place edit advances the slot's working revision. A whole-slot LOAD advances the slot incarnation, which makes edits and drafts of the old incarnation stale (`edit_acid_pattern_field`, `load_acid_working_pattern`).
- Note content edits of the playing slot publish at the next event. Length, Grid and Meter publish at wrap, with any coalesced content (`stage_acid_edit`, `staged_structural`, `publish_acid_wrap`).
- QUEUE freezes one working revision in the frozen-launch role. REQUEUE replaces it after successful preparation, and a failed preparation keeps the old queue. CANCEL removes the queued launch (`queue_acid_slot_internal`, `cancel_acid_queue`).
- A launch at a Next Wrap or Next Bar boundary takes precedence over a pending live edit of the old slot. A running queue survives STOP, CONTINUE and START.
- Mode exit and Project recall cancel pending drafts, preparation and queued launches (`cancel_acid_mode_transactions`, `publish_acid_project_timbre`).

## Pattern library selection

- Working LOAD (`replace_working`) replaces the addressed working Pattern and requests its playback. MIDI library recall (`playback_only`) stages playback without replacing working Patterns or their catalog links (`BlockHandoff::load_pattern`).
- A library record is read into the shared storage candidate, then at most one matching timbre is admitted per foreground slice. A busy playback queue keeps the candidate and target until admission (`preset_lifecycle_patterns.cpp`).
- Native ACID freezes the library payload in its frozen-launch role. Its resident identity uses the nonresident slot sentinel `UINT8_MAX`. LINEAR snapshots alternate between `library_phrase` and `pending`. Euclidean masks alternate between `library_euclidean` and `pending_euclidean` (`queue_linear_snapshot`, `queue_euclidean_snapshot`).
- Working edits do not change the audible library snapshot (`SequencerRuntime::edit_step`).
- A stopped selection adopts without a note. A running selection follows [Launch timing](#launch-timing). An empty current LINEAR phrase admits immediately and re-times playback (`load_working_linear_pattern`).
- A pending launch survives STOP. Mode exit, Project recall and panic cancel queued work (`cancel_library_queue`, `clear_library_playback`).
- Return to Working (`LibraryPatternAction::return_to_working`, panel `WORK`) selects the working Pattern under Launch timing. For ACID it requeues the editor slot. A queued return adopts the live working Pattern at the boundary. Without an active or queued snapshot it changes nothing (`SequencerRuntime::return_to_working`).
- Project recall opens stopped with each timbre's working Pattern audible, clears library source metadata and resets interpreters (`publish_acid_project_timbre`).

## Publication identity

| Identity | Owner | Fences |
| --- | --- | --- |
| Source/route generation | `SharedTransport::generation`, `DirectMidiInputOwner::receive_route_generation` | Admitted input and trigger work after source recovery, filter, channel or mode change. |
| Phrase or slot incarnation | `phrase_identity`, `AcidResidentState::slot_incarnation` | Whole replacements, distinct from edits to the same object. |
| Working revision | `working_revision`, `pending_revision`, `euclidean_revision` | Edits, capture and publication. |
| Immutable queued revision | `AcidResidentState::queued`, library queue roles | The prepared launch snapshot until launch or cancel. |
| Captured articulation owner | `PhysicalVoiceHandle` in `physical_notes_` and `release_handle` | Gates and scheduled release work. |

- Lifecycle cleanup precedes publication and new admission. Candidates are prepared outside sample recurrence. Active consumers keep immutable snapshots until their publication boundary.
- Audio consumers perform no storage read and no whole-bank copy. Aggregate memory maxima are owned by the [F405 envelope](../platform/f405-resource-envelope.md#preset-job-overlap).

## Workload

- At 300 BPM and 1/96 whole note, qualify up to 120 clocked source steps per second per timbre. Qualify NOTE-trigger bursts separately.
- Qualification follows the [F405 sequencer playback qualification](../platform/f405-resource-envelope.md#sequencer-playback-qualification).
