/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime.h"
#include "synthesis_runtime.h"

namespace slate {
bool ApplicationRuntime::read_config_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value) {
    return config_setting(timbre, parameter, value, false, 0);
}

ConfigSettings ApplicationRuntime::config_settings() {
    return {this,
        [](void* context, uint8_t timbre, uint32_t parameter, slate_parameter_value& value) {
            return static_cast<ApplicationRuntime*>(context)->read_config_setting(timbre, parameter, value);
        },
        [](void* context, uint8_t timbre, uint32_t parameter, slate_parameter_value value, uint32_t now_us) {
            return static_cast<ApplicationRuntime*>(context)->set_config_setting(timbre, parameter, value, now_us);
        }};
}

bool ApplicationRuntime::config_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value,
                                         bool write, uint32_t now_us) {
    const auto transfer = [&](auto& setting) {
        if (write) setting = value.discrete;
        else value.discrete = setting;
        return true;
    };
    switch (parameter) {
    case SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL:
    case SLATE_PARAMETER_MIDI_OUT_CHANNEL:
    case SLATE_PARAMETER_MIDI_DIN_RX:
    case SLATE_PARAMETER_MIDI_USB_RX:
    case SLATE_PARAMETER_MIDI_SOURCE_CC_A:
    case SLATE_PARAMETER_MIDI_SOURCE_CC_B:
    case SLATE_PARAMETER_MIDI_SOURCE_CC_C:
    case SLATE_PARAMETER_MIDI_SOURCE_CC_D:
        if (!write) return synthesis_.midi_setting(timbre, parameter, value);
        if (!synthesis_.set_midi_setting(timbre, parameter, value)) return false;
        if ((parameter == SLATE_PARAMETER_MIDI_DIN_RX || parameter == SLATE_PARAMETER_MIDI_USB_RX) &&
            !value.discrete) {
            const auto port = parameter == SLATE_PARAMETER_MIDI_DIN_RX ? SLATE_MIDI_DIN : SLATE_MIDI_USB;
            midi_tx_.retire_source(port, preset::midi_group_all);
            retire_public_source(port, preset::midi_group_all, true);
            presets_.reset_program_source(port, presets_.program_generation(port));
        }
        return true;
    case SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE:
    case SLATE_PARAMETER_TRANSPORT_LAUNCH:
        return write ? synthesis_.set_transport_setting(parameter, value, now_us) :
                       synthesis_.transport().read_setting(parameter, value);
    case SLATE_PARAMETER_SYSTEM_SCREENSAVER:
        if (write) set_screensaver(static_cast<uint8_t>(value.discrete), now_us);
        else value.discrete = screensaver_.timeout;
        return true;
    case SLATE_PARAMETER_SYSTEM_USB_AUDIO:
        if (write) slate_platform_usb_audio_set(value.discrete != 0);
        else value.discrete = slate_platform_usb_audio_mode().enabled;
        return true;
    case SLATE_PARAMETER_OUTPUT_MODE:
        if (write) synthesis_.set_output_split(value.discrete == SLATE_PARAMETER_OUTPUT_MODE_SPLIT);
        else value.discrete = synthesis_.output_split() ? SLATE_PARAMETER_OUTPUT_MODE_SPLIT : SLATE_PARAMETER_OUTPUT_MODE_MIX;
        return true;
    default: break;
    }
    if (presets_.config_setting(timbre, parameter, value, write)) return true;
    for (uint8_t i = 0; i < SLATE_MIDI_PORT_COUNT; ++i) {
        const auto& binding = preset::midi_ports[i];
        const auto port = static_cast<slate_midi_port>(i);
        auto output = midi_tx_.config(port);
        const auto before = output;
        if (parameter == binding.tx.enable) transfer(output.enabled);
        else if (parameter == binding.tx.groups) transfer(output.groups);
        else if (parameter == binding.thru_source) transfer(output.thru_source);
        else if (parameter == binding.generated) transfer(output.generated);
        if (parameter == binding.tx.enable || parameter == binding.tx.groups || parameter == binding.thru_source ||
            parameter == binding.generated) {
            if (write) {
                midi_tx_.configure(port, output, now_us);
                retire_public_source(port, output.enabled ? before.groups & ~output.groups : preset::midi_group_all);
                if (output.enabled)
                    midi_.fence_groups(port, output.groups & ~(before.enabled ? before.groups : 0) &
                                        public_sysex::groups, now_us);
            }
            return true;
        }
        if (parameter != binding.rx.groups) continue;
        if (write) {
            const auto disabled = midi_.set_rx_groups(port, static_cast<uint16_t>(value.discrete), now_us);
            if (disabled != 0) {
                midi_tx_.retire_source(port, disabled);
                retire_public_source(port, disabled);
                if ((disabled & program_group) != 0)
                    presets_.reset_program_source(port, presets_.program_generation(port));
                midi_edits_.retire_groups(port, disabled);
                synthesis_.retire_midi_groups(port, disabled);
            }
        } else {
            value.discrete = midi_.rx_groups(port);
        }
        return true;
    }
    return false;
}

