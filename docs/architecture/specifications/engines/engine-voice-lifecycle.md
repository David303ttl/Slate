# Engine and articulation lifecycle

Owner: `BasicSynthesisKernel` in [`synthesis_kernel.h`](../../../../firmware/core/synthesis_kernel.h) and its `*_impl.h` files. Engine hooks: `ArticulatedEngine` in [`articulated_engine.h`](../../../../firmware/engines/articulated_engine.h).

## Mono member admission

| Rule | Owner |
| --- | --- |
| Two timbres, each with one bound engine, one member and its DSP history. Both render in the same block. | `BasicSynthesisKernel` timbre and slot arrays |
| A member sounds one articulation at a time, including its release. A compatible retrigger, legato or release re-entry reuses it. | `admit_note` keeps `slot.occupied` |
| Engines marked `single_instance` in `parameters.json` cannot occupy both timbres. Wavetable and FM are marked, so they cannot pair with each other or with themselves. | `compatible_engine_pair` (`synthesis_kernel.h`), `EngineMetadata::single_instance` |
| SUB, Acid and Kick leave the flag false and pair with every engine, including themselves. | `capabilities` in `sub_engine.h`, `acid_engine.h`, `kick_engine.h` |
| An incompatible selection or recall is refused before publication. The storage status is `WT/FM IN USE`. | `request_binding`, `FatStatus::engine_pair` (`storage_status.h`) |
| Actions for a stale engine generation or handle are refused. | `validate_handle`, `stale_engine_generation` |

