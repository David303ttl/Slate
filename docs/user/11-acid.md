# Acid engine

One monophonic voice: a saw/square shaper, the shared low-pass (DIODE18 by default), Slide and Accent. It has no Utility window and no Direct lane.

<!-- @generate flow acid -->

## Oscillator

- One phase drives both waveforms. **WAVE** selects SAW or SQUARE. A change crossfades over one block.
- The square shape depends on pitch. Its threshold and transition width are interpolated between three anchors:

| Anchor | Frequency |
| --- | --- |
| Low | 10 Hz |
| Mid | 85 Hz |
| High | 1,000 Hz |

- Below 10 Hz and above 1,000 Hz the end shape holds.
- Pitch is limited to 45 % of the native rate.

## Controls

<!-- @generate fields acid -->

- Filter Decay is on FILT ENV. Accent is on DYNAMICS.
- There is no Utility page.

## Slide

| Property | Value |
| --- | --- |
| Slide time (SLID) | 0–0.5 s, default 0.066 s |
| Meaning | Time to cover 95 % of the pitch difference |
| Curve | First-order, in the logarithmic pitch domain |

- A Slide happens on a **connected** note: the gate is open and the new note arrives without a retrigger.
- Direct MIDI: a Legato note over a held note slides. A disconnected note jumps to its pitch and restarts Attack.
- LINEAR: every NOTE jumps and restarts Attack.
- Native ACID: a NOTE slides when the previous NOTE has its outgoing Slide flag. TIE carries the flag through. A connected NOTE without Slide jumps without restarting envelopes.
- Slide time 0 jumps and keeps the connected articulation.
- A modulated Slide time is captured per note.
- Pitch Bend (±2 semitones) applies on top of a slide.

## Accent

| Source of Accent | Condition |
| --- | --- |
| DIN, USB, LINEAR, EUCLIDEAN DIRECT | Velocity 101–127 |
| Native ACID | The Accent flag on the pitch position |

| Control | Range | Default |
| --- | --- | --- |
| Accent level (ALVL) | 0–12 dB | 1.9 dB |
| Accent filter (AFLT) | 0–100 % | 50 % |

- While accented, AMP gain rises by Accent level, and the cutoff rises by Accent filter × FILTER envelope.
- The Accent latch is kept through Release and cleared at voice reset.
- Connected notes keep the AMP and FILTER stages. A trigger restarts Attack.

## Filter

- Defaults: DIODE18, bass compensation ON, cutoff 2,420 Hz, resonance 15 %.
- The VCA applies its soft knee after the Accent gain. See [Signal chain](05-signal-chain.md#signal-chain).

## Acid CC shortcuts

<!-- @generate cc acid -->

- Acid also answers the shared fields. See [MIDI CC](31-ref-midi.md#midi-cc).

## Factory Programs

<!-- @generate factory_engine acid -->
