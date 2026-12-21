/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Headless layout, control width, control coverage, route validity and write guard checks of the editor UI. */
#include "host_test.h"
#include "slate_editor_ui_fixture.h"

#include "imgui_internal.h"

#include <iterator>
#include <set>
#include <string>

namespace {
using namespace slate_editor;
using namespace slate_editor::ui_fixture;

std::string past(const std::string& what, float content, float edge) {
    return what + " ends at " + std::to_string(content) + ", edge " + std::to_string(edge);
}

/* Names the first window or table column drawing past its edge; empty when everything fits. */
std::string overflow() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    for (const ImGuiWindow* window : g.Windows) {
        if (!window->Active || window->IsFallbackWindow) continue;
        if (window->DC.CursorMaxPos.x > window->InnerClipRect.Max.x + kPixelTolerance)
            return past(window->Name, window->DC.CursorMaxPos.x, window->InnerClipRect.Max.x);
        if ((window->Flags & ImGuiWindowFlags_ChildWindow) == 0 &&
            (window->Pos.x < -kPixelTolerance || window->Pos.x + window->Size.x > g.IO.DisplaySize.x + kPixelTolerance))
            return past(window->Name, window->Pos.x + window->Size.x, g.IO.DisplaySize.x);
    }
    for (int i = 0; i < g.Tables.GetMapSize(); ++i) {
        const ImGuiTable* table = g.Tables.TryGetMapData(i);
        if (table == nullptr || table->LastFrameActive != g.FrameCount) continue;
        for (int c = 0; c < table->ColumnsCount; ++c) {
            const ImGuiTableColumn& column = table->Columns[c];
            if (!column.IsEnabled) continue;
            const float content = std::max({column.ContentMaxXFrozen, column.ContentMaxXUnfrozen,
                                            column.ContentMaxXHeadersIdeal});
            if (content > column.WorkMaxX + kPixelTolerance)
                return past("column " + std::to_string(c) + " of a table in " + table->OuterWindow->Name, content,
                            column.WorkMaxX);
        }
    }
    // The root window has no scroll bar, so its content must fit the height too.
    const ImGuiWindow* root = ImGui::FindWindowByName("SlateEditorRoot");
    if (root != nullptr && root->Active && root->DC.CursorMaxPos.y > root->InnerClipRect.Max.y + kPixelTolerance)
        return past("root height", root->DC.CursorMaxPos.y, root->InnerClipRect.Max.y);
    return {};
}

void expect_no_overflow(const char* view, uint8_t engine, ImVec2 size) {
    const std::string where = overflow();
    if (where.empty()) return;
    std::fprintf(stderr, "FAIL overflow: %s, engine %u, %.0fx%.0f: %s\n", view, engine, size.x, size.y, where.c_str());
    std::abort();
}

void expect_usable_controls(const CatalogModel& catalog, const EditorUi& ui, const char* view, float width) {
    for (const DrawnControl& control : ui.drawn()) {
        if (control.field_width == 0.0f || control.field_width >= kMinUsableFieldWidth) continue;
        const CatalogParam* param = catalog.find_by_address(control.key.address);
        std::fprintf(stderr, "FAIL narrow control: %s at width %.0f: %s is %.0f px\n", view, width,
                     param != nullptr ? param->name.c_str() : "?", control.field_width);
        std::abort();
    }
}

SLATE_TEST(overflow_detector) {
    const Context context;
    const auto probe = [](auto body) {
        for (int i = 0; i < kSettleFrames; ++i) {
            ImGui::GetIO().DisplaySize = kWindowSizes[0];
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(kWindowSizes[0]);
            ImGui::Begin("probe", nullptr, ImGuiWindowFlags_NoDecoration);
            body();
            ImGui::End();
            ImGui::Render();
        }
        return overflow();
    };
    SLATE_REQUIRE(probe([] { ImGui::Button("fits"); }).empty());
    SLATE_REQUIRE(!probe([] { ImGui::Button("too wide", ImVec2(500.0f, 0.0f)); }).empty());
    SLATE_REQUIRE(!probe([] {
        if (!ImGui::BeginTable("clipped", 2)) return;
        ImGui::TableSetupColumn("narrow", ImGuiTableColumnFlags_WidthFixed, 20.0f);
        ImGui::TableSetupColumn("rest");
        ImGui::TableNextColumn();
        ImGui::Button("clipped button");
        ImGui::EndTable();
    }).empty());
    SLATE_REQUIRE(!probe([] {
        if (!ImGui::BeginTable("squeezed", 2)) return;
        ImGui::TableSetupColumn("wide", ImGuiTableColumnFlags_WidthFixed, 600.0f);
        ImGui::TableSetupColumn("squeezed");
        ImGui::TableNextColumn();
        ImGui::TableNextColumn();
        ImGui::Button("squeezed out");
        ImGui::EndTable();
    }).empty());
}

