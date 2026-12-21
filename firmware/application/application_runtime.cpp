/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime.h"
#include "elapsed_time.h"
#include "bytes_equal.h"
#include "synthesis_runtime.h"
#include "saturating_counter.h"
#include "foreground.h"
#include "cycles.h"
#include "diagnostics.h"
#include "din.h"
#include "display.h"
#include "display_text.h"
#include "panel_controls.h"
#include "panel.h"
#include "timebase.h"
#include "usb_device.h"
#include "interrupts.h"
#include "image.h"
#include "timing.h"
#include "status_sampler.h"
#include "synthesis_telemetry.h"
#include "panel_timing.h"
#include "recovery.h"
#include "reset_contract.h"
#include <cstring>
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif
namespace {
constexpr uint32_t status_refresh_us = 250000;
constexpr uint32_t seconds_per_minute = 60u;
constexpr uint32_t screensaver_off_minutes = 0u;
constexpr uint32_t screensaver_short_minutes = 1u;
constexpr uint32_t screensaver_default_minutes = 2u;
constexpr uint32_t screensaver_medium_minutes = 5u;
constexpr uint32_t screensaver_long_minutes = 10u;
constexpr uint32_t screensaver_idle_minutes(uint8_t timeout) {
    switch (timeout) {
    case SLATE_PARAMETER_SYSTEM_SCREENSAVER_MINUTE_1: return screensaver_short_minutes;
    case SLATE_PARAMETER_SYSTEM_SCREENSAVER_MINUTES_2: return screensaver_default_minutes;
    case SLATE_PARAMETER_SYSTEM_SCREENSAVER_MINUTES_5: return screensaver_medium_minutes;
    case SLATE_PARAMETER_SYSTEM_SCREENSAVER_MINUTES_10: return screensaver_long_minutes;
    case SLATE_PARAMETER_SYSTEM_SCREENSAVER_OFF:
    default: return screensaver_off_minutes;
    }
}
constexpr uint32_t screensaver_frame_us = 500u * SLATE_MICROSECONDS_PER_MILLISECOND;
constexpr uint32_t screensaver_spawn_mask = 0x3u;
constexpr uint32_t screensaver_xorshift_left_a = 13u;
constexpr uint32_t screensaver_xorshift_right = 17u;
constexpr uint32_t screensaver_xorshift_left_b = 5u;
constexpr uint32_t screensaver_seed_fallback = 0x9E3779B9u;
constexpr uint32_t screensaver_glyph_shift = 8u;
constexpr char screensaver_glyphs[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ@#$%&*+-=<>?/\\|";
constexpr uint32_t screensaver_glyph_count = sizeof(screensaver_glyphs) - 1u;

uint32_t advance_screensaver_random(uint32_t& state) {
    state ^= state << screensaver_xorshift_left_a;
    state ^= state >> screensaver_xorshift_right;
    state ^= state << screensaver_xorshift_left_b;
    return state;
}

void advance_screensaver_rain(uint32_t& random, char (&cells)[slate::display_cells]) {
    for (uint32_t column = 0; column < SLATE_DISPLAY_COLUMNS; ++column) {
        for (uint32_t row = SLATE_DISPLAY_ROWS - 1u; row > 0u; --row)
            cells[row * SLATE_DISPLAY_COLUMNS + column] = cells[(row - 1u) * SLATE_DISPLAY_COLUMNS + column];
        const uint32_t value = advance_screensaver_random(random);
        cells[column] = (value & screensaver_spawn_mask) == 0u
            ? screensaver_glyphs[(value >> screensaver_glyph_shift) % screensaver_glyph_count]
            : ' ';
    }
}
#if defined(SLATE_TIMING)
constexpr uint32_t stack_scan_interval_us = SLATE_MICROSECONDS_PER_MILLISECOND;
#endif
}

bool slate::ApplicationRuntime::initialize() {
    const uint32_t started_us = slate_platform_time_us();
    readings_ = {};
    const bool audio_load_available = slate_platform_cycles_init() != 0;
    slate::initialize_audio_load(producer_, audio_load_available);
#if defined(SLATE_TIMING)
    readings_.timing_available = audio_load_available;
    timing_profile_initialize(readings_.timing_available);
#endif
    if (!slate::initialize_application_status(display_status_)) return false;
    slate::initialize_display_service(display_);
    screensaver_ = {};
    screensaver_.activity_us = started_us;
    std::memset(screensaver_.cells, ' ', sizeof(screensaver_.cells));

    slate_platform_panel_init();
    if (!slate_platform_runtime_panel_sample(&raw_panel_)) return false;
    panel_sample_us_ = slate_platform_time_us();
    slate::initialize_panel(panel_, raw_panel_, panel_sample_us_);
    slate_midi_capture_init();
    slate::initialize_midi(midi_);
    midi_edits_ = {};
#if defined(SLATE_TIMING)
    for (auto& publication : midi_publications_) publication = {};
#endif
    slate_platform_din_init();
    if (!slate_platform_usb_init()) slate_diagnostics.platform_error = 1;
    slate_host_port_init(slate_platform_time_us());

    if (!synthesis_.initialize(&euclidean_staging_, &generated_midi_)) return false;
    morph_.initialize(synthesis_);
    if (!presets_.initialize(synthesis_, started_us, &morph_)) return false;
    while (!transfer_config(true, started_us)) {}
    if (!sound_panel_.show_status()) sound_panel_.render(display_status_, synthesis_, panel_config());
    panel_control_generation_ = sound_panel_.control_generation(synthesis_);
    if (!slate::set_display_frame(display_, display_status_.cells, sizeof(display_status_.cells))) return false;
    slate::connect_audio_block(producer_, this, render_audio_block);
#if defined(SLATE_TIMING)
    slate::reset_diagnostic_midi(diagnostic_midi_);
#endif
    status_sample_us_ = panel_sample_us_;
    status_dirty_ = false;
    if (!slate::start_audio_session(producer_)) return false;
    return true;
}

[[noreturn]] void slate::ApplicationRuntime::run() {
    slate_platform_interrupt_enable();
    for (;;) foreground_iteration();
}

void slate::ApplicationRuntime::refill_audio() {
#if defined(SLATE_TIMING)
    if (controls_.audio_stopped()) {
        slate_platform_audio_request_stop();
        static_cast<void>(slate_platform_audio_service_stop());
        return;
    }
    enum slate_audio_output_state output_state = slate_platform_audio_state();
    if (output_state == SLATE_AUDIO_FAULT_HELD) return;
    if (output_state == SLATE_AUDIO_STOPPING) {
        output_state = slate_platform_audio_service_stop();
        if (output_state != SLATE_AUDIO_STOPPED) return;
    }
    if (output_state == SLATE_AUDIO_STOPPED) {
        if (slate_platform_audio_service_stop() != SLATE_AUDIO_STOPPED) return;
        slate::refill_audio(producer_);
        static_cast<void>(slate_platform_audio_start());
        return;
    }
    if (controls_.audio_paused(slate_platform_time_us())) return;
#endif
    slate::refill_audio(producer_);
}

void slate::ApplicationRuntime::request_recovery(uint32_t command) {
    reset_request_ = command;
    slate_platform_audio_request_stop();
}

void slate::ApplicationRuntime::service_usb() {
#if defined(SLATE_TIMING)
    timing_usb_service_arrival(slate_platform_time_us());
#endif
    slate_platform_usb_service();
}

void slate::ApplicationRuntime::service_midi() {
    const uint32_t now_us = slate_platform_time_us();
    const MidiControlConsumer controls{this, accept_midi_control, reset_midi_source,
                                    observe_midi_action, observe_midi_short};
    MidiSysexConsumer sysex{this, accept_sysex, public_sysex::frame_group};
#if defined(SLATE_TIMING)
    if (!controls_.midi_paused(now_us)) slate::service_midi(midi_, now_us, &sysex, &controls);
#else
    slate::service_midi(midi_, now_us, &sysex, &controls);
#endif
    const enum slate_audio_output_state output_state = slate_platform_audio_state();
    if (output_state == SLATE_AUDIO_STOPPED || output_state == SLATE_AUDIO_FAULT_HELD)
        synthesis_.service_recovery_without_render(midi_, now_us);
}

void slate::ApplicationRuntime::midi_edit_routes(MidiEditRoute (&routes)[voice_allocation_timbre_count]) const {
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        const auto* const layout = synthesis_.active_controls(timbre)->modulation.layout;
        const auto engine_mask = static_cast<uint8_t>(
            layout == nullptr || synthesis_.binding_transition_active(timbre) ? 0 : layout->engine_mask);
        routes[timbre] = {timbre, engine_mask, synthesis_.receive_channel(timbre),
                          synthesis_.sound_incarnation(timbre),
                          synthesis_.receive_route_generation(timbre),
                          synthesis_.sequencer().phrase_identity(timbre)};
    }
}

