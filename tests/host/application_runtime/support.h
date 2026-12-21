/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_APPLICATION_RUNTIME_TEST_SUPPORT_H
#define SLATE_APPLICATION_RUNTIME_TEST_SUPPORT_H
#include "noreturn_boundary.h"
#include "application_runtime.h"
#include "editor_catalog.h"
#include "control_test_support.h"
#include "fm_algorithms.h"
#include "fm_ratios.h"
#include "audio_block_timing.h"
#include "synthesis_runtime.h"
#include "control_preparation.h"
#include "parameter_controls.h"
#include "cycles.h"
#include "diagnostics.h"
#include "display.h"
#include "interrupts.h"
#include "midi_capture.h"
#include "fat32_test_device.h"
#include "wavetable_bank_file.h"
#include "wavetable_test_banks.h"
#include "panel.h"
#include "panel_controls.h"
#include "timebase.h"
#include "timing.h"
#include "usb_device.h"
#include <utility>
#include <cstdio>
#include <cstdlib>
#include "reset_contract.h"
#include <cassert>
#include <array>
#include <cstring>
#include <string>
#include <type_traits>
#include <initializer_list>
#include <vector>
#include <optional>
#include "host_test.h"
#include "panel_timing.h"
#include "panel_decode.h"
#include <algorithm>

// No button pressed, every encoder at its rest phase.
constexpr slate_runtime_panel_sample resting_panel() {
    slate_runtime_panel_sample sample{};
    for (auto& encoder : sample.encoders) encoder = slate::encoder_phase_mask;
    return sample;
}

// Faked platform state. reset_fixture() restores every field before each test.
struct FakePlatform {
    bool display_initialization_succeeds = true;
    bool panel_sample_succeeds = true;
    slate_runtime_panel_sample panel_sample = resting_panel();
    bool usb_initialization_succeeds = true;
    bool audio_start_succeeds = true;
    bool audio_stop_ready = true;
    enum slate_audio_output_state audio_output_state = SLATE_AUDIO_STOPPED;
    uint32_t panel_initializations = 0;
    uint32_t usb_initializations = 0;
    uint32_t midi_capture_initializations = 0;
    uint32_t midi_capture_status_reads = 0;
    uint32_t midi_capture_epoch_reads = 0;
    uint32_t capture_generation[SLATE_MIDI_PORT_COUNT]{};
    bool capture_rx_enabled[SLATE_MIDI_PORT_COUNT]{};
    slate::BoundedQueue<slate_midi_capture, 4> midi_capture_records[SLATE_MIDI_PORT_COUNT]{};
    bool capture_disabled = false;
    bool midi_capture_initialized = false;
    uint32_t current_time_us = 100;
    char displayed_cells[SLATE_DISPLAY_ROWS * SLATE_DISPLAY_COLUMNS]{};
    uint32_t display_cursor = 0;
    bool display_glyph_memory = false;
    uint32_t reset_command = SLATE_RESET_NONE;
    uint32_t platform_resets = 0;
    bool trap_platform_reset = false;
    slate::test::NoreturnBoundary platform_reset_boundary{};
    uint32_t host_steps = 0;
    std::vector<uint8_t> din_output, usb_output;
    struct slate_usb_audio_mode usb_audio_mode{};
};
extern FakePlatform fake;
void reset_fixture();


