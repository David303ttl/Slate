/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVE_BANK_WORK_H
#define SLATE_WAVE_BANK_WORK_H

#include "midi_edit_dispatcher.h"
#include "storage_arbiter.h"
#include "synthesis_kernel.h"
#include "wavetable_control_values.h"
#include "wavetable_residency.h"

namespace slate {
struct SynthesisRuntime;

struct ShownBank {
    WavetablePageEntry info;
    uint32_t epoch;
    FatStatus status;
    bool known;
};

struct BankPanelStatus {
    const WavetablePageJob* directory;
    const ShownBank* shown;
    uint32_t media_epoch;
    uint32_t parameter;
    slate_parameter_value value;
    FatStatus result;
    uint8_t timbre;
    bool loading, from_panel;
    uint8_t stale_lanes;
};

enum class BankEditOwner : uint8_t { panel, midi, sysex };

class WaveBankWork {
public:
    struct Edit {
        enum class Phase : uint8_t { idle, load, publish };
        uint64_t generation, bank_generation;
        uint32_t epoch, started_us, binding_generation, parameter;
        slate_parameter_value value;
        uint8_t timbre;
        int8_t direction;
        BankEditOwner owner;
        bool loads_banks, requested;
        bool replaces, defaulted, admitted;
        Phase phase;
        FatStatus result;
        bool active() const { return phase != Phase::idle; }
    };
    enum class Step : uint8_t { wait, changed, stage, finished };

    static bool replaces_engine(uint32_t parameter);
    static bool loads_banks(uint32_t parameter, slate_parameter_value value);

    bool edit_active() const { return edit_.active(); }
    const Edit& edit() const { return edit_; }
    FatStatus sysex_result() const { return sysex_result_; }
    const MidiEditTarget& midi_source() const { return midi_source_; }
    const slate_parameter_value* engine_defaults() const { return engine_defaults_; }
    void reject_edit(FatStatus result) { edit_.result = result; }

    FatStatus request_edit(BankEditOwner owner, uint8_t timbre, uint32_t parameter, slate_parameter_value value,
                           uint32_t now_us, int8_t direction, Fat32& storage, uint32_t binding_generation,
                           const StorageActivity& activity, const MidiEditTarget& midi_source = {});
    Step service(uint32_t now_us, SynthesisRuntime& synthesis, WavetableResidency& residency, Fat32& storage,
                 const WavetableSet*& banks, const slate_parameter_value* authored = nullptr);
    bool take_midi_admission();
    Step staged(ControlStageStatus status, SynthesisRuntime& synthesis, WavetableResidency& residency,
                Fat32& storage);
    // An FM operator takes SINGLE banks only: after an unsupported edit the panel steps over a MORPH bank.
    bool neighbor(const Fat32& storage, Edit& next) const;
    // Drops an edit that is still loading; staged controls always publish. True once no edit remains.
    bool cancel_loading_edit(SynthesisRuntime& synthesis, WavetableResidency& residency, Fat32& storage,
                             bool* cancelled = nullptr);

    bool browsing() const { return browsing_; }
    bool browse_wanted(const uint8_t* shown, uint8_t count, uint32_t epoch, uint8_t& number) const;
    void begin_browse(Fat32& storage, uint8_t number, uint32_t now_us);
    bool step_browse(Fat32& storage, const uint8_t* shown, uint8_t count, uint32_t now_us);
    void cancel_browse(Fat32& storage);
    BankPanelStatus panel_status(const Fat32& storage, uint8_t stale_lanes) const;

    WavetablePageJob& pages() { return pages_; }
    const WavetablePageJob& pages() const { return pages_; }

private:
    Step finish(FatStatus result, SynthesisRuntime& synthesis, WavetableResidency& residency, Fat32& storage);
    WavetableRequest edit_request(const SynthesisRuntime& synthesis, const WavetableResidency& residency,
                                  const slate_parameter_value* authored) const;

    Edit edit_{};
    MidiEditTarget midi_source_{};
    slate_parameter_value engine_defaults_[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    FatStatus sysex_result_{};
    WavetablePageJob pages_{};
    ShownBank shown_[wavetable_oscillator_count]{};
    uint8_t browse_number_{};
    bool browsing_{};
};
}  // namespace slate

#endif
