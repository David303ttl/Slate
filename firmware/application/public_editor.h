/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PUBLIC_EDITOR_H
#define SLATE_PUBLIC_EDITOR_H

#include "config_settings.h"
#include "midi_service.h"
#include "midi_transmit.h"
#include "output_gain.h"
#include "preset_operation.h"
#include "public_midi.h"
#include "storage_activity_sources.h"
#include "utility_filter.h"

namespace slate {
class PresetMorph;

class PublicEditor {
public:
    enum class Phase : uint8_t { idle, resolve, stage, load, waiting };

    struct Context {
        SynthesisRuntime& synthesis;
        PublicMidi& public_midi;
        MidiService& midi;
        const MidiTransmit& midi_tx;
        PresetOperation& preset_operation;
        PresetLifecycle& presets;
        Fat32& storage;
        WaveBankWork& bank_work;
        WavetableResidency& residency;
        StorageActivitySources activity;
        PresetFinishContext finish;
        ConfigSettings settings;
        uint32_t config_revision;
        PresetMorph& morph;
    };

    bool active() const { return phase_ != Phase::idle; }
    bool active_for(public_sysex::Source source) const { return active() && source_ == source; }
    bool matches_confirm_retry(public_sysex::Source source, uint16_t id,
                               const public_sysex::Request& request, public_sysex::Status& status) const {
        if (!active() || source_ != source || mutation_.message.transaction != id) return false;
        status = mutation_.matches(request) ? public_sysex::Status::busy : public_sysex::Status::sequence;
        return true;
    }

    void retire_source(slate_midi_port port, uint16_t groups, bool discontinuity, Context& ctx);
    void renew_source(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                      const MidiInputBoundary& boundary);

    bool read(const public_sysex::Request& request, public_sysex::Reply& reply, uint32_t now, Context& ctx);
    bool write(const public_sysex::Request& request, public_sysex::Reply& reply, uint32_t now, Context& ctx);
    bool confirm_engine_switch(const public_sysex::Request& request, uint8_t timbre,
                               slate_parameter_value choice, uint32_t now, Context& ctx,
                               public_sysex::Reply& reply);
    bool service(uint32_t now, Context& ctx);

private:
    static void cancel_bank_edit(Context& ctx);
    void begin(const public_sysex::Request& request, uint8_t timbre, uint32_t parameter,
               slate_parameter_value value, Phase phase, uint32_t now, const Context& ctx);

    public_sysex::Reply read_reply_{};
    PublicMidi::Mutation mutation_{};
    public_sysex::Source source_{};
    uint64_t generation_{};
    uint32_t staged_{}, companion_bits_{};
    slate_parameter_value value_{};
    UtilityFilterPrepared utility_{};
    PreparedGain level_{};
    uint16_t parameter_{};
    uint8_t timbre_{};
    Phase phase_{};
    bool busy_sent_{};
};
}
#endif