namespace slate {
struct KernelStateProbe {
    static BlockHandoff& handoff(SynthesisRuntime& runtime) { return runtime; }
    static ControlPublication& controls(SynthesisRuntime& runtime) { return runtime.controls; }
    static SynthesisKernel& kernel(SynthesisRuntime& runtime) { return runtime.kernel_; }
    static const void* timbre_state(const SynthesisKernel& kernel, uint8_t timbre) {
        return kernel.timbres_[timbre].active_state();
    }
    static void substitute_engine_operations(SynthesisKernel& kernel, uint8_t timbre,
                                              const EngineRegistryEntry& entry) {
        kernel.timbres_[timbre].entry = &entry;
    }
};
struct ApplicationRuntimeTestAccess {
    static SynthesisRuntime& synthesis(ApplicationRuntime& application) { return application.synthesis_; }
    static const EuclideanStaging& euclidean_staging(const ApplicationRuntime& application) {
        return application.euclidean_staging_;
    }
    static uint8_t active_project(const ApplicationRuntime& application) { return application.presets_.active_project(); }
    static uint32_t queued_recalls(const ApplicationRuntime& application) {
        return application.presets_.queued_recalls();
    }
    static bool preset_active(const ApplicationRuntime& application) { return application.musical_preset_active(); }
    static void panic(ApplicationRuntime& application) { application.perform_panic(); }
    static void refill_audio(ApplicationRuntime& application) { application.refill_audio(); }
    static const WavetableResidency& residency(const ApplicationRuntime& application) {
        return application.wavetable_residency_;
    }
    static bool bank_edit_active(const ApplicationRuntime& application) { return application.bank_work_.edit_active(); }
    static bool bank_directory_known(const ApplicationRuntime& application) {
        return application.bank_work_.pages().known(application.storage_) && !application.bank_work_.browsing();
    }
    static FatStatus bank_result(const ApplicationRuntime& application) { return application.bank_work_.edit().result; }
    static bool catalog_active(const ApplicationRuntime& application) { return application.catalog_.active(); }
    static bool reading_asset_page(const ApplicationRuntime& application) {
        return application.catalog_.active() && application.bank_work_.pages().status() == FatStatus::pending;
    }
    static bool bank_browsing(const ApplicationRuntime& application) { return application.bank_work_.browsing(); }
    static bool loading_banks(const ApplicationRuntime& application) {
        return application.presets_.phase() == PresetLifecycle::Phase::load_banks;
    }
    static void preset_step(ApplicationRuntime& application, fat32_test::Device& disk) {
        const auto ctx = application.preset_service_context();
        application.presets_.cancel_panel(ctx.finish(), ctx.config_revision);
        application.storage_.step(disk, fake.current_time_us);
        application.storage_job_.step(application.storage_, fake.current_time_us);
        if (application.wavetable_residency_.status() == FatStatus::pending)
            application.wavetable_residency_.step(application.storage_, fake.current_time_us);
        if (application.wavetable_residency_.retiring() &&
            application.synthesis_.banks_settled())
            application.wavetable_residency_.release_retired();
        application.service_bank_edit(fake.current_time_us);
        application.service_bank_browse(fake.current_time_us);
        if (!application.presets_.service_audition_restore(ctx))
            application.presets_.service_browser(fake.current_time_us, ctx);
        application.sync_panel_feedback();
        if (application.presets_.active() || application.presets_.has_pending_project_reads())
            application.service_presets(fake.current_time_us);
        application.presets_.service_midi_recalls(fake.current_time_us, ctx);
        application.service_morph_banks(fake.current_time_us);
        (void)application.morph_.step_foreground(application.synthesis_, application.wavetable_residency_,
                                                  slate_platform_time_us());
        application.sync_panel_feedback();
    }
    static const PresetMorph& morph(const ApplicationRuntime& application) { return application.morph_; }
    static PresetMorph& edit_morph(ApplicationRuntime& application) { return application.morph_; }
    static ProgramRandomizer& randomizer(ApplicationRuntime& application) { return application.randomizer_; }
    static preset::CatalogAddress program_address(const ApplicationRuntime& application, uint8_t timbre) {
        return application.presets_.program_address(timbre);
    }
    static const char* sound_name(const ApplicationRuntime& application, uint8_t timbre) {
        return application.presets_.sound_name(timbre).text;
    }
    static PanelConfig panel_config(ApplicationRuntime& application) { return application.panel_config(); }
    static FatStatus begin_engine_change(ApplicationRuntime& application, uint8_t timbre, slate_parameter_value choice) {
        return application.begin_bank_edit(BankEditOwner::sysex, timbre,
                                           SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE, choice, fake.current_time_us);
    }
    // Pattern operations address a kind's resident: an ACID working slot, or resident 0 for a timbre's LINEAR phrase.
    static FatStatus load_pattern(ApplicationRuntime& application, preset::Kind kind, uint8_t timbre, uint8_t resident_slot,
                                  preset::CatalogAddress catalog, uint32_t now_us, bool confirmed) {
        return application.presets_.start_pattern_operation(PresetLifecycle::PatternOperation::load, kind, timbre,
                                                            resident_slot, catalog, nullptr, now_us, confirmed,
                                                            application.storage_activity(), application.config_revision_,
                                                            application.preset_finish_context());
    }
    static FatStatus save_pattern(ApplicationRuntime& application, preset::Kind kind, uint8_t timbre, uint8_t resident_slot,
                                  uint32_t now_us) {
        return application.presets_.start_pattern_operation(PresetLifecycle::PatternOperation::save, kind, timbre,
                                                            resident_slot, {}, nullptr, now_us, true,
                                                            application.storage_activity(), application.config_revision_,
                                                            application.preset_finish_context());
    }
    static FatStatus save_pattern_as(ApplicationRuntime& application, preset::Kind kind, uint8_t timbre,
                                     uint8_t resident_slot, preset::CatalogAddress catalog, const char* name,
                                     uint32_t now_us, bool confirmed) {
        return application.presets_.start_pattern_operation(PresetLifecycle::PatternOperation::save_as, kind, timbre,
                                                            resident_slot, catalog, name, now_us, confirmed,
                                                            application.storage_activity(), application.config_revision_,
                                                            application.preset_finish_context());
    }
    static FatStatus rename_pattern(ApplicationRuntime& application, preset::Kind kind, preset::CatalogAddress catalog,
                                    const char* name, uint32_t now_us, bool confirmed) {
        return application.presets_.start_pattern_operation(PresetLifecycle::PatternOperation::rename, kind, 0, 0,
                                                            catalog, name, now_us, confirmed,
                                                            application.storage_activity(), application.config_revision_,
                                                            application.preset_finish_context());
    }
    static FatStatus delete_pattern(ApplicationRuntime& application, preset::Kind kind, preset::CatalogAddress catalog,
                                    uint32_t now_us, bool confirmed) {
        return application.presets_.start_pattern_operation(PresetLifecycle::PatternOperation::erase, kind, 0, 0,
                                                            catalog, nullptr, now_us, confirmed,
                                                            application.storage_activity(), application.config_revision_,
                                                            application.preset_finish_context());
    }
    static bool pattern_source_status(const ApplicationRuntime& application, preset::Kind kind, uint8_t timbre,
                                      uint8_t resident_slot, PresetLifecycle::PatternSourceStatus& status) {
        return application.presets_.pattern_source_status(application.synthesis_, kind, timbre, resident_slot,
                                                          application.storage_.epoch(), status);
    }
    static void cancel_bank_edit(ApplicationRuntime& application) { application.cancel_bank_edit(); }
    static void service_bank_edit(ApplicationRuntime& application) { application.service_bank_edit(fake.current_time_us); }
    // Runs the slices of an engine change that needs no bank, up to the publication it waits for.
    static void stage_engine_edit(ApplicationRuntime& application) {
        const auto& edit = application.bank_work_.edit();
        for (bool waiting = false; !waiting && edit.active() && !edit.loads_banks;) {
            waiting = application.synthesis_.pending_controls(edit.timbre) != nullptr;
            application.service_bank_edit(fake.current_time_us);
        }
    }
    static bool sequence_transition_active(const ApplicationRuntime& application) {
        return application.presets_.phase() == PresetLifecycle::Phase::prepare_sequence ||
               application.presets_.phase() == PresetLifecycle::Phase::rollback_sequence;
    }
    static uint8_t staged_acid_payloads(const ApplicationRuntime& application) {
        return application.presets_.staged_acid_payloads();
    }
    static void fail_preset(ApplicationRuntime& application, FatStatus result) {
        application.presets_.finish(result, application.preset_finish_context());
    }
    static bool startup_active(const ApplicationRuntime& application) {
        return application.presets_.startup_active();
    }
    static bool config_transfer_pending(const ApplicationRuntime& application) {
        return application.presets_.config_transfer() != PresetLifecycle::ConfigTransfer::none;
    }
    static bool reading_startup_config(const ApplicationRuntime& application) {
        return application.presets_.phase() == PresetLifecycle::Phase::config_read;
    }
    static bool reading_startup_performance(const ApplicationRuntime& application) {
        return application.presets_.phase() == PresetLifecycle::Phase::read;
    }
    static void panel_event(ApplicationRuntime& application, const slate_panel_event& event) {
        application.accept_panel_event(event);
        application.sound_panel_.apply_pending_edit(application.synthesis_, application.panel_config());
        service_display(application);
    }
    static void service_panel(ApplicationRuntime& application) {
        application.sample_panel();
        application.service_panel_event();
        application.sound_panel_.apply_pending_edit(application.synthesis_, application.panel_config());
        service_display(application);
    }
    static bool submit_panel(ApplicationRuntime& application, const slate_panel_event& event) {
        return slate::submit_panel_event(application.panel_, event);
    }
    static uint32_t drain_panel(ApplicationRuntime& application) {
        uint32_t drained = 0;
        for (slate_panel_event event{}; slate::pop_panel_event(application.panel_, event);) ++drained;
        return drained;
    }
    static void sample_panel(ApplicationRuntime& application) { application.sample_panel(); }
    static PanelServiceMetrics panel_metrics(const ApplicationRuntime& application) {
        return slate::panel_service_metrics(application.panel_);
    }
    // Runs display slices until the submitted frame is on the LCD; each slice transmits one byte.
    static void service_display(ApplicationRuntime& application) {
        constexpr uint32_t glyph_upload_slices = SLATE_DISPLAY_GLYPH_COUNT * (1u + SLATE_DISPLAY_GLYPH_ROWS);
        constexpr uint32_t frame_slices = glyph_upload_slices + 2u * display_cells + 1u;
        for (uint32_t slice = 0; slice < frame_slices; ++slice) application.service_display();
    }
    static void foreground(ApplicationRuntime& application) { application.foreground_iteration(); }
    static SoundPanel& panel(ApplicationRuntime& application) { return application.sound_panel_; }
    static PresetOperation& operation(ApplicationRuntime& application) { return application.preset_operation_; }
    static bool writing_preset(const ApplicationRuntime& application) {
        return application.presets_.phase() == PresetLifecycle::Phase::write;
    }
    static const preset::Candidate& preset_candidate(const ApplicationRuntime& application) {
        return application.presets_.candidate();
    }
    static FatStatus media_status(const ApplicationRuntime& application) { return application.storage_.status(); }
    static void service_midi_input(ApplicationRuntime& application) { application.service_midi(); }
    static void service_public(ApplicationRuntime& application) { application.service_public_midi(fake.current_time_us); }
    static void service_tx(ApplicationRuntime& application) { application.midi_tx_.service(application.midi_, fake.current_time_us); }
    static void service_preset(ApplicationRuntime& application) {
        if (application.presets_.active()) application.service_presets(fake.current_time_us);
    }
    static void service_midi_edit(ApplicationRuntime& application) { application.service_midi_edit(); }
    static void service_midi(ApplicationRuntime& application) {
        application.service_midi();
        application.service_midi_edit();
    }
    static MidiEditMetrics midi_edit_metrics(const ApplicationRuntime& application) {
        return application.midi_edits_.metrics();
    }
    static MidiEditMetrics performance_edit_metrics(const ApplicationRuntime& application) {
        return application.midi_edits_.performance_metrics();
    }
    static void render_audio(ApplicationRuntime& application, slate_audio_frame* output,
                             uint16_t frames) {
        bool silent = false;
        application.render_audio_block(&application, output, frames, silent);
    }
    static void render_panel(ApplicationRuntime& application, ApplicationStatus& output) {
        application.sound_panel_.render(output, application.synthesis_, application.panel_config());
        application.sound_panel_.render_program_change(output, application.synthesis_);
    }
#if defined(SLATE_TIMING)
    static void diagnostics(ApplicationRuntime& application) { application.service_diagnostics(); }
#endif
    static void service_status(ApplicationRuntime& application) {
        constexpr int preparation_limit = 1 + SLATE_PANEL_ENCODERS + 1;
        for (int call = 0; call <= preparation_limit && !application.status_frame_pending_; ++call)
            application.service_status();
        if (application.status_frame_pending_) application.submit_status_frame();
        service_display(application);
    }
    static void open_sound_editor(ApplicationRuntime& application) {
        if (application.sound_panel_.show_status()) {
            const slate_panel_event event{
                0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0};
            assert(application.sound_panel_.accept(event, application.synthesis_) == PanelAction::redraw);
        }
        application.status_dirty_ = true;
        service_status(application);
    }
};

}  // namespace slate