SLATE_TEST(parameter_write) {
    const CatalogModel& catalog = fixture::shared_catalog();
    DeviceSnapshot snapshot{};
    snapshot.live.config_revision = 7u;
    snapshot.live.timbre[1].sound_incarnation = 9u;
    const auto expect = [&](const char* name, wire::Target target, uint32_t guard) {
        const CatalogParam* param = catalog.find_by_name(name);
        SLATE_REQUIRE(param != nullptr);
        const UiCommand command = parameter_write(snapshot, *param, 1u, catalog.denormalize(*param, 0.5));
        SLATE_REQUIRE(command.kind == UiCommandKind::parameter_write_guarded);
        SLATE_REQUIRE(command.target == target && command.address == param->address);
        SLATE_REQUIRE(command.guard_a == guard && command.guard_b == 0u);
    };
    expect(slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].name, wire::Target::b, 9u);
    expect(slate_parameters[SLATE_PARAMETER_LINEAR_MODE].name, wire::Target::b, 0u);
    expect(slate_parameters[SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO].name, wire::Target::shared, 0u);
    expect(slate_parameters[SLATE_PARAMETER_OUTPUT_MASTER_GAIN].name, wire::Target::device, 7u);
    expect(slate_parameters[SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL].name, wire::Target::b, 7u);
}

/* No view may draw past its edge or squeeze a control, and drawing alone must not send commands. */
SLATE_TEST(layout) {
    const CatalogModel& catalog = fixture::shared_catalog();
    const Context context;
    std::vector<UiCommand> commands;
    EditorUi ui(catalog, [&](UiCommand command) { commands.push_back(std::move(command)); }, {});
    for (uint8_t engine = 0u; engine < kEngineCount; ++engine) {
        const DeviceSnapshot snapshot = full_snapshot(catalog, engine);
        for (const View& view : kViews) {
            ui.show(view.tab, view.timbre, view.library_page, true);
            for (const ImVec2& size : kWindowSizes) {
                for (const float height : {size.y, kUnscrolledHeight}) {
                    settle(ui, snapshot, ImVec2(size.x, height));
                    expect_no_overflow(view.name, engine, ImVec2(size.x, height));
                    expect_usable_controls(catalog, ui, view.name, size.x);
                }
            }
        }
    }
    SLATE_REQUIRE(commands.empty());
}

std::set<ParamKey> expected_controls(const CatalogModel& catalog, uint8_t engine) {
    std::set<ParamKey> keys;
    const std::vector<uint32_t> routes = route_parameters(slate::fm_algorithm_count - 1u);  // Of full_snapshot.
    for (const auto& param : catalog.all_params()) {
        if (param.is_indexed()) continue;
        if (is_route_parameter(param.parameter_index) &&
            std::find(routes.begin(), routes.end(), param.parameter_index) == routes.end())
            continue;
        if (param.scope == ParamScope::global) {
            keys.insert({wire::Target::shared, param.address});
        } else if (param.scope == ParamScope::device) {
            keys.insert({wire::Target::device, param.address});
        } else if (param.scope != ParamScope::timbre || param.active_for_engine(engine)) {
            keys.insert({wire::Target::a, param.address});
            keys.insert({wire::Target::b, param.address});
        }
    }
    return keys;
}

void report_difference(const CatalogModel& catalog, const std::set<ParamKey>& from, const std::set<ParamKey>& in,
                       const char* what) {
    for (const ParamKey& key : from) {
        if (in.count(key) != 0u) continue;
        const CatalogParam* param = catalog.find_by_address(key.address);
        std::fprintf(stderr, "%s: target %u %s\n", what, static_cast<unsigned>(key.target),
                     param != nullptr ? param->name.c_str() : "?");
    }
}

