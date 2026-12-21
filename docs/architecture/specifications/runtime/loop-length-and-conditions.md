# Loop Length and Step Conditions

Covers TOOLS LOOP **LEN**, **STRT** and **LOOP**, the shared bar loop clock, sequencer lengths and per-step **COND**.

- Runtime owner: [step conditions and loop clock](performance-runtime-and-publication.md#step-conditions-and-loop-clock).
- Operator controls: [TOOLS LOOP](../control/operator-ui-and-scale-contract.md).
- Values: `definitions/parameters/parameters.json` (schema) and `firmware/generated/parameters/parameters.h` (generated IDs and ranges).

## 1. Clock arithmetic

| Quantity | Value | Owner |
| --- | --- | --- |
| Ticks per quarter note | 192 | `firmware/core/modulation_clock.h:grid_ticks_per_quarter_note` |
| Bar (whole note) | 768 ticks | `modulation_clock.h:grid_ticks_per_whole_note`, `shared_transport.h:grid_ticks_per_bar` |
| Song Position unit | 48 ticks (1/16 note), 16 units per bar | `shared_transport.h:grid_ticks_per_song_position` |
| Loop count wrap | 840 = lcm(1…8) | `step_condition.h:step_condition_loop_cycle` |
| Shared index range | 0–839 internal, 1–840 on LOOP | `shared_transport.cpp:loop_index`, `read_setting` |
| A:B denominator | B = 1–8 | `step_condition.h:step_condition_loop_maximum` |
| Chance threshold | P% → P × 2^32 ÷ 100 (integer) | `step_condition.h:make_step_condition_rules` |
| Chance stream seeds (timbre A, B) | `0x9E3779B9`, `0x7F4A7C15` | `step_condition.h:step_condition_chance_seeds` |

Formulas:

- Shared index at tick t: `n(t) = (offset + floor((t − anchor) / (LEN × 768))) mod 840` over the active segment (`SharedTransport::loop_index`). After START: anchor 0, offset STRT − 1 (`restart_loop`).
- Bar in loop, 0-based: `b(t) = floor((t − anchor) / 768) mod LEN` (`loop_bar`). The help row shows `b + 1`.
- LEN 0 (AUTO): `n(t)` holds at its offset; COND rows count their own passes (`SharedTransport::row_loops`).
- `A:B` passes iff `n mod B = A − 1` (`step_condition_passes`). Its cycle is B loops, which is LEN × B bars.
- Run loop k (k = 1 at START) first passes `A:B` at `k = ((A − STRT) mod B) + 1`, then every B loops.
- Chance: passes iff the next draw of the timbre stream is below the threshold. `n`, LEN and STRT are not read.

## 2. Controls and stored fields

| Control | Field (generated ID) | Range, default | Saved | Effect | Owner |
| --- | --- | --- | --- | --- | --- |
| E1 LEN | `transport.loop_bars` (403) | 0 = AUTO, 1–16 bars; AUTO | Project | The running loop ends at its old length (when the old LEN is AUTO: at the next bar) and the new length counts from that boundary. While stopped, the next START applies it from bar 1 | `SharedTransport::write_setting`, `set_loop_bars` |
| E2 STRT | `transport.start_loop` (404) | 1–8; 1 | Project | Used by START and PUSH. Does not move a running count | `write_setting`, `restart_loop` |
| E3 LOOP | `transport.loop` (402) | 1–840; 1 | no | Renumbers the shared index and every row count. Loop boundaries stay | `set_loop`, `BlockHandoff::set_transport_setting` |
| PUSH (TOOLS LOOP) | none | none | no | Writes STRT into LOOP | `sound_panel.cpp:SoundPanel` loop view |

TOOLS LOOP display (`sound_panel.cpp:SoundPanel::loop_setting`, `render_loop`):

| LEN | Row 4 help text | LOOP field value |
| --- | --- | --- |
| 0 (AUTO) | `A PASSES  PUSH RESET`, timbre selected by A/B | selected timbre's row pass count + 1 |
| 2–16 | `BAR bb/nn PUSH RESET` (bb = bar + 1, nn = LEN) | shared index + 1 |
| 1 | `PUSH RESET` | shared index + 1 |

The LOOP value is refreshed once per rendered block while running (`BlockHandoff`, `SharedTransport::observe_loop`).

## 3. Transport events

| Event | Tick | Shared index | Row counts | Owner |
| --- | --- | --- | --- | --- |
| START (panel, MIDI Start, internal) | reset to 0 | restarts at STRT on bar 1; uses the current LEN | set to STRT − 1 | `SharedTransport::command(start)`, `restart_loop`, `BlockHandoff::apply_transport_command` (`set_row_loops(first_loop)`) |
| STOP | holds | holds | unchanged | `command(stop)` |
| CONTINUE | resumes from the held tick | continues | unchanged | `command(resume)` |
| Song Position Pointer | tick = value × 48 | follows the new tick under the current segment | unchanged | `command(song_position)`, `SequencerRuntime::reconcile_clock` |
| Internal tempo, running | continuous | unchanged | unchanged | `write_setting(TRANSPORT_INTERNAL_TEMPO)` |
| Internal tempo, stopped | no effect | unchanged | unchanged | same |
| External clock lost | holds at the last tick (`phase_at` returns the held value while unanchored) | holds | unchanged | `invalidate_clock`, `retire_clock` |
| External clock regained | continues from the held tick | resumes | unchanged | `observe_clock` |
| Project-scope adoption | transport stops | restarts at STRT on tick 0 (`publish_loop_settings` → `restart_loop`) | unchanged until the next START | `BlockHandoff` replacement path (`publish_stopped_tempo`, `publish_loop_settings`) |
| Program recall, Pattern launch, library LOAD | no effect | no effect | no effect | `queue_replacement(…, is_project = false)`; no caller of `restart_loop`, `set_loop` or `set_row_loops` on these paths |

## 4. Sequencer counters and pass lengths

Pass length in bars = pass ticks ÷ 768.

| Sequencer | Unit that advances the sequence | Pass length | Row count (LEN AUTO) advances | Owner |
| --- | --- | --- | --- | --- |
| LINEAR, CLOCK | one division of ticks (§5) | steps × division ticks | at the first event of the next pass | `SequencerRuntime::take_step`, `advance_step` |
| LINEAR, NOTE | one Note On | set by the player's Note Ons; no tick length | same | `note_on` |
| LINEAR, EUCLIDEAN | one driven pulse | steps consumed pulses | same | `take_euclidean_step` |
| EUCLIDEAN row | one source division of ticks (§5) | steps × source ticks | at the first pulse of the next pass | `euclidean_pass`, `take_euclidean_step` |
| EUCLIDEAN DIRECT | one pulse | steps × source ticks | as EUCLIDEAN row | `take_euclidean_step` (direct branch) |
| ACID, CLOCK | one event: 48 ticks (1/16) or 64 ticks (1/8T) | length × event ticks | at the first event of the next pass (`wrap_pending`) | `take_acid_event_internal`, `acid_interpreter_consume` |
| ACID, EUCLIDEAN | one pulse consumes one timing event | length pulses | as ACID, CLOCK | `take_euclidean_acid_event` |
| Modulation sequence | one division of ticks (§5) | length × step ticks | no row counter and no COND | `modulation_sources.cpp:sequence_position` |

ACID Meter (4/4 or 3/4) is stored and displayed. It is not read by `grid_timing`, so it does not change event timing.

| Item | Field | Range | Default | Owner |
| --- | --- | --- | --- | --- |
| LINEAR phrase length | events | 1–64 | not a Project field | `linear_phrase_capacity` (64) |
| LINEAR division | `linear.division` | 23 choices (§5) | 1/16 | `SLATE_PARAMETER_LINEAR_DIVISION_FRACTIONS` |
| EUCLIDEAN steps | `euclidean.steps` | 1–64 | 16 | `euclidean_step_capacity` (64) |
| EUCLIDEAN pulses | none | 0–steps | 4 | `SequencerRuntime` Euclidean row |
| EUCLIDEAN rotation | none | 0–steps − 1 | 0 | `SequencerRuntime` Euclidean row |
| EUCLIDEAN source division | `euclidean.source_division` | 23 choices (§5) | 1/16 | `SLATE_PARAMETER_LINEAR_DIVISION_FRACTIONS` |
| ACID length | `acid.length` | 1–64 timing events | 16 | `acid_timing_position_capacity` (64) |
| ACID grid | `acid.grid` | 1/16 (48 ticks, gate 24) or 1/8T (64 ticks, gate 40) | 1/16 | `acid_interpreter.h` constants |
| ACID meter | `acid.meter` | 4/4, 3/4 | 4/4 | `acid_pattern.h` (no timing effect) |
| Modulation sequence length | `mod.sequence.length` | 1–16 | 16 | `SLATE_MODULATION_SEQUENCE_STEP_COUNT` |
| Modulation sequence division | `mod.sequence.division` | 21 choices (§5) | 1/16 | `SLATE_MODULATION_DIVISION_FRACTIONS` |
| Modulation playback | `mod.sequence.playback` | LOOP, RETRIGGER, ONE SHOT | LOOP | `ModulationSequencePlayback` |

Saved: LINEAR division, EUCLIDEAN steps and source division are Project fields. The ACID payload and LINEAR phrases are Pattern data. Modulation sequence fields are timbre_sound fields.

## 5. Step durations

Regular division (`linear.division`, `euclidean.source_division`):

| Choice | Fraction of whole note | Ticks |
| ---: | --- | ---: |
| 0 | 2/1 | 1536 |
| 1 | 1/1 | 768 |
| 2 | 1/2 | 384 |
| 3 | 1/4 | 192 |
| 4 | 1/8 | 96 |
| 5 | 1/16 | 48 |
| 6 | 1/32 | 24 |
| 7 | 1/64 | 12 |
| 8 | 3/2 | 1152 |
| 9 | 3/4 | 576 |
| 10 | 3/8 | 288 |
| 11 | 3/16 | 144 |
| 12 | 3/32 | 72 |
| 13 | 3/64 | 36 |
| 14 | 3/128 | 18 |
| 15 | 3/256 | 9 |
| 16 | 2/3 | 512 |
| 17 | 1/3 | 256 |
| 18 | 1/6 | 128 |
| 19 | 1/12 | 64 |
| 20 | 1/24 | 32 |
| 21 | 1/48 | 16 |
| 22 | 1/96 | 8 |

Modulation sequence division (`mod.sequence.division`):

| Choice | Fraction of whole note | Ticks |
| ---: | --- | ---: |
| 0 | 16/1 | 12288 |
| 1 | 8/1 | 6144 |
| 2 | 4/1 | 3072 |
| 3 | 2/1 | 1536 |
| 4 | 1/1 | 768 |
| 5 | 1/2 | 384 |
| 6 | 1/4 | 192 |
| 7 | 1/8 | 96 |
| 8 | 1/16 | 48 |
| 9 | 1/32 | 24 |
| 10 | 3/2 | 1152 |
| 11 | 3/4 | 576 |
| 12 | 3/8 | 288 |
| 13 | 3/16 | 144 |
| 14 | 3/32 | 72 |
| 15 | 3/64 | 36 |
| 16 | 2/3 | 512 |
| 17 | 1/3 | 256 |
| 18 | 1/6 | 128 |
| 19 | 1/12 | 64 |
| 20 | 1/24 | 32 |

## 6. COND evaluation per sequencer

| Sequencer and trigger | COND read | Test moment | Count (LEN set) | Count (LEN AUTO) | Failed or silenced result | Owner |
| --- | --- | --- | --- | --- | --- | --- |
| LINEAR, CLOCK | `linear.step_condition` | step onset (`next_step_tick`) | shared index | `phrase_loop` | NOTE becomes REST; cursor advances | `take_step`, `gated` |
| LINEAR, NOTE | `linear.step_condition` | Note On arrival | shared index | `phrase_loop` | REST | `note_on` |
| LINEAR, EUCLIDEAN | pulse: `euclidean.step_condition`; step: `linear.step_condition`; both must pass | pulse onset | shared index (both) | pulse: Euclidean row count; step: `phrase_loop` | silenced pulse: the driven step is consumed as REST | `take_euclidean_step` |
| EUCLIDEAN DIRECT | `euclidean.step_condition` (the step's own COND is not read) | pulse onset | shared index | Euclidean row count | no note; no event consumed | `take_euclidean_step` (direct branch) |
| ACID, CLOCK | `acid.time_condition` on NOTE timing positions | timing onset | shared index | `acid_loop` | REST; pitch position consumed; articulation ends | `take_acid_event_internal`, `acid_interpreter_consume` |
| ACID, EUCLIDEAN | pulse: `euclidean.step_condition`; time: `acid.time_condition`; both must pass | pulse onset | shared index (both) | pulse: Euclidean row count; time: `acid_loop` | REST; pitch position consumed | `take_euclidean_acid_event` |
| ACID, NOTE trigger | none | none | none | none | not accepted | `SequencerRuntime::write_setting` |
| Modulation sequence | none | transport tick (LOOP playback) or own elapsed (RETRIGGER, ONE SHOT) | not read | not read | none | `sequence_position` |

Rules:

- REST and TIE carry no COND and are not gated. Only NOTE steps are tested (`gated`, `acid_interpreter_consume`).
- A Euclidean pulse outside the mask produces no event and draws nothing.
- A pulse and the driven step draw from the same timbre chance stream, pulse first.
- `StepGate::passes` fails every code when silenced and draws nothing (`step_condition.h`).

## 7. COND catalog

The same 43 codes are used by `linear.step_condition`, `euclidean.step_condition` and `acid.time_condition`. Codes are the generated `SLATE_PARAMETER_LINEAR_STEP_CONDITION_*` values in `firmware/generated/parameters/parameters.h`, and the labels come from `choice_catalogs.step_condition` in `definitions/parameters/parameters.json`.

| Code | Label | Choice | Passes when (n = shared loop index, or row pass count under AUTO) | LINEAR step | EUCLIDEAN pulse | ACID NOTE |
| ---: | --- | --- | --- | :---: | :---: | :---: |
| 0 | 1:1 | `loop_1_of_1` | always | yes | yes | yes (NOTE positions) |
| 1 | 1:2 | `loop_1_of_2` | n mod 2 = 0 | yes | yes | yes (NOTE positions) |
| 2 | 2:2 | `loop_2_of_2` | n mod 2 = 1 | yes | yes | yes (NOTE positions) |
| 3 | 1:3 | `loop_1_of_3` | n mod 3 = 0 | yes | yes | yes (NOTE positions) |
| 4 | 2:3 | `loop_2_of_3` | n mod 3 = 1 | yes | yes | yes (NOTE positions) |
| 5 | 3:3 | `loop_3_of_3` | n mod 3 = 2 | yes | yes | yes (NOTE positions) |
| 6 | 1:4 | `loop_1_of_4` | n mod 4 = 0 | yes | yes | yes (NOTE positions) |
| 7 | 2:4 | `loop_2_of_4` | n mod 4 = 1 | yes | yes | yes (NOTE positions) |
| 8 | 3:4 | `loop_3_of_4` | n mod 4 = 2 | yes | yes | yes (NOTE positions) |
| 9 | 4:4 | `loop_4_of_4` | n mod 4 = 3 | yes | yes | yes (NOTE positions) |
| 10 | 1:5 | `loop_1_of_5` | n mod 5 = 0 | yes | yes | yes (NOTE positions) |
| 11 | 2:5 | `loop_2_of_5` | n mod 5 = 1 | yes | yes | yes (NOTE positions) |
| 12 | 3:5 | `loop_3_of_5` | n mod 5 = 2 | yes | yes | yes (NOTE positions) |
| 13 | 4:5 | `loop_4_of_5` | n mod 5 = 3 | yes | yes | yes (NOTE positions) |
| 14 | 5:5 | `loop_5_of_5` | n mod 5 = 4 | yes | yes | yes (NOTE positions) |
| 15 | 1:6 | `loop_1_of_6` | n mod 6 = 0 | yes | yes | yes (NOTE positions) |
| 16 | 2:6 | `loop_2_of_6` | n mod 6 = 1 | yes | yes | yes (NOTE positions) |
| 17 | 3:6 | `loop_3_of_6` | n mod 6 = 2 | yes | yes | yes (NOTE positions) |
| 18 | 4:6 | `loop_4_of_6` | n mod 6 = 3 | yes | yes | yes (NOTE positions) |
| 19 | 5:6 | `loop_5_of_6` | n mod 6 = 4 | yes | yes | yes (NOTE positions) |
| 20 | 6:6 | `loop_6_of_6` | n mod 6 = 5 | yes | yes | yes (NOTE positions) |
| 21 | 1:7 | `loop_1_of_7` | n mod 7 = 0 | yes | yes | yes (NOTE positions) |
| 22 | 2:7 | `loop_2_of_7` | n mod 7 = 1 | yes | yes | yes (NOTE positions) |
| 23 | 3:7 | `loop_3_of_7` | n mod 7 = 2 | yes | yes | yes (NOTE positions) |
| 24 | 4:7 | `loop_4_of_7` | n mod 7 = 3 | yes | yes | yes (NOTE positions) |
| 25 | 5:7 | `loop_5_of_7` | n mod 7 = 4 | yes | yes | yes (NOTE positions) |
| 26 | 6:7 | `loop_6_of_7` | n mod 7 = 5 | yes | yes | yes (NOTE positions) |
| 27 | 7:7 | `loop_7_of_7` | n mod 7 = 6 | yes | yes | yes (NOTE positions) |
| 28 | 1:8 | `loop_1_of_8` | n mod 8 = 0 | yes | yes | yes (NOTE positions) |
| 29 | 2:8 | `loop_2_of_8` | n mod 8 = 1 | yes | yes | yes (NOTE positions) |
| 30 | 3:8 | `loop_3_of_8` | n mod 8 = 2 | yes | yes | yes (NOTE positions) |
| 31 | 4:8 | `loop_4_of_8` | n mod 8 = 3 | yes | yes | yes (NOTE positions) |
| 32 | 5:8 | `loop_5_of_8` | n mod 8 = 4 | yes | yes | yes (NOTE positions) |
| 33 | 6:8 | `loop_6_of_8` | n mod 8 = 5 | yes | yes | yes (NOTE positions) |
| 34 | 7:8 | `loop_7_of_8` | n mod 8 = 6 | yes | yes | yes (NOTE positions) |
| 35 | 8:8 | `loop_8_of_8` | n mod 8 = 7 | yes | yes | yes (NOTE positions) |
| 36 | 10% | `chance_10` | draw < 10% threshold (n not read) | yes | yes | yes (NOTE positions) |
| 37 | 25% | `chance_25` | draw < 25% threshold (n not read) | yes | yes | yes (NOTE positions) |
| 38 | 33% | `chance_33` | draw < 33% threshold (n not read) | yes | yes | yes (NOTE positions) |
| 39 | 50% | `chance_50` | draw < 50% threshold (n not read) | yes | yes | yes (NOTE positions) |
| 40 | 67% | `chance_67` | draw < 67% threshold (n not read) | yes | yes | yes (NOTE positions) |
| 41 | 75% | `chance_75` | draw < 75% threshold (n not read) | yes | yes | yes (NOTE positions) |
| 42 | 90% | `chance_90` | draw < 90% threshold (n not read) | yes | yes | yes (NOTE positions) |

## 8. Relation tables

### 8.1 Cycle length in bars (LEN × B)

| LEN (bars) | B=1 | B=2 | B=3 | B=4 | B=5 | B=6 | B=7 | B=8 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
| 2 | 2 | 4 | 6 | 8 | 10 | 12 | 14 | 16 |
| 3 | 3 | 6 | 9 | 12 | 15 | 18 | 21 | 24 |
| 4 | 4 | 8 | 12 | 16 | 20 | 24 | 28 | 32 |
| 5 | 5 | 10 | 15 | 20 | 25 | 30 | 35 | 40 |
| 6 | 6 | 12 | 18 | 24 | 30 | 36 | 42 | 48 |
| 7 | 7 | 14 | 21 | 28 | 35 | 42 | 49 | 56 |
| 8 | 8 | 16 | 24 | 32 | 40 | 48 | 56 | 64 |
| 9 | 9 | 18 | 27 | 36 | 45 | 54 | 63 | 72 |
| 10 | 10 | 20 | 30 | 40 | 50 | 60 | 70 | 80 |
| 11 | 11 | 22 | 33 | 44 | 55 | 66 | 77 | 88 |
| 12 | 12 | 24 | 36 | 48 | 60 | 72 | 84 | 96 |
| 13 | 13 | 26 | 39 | 52 | 65 | 78 | 91 | 104 |
| 14 | 14 | 28 | 42 | 56 | 70 | 84 | 98 | 112 |
| 15 | 15 | 30 | 45 | 60 | 75 | 90 | 105 | 120 |
| 16 | 16 | 32 | 48 | 64 | 80 | 96 | 112 | 128 |

### 8.2 A:B by run loop (STRT 1)

Each cell gives the `A:B` that passes in run loop k: `A = ((k − 1) mod B) + 1`.

| Run loop k (LOOP display with STRT 1) | B=1 | B=2 | B=3 | B=4 | B=5 | B=6 | B=7 | B=8 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 1:1 | 1:2 | 1:3 | 1:4 | 1:5 | 1:6 | 1:7 | 1:8 |
| 2 | 1:1 | 2:2 | 2:3 | 2:4 | 2:5 | 2:6 | 2:7 | 2:8 |
| 3 | 1:1 | 1:2 | 3:3 | 3:4 | 3:5 | 3:6 | 3:7 | 3:8 |
| 4 | 1:1 | 2:2 | 1:3 | 4:4 | 4:5 | 4:6 | 4:7 | 4:8 |
| 5 | 1:1 | 1:2 | 2:3 | 1:4 | 5:5 | 5:6 | 5:7 | 5:8 |
| 6 | 1:1 | 2:2 | 3:3 | 2:4 | 1:5 | 6:6 | 6:7 | 6:8 |
| 7 | 1:1 | 1:2 | 1:3 | 3:4 | 2:5 | 1:6 | 7:7 | 7:8 |
| 8 | 1:1 | 2:2 | 2:3 | 4:4 | 3:5 | 2:6 | 1:7 | 8:8 |

### 8.3 Bars covered by run loop k (STRT 1)

| Run loop k | LEN 1 | LEN 2 | LEN 4 | LEN 8 | LEN 16 |
| ---: | --- | --- | --- | --- | --- |
| 1 | 1 | 1-2 | 1-4 | 1-8 | 1-16 |
| 2 | 2 | 3-4 | 5-8 | 9-16 | 17-32 |
| 3 | 3 | 5-6 | 9-12 | 17-24 | 33-48 |
| 4 | 4 | 7-8 | 13-16 | 25-32 | 49-64 |

### 8.4 Pattern passes against the shared count

A step at bar offset `o` (0-based) of pass `p` (1-based) of a P-bar pattern reads `n = (STRT − 1 + floor(((p − 1) × P + o) / LEN)) mod 840`.

| Relation of P to LEN | Loops per pass | Passes per loop |
| --- | --- | --- |
| P = LEN | 1 | 1 |
| P = k × LEN | k | 1 ÷ k |
| LEN = k × P | 1 ÷ k | k |
| Neither divides the other | varies by pass | varies by loop |

## 9. Invariants

- The shared index is a function of the transport tick and the segment anchors. LOOP and PUSH never move a boundary (`set_loop`). A LEN edit adds a segment at the boundary (`set_loop_bars`, `loop_switch_tick_`).
- Every count is in [0, 840). Row counters wrap with `step_condition_loop_cycle`.
- A chance draw happens only when a chance code is evaluated. A gate that is already silenced draws nothing.
- Each timbre's chance stream is seeded in `SequencerRuntime::initialize`. START does not reseed it. Velocity Random uses its own stream (`velocity_state`).
- Saved: LEN and STRT (Project). LOOP and row counts are not saved.

## 10. Verification

Run from the repository root, for example `.\tools\slate.ps1 test --target shared_transport`.

| Target | Tests |
| --- | --- |
| `shared_transport` | `every_ab_condition_repeats_over_the_loop_cycle`, `chance_conditions_pass_at_their_rates_and_leave_loop_codes_alone`, `loop_length_start_loop_and_reset`, `loop_length_edit_waits_for_the_loop_boundary`, `external_loss_and_frozen_position` |
| `block_handoff` | `test_linear_clock_failed_note_is_consumed_as_rest`, `test_euclidean_pulse_condition_gates_the_driven_step`, `test_euclidean_direct_conditions_follow_the_source_position`, `test_linear_conditions_count_phrase_passes_under_auto`, `test_euclidean_driven_acid_spends_its_pitch_on_a_failed_pulse` |
| `acid_interpreter` | `test_failed_condition_consumes_the_pitch_and_breaks_the_articulation` |
| `application_runtime` | `tools_loop_page` |