namespace {
using namespace slate;
using namespace slate::public_sysex;
using slate::preset::Kind;
using slate::preset::MidiGroup;
using slate::test::BankFile;
using Access = slate::ApplicationRuntimeTestAccess;

// An application with the morph storage that the firmware places outside it.
struct MorphStorage {
    MorphStore store{};
    preset::Candidate candidate{};
};
struct TestApplication : private MorphStorage, public ApplicationRuntime {
    explicit TestApplication(SynthesisRuntime& synthesis) : ApplicationRuntime{synthesis, store, candidate} {}
};

// A queued capture record's time: the given time, or the next fake clock tick.
using CaptureTime = std::optional<uint32_t>;

inline void push_capture(slate_midi_port port, CaptureTime at, std::initializer_list<uint8_t> bytes) {
    slate_midi_capture record{at ? *at : fake.current_time_us++, fake.capture_generation[port], {}};
    assert(bytes.size() <= sizeof(record.bytes));
    std::copy(bytes.begin(), bytes.end(), record.bytes);
    assert(fake.midi_capture_records[port].try_push(record));
}

inline void poll_midi_input(ApplicationRuntime& application, unsigned polls) {
    for (unsigned poll = 0; poll < polls; ++poll) Access::service_midi_input(application);
}

inline uint8_t usb_cin(uint8_t status) { return static_cast<uint8_t>(status >> 4); }

// DIN delivers each byte before the next arrives; USB delivers the packet whole.
// Fills the panel queue, then overflows it with one physical encoder detent, as a burst of input does.
inline void lose_panel_input(ApplicationRuntime& application) {
    constexpr slate_panel_event queued{0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_RELEASED, 0};
    const uint32_t loss = Access::panel_metrics(application).loss;
    while (Access::submit_panel(application, queued)) {}
    for (const uint8_t phase : {2, 0, 1, 3}) {
        fake.panel_sample.encoders[0] = phase;
        fake.current_time_us += SLATE_PANEL_SCAN_MS * SLATE_MICROSECONDS_PER_MILLISECOND;
        Access::sample_panel(application);
    }
    assert(Access::panel_metrics(application).loss == loss + 1);
}

inline void feed_application_control(ApplicationRuntime& application, slate_midi_port port, uint8_t channel,
                                     uint8_t controller, uint8_t value, CaptureTime at = {}) {
    const uint8_t status = static_cast<uint8_t>(SLATE_MIDI_CONTROL | channel);
    if (port == SLATE_MIDI_DIN) {
        for (const uint8_t byte : {status, controller, value}) {
            push_capture(port, at, {byte});
            poll_midi_input(application, SLATE_MIDI_PORT_COUNT);
        }
        return;
    }
    push_capture(port, at, {usb_cin(status), status, controller, value});
    poll_midi_input(application, SLATE_MIDI_PORT_COUNT);
}

inline void feed_application_note(ApplicationRuntime& application, slate_midi_port port,
                                  uint8_t channel, uint8_t key, uint8_t velocity) {
    const uint8_t status = static_cast<uint8_t>(SLATE_MIDI_NOTE_ON | channel);
    if (port == SLATE_MIDI_USB) push_capture(port, {}, {usb_cin(status), status, key, velocity});
    else for (const uint8_t byte : {status, key, velocity}) push_capture(port, {}, {byte});
    poll_midi_input(application, 3 * SLATE_MIDI_PORT_COUNT);
}

// The DIN form interleaves a clock byte inside the message.
inline void feed_application_program(ApplicationRuntime& application, slate_midi_port port,
                                     uint8_t channel, uint8_t program) {
    const uint8_t status = static_cast<uint8_t>(SLATE_MIDI_PROGRAM | channel);
    if (port == SLATE_MIDI_USB) push_capture(port, {}, {usb_cin(status), status, program, 0});
    else for (const uint8_t byte : {status, uint8_t{SLATE_MIDI_CLOCK}, program}) push_capture(port, {}, {byte});
    poll_midi_input(application, 3 * SLATE_MIDI_PORT_COUNT);
}

inline void feed_application_realtime_at(ApplicationRuntime& application, slate_midi_port port,
                                         uint8_t status, uint32_t capture_us) {
    if (port == SLATE_MIDI_DIN) push_capture(port, capture_us, {status});
    else push_capture(port, capture_us, {SLATE_MIDI_USB_SINGLE_BYTE, status});
    poll_midi_input(application, SLATE_MIDI_PORT_COUNT);
}

inline void select_application_nrpn(ApplicationRuntime& application, slate_midi_port port,
                                    uint8_t channel, uint16_t address, CaptureTime at = {}) {
    feed_application_control(application, port, channel, SLATE_MIDI_CC_NRPN_MSB,
                             static_cast<uint8_t>(address >> SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS), at);
    feed_application_control(application, port, channel, SLATE_MIDI_CC_NRPN_LSB,
                             static_cast<uint8_t>(address & SLATE_MIDI_DATA_MASK), at);
}

inline void send_application_nrpn(ApplicationRuntime& application, slate_midi_port port, uint8_t channel,
                                  uint16_t address, uint16_t wire, uint8_t bits, CaptureTime at = {}) {
    select_application_nrpn(application, port, channel, address, at);
    if (bits == SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS) {
        feed_application_control(application, port, channel, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                 static_cast<uint8_t>(wire), at);
        return;
    }
    feed_application_control(application, port, channel, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                             static_cast<uint8_t>(wire >> SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS), at);
    feed_application_control(application, port, channel, SLATE_MIDI_CC_DATA_ENTRY_LSB,
                             static_cast<uint8_t>(wire & SLATE_MIDI_DATA_MASK), at);
}

inline slate_parameter_value application_nrpn_value(uint32_t parameter, uint16_t wire, uint8_t bits) {
    slate_parameter_value result{};
    assert(slate_parameter_nrpn_value(parameter, wire, bits, &result));
    return result;
}

inline uint16_t application_nrpn_address(uint32_t parameter, uint16_t index = 0) {
    const auto& descriptor = slate_parameters[parameter];
    assert(descriptor.midi_nrpn && index < descriptor.nrpn_span);
    return static_cast<uint16_t>(descriptor.nrpn_address + index);
}

inline void render_application_audio(slate::ApplicationRuntime& application) {
    slate_audio_frame audio[SLATE_AUDIO_BLOCK_FRAMES]{};
    Access::render_audio(application, audio, SLATE_AUDIO_BLOCK_FRAMES);
}

inline void drain_application_edits(slate::ApplicationRuntime& application) {
    uint32_t pending = Access::midi_edit_metrics(application).pending;
    while (pending != 0) {
        Access::service_midi_edit(application);
        Access::stage_engine_edit(application);
        uint32_t remaining = Access::midi_edit_metrics(application).pending;
        for (unsigned block = 0; remaining == pending && block < 8; ++block) {
            // A pending snapshot defers the next edit to the following block boundary, an engine change to its fade.
            render_application_audio(application);
            Access::stage_engine_edit(application);
            Access::service_midi_edit(application);
            remaining = Access::midi_edit_metrics(application).pending;
        }
        assert(remaining < pending);
        pending = remaining;
    }
}

inline slate_parameter_value discrete(int32_t number) {
    slate_parameter_value value{};
    value.discrete = number;
    return value;
}

constexpr preset::CatalogAddress pattern_catalog(unsigned slot) {
    return {0, static_cast<uint8_t>(slot)};
}

inline fat32_test::Bytes encode_fixture(const preset::Candidate& candidate, Kind kind, uint16_t slot) {
    preset::Codec codec;
    assert(codec.begin_write({kind, preset::Frame::local, slot}, candidate) == preset::Result::working);
    while (!codec.prepare(32)) assert(codec.result() == preset::Result::working);
    fat32_test::Bytes wire(codec.encoded_size());
    assert(codec.write(wire.data(), wire.size()) == wire.size());
    return wire;
}

// Stages a whole engine change, as the edit job does across foreground slices.
inline ControlStageStatus select_engine(SynthesisRuntime& synthesis, uint8_t timbre, slate_parameter_value choice,
                                 bool confirmed, const WavetableSet* banks = nullptr) {
    if (!confirmed) return synthesis.engine_change(timbre, choice, false);
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT];
    assert(generated_defaults(*ProductionEngineSet::find(selected_engine(choice.discrete)), values));
    ControlStageStatus status;
    do status = synthesis.stage_engine(timbre, choice, values, banks); while (status == ControlStageStatus::prepare_pending);
    return status;
}

