/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime.h"
#include "synthesis_runtime.h"

namespace slate {
FatStatus ApplicationRuntime::begin_bank_edit(BankEditOwner owner, uint8_t timbre, uint32_t parameter,
                                              slate_parameter_value value, uint32_t now_us, int8_t direction,
                                              const MidiEditTarget& midi_source) {
    if (owner == BankEditOwner::panel) cancel_bank_edit();
    if (wavetable_residency_.morph_holding()) {
        if (wavetable_residency_.retiring()) return FatStatus::busy;
        wavetable_residency_.release_morph();
    }
    const auto result = presets_.begin_bank_edit(bank_work_, owner, timbre, parameter, value, now_us, direction,
                                                 midi_source, storage_activity_sources(), preset_finish_context());
    if (result == FatStatus::pending) status_dirty_ = true;
    return result;
}

ControlStageStatus ApplicationRuntime::stage_bank_edit(const WavetableSet* banks) {
    const auto& edit = bank_work_.edit();
    const auto& source = bank_work_.midi_source();
    const bool midi = edit.owner == BankEditOwner::midi;
    if (!edit.replaces && morph_.bank_edit_applies(edit.timbre))
        return morph_.stage_bank_edit(edit.timbre, edit.parameter, edit.value, synthesis_, banks);
    if (!edit.replaces)
        return midi ? apply_midi_edit(source, nullptr, nullptr, banks) :
            synthesis_.set_parameter(edit.timbre, edit.parameter, edit.value, nullptr, nullptr, banks);
    if (midi && bank_work_.take_midi_admission()) return apply_midi_edit(source);
    const auto result = synthesis_.stage_engine(edit.timbre, edit.value, bank_work_.engine_defaults(), banks);
    if (midi) record_midi_edit(source, result);
    return result;
}

void ApplicationRuntime::service_bank_edit(uint32_t now_us) {
    using Step = WaveBankWork::Step;
    const auto finished_edit = bank_work_.edit();
    const WavetableSet* banks = nullptr;
    const auto* authored = !finished_edit.replaces && morph_.bank_edit_applies(finished_edit.timbre) ?
        morph_.authored_a(finished_edit.timbre).values : nullptr;
    auto step = bank_work_.service(now_us, synthesis_, wavetable_residency_, storage_, banks, authored);
    if (step == Step::stage)
        step = bank_work_.staged(stage_bank_edit(banks), synthesis_, wavetable_residency_, storage_);
    if (step == Step::wait) return;
    if (step == Step::finished) {
        if (finished_edit.replaces) {
            morph_.sync_authored_from_snapshot(finished_edit.timbre, synthesis_, true);
        } else {
            (void)morph_.edit_authored_parameter(finished_edit.timbre, finished_edit.parameter, finished_edit.value);
            morph_.finish_bank_edit(finished_edit.timbre);
        }
    }
    status_dirty_ = true;
    WaveBankWork::Edit next{};
    if (step == Step::finished && bank_work_.neighbor(storage_, next))
        (void)begin_bank_edit(next.owner, next.timbre, next.parameter, next.value, next.started_us, next.direction);
}

void ApplicationRuntime::service_morph_banks(uint32_t now_us) {
    static_cast<void>(now_us);
    if (morph_bank_timbre_ < timbre_count) {
        const auto status = wavetable_residency_.status();
        if (status == FatStatus::pending) return;
        if (status == FatStatus::loaded && wavetable_residency_.pin_morph_b(morph_bank_gen_)) {
            morph_.clear_b_banks_pending(morph_bank_timbre_);
            morph_bank_timbre_ = timbre_count;
            return;
        }
        const auto addr = morph_.b_address(morph_bank_timbre_);
        morph_.set_b_missing(morph_bank_timbre_, addr);
        morph_bank_timbre_ = timbre_count;
        return;
    }
    if (preset_operation_.audition_active() || presets_.active() || bank_work_.edit_active() ||
        wavetable_residency_.retiring() || wavetable_residency_.status() != FatStatus::ready)
        return;
    if (!StorageArbiter::admits(StorageClass::bank_edit, storage_activity())) return;
    for (uint8_t t = 0; t < timbre_count; ++t) {
        if (!morph_.b_banks_pending(t) || morph_.audition_bypassed(t) ||
            !morph_.b_loaded(t) || morph_.engine_mismatch(t))
            continue;
        if (wavetable_residency_.morph_holding()) wavetable_residency_.release_morph();
        const auto& sound_b = morph_.morph_b(t);
        const auto req = engine_bank_request(sound_b.engine, sound_b.values);
        const auto res = wavetable_residency_.begin(req, storage_.epoch());
        if (res == FatStatus::pending || res == FatStatus::loaded) {
            morph_bank_timbre_ = t;
            morph_bank_gen_ = wavetable_residency_.generation();
        } else if (res != FatStatus::busy) {
            morph_.set_b_missing(t, morph_.b_address(t));
        }
        break;
    }
}

void ApplicationRuntime::cancel_bank_edit() {
    bool cancelled = false;
    (void)bank_work_.cancel_loading_edit(synthesis_, wavetable_residency_, storage_, &cancelled);
    if (cancelled) status_dirty_ = true;
}

void ApplicationRuntime::service_bank_browse(uint32_t now_us) {
    uint8_t shown[SoundPanel::shown_banks_maximum]{};
    const auto count = sound_panel_.shown_banks(synthesis_, panel_config(), shown);
    if (bank_work_.browsing()) {
        if (bank_work_.step_browse(storage_, shown, count, now_us)) status_dirty_ = true;
        return;
    }
    uint8_t number;
    if (!StorageArbiter::admits(StorageClass::bank_browse, storage_activity()) ||
        !bank_work_.browse_wanted(shown, count, storage_.epoch(), number) ||
        storage_.availability(storage_.epoch()) != FatStatus::ready) return;
    bank_work_.begin_browse(storage_, number, now_us);
}
}