void slate::ApplicationRuntime::synchronize_midi_edit_sources() {
    for (uint8_t index = 0; index < SLATE_MIDI_PORT_COUNT; ++index) {
        const auto port = static_cast<slate_midi_port>(index);
        slate_midi_capture_epoch epoch{};
        if (!slate_midi_capture_epoch_snapshot(port, &epoch)) continue;
        if (epoch.disabled) midi_edits_.reset_source(port, epoch.generation);
        else midi_edits_.synchronize_source(port, epoch.generation);
    }
}

bool slate::ApplicationRuntime::accept_midi_control(void* context, const slate_midi_event& event) {
    auto& app = *static_cast<ApplicationRuntime*>(context);
    if (app.presets_.accept_program_message(event, app.preset_service_context())) {
        app.sync_panel_feedback();
        app.midi_edits_.interrupt_pair(event.port, event.channel);
        return true;
    }
    if (event.kind == SLATE_MIDI_SYSTEM_RESET) app.presets_.reset_program_source(event.port, event.generation);
    if (app.midi_edits_.metrics().pending != 0 || app.midi_edits_.performance_metrics().pending != 0)
        app.synchronize_midi_edit_sources();
    MidiEditRoute routes[voice_allocation_timbre_count];
    app.midi_edit_routes(routes);
    const uint32_t channel_generation = app.synthesis_.receive_channel_generation(event.channel);
    const auto feeds_source = [&app, &event] {
        if (event.kind != SLATE_MIDI_CONTROL) return false;
        const auto controller = static_cast<uint8_t>(event.payload & SLATE_MIDI_DATA_MASK);
        for (uint8_t slot = 0; slot < modulation_assigned_cc_count; ++slot)
            if (app.synthesis_.assigned_cc(slot) == controller) return true;
        return false;
    };
    if (!app.presets_.startup_active())
        return app.midi_edits_.accept(event, routes, timbre_count, channel_generation,
                                     &app, capture_midi_acid_slot) && !feeds_source();
    const auto sound_pending = app.midi_edits_.metrics().pending;
    const auto performance_pending = app.midi_edits_.performance_metrics().pending;
    const bool consumed = app.midi_edits_.accept(event, routes, timbre_count, channel_generation,
                                                 &app, capture_midi_acid_slot);
    if (app.midi_edits_.metrics().pending != sound_pending ||
        (app.midi_edits_.performance_metrics().pending != performance_pending &&
         slate_parameters[app.midi_edits_.performance_edit(performance_pending).parameter].nrpn_span == 1))
        app.presets_.retire_startup(app.preset_finish_context());
    return consumed && !feeds_source();
}