/* Every scalar control of the catalog is reachable, exactly once per view. */
SLATE_TEST(coverage) {
    const CatalogModel& catalog = fixture::shared_catalog();
    const Context context;
    EditorUi ui(catalog, [](UiCommand) {}, {});
    const auto same = [](const ParamKey& a, const ParamKey& b) { return !(a < b) && !(b < a); };
    for (uint8_t engine = 0u; engine < kEngineCount; ++engine) {
        DeviceSnapshot snapshot = full_snapshot(catalog, engine);
        std::set<ParamKey> drawn;
        for (const View& view : kViews) {
            ui.show(view.tab, view.timbre, view.library_page, true);
            settle(ui, snapshot, ImVec2(kWindowSizes[3].x, kUnscrolledHeight));
            std::vector<ParamKey> submitted;
            for (const DrawnControl& control : ui.drawn()) submitted.push_back(control.key);
            std::sort(submitted.begin(), submitted.end());
            SLATE_REQUIRE(std::adjacent_find(submitted.begin(), submitted.end(), same) == submitted.end());
            drawn.insert(submitted.begin(), submitted.end());
        }
        const std::set<ParamKey> expected = expected_controls(catalog, engine);
        report_difference(catalog, expected, drawn, "missing control");
        report_difference(catalog, drawn, expected, "unexpected control");
        SLATE_REQUIRE(drawn.size() == expected.size() &&
              std::includes(drawn.begin(), drawn.end(), expected.begin(), expected.end()));
    }
}

/* Text drawn by one settled frame, captured through ImGui's clipboard log. */
std::string frame_text(EditorUi& ui, const DeviceSnapshot& snapshot, ImVec2 size) {
    static std::string captured;
    ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { captured = text; };
    settle(ui, snapshot, size);
    ImGui::NewFrame();
    ImGui::LogToClipboard();
    ui.draw(snapshot);
    ImGui::LogFinish();
    ImGui::Render();
    return captured;
}

/* The FM ROUTES card of each timbre holds exactly its algorithm's routes, in panel order. */
SLATE_TEST(fm_routes) {
    const CatalogModel& catalog = fixture::shared_catalog();
    const Context context;
    EditorUi ui(catalog, [](UiCommand) {}, {});
    const ImVec2 size(kWindowSizes[0].x, kUnscrolledHeight);
    for (uint32_t algorithm = 0u; algorithm < slate::fm_algorithm_count; ++algorithm) {
        const uint32_t selected[] = {algorithm, (algorithm + 1u) % slate::fm_algorithm_count};
        DeviceSnapshot snapshot = full_snapshot(catalog, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM);
        set_choice(catalog, snapshot, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, selected[0], wire::Target::a);
        set_choice(catalog, snapshot, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, selected[1], wire::Target::b);
        for (uint8_t t = 0u; t < 2u; ++t) {
            ui.show(t == 0u ? EditorTab::timbre_a : EditorTab::timbre_b, t, 0u, true);
            const std::string text = frame_text(ui, snapshot, size);
            expect_no_overflow("fm routes", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM, size);
            std::vector<uint32_t> shown;
            for (const DrawnControl& control : ui.drawn()) {
                const CatalogParam* param = catalog.find_by_address(control.key.address);
                if (param != nullptr && is_route_parameter(param->parameter_index))
                    shown.push_back(param->parameter_index);
            }
            SLATE_REQUIRE(shown == route_parameters(selected[t]));
            SLATE_REQUIRE((text.find("NO ROUTES") != std::string::npos) == shown.empty());
        }
    }
}