struct LivePresetFixture {
    static constexpr uint32_t slice_us = 100;
    static constexpr unsigned slice_limit = Fat32::job_duration_us / slice_us;
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    fat32_test::Device disk;

    LivePresetFixture() {
        reset_fixture();
        assert(app.initialize());
        for (const auto kind : {Kind::program, Kind::project})
            for (uint16_t slot = 1; slot <= 2; ++slot)
                disk.install(kind, slot, {}, true);
        step();
        await([&] { return !ApplicationRuntimeTestAccess::startup_active(app); });
        assert(ApplicationRuntimeTestAccess::media_status(app) == FatStatus::ready);
        render_application_audio(app);
    }
    void step() {
        fake.current_time_us += slice_us;
        const bool sequence_transition = ApplicationRuntimeTestAccess::sequence_transition_active(app);
        ApplicationRuntimeTestAccess::preset_step(app, disk);
        if (sequence_transition || ApplicationRuntimeTestAccess::sequence_transition_active(app))
            render_application_audio(app);
    }
    template<class Predicate> void await(Predicate done) {
        for (unsigned slices = 0; !done(); ++slices) {
            assert(slices < slice_limit);
            step();
        }
    }
    void run(FatStatus expected) {
        await([&] {
            const auto phase = synthesis.replacement_status();
            if (phase == ReplacementStatus::ready || phase == ReplacementStatus::fading)
                render_application_audio(app);
            return app.musical_preset_status() != FatStatus::pending;
        });
        if (app.musical_preset_status() != expected)
            std::fprintf(stderr, "run: expected %u got %u\n", unsigned(expected), unsigned(app.musical_preset_status()));
        assert(app.musical_preset_status() == expected);
    }
    void start_save(Kind kind, uint8_t timbre, uint16_t slot) {
        assert(app.save_preset(kind, timbre, {0, static_cast<uint8_t>(slot)}) == FatStatus::pending);
        await([&] { return ApplicationRuntimeTestAccess::writing_preset(app); });
    }
    void start_load(Kind kind, uint8_t timbre, uint16_t slot) {
        assert(app.recall_musical_preset(kind, timbre, {0, static_cast<uint8_t>(slot)}, fake.current_time_us, true) ==
               FatStatus::pending);
    }
    void edit(uint8_t timbre, uint32_t parameter, float value) {
        slate_parameter_value authored{};
        authored.continuous = value;
        const auto status = synthesis.set_parameter(timbre, parameter, authored);
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        render_application_audio(app);
    }
    void setting(uint8_t timbre, uint32_t parameter, int32_t number) {
        slate_parameter_value value{};
        value.discrete = number;
        assert(synthesis.set_linear_setting(timbre, parameter, value));
    }
    float sound(uint8_t timbre, uint32_t parameter) const {
        return control_parameter(synthesis.active_controls(timbre)->view(), parameter)->continuous;
    }
};