void slate::ApplicationRuntime::observe_midi_action(void* context, const slate_midi_event& event) {
    auto& app = *static_cast<ApplicationRuntime*>(context);
    if (event.kind != SLATE_MIDI_CONTROL || event.priority != SLATE_MIDI_EVENT_PRIORITY_CONTROL)
        app.midi_edits_.interrupt_pair(event.port, event.channel);
    if (app.presets_.startup_active() && app.synthesis_.startup_midi_action(event))
        app.presets_.retire_startup(app.preset_finish_context());
}

bool slate::ApplicationRuntime::capture_midi_acid_slot(void* context, uint8_t timbre, uint8_t slot,
                                                        AcidSlotIdentity& identity) {
    return static_cast<ApplicationRuntime*>(context)->synthesis_.acid_slot_identity(timbre, slot, identity);
}

void slate::ApplicationRuntime::reset_midi_source(void* context, slate_midi_port port, uint32_t generation) {
    auto& app = *static_cast<ApplicationRuntime*>(context);
    app.midi_edits_.reset_source(port, generation);
    app.midi_tx_.retire_source(port, preset::midi_group_all);
    app.retire_public_source(port, preset::midi_group_all, true);
    app.presets_.reset_program_source(port, generation);
}

void slate::ApplicationRuntime::service_midi_edit() {
    if (midi_edits_.metrics().pending == 0 || bank_work_.edit_active()) return;
    // Edits stage only against published controls; a pending snapshot publishes at the next block.
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if (synthesis_.pending_controls(timbre) != nullptr) return;
    MidiEditTarget target{};
    UtilityFilterPrepared utility{};
    PreparedGain level{};
    bool ready = false;
    const auto refill = [this] { refill_audio(); };
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_MIDI_EDIT_RESOLVE)(readings_.foreground_overruns, refill, [&] {
        synchronize_midi_edit_sources();
        MidiEditRoute routes[voice_allocation_timbre_count];
        midi_edit_routes(routes);
        if (!midi_edits_.take_next(target, routes, timbre_count)) return;
        if (target.parameter == SLATE_PARAMETER_MORPH_AMOUNT) {
            ready = true;
            return;
        }
        // A frame field spans the frames of its bank as published now, so a bank edit sent first applies to it.
        const auto* active = synthesis_.active_controls(target.timbre);
        if (target.kind == MidiEditKind::cc && active != nullptr &&
            parameter_inactive(morph_.editable_view(target.timbre, *active), target.parameter, true)) return;
        const auto frames = active == nullptr ? uint8_t{0} : selected_bank_frames(
            engine_bank_fields(active->modulation.engine_id), active->prepared, target.parameter);
        if (frames != 0)
            target.value.discrete = 1 + slate_parameter_midi_grid_position(target.wire, target.wire_bits, frames - 1u);
        if (SynthesisRuntime::is_utility_parameter(target.parameter)) {
            if (morph_.blending(target.timbre)) {
                slate_parameter_value base_val{}, width_val{};
                if (morph_.read_authored_parameter(target.timbre, SLATE_PARAMETER_FILTER_UTILITY_BASE, base_val) &&
                    morph_.read_authored_parameter(target.timbre, SLATE_PARAMETER_FILTER_UTILITY_WIDTH, width_val)) {
                    UtilityFilterRequest request{base_val.continuous, width_val.continuous};
                    (target.parameter == SLATE_PARAMETER_FILTER_UTILITY_BASE ? request.base : request.width) =
                        target.value.continuous;
                    ready = utility.constrain(request);
                }
            } else {
                UtilityFilterRequest request{};
                ready = synthesis_.utility_request(
                    target.timbre, target.parameter, target.value.continuous, request) && utility.constrain(request);
            }
        } else if (target.parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL) {
            ready = prepare_output_gain(target.parameter, target.value.continuous, level);
        } else ready = true;
    });
    if (ready) {
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_MIDI_EDIT_APPLY)(readings_.foreground_overruns, refill, [&] {
            if (SynthesisRuntime::is_utility_parameter(target.parameter)) {
                (void)apply_midi_edit(target, &utility);
                return;
            }
            const auto status = apply_midi_edit(target, nullptr,
                target.parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL ? &level : nullptr);
            if (status == ControlStageStatus::bank_unresolved || status == ControlStageStatus::prepare_pending) {
                const auto admitted = begin_bank_edit(BankEditOwner::midi, target.timbre, target.parameter, target.value,
                                                      slate_platform_time_us(), 0, target);
                if (admitted != FatStatus::pending) {
                    bank_work_.reject_edit(admitted);
                    status_dirty_ = true;
                }
            }
        });
    }
}

slate::ControlStageStatus slate::ApplicationRuntime::apply_midi_edit(
    const MidiEditTarget& target, const UtilityFilterPrepared* utility, const PreparedGain* level,
    const WavetableSet* banks) {
    constexpr auto retired = ControlStageStatus::incompatible_pending;
    if (presets_.fenced_project(synthesis_)) return retired;
    const auto port = static_cast<slate_midi_port>(target.source.port);
    if (synthesis_.sound_incarnation(target.timbre) != target.binding_generation ||
        synthesis_.binding_transition_pending(target.timbre) ||
        !synthesis_.capture_matches_binding(target.timbre, target.source.capture_us) ||
        synthesis_.receive_route_generation(target.timbre) != target.route_generation ||
        !midi_.allows(target.source) ||
        !midi_capture_generation_current(midi_, port, target.source.generation)) return retired;
    const auto& active = *synthesis_.active_controls(target.timbre);
    if (target.parameter == SLATE_PARAMETER_MORPH_AMOUNT) {
        (void)morph_.set_target(target.timbre, target.value.continuous);
        record_midi_edit(target, ControlStageStatus::staged);
        return ControlStageStatus::staged;
    }
    if (!bank_enables(engine_bank_fields(active.modulation.engine_id), active.prepared, target.parameter)) return retired;
    const bool morph_blending = morph_.blending(target.timbre);
    if (morph_blending && slate_parameters[target.parameter].operation != SLATE_PARAMETER_OPERATION_ENGINE_SELECTION &&
        banks == nullptr &&
        engine_bank_slot(active.modulation.engine_id, target.parameter) == no_engine_bank) {
        const auto result = morph_.edit_authored_parameter(target.timbre, target.parameter, target.value, utility);
        record_midi_edit(target, result);
        return result;
    }
    const auto result = [&] {
#if defined(SLATE_TIMING)
        ForegroundProbe probe(SLATE_TIMING_MIDI_EDIT_STAGE);
#endif
        return synthesis_.set_parameter(target.timbre, target.parameter, target.value, utility, level, banks,
                                        banks ? 0 : stale_bank_lanes());
    }();
    if ((result == ControlStageStatus::staged || result == ControlStageStatus::unchanged) &&
        slate_parameters[target.parameter].operation != SLATE_PARAMETER_OPERATION_ENGINE_SELECTION) {
        (void)morph_.edit_authored_parameter(target.timbre, target.parameter, target.value, utility);
        morph_.sync_authored_utility(target.timbre, synthesis_);
    }
    record_midi_edit(target, result);
    return result;
}

