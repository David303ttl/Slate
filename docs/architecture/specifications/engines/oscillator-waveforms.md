# Shared oscillator waveforms

## Ownership and arithmetic

| Symbol | Owner |
| --- | --- |
| Phase word, increment conversion, signed increment bound | `core/oscillator_phase.h` |
| Saw, folded sine and triangle, bipolar words | `core/oscillator_waveforms.h` |
| Row selection, fades, packed and PCM row reads | `core/oscillator_rows.h` |
| PCM16 cycle reader (Q31 weights, Q14 results) | `core/wavetable_frame_reader.h` |
| Noise | `core/noise_generator.h` |
| Acid shaper | `core/acid_square_waveform.h` |
| Built-in geometry and coefficients | `definitions/dsp/oscillator_waveforms.json` → `firmware/generated/dsp/builtin_saw_rows.h` (`tools/slate_tools/generation/oscillator_waveforms.py`) |

- Engine adapters own articulation, routing, gain, modulation and phase history.
- Built-in table `builtin_saw_packed`: 4,928 words (19,712 B) in `SLATE_CPU_TABLE`, a read-only Flash image copied to CCM at startup (`common/memory_placement.h`). Built-ins are generated constants and use no bank storage.
- External PCM geometry: [bank file format](wavetable-flash-profile.md#bank-file-format). Resident lookup: [runtime lookup](wavetable-flash-profile.md#runtime-lookup).
- Arithmetic: unsigned wrapping 32-bit phase. The upper phase bits index the row (`PackedSawRow::shift`), and phase carries across row changes. Signed PCM16 rows, Q31 weights and Q14 results (`wavetable_interpolate`), binary32 output (`builtin_saw_sample_scale`).
- Native-rate only. Production uses integer and binary32. Offline references are binary64 (`tools/slate_tools/waveform/reference.py`).

## Noise generator

- `noise_advance`: xorshift32 with shifts 13, 17, 5. Zero is the fixed point. `noise_seed(0)` = `noise_fallback_seed` (1).
- Read `oscillator_bipolar_word` for the signed word, or `oscillator_saw_word` for a unit sample in [−1, 1).
- Consumers: SUB binding seed (`SubSource::initialize`), FM one seed per operator (`noise_operator_seed`), Kick click (`kick_click.h`).

## Pitch and level selection

- Decision magnitude: largest nominal increment magnitude over the decision interval, saturated at `oscillator_maximum_signed_increment` = 0.45 × 2³² (`row_magnitude`). Audio-rate deviation is excluded.

| Lane | Decision magnitude |
| --- | --- |
| Acid | larger of current and target increment (`saw_row_hint`) |
| SUB | block-peak increment (`ArticulatedPitch::block_peak_increment`) |
| Wavetable | tuned carrier including FM sweep (`fm_peak_increment`), tuned modulator, tuned sub (`row_hint`) |
| FM | peak root × operator sweep × ratio (`fm_engine.cpp`) |

- Decision intervals begin at nominal block starts and at pitch-target changes. Wavetable carrier and modulator lanes decide at block starts only. Wavetable sub and FM operator lanes also decide at sample-accurate pitch-changing events (`WavetableRowHint::decide`, `fm_engine.cpp`).
- Unrelated render splits reuse the decision, fade progress and block coordinates (`row_level_advance`).
- Selection (`row_select`): the first row whose inclusive upper increment covers the magnitude. Above the last bound, the last row (fundamental only). Zero selects row 0.
- Up: on a rising decision, when `magnitude × 8 ≥ 7 × upper` of the current row, start a fade to the next row (fewer harmonics). The terminal row has no upward transition.
- Down: restore the first richer row with `magnitude × 4 < 3 × upper` (`row_below_down`).
- Unsafe row (magnitude above its upper bound): drop a retiring row at once. A multi-row jump adopts the safe row directly (`row_level_decide`).
- Fade: 32 frames, target weights 0/31 through 31/31 (`row_fade_weight_step`, `RowBlendOf::sample`). A fade in progress is not reversed. Silent or unheld lanes adopt directly (`row_level_adopt`, `row_level_unheld`).
- Comparisons use 64-bit cross-products (`row_crosses_up`, `row_below_down`).

## Built-in rows

- Generated from `definitions/dsp/oscillator_waveforms.json`. Row i (i = 0…16) has upper increment ⌊2^(22 + i/2)⌋. Row 17 ends at the 0.45 cycles/sample limit (1,932,735,283). Adjacent rows with identical length and harmonics merge, leaving 17 physical rows (`builtin_saw_row_count`). The 2³⁰ row merges into the limit row.
- Upper increments, sample counts and harmonic ceilings: `builtin_saw_row_upper_increment`, `builtin_saw_row_samples`, `builtin_saw_row_harmonics` in `builtin_saw_rows.h`.

| Physical rows | 0–1 | 2–3 | 4–7 | 8–11 | 12–16 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Samples | 1024 | 512 | 256 | 128 | 64 |

- Harmonic ceiling H = min(N/2 − 1, ⌊(2³¹ − 1)/U⌋) for samples N and upper increment U (`_ceiling` in `reference.py`). DC and the table Nyquist bin are zero.
- Saw coefficients: Fourier amplitudes of the rising saw 2p − 1 with Fejér weights (1 − k/(H+1)). Quantized at 32767 codes per unit, round half away from zero (`saw_codes`).
- Packed word: low int16 = `sample[i]`; high int16 = `sample[(i+1) & mask] − sample[i]`. Reads use Q14 interpolation (`packed_saw_sample_q14`).
- Positive-first pulse: `P = saw(p − d) − saw(p)`.
  - SUB: `P + (2d − 1)`, bounded to ±1 (`row_pulse_fraction`). Fixed 50 % and 25 % duties read the row at offsets `row_half_duty_log2` and `row_quarter_duty_log2`.
  - FM: `P / (2·max(d, 1−d))` (`pulse_params`).
  - Wavetable sub SQUARE: 50 % pulse saturated to ±1. The square is never normalized independently.
- Sine: `oscillator_sine_word`, an odd polynomial through x⁷ on the folded quarter cycle (`oscillator_sine_c1`…`c7`), |error| < 2e-6. FM HSIN, ASIN and QSIN apply their centering, scaling and quarter-step laws (`fm_source.cpp`). Triangle: `oscillator_triangle_word` = 4 × folded quarter cycle.
- Acid square: the [Acid shaper](acid-engine.md#oscillator) in the saw/square engine. FM `acid_square` applies `raw_acid_saw_derived_square` to the naive `oscillator_saw_word` with no band-limited correction (`fm_source.cpp`).

## Acceptance

- References: binary64 in `tools/slate_tools/waveform/reference.py`. Production arithmetic: `tests/host/waveform_signals.cpp`, scored by `tools/slate_tools/waveform/scoring.py`.
- Run: `tools/slate.py test --target waveform-reference` (`run_signals`, `run_acid`).

| Check | Limit | Verified by |
| --- | --- | --- |
| Built-in row reader and PCM16 reader against binary64 | ≤ 2 codes | `_builtin_rows`, `_reader` (`PCM_CODE_TOLERANCE`) |
| Row geometry, bounds and selection at each boundary | exact | `_geometry`, `_selector` |
| Folded sine and triangle | ≤ 5e-6 and ≤ 1e-6 | `_folded_waves` |
| MIDI 96 saw and 5/50/95 % pulse: residual power reduction against the fundamental-matched raw comparator | ≥ 40 dB | `_bandlimited` (`RESIDUAL_REDUCTION_DB_MINIMUM`) |
| MIDI 96 fundamental against the filtered reference | ≤ 0.5 dB | `_bandlimited` (`FUNDAMENTAL_TOLERANCE_DB`) |
| 32-frame level blend against a phase-aligned binary64 blend | ≤ 2 codes | `_blend` |
| Production selector against the binary64 model over rising and falling sweeps, boundary vibrato, stationary spans and multi-row jumps | equal | `_builtin_rows` |
| FM carrier mean frequency at route depth 6, all FM waveforms | ≤ 0.5 % | `tests/host/fm_source.cpp` `modulated_carrier_keeps_pitch` |
| Acid anchors and slide | see [Acid qualification](acid-engine.md#qualification) | `_native_acid`, `_acid_square` |

Host C++ tests:

- `oscillator_waveforms`: `saw_word_matches_cycle_saw`, `noise_generator_follows_xorshift32`, `frame_reader_interpolates_one_cycle`.
- `acid_runtime_normal`: `raw_waveforms_and_split_render` checks split-render output equality. `saw_rows_follow_slide_and_split` also checks row state byte equality across splits.
