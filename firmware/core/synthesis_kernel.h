/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SYNTHESIS_KERNEL_H
#define SLATE_SYNTHESIS_KERNEL_H

#include "memory_placement.h"
#include <cstddef>
#include <cstdint>
#include <array>
#include <cmath>
#include <type_traits>
#include "engine_controls.h"
#include "modulation_program.h"
#include "control_preparation.h"
#include "engine_banks.h"
#include "audio_cadence.h"
#include "output_continuity.h"
#include "instrument_limits.h"

namespace slate {
constexpr uint8_t timbre_count = voice_allocation_timbre_count;
constexpr uint8_t monophonic_member_count = 1;
constexpr uint8_t control_snapshot_slot_count = 2;
constexpr uint8_t maximum_engine_state_alignment_bytes = 16;
constexpr size_t physical_voice_handle_bytes = 16;

struct PhysicalVoiceHandle {
    uint64_t slot_incarnation;
    uint32_t engine_generation;
    uint8_t slot_index;
    uint8_t timbre_id;
    EngineId engine_id;
    uint8_t reserved;
};
static_assert(sizeof(PhysicalVoiceHandle) == physical_voice_handle_bytes, "physical voice handle ABI");
static_assert(std::is_trivially_copyable<PhysicalVoiceHandle>::value &&
              std::is_standard_layout<PhysicalVoiceHandle>::value, "physical voice handle value type");
static_assert(alignof(PhysicalVoiceHandle) <= maximum_engine_state_alignment_bytes, "handle alignment");

enum class CoreStatus : uint8_t {
    applied, engine_unavailable, invalid_timbre, invalid_action,
    invalid_physical_voice_handle, stale_physical_voice_handle, stale_engine_generation,
    incompatible_engine_voice_state, engine_initialization_failed, forced_cleanup, quarantined,
    binding_transition_not_pending, binding_transition_active, generation_actions_not_drained,
    binding_controls_not_staged,
    staging_continues
};
struct CoreResult {
    CoreStatus status;
    PhysicalVoiceHandle handle;
    /* Previous handle invalidated by admission/revoice, including failed cleanup. */
    PhysicalVoiceHandle retired_handle{};
    EngineOpStatus engine_status = EngineOpStatus::applied;
};
struct EngineResources {
    size_t voice_state_bytes;
    size_t timbre_state_bytes;
    size_t staged_state_bytes;
    size_t scratch_bytes;
    uint8_t state_alignment_bytes;
    uint8_t scratch_alignment_bytes;
};
struct EngineCapabilities {
    bool note_on;
    bool note_off;
    bool continuous_retrigger = false;
    uint8_t solo_layer_count = 0;
};
struct EngineRuntimeOps {
    /* Initialize constructs state in raw storage and cleans its own partial state on failure.
       Reset is called only after successful initialization. */
    EngineOpStatus (*initialize_timbre)(void* state, const PreparedControls& controls, void* scratch);
    EngineOpStatus (*reset_timbre)(void* state, void* scratch);
    EngineOpStatus (*initialize_voice)(void* voice, void* timbre,
                                       const VoiceInitializationContext& identity,
                                       const EngineBlockContext& block, void* scratch);
    EngineOpStatus (*reset_voice)(void* voice, void* timbre, void* scratch);
    void (*set_accent_latch)(void* timbre, bool accented);
    /* Apply synchronously before the boundary's sample; do not enqueue the offset. */
    EngineOpStatus (*apply_note_action)(void* voice, void* timbre, const EngineNoteAction& action,
                                        const EngineBlockContext& block, void* scratch);
    /* Prepare all destinations transactionally. Rejection retains every active
       value, prepared-reader reference and DSP history. */
    EngineOpStatus (*prepare_block)(void* timbre, const PreparedControls& controls, uint16_t frames,
                                     void* scratch);
    const float* (*render_voice_block)(void* voice, void* timbre, uint16_t frames,
                                       const EngineBlockContext& block, void* scratch);
    VoiceLifecycle (*query_voice_lifecycle)(const void* voice);
    EngineControlPreparation prepare_controls;
    bool (*bank_transition_active)(const void*, uint8_t slot) = nullptr;
    float (*modulation_level)(const void*) = nullptr;
    void (*advance_idle_modulation)(void*, const EngineBlockContext&, uint16_t frames) = nullptr;
    void (*settle_controls)(PreparedSoundControls&) = nullptr;
};
struct EngineRegistryEntry {
    EngineId id;
    EngineCapabilities capabilities;
    EngineResources resources;
    const slate_engine_parameter_layout* parameter_layout;
    const EngineRuntimeOps* operations;
    const EngineBankFields* banks;
};

/* Whether a Performance admits engine a on one timbre and engine b on the other: at most one timbre binds a
 * single-instance engine. An unbound or unknown engine restricts nothing. */
template<class Registry> bool compatible_engine_pair(EngineId a, EngineId b) {
    const auto* first = Registry::find(a);
    const auto* second = Registry::find(b);
    return first == nullptr || second == nullptr ||
        !(engine_metadata_for(a)->single_instance && engine_metadata_for(b)->single_instance);
}

constexpr bool valid_engine_resources(const EngineRegistryEntry& engine) {
    const auto& resources = engine.resources;
    return resources.voice_state_bytes != 0 && resources.timbre_state_bytes != 0 &&
        resources.staged_state_bytes == resources.timbre_state_bytes &&
        resources.state_alignment_bytes != 0 &&
        resources.state_alignment_bytes <= maximum_engine_state_alignment_bytes &&
        (resources.state_alignment_bytes & (resources.state_alignment_bytes - 1)) == 0 &&
        resources.scratch_alignment_bytes != 0 &&
        resources.scratch_alignment_bytes <= maximum_engine_state_alignment_bytes &&
        (resources.scratch_alignment_bytes & (resources.scratch_alignment_bytes - 1)) == 0;
}

enum class ControlStageStatus : uint8_t {
    staged, unchanged, invalid_timbre, invalid_layout, invalid_value,
    incompatible_pending, generation_exhausted, binding_successor_pending,
    binding_transition_not_pending, engine_unavailable, resource_limit, preparation_failed,
    confirmation_required, bank_busy,
    bank_unresolved,
    prepare_pending
};
struct ControlSnapshot {
    ModulationProgram modulation;
    uint64_t generation;
    uint64_t modulation_generation;
    bool binding_successor;
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT];
    PreparedSoundControls prepared;
    PreparedControls view(float bend = normalized_pitch_bend_center,
                          EngineBlockContext block = {}) const {
        const uint16_t value_count = modulation.layout == nullptr ? 0 : modulation.layout->count;
        PreparedControls view{generation, values, value_count, &modulation, bend, &prepared, block};
        view.modulation_generation = modulation_generation;
        return view;
    }
    bool compatible_with(EngineId engine, const slate_engine_parameter_layout* expected) const {
        return modulation.layout == expected && view().compatible_with(engine) &&
            prepared.envelopes.generation == generation &&
            std::isfinite(prepared.timbre_level.amplitude) && prepared.timbre_level.amplitude > 0 &&
            prepared.engine_generation == generation;
    }
};
class ControlPublication {
public:
#if defined(SLATE_TIMING)
    static constexpr size_t snapshot_workspace_bytes() { return sizeof(slots_); }
#endif
    constexpr ControlPublication() : slots_{}, active_index_{}, pending_{} {}
    void initialize();
    // `banks` supplies every resident bank the values reference. Without it an edit keeps the banks it does not
    // change, and a binding successor may reference none.
    ControlStageStatus stage(uint8_t timbre_id, const EngineRegistryEntry& engine,
                             const slate_parameter_value* values, uint16_t count,
                             const UtilityFilterPrepared* preprepared_utility = nullptr,
                             const PreparedGain* preprepared_level = nullptr,
                             uint8_t bank_transition_mask = 0, const WavetableSet* banks = nullptr);
    ControlStageStatus stage_morph(uint8_t timbre_id, const EngineRegistryEntry& engine,
                                   const slate_parameter_value* values, uint16_t count,
                                   const SectionMask& sections,
                                   const UtilityFilterPrepared* preprepared_utility = nullptr,
                                   uint8_t bank_transition_mask = 0, const WavetableSet* banks = nullptr,
                                   bool defer_prepare = true);
    ControlStageStatus stage_parameter(uint8_t timbre_id, const EngineRegistryEntry& engine,
                                       uint32_t parameter, slate_parameter_value value,
                                       const UtilityFilterPrepared* preprepared_utility = nullptr,
                                       const PreparedGain* preprepared_level = nullptr,
                                       uint8_t bank_transition_mask = 0, const WavetableSet* banks = nullptr);
    const ControlSnapshot* active(uint8_t timbre_id) const;
    const ControlSnapshot* pending(uint8_t timbre_id) const;
    void set_morph_span(uint8_t timbre_id, const MorphSpan* span) {
        if (timbre_id < timbre_count) morph_spans_[timbre_id] = span;
    }
    bool bank_only_pending() const {
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
            if (pending_[timbre] && bank_only_[timbre] && !bank_deferred_[timbre]) return true;
        return false;
    }
private:
    template<class Registry> friend class BasicSynthesisKernel;
    template<class Registry> const ControlSnapshot& active_for_block(uint8_t timbre_id) {
        auto& current = slots_[timbre_id][active_index_[timbre_id]];
        if (settle_pending_[timbre_id]) {
            settle_pending_[timbre_id] = false;
            const auto* engine = Registry::find(current.modulation.engine_id);
            if (engine != nullptr && engine->operations->settle_controls != nullptr)
                engine->operations->settle_controls(current.prepared);
        }
        return current;
    }
    const ControlSnapshot* block_candidate(uint8_t timbre_id, const ControlSnapshot& current,
                                           EngineId bound, EngineId successor);
    ControlStageStatus stage_successor(uint8_t timbre_id, const EngineRegistryEntry& engine,
                                      const slate_parameter_value* values, uint16_t count,
                                      const WavetableSet* banks,
                                      bool defer_prepare);
    bool successor_in_progress(uint8_t timbre_id) const {
        return timbre_id < timbre_count && progress_[timbre_id].step != SuccessorStep::idle;
    }
    bool has_successor(uint8_t timbre_id, EngineId engine,
                       const slate_engine_parameter_layout* layout) const;
    void publish_successor(uint8_t timbre_id);
    /* Holds a pending bank-only publication back for one block. A second request publishes. */
    bool defer_bank_only(uint8_t timbre_id) {
        if (!bank_only_[timbre_id] || bank_deferred_[timbre_id]) return false;
        bank_deferred_[timbre_id] = true;
        return true;
    }
    void discard_successor(uint8_t timbre_id);
    struct ParameterEdit { uint32_t parameter; slate_parameter_value value; };
    ControlStageStatus stage_candidate(uint8_t timbre_id, const EngineRegistryEntry& engine,
                                       const slate_parameter_value* values, uint16_t count,
                                       bool binding_successor,
                                       const UtilityFilterPrepared* preprepared_utility,
                                       const PreparedGain* preprepared_level,
                                       uint8_t bank_transition_mask,
                                       const WavetableSet* banks,
                                       const ParameterEdit* edit = nullptr, bool defer_prepare = false);
    struct ResolvedBanks {
        WavetableBank resident[maximum_engine_banks]{};
        bool rebanked{}, differs_from_published{};
    };
    const slate_engine_parameter_layout* checked_layout(uint8_t timbre_id, const EngineRegistryEntry& engine,
                                                        ControlStageStatus& failure) const;
    bool resolve_banks(const EngineRegistryEntry& engine, const ControlSnapshot& validated,
                       const ControlSnapshot& current, const slate_parameter_value* values, const WavetableSet* banks,
                       bool binding_successor, uint8_t bank_transition_mask, ResolvedBanks& resolved,
                       ControlStageStatus& failure) const;
    ControlSnapshot slots_[timbre_count][control_snapshot_slot_count];
    uint8_t active_index_[timbre_count];
    bool pending_[timbre_count];
    enum class SuccessorStep : uint8_t { idle, validating, validated, compiled, headed, sourced, shared };
    static constexpr uint16_t validation_parameters_per_request = 64;
    struct SuccessorProgress {
        uint64_t generation{};
        uint16_t validated{};
        SuccessorStep step{};
        EngineId engine{};
        bool morph{};
    };
    SuccessorProgress progress_[timbre_count]{};
    bool settle_pending_[timbre_count]{};
    bool bank_only_[timbre_count]{};
    bool bank_deferred_[timbre_count]{};
    const MorphSpan* morph_spans_[timbre_count]{};
    ControlStageStatus arm_morph_step(uint8_t timbre_id, EngineId engine, uint64_t generation, SuccessorStep step);
    void reset_step(uint8_t timbre_id) {
        progress_[timbre_id].step = SuccessorStep::idle;
        progress_[timbre_id].morph = false;
    }
    uint32_t morph_revision(uint8_t timbre_id, EngineId engine) const {
        const auto* span = morph_spans_[timbre_id];
        return span != nullptr && span->engine == engine ? span->revision : 0u;
    }
};