void slate::ApplicationRuntime::record_midi_edit(const MidiEditTarget& target, ControlStageStatus result) {
#if defined(SLATE_TIMING)
    const auto port = static_cast<slate_midi_port>(target.source.port);
    if (result == ControlStageStatus::staged || result == ControlStageStatus::unchanged) {
        auto& status = readings_.midi_edits[port];
        status.completed = slate_saturating_increment(status.completed);
        auto& publication = midi_publications_[target.timbre];
        const auto* pending = synthesis_.pending_controls(target.timbre);
        if (result == ControlStageStatus::staged && pending != nullptr)
            publication = {pending->generation, target.source.capture_us, pending->modulation.engine_id,
                           target.source.port};
        else if (pending == nullptr)
            publication = {};
    }
#else
    (void)target;
    (void)result;
#endif
}

void slate::ApplicationRuntime::render_audio_block(void* context, slate_audio_frame* output, uint16_t frames,
                                                   bool& silent) {
    auto& application = *static_cast<ApplicationRuntime*>(context);
    const uint32_t block_start_us = slate_platform_time_us();
    if (application.presets_.adoption_pending())
        application.presets_.before_audio_render(block_start_us, application.preset_service_context());
    application.synthesis_.render_audio(application.midi_, output, frames, block_start_us, &application.midi_edits_,
                                        &silent);
#if defined(SLATE_TIMING)
    application.record_midi_publications(block_start_us);
#endif
}

void slate::ApplicationRuntime::sample_panel() {
    const uint32_t now_us = slate_platform_time_us();
    if (!elapsed(now_us, panel_sample_us_, SLATE_PANEL_SCAN_MS * SLATE_MICROSECONDS_PER_MILLISECOND)) return;
    panel_sample_us_ = now_us;
    if (!slate_platform_runtime_panel_sample(&raw_panel_)) {
        slate_diagnostics.platform_error = 1;
        return;
    }
    slate::normalize_panel(panel_, raw_panel_, now_us);
    if (!screensaver_.active && raw_panel_.buttons != 0) screensaver_.activity_us = now_us;
}

void slate::ApplicationRuntime::service_panel_event() {
    const uint32_t now_us = slate_platform_time_us();
    if (slate::acknowledge_panel_loss(panel_)) {
        screensaver_.wake_button = SLATE_PANEL_BUTTONS;
        presets_.cancel_active_confirm(preset_finish_context());
        sound_panel_.cancel_menu(&preset_operation_);
        presets_.cancel_panel(preset_finish_context(), config_revision_);
        sync_panel_feedback();
        status_dirty_ = true;
    }

    if (synthesis_.sound_edit_pending(sound_panel_.preset_timbre())) return;
    slate_panel_event event{};
    if (!slate::pop_panel_event(panel_, event)) return;
    const bool button = event.kind == SLATE_PANEL_BUTTON_EDGE;
    const bool released = button && event.value == SLATE_PANEL_RELEASED;
    if (screensaver_.active && released) return;
    screensaver_.activity_us = now_us;
    if (screensaver_.active) {
        if (button) screensaver_.wake_button = event.control;
        wake_display();
        return;
    }
    if (released && event.control == screensaver_.wake_button) {
        screensaver_.wake_button = SLATE_PANEL_BUTTONS;
        return;
    }
    accept_panel_event(event);
}

slate::PanelConfig slate::ApplicationRuntime::panel_config() {
    const auto usb_audio = slate_platform_usb_audio_mode();
    return {this,
        config_settings(),
        presets_.writing_started(storage_),
        PanelUsbAudioStatus{usb_audio.enabled != 0, usb_audio.reconnecting != 0, usb_audio.failed != 0},
        +[](void* context, const PatternPanelRequest& request, uint32_t now_us) {
            auto& app = *static_cast<ApplicationRuntime*>(context);
            return app.presets_.handle_pattern_panel_request(request, now_us, app.storage_activity(),
                                                             app.config_revision_, app.preset_finish_context());
        },
        +[](void* context, preset::Kind kind, uint8_t timbre, uint8_t resident_slot, PatternPanelStatus& status) {
            auto& app = *static_cast<ApplicationRuntime*>(context);
            return app.presets_.fill_pattern_panel_status(app.synthesis_, kind, timbre, resident_slot,
                                                          app.storage_.epoch(), status);
        },
        presets_.active_project(),
        {presets_.program_address(0), presets_.program_address(1)},
        bank_work_.panel_status(storage_, stale_bank_lanes()),
        +[](void* context, uint8_t timbre, uint32_t parameter, slate_parameter_value value, int8_t direction) {
            return static_cast<ApplicationRuntime*>(context)->begin_bank_edit(
                BankEditOwner::panel, timbre, parameter, value, slate_platform_time_us(), direction);
        },
        +[](void* context) { static_cast<ApplicationRuntime*>(context)->cancel_bank_edit(); },
        &preset_operation_,
        &morph_,
        true,
        presets_.config_dirty(config_revision_),
        &randomizer_,
        presets_.active()};
}