constexpr int8_t panel_list_length_limit = 8;

struct PresetPanel {
    ApplicationRuntime& app;

    void press(uint8_t control) const {
        ApplicationRuntimeTestAccess::panel_event(
            app, {fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, control, SLATE_PANEL_PRESSED, 0});
        if (control == SLATE_CONTROL_PERF)
            ApplicationRuntimeTestAccess::panel_event(
                app, {fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, control, SLATE_PANEL_RELEASED, 0});
    }
    void turn(uint8_t encoder, int8_t delta) const {
        ApplicationRuntimeTestAccess::panel_event(app, {fake.current_time_us, SLATE_PANEL_ENCODER_DELTA, encoder, delta, 0});
    }
    void open(const char* tool) const {
        press(SLATE_CONTROL_SOUND);
        for (uint8_t back = 0; back < 10 && !shows(0, "TOOLS"); ++back) press(SLATE_CONTROL_MENU);
        assert(shows(0, "TOOLS"));
        choose(tool);
    }
    void open_setup(const char* section) const {
        open("Setup");
        turn(0, -panel_list_length_limit);
        choose(section);
    }
    void choose(const char* label) const {
        for (int8_t step = 0; step < panel_list_length_limit && !shows(1, label); ++step) turn(0, 1);
        assert(shows(1, label));
        press(SLATE_CONTROL_PUSH);
    }
    bool shows(uint8_t row, const char* label) const {
        ApplicationStatus display{};
        ApplicationRuntimeTestAccess::render_panel(app, display);
        char expected[SLATE_DISPLAY_COLUMNS];
        const auto length = std::strlen(label);
        assert(length <= sizeof(expected));
        std::memset(expected, ' ', sizeof(expected));
        std::memcpy(expected, label, length);
        return std::memcmp(display.cells + row * SLATE_DISPLAY_COLUMNS, expected, sizeof(expected)) == 0;
    }
    bool contains(const char* text) const {
        ApplicationStatus display{};
        ApplicationRuntimeTestAccess::render_panel(app, display);
        const std::string screen(reinterpret_cast<const char*>(display.cells),
                                 SLATE_DISPLAY_ROWS * SLATE_DISPLAY_COLUMNS);
        return screen.find(text) != std::string::npos;
    }
    bool starts_with(uint8_t row, const char* label) const {
        ApplicationStatus display{};
        ApplicationRuntimeTestAccess::render_panel(app, display);
        const auto length = std::strlen(label);
        return length <= SLATE_DISPLAY_COLUMNS &&
            std::memcmp(display.cells + row * SLATE_DISPLAY_COLUMNS, label, length) == 0;
    }
};