const EngineRegistryEntry* compiled_engine(EngineId id);
inline const EngineBankFields& engine_bank_fields(EngineId id) {
    const auto* engine = compiled_engine(id);
    return engine == nullptr ? no_bank_fields : *engine->banks;
}
inline int8_t engine_bank_slot(EngineId id, uint32_t parameter) {
    return bank_slot(engine_bank_fields(id), parameter);
}
size_t compiled_engine_count();

template<class State> struct StateDeclaration {
    static constexpr size_t bytes = sizeof(State);
    static constexpr size_t alignment = alignof(State);
    static_assert(std::is_trivially_destructible<State>::value, "engine state needs explicit reset");
};
template<> struct StateDeclaration<void> {
    static constexpr size_t bytes = 0;
    static constexpr size_t alignment = 1;
};

template<EngineId Id, class Voice, class Timbre, class Scratch = void, class Controls = void>
struct EngineDeclaration {
    using VoiceState = Voice;
    using TimbreState = Timbre;
    using ScratchState = Scratch;
    using ControlsState = Controls;
    static constexpr EngineId id = Id;
    static constexpr const EngineBankFields* banks = &no_bank_fields;
    static constexpr size_t controls_bytes = StateDeclaration<Controls>::bytes;
    static constexpr size_t controls_alignment = StateDeclaration<Controls>::alignment;
    static constexpr EngineResources resources{
        StateDeclaration<Voice>::bytes, StateDeclaration<Timbre>::bytes,
        StateDeclaration<Timbre>::bytes, StateDeclaration<Scratch>::bytes,
        static_cast<uint8_t>(StateDeclaration<Voice>::alignment > StateDeclaration<Timbre>::alignment
            ? StateDeclaration<Voice>::alignment : StateDeclaration<Timbre>::alignment),
        static_cast<uint8_t>(StateDeclaration<Scratch>::alignment)};
    static_assert(StateDeclaration<Voice>::alignment <= maximum_engine_state_alignment_bytes &&
                  StateDeclaration<Timbre>::alignment <= maximum_engine_state_alignment_bytes &&
                  StateDeclaration<Scratch>::alignment <= maximum_engine_state_alignment_bytes,
                  "engine state alignment exceeds the kernel limit");
    static_assert(StateDeclaration<Voice>::bytes != 0 && StateDeclaration<Timbre>::bytes != 0,
                  "engine voice and timbre states must be declared");
};