void slate::ApplicationRuntime::accept_panel_event(const slate_panel_event& event) {
    if (event.kind == SLATE_PANEL_ENCODER_DELTA)
        readings_.encoder_events = slate_saturating_increment(readings_.encoder_events);
    else readings_.button_events = slate_saturating_increment(readings_.button_events);
    const bool pressed = event.kind == SLATE_PANEL_BUTTON_EDGE && event.value == SLATE_PANEL_PRESSED;
    if (presets_.handle_panel_confirm_event(event, slate_platform_time_us(), config_revision_,
                                            midi_, midi_tx_, preset_finish_context())) {
        sync_panel_feedback();
        return;
    }
    if (presets_.fenced_project(synthesis_)) return;
    if (pressed || event.kind == SLATE_PANEL_ENCODER_DELTA)
        status_dirty_ |= sound_panel_.clear_program_result();
    const PanelEditObserver edit{this, +[](void* context) {
        auto& app = *static_cast<ApplicationRuntime*>(context);
        const auto finish_ctx = app.preset_finish_context();
        if (app.presets_.startup_active()) app.presets_.retire_startup(finish_ctx);
        app.presets_.invalidate_confirmation(slate_platform_time_us(), app.config_revision_,
                                             app.preset_source_context(), finish_ctx);
        app.sync_panel_feedback();
    }};
    const bool browsing = sound_panel_.browsing_presets();
    if (browsing && presets_.panel_media_epoch() != storage_.epoch()) {
        presets_.set_panel_media_epoch(storage_.epoch());
        sound_panel_.refresh_preset(&preset_operation_);
        presets_.cancel_panel(preset_finish_context(), config_revision_);
        sync_panel_feedback();
        status_dirty_ = true;
        if (event.control == SLATE_CONTROL_PUSH && event.kind == SLATE_PANEL_BUTTON_EDGE) return;
    }
    const PanelAction action = sound_panel_.accept(event, synthesis_, edit, panel_config());
    if (!browsing && sound_panel_.browsing_presets()) presets_.set_panel_media_epoch(storage_.epoch());
    presets_.cancel_panel(preset_finish_context(), config_revision_);
    sync_panel_feedback();
    if (action == PanelAction::none) return;
    status_dirty_ = true;
    if (action == PanelAction::panic) perform_panic();
    if (action == PanelAction::reset_audio_load_peak) slate::reset_audio_load_peak(producer_);
    if (action == PanelAction::usb_audio_apply) {
        slate_parameter_value choice{};
        choice.discrete = sound_panel_.usb_audio_choice();
        set_config_setting(0, SLATE_PARAMETER_SYSTEM_USB_AUDIO, choice, slate_platform_time_us());
    }
    if (action == PanelAction::maintenance) request_recovery(SLATE_RESET_MAINTENANCE);
}

void slate::ApplicationRuntime::submit_display_frame(const char* cells) {
    if (!slate::set_display_frame(display_, cells, display_cells)) slate_diagnostics.platform_error = 1;
}

void slate::ApplicationRuntime::set_screensaver(uint8_t timeout, uint32_t now_us) {
    if (screensaver_.timeout == timeout) return;
    screensaver_.timeout = timeout;
    screensaver_.activity_us = now_us;
    if (screensaver_.active) wake_display();
}

void slate::ApplicationRuntime::wake_display() {
    screensaver_.active = false;
    status_dirty_ = true;
    submit_display_frame(display_status_.cells);
}

void slate::ApplicationRuntime::update_screensaver(uint32_t now_us) {
    if (screensaver_.timeout == SLATE_PARAMETER_SYSTEM_SCREENSAVER_OFF) return;
    if (screensaver_.active) {
        const uint32_t steps = (now_us - screensaver_.frame_us) / screensaver_frame_us;
        if (steps == 0) return;
        screensaver_.frame_us += steps * screensaver_frame_us;
    } else {
        const uint32_t idle_us =
            screensaver_idle_minutes(screensaver_.timeout) * seconds_per_minute * SLATE_MICROSECONDS_PER_SECOND;
        if (!elapsed(now_us, screensaver_.activity_us, idle_us)) return;
        screensaver_.active = true;
        screensaver_.frame_us = now_us;
        screensaver_.random = now_us != 0u ? now_us : screensaver_seed_fallback;
        std::memset(screensaver_.cells, ' ', sizeof(screensaver_.cells));
    }
    advance_screensaver_rain(screensaver_.random, screensaver_.cells);
    submit_display_frame(screensaver_.cells);
}

void slate::ApplicationRuntime::service_display() {
    const uint32_t now_us = slate_platform_time_us();
    update_screensaver(now_us);
    if (!slate::service_display(display_, now_us)) slate_diagnostics.platform_error = 1;
}

