# Performance routing and note ownership

[Physical MIDI](../control/physical-midi-service-and-resource-contract.md) · [Sequencer runtime](performance-runtime-and-publication.md)

## 1. Musical authority

Owners: `DirectMidiInputOwner` ([header](../../../../firmware/application/direct_midi_owner.h)) for held input, sustain and controllers; `BlockHandoff` for admission and dispatch; `SequencerRuntime` for generated streams.

| Mode | Input interpretation | Generated sound |
| --- | --- | --- |
| OFF | Receive-channel notes select the direct mono note. | Direct MIDI owns the note stream. |
| LINEAR | Notes set the authored root's MIDI override. In stopped capture, Note Ons append cells. NOTE trigger interpretation is in the [runtime](performance-runtime-and-publication.md#linear-roots-and-note-trigger). | LINEAR cells per trigger. |
| EUCLIDEAN DIRECT | Notes set the optional MIDI root override. Held notes do not play directly. | One note per pulse at the playback root. |
| ACID | Physically held notes select the root for future pitch events. | Pattern events at the ACID root. |

- Direct audible transitions are produced only for OFF mode and for the capture owner (`BlockHandoff::plays_input`).
- Generated notes never enter held-input state. `DirectMidiInputOwner` receives physical events only.
- Triggers: LINEAR CLOCK, EUCLIDEAN and NOTE; ACID CLOCK and EUCLIDEAN (`SEQUENCER_TRIGGER`). A Euclidean driver consumes events of the selected LINEAR or ACID generator and emits no second stream.
- Receive channels are per timbre. A and B may share a channel; the owner does not reject sharing.

## 2. Admission and input precedence

Each physical event follows this order in `BlockHandoff::render`:

1. A source reset or disable retires that source's state before its new events apply (`reconcile_recovery`, `DirectMidiInputOwner::recover_port`, `retire_groups`).
2. The enabled-port filter (`MidiService::allows`) and the exact receive channel (`DirectMidiInputOwner::accept_for_timbre`) gate admission. Timbres in an engine-binding or Project fade skip the event (`DirectMidiInputOwner::accept`, `BlockHandoff::prepare_render`).
3. Held notes, sustain, controllers and pitch bend update in ingress order before mode callbacks (`accept_for_timbre`, `BlockHandoff::apply_input_event`).
4. Accepted Note Ons run in this order:
   1. Capture owner: `SequencerRuntime::append_note` when the timbre is armed.
   2. Selected mode interpreter: LINEAR NOTE trigger (`SequencerRuntime::note_on`), ACID root observation (`observe_acid_root`), and Latch root observation (`observe_root`).
   3. Only then, audible direct transitions coalesce per frame offset (`flush_note_ons`, `pending_note_ons`).

- Capture and NOTE-trigger callbacks observe every accepted Note On, including equal-sample repeats. A repeated key refreshes its held entry and remains a separate event (`accept_for_timbre`, `apply_input_event`).
- The held list holds 16 entries per timbre (`direct_held_note_capacity`), keyed by source port and raw key. A repeated key moves to the newest position. At capacity the oldest entry is evicted and the new key is accepted (`remove_note`).
- Selection is the newest held entry, including entries retained by sustain. When it leaves, selection falls back to the next newest. With no entries left, the direct note releases (`selection`, `apply_transition`).
- A Note Off matches the captured port and raw key, even after the pitch shape changes. Unmatched and already released Note Offs are ignored (`find_note`, `accept_for_timbre`).
- Losing or resetting a port removes only that port's entries, sustain state, controllers, pitch bend and pending work. Its root provenance is cleared by `BlockHandoff::retire_midi_groups`. Phrase and Pattern data are untouched.

## 3. Roots, sustain and capture

| Mode and trigger | Root |
| --- | --- |
| LINEAR CLOCK or EUCLIDEAN; EUCLIDEAN DIRECT | MIDI override (Latch value or newest held key), else the authored playback root (`root_override`, `playback_root`). |
| LINEAR NOTE | Session root from the first eligible Note On, else the playback root ([runtime](performance-runtime-and-publication.md#linear-roots-and-note-trigger)). |
| ACID | Newest physically held key, then last physical root, then authored root (`acid_playback_root`). |

- Roots, overrides, Latch values and session roots are raw keys. The timbre pitch shape applies once when a generated pitch resolves (`SharedPitchService::resolve`).
- Latch (`LINEAR_LATCH`, default OFF) keeps the last override and its port. Latch OFF clears it. Retiring its port clears it and observes the newest surviving key (`observe_root`, `retire_root`, `publish_setting`).
- A root change affects future pitch events only. Sounding articulations keep their pitch.
- While a timbre captures, MIDI root overrides are ignored and the record root is not writable (`root_override`, `write_setting`).
- CC64 is tracked per port, DIN and USB (`sustain_down[port]`). Outside ACID, effective sustain is the OR of both ports (`effective_sustain`). Under sustain, a Note Off clears physical-down state and keeps the entry. Pedal up removes those entries and recomputes selection (`compact_notes`).
- ACID root selection uses physically held entries only, so CC64 never changes it (`physical_selection`).
- Capture arms only when stopped. Accepted Note Ons on the receive channel append NOTE cells and audition through the timbre's mono path. Durations and releases append nothing. REST and TIE actions append one cell. Mode exit is refused until capture resolves through FINISH or CANCEL (`SequencerRuntime::capture_action`, `write_setting`).

## Lifecycle and release

| Event | Behaviour (owner) |
| --- | --- |
| Receive-channel change | Clears the timbre's held notes, pedal state, controllers, pitch bend and roots. Advances the route generation (`DirectMidiInputOwner::set_receive_channel`, `BlockHandoff::set_receive_channel`). |
| CC123 All Notes Off | Releases the sending port's entries on the receive channel, matching Note Off behaviour. Under sustain the entries stay until pedal up. ACID root selection ignores sustain (`accept_for_timbre`, `compact_notes`). |
| CC120 All Sound Off | Removes the sending port's entries regardless of sustain. Clears that port's root provenance (`retire_root`, `retire_note_root`, `retire_acid_root`). Silences a non-generated voice from that port, promptly (`silence_captured_member`). Other input is unaffected. |
| Port reset or disable | Retires that port's entries, sustain, controllers, pitch bend and root provenance (`retire_midi_groups`, `retire_port`). |
| Local panic | Stops transport. Clears held keys, pedals, MIDI roots, library queues, ACID transactions and generated ownership. Silences all synthesis members (`BlockHandoff::panic`). |

- An admitted generated event keeps its captured timbre, source generation, pitch, velocity, continuation and deadline (`admit_note`, `apply_step_action`).
- Each release matches its captured articulation owner. A stale action or release cannot change its successor (`release_captured`, `same_handle`).
- Transport, mode and session lifecycle: [runtime](performance-runtime-and-publication.md#modes-and-triggers). Articulation identity and release ordering: [engine lifecycle](../engines/engine-voice-lifecycle.md).

Host targets: `direct_midi_owner` (`tests/host/direct_midi_owner.cpp`), `block_handoff` (`tests/host/block_handoff/midi.cpp`, `performance.cpp`), `acid_interpreter` (`tests/host/acid_interpreter.cpp`) and `acid_runtime_*` (`tests/host/acid_runtime.cpp`). Targets are registered in `cmake/SlateHostTests.cmake`.