bool ApplicationRuntime::set_config_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value,
                                             uint32_t now_us) {
    slate_parameter_value current{};
    if (!read_config_setting(timbre, parameter, current) || !slate_parameter_validate(parameter, value)) return false;
    if (current.discrete != value.discrete) {
        presets_.retire_startup(preset_finish_context());
        if (!config_setting(timbre, parameter, value, true, now_us)) return false;
        ++config_revision_;
        status_dirty_ = true;
    }
    return true;
}

void ApplicationRuntime::service_presets(uint32_t now_us) {
    presets_.service(now_us, preset_service_context());
    apply_config_transfer(now_us);
    sync_panel_feedback();
}

void ApplicationRuntime::apply_config_transfer(uint32_t now_us) {
    using Transfer = PresetLifecycle::ConfigTransfer;
    const auto transfer = presets_.config_transfer();
    if (transfer == Transfer::none) return;
    if (!transfer_config(transfer == Transfer::restore, now_us)) return;
    presets_.complete_config_transfer();
}

bool ApplicationRuntime::transfer_config(bool restore, uint32_t now_us) {
    if (!presets_.visit_config_step([&](uint8_t target, auto parameter, slate_parameter_value& value) {
            config_setting(target, parameter, value, restore, now_us);
        })) return false;
    if (restore) {
        ++config_revision_;
        presets_.mark_config_saved(config_revision_);
        status_dirty_ = true;
    }
    return true;
}

MidiBankSelection ApplicationRuntime::bank_selection(slate_midi_port port, uint8_t channel) const {
    return presets_.bank_selection(synthesis_, port, channel);
}

PresetContextSources ApplicationRuntime::preset_context_sources() {
    return {synthesis_,   storage_, storage_job_, wavetable_residency_, preset_operation_,
            bank_work_,   midi_,    midi_tx_,     public_midi_,         storage_activity_sources(),
            sound_panel_.preset_session(), config_revision_};
}

PresetSourceContext ApplicationRuntime::preset_source_context() { return preset_context_sources().source(); }

PresetAdmitContext ApplicationRuntime::preset_admit_context() { return preset_context_sources().admit(); }

PresetFinishContext ApplicationRuntime::preset_finish_context() {
    static_assert(sizeof(presets_) + sizeof(preset_operation_) + sizeof(catalog_) <=
                  preset::application_job_budget_bytes, "Preset application job workspace");
    static_assert(sizeof(public_midi_) + sizeof(public_object_) + sizeof(public_editor_) +
                  sizeof(public_sysex_) + sizeof(storage_job_) + sizeof(storage_) + sizeof(msc_) <=
                  preset::service_budget_bytes + preset::storage_sector_workspace_bytes, "Preset service workspace");
    return preset_context_sources().finish();
}

PresetServiceContext ApplicationRuntime::preset_service_context() {
    return {
        synthesis_,
        storage_,
        storage_job_,
        wavetable_residency_,
        preset_operation_,
        public_midi_,
        midi_,
        midi_tx_,
        bank_work_,
        sound_panel_.browser_state(),
        storage_activity(),
        config_revision_,
    };
}

void ApplicationRuntime::sync_panel_feedback() {
    const auto fb = preset_operation_.take_feedback();
    if (fb.discard_phrase_draft) sound_panel_.discard_phrase_draft(&preset_operation_);
    if (fb.refresh_preset) sound_panel_.refresh_preset(&preset_operation_);
    if (fb.clear_preset_request) sound_panel_.begin_preset_request();
    if (fb.edit_program_name) {
        sound_panel_.edit_program_name(
            preset_operation_,
            presets_.panel_save_name(sound_panel_.program_known(), sound_panel_.highlighted(),
                                     sound_panel_.program_name(), fb.edit_name_timbre));
    }
    if (fb.keep_program) sound_panel_.keep_program(preset_operation_);
    if (fb.bank_name.active)
        sound_panel_.report_bank_name(fb.bank_name.loaded ? &presets_.candidate().name : nullptr);
    if (fb.preset_report.active) {
        sound_panel_.report_preset(fb.preset_report.status,
                                   fb.preset_report.named ? &presets_.candidate() : nullptr, &preset_operation_);
    }
    if (fb.program_change.active) {
        sound_panel_.report_program_change(fb.program_change.status, fb.program_change.kind,
                                             fb.program_change.slot, fb.program_change.mask,
                                             fb.program_change.bank);
    }
    if (fb.status_dirty) status_dirty_ = true;
}

StorageActivitySources ApplicationRuntime::storage_activity_sources() const {
    return {presets_, preset_operation_, public_object_, catalog_, storage_job_, bank_work_, sound_panel_.confirming(),
#if defined(SLATE_TIMING)
            storage_fixture_.active()
#else
            false
#endif
    };
}

StorageActivity ApplicationRuntime::storage_activity() const { return storage_activity_sources().current(); }
}
