# Signal chain

<!-- @generate flow synth -->

| # | Stage | Function |
| --- | --- | --- |
| 1 | Source | Engine oscillators. Native rate, per sample |
| 2 | Utility | High-pass at Base, low-pass at Base + Width. Both edges 20–18,900 Hz. Bypassed at Base minimum with Width maximum |
| 3 | Low-pass | One resonant low-pass per timbre: CLEAN12, LADDER24, MS20 or DIODE18 |
| 4 | Drive | 0–100 %, exact bypass at 0 %. SOFT, WARM, HARD, FUZZ, FOLD or SQUARE. Applied after the filter |
| 5 | AMP/VCA | AMP envelope × velocity gain × Accent gain, then a soft knee |
| 6 | Timbre Level, Mute | −60 to +12 dB, then mute to exact zero |
| 7 | Output | MIX or SPLIT, Master gain, Output Safety, DAC and USB Audio |

- Each timbre has its own state in every stage. Timbre A feeds bus A and timbre B feeds bus B.
- Audio runs in 32-frame blocks at the native rate.
- The AMP/VCA soft knee is linear to ±0.60 and reaches 0.90 at ±1.20. There is no VCA drive control.
- Output Safety clamps to ±1 and replaces non-finite samples with silence. It is not a limiter.
- **MIX** sums A and B to both channels without normalization. **SPLIT** sends A left and B right.
- The analog volume knob attenuates after the DAC.

## Engine matrix

| Engine | Source | Utility | AMP envelope | Direct lane | Velocity depths |
| --- | --- | --- | --- | --- | --- |
| SUB | saw, pulse, divided sub, noise | yes | ADSR | sub lane, linear | VCA% and VCF% |
| Acid | saw/square shaper | none | ADSR | none | none |
| Wavetable | OSC1, OSC2, SUB oscillator | yes | ADSR | SUB oscillator, linear | VCA% and VCF% |
| FM | four operators | yes | fixed open role; operator envelopes | none | VCF% only; operator `VEL` replaces VCA% |
| Kick | Body, Punch, Click layers | yes | fixed open role; layer envelopes | Body, saturated | VCA% and VCF% |

- Engine flow diagrams: [SUB](10-sub.md#sub-engine), [Acid](11-acid.md#acid-engine), [Wavetable](12-wavetable.md#wavetable-engine), [FM](13-fm.md#fm-engine), [Kick](14-kick.md#kick-engine).
- An engine without an AMP envelope holds the AMP stage open at level 1 while its source sounds and releases it over 2 blocks.
- Accent applies to every engine: it adds `Accent level` gain at the AMP/VCA stage and `Accent filter` × FILTER envelope to the cutoff.

## Direct lanes

A Direct lane bypasses Utility, the low-pass and Drive. It takes the same AMP envelope and gain.

| Engine | Lane | Default | Law |
| --- | --- | --- | --- |
| SUB | Divided sub | OFF | linear, added after the main knee |
| Wavetable | SUB oscillator | OFF | linear, added after the main knee |
| Kick | Body | ON | saturated, own knee, then summed |

- Toggling a Direct lane crossfades within one 32-frame block.
- Kick shows `BODY DIR` on row 4 of UTILITY, Low-pass and FILTER while Body Direct is ON.

## Low-pass and Drive

| Type | Structure | Self-oscillation |
| --- | --- | --- |
| CLEAN12 | 2-pole state-variable | none; Q 8 at full resonance |
| LADDER24 | 4 one-poles with feedback and a saturator | above about 91 % resonance |
| MS20 | 2-pole Sallen-Key with high-passed feedback and a saturator | above about 91 % resonance |
| DIODE18 | 3 one-poles with feedback high-pass and a saturator | above about 91 % resonance |

| Control | Range | Default |
| --- | --- | --- |
| Type (CC 76) | CLEAN12, LADDER24, MS20, DIODE18 | CLEAN12; DIODE18 on Acid |
| Cutoff | 20–18,900 Hz, logarithmic | |
| Resonance | 0–100 % | |
| TRK% | −100 to +100 %: adds key position to the cutoff | |
| ENV% | −100 to +100 %: adds the FILTER envelope to the cutoff | |
| Drive (CC 77) | 0–100 % | 0 % |
| Drive type (CC 79) | SOFT, WARM, HARD, FUZZ, FOLD, SQUARE | SOFT |
| Bass comp (CC 78) | OFF, ON. Active on LADDER24 and DIODE18 only | ON on Acid, OFF elsewhere |

- Composed cutoff = cutoff + TRK% × key + ENV% × FILTER envelope + cutoff routes + velocity VCF depth, clamped to the cutoff range. Accent adds `Accent filter` × FILTER envelope.
- A type change crossfades over one 32-frame block. A Drive type change ramps through bypass.
- Drive sits after the low-pass and before the VCA. It is independent of the VCA knee.
- WARM and FUZZ remove DC with a 10 Hz high-pass after Drive.
- Drive is wet-only from 50 % for every type except SOFT.
- With Body Direct ON, Kick's Body bypasses Drive.