#if defined(SLATE_TIMING)
bool slate::ApplicationRuntime::service_diagnostic_parameter(bool write, uint32_t now_us) {
    using Field = DiagnosticParameterField;
    using Result = DiagnosticParameterResult;
    const auto request = requested_diagnostic_parameter(diagnostic_midi_);
    const auto timbre = static_cast<uint8_t>(request.timbre);
    const auto parameter = request.parameter;
    slate_parameter_value value{};
    if (request.timbre < timbre_count && read_config_setting(timbre, parameter, value)) {
        auto reply = synthesis_.diagnostic_parameter(request, false);
        std::memcpy(&reply.words[static_cast<unsigned>(Field::value_bits)], &value.discrete, sizeof(value.discrete));
        if (write) std::memcpy(&value.discrete, &request.value_bits, sizeof(value.discrete));
        const bool valid = write ? set_config_setting(timbre, parameter, value, now_us) : request.value_bits == 0;
        reply.words[static_cast<unsigned>(Field::result)] = static_cast<uint32_t>(valid ? Result::success : Result::invalid);
        set_diagnostic_parameter_reply(diagnostic_midi_, reply);
        return true;
    }
    if (write && presets_.startup_active() && request.timbre < timbre_count && parameter < SLATE_PARAMETER_COUNT) {
        if (slate_parameters[parameter].type == SLATE_PARAMETER_CONTINUOUS)
            std::memcpy(&value.continuous, &request.value_bits, sizeof(value.continuous));
        else std::memcpy(&value.discrete, &request.value_bits, sizeof(value.discrete));
        if (slate_parameter_validate(parameter, value)) {
            if (parameter == SLATE_PARAMETER_TRANSPORT_COMMAND) {
                const auto command = static_cast<TransportCommand>(value.discrete);
                if (command == TransportCommand::start || command == TransportCommand::resume)
                    presets_.retire_startup(preset_finish_context());
            } else if (parameter != SLATE_PARAMETER_TRANSPORT_STATUS && parameter != SLATE_PARAMETER_LINEAR_LENGTH &&
                       parameter != SLATE_PARAMETER_OUTPUT_MASTER_GAIN) {
                const auto probe = synthesis_.diagnostic_parameter({timbre, parameter, 0}, false);
                if (parameter == SLATE_PARAMETER_LINEAR_CAPTURE_ACTION ||
                    probe.words[static_cast<unsigned>(Field::result)] == static_cast<uint32_t>(Result::success))
                    presets_.retire_startup(preset_finish_context());
            }
        }
    }
    if (write && !parameter_utility_ready_ &&
        synthesis_.prepare_diagnostic_utility(request, parameter_utility_, parameter_generation_)) {
        parameter_utility_ready_ = true;
        return false;
    }
    set_diagnostic_parameter_reply(diagnostic_midi_, synthesis_.diagnostic_parameter(
        request, write, parameter_utility_ready_ ? &parameter_utility_ : nullptr, parameter_generation_, now_us));
    return true;
}

void slate::ApplicationRuntime::record_midi_publications(uint32_t block_start_us) {
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        auto& publication = midi_publications_[timbre];
        if (publication.generation == 0) continue;
        const auto* active = synthesis_.active_controls(timbre);
        if (active->generation == publication.generation &&
            active->modulation.engine_id == publication.engine) {
            auto& status = readings_.midi_edits[publication.port];
            status.published = slate_saturating_increment(status.published);
            const uint32_t latency_us = block_start_us - publication.capture_us;
            if (latency_us > status.max_publish_us) status.max_publish_us = latency_us;
        } else {
            const auto* pending = synthesis_.pending_controls(timbre);
            if (pending != nullptr && pending->binding_successor &&
                pending->generation == publication.generation) continue;
        }
        publication = {};
    }
}

void slate::ApplicationRuntime::service_diagnostics() {
    const uint32_t now_us = slate_platform_time_us();
    if (elapsed(now_us, stack_scan_us_, stack_scan_interval_us)) {
        stack_scan_us_ = now_us;
        readings_.stack_high_water_bytes = slate_platform_stack_usage_step(&stack_scan_);
        return;
    }
    storage_fixture_.service(storage_fixture_media(), now_us);
    const bool reply_idle = slate::diagnostic_transfer(diagnostic_midi_) == slate::DiagnosticTransfer::idle;
    slate::service_diagnostic_reply(diagnostic_midi_, midi_, midi_tx_, now_us);
    if (slate::diagnostic_transfer(diagnostic_midi_) != slate::DiagnosticTransfer::requested) {
        parameter_utility_ready_ = false;
        if (reply_idle) synthesis_.service_workload_fixture();
        return;
    }
    const DiagnosticOperation requested = slate::requested_diagnostic_operation(diagnostic_midi_);
    if (requested == DiagnosticOperation::output_tone) {
        const auto request = requested_diagnostic_parameter(diagnostic_midi_);
        float peak;
        std::memcpy(&peak, &request.value_bits, sizeof(peak));
        const bool accepted = synthesis_.set_output_tone(request.timbre, request.parameter, peak);
        set_diagnostic_tone_reply(diagnostic_midi_, accepted, synthesis_.output_tone_peak(0), synthesis_.output_tone_peak(1));
    }
    const bool workload_requested = requested >= DiagnosticOperation::workload_neutral &&
        requested <= DiagnosticOperation::workload_alternate;
    if (workload_requested)
        static_cast<void>(synthesis_.begin_workload_fixture(requested));
    if (diagnostic_reply_needs_status(diagnostic_midi_)) {
        slate::sample_status(readings_, midi_, panel_, producer_);
        sample_synthesis_status();
        readings_.output_safety = synthesis_.output_safety_counters();
        readings_.filter_state_resets = timing_filter_resets();
    }
    if (requested == DiagnosticOperation::workload_status)
        synthesis_.workload_status(readings_.workload);
    if (requested >= DiagnosticOperation::msc_status && requested <= DiagnosticOperation::preset_capture_b)
        report_storage_fixture(requested, now_us);
    if (requested == DiagnosticOperation::midi_edit_status) {
        const auto metrics = midi_edits_.metrics();
        readings_.midi_edit_queue_high_water = metrics.high_water;
        readings_.midi_edit_overflow = metrics.dropped;
        const auto performance = midi_edits_.performance_metrics();
        readings_.midi_performance_edit_queue_high_water = performance.high_water;
        readings_.midi_performance_edit_overflow = performance.dropped;
        readings_.midi_performance_edit_pending = performance.pending;
        for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
            const auto applied = synthesis_.performance_edit_metrics(port);
            readings_.midi_tx[port] = midi_tx_.metrics(static_cast<slate_midi_port>(port));
            readings_.midi_edits[port].performance_completed = applied.completed;
            readings_.midi_edits[port].performance_max_accept_us = applied.max_accept_us;
        }
    }
    if ((requested == DiagnosticOperation::parameter_read || requested == DiagnosticOperation::parameter_write) &&
        !service_diagnostic_parameter(requested == DiagnosticOperation::parameter_write, now_us)) return;
    if (diagnostic_program_operation(requested)) {
        const uint8_t timbre = requested == DiagnosticOperation::program_state_a ? 0 : 1;
        const auto& active = *synthesis_.active_controls(timbre);
        const auto page = requested_diagnostic_program_page(diagnostic_midi_);
        constexpr auto page_size = diagnostic_format::program_values_per_page;
        const auto first = page * page_size;
        const uint32_t total = active.modulation.layout != nullptr ? active.modulation.layout->count : 0;
        const auto remaining = first < total ? total - first : 0;
        const auto count = remaining < page_size ? remaining : page_size;
        FatStatus status{};
        uint8_t project{}, mask{};
        uint16_t slot{};
        presets_.diagnostic_program_state(sound_panel_.program_change_status(), status, project, slot, mask);
        const uint32_t header[diagnostic_program_header_words] = {diagnostic_format::program_state_tag,
            static_cast<uint32_t>(status), project,
            slot, mask, static_cast<uint32_t>(synthesis_.bound_engine(timbre)),
            synthesis_.sound_incarnation(timbre), static_cast<uint32_t>(active.generation),
            total, page, count};
        set_diagnostic_program_state(diagnostic_midi_, header, count ? active.values + first : nullptr,
                                     static_cast<uint16_t>(count));
    }
    slate::DiagnosticOperation operation{};
    if (!slate::begin_diagnostic_reply(diagnostic_midi_, readings_, now_us, operation)) return;
    parameter_utility_ready_ = false;
    controls_.accept_diagnostic_operation(operation, now_us);
}

