# USB wavetable banks and RAM playback

## Contract

- 256 shared USB banks, W000–W255, at `SLATE/WAVES/Wnnn.BIN` (`firmware/application/fat32.h`). Project and Program references follow the [storage contract](../control/preset-state-and-recovery.md#shared-usb-banks).
- Audio runs from immutable PCM in RAM during loads.
- Rendering never erases or programs internal Flash (`rendering_never_writes_flash`, `tests/host/wavetable_flash_access.cpp`).

## Authoring and row geometry

Owners:

- Geometry: [`definitions/wavetables/format.json`](../../../../definitions/wavetables/format.json) → `firmware/generated/wavetables/wavetable_format.h`.
- Writer: `write_library`, `bank_path` in `tools/slate_tools/images/wavetable_bank.py`. Used by `tools/prepare_wavetables.py` and the Slate Manager checks.
- Factory sources: `tools/slate_tools/images/wavetable_author.py`.
- Row synthesis: `tools/slate_tools/images/wavetable_mips.py`. Twiddles: `tools/slate_tools/images/wavetable_twiddles.py`.

Row geometry (generated `row_samples`, `row_harmonics`, `row_upper_increment`):

| Row | Samples per frame | Highest harmonic H | Inclusive upper increment |
| ---: | ---: | ---: | ---: |
| 0 | 256 | 127 | 2^24 (16,777,216) |
| 1 | 128 | 63 | 2^25 (33,554,432) |
| 2 | 64 | 31 | 2^26 (67,108,864) |
| 3 | 64 | 15 | 2^27 (134,217,728) |
| 4 | 64 | 7 | 2^28 (268,435,456) |
| 5 | 32 | 3 | 2^29 (536,870,912) |
| 6 | 32 | 1 | 1,932,735,283 (signed increment magnitude limit) |

Synthesis rules (`wavetable_mips.py`):

- Base 256 permits rows 0–6. Base 128 permits rows 1–6 (`legal_start`).
- Source frame: one period of N ≥ 2 finite samples (`_project`). The mean is removed.
- Forward DFT normalized by N. Power-of-two lengths use radix-2 decimation in time with bit-reversed input. Twiddles are checked in through length 256 (`TWIDDLE_POINTS`); larger stages use binary64 roots. Other lengths evaluate only the retained bins.
- Retained bins: 1…127 for SINGLE, 1…63 for MORPH. Bins at or above the destination Nyquist are excluded (`limit = min(N // 2, size // 2 − 1)`).
- An even-length source Nyquist coefficient is split across its conjugate pair when upsampling.
- Bins with magnitude ≤ ulp(peak) × N are zeroed.
- MORPH: corresponding complex bins are blended between neighbouring source frames at positions i/15, i = 0…15 (`_sweep`). Cycles are evaluated at j/size with periodic wrap.
- Significant harmonic K: the largest positive bin at or above 0.001 × its frame's largest positive-bin magnitude, across frames. Zero for silence (`SIGNIFICANT_HARMONIC_FRACTION`, `significant_harmonic`).
- Stored rows: the largest legal row with H ≥ K through row 6 (`mip_rows`).
- Row taper: unity for k ≤ max(1, ⌊4H/5⌋); above the knee B, `(1 + cos(π(k − B)/(H + 1 − B)))/2` (`_taper`). Synthesis at j/row_length with conjugate symmetry and forward normalization. Phase is preserved and the fundamental keeps unity gain.
- Scale: one gain = 32767 / max(|source cycles|, |untapered cycles|, |stored rows|) (`mip_rows`). Silence stays zero.
- Rounding: only the final PCM16 values, to nearest with ties away from zero (`_round_away`).
- SINGLE collections are split after preparation, keeping gain, order and row suffix (`single_pcm`).

## Bank file format

Little-endian. PCM is signed little-endian PCM16. One bank per file, with no embedded number, layout identity or trailer.

| Offset | Bytes | Value |
| ---: | ---: | --- |
| 0 | 8 | ASCII `SLATEWT1` |
| 8 | 4 | Format 1 |
| 12 | 4 | Exact file length |
| 16 | 1 | Kind: 1 MORPH, 2 SINGLE |
| 17 | 1 | Frame count F |
| 18 | 2 | Base cycle samples |
| 20 | 1 | First stored row R |
| 21 | 1 | Stored row count 7 − R |
| 22 | 2 | Reserved, zero |
| 24 | 4 | PCM offset |
| 28 | 4 | PCM bytes |
| 32 | 16 | Name: printable ASCII 32–126, 1–16 characters, zero-padded on the right |
| 48 | 16 | Reserved, zero |
| 64 | 32 | Content SHA-256 |
| 96 | 32 | SHA-256 of header bytes 0–95 |

Derived values:

- Per-frame bytes S = 2 × Σ row samples R…6. R is 1…6 for MORPH and 0…6 for SINGLE.
- PCM bytes = F × S. File length = PCM offset + PCM bytes. Maximum file length 42,112 bytes (`maximum_bank_file_bytes`).
- Resident limits: MORPH lane 12,288 B (`morph_pcm_max_bytes`); SINGLE frame 1,280 B (`single_pcm_max_bytes`).

Layout:

- MORPH: PCM offset 128. Rows R…6 in order, each row holding all 16 frames in sweep order. Content digest: SHA-256 of the complete PCM.
- SINGLE: PCM offset 128 + 32 × F. Directory: one SHA-256 per frame from byte 128. Content digest: SHA-256 of the directory bytes. Each frame's rows R…6 are contiguous. Directory entry j covers S bytes at PCM offset + j × S (zero-based).
- Samples within each cycle are ordered by increasing phase.

Validation (`parse_wavetable_bank_header`, `WavetableBankDecoder` in `firmware/common/wavetable_assets.cpp`):

- Magic, format, length field equal to file length, reserved bytes zero, kind and geometry, name characters, header digest over bytes 0–95.
- Length checks before offset arithmetic. Truncated and extra-byte files are rejected.
- Directory and selected-frame digests are checked before publication. The writer validates the same layout (`tools/slate_tools/images/wavetable_bank.py`).

## Runtime lookup

- Resident layout (`WavetableBank`, `firmware/common/wavetable_assets.h`): rows in order, and each row holds all resident frames contiguously. `row_pcm(row)` = PCM + frames × samples(start, row) × 2.
- Selected row clamped to the stored suffix (`WavetableBank::stored_row`).
- Row decisions (`firmware/core/oscillator_rows.h`): a row is unsafe when the magnitude exceeds its inclusive upper increment. Step up at ≥ 7/8 of the bound (`row_crosses_up`); step down below 3/4 (`row_below_down`). Fades last `row_fade_frames` = 32 frames with weights k/31.
- MORPH: position p maps to frame coordinate q = (F − 1)·p (`frame_coordinate`). Linear between adjacent frames with exact endpoints. Moving MORPH uses a fixed-point frame coordinate initialized from the absolute block offset (`FrameRamp`).
- SINGLE: one-based frame min(authored, F) (`effective_wavetable_frame`). The resident view holds one frame.
- Interpolation (`firmware/core/wavetable_frame_reader.h`): linear. Fraction is Q31 (`pcm_fraction_bits` = 31). PCM results are Q14 (`pcm_interpolation_scale` = 2^14). Codes are read little-endian without aligned access.
- Pitch selection: [shared selector](oscillator-waveforms.md#pitch-and-level-selection).
- Coupled rendering keeps the pre-level OSC2 block in bounded scratch for FM and ring. Both waves mix before the filters.

### Bank and mip transitions

Wavetable oscillators (`WavetableSource::begin_block`, `firmware/engines/wavetable_source.cpp`):

- Accepted numbers, views and controls publish at one nominal block boundary.
- Equal PCM continues without a fade (`WavetableBank::same_sound`: presence, tag, kind and start level).
- Different PCM fades on the edited oscillator over 32 native frames, weights k/31 for k = 0…31 (`fade_fraction_step`). A fade runs only while the lane sounds. Otherwise the edit applies directly.
- A lane counts as sounding when its level, ring or FM (OSC2) is active.
- An edit fade suppresses row fades. Only an unsafe row is dropped (`keep_safe`).
- Each oscillator keeps committed and retiring descriptors (`committed_`, `retiring_`): at most two lookup endpoints, including FM and ring taps.
- Fade progress, phase and MORPH coordinates carry across block splits.
- `begin_block` returns false while a fade is active and the voice sounds.
- Both oscillators publish as a consistent pair. Only changed lanes fade.

FM operators (`FmSource::select_rows`, `firmware/engines/fm_source.cpp`):

- A bank change adopts the new row level at the next block without a fade (`row_tag_` change).
- Row changes inside one bank fade (`row_level_update`), as for Wavetable lanes.

## Selection and residency

Bank kinds (`firmware/common/wavetable_assets.cpp`, `wavetable-engine.md` controls):

| Bank kind | Geometry | WT oscillator control | Playback |
| --- | --- | --- | --- |
| MORPH | Exactly 16 frames × 128 samples | E1 edits POS, 0–100 % | Sweeps between adjacent frames. Position accepts modulation. |
| SINGLE | 1–32 independent frames of 256 samples | E1 edits FRM, 1 through the frame count | Loops one cycle. Position has no effect. |

- Mixed kinds are allowed, for example OSC1 MORPH with OSC2 SINGLE.
- FM operators select one SINGLE frame with `engine.fm.opN.frame`. FM rejects non-SINGLE banks (`wavetable_residency.cpp`).
- The effective frame is clamped to the bank's range. The authored value is not overwritten.
- New bank, control and range publish together after validation. A pending or failed load leaves the current controls active.

### RAM budget

| Item | Value | Owner |
| --- | --- | --- |
| Pairs | 3 | `wavetable_pair_count` |
| Lanes per pair | 2 × 12,288 B | `wavetable_pair_bytes`, `morph_pcm_max_bytes` |
| Total PCM | 73,728 B | 3 pairs |
| FM operator cycles | 4 slots; each ≤ 1,280 B, four fit in one pair | `maximum_engine_banks`, `single_pcm_max_bytes` |
| Metadata | ≤ 2,048 B, outside PCM | `wavetable_residency_metadata_bytes` |

- `WavetableResidency` is a member of `ApplicationRuntime`, whose storage uses the default `.bss` section mapped to SRAM1 (`firmware/application/entry.cpp`, `firmware/generated/target/application_memory.ld`).

### Buffer ownership and recall

`WavetableResidency` (`firmware/application/wavetable_residency.h`, `wavetable_residency.cpp`):

- Media epoch per resolved lane (`stale_lanes`, `epochs`). A lane from an earlier epoch is reread when the number is selected again.
- Candidate reads go into an unreferenced pair (`candidate_`). The published pair stays unchanged until the candidate completes.
- A failed, cancelled or superseded read leaves the published sound unchanged.
- Publication occurs at a render boundary, after the previous transition releases its pair (`retiring()`, `release_retired()`).
- Pairs hold the published, retiring and candidate sets. A and B are pinned for BACK (`pin_morph_b`, `morph_a_pair_`, `morph_b_pair_`), with no USB access.
- Busy while a candidate exists or every pair is referenced (`FatStatus::busy`).
- A completed fade finishes from RAM after removal. Retiring data stays valid through the final fade sample.

### Responsiveness

On the fitted key with USB audio and MIDI active:

- Selection to first audible target sample: 75 ms for one SINGLE frame edit, 250 ms for two MORPH banks. Includes foreground scheduling, verification, publication and audio buffering.
- BACK restores audible playback within 10 ms without storage access.

## Verification

Host tests (CMake programs in `cmake/SlateHostTests.cmake`):

- `wavetable_assets_test` (`tests/host/wavetable_assets.cpp`): header parsing, malformed-file rejection, SINGLE directory and MORPH layout checks, chunked digests.
- `wavetable_storage_test` (`tests/host/wavetable_storage.cpp`): full, streamed, chained, fragmented and sparse reads, cancellation, directory scan.
- `wavetable_residency_test` (`tests/host/wavetable_residency.cpp`): tight overlap, interrupted loads with cancel, remove and replace, rejected candidates, reuse, FM publication, bounded slices, delayed publication, shared volume.
- `wavetable_rows_test` (`tests/host/wavetable_rows.cpp`): selection bounds, steady rows, fades, guard and retrigger, mid-block pitch events, split invariance, bank edits with rows.
- `wavetable_source_test` (`tests/host/wavetable_source.cpp`): bank fades, split fades, moving MORPH, muted and idle lanes, route-aware fades, lookup.
- `wavetable_adoption` (`tests/host/wavetable_adoption.cpp`): publication, reuse equal to full preparation, retired buffers unread, FM references, engine replacement.
- `wavetable_flash_access_test`: rendering never writes flash.
- `python -I -S tools/slate.py test --target wavetable` (`tools/slate_tools/checks/wavetable_tests.py`): independent byte vectors, golden SHA-256 for MORPH-000 and SINGLE-255, writer validation.
- `python -I -S tools/slate.py test --target wavetable-mips` (`tools/slate_tools/checks/wavetable_mip_tests.py`): generated rows and mip-chain banks decoded independently of their generators.
- `python -I -S tools/slate.py test --target wavetable-fm`: [FM check](fm-engine.md#verification).

R5:

- Factory playback with USB connected. Removal, missing and corrupt bank data are host tests.
- Uninterrupted audio, cancellation and repeated recall with MIDI and USB audio active, under the [R5 resource gate](../platform/f405-resource-envelope.md#audio-and-foreground-budgets) for both timbre assignments.
