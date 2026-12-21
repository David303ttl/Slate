# Parameter descriptor and value contract

## Canonical authored source

- Authored definition: [`definitions/parameters/parameters.json`](../../../../definitions/parameters/parameters.json). Identity ledger: [`identities.json`](../../../../definitions/parameters/identities.json). NRPN layout: [`nrpn_layout.json`](../../../../definitions/parameters/nrpn_layout.json).
- Generator: `python tools/slate.py generate` (`tools/slate_tools/generation/parameters.py`, `parameter_validation.py`, `parameter_rendering.py`). Only this command writes generated parameter artifacts.
- Generated outputs: `firmware/generated/parameters/` (`parameters.h`, `parameters.cpp`, `engine_metadata.h`, `midi_map.json`, `preset_bindings.h`, `preset_limits.json`).
- Freshness: `tools/slate_tools/common/generated_artifacts.py` rejects missing, stale or extra outputs.
- Consumers (panel, preset codec, MIDI, DSP preparation, editor) use the generated artifacts only. No parallel catalogs.
- Bank selectors: generated global numbers `0..255` (`max_banks` 256 in `definitions/wavetables/format.json`). Wavetable selectors expose full-range direct CC through the ordered pairs in [Wavetable selection](../control/midi-control-and-sysex-protocol.md#wavetable-selection). FM bank selectors use NRPN only. [Shared bank contract](../control/preset-state-and-recovery.md#shared-usb-banks).

## Values and identities

- Semantic lowercase identities for parameters; semantic tokens for persisted enum choices (`enum_token` codec). Generated integer ordinals are private.
- Native values keep declared units and types. Display rounding and encoder steps affect presentation only; base values keep the native representation.
- One validation path for all edit and recall sources.
- Bank selectors declare `bank_kinds` (`morph`, `single`). A dependent field declares `bank_parameter` on the same engine and owner, and `bank_kind`. Generated links feed firmware, the controller map and the editor. FRM (`single`) domain: 1–32 (`max_frames` in the wavetable format). See [runtime lookup](../engines/wavetable-flash-profile.md#runtime-lookup).
- `accent.level` (CC 89, 0 to +12 dB, default +1.9 dB) and `accent.filter` (CC 107, 0–1, default 0.50) are timbre-owned on every engine ([Accent](modulation-contract.md#accent)).
- `output.timbre_level`: timbre-owned, −60…+12 dB, default 0 dB; Kick default +5.5 dB. Sound persistence.
- `output.timbre_mute`: performance-owned Boolean, default off, Project persistence. Public NRPN binding.
- `output.mode`: global-owned MIX/SPLIT choice, default MIX, System Config persistence. No public NRPN binding.
- `system.usb_audio`: global-owned Boolean, default OFF, System Config persistence; no panel field, NRPN or public scalar binding. Reads and writes the live USB Audio mode.
- Dense runtime indices, generated offsets, UI order and enum ordinals are private. The [preset contract](../control/preset-state-and-recovery.md) owns the stored format.
- Generic modulation publishes only generated eligible destinations. Ownership of cadence and composition: [modulation contract](modulation-contract.md).
- Route and sequencer step families expand to ordinary timbre sound values with distinct generated parameter, NRPN and persistence identities (`parameter_families`, at most 32 fields per family).
- Sequencer domains (regular whole-note divisions: 23; LINEAR gate, root and step domains; Euclidean fields; native ACID slot fields) and the per-timbre [pitch shape](../engines/shared-pitch.md#pitch-shape) are generated. The scale catalog comes from [`definitions/dsp/scales.json`](../../../../definitions/dsp/scales.json). Interpretation and publication: [performance runtime](performance-runtime-and-publication.md).

## Control-to-DSP translation boundary

- Foreground owns edits and staging. Parameter edits: `SynthesisRuntime::set_parameter` → `ControlPublication::stage_parameter`. Engine changes: `SynthesisRuntime::stage_engine` → `stage_binding_successor`. Both live in `firmware/application/synthesis_runtime.cpp` and `firmware/core/synthesis_kernel.cpp`. Descriptors are resolved and full candidates validated before adoption.
- `ControlPublication` keeps two snapshot slots per timbre (`slots_[timbre][2]`, `active_index_`). The candidate is published by swapping the active slot at a nominal block boundary. `active_for_block` gives the audio consumer one immutable snapshot for the block; an event split does not republish controls.
- `SynthesisRuntime::stage_engine` returns `incompatible_pending` while the timbre holds a pending candidate. A binding transition returns `binding_successor_pending` there and in `set_parameter`.
- `prepare_diagnostic_utility` and `diagnostic_parameter` reject writes while a candidate is pending (`busy` or false).
- MIDI sound edits resolve against active controls (`ApplicationRuntime::apply_midi_edit`, `synthesis_.active_controls`). Edits with a stale binding, capture, route or receive generation are retired without staging.
- MORPH amount latches latest-wins in `PresetMorph::set_target`. The morph store lives in SRAM2 (`MorphStore`, `morph_store_storage`, at most `morph_store_max_bytes` = 9,216 bytes).
- `PresetMorph::step_timbre` slices: plan construction, `morph_plan_parameters_per_slice` (32) layout entries each; base blend (`blend_morph_base`); editor-scale entries, `morph_blend_scales_per_slice` (12) each, with the Utility pair after the last; then one control-preparation step each: modulation compile, `PreparationPart` head, sources, common and engine (`ControlPublication::stage_morph`).
- Candidates are derived from the edited-field set and dirty sections (`ParameterDelta`, `dirty_sections`). Unchanged prepared sections are reused.
- Filter and oscillator coefficients, phase increments and linear gains are prepared data, not stored values. Engine-local cadence: [engine contracts](../engines/engine-voice-lifecycle.md).
- A destructive engine change follows the [engine lifecycle](../engines/engine-voice-lifecycle.md). Stale work cannot apply values to another engine binding.
- Rejected, incomplete or no-op edits (`ControlStageStatus::unchanged`, `incompatible_pending`) keep the active controls.

## Authored schema and generated interface

- Validator (`tools/slate_tools/generation/parameter_validation.py`) rejects unknown or missing fields, duplicate JSON keys (`common/files.py`), unsupported vocabulary and non-finite numbers.
- `schema_version` is the literal `1` (`SCHEMA_VERSION`). Schema changes update the definition, validator, generator, consumers and fixtures together.
- Authored names and enum tokens may not collide with generated API symbols.

### Record fields

| Field | Vocabulary and constraints |
| --- | --- |
| `name`, `namespace`, `owner`, `engines` | Dotted lowercase identity. Owners: `timbre`, `system`, `performance`, `global`. Timbre applicability: non-empty subset of `acid`, `sub`, `wavetable`, `fm`, `kick` (`ENGINE_NAMES`). `system`, `performance` and `global` have no engine applicability. |
| `type`, `native` | `continuous` float32; `discrete`, `enum`, `bool` int32. Native `unit`, `min`, `max`, `step`. Zero step means continuous. Nonzero step has at most 2^23 intervals (`FLOAT32_MAX_NATIVE_GRID_INTERVALS`), reaches the maximum and is no finer than float32 spacing at either endpoint. |
| `choices` | Enums: unique semantic `name` and `label`; generated integer ordinals; optional LCD `compact_label`. |
| `operation` | `value` (default) or `engine_selection`. Engine selection keeps its descriptor and UI and MIDI bindings but is excluded from sound-value layouts. |
| `defaults` | Timbre: sound contexts (`acid.initial`, `sub.neutral`, `wavetable.neutral`, `fm.neutral`, `kick.neutral`). System and Performance: `a`, `b`. Global: `startup`. Generated default constants and `default_count` bound the default API. Bool and discrete defaults are integer tokens. Continuous defaults satisfy native bounds after float32 quantization. |
| `law` | `kind`: `linear`, `log` (positive output), `table` (strictly increasing `[native, physical]` points, exact endpoints, at most 1,024 points), `decibels` (amplitude endpoints from `10^(dB/20)`). `unit`, `inverse`, `physical_min`, `physical_max`. |
| `display` | `label`, `kind` (`number`, `choice`, `time`), `decimals`; optional `compact_label`, `projection` (`physical` default, `native`, `percent`), `sign` (`negative` default, `always`), `panel_format` (`standard`, `omit_unit`, `frequency`, `fraction`, `two_digits`). |
| `editor` | Uniform native `step` and `fine_step` with aligned endpoints and at most 65,535 positions; or a nonuniform `law.editor_scale` (at most 16 scales). |
| `update` | `block_value` or `block_ramp`. |
| `availability` | `always` (default) or `executable` (enum only). Executable availability requires a successful capability callback. |
| `ui`, `panel`, `observed` | Page and encoder slot (slots 1–4), visibility, applicability. Each field has one home reference; declared mirrors are marked. Observed values are read-only and volatile. |
| `midi` | `nrpn`, ordinary `cc`, ordered `cc_pair`. Reserved or ambiguous routes are rejected. Projections: `native_range`, `editor_scale`, `switch`. NRPN bindings use the [wire value projection](../control/midi-control-and-sysex-protocol.md#value-projection). |
| `modulation` | `source`, `destination`. Destinations: `domain` `unipolar` or `bipolar`; `linear` law; `depth_min`/`depth_max` within `[-1, 1]`; optional route `label`. Route labels are unique. |
| `persistence` | `enabled`, `codec` (`float32`, `int32`, `enum_token`, `asset_ref`, `none`), `scope` (`timbre_sound`, `system_config`, `project`). Enabled fields require a 16-bit persistence identity. Codec follows type: `float32` for continuous, `int32` for discrete, `enum_token` for enums. |
| `morph` | Required on every timbre-owned value: `native` (linear float32), `editor_scale` (linear in editor index space), or `snap` (switch with `0.51`/`0.49` hysteresis; `morph_snap_rise_threshold`, `morph_snap_fall_threshold`). |
| `randomize` | Optional on timbre values ([randomizer metadata](#randomizer-metadata)): `exclude: true` alone, or any of `min`/`max` (MUT and FULL range in native units, numeric types, inside `native`) and `audible: true` (normalized `0..1` continuous level). |

- Unit vocabulary: `choice`, `boolean`, `normalized`, `bipolar`, `seconds`, `hertz`, `decibels`, `percent`, `count`, `semitones`, `ratio`, `beats_per_minute`.
- Bounds are finite and representable in float32.

### Catalog maxima

Enforced by the validator (`parameter_validation.py`):

| Limit | Value |
| --- | --- |
| Parameters | 1,024 |
| Engines | 8 |
| Sound contexts | 32 |
| Choices per enum | 256 |
| Table points | 1,024 |
| Pages | 128 |
| UI bindings per parameter | 32 |
| Editor scales | 16 |
| Editor positions | 65,535 |
| Family fields | 32 |

These are generation limits, not a measured F405 resource budget.

### Pages

- Root `pages` records: `name`, `section`, `order`, `label`, `owner`, `engines`, `action`; optional `randomize` (group override), `graph_view` (`amp`, `filter`, `mod1`, `mod2`, `kick_body`, `kick_punch`, `kick_sweep`; one page each; an envelope graph page holds exactly its role's fields, a kick graph page is Kick-only) and `parameter_owners`.
- Timbre page labels: at most 8 printable ASCII cells. System and global labels: at most 16. Generation limits each engine and section to 99 numbered pages.

### Randomizer metadata

Owner: `tools/slate_tools/generation/randomize_metadata.py`; consumer: `ProgramRandomizer` (`program_randomizer.cpp`).

- Root `randomize`: `audible_floor` (normalized, `0 < floor < 1`; 0.2) and `route_count_max` (1 to the route count; 3).
- A timbre value is written when it has a group and none of `randomize.exclude`, `fixed_value`, `bank_parameter` or the `asset_ref` codec applies.
- Groups `osc`, `filter`, `env`, `mod`, `perf` come from the pages that edit the field (`parameter_page_names`: UI bindings, else family page, else dynamic page). Page section maps `sound`→`osc`, `env`→`env`, `mod`→`mod`, `perf`→`perf`; a page `randomize` field overrides its section group. A field on several pages belongs to each group.
- Generated: `SLATE_RANDOMIZE_GROUP_*` bits, `SLATE_RANDOMIZE_AUDIBLE_FLOOR`, `SLATE_RANDOMIZE_ROUTE_COUNT_MAX`, and `slate_parameter_randomize_entries[SLATE_PARAMETER_COUNT]` (`minimum`, `maximum`, `groups`, `audible`) in catalog order.

### Generated C and C++ interface

`firmware/generated/parameters/parameters.h` and `parameters.cpp`:

- `slate_parameters[SLATE_PARAMETER_COUNT]`: immutable descriptors; shared descriptor indices; dense engine-local indices; context and choice constants.
- `slate_parameter_value`: union `{ float continuous; int32_t discrete; }` tagged by descriptor.
- Immutable sound layout tables hold timbre-owned value descriptors. Engine selection stays in the catalog only. `ControlSnapshot::values[SLATE_ENGINE_PARAMETER_MAX_COUNT]` is sized by the generated maximum.
- `slate_engine_parameter_layout`: per engine, `default_bits` (engine-context defaults as value words) and `continuous_words` (one bit per continuous field). `generated_defaults` and `generated_default` (`production_engines.cpp`) read only these: fill is one copy; the dirty check compares words, and continuous fields fall back to float equality (−0 equals +0).
- C ABI (`extern "C"`, `parameters.cpp`): `slate_parameter_validate`, `slate_parameter_default`, `slate_parameter_quantize`, `slate_parameter_to_physical`, `slate_parameter_from_physical`, `slate_parameter_to_composition`, `slate_parameter_to_wire`, `slate_parameter_from_wire`, `slate_parameter_cc_binding`, `slate_parameter_nrpn_binding`, `slate_parameter_nrpn_value`, `slate_parameter_editor_index`, `slate_parameter_editor_value`, `slate_parameter_editor_last`, `slate_parameter_editor_step`, `slate_parameter_page_binding`.
- Foreground and block preparation only. No per-sample interpretation, allocation, mutable globals or dynamic initialization.

### Value conversion

- Clamp finite out-of-range input to native bounds; quantize relative to native minimum with half ties toward the higher native value. Non-finite input fails without modifying outputs (`slate_parameter_quantize`).
- Linear, log and table laws are monotonic with exact endpoints. Inverses clamp and quantize, or fail when `inverse` is false.
- Log descriptors carry the binary32 `log2` of the physical minimum and the binary32 span of the rounded endpoint logarithms. Generation rejects a nonpositive or nonfinite span.
- `filter_frequency_law` (log, 20–18,900 Hz, `inverse` true) is the shared filter frequency law for Utility Base, Utility Width and the low-pass cutoff. [Utility contract](signal-path.md#utility-filter).
- Display rounds half away from zero and leaves base values intact. Hertz rounds to the nearest integer. The LCD uses kilohertz from `PANEL_KILOHERTZ_THRESHOLD_HZ` (10,000 Hz), rounded to `PANEL_KILOHERTZ_TENTH_HZ` (100 Hz).
- Uniform editor indices select the closest detent, with ties toward the higher value. Coarse and fine selection change only the grid. Zero detents preserve a valid native value.
- Composition uses the authored linear native↔unipolar/bipolar map.

## Identity ledger

`definitions/parameters/identities.json` is an event ledger:

- `schema_version`: `1`. `events`: `{action: allocate | retire, space, name, span?}`.
- Spaces: `persistence` (16-bit identities, `PERSISTENCE_ID_BITS`), `public` (USB-only scalar band).
- Allocation counters only increase. An allocate event rejects a name already in the ledger. Retire keeps the number reserved.
- Changing an identity requires atomic updates of producers, consumers, fixtures and documents.

## NRPN layout

`definitions/parameters/nrpn_layout.json` is the sole owner of NRPN addresses (`nrpn_allocations`, `parameter_validation.py`):

- `schema_version`: `1`. `blocks`: `{label, msb, fields, repeat?}`.
- A block starts at `msb × 128`. Fields take consecutive addresses in listed order: LSB is the field position. An indexed field reserves its generated index-domain span (`nrpn_index_domains`).
- Field patterns expand `{a,b}` lists and `{01..08}` ranges, leftmost slowest.
- `repeat` (`token`, `values`) instantiates the block once per value at consecutive MSBs, replacing the token in every field.
- A block holds at most 128 addresses unless it has one field. A block reserves whole MSBs.
- Generation rejects an unknown or non-NRPN field, a field placed twice, an NRPN parameter left unplaced, overlapping blocks and an address reaching `16383` (`NRPN_NULL_SELECTION_ADDRESS`).
- Adding a field: append it to its block, or add a block at a free MSB. Reordering is an address change and follows the clean-cutover rule.
- The block map and field tables are generated into the user [MIDI reference](../../../user/31-ref-midi.md#nrpn) and the [engine controller reference](../../../generated/parameters/engine_midi.md). No document, test or tool copies an address.

## Persistence and MIDI projection

- Each persistence-enabled descriptor used by a supported record scope and engine has a field binding (`preset_bindings.h`). Program, embedded Project sounds and factory banks use the same field codecs.
- Public parameter editor view: derived from the validated required MIDI set and existing NRPN allocations (`midi_map.json`).
- Generation rejects a missing field, overlapping address span, duplicate CC route, ambiguous CC for a receiving engine, incompatible target scope or missing codec.

## Verification

- `tools/slate.py generate`, then `tools/slate.py check` (generated freshness).
- `tools/slate.py test` runs `parameter_tests` (malformed schema rejection, identity stability, projections, C11/C++17 interface checks against generated artifacts).
- ARM outputs for affected layouts: [R5 build and audit gates](../tooling/development-tooling-boundary.md). Host and link results do not establish R5 execution cost.