slate::StorageFixture::Media slate::ApplicationRuntime::storage_fixture_media() {
    return {msc_, storage_, storage_job_, presets_};
}

void slate::ApplicationRuntime::report_storage_fixture(DiagnosticOperation operation, uint32_t now_us) {
    const auto media = storage_fixture_media();
    const auto live = storage_fixture_.admit(operation, requested_diagnostic_msc(diagnostic_midi_), media, now_us);
    if (live.active)
        storage_fixture_.live_admitted(live.capture ? save_preset(live.kind, live.timbre, live.address) :
                                       recall_musical_preset(live.kind, live.timbre, live.address, now_us, true),
                                       media, now_us);
    uint8_t dirty = musical_preset_dirty(preset::Kind::project) ? timbre_bit(timbre_count) : 0;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if (musical_preset_dirty(preset::Kind::program, timbre)) dirty |= timbre_bit(timbre);
    storage_fixture_.report(diagnostic_midi_, media, dirty);
}
#endif

void slate::ApplicationRuntime::sample_synthesis_status() {
    TimbreRuntimeStatus* const timbres[direct_midi_timbre_count] = {
        &readings_.timbre_a, &readings_.timbre_b};
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        TimbreRuntimeStatus& status = *timbres[timbre];
        const DirectInputMetrics input = synthesis_.input_metrics(timbre);
        status.engine = static_cast<uint32_t>(synthesis_.bound_engine(timbre));
        status.members = synthesis_.member_count(timbre);
        status.held = input.held_count;
        status.selected_key = input.has_selection ? input.selected_raw_key : telemetry_no_selected_key;
        status.rejections = input.rejection_count;
        status.input_loss = input.input_loss_count;
        const ControlSnapshot* const controls = synthesis_.active_controls(timbre);
        status.control_generation = controls == nullptr ? 0 :
                                    static_cast<uint32_t>(controls->generation);
        pack_synthesis_telemetry(status, input.has_selection ? input.selected_raw_key : 0);
    }
    pack_synthesis_rejections(readings_);
}

void slate::ApplicationRuntime::service_status() {
    sync_panel_feedback();
    const uint32_t now_us = slate_platform_time_us();
    if (!status_dirty_ && !elapsed(now_us, status_sample_us_, status_refresh_us)) return;
    status_sample_us_ = now_us;
    uint64_t panel_generation = 0;
    bool panel_dirty = false;
    {
#if defined(SLATE_TIMING)
        ForegroundProbe probe(SLATE_TIMING_STATUS_SAMPLE);
#endif
        readings_.storage_status = static_cast<uint32_t>(storage_.status());
        readings_.storage_epoch = storage_.epoch();
        readings_.storage_entries = storage_.scanned();
        panel_generation = sound_panel_.control_generation(synthesis_);
        panel_dirty = status_dirty_ || sound_panel_.show_performance() || sound_panel_.show_usb_audio() ||
                      panel_generation != panel_control_generation_;
    }
    const bool show_status = sound_panel_.show_status();
    if (!show_status && panel_dirty && !panel_render_prepared_) {
        const auto preparation = sound_panel_.prepare_render(synthesis_, panel_config());
        if (preparation != RenderPreparation::none) {
            panel_render_prepared_ = preparation == RenderPreparation::checked;
            status_dirty_ = true;
            return;
        }
    }
    panel_render_prepared_ = false;
    if (show_status || panel_dirty) {
#if defined(SLATE_TIMING)
        ForegroundProbe probe(SLATE_TIMING_STATUS_RENDER);
#endif
        if (show_status) slate::set_audio_load_status(display_status_, slate::audio_producer_metrics(producer_).load);
        else sound_panel_.render(display_status_, synthesis_, panel_config());
    }
    status_frame_pending_ = show_status || panel_dirty;
    panel_control_generation_ = panel_generation;
    status_dirty_ = false;
    slate_diagnostics.foreground_ticks = slate_saturating_increment(slate_diagnostics.foreground_ticks);
}

