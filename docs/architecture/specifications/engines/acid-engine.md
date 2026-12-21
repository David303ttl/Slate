# Monophonic Acid Engine

`AcidEngine` (`engines/acid_engine.h`) is one mono member: a saw/square oscillator, connected Slide, Accent gain and the shared character low-pass (Diode 18 default). Direct MIDI and LINEAR notes use the ordinary note path. Native ACID supplies NOTE/REST/TIE actions with explicit Accent and Slide flags through the same articulation owner. Acid has no Utility window.

Signal flow: [signal path](../runtime/signal-path.md#acid).

| Symbol | Owner |
| --- | --- |
| `render_voice_block`, `render_waveform`, `render_waveform_transition` | `engines/acid_engine.cpp` |
| `AcidPitch::apply_action`, `prepare_span`, `combine_increment` | `engines/acid_pitch.cpp` |
| `acid_saw_square_shape`, `acid_band_limited_square` | `core/acid_square_waveform.h` |
| `prepare_acid_controls` | `engines/acid_controls.cpp` |
| NOTE/REST/TIE, Accent and Slide flags | `application/acid_interpreter.cpp` |

## Oscillator

- One phase accumulator (`AcidTimbre::phase`) drives both waveforms. Gate-closed time advances phase by elapsed native frames (`advance_phase_to`).
- A fresh binding starts at phase 0 (`acid_initial_phase_word`) and reference pitch MIDI 69, 440 Hz (`AcidPitch::reset`), until its first note.
- Saw: built-in band-limited rows ([oscillator-waveforms](oscillator-waveforms.md#pitch-and-level-selection)). The row decision uses the larger of the current and target increments (`saw_row_hint`) at nominal block starts and target changes.
- Square: `acid_band_limited_square(phase, saw, shape)` = `raw_acid_saw_derived_square(ramp) − ramp + saw`, where `ramp` is the naive rising saw of the same phase and `saw` is the band-limited saw. Every anchor-interpolated shape has the ramp's reset step (static_assert in `acid_square_waveform.h`), so the reset edge is band-limited.
- Shape is taken per frame from the attained frequency, bend included (`acid_saw_square_shape_for_increment`):

| Anchor | Threshold | Reciprocal transition width |
| --- | ---: | ---: |
| 10 Hz (`acid_square_low_anchor_hz`) | −0.4 | 1.25 |
| 85 Hz (`acid_square_mid_anchor_hz`) | 0 | 12.5 |
| 1000 Hz (`acid_square_high_anchor_hz`) | 0.5 | 25 |

- Between anchors, threshold and width interpolate with `acid_square_smooth_step` over frequency. Outside 10–1000 Hz the endpoint shape holds.
- Shaper (`raw_acid_saw_derived_square`): `p = 0.5 + (saw − threshold) × width` clamped to [0, 1], output `2·p²(3 − 2p) − 1 + threshold`.
- Output = `acid_source_calibration_gain` (0.25) × source sample.
- Waveform edits crossfade saw and square over one block (`waveform_blend`) with phase preserved.
- Shape anchor references: [Burnett measurements](https://synth-diy.org/pipermail/synth-diy/2015-October/150013.html), [Roland service notes, Q8](https://www.synfo.nl/servicemanuals/Roland/ROLAND_TB-303_SERVICE_NOTES.pdf#page=4).

## Pitch transition and Slide

Connection (`AcidPitch::apply_action`):

- Connected: gate open and `force_retrigger` clear, with `gate_continuous` set (native NOTEs also accept `slide`). Native Slide requires the `slide` flag on a connected NOTE; the interpreter sets it from the previous NOTE's outgoing Slide, which TIEs carry through.
- Connected direct Legato note with a new pitch: Slide from attained pitch when Slide Time is nonzero; zero time jumps on the action sample and keeps the connected articulation (`connected_note`).
- Disconnected direct note and LINEAR NOTE: jump to the resolved pitch and start Attack (`trigger`).
- Native NOTE without Slide while connected: jump, no envelope restart (`connected_note`).
- Repeated target while sliding: active motion kept (`slide`).
- TIE: keeps gate, pitch and Accent when live; a cold TIE has no effect.
- REST, Note Off and gate expiry: Release (`release`) and hold attained pitch (`release_increment_`).

Slide Time (`engine.acid.slide.time`, 0–0.5 s, default 0.066 s):

- T95 is the time to remove 95 % of the logarithmic pitch difference. Duration = `ceil(seconds × native rate)` frames (`prepare_acid_controls`, `ceil_binary32_product`). A modulated Slide Time is captured per note (`transition_seconds`).
- Response is first-order: `slide_response_for_frames` (`core/pitch_math.h`) leaves a 5 % residual at T95.
- `ExponentialSlide` settles when |residual| ≤ 0.001 semitone (`pitch_settle_tolerance_semitones`) or after 5 × T95 frames (`slide_settle_intervals`), then the increment equals the target.
- Moving spans re-anchor the unbent increment at nominal block boundaries (`prepare_block`). Steady spans reuse one increment (constant path in `prepare_span`).
- Ratio update (`motion_ratio`): cubic expansion of exp in binary32 for |ln ratio| ≤ 1/32, `octave_ratio` otherwise.

Pitch Bend and limit:

- Normalized Pitch Bend × 2 semitones (`pitch_bend_range_semitones`), applied as a ratio to the unbent increment, including during Slide. Bend changes ramp across the block (`bend_ramp_`). Slide progress and target stay in the unbent domain.
- The combined increment clamps to `acid_maximum_phase_increment` = 0.45 × 2³² (45 % of the native rate) before narrowing (`combine_increment`, `increment_for`).

## Accent and envelopes

- Accent latch per voice (`set_accent_latch`) from the note `accent` flag: DIN, USB, LINEAR and EUCLIDEAN DIRECT notes at velocity 101–127 (`NoteVelocity::accents`), or the explicit native ACID flag. Cleared at voice reset; kept through Release.
- AMP target = `accent_multiplier` × prepared VCA gain. `accent.level` is 0–12 dB (default 1.9 dB). Changes ramp over one block (`AmplifierGain::retarget`).
- While accented, cutoff adds `accent.filter` (0–1) × FILTER envelope (`accent_cutoff`).
- Connected notes keep AMP and FILTER stages. Trigger restarts Attack; release enters Release (`apply_envelope_action`).
- VCA knee: [AMP/VCA](../runtime/signal-path.md#gain-and-knee).

## Semantic controls and SOUND

- `definitions/parameters/parameters.json` owns `engine.acid.osc.waveform` (`saw` default, `square`) and `engine.acid.slide.time`, with defaults and bindings.
- Pages: VOICE (`sound.acid.osc`), Low-pass (`sound.synth_filter`), FILTER (`sound.filter`). Filter Decay is on FILT ENV (`env.filter.ad`); Accent is on DYNAMICS (`perf.dynamics`). No Utility page. [Panel layout](../control/operator-ui-and-scale-contract.md#parameter-editor-layout-locked).

## Qualification

Host tests (`tools/slate.py test --target <name>`):

| Target | Source | Cases |
| --- | --- | --- |
| `acid_pitch` | `tests/host/acid_pitch.cpp` | `t95_settle_and_release`, `slide_time_endpoints`, `slide_trajectories`, `split_invariance_and_retarget`, `bend_update_preserves_active_slide`, `active_slide_keeps_captured_response`, `zero_slide_and_high_bend`, `modulated_slide_preserves_its_captured_duration` |
| `acid_runtime_normal`, `acid_runtime_timing` | `tests/host/acid_runtime.cpp` | `raw_waveforms_and_split_render`, `saw_rows_follow_slide_and_split`, `accent_retarget_and_release_ramp`, `accent_retarget_preserves_attained_gain`, `native_acid_semantics_accent_and_slide`, `factory_peak_bound` (peak ≤ 0.5 at velocities 99, 100, 127), `silent_phase_reentry`, `connected_note_preserves_envelopes_and_contour`, `late_note_captures_attack_from_incoming_velocity` |
| `acid_interpreter` | `tests/host/acid_interpreter.cpp` | NOTE/TIE/Slide, Accent, wrap, cold TIE, deadlines |
| `block_handoff` | `tests/host/block_handoff/acid.cpp` | `test_native_acid_semantics_on_each_engine`, triplet deadlines, terminal TIEs |

Offline waveform references (`tools/slate.py test --target waveform-reference`, `run_acid`):

- Reference: binary64 `reference.acid_cycle` on a 65,536-point grid, DC removed, harmonics through the built-in row ceiling with Fejér weights (`tools/slate_tools/waveform/reference.py`).
- Production: `waveform_signals` renders the unfiltered native shaper (`acid`) and the band-limited square (`spans`) on coherent bins.
- At 10, 85, 1000 Hz and MIDI 96 (`_anchor`, `_acid_square`), the band-limited square must satisfy `scoring.ACID_*`: peak ≤ 1.5, |mean| ≤ 0.001, |fundamental| ≤ 1 dB against the filtered reference, rising midpoint ≤ 0.02 cycle. Its out-of-harmonic power must not exceed the unfiltered native shaper's.
- Slide 8 ↔ 1500 Hz over 2¹⁸ frames, 4-cycle windows: no peak, fundamental or phase misses (`_acid_square`).
- Native shaper: matches the analytic shape within 1e-4 (`SHAPE_ERROR_LIMIT`). Its anchor and slide misses are reported, not asserted (`_native_acid`).

R5: listen for clear Accent and Slide contrast and no unintended discontinuities. Resource cases per the [F405 envelope](../platform/f405-resource-envelope.md#audio-and-foreground-budgets).

Shared-channel SUB/Acid routing and CC/NRPN coverage follow the [MIDI qualification](../control/midi-control-and-sysex-protocol.md#qualification).