/* Mod route selectors offer what the panel offers; an unavailable route is reported and takes no depth. */
SLATE_TEST(mod_route_rules) {
    const CatalogModel& catalog = fixture::shared_catalog();
    const auto parameter = [&](uint16_t index) {
        const CatalogParam* param = catalog.find_by_name(slate_parameters[index].name);
        SLATE_REQUIRE(param != nullptr);
        return param;
    };
    const CatalogParam* source = parameter(slate_modulation_route_source_parameters[0]);
    const CatalogParam* destination = parameter(slate_modulation_route_destination_parameters[0]);
    const CatalogParam* depth = parameter(slate_modulation_route_depth_parameters[0]);
    constexpr uint32_t no_source = SLATE_MODULATION_SOURCE_COUNT;
    constexpr uint32_t no_destination = SLATE_MODULATION_DESTINATION_COUNT;
    const auto destination_of = [](uint32_t target) {
        const auto* end = slate_modulation_destination_parameters + SLATE_MODULATION_DESTINATION_COUNT;
        const auto* found = std::find(slate_modulation_destination_parameters, end, target);
        SLATE_REQUIRE(found != end);
        return static_cast<uint32_t>(found - slate_modulation_destination_parameters);
    };
    const auto offers = [&](const DeviceSnapshot& snapshot, const CatalogParam* field, uint32_t choice) {
        const auto offered = offered_choices(catalog, snapshot, *field, 0u);
        const char* token = slate_parameters[field->parameter_index].choices[choice].name;
        return std::any_of(offered.begin(), offered.end(),
                           [&](const CatalogChoice& entry) { return entry.token == token; });
    };
    const auto row = [&](uint8_t engine, uint32_t algorithm, uint32_t from, uint32_t to) {
        DeviceSnapshot snapshot = full_snapshot(catalog, engine);
        set_choice(catalog, snapshot, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, algorithm);
        set_choice(catalog, snapshot, slate_modulation_route_source_parameters[0], from);
        set_choice(catalog, snapshot, slate_modulation_route_destination_parameters[0], to);
        return snapshot;
    };

    // MORPH is a performance destination on every engine, ordered in the generated destination list.
    const uint32_t morph = destination_of(SLATE_PARAMETER_MORPH_AMOUNT);
    SLATE_REQUIRE(morph == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH);
    SLATE_REQUIRE(destination->choices.size() == SLATE_MODULATION_DESTINATION_COUNT + 1u);
    SLATE_REQUIRE(destination->choices[no_destination].token == "NONE");
    SLATE_REQUIRE(destination->choices[morph].token == "MORPH");
    SLATE_REQUIRE(destination->choices[morph].label == "MRPH");
    SLATE_REQUIRE(destination->choices[morph].label.size() <= SLATE_PARAMETER_PANEL_LABEL_COLUMNS &&
          destination->choices[morph].label.size() <= SLATE_PARAMETER_PANEL_VALUE_COLUMNS);
    for (uint8_t engine = 0u; engine < kEngineCount; ++engine) {
        const auto blank = row(engine, 0u, no_source, no_destination);
        SLATE_REQUIRE(offers(blank, destination, morph));
        size_t cursor = 0u;
        for (const CatalogChoice& choice : offered_choices(catalog, blank, *destination, 0u)) {
            while (cursor < destination->choices.size() &&
                   destination->choices[cursor].token != choice.token)
                ++cursor;
            SLATE_REQUIRE(cursor < destination->choices.size());
            if (cursor < destination->choices.size()) ++cursor;
        }
        const auto morph_row = row(engine, 0u, no_source, morph);
        for (uint32_t source_index = 0u; source_index < SLATE_MODULATION_SOURCE_COUNT; ++source_index) {
            if (!offers(blank, source, source_index)) continue;
            SLATE_REQUIRE(offers(row(engine, 0u, source_index, no_destination), destination, morph));
            SLATE_REQUIRE(offers(morph_row, source, source_index));
        }
    }

    // A route depth is a destination only on FM and only while the algorithm uses it.
    for (uint32_t algorithm = 0u; algorithm < slate::fm_algorithm_count; ++algorithm) {
        const std::vector<uint32_t> used = route_parameters(algorithm);
        const auto fm = row(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM, algorithm, no_source, no_destination);
        const auto sub = row(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, algorithm, no_source, no_destination);
        for (const auto& field : slate::fm_route_fields) {
            const uint32_t choice = destination_of(field.parameter);
            SLATE_REQUIRE(offers(fm, destination, choice) ==
                  (std::find(used.begin(), used.end(), field.parameter) != used.end()));
            SLATE_REQUIRE(!offers(sub, destination, choice));
        }
        SLATE_REQUIRE(offers(fm, destination, no_destination));
        SLATE_REQUIRE(offers(fm, destination, destination_of(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF)));
    }

    // Engine destinations and the envelope-to-envelope exclusion.
    const uint32_t attack = destination_of(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION);
    const uint32_t saw = destination_of(SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL);
    const auto from_lfo = row(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, 0u, SLATE_MODULATION_SOURCE_LFO_1, saw);
    const auto from_envelope =
        row(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, 0u, SLATE_MODULATION_SOURCE_AMP_ENV, no_destination);
    SLATE_REQUIRE(offers(from_lfo, destination, attack) && !offers(from_envelope, destination, attack));
    SLATE_REQUIRE(offers(from_envelope, destination, saw));
    const auto fm = row(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM, 0u, no_source, no_destination);
    SLATE_REQUIRE(!offers(fm, destination, saw));

    // A stored destination the algorithm does not use leaves every source open for repair.
    const uint32_t route = slate::fm_route_fields[0].parameter;
    const auto stranded = row(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM, 0u, SLATE_MODULATION_SOURCE_LFO_1,
                              destination_of(route));
    SLATE_REQUIRE(offered_choices(catalog, stranded, *source, 0u).size() ==
          offered_choices(catalog, fm, *source, 0u).size());

    // Algorithm 0 has no routes; find one that uses the stranded route.
    uint32_t using_route = 0u;
    const auto uses = [&](uint32_t algorithm) {
        const std::vector<uint32_t> used = route_parameters(algorithm);
        return std::find(used.begin(), used.end(), route) != used.end();
    };
    while (using_route < slate::fm_algorithm_count && !uses(using_route)) ++using_route;
    SLATE_REQUIRE(!uses(0u) && using_route < slate::fm_algorithm_count);

    const Context context;
    EditorUi ui(catalog, [](UiCommand) {}, {});
    ui.show(EditorTab::timbre_a, 0u, 0u, true);
    const auto expect_state = [&](uint32_t algorithm, float amount, bool reported, bool takes_depth) {
        DeviceSnapshot snapshot = stranded;
        set_choice(catalog, snapshot, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, algorithm);
        snapshot.values[{wire::Target::a, depth->address}] = ScalarWireValue::from_float(amount);
        const std::string text = frame_text(ui, snapshot, ImVec2(kWindowSizes[0].x, kUnscrolledHeight));
        SLATE_REQUIRE((text.find("INVALID ROUTE: 1") != std::string::npos) == reported);
        unsigned checked = 0u;
        for (const DrawnControl& control : ui.drawn()) {
            if (control.key.address == depth->address) SLATE_REQUIRE(control.enabled == takes_depth);
            else if (control.key.address == source->address || control.key.address == destination->address)
                SLATE_REQUIRE(control.enabled);
            else continue;
            ++checked;
        }
        SLATE_REQUIRE(checked == 3u);
    };
    expect_state(0u, 0.5f, true, false);
    expect_state(0u, 0.0f, false, false);
    expect_state(using_route, 0.5f, false, true);
}

