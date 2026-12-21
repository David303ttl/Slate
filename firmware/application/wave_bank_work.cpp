/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "wave_bank_work.h"
#include "elapsed_time.h"
#include "synthesis_runtime.h"
#include <cstring>

namespace slate {
WavetableRequest engine_bank_request(EngineId engine, const slate_parameter_value* values) {
    const auto& fields = engine_bank_fields(engine);
    WavetableRequest request{};
    request.fm = !fields.required;
    for (uint8_t slot = 0; slot < fields.count; ++slot)
        if (bank_referenced(fields, slot, values))
            request.lanes[slot] = {WavetableLaneSource::stored,
                                   static_cast<uint8_t>(values[fields.values[slot]].discrete),
                                   static_cast<uint8_t>(values[fields.frames[slot]].discrete)};
    return request;
}

bool WaveBankWork::replaces_engine(uint32_t parameter) {
    return slate_parameters[parameter].operation == SLATE_PARAMETER_OPERATION_ENGINE_SELECTION;
}

bool WaveBankWork::loads_banks(uint32_t parameter, slate_parameter_value value) {
    return !replaces_engine(parameter) ||
        engine_bank_fields(selected_engine(static_cast<uint32_t>(value.discrete))).count != 0;
}

FatStatus WaveBankWork::request_edit(BankEditOwner owner, uint8_t timbre, uint32_t parameter,
                                     slate_parameter_value value, uint32_t now_us, int8_t direction, Fat32& storage,
                                     uint32_t binding_generation, const StorageActivity& activity,
                                     const MidiEditTarget& midi_source) {
    const bool loads = loads_banks(parameter, value);
    if (!StorageArbiter::admits(loads ? StorageClass::bank_edit_load : StorageClass::bank_edit, activity))
        return FatStatus::busy;
    if (loads) cancel_browse(storage);
    edit_ = {};
    edit_.owner = owner;
    edit_.timbre = timbre;
    edit_.parameter = parameter;
    edit_.value = value;
    edit_.direction = direction;
    edit_.loads_banks = loads;
    edit_.replaces = replaces_engine(parameter);
    edit_.epoch = storage.epoch();
    edit_.binding_generation = binding_generation;
    edit_.started_us = now_us;
    edit_.phase = Edit::Phase::load;
    edit_.result = FatStatus::pending;
    midi_source_ = midi_source;
    if (owner == BankEditOwner::sysex) sysex_result_ = FatStatus::pending;
    return FatStatus::pending;
}

WavetableRequest WaveBankWork::edit_request(const SynthesisRuntime& synthesis, const WavetableResidency& residency,
                                            const slate_parameter_value* authored) const {
    const auto& edit = edit_;
    if (edit.replaces)
        return engine_bank_request(selected_engine(static_cast<uint32_t>(edit.value.discrete)), engine_defaults_);
    const auto& active = *synthesis.active_controls(edit.timbre);
    slate_parameter_value edited[SLATE_ENGINE_PARAMETER_MAX_COUNT];
    const auto engine = synthesis.bound_engine(edit.timbre);
    const auto& entry = *ProductionEngineSet::find(engine);
    const auto* base = authored != nullptr ? authored : active.values;
    std::memcpy(edited, base, entry.parameter_layout->count * sizeof(edited[0]));
    edited[entry.parameter_layout->local_indices[edit.parameter]] = edit.value;
    const auto& fields = *entry.banks;
    auto request = engine_bank_request(engine, edited);
    for (uint8_t slot = 0; slot < fields.count; ++slot) {
        auto& lane = request.lanes[slot];
        if (lane.source == WavetableLaneSource::unused) continue;
        const auto& resident = residency.published().banks[slot];
        if (fields.parameters[slot] != edit.parameter && bank_referenced(fields, slot, base) &&
            resident.answers(lane.number, lane.frame) &&
            prepared_bank(fields, active.prepared, slot)->pcm == resident.pcm)
            lane.source = WavetableLaneSource::current;
    }
    // Every lane sharing a refreshed number must use the same file, even at different SINGLE frames.
    for (const auto& read : request.lanes)
        if (read.source == WavetableLaneSource::stored)
            for (auto& lane : request.lanes)
                if (lane.source == WavetableLaneSource::current && lane.number == read.number)
                    lane.source = WavetableLaneSource::stored;
    return request;
}

WaveBankWork::Step WaveBankWork::service(uint32_t now_us, SynthesisRuntime& synthesis, WavetableResidency& residency,
                                         Fat32& storage, const WavetableSet*& banks,
                                         const slate_parameter_value* authored) {
    auto& edit = edit_;
    if (!edit.active()) return Step::wait;
    const bool unpublished = synthesis.edit_unpublished(edit.timbre);
    if (edit.phase == Edit::Phase::publish) {
        if (unpublished) return Step::wait;
        const bool adopted = synthesis.sound_revision(edit.timbre) >= edit.generation;
        if (adopted && edit.loads_banks) (void)residency.publish(edit.bank_generation);
        return finish(adopted ? FatStatus::loaded : FatStatus::recall_fault, synthesis, residency, storage);
    }
    if ((edit.loads_banks && edit.epoch != storage.epoch()) ||
        edit.binding_generation != synthesis.sound_incarnation(edit.timbre))
        return finish(FatStatus::stale, synthesis, residency, storage);
    if (elapsed(now_us, edit.started_us, Fat32::job_duration_us))
        return finish(FatStatus::timeout, synthesis, residency, storage);
    if (unpublished) return Step::wait;
    if (edit.replaces && !edit.defaulted) {
        edit.defaulted = true;
        const auto engine = selected_engine(static_cast<uint32_t>(edit.value.discrete));
        if (!compatible_engine_pair(engine, synthesis.bound_engine(static_cast<uint8_t>(timbre_count - 1 - edit.timbre))))
            return finish(FatStatus::engine_pair, synthesis, residency, storage);
        (void)generated_defaults(*ProductionEngineSet::find(engine), engine_defaults_);
        return Step::wait;
    }
    banks = nullptr;
    if (edit.loads_banks) {
        if (!edit.requested) {
            const auto admitted = residency.begin(edit_request(synthesis, residency, authored), edit.epoch);
            if (admitted == FatStatus::busy) return Step::wait;
            edit.bank_generation = residency.generation();
            edit.requested = true;
        }
        const auto status = residency.status();
        if (status == FatStatus::pending) return Step::wait;
        if (status != FatStatus::loaded)
            return finish(status == FatStatus::missing ? FatStatus::bank_missing : status, synthesis, residency,
                          storage);
        if (residency.retiring()) return Step::wait;
        banks = residency.candidate(storage, edit.bank_generation);
        if (banks == nullptr) return finish(FatStatus::stale, synthesis, residency, storage);
    }
    return Step::stage;
}

bool WaveBankWork::take_midi_admission() {
    if (edit_.admitted) return false;
    edit_.admitted = true;
    return true;
}

WaveBankWork::Step WaveBankWork::staged(ControlStageStatus status, SynthesisRuntime& synthesis,
                                        WavetableResidency& residency, Fat32& storage) {
    auto& edit = edit_;
    switch (status) {
    case ControlStageStatus::prepare_pending:
    case ControlStageStatus::bank_busy: return Step::wait;
    case ControlStageStatus::staged:
        edit.generation = synthesis.pending_sound_revision(edit.timbre);
        edit.phase = Edit::Phase::publish;
        return Step::changed;
    case ControlStageStatus::unchanged:
        return finish(!edit.replaces && edit.loads_banks && edit.requested &&
                      residency.confirm_unchanged(storage, edit.bank_generation) ? FatStatus::loaded : FatStatus::ready,
                      synthesis, residency, storage);
    default: return finish(FatStatus::recall_fault, synthesis, residency, storage);
    }
}

WaveBankWork::Step WaveBankWork::finish(FatStatus result, SynthesisRuntime& synthesis, WavetableResidency& residency,
                                        Fat32& storage) {
    synthesis.discard_partial_binding(edit_.timbre);
    if (edit_.requested) residency.cancel(storage);
    edit_.phase = Edit::Phase::idle;
    edit_.result = result;
    if (edit_.owner == BankEditOwner::sysex) sysex_result_ = result;
    return Step::finished;
}

bool WaveBankWork::neighbor(const Fat32& storage, Edit& next) const {
    if (edit_.result != FatStatus::unsupported || edit_.direction == 0 || !pages_.known(storage)) return false;
    next = edit_;
    next.value.discrete = pages_.neighbor(static_cast<uint8_t>(edit_.value.discrete), edit_.direction);
    return next.value.discrete != edit_.value.discrete;
}

bool WaveBankWork::cancel_loading_edit(SynthesisRuntime& synthesis, WavetableResidency& residency, Fat32& storage,
                                       bool* cancelled) {
    if (edit_.phase == Edit::Phase::load) {
        (void)finish(FatStatus::ready, synthesis, residency, storage);
        if (cancelled != nullptr) *cancelled = true;
    }
    return !edit_.active();
}

bool WaveBankWork::browse_wanted(const uint8_t* shown, uint8_t count, uint32_t epoch, uint8_t& number) const {
    for (uint8_t i = 0; i < count; ++i) {
        const auto& entry = shown_[i];
        if (entry.known && entry.epoch == epoch && entry.info.number == shown[i]) continue;
        number = shown[i];
        return true;
    }
    return false;
}

void WaveBankWork::begin_browse(Fat32& storage, uint8_t number, uint32_t now_us) {
    browse_number_ = number;
    const auto admitted = pages_.begin(storage, storage.epoch(), number, 1, now_us);
    browsing_ = admitted == FatStatus::pending || admitted == FatStatus::page;
}

bool WaveBankWork::step_browse(Fat32& storage, const uint8_t* shown, uint8_t count, uint32_t now_us) {
    pages_.step(storage, now_us);
    if (pages_.status() == FatStatus::pending) return false;
    browsing_ = false;
    const auto* page = pages_.page(storage);
    for (uint8_t i = 0; i < count; ++i) {
        if (shown[i] != browse_number_) continue;
        auto& entry = shown_[i];
        entry = {};
        entry.epoch = pages_.epoch();
        entry.known = true;
        if (page != nullptr && page->count != 0) entry.info = page->entries[0];
        entry.info.number = shown[i];
        entry.status = page == nullptr ? pages_.status() :
                       page->count != 0 ? FatStatus::ready : FatStatus::bank_missing;
    }
    return true;
}

void WaveBankWork::cancel_browse(Fat32& storage) {
    if (!browsing_) return;
    pages_.cancel(storage);
    browsing_ = false;
}

BankPanelStatus WaveBankWork::panel_status(const Fat32& storage, uint8_t stale_lanes) const {
    return {pages_.known(storage) ? &pages_ : nullptr, shown_, storage.epoch(), edit_.parameter, edit_.value,
            edit_.result, edit_.timbre, edit_.active(), edit_.active() && edit_.owner == BankEditOwner::panel,
            stale_lanes};
}
}  // namespace slate
