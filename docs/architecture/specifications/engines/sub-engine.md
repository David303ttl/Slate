# Mono Subtractive Engine

SUB is one mono member with saw, width-controlled pulse, divided sub and noise sources, a resonant low-pass and an amp/filter envelope. Member reuse is owned by [voice admission](engine-voice-lifecycle.md#mono-member-admission).

Signal flow, Direct lane and gain staging: [signal path](../runtime/signal-path.md#sub).

| Symbol | Owner |
| --- | --- |
| `SubArticulation::apply_source`, `render_source` | `engines/sub_engine.cpp` |
| `SubSource::render`, `render_full_row`, `render_transition_span` | `engines/sub_source.cpp` |
| `SubSourceControls::prepare_block`, `prepare_span`, `modulate_levels`, `modulate_width` | `engines/sub_source_controls.cpp` |
| `ArticulatedPitch::prepare_span`, `apply_admitted_action` | `engines/articulated_pitch.cpp` |

## Source

- Saw: built-in band-limited rows ([oscillator-waveforms](oscillator-waveforms.md#pitch-and-level-selection)). One row level per voice (`SubSource::rows_`) is decided from the block-peak increment and pitch-target changes (`SubArticulation::render_source`).
- Pulse: `saw(p − duty) − saw(p) + (2·duty − 1)` from the concurrent saw lookup. The pulse lane gain carries polarity −1 (`sub_pulse_mix_scale`).
- Width: `engine.sub.osc.pulse_width` 0–1 maps to duty 0.05–0.95 (`duty_word`, generated law). Width changes ramp through an integer duty step anchored to the block end (`duty_at_position`, `prepare_duty`).
- Divided sub: a divider counter increments on each primary phase wrap (`advance_oscillator`). The sub phase word is the divider in the top bits over `phase >> divider_bits` (`divided_phase_word`).

| `engine.sub.osc.sub_shape` | Divider bits | Waveform |
| --- | ---: | --- |
| `SUB_1OCT` (default) | 1 | 50 % pulse of the divided phase |
| `SUB_2OCT` | 2 | 50 % pulse |
| `SUB_2OCT_NARROW` | 2 | 25 % pulse (duty offset −½) |
| `SINE_1OCT` | 1 | `oscillator_sine_word` |
| `SINE_2OCT` | 2 | `oscillator_sine_word` |

- Pulse-type sub lanes read the main cycle's row, which is selected for the main pitch and therefore bounds the sub's harmonics. Results saturate to ±1 (`row_unit_bound`).
- Lane gain ≤ ¼ per source (`sub_source_mix_scale`, `sub_source_lane_count` = 4). Total source bound ±1.
- Noise: xorshift32 per binding, seeded from slot incarnation, slot index and engine generation (`SubSource::initialize`). The general path advances noise only while the noise gain is nonzero. The all-lanes-active path advances every sample.
- Muted lanes keep phase and divider progression.
- Shape change: 32-frame crossfade on the same divider trajectory (`sub_shape_transition_frames`). An active fade finishes before the next target.
- Pitch and gain trajectories are prepared independently. Ramps are per block (`SubSourceRamp`).
- Phase, divider, noise, row and filter history persist through held-note changes and Release. A fresh binding or destructive engine replacement initializes them.

## Pitch and articulation

- Key and reference frequency: [shared pitch](shared-pitch.md#identity-and-domains) (`SharedPitchService::resolve`).
- `engine.sub.osc.register`: 16′, 8′, 4′, 2′ map to factors 1/2, 1, 2, 4 (table law; default 8′).
- `engine.sub.pitch.bend_range`: 0–24 semitones, default 2. Pitch Bend applies this range.
- Frequency limit: conversion to the phase increment (`ArticulatedPitch::phase_increment`) clamps to `sub_maximum_phase_increment` = 2³² / 5, one fifth of the native rate. Limit checks cover register and bend composition.
- `engine.sub.articulation.transition`: RETRIGGER (default) starts Attack on the retained member. LEGATO keeps the running gate and envelopes. Only `trigger` restarts envelopes (`apply_envelope_action`).
- `engine.sub.articulation.portamento_mode`: OFF (default), ON, AUTO. `engine.sub.articulation.portamento_time`: 0–5 s, default 0.1 s.
  - ON: connected pitch changes glide. AUTO: connected Legato glides. OFF or zero time: jump to target.
  - Glide starts at attained pitch and steps the integer phase increment linearly with quotient and remainder carried per frame (`PhaseIncrementSpan`, `ArticulatedPitch::retarget`). Bend and register edits retarget within the captured deadline.
- Native ACID: a NOTE with the `slide` flag glides with the authored portamento time. A connected NOTE without Slide jumps without restarting envelopes. TIE continues the articulation. REST, Note Off and gate expiry release at the current level, cancel glide and hold attained pitch.
- Accent: shared amount and cutoff/gain path (`accent_multiplier`, `accent_cutoff`). Velocity is unchanged.

## Semantic controls

- `definitions/parameters/parameters.json` owns SUB controls, domains, defaults and bindings. `firmware/generated/parameters/midi_map.json` lists CC and NRPN routes.
- Pages: MIX (`sound.sub.mix`), OSC (`sound.sub.osc`: width, shape, register, Direct), ART (`sound.sub.art`), UTILITY (`sound.utility`), Low-pass (`sound.synth_filter`), FILTER (`sound.filter`). PERF: DYNAMICS (`perf.dynamics`, velocity depths) and OUTPUT (`perf.output`, Timbre Level).
- Low-pass type: [standard resonant low-pass](synthesis-filter-providers.md#standard-resonant-low-pass).

## Direct sub

- `engine.sub.osc.sub_direct`: OFF (default) or ON, saved per sound.
- ON routes the sub lane to the Direct lane ([routing and law](../runtime/signal-path.md#direct-lanes)). OFF renders the single-lane sum.
- Headroom before Timbre Level, Direct ON with saw, pulse and sub at full level: 0.79 on R5 at the matrix accent (`qualify_filter_matrix.py`, `headroom` cells); host rendering at maximum accent 0.94 on nominal notes, 1.24 on held register-extreme notes. The Direct lane carries velocity and Accent gain linearly.

## Qualification

Host tests (`tools/slate.py test --target <name>`):

| Target | Source | Cases |
| --- | --- | --- |
| `sub_source` | `tests/host/sub_source.cpp` | `seed_and_noise_gain_output`, `phase_divider_and_lane_vectors`, `saw_pulse_phase_and_level_balance`, `controls_and_pwm_crossings`, `pulse_pwm_integer_boundaries`, `split_rendering_and_muted_history`, `zero_gain_lanes_preserve_history`, `shape_transition_and_coalescing`, `sine_shapes_follow_the_divided_phase`, `direct_route_crossfades_without_discontinuity`, `row_hint_selection_and_split_fades` |
| `sub_pitch` | `tests/host/sub_pitch.cpp` | `test_pitch_domains`, `test_ordinary_transitions`, `test_control_edits`, `test_note_retarget_and_release`, `test_transition_deadlines`, `test_acid_actions`, `test_segmented_spans`, `test_modulated_portamento_captures_time_and_keeps_continuous_pitch`, `test_invalid_input` |
| `sub_runtime_normal`, `sub_runtime_timing` | `tests/host/sub_runtime.cpp` | Runtime SUB playback |

- Coverage: lowest and highest requested pitches with maximum bend across octave switches and glide; finite, bounded sources at both duty extremes and all shapes; sine shapes against an independent sine of the divided phase; Direct route crossfade and OFF equal to the single-lane sum.
- R5: listen for stable tone and clean transitions on all four sources, singly and mixed, and for clicks at connected transitions and live depth edits. Resource cases per the [F405 envelope](../platform/f405-resource-envelope.md#audio-and-foreground-budgets).
