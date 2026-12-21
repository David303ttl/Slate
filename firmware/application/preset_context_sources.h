/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PRESET_CONTEXT_SOURCES_H
#define SLATE_PRESET_CONTEXT_SOURCES_H

#include "preset_lifecycle.h"
#include "storage_activity_sources.h"

namespace slate {
struct PresetContextSources {
    SynthesisRuntime& synthesis;
    Fat32& storage;
    PresetStorageWorkspace& storage_job;
    WavetableResidency& residency;
    PresetOperation& operation;
    WaveBankWork& banks;
    MidiService& midi;
    MidiTransmit& midi_tx;
    PublicMidi& public_midi;
    StorageActivitySources activity;
    uint32_t panel_session;
    uint32_t config_revision;

    PresetSourceContext source() const { return {midi, midi_tx, public_midi}; }

    PresetAdmitContext admit() const {
        return {synthesis, storage, storage_job, operation, banks, activity.current(), config_revision};
    }

    PresetFinishContext finish() const {
        return {synthesis, storage, storage_job, residency, operation, public_midi, panel_session, banks.edit_active()};
    }
};
}

#endif