inline void cold_boot(ApplicationRuntime& app, fat32_test::Device& disk) {
    reset_fixture();
    assert(app.initialize());
    for (unsigned slices = 0; ApplicationRuntimeTestAccess::startup_active(app); ++slices) {
        assert(slices < LivePresetFixture::slice_limit);
        fake.current_time_us += LivePresetFixture::slice_us;
        ApplicationRuntimeTestAccess::preset_step(app, disk);
        render_application_audio(app);
    }
}

struct StartupFixture {
    // The startup selection counts projects from one: Project 3 is the folder P02.
    static constexpr uint16_t slot = 3;
    static constexpr uint8_t channel_a = 5;
    static constexpr int32_t tempo = 149;
    static constexpr int32_t root = 65;
    static constexpr uint16_t din_groups = preset::midi_group_all & ~midi_group_bit(MidiGroup::bend);
    static constexpr uint16_t usb_groups = preset::midi_group_all & ~midi_group_bit(MidiGroup::parameter_cc);
    static constexpr uint16_t din_tx_groups = midi_group_bit(MidiGroup::clock);
    static constexpr uint16_t usb_tx_groups = midi_group_bit(MidiGroup::notes) | midi_group_bit(MidiGroup::cc);
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    fat32_test::Device disk;

    enum class Record { valid, damaged, version, missing_slot };

    StartupFixture(Record config = Record::valid, Record performance = Record::valid) {
        reset_fixture();
        preset::Candidate candidate{};
        const auto setting = [&](Kind kind, uint16_t parameter, int32_t value, uint8_t target = preset::shared_target) {
            auto* field = preset::setting(candidate, kind, parameter, target);
            assert(field);
            field->discrete = value;
        };
        assert(preset::initialize_candidate(candidate, Kind::config));
        setting(Kind::config, SLATE_PARAMETER_PRESET_STARTUP_PROJECT, slot);
        setting(Kind::config, SLATE_PARAMETER_OUTPUT_MODE, SLATE_PARAMETER_OUTPUT_MODE_SPLIT);
        setting(Kind::config, SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, channel_a, 0);
        setting(Kind::config, SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE, 0, 0);
        setting(Kind::config, SLATE_PARAMETER_MIDI_PATTERN_RECEIVE, 1, 1);
        setting(Kind::config, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, static_cast<int32_t>(ClockSource::usb));
        setting(Kind::config, SLATE_PARAMETER_MIDI_DIN_RX, 0);
        setting(Kind::config, SLATE_PARAMETER_MIDI_DIN_RX_GROUPS, din_groups);
        setting(Kind::config, SLATE_PARAMETER_MIDI_USB_RX_GROUPS, usb_groups);
        setting(Kind::config, SLATE_PARAMETER_MIDI_DIN_TX, 0);
        setting(Kind::config, SLATE_PARAMETER_MIDI_DIN_TX_GROUPS, din_tx_groups);
        setting(Kind::config, SLATE_PARAMETER_MIDI_USB_TX_GROUPS, usb_tx_groups);
        setting(Kind::config, SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE, SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_USB);
        setting(Kind::config, SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE, SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE_DIN);
        install(Kind::config, 0, config, candidate);

        assert(preset::initialize_candidate(candidate, Kind::project, EngineId::acid, EngineId::subtractive));
        setting(Kind::project, SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO, tempo);
        setting(Kind::project, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_LINEAR, 0);
        setting(Kind::project, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, root, 0);
        setting(Kind::project, SLATE_PARAMETER_ACID_PLAYING_SLOT, 1, 0);
        candidate.phrases[0].steps[0] = {LinearStepKind::note, 0, 100};
        candidate.phrases[0].length = 1;
        install(Kind::project, slot, performance, candidate);
        assert(app.initialize());
    }

    void install(Kind kind, uint16_t selected, Record state, const preset::Candidate& candidate) {
        // A Project's one record sits in slot one of the file of the project its number names.
        const bool project = kind == Kind::project;
        const uint16_t record_slot = project ? 1 : selected;
        const unsigned project_index = project ? selected - 1u : 0u;
        auto wire = encode_fixture(candidate, kind, record_slot);
        if (state == Record::damaged) wire.back() ^= 1;
        if (state == Record::version) ++wire[4];
        if (state == Record::missing_slot) wire.clear();
        if (project) disk.install_project(project_index, wire);
        else disk.install(kind, record_slot, wire, true, project_index);
    }
    template<class Predicate> void await(Predicate done, bool render = true) {
        for (unsigned i = 0; !done(); ++i) {
            assert(i < LivePresetFixture::slice_limit + 10);
            fake.current_time_us += LivePresetFixture::slice_us;
            ApplicationRuntimeTestAccess::preset_step(app, disk);
            if (render) render_application_audio(app);
        }
    }
    void finish() { await([&] { return !ApplicationRuntimeTestAccess::startup_active(app); }); }
    void set(uint32_t parameter, int32_t setting, uint8_t timbre = 0) {
        slate_parameter_value value{};
        value.discrete = setting;
        assert(app.set_config_setting(timbre, parameter, value, fake.current_time_us));
        ++fake.current_time_us;
    }
    int32_t read(uint32_t parameter, uint8_t timbre = 0) {
        slate_parameter_value value{};
        assert(app.read_config_setting(timbre, parameter, value));
        return value.discrete;
    }
    void expect_config() {
        assert(read(SLATE_PARAMETER_PRESET_STARTUP_PROJECT) == slot);
        assert(read(SLATE_PARAMETER_OUTPUT_MODE) == SLATE_PARAMETER_OUTPUT_MODE_SPLIT);
        assert(read(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL) == channel_a);
        assert(read(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, 1) == SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL_DEFAULT_B);
        assert(read(SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE) == 0 && read(SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE, 1) == 1);
        assert(read(SLATE_PARAMETER_MIDI_PATTERN_RECEIVE) == 0 && read(SLATE_PARAMETER_MIDI_PATTERN_RECEIVE, 1) == 1);
        assert(read(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE) == static_cast<int32_t>(ClockSource::usb));
        assert(read(preset::din_rx.enable) == 0 && read(preset::usb_rx.enable) == 1);
        assert(read(preset::din_rx.groups) == din_groups && read(preset::usb_rx.groups) == usb_groups);
        assert(read(preset::din_tx.enable) == 0 && read(preset::usb_tx.enable) == 1);
        assert(read(preset::din_tx.groups) == din_tx_groups && read(preset::usb_tx.groups) == usb_tx_groups);
        assert(read(preset::din_config.thru_source) == SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_USB);
        assert(read(preset::usb_config.thru_source) == SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE_DIN);
    }
    void expect_init() {
        assert(synthesis.bound_engine(0) == EngineId::subtractive);
        assert(synthesis.sequencer().length(0) == 0);
        assert(synthesis.master_gain_decibels() == SLATE_PARAMETER_OUTPUT_MASTER_GAIN_DEFAULT_STARTUP);
        slate_parameter_value value{};
        assert(synthesis.transport().read_setting(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO, value));
        assert(value.discrete == SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO_DEFAULT_STARTUP);
    }
};

