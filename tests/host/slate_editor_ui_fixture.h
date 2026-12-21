/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TESTS_HOST_SLATE_EDITOR_UI_FIXTURE_H
#define SLATE_TESTS_HOST_SLATE_EDITOR_UI_FIXTURE_H
#include "editor_ui.h"
#include "fm_algorithms.h"
#include "preset_bindings.h"
#include "slate_editor_fixture.h"

#include "imgui.h"

#include <algorithm>
#include <vector>

/* Headless editor UI fixtures: window sizes, views, full device snapshots and a themed Dear ImGui context. */
namespace slate_editor::ui_fixture {

constexpr ImVec2 kWindowSizes[] = {{480, 360}, {540, 780}, {1040, 720}, {1400, 800}, {1920, 1080}};
constexpr float kUnscrolledHeight = 8000.0f;  // Shows every card and list row, so all of them are measured.
constexpr int kSettleFrames = 4;
constexpr float kPixelTolerance = 0.5f;
constexpr float kMinUsableFieldWidth = 100.0f;  // Narrowest slider or combo that stays readable.
constexpr uint8_t kEngineCount = SLATE_ENGINE_PARAMETER_ENGINE_COUNT;
constexpr uint8_t kPopulatedBanks = 24u;  // More than the editor lists, so the truncated text is measured.
static_assert(kWindowSizes[0].x == kEditorMinWidth && kWindowSizes[0].y == kEditorMinHeight,
              "The matrix starts at the minimum window size");

struct View {
    const char* name;
    EditorTab tab;
    uint8_t timbre;
    uint8_t library_page;
};
constexpr View kViews[] = {
    {"timbre_a", EditorTab::timbre_a, 0, 0},     {"timbre_b", EditorTab::timbre_b, 1, 0},
    {"sequencer_a", EditorTab::sequencer, 0, 0}, {"sequencer_b", EditorTab::sequencer, 1, 0},
    {"projects", EditorTab::library, 0, 0},      {"programs", EditorTab::library, 0, 1},
    {"patterns", EditorTab::library, 0, 2},      {"system", EditorTab::system, 0, 0},
};

/* Stores a generated choice of an enum parameter for one target. */
inline void set_choice(const CatalogModel& catalog, DeviceSnapshot& snapshot, uint16_t parameter, uint32_t choice,
                wire::Target target = wire::Target::a) {
    const CatalogParam* param = catalog.find_by_name(slate_parameters[parameter].name);
    SLATE_REQUIRE(param != nullptr && choice < slate_parameters[parameter].choice_count);
    snapshot.values[{target, param->address}] =
        ScalarWireValue::from_token(slate_parameters[parameter].choices[choice].name);
}

/* Route depth parameters of an FM algorithm, in the order the panel lists them. */
inline std::vector<uint32_t> route_parameters(uint32_t algorithm) {
    std::vector<uint32_t> parameters;
    const slate::FmAlgorithm& entry = slate::fm_algorithms[algorithm];
    for (uint8_t i = 0u; i < entry.route_count; ++i)
        parameters.push_back(slate::fm_route_fields[entry.routes[i]].parameter);
    return parameters;
}

inline bool is_route_parameter(uint32_t parameter) {
    return std::any_of(std::begin(slate::fm_route_fields), std::end(slate::fm_route_fields),
                       [&](const auto& field) { return field.parameter == parameter; });
}

/* Connected device with media, both auditions, full lists and the widest names.
 * Every control sits at the normalized position; 1.0 gives the widest values. */
inline DeviceSnapshot full_snapshot(const CatalogModel& catalog, uint8_t engine, double position = 1.0) {
    const std::string name(kProgramNameBytes, 'W');
    DeviceSnapshot snapshot{};
    snapshot.state = ConnectionState::connected;
    snapshot.has_live = true;
    snapshot.endpoint_label = "MIDIIN2 (Slate)";
    snapshot.last_status_message = "Program write rejected: the sound changed on the panel since it was read. "
                                   "The editor refreshed from live status and the edit was not applied.";
    snapshot.identity.feature_flags = wire::identify_features_cable1_mask;

    LiveStatus& live = snapshot.live;
    live.media_status = wire::media_status_mounted;
    live.active_project = slate::preset::project_count - 1u;
    live.stored_bpm = 300u;
    live.transport_state = 1u;
    live.device_flags = wire::live_status_device_usb_audio_enabled_mask;
    live.capture_owner = 0u;
    live.capture_flags = wire::live_status_capture_armed_mask;
    live.capture_length = 64u;
    for (auto& timbre : live.timbre) {
        timbre.active_engine = engine;
        timbre.sound_incarnation = timbre.sound_revision = timbre.phrase_identity = UINT32_MAX;
        timbre.state_flags = wire::live_status_state_program_dirty_mask | wire::live_status_state_audition_mask |
                             wire::live_status_state_editor_audition_mask;
        timbre.working_length = timbre.active_length = 64u;
        timbre.active_playhead = 63u;
        timbre.sound_name = name;
    }

    for (const auto& param : catalog.all_params()) {
        if (param.is_indexed()) continue;
        const auto value = catalog.denormalize(param, position);
        for (const auto target : {wire::Target::a, wire::Target::b, wire::Target::shared, wire::Target::device})
            snapshot.values[{target, param.address}] = value;
    }
    for (const auto target : {wire::Target::a, wire::Target::b}) {
        set_choice(catalog, snapshot, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE, engine, target);
        set_choice(catalog, snapshot, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, slate::fm_algorithm_count - 1u, target);
    }
    for (const uint8_t number : {uint8_t{0}, uint8_t{127}, uint8_t{128}, uint8_t{255}})
        snapshot.asset_banks.push_back({number, static_cast<uint8_t>(1u + number % 2u), 32u,
                                        std::string(kAssetNameBytes, 'W')});
    for (auto& timbre : live.timbre)
        for (size_t slot = 0; slot < timbre.banks.size(); ++slot)
            timbre.banks[slot] = {255u, static_cast<uint8_t>(slot == 1u ? 1u : 2u), 32u, 32u};
    constexpr uint8_t all_project_flags = wire::catalog_project_project_mask;
    for (uint8_t project = 0u; project < slate::preset::project_count; ++project)
        snapshot.catalog_projects.push_back({project, all_project_flags});
    for (uint8_t slot = 1u; slot <= slate::preset::slot_max; ++slot) {
        snapshot.catalog_programs.push_back(
            {slot, static_cast<uint8_t>(wire::catalog_slot_occupied_mask | (slot % kEngineCount)), name});
        for (const auto& kind : catalog.pattern_kinds())
            snapshot.catalog_patterns[kind.code].push_back(
                {slot, wire::catalog_slot_occupied_mask, std::string(kPatternNameBytes, 'W')});
    }
    CatalogBanks banks{};
    for (uint8_t bank = 0u; bank < kPopulatedBanks; ++bank) banks.populated.push_back(bank);
    snapshot.catalog_banks[wire::library_program_kind] = banks;
    for (const auto& kind : catalog.pattern_kinds()) snapshot.catalog_banks[kind.code] = banks;
    for (uint8_t t = 0u; t < 2u; ++t) {
        snapshot.pattern_status[t].kind = slate::preset::acid_pattern_record_kind;
        snapshot.pattern_status_loaded[t] = true;
    }
    return snapshot;
}

/* Dear ImGui context with the editor theme and a built font atlas; no platform backend. */
struct Context {
    Context() {
        ImGui::SetCurrentContext(ImGui::CreateContext());
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        apply_editor_theme(ImGui::GetStyle());
        unsigned char* pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    }
    ~Context() { ImGui::DestroyContext(); }
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
};

inline void settle(EditorUi& ui, const DeviceSnapshot& snapshot, ImVec2 size) {
    for (int i = 0; i < kSettleFrames; ++i) {
        ImGui::GetIO().DisplaySize = size;
        ImGui::NewFrame();
        ui.draw(snapshot);
        ImGui::Render();
    }
}

} // namespace slate_editor::ui_fixture
#endif
