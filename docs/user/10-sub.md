# SUB engine

One monophonic subtractive voice: four sources, Utility window, resonant low-pass, Drive, AMP envelope.

<!-- @generate flow sub -->

## Sources

| Source | Control | Notes |
| --- | --- | --- |
| Saw | Level | Band-limited |
| Pulse | Level, width | Width 5–95 % |
| Sub | Level, shape, register | Divided from the main oscillator |
| Noise | Level | |

- Each source has its own level. The four sources are summed at a fixed gain; the sum stays within ±1.
- Muted sources keep their phase and divider.

| Sub shape | Divider | Waveform |
| --- | --- | --- |
| 1 OCT (default) | ÷2 | 50 % pulse |
| 2 OCT | ÷4 | 50 % pulse |
| 2 OCT NARROW | ÷4 | 25 % pulse |
| SINE 1 OCT | ÷2 | Sine |
| SINE 2 OCT | ÷4 | Sine |

- A shape change crossfades over 32 frames.
- The pulse-type sub waveforms read the main oscillator's band-limited row.
- **Register** 16′, 8′, 4′, 2′ scales the oscillator frequency by ½, 1, 2 and 4. Default 8′.
- Pitch is limited to one fifth of the native rate.

## Controls

<!-- @generate fields sub -->

- PW is the pulse width. 50 % is a square.
- DIR is Direct sub. See [Direct sub](#direct-sub).
- Utility, Low-pass, FILTER, FILT ENV, DYNAMICS and OUTPUT work as described in [Signal chain](05-signal-chain.md#signal-chain).

## Articulation

| Setting | Behavior |
| --- | --- |
| Transition RETRIGGER | A new note starts Attack on the same voice |
| Transition LEGATO | A new note keeps the running gate and envelopes |
| Portamento OFF | Pitch jumps to the target |
| Portamento ON | Every connected pitch change glides |
| Portamento AUTO | Only LEGATO transitions glide |
| Portamento time | 0–5 s, default 0.1 s |
| Bend range | 0–24 semitones, default 2 |

- Only a triggered note restarts the envelopes. A connected note keeps them.
- With native ACID, a NOTE with the Slide flag glides with the portamento time. A connected NOTE without Slide jumps without restarting the envelopes. TIE continues the note. REST, Note Off and gate expiry release at the current level and hold the attained pitch.
- Accent adds Accent level to the VCA and Accent filter × FILTER envelope to the cutoff. Velocity is unchanged.

## Direct sub

- **DIR OFF** (default): the sub joins the other sources and passes through Utility, low-pass and Drive.
- **DIR ON**: the sub bypasses Utility, low-pass and Drive. It takes the AMP envelope, velocity gain and Accent gain, and joins after the VCA knee. The lane is linear.
- A toggle crossfades within one 32-frame block.

## SUB CC shortcuts

<!-- @generate cc sub -->

- CC shortcuts apply on the timbre's receive channel and only while the timbre runs this engine.
- Every field also has an NRPN address. See [NRPN](31-ref-midi.md#nrpn).

## Factory Programs

<!-- @generate factory_engine sub -->