void slate::ApplicationRuntime::submit_status_frame() {
#if defined(SLATE_TIMING)
    ForegroundProbe probe(SLATE_TIMING_STATUS_FRAME);
#endif
    status_frame_pending_ = false;
    sound_panel_.render_program_change(display_status_, synthesis_);
    if (!screensaver_.active) submit_display_frame(display_status_.cells);
}

void slate::ApplicationRuntime::foreground_iteration() {
    if (reset_request_ != SLATE_RESET_NONE) {
        const auto state = slate_platform_audio_service_stop();
        if (state == SLATE_AUDIO_STOPPED || state == SLATE_AUDIO_FAULT_HELD) {
            const auto command = reset_request_;
            reset_request_ = SLATE_RESET_NONE;
            if (command == restart_synth_request) slate_platform_reset();
            if (!slate_platform_request_reset(command)) slate_diagnostics.platform_error = 1;
        }
        return;
    }
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_USB)(readings_.foreground_overruns, [this] { refill_audio(); }, [this] { service_usb(); });
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
        [this] {
            const auto now_us = slate_platform_time_us();
#if defined(SLATE_TIMING)
            timing_host_service_arrival(now_us);
            ForegroundProbe probe(SLATE_TIMING_HOST_CONTROLLER);
#endif
            msc_.step(now_us);
        });
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
        [this] {
            presets_.cancel_panel(preset_finish_context(), config_revision_);
            sync_panel_feedback();
            storage_.step(msc_, slate_platform_time_us());
        });
    if (storage_job_.active())
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
            [this] { storage_job_.step(storage_, slate_platform_time_us()); });
    if (wavetable_residency_.status() == FatStatus::pending)
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
            [this] { wavetable_residency_.step(storage_, slate_platform_time_us()); });
    if (wavetable_residency_.retiring() && synthesis_.banks_settled()) {
        wavetable_residency_.release_retired();
        if (!morph_.b_banks_distinct(0) && !morph_.b_banks_distinct(1) && wavetable_residency_.morph_holding())
            wavetable_residency_.release_morph();
    }
    if (bank_work_.edit_active())
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
            [this] { service_bank_edit(slate_platform_time_us()); });
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
        [this] {
            service_morph_banks(slate_platform_time_us());
            (void)morph_.step_foreground(synthesis_, wavetable_residency_, slate_platform_time_us());
        });
    if (randomizer_.active())
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
            [this] { status_dirty_ |= randomizer_.step_foreground(synthesis_, morph_) && !randomizer_.active(); });
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
        [this] { service_bank_browse(slate_platform_time_us()); });
    if (presets_.audition_restore_needed(preset_operation_, preset_source_context(), storage_.epoch(),
                                         sound_panel_.browsing_presets()) ||
        (sound_panel_.browsing_presets() &&
         (sound_panel_.preset_request() != PresetRequest::none || presets_.panel_media_epoch() != storage_.epoch())))
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
            [this] {
                const auto ctx = preset_service_context();
                if (!presets_.service_audition_restore(ctx)) presets_.service_browser(slate_platform_time_us(), ctx);
                sync_panel_feedback();
            });
    if ((musical_preset_active() || presets_.has_pending_project_reads()) && !presets_.startup_active())
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
            [this] { service_presets(slate_platform_time_us()); });
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_MIDI_INPUT)(readings_.foreground_overruns, [this] { refill_audio(); },
        [this] { service_midi(); });
    if (!presets_.midi_recalls_empty())
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns,
            [this] { refill_audio(); }, [this] {
                presets_.service_midi_recalls(slate_platform_time_us(), preset_service_context());
                sync_panel_feedback();
            });
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_MIDI_PUBLIC)(readings_.foreground_overruns, [this] { refill_audio(); },
        [this] { service_public_midi(slate_platform_time_us()); });
    if (reset_request_ != SLATE_RESET_NONE) return;
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_MIDI_TRANSMIT)(readings_.foreground_overruns, [this] { refill_audio(); },
        [this] {
            transmit_generated();
            midi_tx_.service(midi_, slate_platform_time_us());
        });
    service_midi_edit();
#if defined(SLATE_TIMING)
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_DIAGNOSTICS)(readings_.foreground_overruns, [this] { refill_audio(); }, [this] { service_diagnostics(); });
#endif
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_PANEL)(readings_.foreground_overruns, [this] { refill_audio(); }, [this] { sample_panel(); });
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_PANEL)(readings_.foreground_overruns, [this] { refill_audio(); }, [this] { service_panel_event(); });
    if (sound_panel_.edit_pending())
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_PANEL)(readings_.foreground_overruns, [this] { refill_audio(); },
            [this] { sound_panel_.apply_pending_edit(synthesis_, panel_config()); });
    if (reset_request_ != SLATE_RESET_NONE) return;
    if (presets_.startup_active())
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_HOST)(readings_.foreground_overruns, [this] { refill_audio(); },
            [this] {
                const auto now_us = slate_platform_time_us();
                if (sound_panel_.requesting_preset_load(preset_operation_))
                    presets_.service_browser(now_us, preset_service_context());
                sync_panel_feedback();
                if (presets_.startup_active()) service_presets(now_us);
            });
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_DISPLAY)(readings_.foreground_overruns, [this] { refill_audio(); }, [this] { service_display(); });
    slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_STATUS)(readings_.foreground_overruns, [this] { refill_audio(); }, [this] { service_status(); });
    if (status_frame_pending_)
        slate::service_slice SLATE_SERVICE_SCOPE(SLATE_TIMING_STATUS)(readings_.foreground_overruns, [this] { refill_audio(); },
            [this] { submit_status_frame(); });
}

void slate::ApplicationRuntime::transmit_generated() {
    if (generated_midi_.consume_loss()) midi_tx_.retire_generated();
    GeneratedMessage message{};
    while (generated_midi_.take(message)) midi_tx_.accept_generated(message);
}