/* Disconnected, mismatched, confirming and media-less states at the minimum size. */
SLATE_TEST(states) {
    const CatalogModel& catalog = fixture::shared_catalog();
    const Context context;
    EditorUi ui(catalog, [](UiCommand) {}, {});
    const ImVec2 size = kWindowSizes[0];

    DeviceSnapshot searching{};
    settle(ui, searching, size);
    expect_no_overflow("searching", 0u, size);

    DeviceSnapshot mismatch{};
    mismatch.state = ConnectionState::fingerprint_mismatch;
    mismatch.last_error = "Device catalog fingerprint differs from the editor catalog. Update the firmware or the editor.";
    settle(ui, mismatch, size);
    expect_no_overflow("catalog mismatch", 0u, size);

    DeviceSnapshot confirm = full_snapshot(catalog, 0u);
    confirm.has_pending_confirm = true;
    confirm.pending_confirm.reason = wire::ConfirmReason::overwrite_slot;
    confirm.pending_confirm.confirm_token = UINT32_MAX;
    settle(ui, confirm, size);
    const ImGuiWindow* modal = ImGui::FindWindowByName("Slate Confirmation");
    SLATE_REQUIRE(modal != nullptr && modal->Active);
    expect_no_overflow("confirmation", 0u, size);

    DeviceSnapshot no_media = full_snapshot(catalog, 0u);
    no_media.live.media_status = 0u;
    ui.show(EditorTab::library);
    settle(ui, no_media, size);
    expect_no_overflow("library without media", 0u, size);
}

/* Cards are child windows; the wheel over one must scroll the tab body behind it. */
SLATE_TEST(wheel_scrolls_tab) {
    const CatalogModel& catalog = fixture::shared_catalog();
    const Context context;
    EditorUi ui(catalog, [](UiCommand) {}, {});
    const DeviceSnapshot snapshot = full_snapshot(catalog, 0u);
    const ImVec2 size = kWindowSizes[1];
    const auto body = []() -> const ImGuiWindow* {
        for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            const std::string name = window->Name;
            if (name.rfind("SlateEditorRoot/Timbre A_", 0u) == 0u && std::count(name.begin(), name.end(), '/') == 1)
                return window;
        }
        return nullptr;
    };
    ui.show(EditorTab::timbre_a);
    ImGui::GetIO().AddMousePosEvent(size.x * 0.5f, size.y * 0.6f);
    settle(ui, snapshot, size);
    SLATE_REQUIRE(body() != nullptr && body()->Scroll.y == 0.0f);
    SLATE_REQUIRE(ImGui::GetCurrentContext()->HoveredWindow != body());  // The pointer is over a card.
    ImGui::GetIO().AddMouseWheelEvent(0.0f, -3.0f);
    settle(ui, snapshot, size);
    SLATE_REQUIRE(body()->Scroll.y > 0.0f);
}

} // namespace