template<size_t... Values> constexpr size_t maximum_resource() {
    size_t result = 0;
    ((result = result > Values ? result : Values), ...);
    return result;
}

template<class... Engines> struct EngineSet {
    static constexpr size_t count = sizeof...(Engines);
    static constexpr size_t voice_bytes = maximum_resource<Engines::resources.voice_state_bytes...>();
    static constexpr size_t timbre_bytes = maximum_resource<Engines::resources.timbre_state_bytes...>();
    static constexpr size_t staged_bytes = maximum_resource<Engines::resources.staged_state_bytes...>();
    static constexpr size_t scratch_bytes = maximum_resource<Engines::resources.scratch_bytes...>();
    static constexpr size_t controls_bytes = maximum_resource<Engines::controls_bytes...>();
    static constexpr size_t controls_alignment = maximum_resource<Engines::controls_alignment...>();
    static constexpr uint8_t bank_count = static_cast<uint8_t>(maximum_resource<size_t{Engines::banks->count}...>());
    inline static constexpr std::array<EngineRegistryEntry, count> entries{{
        EngineRegistryEntry{Engines::id, Engines::capabilities, Engines::resources,
                            Engines::parameter_layout, &Engines::operations, Engines::banks}...}};
    static constexpr bool valid() {
        if (!((Engines::resources.voice_state_bytes == StateDeclaration<typename Engines::VoiceState>::bytes &&
               Engines::resources.timbre_state_bytes == StateDeclaration<typename Engines::TimbreState>::bytes &&
               Engines::resources.staged_state_bytes == StateDeclaration<typename Engines::TimbreState>::bytes &&
               Engines::resources.scratch_bytes == StateDeclaration<typename Engines::ScratchState>::bytes &&
               Engines::resources.state_alignment_bytes ==
                   (StateDeclaration<typename Engines::VoiceState>::alignment >
                    StateDeclaration<typename Engines::TimbreState>::alignment
                    ? StateDeclaration<typename Engines::VoiceState>::alignment
                    : StateDeclaration<typename Engines::TimbreState>::alignment) &&
               Engines::resources.scratch_alignment_bytes ==
                   StateDeclaration<typename Engines::ScratchState>::alignment) && ...))
            return false;
        for (size_t i = 0; i < count; ++i) {
            const auto& entry = entries[i];
            if (!valid_engine_resources(entry) || !valid_engine_id(entry.id) ||
                entry.parameter_layout != generated_parameter_layout_for_engine(entry.id) ||
                entry.operations == nullptr || entry.banks == nullptr ||
                entry.banks->count > maximum_engine_banks ||
                (entry.banks->count != 0 && entry.banks->prepared == nullptr) ||
                entry.operations->initialize_timbre == nullptr ||
                entry.operations->reset_timbre == nullptr ||
                entry.operations->initialize_voice == nullptr ||
                entry.operations->reset_voice == nullptr ||
                entry.operations->set_accent_latch == nullptr ||
                entry.operations->apply_note_action == nullptr ||
                entry.operations->prepare_block == nullptr ||
                entry.operations->query_voice_lifecycle == nullptr ||
                entry.operations->prepare_controls == nullptr ||
                entry.operations->render_voice_block == nullptr)
                return false;
            for (size_t previous = 0; previous < i; ++previous)
                if (entries[previous].id == entry.id) return false;
        }
        return true;
    }
    static_assert(valid(), "invalid closed engine declaration");
    static const EngineRegistryEntry* find(EngineId id) {
        for (const auto& entry : entries) if (entry.id == id) return &entry;
        return nullptr;
    }
};