struct WtLane { uint8_t bank, frame; };

inline preset::Candidate wt_program(WtLane first, WtLane second, float level = -9) {
    preset::Candidate candidate{};
    assert(preset::initialize_candidate(candidate, Kind::program, EngineId::wavetable));
    auto* values = candidate.sounds[0].values;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_BANK] = discrete(first.bank);
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_FRAME] = discrete(first.frame);
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_BANK] = discrete(second.bank);
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_FRAME] = discrete(second.frame);
    values[generated_parameter_layout_for_engine(EngineId::wavetable)
               ->local_indices[SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL]].continuous = level;
    return candidate;
}

// The runtime with bank files on its key. Every step checks that PCM read by the published controls stays intact.
struct BankFixture : LivePresetFixture {
    void wave(uint8_t number, const BankFile& file) { disk.install_wave(number, file.bytes); }
    void store(uint16_t slot, const preset::Candidate& candidate) {
        disk.install(Kind::program, slot, encode_fixture(candidate, Kind::program, slot), true);
    }
    const WavetableBank& bank(uint8_t timbre, uint8_t slot) const {
        return *prepared_bank(engine_bank_fields(synthesis.bound_engine(timbre)),
                              synthesis.active_controls(timbre)->prepared, slot);
    }
    int32_t value(uint8_t timbre, uint32_t parameter) const {
        return control_parameter(synthesis.active_controls(timbre)->view(), parameter)->discrete;
    }
    void load(Kind kind, uint8_t timbre, uint16_t slot, FatStatus expected = FatStatus::loaded) {
        start_load(kind, timbre, slot);
        run(expected);
        settle();
    }
    void save(Kind kind, uint8_t timbre, uint16_t slot) {
        start_save(kind, timbre, slot);
        run(FatStatus::saved);
    }
    const WavetableResidency& residency() const { return ApplicationRuntimeTestAccess::residency(app); }
    // Runs the fade out and lets the retired pair go.
    void settle() {
        for (unsigned i = 0; i < 4; ++i) {
            render_application_audio(app);
            step();
        }
        assert(!residency().retiring() && residency().status() != FatStatus::loaded &&
               residency().status() != FatStatus::pending);
    }
    void remove_key() {
        disk.media.state = MediaState::absent;
        step();
        disk.command = {};
        assert(ApplicationRuntimeTestAccess::media_status(app) == FatStatus::absent);
    }
    void insert_key() {
        disk.command = {};
        disk.media.state = MediaState::ready;
        ++disk.media.epoch;
        step();
        await([&] { return ApplicationRuntimeTestAccess::media_status(app) == FatStatus::ready; });
    }
    void await_loading() { await([&] { return ApplicationRuntimeTestAccess::loading_banks(app); }); }
    ReplacementStatus adoption() const { return synthesis.replacement_status(); }
};

inline const slate_parameter_value* pending_parameter(const slate::SynthesisRuntime& synthesis,
                                                      uint8_t timbre, uint32_t parameter) {
    // Deferred MIDI edits may already have published the earlier staged value.
    const auto* pending = synthesis.pending_controls(timbre);
    const auto* latest = pending != nullptr ? pending : synthesis.active_controls(timbre);
    assert(latest != nullptr);
    const auto* result = slate::control_parameter(latest->view(), parameter);
    assert(result != nullptr);
    return result;
}

inline std::vector<uint8_t> public_request(Message command, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> wire{0xf0, 0x7d, 2, 1, 1, static_cast<uint8_t>(command.command),
                              static_cast<uint8_t>(command.target)};
    for (const auto word : {command.transaction, command.sequence, static_cast<uint16_t>(data.size())}) {
        wire.push_back(word & 0x7f);
        wire.push_back(word >> 7);
    }
    for (size_t offset = 0; offset < data.size();) {
        const auto mask = wire.size();
        wire.push_back(0);
        for (uint8_t bit = 0; bit < 7 && offset < data.size(); ++bit, ++offset) {
            wire[mask] |= (data[offset] >> 7) << bit;
            wire.push_back(data[offset] & 0x7f);
        }
    }
    uint16_t crc = 0xffff;
    for (size_t offset = 2; offset < wire.size(); ++offset) {
        crc ^= static_cast<uint16_t>(wire[offset]) << 8;
        for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc << 1) ^ (crc & 0x8000 ? 0x1021 : 0);
    }
    for (uint8_t index = 0; index < 3; ++index, crc >>= 7) wire.push_back(crc & 0x7f);
    wire.push_back(0xf7);
    return wire;
}

// Every identify field before the session generation.
inline std::vector<uint8_t> identify_capabilities() {
    std::vector<uint8_t> body;
    const auto append = [&body](uint64_t value, uint8_t bytes) {
        for (uint8_t index = 0; index < bytes; ++index) {
            body.push_back(static_cast<uint8_t>(value));
            value >>= 8;
        }
    };
    append(command_capability_bitmap, sizeof(command_capability_bitmap));
    append(max_body_bytes, sizeof(uint16_t));
    append(slate::preset::program_portable_max_bytes, sizeof(uint32_t));
    append(slate::public_sysex::pattern_transfer_max_bytes, sizeof(uint32_t));
    append(slate::preset::pattern_kind_mask(), sizeof(uint32_t));
    append(identify_features_sub_mask | identify_features_acid_mask | identify_features_wavetable_mask |
           identify_features_fm_mask | identify_features_cable1_mask, sizeof(uint32_t));
    body.insert(body.end(), std::begin(slate::editor_catalog::sha256), std::end(slate::editor_catalog::sha256));
    assert(body.size() == identify_reply_session_generation_offset);
    return body;
}

