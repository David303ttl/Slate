# Shared pitch

[Input ownership](../runtime/performance-routing-and-note-ownership.md#2-admission-and-input-precedence)

| Symbol | Owner |
| --- | --- |
| `SharedPitchService` (`resolve`, `from_key`, `set_shape`) | `core/shared_pitch.h`, `core/shared_pitch.cpp` |
| `ResolvedPitch`, `PitchShape`, `midi_key_norm` | `core/pitch_types.h` |
| Scale masks | `definitions/dsp/scales.json` → `firmware/generated/dsp/scales.h` |
| Direct and LINEAR/EUCLIDEAN DIRECT admission | `application/block_handoff.cpp` (`resolve_linear_pitch`, `admit_note`) |
| Native ACID pitch | `application/acid_interpreter.cpp` |

## Identity and domains

| Domain | Contract |
| --- | --- |
| Ingress identity | Source port and raw MIDI key of an admitted note, stored with its physical handle. Note Off releases the captured handle (`BlockHandoff::release_captured`). |
| Source key | Direct: raw incoming key. LINEAR and EUCLIDEAN DIRECT NOTE: active playback root + signed offset (`resolve_linear_pitch`). Native ACID: `acid.root` + 12 × octave selector + pitch class. Roots and root caches hold unshaped keys. REST and TIE resolve no pitch. |
| Resolved musical key | The timbre [pitch shape](#pitch-shape) applied to the source key (`SharedPitchService::resolve`). |
| Reference pitch | Equal temperament: key `n` → `440 × 2^((n−69)/12)` Hz. Key 69 is A4 (`midi_reference_key`). |
| Engine pitch | Reference pitch after the engine's own register, bend, glide and limits. Engine transforms leave the resolved key and release identity unchanged. |

## Pitch shape

Each timbre owns one shape (`SharedPitchService::set_shape` / `shape`). It is stored per timbre in the Project, edited on the SEQ KEY page and by NRPN.

| Field | Range | Default | Parameter |
| --- | --- | --- | --- |
| Transpose octave | −3…+3 | 0 | `pitch.transpose_octave` |
| Transpose semitone | −11…+11 | 0 | `pitch.transpose_semitone` |
| Scale root | C…B | C | `pitch.scale_root` |
| Scale | 23 masks in `scales.json` | Chromatic | `pitch.scale` |

- `resolve`: `key = quantize(clamp(source + 12 × octave + semitone, 0, 127))`. The sum is computed in 64-bit before the clamp.
- Quantize: nearest key whose pitch class is in the root-relative scale mask. An equidistant tie resolves to the lower key (`build_quantization`).
- The 128-entry table is rebuilt per timbre in `set_shape` on each edit. `resolve` performs one addition, clamp and lookup.
- Chromatic with zero transpose is the identity.
- A shape edit applies to the next admitted pitch. Sounding articulations keep their resolved pitch.
- Roots ≥ 12 and scale indices ≥ `scale_count` are rejected (`valid_shape`).
- MIDI Thru forwards raw input and is not shaped.

## Processing order

- Resolve once per pitch-bearing action before admission (`block_handoff.cpp` before `admit_note`; `acid_interpreter.cpp` before the event).
- Engines consume `ResolvedPitch.reference_hz` and `key_norm`. Phase conversion runs outside the sample loop.
- Native ACID: `acid.pitch_note` 0–12 (C through upper C); `acid.pitch_octave` −1, 0, +1, +2 (× 12 semitones) relative to `acid.root` (default 48, C3). The mapping is independent of the sound engine.
- Labels (`write_scientific_name`): key 0 is C−1, key 127 is G9.

## Common key modulation value

- `midi_key_norm(key) = 2 × key / 127 − 1` (`core/pitch_types.h`), carried as `ResolvedPitch::key_norm`.
- `SLATE_MODULATION_SOURCE_KEY_TRACKING` returns this bipolar value (`core/modulation_sources.cpp`).
- Engines keep the last admitted pitch's value through Release (Acid: `AcidPitch::note_key_norm`).

## Verification

- `tools/slate.py test --target shared_pitch` (`tests/host/shared_pitch.cpp`): `key_norm_endpoints_and_reference`, `key_frequencies_follow_equal_temperament`, `scientific_names_and_buffer_bounds`, `resolve_clamps_keys_and_timbres`, `pitch_shape_transposes_and_quantizes`, `every_scale_root_and_transpose_matches_reference` (independent nearest-key reference over all scales, roots and transposes).
- Admission paths: `tests/host/block_handoff/`, `tests/host/acid_interpreter.cpp`.
- R5: emitted pitch under ordinary tuning and bend.