- Kick admission per pairing: [Kick pairing qualification](kick-engine.md#pairing-qualification).

## Engine boundary

- A closed registry entry carries `capabilities`, `resources`, `parameter_layout` and `operations`. `valid_engine_resources` checks the byte sizes and alignment (`synthesis_kernel.h`).
- Operations run per nominal block (`prepare_block`), per action (`apply_note_action`) and per span (`render_voice_block`).
- Voice state (Utility, low-pass) belongs to the sounding member (`ArticulatedVoice`). Envelopes and modulation belong to the timbre (`ArticulatedTimbreBase`).
- Storage is bounded: `EngineResources` declares the voice, timbre, staged and scratch sizes. Kernel storage is in CCM (`SLATE_CPU_DATA`).

## Articulation actions

| Action | Kernel and engine behavior |
| --- | --- |
| Fresh note | `initialize_voice` when no member is retained, then `apply_note_action` with the trigger kind (`admit_note`). |
| Retrigger | The member is retained. The kernel crossfades from the last output over `voice_handoff_frames` (32) unless the engine sets `continuous_retrigger` (`admit_note`). |
| Force retrigger | `force_retrigger` (`EngineActionFlags` bit 4) selects a trigger over legato (`anticipated_action`). |
| Legato | Gate open, `pitch.legato` set and no `force_retrigger`. Pitch glides with the engine's portamento control (`portamento_parameter`). |
| Connected NOTE | With an open gate, a NOTE carrying `gate_continuous` (bit 2) or `slide` (bit 1) is connected. The `slide` flag selects the slide kind, otherwise `connected_note`. Without an open gate it is a trigger (`anticipated_action`). |
| TIE | `EnvelopeActionKind::tie`. Keeps the live articulation. Does not change pitch or the Accent latch (`apply_admitted_action`, `apply_to_handle`). |
| REST | Release kind. Clears gate authority (`held`) and schedules the ordinary release (`apply_admitted_action`). |
| NOTE (native ACID) | Carries the resolved pitch, nominal velocity `nominal_step_velocity` (100), an explicit Accent flag and the outgoing Slide (`engine_controls.h`). |
| Release | Closes the captured articulation's gate and runs its release. The AMP release is skipped while `sustains_amplifier` is true (Kick: while its source sounds, see [Kick](kick-engine.md#mono-articulation)). |
| Reset or rebind | Fences old actions, starts a 64-frame binding fade (`binding_fade_frames`), retires the old member and publishes one binding. A preparation failure cancels the request and keeps the prior binding (`cancel_binding_request`). |

- External actions apply at the sample selected by the [physical MIDI contract](../control/physical-midi-service-and-resource-contract.md#input-delivery-and-recovery) (`TimedEngineNoteAction.frame_offset`).

### Accent latch

- Note On and sequenced NOTE set the timbre's Accent latch from the `accent` flag before admission (`admit_note`). A sequenced NOTE on a live member also sets it (`apply_to_handle`).
- REST, TIE and Note Off leave the latch unchanged.
- `reset_voice`, `silence_members` and `silence_captured_member` clear it.
- Accent creates no note, gate or release hold. Note admission accepts only Note On and NOTE (`admit_note`).
- Accent sources, amount and gain: [modulation contract](../runtime/modulation-contract.md#accent).

## Generation-safe physical voice handle

- `PhysicalVoiceHandle` fields: `slot_incarnation`, `engine_generation`, `slot_index`, `timbre_id`, `engine_id`, `reserved` (`synthesis_kernel.h`, size fixed by `physical_voice_handle_bytes`).
- `validate_handle` requires: `reserved` 0; `slot_index` and `timbre_id` equal to the timbre; nonzero incarnation and generation; generation equal to the timbre's; engine equal to the binding; incarnation equal to the slot's.
- A compatible note renewal sets `incarnation = slot.incarnation + 1` and keeps the member (`admit_note`).
- Incarnation at `UINT64_MAX` quarantines the slot (`admit_note`). Generation at `UINT32_MAX` rebases in the unbound step of `publish_binding`.
- Captured note ownership: [routing contract](../runtime/performance-routing-and-note-ownership.md).

## Publication and verification

### Binding changes

- Engine selection stages the destination's generated controls (`stage_replacement`, `stage_binding_successor`).
- `prepare_binding_transition` initializes and prepares the candidate before any fade.
- `start_binding_fade` fades an occupied member to silence over 64 frames. `finish_binding_transition` then retires it and `publish_binding` publishes the candidate. Publication resets the solo layer to off.
- Selecting the active engine returns `applied` with no change (`request_binding`).
- SUB source ramps settle at each nominal boundary (`SubArticulation::begin_block`).

### Grouped recall

- `stage_replacement` stages each targeted timbre without publishing it.
- `start_replacements` is the commit decision. It checks the resulting engine pair and that each candidate is prepared and no transition is active. It then starts the fades on the targeted timbres.
- `finish_replacements` returns `binding_transition_active` until every targeted fade completes. It then retires all targeted members and publishes the group at one boundary.
- A retirement fault after commit quarantines the targeted bindings, discards the replacements and returns `quarantined`.
- `discard_replacements` cancels every staged target. The prior group stays active.

### Verification

Host targets (`tools/slate.py test --target <name>`):

| Target | Tests |
| --- | --- |
| `synthesis_kernel` | `test_monophonic_retrigger`, `test_binding_fade`, `test_prepare_failure_during_transition`, `test_rejected_successor`, `test_quarantined_transition`, `test_failed_teardown`, `test_slot_incarnation_exhaustion`, `test_binding_generation_exhaustion`, `test_consumed_note_accent`, `test_native_acid_note_requires_nominal_velocity` |
| `control_publication` | `prepared_replacements_are_invisible_until_group_publication`, `stage_rejections_preserve_both_slots`, `stale_and_incompatible_pending_records`, `boundary_rejection_and_independent_timbres`, `kick_note_lifecycle` |
| `application_runtime` | `recall_refuses_a_second_bank_engine`, `recall_waits_for_the_retiring_pair` (`banks.cpp`), `kick_solo_recall` (`sequencers.cpp`) |

R5: measure the complete path with both timbres and every supported engine and mode under the [resource envelope](../platform/f405-resource-envelope.md#r5-musical-qualification).