inline void feed_public_wire(ApplicationRuntime& app, slate_midi_port port, const std::vector<uint8_t>& wire,
                      uint8_t cable = SLATE_MIDI_USB_CABLE_MUSICAL) {
    for (size_t offset = 0; offset < wire.size();) {
        slate_midi_capture item{++fake.current_time_us, fake.capture_generation[port], {}};
        if (port == SLATE_MIDI_DIN) item.bytes[0] = wire[offset++];
        else {
            const auto count = std::min<size_t>(3, wire.size() - offset);
            item.bytes[0] = static_cast<uint8_t>(cable << 4 | (offset + count == wire.size() ? 4 + count : 4));
            for (size_t index = 0; index < count; ++index) item.bytes[index + 1] = wire[offset++];
        }
        assert(fake.midi_capture_records[port].try_push(item));
        for (uint8_t poll = 0; poll < SLATE_MIDI_PORT_COUNT; ++poll) Access::service_midi_input(app);
    }
}

inline void settle_public(ApplicationRuntime& app, unsigned slices = 275, bool render = true) {
    for (unsigned slice = 0; slice < slices; ++slice) {
        ++fake.current_time_us;
        Access::service_public(app);
        Access::service_preset(app);
        Access::service_tx(app);
        if (render && slice % 4 == 0) render_application_audio(app);
    }
}

inline std::vector<uint8_t> response(slate_midi_port port) {
    if (port == SLATE_MIDI_DIN) return fake.din_output;
    std::vector<uint8_t> wire;
    for (size_t i = 0; i < fake.usb_output.size(); i += 4) {
        const uint8_t cin = fake.usb_output[i] & 0x0f;
        const uint8_t count = cin == 4 ? 3 : cin - 4;
        assert(count > 0 && count <= 3);
        wire.insert(wire.end(), fake.usb_output.begin() + i + 1, fake.usb_output.begin() + i + 1 + count);
    }
    return wire;
}

// The unpacked payload of one framed reply.
inline std::vector<uint8_t> decode_reply_frame(const std::vector<uint8_t>& wire) {
    assert(wire.size() >= 17 && wire[0] == 0xf0 && wire[1] == 0x7d && wire.back() == 0xf7);
    const uint16_t length = static_cast<uint16_t>(wire[11] | (wire[12] << 7));
    std::vector<uint8_t> decoded;
    decoded.reserve(length);
    size_t cursor = 13;
    while (decoded.size() < length) {
        const auto mask = wire[cursor++];
        const auto count = std::min<size_t>(7, length - decoded.size());
        assert((mask >> count) == 0);
        for (size_t bit = 0; bit < count; ++bit)
            decoded.push_back(static_cast<uint8_t>(wire[cursor++] | (((mask >> bit) & 1u) << 7)));
    }
    assert(cursor + 4 == wire.size());
    return decoded;
}

inline std::vector<uint8_t> decode_public_reply(slate_midi_port port) { return decode_reply_frame(response(port)); }

inline uint32_t le32(const uint8_t* bytes) {
    return static_cast<uint32_t>(bytes[0]) | static_cast<uint32_t>(bytes[1]) << 8 |
           static_cast<uint32_t>(bytes[2]) << 16 | static_cast<uint32_t>(bytes[3]) << 24;
}

inline void put_le32(std::vector<uint8_t>& bytes, uint32_t value) {
    for (uint8_t index = 0; index < sizeof(uint32_t); ++index, value >>= 8) bytes.push_back(static_cast<uint8_t>(value));
}

inline std::vector<uint8_t> read_payload(std::vector<uint8_t> record) {
    record.insert(record.begin(), 1u);
    return record;
}

// A stateful request body: the session generation followed by the command's fields.
inline std::vector<uint8_t> session_body(uint32_t session, const std::vector<uint8_t>& fields = {}) {
    std::vector<uint8_t> body;
    put_le32(body, session);
    body.insert(body.end(), fields.begin(), fields.end());
    return body;
}

// parameter_write: session, address, (guard_a, guard_b) and the codec/length/value scalar.
inline std::vector<uint8_t> write_body(uint32_t session, uint16_t address, const std::vector<uint8_t>& scalar,
                                uint32_t guard_a = 0, uint32_t guard_b = 0) {
    auto body = session_body(session, {static_cast<uint8_t>(address), static_cast<uint8_t>(address >> 8)});
    put_le32(body, guard_a);
    put_le32(body, guard_b);
    body.insert(body.end(), scalar.begin(), scalar.end());
    return body;
}

// A/B import_begin: session, the observed (sound_incarnation, sound_revision) and the record length.
inline std::vector<uint8_t> sound_import_body(uint32_t session, const SynthesisRuntime& synthesis, uint8_t timbre,
                                       uint32_t length) {
    auto body = session_body(session);
    put_le32(body, synthesis.sound_incarnation(timbre));
    put_le32(body, static_cast<uint32_t>(synthesis.active_controls(timbre)->generation));
    put_le32(body, length);
    return body;
}

inline std::vector<uint8_t> transact_public(ApplicationRuntime& app, slate_midi_port port, Message message,
                                     const std::vector<uint8_t>& body, unsigned slices = 275,
                                     uint8_t cable = SLATE_MIDI_USB_CABLE_MUSICAL, bool render = false) {
    fake.usb_output.clear();
    fake.din_output.clear();
    feed_public_wire(app, port, public_request(message, body), cable);
    settle_public(app, slices, render);
    return decode_public_reply(port);
}

// Reads identify and returns the source's current session generation.
inline uint32_t public_session(ApplicationRuntime& app, slate_midi_port port, uint8_t cable = SLATE_MIDI_USB_CABLE_MUSICAL) {
    const auto reply = transact_public(app, port, {0x3fff, 0, Command::identify, Target::device}, {}, 275, cable);
    assert(reply.size() == identify_reply_bytes + 1u && reply[0] == static_cast<uint8_t>(Status::ok));
    const auto session = le32(reply.data() + 1 + identify_reply_session_generation_offset);
    assert(session != 0);
    return session;
}

}  // namespace
#endif