template<size_t Bytes, class Tag> struct alignas(maximum_engine_state_alignment_bytes) StateRegion {
    uint8_t bytes[Bytes];
    void* data() { return bytes; }
    const void* data() const { return bytes; }
};
template<class Tag> struct StateRegion<0, Tag> {
    void* data() { return nullptr; }
    const void* data() const { return nullptr; }
};
/* Operation scratch is transient within one render call and touched only by the CPU, so the target
 * links it in CCM. */
struct ScratchRegionTag;
template<size_t Bytes> struct StateRegion<Bytes, ScratchRegionTag> {
    void* data() { return storage; }
    const void* data() const { return storage; }
    alignas(maximum_engine_state_alignment_bytes) static inline uint8_t storage[Bytes] SLATE_CPU_DATA{};
};
template<> struct StateRegion<0, ScratchRegionTag> {
    void* data() { return nullptr; }
    const void* data() const { return nullptr; }
};
struct VoiceRegionTag {};
struct ActiveRegionTag {};
struct StagedRegionTag {};
struct ScratchRegionTag {};

template<class Registry> class BasicSynthesisKernel : private StateRegion<Registry::scratch_bytes, ScratchRegionTag> {
public:
    friend struct KernelStateProbe;
    void initialize();
    CoreStatus request_binding(uint8_t timbre_id, EngineId id);
    EngineId pending_engine(uint8_t timbre_id) const;
    ControlStageStatus stage_binding_successor(ControlPublication& controls, uint8_t timbre_id,
                                               const slate_parameter_value* values, uint16_t count,
                                               const WavetableSet* banks = nullptr,
                                               bool defer_prepare = false);
    CoreStatus begin_binding_transition(uint8_t timbre_id, bool old_actions_drained,
                                        ControlPublication& controls);
    CoreStatus finish_binding_transition(uint8_t timbre_id, ControlPublication& controls);
    // With defer_prepare the first request validates and compiles and returns staging_continues; repeating it
    // with the same values prepares the controls in a later foreground slice.
    CoreStatus stage_replacement(uint8_t timbre, EngineId id, const slate_parameter_value* values,
                                 uint16_t count, ControlPublication& controls,
                                 const WavetableSet* banks = nullptr,
                                 bool defer_prepare = false);
    bool replacement_resumable(uint8_t timbre_id, const ControlPublication& controls) const {
        return timbre_id < timbre_count && timbres_[timbre_id].binding_pending && controls.successor_in_progress(timbre_id);
    }
    bool bank_transition_active(uint8_t timbre_id, uint8_t slot) const;
    bool banks_settled(const ControlPublication& controls) const;
    CoreStatus prepare_binding_transition(uint8_t timbre, ControlPublication& controls);
    void discard_replacements(ControlPublication& controls);
    void discard_partial_binding(uint8_t timbre_id, ControlPublication& controls) {
        if (replacement_resumable(timbre_id, controls)) cancel_binding_request(timbre_id, controls);
    }
    uint8_t replacement_mask() const { return replacement_mask_; }
    bool start_replacements();
    CoreStatus finish_replacements(ControlPublication& controls);
    bool binding_transition_pending(uint8_t timbre_id) const;
    bool binding_transition_active(uint8_t timbre_id) const;
    CoreResult admit_note(uint8_t timbre_id, const TimedEngineNoteAction& action,
                          uint16_t block_frames);
    CoreResult apply_to_handle(uint8_t timbre_id, PhysicalVoiceHandle handle,
                               const TimedEngineNoteAction& action, uint16_t block_frames);
    void reconcile_lifecycle();
    void silence_members();
    void silence_captured_member(uint8_t timbre, PhysicalVoiceHandle handle);
    void prepare_block(ControlPublication& controls, uint16_t frames,
                       const std::array<float, timbre_count>& pitch_bends = {},
                       uint32_t block_frame_start = 0, ModulationClockPoint clock = {},
                       const std::array<ModulationControllers, timbre_count>& controllers = {},
                       bool defer_bank_only = false);
    void advance_idle_modulation(const EngineBlockContext& block, uint16_t frames);
    bool set_timbre_muted(uint8_t timbre_id, bool muted);
    bool render_block(float* output_a, float* output_b, uint16_t frames,
                      const EngineBlockContext& block);
    bool has_render_work() const {
        for (uint8_t index = 0; index < timbre_count; ++index) {
            const auto& timbre = timbres_[index];
            const auto& slot = slots_[index];
            if (slot.occupied || timbre.binding_fade.active()) return true;
        }
        return false;
    }
    PhysicalVoiceHandle primary_handle(uint8_t timbre_id) const;
    EngineId bound_engine(uint8_t timbre_id) const;
    uint32_t bound_generation(uint8_t timbre_id) const;
    uint8_t solo_layer(uint8_t index) const {
        return index < timbre_count ? timbres_[index].solo_layer : uint8_t{0};
    }
    void cycle_solo_layer(uint8_t index) {
        if (index >= timbre_count || timbres_[index].entry == nullptr) return;
        const uint8_t count = timbres_[index].entry->capabilities.solo_layer_count;
        if (count == 0) return;
        timbres_[index].solo_layer = timbres_[index].solo_layer >= count ? uint8_t{0} :
            static_cast<uint8_t>(timbres_[index].solo_layer + 1u);
    }
    uint8_t member_count(uint8_t timbre_id) const;
    static constexpr size_t registered_engine_count = Registry::count;
    static constexpr size_t tagged_voice_bytes = Registry::voice_bytes;
    static constexpr size_t active_timbre_bytes = Registry::timbre_bytes;
    static constexpr size_t staged_timbre_bytes = Registry::staged_bytes;
    static constexpr size_t operation_scratch_bytes = Registry::scratch_bytes;
private:
    struct Slot : StateRegion<Registry::voice_bytes, VoiceRegionTag> {
        bool occupied;
        bool handle_valid;
        bool quarantined;
        uint64_t incarnation;
        OutputContinuity continuity;
        float last_output;
    };
    struct Timbre : StateRegion<Registry::timbre_bytes, ActiveRegionTag>,
                    StateRegion<Registry::staged_bytes, StagedRegionTag> {
        EngineId binding;
        const EngineRegistryEntry* entry;
        EngineId pending_binding;
        const EngineRegistryEntry* pending_entry;
        uint32_t generation;
        uint8_t solo_layer;
        bool second_bank_active;
        bool quarantined;
        bool render_allowed;
        bool candidate_quarantined;
        bool binding_pending;
        bool transition_active;
        bool old_actions_drained;
        bool candidate_prepared;
        bool active_reset;
        bool transition_fault;
        OutputFade binding_fade;
        BlockRamp level;
        uint16_t level_ramp_start;
        BlockRamp mute;
        bool mute_target;
        void* active_state() {
            return second_bank_active ? StateRegion<Registry::staged_bytes, StagedRegionTag>::data()
                                      : StateRegion<Registry::timbre_bytes, ActiveRegionTag>::data();
        }
        const void* active_state() const {
            return second_bank_active ? StateRegion<Registry::staged_bytes, StagedRegionTag>::data()
                                      : StateRegion<Registry::timbre_bytes, ActiveRegionTag>::data();
        }
        void* candidate_state() {
            return second_bank_active ? StateRegion<Registry::timbre_bytes, ActiveRegionTag>::data()
                                      : StateRegion<Registry::staged_bytes, StagedRegionTag>::data();
        }
    };
    static_assert(Registry::timbre_bytes == Registry::staged_bytes,
                  "active and candidate timbre banks must hold the same declarations");
    static void advance_idle_modulation(Timbre& timbre, const EngineBlockContext& block, uint16_t frames) {
        const auto advance = timbre.entry->operations->advance_idle_modulation;
        if (advance != nullptr) advance(timbre.active_state(), block, frames);
    }
    static bool output_transition_active(const Slot& slot, const Timbre& timbre) {
        return slot.continuity.active() || timbre.binding_fade.active();
    }
    void* scratch() { return StateRegion<Registry::scratch_bytes, ScratchRegionTag>::data(); }
    CoreStatus retire_slot(Slot& slot, Timbre& timbre, bool forced_cleanup = true);
    void cancel_binding_request(uint8_t timbre_id, ControlPublication& controls);
    CoreStatus binding_preflight(uint8_t timbre, const ControlPublication& controls) const;
    void start_binding_fade(uint8_t timbre);
    bool retire_binding(uint8_t timbre);
    void publish_binding(uint8_t timbre, ControlPublication& controls);
    void quarantine_binding(uint8_t timbre);
    CoreStatus validate_handle(uint8_t timbre_id, const PhysicalVoiceHandle& handle,
                               Slot*& slot, bool require_open_gate = true);
    Timbre timbres_[timbre_count];
    Slot slots_[timbre_count];
    uint8_t replacement_mask_;
};
}

#include "synthesis_kernel_binding_impl.h"
#include "synthesis_kernel_lifecycle_impl.h"
#include "synthesis_kernel_render_impl.h"

#endif
